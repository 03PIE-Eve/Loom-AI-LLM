"""Audit the two explicit model requests surrounding installed local media previews."""
import contextlib
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile

from local_wire_audit import audit_model_calls


FIRST = "What is nine squared? Answer with digits only."
FOLLOWUP = "What is thirteen plus thirteen? Answer with digits only."


def classify(packet):
    first = {"role": "user", "content": FIRST}
    shape = {"model": os.environ.get("LOOM_AI_VLLM_MODEL") or "qwen35-4b", "stream": True,
             "stream_options": {"include_usage": True}, "messages": [first]}
    if packet == shape:
        return "standalone"
    shape["messages"] += [{"role": "assistant", "content": "81"}, {"role": "user", "content": FOLLOWUP}]
    return "followup" if packet == shape else None


def check_history(root):
    uri = (root / "history/history.sqlite3").as_uri() + "?mode=ro"
    with contextlib.closing(sqlite3.connect(uri, uri=True)) as db:
        runs = db.execute("""SELECT runs.status, tasks.prompt, runs.conversation
                             FROM runs JOIN tasks ON tasks.id=runs.task ORDER BY runs.rowid""").fetchall()
        if len(runs) != 2 or [r[:2] for r in runs] != [("completed", FIRST), ("completed", FOLLOWUP)] or runs[0][2] != runs[1][2]:
            raise AssertionError("expected only two completed direct answers in the same media workspace conversation")
        private = ("MEDIA_PRIVATE_MARKDOWN", "swatches.png", "document.pdf", "notes.md", "%PDF-")
        encoded = tuple(x.encode().hex().upper() for x in private)
        if (db.execute("SELECT COUNT(*) FROM materials").fetchone()[0] or
                any(any(x in line for x in private) or any(x in line.upper() for x in encoded) for line in db.iterdump())):
            raise AssertionError("side panel rendered local material into the conversation database")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="loom-media-") as temp:
        with audit_model_calls(classify) as (endpoint, events):
            env = dict(os.environ, LOOM_AI_MEDIA_TRIAL=temp, LOOM_AI_VLLM_ENDPOINT=endpoint,
                       LOOM_AI_TEST_FILES_PACKAGE=sys.argv[1], LOOM_AI_TEST_MEDIA_PRIOR_FILES=sys.argv[2])
            subprocess.run([*sys.argv[3:], "live-media-preview"], env=env, timeout=165, check=True)
            if events != ["standalone", "followup"]:
                raise AssertionError(f"unexpected model calls during installed media preview: {events}")
        check_history(Path(temp))
    print("Standalone Q&A, Files upgrade, local image and PDF pixels, stale paging, Markdown and cold reopen passed.")
    print("Only two explicit local vLLM requests. No preview attachments or bytes in conversation history.")
