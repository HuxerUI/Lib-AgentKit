#include "ssh_workspace.h"

#ifdef _WIN32

namespace agentkit_preview {

std::string_view SshWorkspaceProtocol() {
  return R"ganwork_ssh(
import difflib
import hashlib
import json
import os
from pathlib import Path
import re
import signal
import socket
import subprocess
import sys
import tempfile
from threading import Thread
from contextlib import contextmanager


def digest(data):
    return hashlib.sha256(data).hexdigest()


def root_identity(root):
    stat = root.stat()
    machine = Path('/etc/machine-id')
    host = machine.read_text().strip() if machine.is_file() else socket.gethostname()
    return digest(repr((host, getattr(os, 'getuid', lambda: 0)(), str(root), stat.st_dev, stat.st_ino)).encode())


def target(root, name):
    if not isinstance(name, str) or len(name) > 2048 or any(c in name for c in '\\:') or any(ord(c) < 32 for c in name):
        raise ValueError('Use a path relative to the remote workspace')
    path = Path(name)
    if path.is_absolute() or any(part in path.parts for part in ('..', '.git', '.ganwork-ssh')):
        raise ValueError('Path is outside the remote workspace or targets Git metadata')
    resolved = root
    for part in path.parts:
        resolved = resolved / part
        if resolved.is_symlink():
            raise ValueError('Symbolic links are unavailable in SSH workspace file tools')
    resolved.resolve().relative_to(root)
    return resolved


def read_file(file, limit=128 * 1024):
    if not file.is_file():
        raise ValueError('Path is not a regular file')
    with file.open('rb') as stream:
        data = stream.read(limit + 1)
    if len(data) > limit:
        raise ValueError('File exceeds the SSH workspace text limit')
    text = data.decode('utf-8')
    if '\x00' in text:
        raise ValueError('File is not UTF-8 text')
    return text, digest(data)


def read_files(root, args, versions_only):
    names = args['paths']
    expected = args.get('versions', [])
    if not 1 <= len(names) <= 20 or (not versions_only and len(expected) != len(names)):
        raise ValueError('Choose 1 to 20 files with their authorized versions')
    seen = set()
    result = []
    for index, name in enumerate(names):
        file = target(root, name)
        if file in seen:
            raise ValueError('File occurs more than once: ' + name)
        seen.add(file)
        try:
            text, version = read_file(file)
        except (ValueError, OSError):
            if not versions_only:
                return {'conflict': True}
            raise
        if versions_only:
            result.append(version)
        elif version != expected[index]:
            return {'conflict': True}
        else:
            result.append({'path': name, 'content': text})
    return result if versions_only else {'files': result}


def inspection_entries(directory, descend):
    for file in directory.iterdir():
        yield file
        if (descend and file.name.lower() not in ('.git', '.ganwork-ssh') and
                not file.is_symlink() and file.is_dir()):
            try:
                yield from inspection_entries(file, descend - 1)
            except PermissionError:
                continue


def inspect_workspace(root, args, search):
    directory = target(root, args['directory'])
    if not directory.is_dir():
        raise ValueError('The remote directory does not exist')
    query = args.get('query', '')
    if search and (not 0 < len(query.encode('utf-8')) <= 512 or '\r' in query or '\n' in query):
        raise ValueError('Enter a single-line search string of up to 512 bytes')
    entries = []
    truncated = False
    scanned_bytes = 0
    for index, file in enumerate(inspection_entries(directory, 15 if search else 0)):
        if index >= 4000 or len(entries) >= 120 or scanned_bytes >= 16 * 1024 * 1024:
            truncated = True
            break
        if file.is_symlink() or file.name.lower() in ('.git', '.ganwork-ssh'):
            continue
        path = file.relative_to(root).as_posix()
        if not search:
            if file.is_dir() or file.is_file():
                entries.append({'path': path, 'directory': file.is_dir()})
            continue
        if not file.is_file():
            continue
        try:
            text, _ = read_file(file)
        except (ValueError, OSError):
            continue
        scanned_bytes += len(text.encode('utf-8'))
        for line, content in enumerate(text.split('\n'), 1):
            if query in content:
                entries.append({'path': path, 'line': line})
                if len(entries) == 120:
                    break
    return {'entries': sorted(entries, key=lambda entry: entry['path']), 'truncated': truncated or len(entries) == 120}


def project_rules(root, args):
    paths = args['paths']
    if not args.get('exact'):
        directories = {root}
        for name in paths:
            try:
                path = target(root, name)
            except ValueError:
                continue
            if not path.is_dir():
                path = path.parent
            while path not in directories:
                directories.add(path)
                path = path.parent
        paths = [(directory / 'AGENTS.md').relative_to(root).as_posix() for directory in sorted(directories)]
    rules = []
    remaining = 32 * 1024
    for name in dict.fromkeys(paths):
        try:
            file = target(root, name)
            if file.name != 'AGENTS.md':
                continue
            text, _ = read_file(file, 16 * 1024)
        except (ValueError, OSError):
            continue
        size = len(text.encode('utf-8'))
        if size and size <= remaining:
            rules.append({'path': file.relative_to(root).as_posix(), 'text': text})
            remaining -= size
    return rules


def atomic_write(path, data, mode=None):
    fd, pending = tempfile.mkstemp(dir=path.parent)
    try:
        with os.fdopen(fd, 'wb') as stream:
            stream.write(data)
            if mode is not None:
                os.chmod(pending, mode)
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(pending, path)
        try:
            sync_directory(path.parent)
        except OSError as error:
            raise RuntimeError('Could not confirm the renamed file on disk') from error
    finally:
        if os.path.exists(pending):
            os.unlink(pending)


def sync_directory(path):
    if os.name == 'posix':
        fd = os.open(path, os.O_RDONLY | os.O_DIRECTORY)
        try:
            os.fsync(fd)
        finally:
            os.close(fd)


def edit(root, arguments, baseline=None):
    name = arguments['path']
    path = target(root, name)
    if path == root:
        raise ValueError('A file path is required')
    exists = path.exists()
    before, version = read_file(path) if exists else ('', 'missing')
    replacement = arguments['text']
    if 'old_text' not in arguments:
        if exists:
            raise ValueError('File already exists. Supply old_text to edit it.')
        after = replacement
    else:
        old = arguments['old_text']
        if not exists or not old or before.count(old) != 1:
            raise ValueError('old_text must match one occurrence in an existing file')
        after = before.replace(old, replacement, 1)
    content = after.encode('utf-8')
    if len(content) > 128 * 1024 or '\x00' in after:
        raise ValueError('Updated file exceeds the UTF-8 text limit')
    if after == before and exists:
        raise ValueError('The proposed edit leaves the file unchanged')
    diff_lines = difflib.unified_diff(before.splitlines(keepends=True), after.splitlines(keepends=True),
        'a/' + name if exists else '/dev/null', 'b/' + name)
    unified = ''.join(line if line.endswith('\n') else line + '\n\\ No newline at end of file\n' for line in diff_lines)
    if baseline is not None:
        if version != baseline:
            raise ValueError('The remote file changed after approval')
        atomic_write(path, content, path.stat().st_mode & 0o777 if exists else None)
    return {'path': name, 'before': version, 'after': digest(content), 'diff': unified}


@contextmanager
def edit_lock(directory):
    with (directory / 'edit.lock').open('a+b') as stream:
        if os.name == 'posix':
            import fcntl
            fcntl.flock(stream, fcntl.LOCK_EX)
        yield


def run(root, arguments):
    directory = target(root, arguments.get('working_directory', '.'))
    command = arguments['command']
    timeout = arguments.get('timeout_seconds', 60)
    if not command.strip() or '\x00' in command or len(command) > 16000 or not 1 <= timeout <= 120:
        raise ValueError('Invalid SSH command or timeout')
    # The helper survives loss of its SSH channel and records the remote exit result.
    child = subprocess.Popen(command, cwd=directory, shell=True, start_new_session=True,
        stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    capture = {}

    def drain(stream, name):
        limit = 16 * 1024
        kept = bytearray()
        truncated = False
        while chunk := stream.read(4096):
            space = limit - len(kept)
            kept.extend(chunk[:space])
            truncated |= len(chunk) > space
        capture[name] = kept.decode('utf-8', errors='replace')
        capture[name + '_truncated'] = truncated

    readers = [Thread(target=drain, args=(child.stdout, 'stdout'), daemon=True),
        Thread(target=drain, args=(child.stderr, 'stderr'), daemon=True)]
    for reader in readers:
        reader.start()
    timed_out = False
    try:
        code = child.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        timed_out = True
        if os.name != 'posix':
            child.kill()
        code = None
    if os.name == 'posix':
        try:
            os.killpg(child.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
    if timed_out:
        child.wait()
    for reader in readers:
        reader.join(1)
    return {'exit_code': code, 'timed_out': timed_out, **capture}


def journal(root, request):
    call = request['call']
    if not re.fullmatch(r'[0-9-]{1,128}', call):
        raise ValueError('Invalid SSH tool call ID')
    directory = Path.home() / '.ganwork-ssh' / root_identity(root)
    record = directory / (call + '.json')
    if request['op'] == 'receipt':
        return json.loads(record.read_text()) if record.is_file() else {'status': 'missing'}
    directory.mkdir(mode=0o700, parents=True, exist_ok=True)
    fingerprint = digest(json.dumps(request, sort_keys=True).encode())
    try:
        fd = os.open(record, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    except FileExistsError:
        try:
            previous = json.loads(record.read_text())
        except ValueError:
            return {'status': 'issued'}
        if previous['fingerprint'] != fingerprint:
            raise ValueError('SSH call ID was issued with different arguments')
        return previous
    with os.fdopen(fd, 'w') as stream:
        json.dump({'status': 'issued', 'fingerprint': fingerprint}, stream)
        stream.flush()
        os.fsync(stream.fileno())
    sync_directory(directory)
    sync_directory(directory.parent)
    try:
        if request['op'] == 'edit':
            with edit_lock(directory):
                value = edit(root, request['args'], request['baseline'])
        else:
            value = run(root, request['args'])
        result = {'status': 'succeeded', 'value': value}
    except (ValueError, FileNotFoundError, PermissionError) as error:
        result = {'status': 'failed', 'error': str(error)}
    result['fingerprint'] = fingerprint
    atomic_write(record, json.dumps(result).encode())
    return result


def dispatch(request):
    root = Path(request['root']).expanduser().resolve(strict=True)
    if not root.is_dir():
        raise ValueError('Enter a remote directory')
    operation = request['op']
    if operation == 'connect':
        directories = [p.name for p in root.iterdir() if not p.is_symlink() and p.is_dir()]
        return {'root': root.as_posix(), 'identity': root_identity(root), 'directories': sorted(directories)[:100]}
    if request['identity'] != root_identity(root):
        raise ValueError('The registered remote host or workspace root changed')
    if operation in ('edit', 'run', 'receipt'):
        return journal(root, request)
    args = request.get('args', {})
    if operation == 'preview':
        return edit(root, args)
    if operation in ('read_files', 'read_versions'):
        return read_files(root, args, operation == 'read_versions')
    if operation == 'stat':
        file = target(root, args['path'])
        return read_file(file)[1] if file.exists() else 'missing'
    if operation == 'rules':
        return project_rules(root, args)
    if operation in ('list', 'search'):
        return inspect_workspace(root, args, operation == 'search')
    raise ValueError('Unknown SSH workspace operation')


if os.name == 'posix':
    signal.signal(signal.SIGHUP, signal.SIG_IGN)
try:
    request = json.loads(sys.stdin.buffer.read(1024 * 1024 + 1))
    response = {'ok': True, 'value': dispatch(request)}
except (ValueError, FileNotFoundError, PermissionError, KeyError, TypeError) as error:
    response = {'ok': False, 'error': str(error)}
print(json.dumps(response))
)ganwork_ssh";
}

} // namespace agentkit_preview

#endif
