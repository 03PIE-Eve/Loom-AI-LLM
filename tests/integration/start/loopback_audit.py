"""Audit installed-plugin requests before forwarding them to loopback vLLM."""
import contextlib
import http.client
import json
import threading
from http.server import BaseHTTPRequestHandler, HTTPServer


class Audit(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        server = self.server
        index = len(server.events)
        server.events.append(False)
        payload = self.rfile.read(int(self.headers["Content-Length"]))
        if (self.path != "/v1/chat/completions" or not server.permitted(index, json.loads(payload))):
            self.send_error(400, "Unexpected request during installed verification")
            return
        server.events[index] = True
        self.forward(index, payload)

    def forward(self, index, payload):
        server = self.server
        with contextlib.closing(http.client.HTTPConnection("127.0.0.1", server.upstream, timeout=75)) as upstream:
            upstream.request("POST", self.path, payload, {"Content-Type": "application/json", "Accept": "text/event-stream"})
            response = upstream.getresponse()
            self.send_response(response.status)
            self.send_header("Content-Type", response.getheader("Content-Type", "text/event-stream"))
            self.end_headers()
            for line in iter(response.readline, b""):
                self.wfile.write(line)
                self.wfile.flush()

    def do_GET(self):
        self.server.events.append(False)
        self.send_error(400, "Unexpected non-chat request")

    do_HEAD = do_GET


@contextlib.contextmanager
def audit(port, permitted, count, handler=Audit):
    with HTTPServer(("127.0.0.1", 0), handler) as server:
        server.upstream = int(port)
        if server.server_port == server.upstream:
            raise RuntimeError("Loopback model port is unavailable")
        server.events = []
        server.permitted = permitted
        worker = threading.Thread(target=server.serve_forever, daemon=True)
        worker.start()
        try:
            yield server.server_port
        finally:
            server.shutdown()
            worker.join()
        if server.events != [True] * count:
            raise AssertionError(f"Unexpected loopback call sequence: {server.events}")
