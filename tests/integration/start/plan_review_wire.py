"""Audit plan decisions across process restarts using only synthetic input."""
import contextlib
import sqlite3
import subprocess
import sys
import tempfile
from pathlib import Path

from loopback_audit import audit


QUESTIONS = ["请用两个简短步骤规划一次纸飞机试飞。", "请用两个简短步骤规划一次读书会。"]


def persisted(root, decided):
    uri = (root / "history/history.sqlite3").as_uri() + "?mode=ro"
    with contextlib.closing(sqlite3.connect(uri, uri=True)) as db:
        rows = db.execute("""SELECT t.prompt, r.id, r.conversation, p.history_id, p.workspace,
                                    p.draft, p.digest, p.state, p.choice
                             FROM runs r JOIN tasks t ON r.task=t.id
                             LEFT JOIN plan_reviews_v1 p ON p.run=r.id ORDER BY r.rowid""").fetchall()
        expected = [("rejected", "reject"), ("approved", "approve")] if decided else [("pending", None)] * 2
        if ([row[0] for row in rows] != QUESTIONS or [row[-2:] for row in rows] != expected
                or rows[0][2] == rows[1][2] or not rows[0][4] or rows[0][4] != rows[1][4]):
            raise AssertionError("Unexpected run, draft owner or decision in the test session database")
        return [row[:-2] for row in rows]


def run(exe, runtime, packages, model, port):
    with tempfile.TemporaryDirectory(prefix="loom-plan-review-") as trial:
        def permitted(index, packet):
            if stage != "--plan-drafts" or index >= len(QUESTIONS):
                return False
            messages = packet.get("messages", [])
            schema = packet.get("response_format", {}).get("json_schema", {})
            return (packet.get("model") == model and schema.get("name") == "loom_plan"
                    and not packet.get("tools") and len(messages) == 2
                    and messages[0].get("role") == "system"
                    and messages[1] == {"role": "user", "content": QUESTIONS[index]})

        with audit(port, permitted, len(QUESTIONS)) as local:
            for stage in ("--plan-drafts", "--review-plans", "--reopen-plans"):
                subprocess.run([exe, runtime, packages, stage, model, str(local), trial],
                               check=True, timeout=185 if stage == "--plan-drafts" else 45)
                current = persisted(Path(trial), stage != "--plan-drafts")
                if stage == "--plan-drafts":
                    original = current
                elif current != original:
                    raise AssertionError("A stored plan, run or digest changed after a restart")
        print("Exactly two planning calls. Neither decisions nor reopens called the model or created runs.")


if __name__ == "__main__":
    run(*sys.argv[1:])
