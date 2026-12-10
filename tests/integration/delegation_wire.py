"""Check delegated scope on the real wire and the child's persisted public lifecycle."""
import contextlib
import hashlib
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile

from local_wire_audit import audit_model_calls


QUESTION = "Review the spelling in this sentence: The sky is bleue. Include the corrected word."
ROLE = ("Review only the text in the next user message. In the user's language, give a concise assessment, "
        "identify issues supported by the text, and suggest specific improvements. "
        "If the text is insufficient, say what is missing.")


def review_scope(request):
    text = json.dumps(request, ensure_ascii=False)
    if "PARENT_HISTORY_741" in text and "ATTACHMENT_FOR_PARENT_ONLY_741" in text and QUESTION not in text:
        return "parent"
    expected = {
        "model": os.environ.get("LOOM_AI_VLLM_MODEL") or "qwen35-4b",
        "stream": True,
        "stream_options": {"include_usage": True},
        "messages": [{"role": "system", "content": ROLE}, {"role": "user", "content": QUESTION}],
    }
    return "reviewer" if request == expected else None


def check_history(trial):
    uri = (Path(trial) / "history" / "history.sqlite3").as_uri() + "?mode=ro"
    with contextlib.closing(sqlite3.connect(uri, uri=True)) as db:
        rows = db.execute("""
            SELECT runs.id, task, status, text, mode, preset, prompt, tasks.conversation
            FROM runs JOIN tasks ON tasks.id=runs.task ORDER BY runs.rowid
        """).fetchall()
        if len(rows) != 2 or any(row[2] != "completed" for row in rows):
            raise AssertionError("expected one parent conversation turn and one completed delegated review")
        parent, review = rows
        if ("marigold" not in parent[3].lower() or "blue" not in review[3].lower() or
                review[4:7] != ("agent", "delegated-review", QUESTION) or review[7] != parent[7]):
            raise AssertionError("the delegated result was not saved on the expected task and conversation")
        run, task = review[:2]
        for name in ("delegated-return.txt", "delegated-return-reopened.txt"):
            if (Path(trial) / name).read_text(encoding="utf-8") != run:
                raise AssertionError(f"{name} did not return to the exact stored parent answer Run")
        if db.execute("SELECT COUNT(*) FROM materials WHERE task=?", (task,)).fetchone()[0] != 0:
            raise AssertionError("message-only delegated task admitted a material")
        child = hashlib.sha256(("loom.ai.delegated-review/v1/" + run).encode()).hexdigest()
        actual = db.execute("SELECT update_id,kind,text FROM events WHERE run=? AND kind LIKE 'delegation_%' ORDER BY seq",
                            (run,)).fetchall()
        if actual != [("delegation.started", "delegation_started", child),
                      ("delegation.completed", "delegation_completed", child)]:
            raise AssertionError(f"wrong durable child lifecycle: {actual}")
        tools = db.execute("SELECT count(*) FROM events WHERE run=? AND (kind LIKE 'tool_%' OR kind LIKE 'approval_%' OR kind='reference')",
                           (run,)).fetchone()[0]
        if tools:
            raise AssertionError("detected a tool operation or material citation in delegated turn")
        original = review[3].encode("utf-8")
        if not original.endswith(b"\n"):
            original += b"\n"
        for name in ("delegated-child.md", "delegated-child-reopened.md"):
            if (Path(trial) / name).read_bytes() != original:
                raise AssertionError(f"{name} differs from the original stored child report")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="loom-delegated-") as trial, audit_model_calls(review_scope) as (endpoint, events):
        env = dict(os.environ, LOOM_AI_VLLM_ENDPOINT=endpoint, LOOM_AI_DELEGATION_TRIAL=trial)
        subprocess.run([*sys.argv[1:], "live-delegation"], env=env, timeout=180, check=True)
        if events != ["parent", "reviewer"]:
            raise AssertionError(f"unexpected model calls: {events}")
        check_history(trial)
        print("Two scoped requests, one public child lifecycle, read-only navigation, exact parent Run, "
              "and export verified in both hosts.")
