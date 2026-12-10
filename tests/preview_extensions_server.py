import http.server
import base64
import hashlib
import json
import os
import pathlib
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.parse
import urllib.request


def tool_list():
    items = [{
        "name": f"release_fixture_{index}",
        "description": f"Release fixture tool {index}",
        "inputSchema": {"type": "object", "properties": {}, "additionalProperties": False},
    } for index in range(64)]
    items.append({
        "name": "get_release_count", "description": "Read the number of published releases",
        "inputSchema": {"type": "object", "properties": {}, "additionalProperties": False},
    })
    return items


def stdio_peer(legacy):
    fixture = pathlib.Path.cwd()
    assert "HUXERUI_AGENTKIT_MODEL" not in os.environ, "Model environment leaked to the subprocess"
    assert fixture.name.startswith("GanWork MCP "), "Configured child working directory was lost"
    assert sys.argv[3] == 'quoted "argument" \\', "Child argument quoting was incorrect"
    serial = threading.Lock()
    ready = threading.Event()
    revision = 1
    writes = 0
    subscription = None
    seen = set()

    def send(message):
        sys.stdout.write(json.dumps({"jsonrpc": "2.0", **message}) + "\n")
        sys.stdout.flush()

    def announce_change():
        ready.wait()
        while not (fixture / "mcp-change").exists():
            time.sleep(0.02)
        with serial:
            nonlocal revision
            revision += 1
            params = {} if legacy else {"_meta": {"io.modelcontextprotocol/subscriptionId": subscription}}
            send({"method": "notifications/tools/list_changed", "params": params})

    threading.Thread(target=announce_change, daemon=True).start()
    for line in sys.stdin:
        request = json.loads(line)
        method = request["method"]
        params = request.get("params", {})
        request_id = request.get("id")
        with serial:
            if request_id is not None:
                assert request_id not in seen, "MCP request replayed on the same connection"
                seen.add(request_id)
            if method == "initialize" and legacy:
                assert params["protocolVersion"] == "2025-11-25"
                result = {"protocolVersion": "2025-11-25", "capabilities": {"tools": {"listChanged": True}},
                          "serverInfo": {"name": "Local fixture", "version": "1"}}
            elif method == "notifications/initialized" and legacy:
                ready.set()
                continue
            elif method == "subscriptions/listen" and not legacy:
                assert params["notifications"] == {"toolsListChanged": True}
                subscription = request_id
                send({"method": "notifications/subscriptions/acknowledged", "params": {
                    "notifications": params["notifications"],
                    "_meta": {"io.modelcontextprotocol/subscriptionId": subscription}}})
                ready.set()
                continue
            elif method == "tools/list":
                assert ready.is_set(), "The host did not initialize notifications"
                items = tool_list()
                if revision > 1:
                    items[-1]["description"] += " (revised)"
                result = {"tools": items}
            elif method == "tools/call":
                assert (fixture / "mcp-approved").exists() and revision == 2, "An MCP invocation bypassed review"
                assert params["name"] == "get_release_count" and params["arguments"] == {}
                writes += 1
                with (fixture / "mcp-writes.jsonl").open("a", encoding="utf-8") as log:
                    log.write(json.dumps({"id": request_id, "revision": revision}) + "\n")
                (fixture / "mcp-called").touch()
                if writes == 2:
                    return 71
                result = {"content": [], "structuredContent": {"release_count": 7}}
            else:
                raise ValueError(f"Unexpected MCP method {method}")
            if not legacy:
                assert params["_meta"]["io.modelcontextprotocol/protocolVersion"] == "2026-07-28"
                result["resultType"] = "complete"
            send({"id": request_id, "result": result})
    return 0


