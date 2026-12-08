"""Mutate a synthetic workspace only after the installed review baseline and audit the model wire."""
import contextlib
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile

from local_wire_audit import audit_model_calls


FIRST = "What is thirteen squared? Answer with digits only."
FOLLOWUP = "What is six times seven? Answer with digits only."
KEEP, BEFORE, AFTER = "REVIEW_PRIVATE_KEEP", "REVIEW_PRIVATE_BEFORE", "REVIEW_PRIVATE_AFTER"
NEW_A, NEW_B, GONE = "REVIEW_PRIVATE_NEW_A", "REVIEW_PRIVATE_NEW_B", "REVIEW_PRIVATE_GONE"
CHANGES = [
    dict(path="notes/entry.md", kind="modified", added=1, removed=1,
         lines=[f"2\t\t- {BEFORE}", f"\t2\t+ {AFTER}"]),
    dict(path="arrival.txt", kind="added", added=2, removed=0, lines=[f"\t1\t+ {NEW_A}", f"\t2\t+ {NEW_B}"]),
    dict(path="departure.txt", kind="removed", added=0, removed=1, lines=[f"1\t\t- {GONE}"]),
]


def write_fixture(root):
    (root / "records/notes").mkdir(parents=True)
    (root / "records/notes/entry.md").write_bytes(f"{KEEP}\n{BEFORE}\n{KEEP}".encode())
    (root / "records/departure.txt").write_bytes(GONE.encode())
    (root / "records/unchanged.md").write_bytes(b"REVIEW_PRIVATE_STABLE")
    (root / "neighbor.txt").write_bytes(b"REVIEW_PRIVATE_OUTSIDE")
    (root / "review.json").write_text(json.dumps(dict(changes=CHANGES, first=FIRST, followup=FOLLOWUP)), encoding="utf-8")


def history(root):
    uri = (root / "history/history.sqlite3").as_uri() + "?mode=ro"
    return contextlib.closing(sqlite3.connect(uri, uri=True))


def classify(root, packet):
    user = lambda text: {"role": "user", "content": text}
    shape = {"model": os.environ.get("LOOM_AI_VLLM_MODEL") or "qwen35-4b",
             "stream": True, "stream_options": {"include_usage": True}, "messages": [user(FIRST)]}
    if packet == shape and not (root / "records/arrival.txt").exists():
        (root / "records/arrival.txt").write_bytes(f"{NEW_A}\n{NEW_B}".encode())
        (root / "records/notes/entry.md").write_bytes(f"{KEEP}\n{AFTER}\n{KEEP}".encode())
        (root / "records/departure.txt").unlink()
        (root / "neighbor.txt").write_bytes(b"REVIEW_PRIVATE_CHANGED_OUTSIDE")
        return "review-turn"
    shape["messages"] += [{"role": "assistant", "content": "169"}, user(FOLLOWUP)]
    if packet == shape:
        (root / "records/notes/entry.md").write_bytes(b"REVIEW_PRIVATE_AFTER_REVIEW")
        (root / "records/followup.txt").write_bytes(b"REVIEW_PRIVATE_UNTRACKED_TURN")
        return "ordinary-followup"
    return None


def check_history(root):
    with history(root) as db:
        runs = db.execute("""SELECT runs.id, runs.status, tasks.prompt, runs.conversation
                             FROM runs JOIN tasks ON tasks.id=runs.task ORDER BY runs.rowid""").fetchall()
        if len(runs) != 2 or [r[1:3] for r in runs] != [("completed", FIRST), ("completed", FOLLOWUP)] or runs[0][3] != runs[1][3]:
            raise AssertionError("expected one reviewed answer and one normal follow-up in the same conversation")
        rows = db.execute("SELECT run,kind,text FROM events WHERE kind LIKE 'workspace_review%' ORDER BY seq").fetchall()
        if [(r[0], r[1]) for r in rows] != [(runs[0][0], "workspace_review_requested"), (runs[0][0], "workspace_review")]:
            raise AssertionError("expected only review request and completion on the opted-in turn")
        report = json.loads(rows[1][2])
        expected = [{**{k: v for k, v in change.items() if k != "lines"}, "truncated": False} for change in CHANGES]
        if (rows[0][2] or set(report) != {"files", "state", "startedAtUtcMs", "endedAtUtcMs"}
                or report["state"] != "complete" or report["endedAtUtcMs"] < report["startedAtUtcMs"]
                or sorted(report["files"], key=lambda e: e["path"]) != sorted(expected, key=lambda e: e["path"])):
            raise AssertionError(f"wrong durable metadata for the three captured changes: {report}")
        marker = "REVIEW_PRIVATE_"
        hex_marker = marker.encode().hex().upper()
        if (db.execute("SELECT COUNT(*) FROM materials").fetchone()[0] or
                any(marker in line or hex_marker in line.upper() for line in db.iterdump())):
            raise AssertionError("review created material or retained private file text in SQLite")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="loom-review-") as temp:
        root = Path(temp)
        write_fixture(root)
        with audit_model_calls(lambda packet: classify(root, packet)) as (endpoint, events):
            env = dict(os.environ, LOOM_AI_WORKSPACE_REVIEW_TRIAL=temp, LOOM_AI_VLLM_ENDPOINT=endpoint,
                       LOOM_AI_TEST_FILES_PACKAGE=sys.argv[1], LOOM_AI_TEST_REVIEW_PRIOR_FILES=sys.argv[2])
            subprocess.run([*sys.argv[3:], "live-workspace-review"], env=env, timeout=185, check=True)
            if events != ["review-turn", "ordinary-followup"]:
                raise AssertionError(f"unexpected model calls during installed workspace review: {events}")
        check_history(root)
    print("Three relative changes, signed line numbers and cold metadata verified. Two direct WSL calls, no file contents sent.")
