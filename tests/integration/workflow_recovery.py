"""Verify recovery across installed host processes with an isolated loopback model endpoint."""
import contextlib
import hashlib
import http.client
import json
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlsplit


class Relay(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        gate = self.server
        payload = self.rfile.read(int(self.headers["Content-Length"]))
        gate.requests.append(gate.phase)
        if self.path != "/v1/chat/completions" or b"62483710952" not in payload:
            self.send_error(400)
            return
        if gate.phase == "workflow-crash":
            (gate.workspace / "summary-entered").touch()
            gate.released.wait(35)
            return
        if gate.phase != "workflow-retry":
            self.send_error(503)
            return
        upstream = gate.upstream
        connection = http.client.HTTPConnection(upstream.hostname, upstream.port, timeout=65)
        try:
            headers = {"Content-Type": "application/json", "Accept": "text/event-stream"}
            connection.request("POST", upstream.path, payload, headers)
            result = connection.getresponse()
            self.send_response(result.status)
            self.send_header("Content-Type", result.getheader("Content-Type", "text/event-stream"))
            self.end_headers()
            while chunk := result.readline():
                self.wfile.write(chunk)
                self.wfile.flush()
        finally:
            connection.close()


def only_file(directory):
    files = list(directory.glob("*.json"))
    if len(files) != 1:
        raise AssertionError(f"expected one journal file in {directory.name}, found {len(files)}")
    return files[0]


def history(root):
    # All host processes have exited. SQLite may need to roll back a hot journal
    # before reading. Inspect a copy so the next host sees the exact crash state.
    with tempfile.TemporaryDirectory(prefix="loom-history-copy-") as scratch:
        snapshot = Path(scratch) / "history.sqlite3"
        source = root / "history" / snapshot.name
        shutil.copyfile(source, snapshot)
        for suffix in ("-journal", "-wal"):
            journal = source.with_name(source.name + suffix)
            if journal.is_file():
                shutil.copyfile(journal, snapshot.parent / journal.name)
        with contextlib.closing(sqlite3.connect(snapshot.as_uri() + "?mode=rw", uri=True)) as db:
            runs = db.execute("SELECT task,id,status FROM runs ORDER BY rowid").fetchall()
            events = db.execute("SELECT run,update_id,kind FROM events ORDER BY seq").fetchall()
        return runs, events


def test(exe, inputs, root, gate):
    def run(phase, workspace):
        workspace.mkdir(exist_ok=True)
        gate.phase = phase
        gate.workspace = workspace
        env = dict(os.environ, LOOM_AI_WORKFLOW_TRIAL=str(workspace),
                   LOOM_AI_VLLM_ENDPOINT=f"http://127.0.0.1:{gate.server_port}/v1/chat/completions")
        subprocess.run([exe, *inputs, phase], env=env, check=True, timeout=120)

    # The test host derives its Qt application identity from the last directory
    # component. Give each trial a unique identity as well as a unique path.
    denied = Path(tempfile.mkdtemp(prefix="denied-", dir=root))
    run("workflow-deny", denied)
    deny = json.loads(only_file(denied / "journal").read_bytes())
    assert deny["status"] == "denied" and not deny["ownerCheckout"] and not deny["harnessApproved"]
    assert "resultSha256" not in deny and not gate.requests
    _, rejected = history(denied)
    assert not any(event[2] == "tool_completed" or event[1] == "workflow.summary.started" for event in rejected)

    trial = Path(tempfile.mkdtemp(prefix="recovery-", dir=root))
    run("workflow-crash", trial)
    gate.released.set()
    entry = only_file(trial / "journal")
    original = entry.read_bytes()
    digest = hashlib.sha256(b"Verification code: 62483710952.\n").hexdigest()
    receipt = json.loads(original)
    assert receipt["status"] == "completed" and receipt["harnessApproved"] and receipt["ownerCheckout"]
    assert receipt["resultSha256"] == receipt["snapshotSha256"] == digest
    assert receipt["references"] == [receipt["materialId"]] and b"62483710952" not in original
    tasks, _ = history(trial)
    assert len(tasks) == 1 and tasks[0][1] == receipt["run"] and tasks[0][2] == "running"
    checkpoint = only_file(trial / "workflows")
    assert json.loads(checkpoint.read_bytes())["task"] == tasks[0][0]
    assert gate.requests == ["workflow-crash"]

    # No live writer while altering the private test fixture. The new process
    # must reconcile this same task before permitting a second model request.
    entry.write_bytes(b'{"incomplete":')
    run("workflow-unknown", trial)
    assert only_file(trial / "journal") == entry and entry.read_bytes() == b'{"incomplete":'
    assert gate.requests == ["workflow-crash"]
    entry.write_bytes(original)
    run("workflow-retry", trial)
    assert gate.requests == ["workflow-crash", "workflow-retry"]
    assert only_file(trial / "journal") == entry and entry.read_bytes() == original
    assert only_file(trial / "workflows") == checkpoint
    rows, events = history(trial)
    assert len(rows) == 3 and len({row[0] for row in rows}) == 1 and len({row[1] for row in rows}) == 3
    assert [row[2] for row in rows] == ["interrupted", "failed", "completed"]
    first, unknown, final = [row[1] for row in rows]
    for kind in ("approval_requested", "decision_allowed", "tool_completed"):
        assert [run_id for run_id, _, event_kind in events if event_kind == kind] == [first]
    assert not any(i == unknown and event == "workflow.summary.started" for i, event, _ in events)
    final_steps = [event for i, event, _ in events if i == final and event and event.startswith("workflow.")]
    assert final_steps == ["workflow.read.reused", "workflow.summary.started", "workflow.summary.completed"], final_steps
    assert any(i == final and kind == "reference" for i, _, kind in events)
    print("Three distinct Runs for one task; one receipt, one material dispatch, one completed summary.")


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("Workflow acceptance needs Python assertions enabled")
    url = urlsplit(os.environ.get("LOOM_AI_VLLM_ENDPOINT") or "http://127.0.0.1:8000/v1/chat/completions")
    if url.scheme != "http" or url.hostname not in ("127.0.0.1", "localhost", "::1") or url.username or url.password:
        raise ValueError("Recovery acceptance requires the local WSL HTTP vLLM endpoint")
    with tempfile.TemporaryDirectory(prefix="loom-workflow-") as temp, ThreadingHTTPServer(("127.0.0.1", 0), Relay) as gate:
        gate.upstream = url
        gate.requests = []
        gate.released = threading.Event()
        worker = threading.Thread(target=gate.serve_forever, daemon=True)
        worker.start()
        try:
            test(sys.argv[1], sys.argv[2:], Path(temp), gate)
        finally:
            gate.released.set()
            gate.shutdown()
            worker.join()
