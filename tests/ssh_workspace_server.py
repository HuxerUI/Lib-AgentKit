"""Run GanWork's Windows OpenSSH client against a key-pinned loopback workspace."""

from base64 import b64decode
import json
import logging
import os
from pathlib import Path
import shlex
import socket
import subprocess
import sys
import tempfile
from threading import Event, Thread

from third_party_host.ssh_task_fixture import Server, paramiko

logging.getLogger("paramiko.transport").setLevel(logging.CRITICAL)


class WorkspaceServer(Server):
    def check_channel_exec_request(self, channel, command):
        self.command = command
        self.request.set()
        return True


def verify(executable, root):
    app = root / "app"
    app.mkdir()
    remote = app / "remote"
    (remote / "src").mkdir(parents=True)
    (remote / "src" / "data.txt").write_bytes(b"remote content\n")
    (remote / "src" / "second.txt").write_bytes(b"second remote file\n")
    (remote / "src" / "changing.txt").write_bytes(b"initial version\n")
    (remote / "AGENTS.md").write_bytes(b"Root SSH test policy.\n")
    (remote / "src" / "AGENTS.md").write_bytes(b"Use REMOTE_TEST_POLICY for this fixture.\n")
    rules_check = remote / "src" / "rules-check"
    rules_check.mkdir()
    (rules_check / "AGENTS.md").write_bytes(b"Original nested rules.\n")
    profile = root / "client-profile"
    settings = profile / ".ssh"
    settings.mkdir(parents=True)
    key = settings / "client"
    known = settings / "known_hosts"
    keygen = Path(os.environ["SystemRoot"]) / "System32" / "OpenSSH" / "ssh-keygen.exe"
    if not keygen.is_file():
        sys.exit(77)
    subprocess.run([keygen, "-q", "-t", "rsa", "-b", "2048", "-N", "", "-f", key],
                   check=True, capture_output=True, timeout=10)
    public = paramiko.RSAKey(data=b64decode(key.with_suffix(".pub").read_text().split()[1]))
    host = paramiko.RSAKey.generate(2048)
    script = (Path(__file__).resolve().parents[1] / "examples/preview/src/ssh_workspace_protocol.cpp").read_text()
    script = script.split('R"ganwork_ssh(', 1)[1].rsplit(")ganwork_ssh", 1)[0]
    environment = dict(os.environ, USERPROFILE=str(remote))
    stopped = Event()
    errors = []
    operations = []

    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen(4)
        listener.settimeout(0.2)
        port = listener.getsockname()[1]
        known.write_text(f"[127.0.0.1]:{port} {host.get_name()} {host.get_base64()}\n", encoding="utf-8")
        (settings / "config").write_text(
            f"Host fixture-remote\n    HostName 127.0.0.1\n    Port {port}\n    User fixture\n"
            f'    UserKnownHostsFile "{known.as_posix()}"\n    GlobalKnownHostsFile none\n'
            f'    IdentityFile "{key.as_posix()}"\n    IdentitiesOnly yes\n', encoding="utf-8")

        def serve():
            try:
                while not stopped.is_set():
                    try:
                        connection, _ = listener.accept()
                    except TimeoutError:
                        continue
                    with connection, paramiko.Transport(connection) as transport:
                        server = WorkspaceServer(public)
                        transport.add_server_key(host)
                        transport.start_server(server=server)
                        channel = transport.accept(8)
                        if channel is None or not server.request.wait(8):
                            raise RuntimeError("The OpenSSH client did not start the workspace protocol")
                        command = shlex.split(server.command.decode())
                        if command != ["python3", "-c", script]:
                            sent = command[2] if len(command) == 3 else ""
                            offset = next((i for i, (a, b) in enumerate(zip(sent, script)) if a != b), min(len(sent), len(script)))
                            raise RuntimeError(f"Unexpected SSH helper at {offset}, lengths {len(sent)}/{len(script)}: "
                                               f"{sent[offset:offset+36]!r} vs {script[offset:offset+36]!r}")
                        channel.settimeout(8)
                        payload = bytearray()
                        while data := channel.recv(8192):
                            payload.extend(data)
                        request = json.loads(payload)
                        operations.append(request["op"])
                        if request["op"] == "read_files" and request["args"]["paths"] == ["src/changing.txt"]:
                            (remote / "src" / "changing.txt").write_bytes(b"changed after the version check\n")
                        if (request["op"] == "rules" and request["args"].get("exact") and
                                "src/rules-check/AGENTS.md" in request["args"]["paths"]):
                            (rules_check / "AGENTS.md").write_bytes(b"Changed after selecting the rule version.\n")
                        result = subprocess.run([sys.executable, "-c", script], input=payload, env=environment,
                                                capture_output=True, timeout=30, check=True)
                        if request["op"] == "run" and "single-write" in request["args"]["command"]:
                            replay = subprocess.run([sys.executable, "-c", script], input=payload, env=environment,
                                                    capture_output=True, timeout=30, check=True)
                            if result.stdout != replay.stdout:
                                raise RuntimeError("An original SSH call did not return its durable receipt on replay")
                            continue
                        channel.sendall(result.stdout)
                        channel.send_exit_status(0)
                        channel.shutdown_write()
                        channel.close()
                        for _ in range(50):
                            if not transport.is_active():
                                break
                            stopped.wait(0.02)
            except Exception as error:
                errors.append(error)

        worker = Thread(target=serve, daemon=True)
        worker.start()
        try:
            result = subprocess.run([executable, "--ssh-workspace", app],
                                    env=dict(os.environ, USERPROFILE=str(profile)), capture_output=True, timeout=110)
        finally:
            stopped.set()
            worker.join(9)
        if errors:
            raise RuntimeError(f"SSH fixture failed after {operations}: {errors[0]}") from errors[0]
        if result.returncode:
            details = result.stderr.decode(errors="replace") or result.stdout.decode(errors="replace")
            raise RuntimeError(f"Observed operations: {operations}\n{details}")
        if operations.count("edit") != 2 or operations.count("run") != 2 or operations.count("receipt") != 1:
            raise RuntimeError(f"Unexpected remote mutations or receipt checks: {operations}")
        print("Windows OpenSSH workspace reads, version checks, local isolation and receipt replay passed.")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="ganwork-ssh-") as folder:
        verify(sys.argv[1], Path(folder))
