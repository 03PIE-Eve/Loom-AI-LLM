"""Audit installed local history search across cold starts and real UI actions."""
import contextlib
import hashlib
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile

from local_wire_audit import AuditHandler, audit_model_calls


class RejectModelTraffic(AuditHandler):
    def do_GET(self):
        self.server.events.append(None)
        self.send_error(400, "Indexed history is local")

    do_HEAD = do_GET
    do_POST = do_GET


def history(root, mode):
    uri = (root / "history" / "history.sqlite3").as_uri()
    return contextlib.closing(sqlite3.connect(uri + "?mode=" + mode, uri=True))


def seed_history(root):
    # Bootstrap and validate the actual installed schema first, then seed only the closed fixture database.
    with history(root, "rw") as db, db:
        db.execute("PRAGMA foreign_keys=ON")
        db.executemany("INSERT INTO workspaces(id,name) VALUES(?,?)", [
            ("index-alpha", "Atlas research"), ("index-beta", "Basin research"),
        ])
        db.executemany("INSERT INTO conversations(id,title,workspace,archived) VALUES(?,?,?,?)", [
            ("indexed-strong", "Original frequency fixture", "index-alpha", 0),
            ("indexed-recent", "Recent retry fixture", "index-alpha", 0),
            ("indexed-other", "Other group fixture", "index-beta", 0),
            ("indexed-archive", "Archived fixture", "index-alpha", 1),
        ])
        db.executemany("""INSERT INTO tasks (id,conversation,prompt,provider,model,endpoint,mode)
            VALUES(?,?,?,'replay','fixture','local:replay','direct')""", [
            ("strong-task", "indexed-strong", "Which source had the highest frequency?"),
            ("recent-task", "indexed-recent", "Record the cedarforest occurrence."),
            ("other-task", "indexed-other", "What appears in the other workspace?"),
            ("archive-task", "indexed-archive", "What is in the archived notebook?"),
        ])
        db.executemany("INSERT INTO runs(id,task,conversation,attempt,status,text) VALUES(?,?,?,?,?,?)", [
            ("ranked-answer", "strong-task", "indexed-strong", "strong-attempt", "completed",
             "Blue fixture answer 蓝色 100%_? " + "cedarforest " * 20),
            ("recent-first-run", "recent-task", "indexed-recent", "recent-attempt", "failed", "hiddenfixture fault"),
            ("recent-retry", "recent-task", "indexed-recent", "retry-attempt", "completed", "Routine finished."),
            ("other-workspace-run", "other-task", "indexed-other", "other-attempt", "completed", "Other cedarforest note."),
            ("archived-run", "archive-task", "indexed-archive", "archive-attempt", "completed", "Archived cedarforest note."),
        ])
        content = b"hiddenfixture attachment"
        db.execute("""INSERT INTO materials(task,id,name,content,sha256,allow_send,approved_endpoint)
            VALUES('recent-task','fixture-material','hiddenfixture.md',?,?,0,'')""",
                   (content, hashlib.sha256(content).hexdigest().encode("ascii")))
        db.execute("INSERT INTO events(run,kind,text) VALUES('recent-retry','tool_failed','hiddenfixture tool event')")


def canonical_snapshot(root):
    with history(root, "ro") as db:
        return db.execute("PRAGMA user_version").fetchone(), list(db.iterdump())


def history_files(root):
    path = root / "history"
    return {entry.relative_to(path) for entry in path.rglob("*")}


def exercise(root, arguments, endpoint):
    env = dict(os.environ, LOOM_AI_INDEXED_HISTORY_TRIAL=str(root), LOOM_AI_VLLM_ENDPOINT=endpoint,
               LOOM_AI_VLLM_MODEL="indexed-history-fixture")

    def phase(name):
        subprocess.run([*arguments, "indexed-history-" + name], check=True, timeout=39, env=env)

    phase("init")
    seed_history(root)
    snapshot = canonical_snapshot(root)
    files = history_files(root)
    for name in ("search", "reopen", "disabled"):
        phase(name)
        if canonical_snapshot(root) != snapshot:
            raise AssertionError("A search phase changed the authoritative history schema or rows")
        if history_files(root) != files:
            raise AssertionError("A search phase left an unexpected persistent history artifact")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="loom-indexed-history-") as temp, \
            audit_model_calls(lambda _: None, RejectModelTraffic, upstream=False) as (endpoint, events):
        exercise(Path(temp), sys.argv[1:], endpoint)
        if events:
            raise AssertionError(f"Indexed history sent {len(events)} unexpected model requests")
    print("Installed indexed history verified ranking, literal fallback, result navigation, private-data exclusion, "
          "workspace and archive scope, persisted on/off, and no input to the model or persistent index files.")
