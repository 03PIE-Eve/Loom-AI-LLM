"""Fail one approved upload locally, then verify the new run against the exact snapshot."""
import contextlib
import sqlite3
import subprocess
import sys
import tempfile
from pathlib import Path

from loopback_audit import Audit, audit


FIRST = "What is nine squared? Answer with digits only."
QUESTION = "Reply with only the number from the attached note."
NOTE = "Synthetic receipt number 84627019."
FILENAME = "receipt.txt"
DRAFT = "PRIVATE_DRAFT_RETRY_813"
STAGES = ("--retry-failure", "--retry-once", "--check-retry")


class FailSecond(Audit):
    def forward(self, index, payload):
        if index == 1:
            self.send_error(503, "Synthetic failure before inference")
        else:
            super().forward(index, payload)


def persisted(root, retried):
    uri = (root / "history/history.sqlite3").as_uri() + "?mode=ro"
    with contextlib.closing(sqlite3.connect(uri, uri=True)) as db:
        rows = db.execute("""SELECT r.conversation, r.task, r.id, r.attempt, t.prompt, r.status
                             FROM runs r JOIN tasks t ON t.id=r.task ORDER BY r.rowid""").fetchall()
        expected = [(FIRST, "completed"), (QUESTION, "failed")]
        if retried:
            expected.append((QUESTION, "completed"))
        if ([row[4:] for row in rows] != expected or len({row[0] for row in rows}) != 1
                or len({row[1] for row in rows}) != 2 or rows[1][1] != rows[-1][1]
                or len({row[2] for row in rows}) != len(rows) or len({row[3] for row in rows}) != len(rows)):
            raise AssertionError("Retry changed tasks, created extra runs or reused the prior attempt")
        if (db.execute("SELECT task,name,content FROM materials").fetchall()
                != [(rows[1][1], FILENAME, NOTE.encode())] or any(DRAFT in line for line in db.iterdump())):
            raise AssertionError("Retry leaked a draft or changed the original material")
        return rows


def run(exe, runtime, packages, model, port):
    first = {"role": "user", "content": FIRST}
    attached = {"role": "user", "content": f"{QUESTION}\n\n[{FILENAME}]\n{NOTE}"}
    with tempfile.TemporaryDirectory(prefix="loom-retry-") as trial:
        root = Path(trial)
        (root / FILENAME).write_text(NOTE, encoding="utf-8")

        def permitted(index, packet):
            if packet.get("model") != model or packet.get("tools"):
                return False
            messages = packet.get("messages", [])
            if index == 0:
                return stage == STAGES[0] and messages == [first]
            if index == 1:
                return (stage == STAGES[0] and messages == [first, {"role": "assistant", "content": "81"}, attached])
            return (index == 2 and stage == STAGES[1] and (root / "approved").exists() and messages == [attached])

        with audit(port, permitted, 3, FailSecond) as local:
            for stage in STAGES:
                subprocess.run([exe, runtime, packages, stage, model, str(local), trial],
                               check=True, timeout=110 if stage != STAGES[2] else 35)
                rows = persisted(root, stage != STAGES[0])
                if stage == STAGES[0]:
                    (root / FILENAME).unlink()
                elif rows[:len(previous)] != previous:
                    raise AssertionError("Retry or reopening rewrote a prior run")
                previous = rows
    print("Two tasks, three runs. Retried only the original snapshot after explicit confirmation.")


if __name__ == "__main__":
    run(*sys.argv[1:])
