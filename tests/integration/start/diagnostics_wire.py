"""Audit the optional diagnostic sink with synthetic chat and private Qt profiles."""
import contextlib
import json
import os
import sqlite3
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

from loopback_audit import Audit, audit

MODEL = "PRIVATE-MODEL"
STATUSES = ("completed", "failed", "cancelled")
FIELDS = {"index", "status", "mode", "inherited", "retry", "approvalRequested", "approvalDenied", "toolFailure", "modelUsage"}


def require(value, message):
    if not value:
        raise AssertionError(message)


def check_export(root, name, expected):
    data = (root / f"{name}.json").read_bytes()
    document = json.loads(data)
    require(set(document) == {"schemaVersion", "truncated", "runs"} and document["schemaVersion"] == 1 and
            not document["truncated"] and [row["status"] for row in document["runs"]] == list(reversed(expected)),
            "Redacted export schema or lifecycle changed")
    require(b"PRIVATE-" not in data and b"127.0.0.1" not in data, "Export leaked prompt, result or route")
    for i, row in enumerate(document["runs"], 1):
        require(set(row) == FIELDS and row["index"] == i and row["mode"] == "direct" and not row["inherited"] and
                not any(row[key] for key in ("retry", "approvalRequested", "approvalDenied", "toolFailure")),
                "Unexpected diagnostic fields")
        usage = row["modelUsage"]
        if usage is not None:
            require(set(usage) == {"completedCalls", "reportedCalls", "inputTokens", "outputTokens", "totalTokens"}
                    and all(isinstance(item, str) and item.isdecimal() for item in usage.values()), "Unexpected model metadata")
    uri = (root / "history/history.sqlite3").as_uri() + "?mode=ro"
    with contextlib.closing(sqlite3.connect(uri, uri=True)) as db:
        rows = db.execute("""SELECT r.id, r.task, r.conversation, d.code FROM runs r
            JOIN run_diagnostic_codes_v1 d ON d.run=r.id
            WHERE NOT EXISTS(SELECT 1 FROM events WHERE run=r.id AND kind='branch_origin')
            ORDER BY r.rowid""").fetchall()
        require(len(rows) == len(expected) and all(value.encode() not in data for row in rows for value in row),
                "Export leaked an original identity or a correlation code")
        if name != "without-output":
            proof = json.loads((root / "trace.json").read_bytes())
            require(proof["codes"] == [row[3] for row in rows], "Displayed diagnostic codes changed from storage")


def run(exe, runtime, packages):
    exe, runtime, packages = (str(Path(p).resolve(strict=True)) for p in (exe, runtime, packages))
    release = threading.Event()

    def permitted(index, packet):
        require(index < 4 and stage == ("live" if index < 3 else "unavailable"), "Unexpected cold replay")
        prompt = "PRIVATE-PROMPT-" + STATUSES[index % 3]
        messages = [{"role": "user", "content": prompt}]
        if index in (1, 2):
            messages = [{"role": "user", "content": "PRIVATE-PROMPT-completed"},
                        {"role": "assistant", "content": "PRIVATE-ANSWER"}] + messages
        return packet == {"model": MODEL, "stream": True, "stream_options": {"include_usage": True}, "messages": messages}

    class Synthetic(Audit):
        def forward(self, index, payload):
            if index == 1:
                self.send_error(503, "PRIVATE-ERROR")
                return
            if index == 2:
                (root / "cancel-entered").touch(exist_ok=False)
                release.wait(35)
                return
            frame = {"choices": [{"index": 0, "delta": {"role": "assistant", "content": "PRIVATE-ANSWER"},
                                   "finish_reason": "stop"}]}
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.end_headers()
            self.wfile.write(b"data: " + json.dumps(frame).encode() + b"\n\ndata: [DONE]\n\n")

    def launch(phase):
        nonlocal stage
        stage = phase
        env = dict(os.environ, QT_QPA_PLATFORM="offscreen")
        for key in ("USERPROFILE", "APPDATA", "LOCALAPPDATA", "TEMP", "TMP"):
            env[key] = str(root)
        (root / "private-diagnostic-test").touch()
        try:
            subprocess.run([exe, runtime, packages, "--diagnostics-" + phase, MODEL, str(port), root.as_posix()],
                           cwd=root, env=env, check=True, timeout=40)
        finally:
            if phase == "live":
                release.set()

    stage = ""
    with audit(0, permitted, 4, Synthetic) as port:
        with tempfile.TemporaryDirectory(prefix="dg-") as trial:
            root = Path(trial).resolve()
            launch("live")
            check_export(root, "live", STATUSES)
            launch("cold")
            check_export(root, "cold", STATUSES)
        with tempfile.TemporaryDirectory(prefix="dg-") as trial:
            root = Path(trial).resolve()
            launch("unavailable")
            check_export(root, "without-output", STATUSES[:1])
    print("Scoped Session diagnostics, three terminal states, archived lookup and redacted exports verified. "
          "No-output chat succeeded.")


def history_locations(exe, runtime, packages):
    exe, runtime, packages = (str(Path(p).resolve(strict=True)) for p in (exe, runtime, packages))
    names = ("alpha", "beta", "explicit")

    def permitted(index, packet):
        return not cold and index < len(names) and names[index] == name and packet == {
            "model": MODEL, "stream": True, "stream_options": {"include_usage": True},
            "messages": [{"role": "user", "content": "PRIVATE-STORE-" + name}]}

    class Synthetic(Audit):
        def forward(self, index, payload):
            delta = {"role": "assistant", "content": "ANSWER-" + names[index]}
            event = {"choices": [{"index": 0, "delta": delta, "finish_reason": "stop"}]}
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.end_headers()
            self.wfile.write(b"data: " + json.dumps(event).encode() + b"\n\ndata: [DONE]\n\n")

    with tempfile.TemporaryDirectory(prefix="dg-") as trial, audit(0, permitted, 3, Synthetic) as port:
        root = Path(trial).resolve()
        (root / "private-diagnostic-test").touch()
        env = dict(os.environ, QT_QPA_PLATFORM="offscreen")
        for key in ("USERPROFILE", "APPDATA", "LOCALAPPDATA", "TEMP", "TMP"):
            env[key] = str(root)
        for name, cold in (("alpha", False), ("beta", False), ("alpha", True), ("beta", True),
                           ("explicit", False), ("explicit", True)):
            folder = root / ("beta" if name == "beta" else "alpha")
            folder.mkdir(exist_ok=True)
            stage = "--diagnostics-store-" + name + ("-cold" if cold else "")
            subprocess.run([exe, "--workspace=" + folder.as_posix(), runtime, packages, stage, MODEL, str(port),
                            root.as_posix()], cwd=root, env=env, timeout=40, check=True)
        dbs = list(root.rglob("history.sqlite3"))
        require(len(dbs) == 3 and root / "explicit/history.sqlite3" in dbs, "expected three independent databases")
    print("Two default workspaces and one explicit directory, three isolated answers, three silent restarts.")


if __name__ == "__main__":
    run(*sys.argv[1:])
    history_locations(*sys.argv[1:])
