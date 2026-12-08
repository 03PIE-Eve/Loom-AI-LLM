"""Audit the two explicit model sends in the installed Files UI scenario."""
import http.client
import json
import os
import subprocess
import sys
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlsplit


class FilesRelay(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        server = self.server
        payload = self.rfile.read(int(self.headers["Content-Length"]))
        messages = json.loads(payload)["messages"]
        text = json.dumps(messages, ensure_ascii=False)
        if "seven times nine" in text and "8147302659" not in text:
            event = "standalone"
        elif "numeric verification code" in text and "8147302659" in text:
            event = "selected"
        else:
            event = "unexpected"
        if self.path != "/v1/chat/completions" or any(marker in text for marker in
                ("LOOM_NEIGHBOR_PRIVATE", "LOOM_OTHER_ROOT_PRIVATE", "LOOM_REPLACED_ROOT_PRIVATE")):
            event = "outside selection"
        server.events.append(event)
        if event not in ("standalone", "selected"):
            self.send_error(400, "Request outside test scope")
            return
        endpoint = server.endpoint
        client = http.client.HTTPConnection(endpoint.hostname, endpoint.port, timeout=65)
        try:
            client.request("POST", endpoint.path, payload, {"Content-Type": "application/json", "Accept": "text/event-stream"})
            response = client.getresponse()
            self.send_response(response.status)
            self.send_header("Content-Type", response.getheader("Content-Type", "text/event-stream"))
            self.end_headers()
            while line := response.readline():
                self.wfile.write(line)
                self.wfile.flush()
        finally:
            client.close()


if __name__ == "__main__":
    endpoint = urlsplit(os.environ.get("LOOM_AI_VLLM_ENDPOINT") or "http://127.0.0.1:8000/v1/chat/completions")
    if endpoint.scheme != "http" or endpoint.hostname not in ("127.0.0.1", "localhost", "::1") or endpoint.username or endpoint.password:
        raise ValueError("Files acceptance requires the local WSL HTTP vLLM endpoint")
    with ThreadingHTTPServer(("127.0.0.1", 0), FilesRelay) as server:
        server.endpoint = endpoint
        server.events = []
        worker = threading.Thread(target=server.serve_forever, daemon=True)
        worker.start()
        try:
            env = dict(os.environ, LOOM_AI_VLLM_ENDPOINT=f"http://127.0.0.1:{server.server_port}/v1/chat/completions",
                       LOOM_AI_TEST_FILES_PACKAGE=sys.argv[1])
            subprocess.run([*sys.argv[2:], "live-files"], env=env, timeout=180, check=True)
            if server.events != ["standalone", "selected"]:
                raise AssertionError(f"unexpected calls from Files scenario: {server.events}")
            print("Two deliberate sends to WSL vLLM; no model calls during file browsing, preview, root switch or reopen.")
        finally:
            server.shutdown()
            worker.join()
