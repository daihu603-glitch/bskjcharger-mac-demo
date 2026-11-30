"""Exercise the stdio MCP process without closing stdin between calls."""
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import subprocess
import sys


def main():
    executable = Path(sys.argv[1]).resolve()
    payload = {"jsonrpc": "2.0"}
    modern = {
        "io.modelcontextprotocol/protocolVersion": "2026-07-28",
        "io.modelcontextprotocol/clientCapabilities": {},
    }
    with subprocess.Popen([executable], stdin=subprocess.PIPE, stdout=subprocess.PIPE) as server:
        with ThreadPoolExecutor(max_workers=1) as reader:
            def send(**message):
                server.stdin.write((json.dumps(payload | message) + "\n").encode())
                server.stdin.flush()

            def request(id_, method, params=None):
                send(id=id_, method=method, params=params or {})
                pending = reader.submit(server.stdout.readline)
                try:
                    reply = json.loads(pending.result(timeout=6))
                except TimeoutError:
                    server.kill()
                    raise
                assert reply["id"] == id_, reply
                return reply

            discovered = request(1, "server/discover", {"_meta": modern})["result"]
            assert modern["io.modelcontextprotocol/protocolVersion"] in discovered["supportedVersions"]
            initialized = request(2, "initialize", {"protocolVersion": "2025-11-25"})["result"]
            assert initialized["protocolVersion"] == "2025-11-25"
            send(method="notifications/initialized")
            tools = request(3, "tools/list")["result"]["tools"]
            assert {tool["name"] for tool in tools} == {"device_status", "read_runtime_log"}
            assert all(tool["annotations"]["readOnlyHint"] for tool in tools)
            status = request(4, "tools/call", {"name": "device_status", "_meta": modern})["result"]
            assert isinstance(status["structuredContent"]["devices"], list)
            report = request(5, "tools/call", {"name": "read_runtime_log", "arguments": {"lines": 8}})["result"]
            assert any("app.started" in line for line in report["structuredContent"]["lines"])
            assert len(report["structuredContent"]["lines"]) <= 8
            refusal = request(6, "tools/call", {"name": "flash", "arguments": {}})
            assert refusal["error"]["code"] == -32602
            invalid = request(7, "tools/call", {"name": "read_runtime_log", "arguments": {"lines": 200}})
            assert invalid["error"]["code"] == -32602
            server.stdin.close()
            assert server.wait(timeout=6) == 0
    print("Stdio MCP discovery, legacy initialization, device status, runtime log, and limits passed")


if __name__ == "__main__":
    main()