def verify(executable, fixture, legacy, local=False):
    calls = []
    failures = []
    path = "/mcp-legacy" if legacy else "/mcp"
    tools = tool_list()

    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, *_args):
            pass

        def respond(self, content, content_type="application/json", headers=()):
            self.send_response(200)
            self.send_header("Content-Type", content_type)
            self.send_header("Content-Length", str(len(content)))
            for name, value in headers:
                self.send_header(name, value)
            self.end_headers()
            self.wfile.write(content)

        def do_POST(self):
            try:
                request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
                if self.path == path:
                    self.mcp(request)
                elif self.path == "/v1/chat/completions":
                    self.chat(request)
                else:
                    raise ValueError(f"Unexpected endpoint {self.path}")
            except (KeyError, ValueError, AssertionError, StopIteration) as error:
                failures.append(str(error))
                self.send_error(400)

        def mcp(self, request):
            method = request["method"]
            calls.append(method)
            assert request["jsonrpc"] == "2.0", "Malformed MCP envelope"
            if legacy:
                if method == "initialize":
                    assert request["params"]["protocolVersion"] == "2025-11-25", "Wrong legacy initialization version"
                    body = {"jsonrpc": "2.0", "id": request["id"], "result": {
                        "protocolVersion": "2025-11-25", "capabilities": {"tools": {}, "resources": {}, "prompts": {}},
                        "serverInfo": {"name": "Release fixture", "version": "1"},
                    }}
                    self.respond(json.dumps(body).encode(), headers=(("Mcp-Session-Id", "release-fixture"),))
                    return
                assert self.headers["Mcp-Protocol-Version"] == "2025-11-25", "Wrong negotiated version"
                assert self.headers["Mcp-Session-Id"] == "release-fixture", "Lost the legacy session ID"
                if method == "notifications/initialized":
                    self.send_response(202)
                    self.end_headers()
                    return
            else:
                assert self.headers["Mcp-Method"] == method, "Missing MCP method header"
                assert self.headers["Mcp-Protocol-Version"] == "2026-07-28", "Unexpected MCP protocol"
            if method == "tools/list":
                result = {"tools": tools}
            elif method == "tools/call":
                assert (fixture / "mcp-approved").exists(), "The HTTP request preceded approval"
                assert request["params"]["name"] == "get_release_count", "Wrong MCP tool"
                assert request["params"]["arguments"] == {}, "Wrong MCP tool arguments"
                (fixture / "mcp-called").touch()
                result = {"content": [], "structuredContent": {"release_count": 7}}
            elif method == "resources/read":
                uri = "notes://release/checklist"
                assert request["params"]["uri"] == uri
                assert legacy or self.headers["Mcp-Name"] == uri
                result = {"contents": [{"uri": uri, "mimeType": "text/plain", "text": "Local release policy fixture"}]}
            elif method == "prompts/get":
                assert request["params"]["name"] == "release_checklist"
                assert request["params"]["arguments"] == {"stage": "draft"}
                assert legacy or self.headers["Mcp-Name"] == "release_checklist"
                result = {"messages": [{"role": "user", "content": {"type": "text", "text": "Local draft checklist fixture"}}]}
            else:
                raise ValueError(f"Unexpected MCP method {method}")
            if not legacy:
                result["resultType"] = "complete"
            body = {"jsonrpc": "2.0", "id": request["id"], "result": result}
            if method == "tools/call":
                self.respond(f": progress\r\n\r\ndata: {json.dumps(body)}\r\n\r\n".encode(), "text/event-stream")
            else:
                self.respond(json.dumps(body).encode())

        def chat(self, request):
            history = request["messages"]
            assert "Use the revised release checklist." in json.dumps(history), "Active Skill instructions were omitted"
            if "response_format" in request:
                delta = {"content": '{"route":"answer"}'}
                reason = "stop"
            elif any("Load the release context." in str(message.get("content")) for message in history):
                tool_data = json.dumps([message for message in history if message["role"] == "tool"])
                if "Local draft checklist fixture" in tool_data:
                    delta = {"content": "The MCP resource and prompt were received."}
                    reason = "stop"
                else:
                    settings = json.loads((fixture / "settings.json").read_text(encoding="utf-8"))
                    args = {"server": settings["mcp_servers"][0]["id"]}
                    if "Local release policy fixture" in tool_data:
                        args.update(operation="prompt", name="release_checklist", arguments={"stage": "draft"})
                    else:
                        args.update(operation="resource", name="notes://release/checklist")
                    tool = next(entry["function"] for entry in request["tools"]
                                if entry["function"]["description"].startswith("Discover MCP servers"))
                    delta = {"tool_calls": [{"index": 0, "id": "release-context-" + args["operation"], "type": "function",
                                             "function": {"name": tool["name"], "arguments": json.dumps(args)}}]}
                    reason = "tool_calls"
            elif any(message["role"] == "tool" for message in history):
                if '"release_count":7' in json.dumps(history).replace("\\", "").replace(" ", ""):
                    delta = {"content": "The MCP fixture reports seven releases."}
                else:
                    assert local and (fixture / "mcp-change").exists(), "MCP result was omitted"
                    delta = {"content": "The older MCP plan was retired."}
                reason = "stop"
            else:
                descriptions = {entry["function"]["description"] for entry in request["tools"]}
                assert all(tool["description"] in descriptions for tool in tools[:-1]), "The model did not receive all 65 MCP tools"
                description = tools[-1]["description"]
                if local and (fixture / "mcp-change").exists():
                    description += " (revised)"
                tool = next(entry["function"] for entry in request["tools"]
                            if entry["function"]["description"] == description)
                delta = {"tool_calls": [{"index": 0, "id": "release-count", "type": "function",
                                         "function": {"name": tool["name"], "arguments": "{}"}}]}
                reason = "tool_calls"
            events = [{"choices": [{"index": 0, "delta": delta}]},
                      {"choices": [{"index": 0, "delta": {}, "finish_reason": reason}]}]
            payload = "".join(f"data: {json.dumps(event)}\n\n" for event in events) + "data: [DONE]\n\n"
            self.respond(payload.encode(), "text/event-stream")

    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        worker = threading.Thread(target=server.serve_forever)
        worker.start()
        base = f"http://127.0.0.1:{server.server_port}"
        env = {key: value for key, value in os.environ.items() if not key.startswith("HUXERUI_AGENTKIT_")}
        env.update(HUXERUI_AGENTKIT_MODEL="extension-fixture", HUXERUI_AGENTKIT_BASE_URL=base + "/v1",
                   HUXERUI_AGENTKIT_PROVIDER="compatible", HUXERUI_AGENTKIT_PROTOCOL="chat-completions")
        try:
            if local:
                mode = "legacy" if legacy else "current"
                args = [executable, "--extensions-stdio", str(fixture), sys.executable, str(pathlib.Path(__file__).resolve()), mode]
            else:
                args = [executable, "--extensions", str(fixture), base + path]
            result = subprocess.run(args, env=env, timeout=70)
        finally:
            server.shutdown()
            worker.join()
    if failures:
        raise RuntimeError(failures)
    if result.returncode:
        return result.returncode
    if local:
        rows = [json.loads(line) for line in (fixture / "mcp-writes.jsonl").read_text(encoding="utf-8").splitlines()]
        assert len(rows) == 2 and len({row["id"] for row in rows}) == 2 and all(row["revision"] == 2 for row in rows)
        return 0
    expected = ["tools/list", "tools/call", "resources/read", "prompts/get"]
    if legacy:
        expected = ["initialize", "notifications/initialized"] + expected
    if calls != expected:
        raise RuntimeError(f"Unexpected MCP requests: {calls}")
    return 0


