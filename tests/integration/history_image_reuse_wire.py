"""Audit an installed LLM's historical image ownership, approval, and measured send."""
import base64
import contextlib
import hashlib
import http.client
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import sqlite3
import struct
import subprocess
import sys
import tempfile
import threading
from urllib.parse import urlsplit
import zlib

from image_attachment_wire import EXPECTED_PIXELS, SOURCE, check_image, source_png


CHAT = "/v1/chat/completions"
TOKENIZE = "/tokenize"
OWNER = "Snapshot Cedar. What color is the left half? Reply with one English color word."
OTHER = "Snapshot Juniper. What color is the left half? Reply with one English color word."
REUSED = "Reuse Cedar. What color is the left half? Reply with one English color word."
FIXTURES = (OWNER, OTHER, REUSED)
MARKERS = ("allow-owner-image", "allow-other-image", "allow-reused-image")
REPLIES = ("Cedar accepted pixels", "Juniper accepted pixels", "Reused Cedar accepted pixels")
OPPOSITE_PIXELS = list(reversed(EXPECTED_PIXELS))


def require(condition, error):
    if not condition:
        raise AssertionError(error)


def usage_and_answer(data):
    usage, text = None, []
    for line in data.splitlines():
        if not line.startswith(b"data:") or line[5:].strip() == b"[DONE]":
            continue
        chunk = json.loads(line[5:])
        if chunk.get("usage"):
            usage = chunk["usage"]["prompt_tokens"]
        for choice in chunk.get("choices", []):
            text.append(choice.get("delta", {}).get("content") or "")
    return usage, "".join(text)


