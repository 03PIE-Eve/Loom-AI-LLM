"""Forward only the three expected test prompts to the local vLLM server."""
import contextlib
import http.client
import json
import sqlite3
import subprocess
import sys
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path


FIRST = "What is nine squared? Answer with digits only."
FOLLOWUP = "What is thirteen plus thirteen? Answer with digits only."
QUESTION = "Reply with only the verification number from the selected file."
REVISION = "Field notes\nAppendix\nSelected record\nJuniperTrail verification number 84627019.\n"
# The local confirmation identifies the directory. Only the basename crosses
# the model boundary and enters the saved material metadata.
FILE = "entry.md"


def expected_calls(model):
    first = {"role": "user", "content": FIRST}
    sequences = [
        [first],
        [first, {"role": "assistant", "content": "81"}, {"role": "user", "content": FOLLOWUP}],
        [{"role": "user", "content": f"{QUESTION}\n\n[{FILE}]\n{REVISION}"}],
    ]
    return [{"model": model, "stream": True, "stream_options": {"include_usage": True}, "messages": seq}
            for seq in sequences]


class Audit(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        server = self.server
        index = len(server.events)
        server.events.append(False)
        payload = self.rfile.read(int(self.headers["Content-Length"]))
        if (self.path != "/v1/chat/completions" or index >= len(server.expected)
                or json.loads(payload) != server.expected[index]
                or not (server.root / f"permit-{index}").is_file()):
            self.send_error(400, "Unexpected request during file-panel verification")
            return
        server.events[index] = True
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


def check_history(root):
    uri = (root / "history/history.sqlite3").as_uri() + "?mode=ro"
    with contextlib.closing(sqlite3.connect(uri, uri=True)) as db:
        turns = db.execute("""SELECT tasks.prompt, runs.conversation, runs.status FROM runs
                              JOIN tasks ON tasks.id=runs.task ORDER BY runs.rowid""").fetchall()
        if ([row[0] for row in turns] != [FIRST, FOLLOWUP, QUESTION]
                or any(row[2] != "completed" for row in turns)
                or turns[0][1] != turns[1][1] or turns[2][1] == turns[0][1]):
            raise AssertionError("File panel changed the number or owners of the three expected answers")
        attached = db.execute("SELECT name, content FROM materials").fetchall()
        if attached != [(FILE, REVISION.encode())]:
            raise AssertionError("Only the explicitly approved revision should be persisted as a material")
        forbidden = ["MEDIA_PRIVATE_MARKDOWN", "swatches.png", "document.pdf", "notes.md",
                     "%PDF-", "OLD_PRIVATE_339", "NEIGHBOR_PRIVATE_339"]
        forbidden += [marker.encode().hex().upper() for marker in forbidden]
        if any(marker in line for line in db.iterdump() for marker in forbidden):
            raise AssertionError("Local previews or unapproved file revisions entered the conversation history")


def run(exe, runtime, packages, model, port):
    with tempfile.TemporaryDirectory(prefix="loom-file-panel-") as trial, HTTPServer(("127.0.0.1", 0), Audit) as server:
        root = Path(trial)
        records = root / "records"
        (records / "north").mkdir(parents=True)
        (records / "south").mkdir()
        (records / "north" / FILE).write_bytes(b"Field notes\nInitial entry\nJuniperTrail OLD_PRIVATE_339\n")
        (records / "south/entry.md").write_bytes(b"South records\nJuniperTrail NEIGHBOR_PRIVATE_339\n")
        (root / "revised.md").write_bytes(REVISION.encode())
        server.upstream = int(port)
        server.events = []
        server.expected = expected_calls(model)
        server.root = root
        worker = threading.Thread(target=server.serve_forever, daemon=True)
        worker.start()
        try:
            for stage in ("--file-panel", "--reopen-file-panel"):
                subprocess.run([exe, runtime, packages, stage, model, str(server.server_port), trial],
                               check=True, timeout=225 if stage == "--file-panel" else 45)
        finally:
            server.shutdown()
            worker.join()
        if server.events != [True, True, True]:
            raise AssertionError(f"Unexpected loopback call sequence: {server.events}")
        check_history(root)
        print("Only two direct prompts and the approved revision reached vLLM. No local preview entered history.")


if __name__ == "__main__":
    run(*sys.argv[1:])
