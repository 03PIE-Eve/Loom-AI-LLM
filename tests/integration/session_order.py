"""Verify session ordering against the installed LLM and its actual history schema."""
import contextlib
import hashlib
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile

from local_wire_audit import RejectModelTraffic, audit_model_calls


def history(root, mode):
    uri = (root / "history" / "history.sqlite3").as_uri()
    return contextlib.closing(sqlite3.connect(uri + "?mode=" + mode, uri=True))


def add_run(db, conversation, run, task, status="completed", admitted=True):
    db.execute("INSERT INTO runs(id,task,conversation,attempt,status,text) VALUES(?,?,?,?,?,?)",
               (run, task, conversation, run + "-attempt", status, "Synthetic answer " + run))
    if admitted:
        db.execute("INSERT INTO admissions(conversation,request_key,fingerprint,run) VALUES(?,?,?,?)",
                   (conversation, run + "-request", ("fixture:" + run).encode("ascii"), run))


def add_question(db, conversation, name, status="completed", admitted=True, mode="direct"):
    task = name + "-task"
    db.execute("""INSERT INTO tasks(id,conversation,prompt,provider,model,endpoint,mode)
        VALUES(?,?,?,'replay','fixture','local:replay',?)""", (task, conversation, "Synthetic prompt " + name, mode))
    add_run(db, conversation, name, task, status, admitted)


def seed_history(root):
    with history(root, "rw") as db, db:
        db.execute("PRAGMA foreign_keys=ON")
        db.executemany("INSERT INTO workspaces(id,name) VALUES(?,?)", [
            ("order-alpha", "Alpha ordering"), ("order-beta", "Beta ordering"),
        ])
        db.executemany("INSERT INTO conversations(id,title,workspace,pinned,archived) VALUES(?,?,?,?,?)", [
            ("order-old", "Switchable old", "order-alpha", 0, 0),
            ("order-pin", "Early pinned", "order-alpha", 1, 0),
            ("order-retry", "Older retry", "order-alpha", 0, 0),
            ("order-archive-old", "Older archive", "order-alpha", 0, 1),
            ("order-beta-early", "Early Beta", "order-beta", 0, 0),
            ("order-new", "Switchable new", "order-alpha", 0, 0),
            ("order-archive-new", "Newer archive", "order-beta", 0, 1),
            ("order-filler", "Hidden by title search", "order-alpha", 0, 0),
            ("order-beta-recent", "Recent Beta", "order-beta", 0, 0),
            ("order-fork", "A branch of the old conversation", "order-alpha", 0, 0),
        ])
        for conversation in ("order-old", "order-pin", "order-retry", "order-archive-old", "order-beta-early",
                             "order-new", "order-archive-new", "order-filler"):
            add_question(db, conversation, conversation + "-first",
                         status="failed" if conversation == "order-retry" else "completed")
        # Keep the old catalog entry and admit a real new question to it.
        add_question(db, "order-old", "order-old-asked-again", mode="agent")
        add_question(db, "order-beta-recent", "order-beta-recent-first")
        # A later retry and a cloned question must leave the original user prompt ordering intact.
        add_run(db, "order-retry", "order-retry-second", "order-retry-first-task")
        add_question(db, "order-fork", "order-fork-copy", admitted=False)
        db.execute("UPDATE conversations SET source_run='order-old-first' WHERE id='order-fork'")
        db.execute("INSERT INTO events(run,kind,text) VALUES('order-fork-copy','branch_origin','order-old-first')")


def snapshot(root):
    with history(root, "ro") as db:
        return list(db.iterdump()), db.execute("PRAGMA user_version").fetchone()


def exercise(root, arguments, endpoint):
    package = Path(arguments[2])
    digest = hashlib.sha256(package.read_bytes()).hexdigest()
    expected = os.environ.get("LOOM_AI_SESSION_ORDER_PACKAGE_SHA256", digest)
    if digest != expected.strip().lower():
        raise AssertionError("Session order did not receive the expected candidate archive")
    env = dict(os.environ, LOOM_AI_SESSION_ORDER_TRIAL=str(root), LOOM_AI_VLLM_ENDPOINT=endpoint,
               LOOM_AI_VLLM_MODEL="session-order-fixture")

    def phase(name):
        result = subprocess.run([*arguments, "session-order-" + name], env=env, timeout=39, capture_output=True)
        sys.stdout.buffer.write(result.stdout)
        sys.stderr.buffer.write(result.stderr)
        sys.stdout.flush()
        sys.stderr.flush()
        result.check_returncode()
        if name == "init" and ("org.loom.ai.llm " + digest).encode("ascii") not in result.stdout.splitlines():
            raise AssertionError("The installed session-order archive digest differs from the candidate")

    phase("init")
    seed_history(root)
    original = snapshot(root)
    for name in ("arrange", "reopen", "reset"):
        phase(name)
        if snapshot(root) != original:
            raise AssertionError("A session ordering action changed the authoritative database")
    if hashlib.sha256(package.read_bytes()).hexdigest() != digest:
        raise AssertionError("The candidate archive changed during session order acceptance")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="loom-session-order-") as temp, \
            audit_model_calls(lambda _: None, RejectModelTraffic, upstream=False) as (endpoint, events):
        exercise(Path(temp), sys.argv[1:], endpoint)
        if events:
            raise AssertionError(f"Session ordering sent {len(events)} unexpected model requests")
    print("Installed session order verified recent questions, stable filtered moves, independent flat and workspace orders, "
          "archived positions, cold restoration, reset, and zero model requests.")