class Audit:
    def __init__(self, trial, upstream, model):
        self.trial, self.upstream, self.model = trial, upstream, model
        self.calls = []
        self.error = []
        self.answers = {}
        self.images = {}
        self.measured = None
        self.measured_tokens = None
        self.lock = threading.Lock()

    def process(self, route, path, packet):
        with self.lock:
            try:
                return self.approve(route, path, packet)
            except (AssertionError, ValueError, TypeError, KeyError, IndexError, struct.error, zlib.error,
                    OSError, http.client.HTTPException) as error:
                self.error.append((route, path, str(error)))
                return 400, "application/json", b'{"error":"outside historical image reuse fixture"}'

    def approve(self, route, path, packet):
        sequence = [("original", CHAT, 0), ("original", CHAT, 1), ("current", TOKENIZE, 2), ("current", CHAT, 2)]
        require(len(self.calls) < len(sequence), "unexpected extra model call")
        expected_route, expected_path, image_case = sequence[len(self.calls)]
        require((route, path) == (expected_route, expected_path), "unexpected model route or request phase")
        require((self.trial / MARKERS[image_case]).is_file(), "model request preceded the corresponding user permission")
        messages = packet["messages"]
        url = messages[0]["content"][1]["image_url"]["url"]
        prefix = "data:image/png;base64,"
        require(url.startswith(prefix), "expected a normalized local PNG data URI")
        expected = {"model": self.model, "messages": [{"role": "user", "content": [
            {"type": "text", "text": FIXTURES[image_case]}, {"type": "image_url", "image_url": {"url": url}},
        ]}]}
        wire = {"add_generation_prompt": True, "return_token_strs": False} if path == TOKENIZE else {
            "stream": True, "stream_options": {"include_usage": True},
        }
        require(packet == {**expected, **wire}, "an unapproved image, text, or extra request field entered model input")
        png = base64.b64decode(url[len(prefix):], validate=True)
        check_image(png, OPPOSITE_PIXELS if image_case == 1 else EXPECTED_PIXELS)
        if image_case == 2:
            require(png == self.images[0] and png != self.images[1], "reused bytes differed from the exact owner's saved image")
        if path == CHAT and image_case == 2:
            require(expected == self.measured, "generated image request differs from approved measured input")
        mime, data = self.respond(path, packet, image_case)
        if path == TOKENIZE:
            response = json.loads(data)
            self.measured_tokens = response["count"]
            require(0 < self.measured_tokens < response["max_model_len"], "tokenizer returned invalid image budget")
            self.measured = expected
        else:
            usage, answer = usage_and_answer(data)
            if image_case == 2:
                require(usage == self.measured_tokens, "vLLM tokenizer and actual generated prompt usage differ")
                print(f"Reused image tokenize={self.measured_tokens}, generation prompt_tokens={usage}", flush=True)
            require(bool(answer.strip()), "the image response was empty")
            self.images[image_case] = png
            self.answers[image_case] = answer
        self.calls.append((route, path, image_case))
        return 200, mime, data

    def respond(self, path, packet, image_case):
        if self.upstream:
            client = http.client.HTTPConnection(self.upstream.hostname, self.upstream.port, timeout=85)
            try:
                client.request("POST", path, json.dumps(packet).encode(), {"Content-Type": "application/json"})
                reply = client.getresponse()
                require(reply.status == 200, f"actual local vision model returned HTTP {reply.status} for {path}")
                return reply.getheader("Content-Type", "application/json"), reply.read()
            finally:
                client.close()
        if path == TOKENIZE:
            return "application/json", b'{"count":221,"max_model_len":4096}'
        choice = {"index": 0, "delta": {"content": REPLIES[image_case]}, "finish_reason": "stop"}
        usage = {"choices": [], "usage": {"prompt_tokens": 221, "completion_tokens": 1, "total_tokens": 222}}
        return "text/event-stream", (f"data: {json.dumps({'choices': [choice]})}\n\ndata: {json.dumps(usage)}\n\n"
                                     "data: [DONE]\n\n").encode()


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *_args):
        pass

    def do_POST(self):
        packet = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        status, mime, reply = self.server.audit.process(self.server.route, self.path, packet)
        self.send_response(status)
        self.send_header("Content-Type", mime)
        self.send_header("Content-Length", str(len(reply)))
        self.end_headers()
        self.wfile.write(reply)

    def do_GET(self):
        self.server.audit.error.append((self.server.route, self.path, "unexpected GET"))
        self.send_error(400, "No catalog or model calls are expected from preview")

    do_HEAD = do_GET


@contextlib.contextmanager
def endpoint(audit, route):
    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        server.audit, server.route = audit, route
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield f"http://127.0.0.1:{server.server_port}{CHAT}"
        finally:
            server.shutdown()
            thread.join()


def database(root, mode):
    return contextlib.closing(sqlite3.connect((root / "history/history.sqlite3").as_uri() + "?mode=" + mode, uri=True))


def verify_history(root, audit, old_route, new_route):
    with database(root, "ro") as db:
        rows = db.execute("""SELECT tasks.prompt, tasks.endpoint, runs.status, runs.text, runs.conversation,
                                    s.name, s.mime_type, s.content, s.sha256
                             FROM runs JOIN tasks ON tasks.id=runs.task
                             JOIN task_image_snapshots_v1 AS s ON s.task=tasks.id ORDER BY runs.rowid""").fetchall()
        require(len(rows) == 3 and db.execute("SELECT count(*) FROM tasks").fetchone() == (3,),
                "cold preview or cancelled reuse created another task")
        require(rows[0][4] == rows[2][4] != rows[1][4], "stored reuse moved to another image owner")
        for i, row in enumerate(rows):
            png = audit.images[i]
            require(row[:4] == (FIXTURES[i], new_route if i == 2 else old_route, "completed", audit.answers[i]) and
                    row[5:] == (SOURCE, "image/png", png, hashlib.sha256(png).hexdigest().encode()),
                    "the persisted model route, answer, or image snapshot differs from the approved request")
        require(db.execute("SELECT count(*) FROM materials").fetchone() == (0,), "historical image created a text material")
        return rows


