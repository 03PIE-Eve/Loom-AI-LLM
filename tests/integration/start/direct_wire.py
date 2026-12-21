"""Match each direct turn to one local inference and one persisted result."""
import contextlib
import sqlite3
import subprocess
import sys
import tempfile
from pathlib import Path

from loopback_audit import audit


QUESTIONS = ("仅回复数字 42。", "请再重复一次刚才的数字。")


def history(trial, model):
    uri = (Path(trial) / "history/history.sqlite3").as_uri() + "?mode=ro"
    with contextlib.closing(sqlite3.connect(uri, uri=True)) as db:
        rows = db.execute("""
            SELECT r.id, r.conversation, t.prompt, t.model, r.status, r.text,
                   u.calls, u.reported, u.input_tokens, u.output_tokens, u.total_tokens
            FROM runs r LEFT JOIN tasks t ON t.id = r.task
                        LEFT JOIN run_usage u ON u.run = r.id ORDER BY r.rowid
        """).fetchall()
        if (len(rows) != 2 or rows[0][1] != rows[1][1]
                or db.execute("SELECT count(*) FROM tasks").fetchone() != (2,)):
            raise AssertionError("Direct turns were lost, duplicated or split between conversations")
        for row, question in zip(rows, QUESTIONS):
            if (row[2:8] != (question, model, "completed", "42", 1, 1)
                    or min(row[8:]) <= 0 or row[8] + row[9] != row[10]):
                raise AssertionError(f"Unexpected turn or usage for run {row[0]}")
        return rows


def run(exe, runtime, packages, model, port):
    messages = [{"role": "user", "content": QUESTIONS[0]}, {"role": "assistant", "content": "42"},
                {"role": "user", "content": QUESTIONS[1]}]

    def permitted(index, packet):
        return index < 2 and packet == {
            "model": model, "stream": True, "stream_options": {"include_usage": True},
            "messages": messages[:2 * index + 1],
        }

    with tempfile.TemporaryDirectory(prefix="loom-direct-") as trial:
        with audit(port, permitted, 2) as local:
            base = [exe, runtime, packages]
            subprocess.run([*base, "--direct-audit", model, str(local), trial], check=True, timeout=175)
            before = history(trial, model)
            subprocess.run([*base, "--direct-reopen", trial, "--minimal"], check=True, timeout=45)
            if history(trial, model) != before:
                raise AssertionError("Cold replay changed the recorded runs or usage")
        for row in before:
            print(f"conversation={row[1]} run={row[0]} calls={row[6]} "
                  f"tokens={row[8]}+{row[9]}={row[10]} cold-replay=unchanged")


if __name__ == "__main__":
    run(*sys.argv[1:])
