"""Run the installed reminder workflow across stopped hosts and distinct history databases."""
import contextlib
import json
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import time

from local_wire_audit import audit_model_calls


CONVERSATION = "shared-reminder-conversation"
TITLE = "复核样本记录"
CANCELLED = "已撤回的复核"
PROMPT = "核对合成样本 407 的记录。"


def history(root, site, mode):
    uri = (root / site / "history" / "history.sqlite3").as_uri()
    return contextlib.closing(sqlite3.connect(uri + "?mode=" + mode, uri=True))


def seed_conversation(root, site):
    # HistoryStore created this database. The isolated host is now closed.
    with history(root, site, "rw") as db:
        db.execute("INSERT INTO conversations(id,title) VALUES(?,?)", (CONVERSATION, "Reminder scope fixture"))
        db.commit()
        return db.execute("SELECT scope FROM reminder_identity WHERE slot=1").fetchone()[0]


def inbox(root, site):
    with history(root, site, "ro") as db:
        if db.execute("SELECT COUNT(*) FROM runs").fetchone()[0]:
            raise AssertionError("reminder management created a model Run")
        return db.execute("SELECT id,due_ms,conversation,title,prompt FROM reminder_inbox").fetchall()


def schedule(root):
    entries = json.loads((root / "schedule" / "schedules.json").read_bytes())["entries"]
    if len({e["id"] for e in entries}) != len(entries):
        raise AssertionError("duplicate reminder IDs in durable Harness schedule")
    return {e["title"]: e for e in entries}


def wait_offline(due):
    remaining = due / 1000 - time.time()
    if not 0 < remaining <= 15:
        raise AssertionError(f"host must have stopped before the scheduled time, remaining {remaining:.2f}s")
    time.sleep(remaining + 0.1)


def verify_delivery(root, args, env):
    def phase(name):
        subprocess.run([*args, "reminder-" + name], env=env, timeout=40, check=True)

    phase("init")
    phase("init-other")
    original_seed = seed_conversation(root, "primary")
    phase("create")
    chosen = json.loads((root / "occurrence.json").read_bytes())
    reminder_id, due = chosen["id"], int(chosen["due"])
    queued = schedule(root)
    if set(queued) != {TITLE} or not queued[TITLE]["scope"] or int(queued[TITLE]["next"]) != due:
        raise AssertionError("installed schedule did not retain the owner scope and chosen first occurrence")
    if inbox(root, "primary"):
        raise AssertionError("initial workbench delivered the due occurrence before stopping")
    # Both applications are stopped. Copy the entire real database, including the
    # conversation identifier and the seed that existed before the reminder was scheduled.
    relative = Path("history/history.sqlite3")
    shutil.copyfile(root / "primary" / relative, root / "other" / relative)
    with history(root, "other", "ro") as db:
        if db.execute("SELECT scope FROM reminder_identity WHERE slot=1").fetchone()[0] != original_seed:
            raise AssertionError("the alternate history fixture did not preserve the original scope seed")
    wait_offline(due)
    phase("check-other")
    pending = schedule(root)[TITLE]
    if inbox(root, "other") or inbox(root, "primary") or int(pending["ack"]) or int(pending["pending"]) != due:
        raise AssertionError("starting a different database misrouted or consumed the owner's reminder")
    phase("deliver")
    expected = [(reminder_id, due, CONVERSATION, TITLE, PROMPT)]
    records = schedule(root)
    if set(records) != {TITLE, CANCELLED} or inbox(root, "primary") != expected or int(records[TITLE]["ack"]) != due:
        raise AssertionError("owner did not commit and acknowledge exactly its first occurrence")
    cancelled = records[CANCELLED]
    if not cancelled["cancelled"] or int(cancelled["ack"]) or int(cancelled["next"]) or int(cancelled["pending"]):
        raise AssertionError("cancelled reminder remained eligible for delivery")
    wait_offline(int(cancelled["first"]))
    phase("reopen")
    if inbox(root, "primary") != expected or inbox(root, "other") or schedule(root) != records:
        raise AssertionError("reopening after both deadlines changed history or repeated a reminder")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="loom-reminders-") as temp, audit_model_calls(lambda _: None) as (endpoint, events):
        env = dict(os.environ, LOOM_AI_VLLM_ENDPOINT=endpoint, LOOM_AI_REMINDER_TRIAL=temp)
        verify_delivery(Path(temp), sys.argv[1:], env)
        if events:
            raise AssertionError(f"reminder scenario attempted {len(events)} model requests")
    print("One inbox occurrence and one desktop notification, cancellation and cold scope isolation verified, zero model calls.")