@contextlib.contextmanager
def isolated_owner_change(root, sql, original, temporary):
    with database(root, "rw") as db, db:
        cursor = db.execute(sql, (temporary, OWNER))
        require(cursor.rowcount == 1, "isolated history mutation did not affect only the original fixture")
    try:
        yield
    finally:
        with database(root, "rw") as db, db:
            db.execute(sql, (original, OWNER))


def run(root, arguments, upstream, model):
    root.joinpath(SOURCE).write_bytes(source_png(EXPECTED_PIXELS))
    root.joinpath("same-name-replacement.png").write_bytes(source_png(OPPOSITE_PIXELS))
    archive = Path(arguments[2])
    digest = hashlib.sha256(archive.read_bytes()).hexdigest()
    require(digest == os.environ.get("LOOM_AI_HISTORY_IMAGE_REUSE_SHA256", digest).strip().lower(), "unexpected candidate archive digest")
    audit = Audit(root, upstream, model)
    with endpoint(audit, "original") as original, endpoint(audit, "current") as current:
        env = dict(os.environ, LOOM_AI_IMAGE_REUSE_TRIAL=str(root), LOOM_AI_VLLM_MODEL=model,
                   LOOM_AI_VLLM_ENDPOINT=original, LOOM_AI_IMAGE_REUSE_NEW_ENDPOINT=current)

        def phase(name):
            process = subprocess.run([*arguments, "image-reuse-" + name], env=env, capture_output=True,
                                     timeout=180 if upstream else 55)
            sys.stdout.buffer.write(process.stdout)
            sys.stderr.buffer.write(process.stderr)
            sys.stdout.flush()
            sys.stderr.flush()
            require(not process.returncode and not audit.error, f"image reuse {name} failed after {audit.calls}, rejected {audit.error}")
            return process.stdout.splitlines()

        logs = phase("init")
        require(("org.loom.ai.llm " + digest).encode() in logs, "the reviewed package digest was not installed")
        phase("send")
        original_rows = verify_history(root, audit, original, current)
        phase("reopen")
        archive_owner = "UPDATE conversations SET archived=? WHERE id=(SELECT conversation FROM tasks WHERE prompt=?)"
        with isolated_owner_change(root, archive_owner, 0, 1):
            phase("archived")
        change_digest = "UPDATE task_image_snapshots_v1 SET sha256=? WHERE task=(SELECT id FROM tasks WHERE prompt=?)"
        with isolated_owner_change(root, change_digest, original_rows[0][-1], original_rows[1][-1]):
            phase("tamper")
        require(verify_history(root, audit, original, current) == original_rows, "local preview changed persisted snapshots")
        require(audit.calls == [("original", CHAT, 0), ("original", CHAT, 1), ("current", TOKENIZE, 2), ("current", CHAT, 2)],
                "unexpected traffic before authorization, after cancellation, or on reopen")


if __name__ == "__main__":
    url = os.environ.get("LOOM_AI_TEST_HISTORY_IMAGE_REUSE_ENDPOINT")
    upstream = urlsplit(url) if url else None
    if upstream:
        require(upstream.scheme == "http" and upstream.hostname in ("127.0.0.1", "localhost", "::1") and upstream.path == CHAT and
                not upstream.username and not upstream.password and not upstream.query and not upstream.fragment,
                "Actual vision verification requires the configured loopback chat endpoint")
    model = os.environ.get("LOOM_AI_TEST_HISTORY_IMAGE_REUSE_MODEL", "qwen35-4b") if upstream else "history-image-reuse-fixture"
    with tempfile.TemporaryDirectory(prefix="loom-history-image-reuse-") as temp:
        run(Path(temp), sys.argv[1:], upstream, model)
    print("Verified historical image owner and exact PNG, explicit reapproval on the new route, measured generation parity, "
          "cold reopen, archived preview, and wrong digest rejection.")