def verify_oauth(executable):
    events = []
    registration = {}

    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, *_args):
            pass

        def reply(self, status, payload, headers=()):
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            for name, value in headers:
                self.send_header(name, value)
            self.end_headers()
            self.wfile.write(json.dumps(payload).encode())

        def do_GET(self):
            route = urllib.parse.urlsplit(self.path)
            events.append(route.path)
            if route.path == "/resource-metadata":
                self.reply(200, {"resource": base + "/mcp", "authorization_servers": [base + "/issuer"]})
            elif route.path == "/.well-known/oauth-authorization-server/issuer":
                self.reply(200, {"issuer": base + "/issuer", "authorization_endpoint": base + "/authorize",
                                 "token_endpoint": base + "/token", "authorization_response_iss_parameter_supported": True,
                                 "code_challenge_methods_supported": ["S256"]})
            elif route.path == "/authorize":
                args = dict(urllib.parse.parse_qsl(route.query))
                assert args["resource"] == base + "/mcp" and args["scope"] == "read"
                assert args["response_type"] == "code" and args["client_id"] == "ganwork-fixture"
                assert args["code_challenge_method"] == "S256"
                assert args["redirect_uri"].startswith("http://127.0.0.1:")
                registration.update(args)
                callback = {"state": args["state"], "code": "fixture-code", "iss": base + "/issuer"}
                for invalid in ({"state": "wrong"}, {"iss": ""}, {"iss": base + "/wrong"}):
                    try:
                        urllib.request.urlopen(args["redirect_uri"] + "?" + urllib.parse.urlencode({**callback, **invalid}), timeout=5)
                        raise AssertionError("OAuth accepted an invalid callback")
                    except urllib.error.HTTPError as error:
                        assert error.code == 400
                with urllib.request.urlopen(args["redirect_uri"] + "?" + urllib.parse.urlencode(callback), timeout=5) as response:
                    assert response.status == 200
                self.reply(200, {})
            else:
                self.reply(404, {})

        def do_POST(self):
            events.append(self.path)
            if self.path == "/token":
                form = dict(urllib.parse.parse_qsl(self.rfile.read(int(self.headers["Content-Length"])).decode()))
                digest = hashlib.sha256(form["code_verifier"].encode()).digest()
                assert base64.urlsafe_b64encode(digest).decode().rstrip("=") == registration["code_challenge"]
                assert form["code"] == "fixture-code" and form["resource"] == base + "/mcp"
                assert form["grant_type"] == "authorization_code" and form["client_id"] == "ganwork-fixture"
                assert form["redirect_uri"] == registration["redirect_uri"]
                self.reply(200, {"token_type": "Bearer", "access_token": "fixture-oauth-token"})
            elif self.path == "/mcp" and not self.headers.get("Authorization"):
                self.reply(401, {}, (("WWW-Authenticate", f'Bearer resource_metadata="{base}/resource-metadata", scope="read"'),))
            elif self.path == "/mcp":
                assert self.headers["Authorization"] == "Bearer fixture-oauth-token"
                self.send_response(200)
                self.send_header("Content-Type", "text/event-stream")
                self.end_headers()
                self.wfile.write(b'data: {"jsonrpc":"2.0","id":"fixture","result":{"resultType":"complete"}}\n\n')
            elif self.path == "/redirect":
                self.reply(307, {}, (("Location", base + "/redirect-target"),))
            else:
                self.reply(404, {})

    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        base = f"http://127.0.0.1:{server.server_port}"
        worker = threading.Thread(target=server.serve_forever)
        worker.start()
        try:
            result = subprocess.run([executable, "--mcp-oauth", base], timeout=30)
        finally:
            server.shutdown()
            worker.join()
    if result.returncode:
        return result.returncode
    assert events == ["/mcp", "/resource-metadata", "/.well-known/oauth-authorization-server/issuer",
                      "/authorize", "/token", "/mcp", "/redirect"], events
    return 0


if __name__ == "__main__":
    if sys.argv[1] == "--peer":
        sys.exit(stdio_peer(sys.argv[2] == "legacy"))
    if len(sys.argv) == 3 and sys.argv[2] == "--oauth":
        sys.exit(verify_oauth(sys.argv[1]))
    local = len(sys.argv) == 3 and sys.argv[2] == "--stdio"
    for legacy in (False, True):
        with tempfile.TemporaryDirectory(prefix="GanWork MCP ") as directory:
            result = verify(sys.argv[1], pathlib.Path(directory), legacy, local)
            if result:
                sys.exit(result)
