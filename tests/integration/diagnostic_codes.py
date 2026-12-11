"""Verify installed diagnostic output and cold history with only an isolated model fixture."""
import contextlib
import hashlib
import json
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import time

from local_wire_audit import AuditHandler, audit_model_calls


MODEL = "diagnostic-fixture"
CASES = {
    "PRIVATE-PROMPT-FIRST": "first",
    "PRIVATE-PROMPT-FAILED": "failed",
    "PRIVATE-PROMPT-CANCELLED": "cancelled",
    "PRIVATE-PROMPT-OTHER": "other",
    "PRIVATE-PROMPT-FALLBACK": "fallback",
}


def classifier(packet):
    messages = packet.get("messages", [])
    if packet.get("model") != MODEL or packet.get("stream") is not True or not messages:
        return None
    last = messages[-1]
    content = last.get("content")
    return CASES.get(content) if last.get("role") == "user" and isinstance(content, str) else None


def model_handler(root):
    class Responses(AuditHandler):
        def forward(self, event, _payload):
            if event == "failed":
                self.send_error(500, "PRIVATE-PROVIDER-FAILURE-DETAIL")
                return
            if event in ("first", "cancelled"):
                (root / (event + "-held")).touch()
                deadline = time.monotonic() + 22
                while not (root / (event + "-release")).exists():
                    if time.monotonic() > deadline:
                        self.send_error(500, "The isolated diagnostics fixture did not release the held request")
                        return
                    time.sleep(0.02)
            text = "PRIVATE-ANSWER-" + event.upper()
            choice = {"index": 0, "delta": {"content": text}, "finish_reason": "stop"}
            data = f"data: {json.dumps({'choices': [choice]})}\n\ndata: [DONE]\n\n".encode()
            try:
                self.send_response(200)
                self.send_header("Content-Type", "text/event-stream")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)
            except (BrokenPipeError, ConnectionResetError):
                if event != "cancelled":
                    raise

    return Responses


def database(root, mode):
    uri = (root / "history" / "history.sqlite3").as_uri()
    return contextlib.closing(sqlite3.connect(uri + "?mode=" + mode, uri=True))


def seed_legacy(root, endpoint):
    with database(root, "rw") as db, db:
        db.execute("PRAGMA foreign_keys=ON")
        for name in ("MAIN", "OTHER"):
            conversation = "PRIVATE-CONVERSATION-ID-" + name
            task = "PRIVATE-LEGACY-TASK-" + name
            run = "PRIVATE-LEGACY-RUN-" + name
            prompt = "PRIVATE-LEGACY-PROMPT-" + name
            answer = "PRIVATE-LEGACY-ANSWER-" + name
            db.execute("INSERT INTO conversations(id,title) VALUES(?,?)", (conversation, "PRIVATE-TITLE-" + name))
            db.execute("""INSERT INTO tasks(id,conversation,prompt,provider,model,endpoint,mode)
                VALUES(?,?,?,'vllm',?,?,'direct')""", (task, conversation, prompt, MODEL, endpoint))
            db.execute("INSERT INTO runs(id,task,conversation,attempt,status,text) VALUES(?,?,?,?,'completed',?)",
                       (run, task, conversation, run + "-attempt", answer))
            db.execute("INSERT INTO admissions(conversation,request_key,fingerprint,run) VALUES(?,?,?,?)",
                       (conversation, run + "-request", hashlib.sha256(run.encode()).digest(), run))
            db.execute("INSERT INTO events(run,kind,text) VALUES(?,'completed',?)", (run, answer))


def snapshot(root):
    with database(root, "ro") as db:
        return list(db.iterdump())


def exercise(root, arguments, endpoint):
    package = Path(arguments[2])
    digest = hashlib.sha256(package.read_bytes()).hexdigest()
    expected = os.environ.get("LOOM_AI_DIAGNOSTIC_CODES_PACKAGE_SHA256", digest)
    if digest != expected.strip().lower():
        raise AssertionError("Diagnostics did not receive the expected candidate archive")
    env = dict(os.environ, LOOM_AI_DIAGNOSTIC_CODES_TRIAL=str(root), LOOM_AI_VLLM_ENDPOINT=endpoint,
               LOOM_AI_VLLM_MODEL=MODEL)

    def phase(name):
        result = subprocess.run([*arguments, "diagnostic-codes-" + name], env=env, timeout=49, capture_output=True)
        sys.stdout.buffer.write(result.stdout)
        sys.stderr.buffer.write(result.stderr)
        sys.stdout.flush()
        sys.stderr.flush()
        result.check_returncode()
        if name in ("init", "no-output") and ("org.loom.ai.llm " + digest).encode("ascii") not in result.stdout.splitlines():
            raise AssertionError("The installed diagnostics archive digest differs from the candidate")

    phase("init")
    seed_legacy(root, endpoint)
    phase("live")
    prior = snapshot(root)
    phase("reopen")
    if snapshot(root) != prior:
        raise AssertionError("Cold diagnostics or output search modified authoritative history")
    live_export = (root / "diagnostics-live.json").read_bytes()
    if (root / "diagnostics-cold.json").read_bytes() != live_export:
        raise AssertionError("Cold diagnostics export changed the original redacted JSON")
    for code in json.loads((root / "diagnostic-codes-proof.json").read_text(encoding="utf-8"))["codes"]:
        if code.encode("ascii") in live_export:
            raise AssertionError("A run code entered the version 1 JSON export")
    phase("no-output")
    if hashlib.sha256(package.read_bytes()).hexdigest() != digest:
        raise AssertionError("The candidate changed during diagnostics acceptance")
    evidence = Path(arguments[-1])
    shutil.copyfile(root / "diagnostics-cold.json", evidence / "redacted-diagnostics.json")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="loom-diagnostic-codes-") as temp:
        root = Path(temp)
        with audit_model_calls(classifier, model_handler(root), upstream=False) as (endpoint, events):
            exercise(root, sys.argv[1:], endpoint)
            if events != list(CASES.values()):
                raise AssertionError(f"Unexpected model traffic from diagnostics: {events}")
    print("Installed diagnostics verified the public output and cold Ela archive search, redacted v1 JSON, active and "
          "archived codes, stale scope closure, and direct Q&A and clipboard without the output port.")
