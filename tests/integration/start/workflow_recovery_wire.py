"""Synthetic summary recovery in private test-host processes. No upstream server."""
import contextlib
import hashlib
import json
import os
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

from loopback_audit import Audit, audit


MODEL = "synthetic-workflow"
FILE = "workflow-note.txt"
NOTE = "Synthetic reference number 62483710952."
DIGEST = hashlib.sha256(NOTE.encode()).hexdigest()
PROMPT = "Summarize the note. Include its reference number."
SYSTEM = ("Summarize the selected material for the user's request. "
          "Use the attached snapshot as source material. Respond in the user's language.")
ANSWER = "Recovered reference 62483710952."
DAMAGE = b'{"incomplete":'


def require(value, reason):
    if not value:
        raise AssertionError(reason)


def single(directory):
    entries = list(directory.glob("*.json"))
    require(len(entries) == 1, f"Expected one file in {directory.name}, got {len(entries)}")
    return entries[0]


def history(root, statuses):
    # Open a copy after the host has exited. Recovery of a hot journal by the
    # inspector must not modify the state observed by the next test process.
    source = root / "history/history.sqlite3"
    with tempfile.TemporaryDirectory(dir=root) as trial:
        for suffix in ("", "-journal", "-wal"):
            item = source.with_name(source.name + suffix)
            if item.is_file():
                shutil.copyfile(item, Path(trial) / item.name)
        with contextlib.closing(sqlite3.connect(Path(trial) / source.name)) as db:
            runs = db.execute("SELECT task,id,status,attempt,text FROM runs ORDER BY rowid").fetchall()
            require([row[2] for row in runs] == statuses and len({r[0] for r in runs}) == 1 and
                    len({r[1] for r in runs}) == len(runs) == len({r[3] for r in runs}),
                    f"Expected one task, fresh attempts and statuses {statuses}, observed {[r[2] for r in runs]}")
            require(db.execute("SELECT id,prompt,model,preset FROM tasks").fetchall() ==
                    [(runs[0][0], PROMPT, MODEL, "material-workflow")], "Changed workflow input")
            material, = db.execute("SELECT id,task,name,content FROM materials").fetchall()
            require(material[1:] == (runs[0][0], FILE, NOTE.encode()), "Original snapshot changed")
            events = db.execute("SELECT run,update_id,kind FROM events ORDER BY seq").fetchall()
            require(not any("PRIVATE_WORKFLOW_DRAFT_807" in line for line in db.iterdump()), "Draft leaked into history")
            return runs, events, material[0]


