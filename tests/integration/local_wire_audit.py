"""Inspect synthetic installed-test model traffic before forwarding it to local vLLM."""
import contextlib
import http.client
import json
import os
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlsplit


class AuditHandler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        payload = self.rfile.read(int(self.headers["Content-Length"]))
        server = self.server
        event = server.classify(json.loads(payload)) if self.path == "/v1/chat/completions" else None
        server.events.append(event)
        if not event:
            self.send_error(400, "Request outside test scope")
            return
        self.forward(event, payload)

    def forward(self, event, payload):
        endpoint = self.server.endpoint
        client = http.client.HTTPConnection(endpoint.hostname, endpoint.port, timeout=65)
        try:
            client.request("POST", endpoint.path, payload, {"Content-Type": "application/json", "Accept": "text/event-stream"})
            response = client.getresponse()
            self.send_response(response.status)
            self.send_header("Content-Type", response.getheader("Content-Type", "text/event-stream"))
            self.end_headers()
            for line in self.response_lines(event, response):
                self.wfile.write(line)
                self.wfile.flush()
        finally:
            client.close()

    def response_lines(self, event, response):
        return iter(response.readline, b"")


class RejectModelTraffic(AuditHandler):
    def do_GET(self):
        self.server.events.append(None)
        self.send_error(400, "Fixture permits no model traffic")

    do_HEAD = do_GET
    do_POST = do_GET


@contextlib.contextmanager
def audit_model_calls(classify, handler=AuditHandler, *, upstream=True, endpoint_url=None):
    endpoint = None
    if upstream:
        endpoint = urlsplit(endpoint_url or os.environ.get("LOOM_AI_VLLM_ENDPOINT") or "http://127.0.0.1:8000/v1/chat/completions")
        if endpoint.scheme != "http" or endpoint.hostname not in ("127.0.0.1", "localhost", "::1") or endpoint.username or endpoint.password:
            raise ValueError("Installed wire audit requires the configured local WSL HTTP vLLM endpoint")
    with ThreadingHTTPServer(("127.0.0.1", 0), handler) as server:
        server.endpoint = endpoint
        server.events = []
        server.classify = classify
        worker = threading.Thread(target=server.serve_forever, daemon=True)
        worker.start()
        try:
            yield f"http://127.0.0.1:{server.server_port}/v1/chat/completions", server.events
        finally:
            server.shutdown()
            worker.join()