def run(exe, runtime, packages):
    exe, runtime, packages = (str(Path(p).resolve(strict=True)) for p in (exe, runtime, packages))
    release = threading.Event()
    requests = []

    def permitted(index, packet):
        require(index == len(requests) and index < 2, "Extra summary request")
        phase, marker = [("crash", "read-approved"), ("resume", "recovery-confirmed")][index]
        require(stage == phase and (root / marker).is_file(), "Summary request without explicit approval")
        require(packet == {"model": MODEL, "stream": True, "stream_options": {"include_usage": True},
                           "messages": [{"role": "system", "content": SYSTEM},
                                        {"role": "user", "content": f"{PROMPT}\n\n[{FILE}]\n{NOTE}"}]},
                "Unexpected request scope, history, tools or model")
        requests.append(stage)
        return True

    class Synthetic(Audit):
        def forward(self, index, payload):
            if index == 0:
                (root / "summary-entered").touch(exist_ok=False)
                release.wait(40)
                return
            response = {"choices": [{"index": 0, "delta": {"role": "assistant", "content": ANSWER},
                                     "finish_reason": "stop"}]}
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.end_headers()
            self.wfile.write(b"data: " + json.dumps(response).encode() + b"\n\ndata: [DONE]\n\n")

    def launch(phase):
        nonlocal stage
        stage = phase
        if phase in ("deny", "crash"):
            (root / "private-workflow-test").touch(exist_ok=False)
            (root / FILE).write_bytes(NOTE.encode())
        env = dict(os.environ, QT_QPA_PLATFORM="offscreen")
        for key in ("USERPROFILE", "APPDATA", "LOCALAPPDATA", "TEMP", "TMP"):
            env[key] = str(root)
        args = [exe, runtime, packages, "--workflow-recovery-" + phase, MODEL, str(port), root.as_posix()]
        try:
            child = subprocess.run(args, cwd=root, env=env, timeout=40)
            require(child.returncode == (86 if phase == "crash" else 0),
                    f"Unexpected isolated host exit at {phase}: {child.returncode}")
        finally:
            if phase == "crash":
                release.set()

    stage = ""
    with audit(0, permitted, 2, Synthetic) as port:
        with tempfile.TemporaryDirectory(prefix="wf-") as denied:
            root = Path(denied).resolve()
            launch("deny")
            receipt = json.loads(single(root / "journal").read_bytes())
            require(receipt["status"] == "denied" and not receipt["harnessApproved"] and
                    not receipt["ownerCheckout"] and not requests, "Denial allowed a read")
            with contextlib.closing(sqlite3.connect((root / "history/history.sqlite3").as_uri() + "?mode=ro", uri=True)) as db:
                denied_events = db.execute("SELECT update_id,kind FROM events ORDER BY seq").fetchall()
                require(sum(kind == "decision_denied" for _, kind in denied_events) == 1 and
                        not any(kind == "tool_completed" or event == "workflow.summary.started"
                                for event, kind in denied_events), "Denial did not suppress reading and summarizing")
        with tempfile.TemporaryDirectory(prefix="wf-") as trial:
            root = Path(trial).resolve()
            launch("crash")
            require(requests == ["crash"], "Did not interrupt an outstanding summary")
            (root / FILE).unlink()
            entry = single(root / "journal")
            original = entry.read_bytes()
            receipt = json.loads(original)
            rows, _, material = history(root, ["running"])
            task, first = rows[0][:2]
            checkpoint = single(root / "workflows")
            stored = json.loads(checkpoint.read_bytes())
            require(receipt["status"] == "completed" and receipt["run"] == first and
                    receipt["harnessApproved"] and receipt["ownerCheckout"] and receipt["action"] == "workflow-read"
                    and receipt["resultSha256"] == receipt["snapshotSha256"] == DIGEST and
                    receipt["references"] == [material] and receipt["materialId"] == material and NOTE.encode() not in original,
                    "Read receipt does not identify the original completed read")
            require(stored["task"] == task and stored["material"] == material and stored["snapshot"] == DIGEST and
                    stored["receipt"] == {"run": first, "action": "workflow-read", "result": DIGEST, "observed": True},
                    "Agent checkpoint does not identify the original read")
            entry.write_bytes(DAMAGE)
            launch("unknown")
            require(requests == ["crash"] and single(root / "journal") == entry and entry.read_bytes() == DAMAGE,
                    "Damaged receipt authorized another request or was replaced")
            previous, events, _ = history(root, ["interrupted", "failed"])
            require(not any(run == previous[-1][1] and step == "workflow.summary.started" for run, step, _ in events),
                    "Started a summary with a damaged receipt")
            entry.write_bytes(original)
            launch("resume")
            final, events, _ = history(root, ["interrupted", "failed", "completed"])
            require(previous == final[:2] and final[-1][-1] == ANSWER and final[0][1] == first and final[0][0] == task,
                    "Recovery rewrote a previous run or returned a different summary")
            for kind in ("approval_requested", "decision_allowed", "tool_completed"):
                require([row[0] for row in events if row[2] == kind] == [first], "Repeated or missing read event: " + kind)
            last = final[-1][1]
            steps = [step for run, step, _ in events if run == last and step and step.startswith("workflow.")]
            require(steps == ["workflow.read.reused", "workflow.summary.started", "workflow.summary.completed"],
                    f"Unexpected recovery steps {steps}")
            require(any(run == last and kind == "reference" for run, _, kind in events), "Summary lost its material reference")
            launch("cold")
            require(history(root, ["interrupted", "failed", "completed"]) == (final, events, material) and
                    single(root / "journal") == entry and entry.read_bytes() == original and
                    single(root / "workflows") == checkpoint and requests == ["crash", "resume"],
                    "Cold open replayed the workflow or changed source evidence")
    print("One denied workflow. One interrupted task, three runs, one read receipt, one recovered summary. Silent reopen.")


if __name__ == "__main__":
    run(*sys.argv[1:])
