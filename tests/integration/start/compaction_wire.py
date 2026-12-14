"""Audit the exact attachment used by the tokenizer and by generation after a restart."""
import contextlib
import json
import sqlite3
import subprocess
import sys
import tempfile
from pathlib import Path

from loopback_audit import Audit, audit


class Measurement(Audit):
    def do_POST(self):
        index = len(self.server.events)
        self.server.events.append(False)
        payload = self.rfile.read(int(self.headers["Content-Length"]))
        if not self.server.permitted(index, self.path, json.loads(payload)):
            self.send_error(400, "Wrong measurement or generation scope")
            return
        self.server.events[index] = True
        self.forward(index, payload)


def run(exe, runtime, packages, model, port):
    stages = ("--grant-compaction", "--measure-attachment", "--check-compaction")
    first = "请仅输出附件中的五位活动编号。"
    notes = {"first.txt": "晨间阅读活动编号为 73169。", "second.txt": "第二份活动编号为 83257。",
             "third.txt": "本轮活动编号为 94526。"}

    def attached(prompt, filename):
        return {"role": "user", "content": f"{prompt}\n\n[{filename}]\n{notes[filename]}"}

    history = [{"role": "user", "content": first}, {"role": "assistant", "content": None},
               attached("请仅输出第二份附件的五位活动编号。", "second.txt")]
    current = [attached("请只回复本轮附件中的五位活动编号。", "third.txt")]
    chat = "/v1/chat/completions"
    expected = [(chat, [attached(first, "first.txt")]), ("/tokenize", history), (chat, history),
                ("/tokenize", current), (chat, current)]

    def permitted(index, path, packet):
        return (index < len(expected) and stage == stages[int(index > 0)]
                and packet.get("model") == model and not packet.get("tools")
                and (path, packet.get("messages")) == expected[index])

    with tempfile.TemporaryDirectory(prefix="loom-measure-") as trial:
        root = Path(trial)
        for filename, note in notes.items():
            (root / filename).write_text(note, encoding="utf-8")
        with audit(port, permitted, len(expected), Measurement) as local:
            for stage in stages:
                subprocess.run([exe, runtime, packages, stage, model, str(local), trial],
                               check=True, timeout=185 if stage == stages[1] else 90)
                if stage == stages[0]:
                    # Preserve the exact public response, including any model-added punctuation.
                    uri = (root / "history/history.sqlite3").as_uri() + "?mode=ro"
                    with contextlib.closing(sqlite3.connect(uri, uri=True)) as db:
                        [(reply,)] = db.execute("SELECT text FROM runs WHERE status='completed'").fetchall()
                    if "73169" not in reply or "晨间阅读" in reply or "first.txt" in reply:
                        raise AssertionError("First response did not isolate the requested number")
                    history[1]["content"] = reply
                    (root / "first.txt").unlink()
    print("Off by default, opt-in survived restart, exact measured prompts matched both requests, no old bytes.")


if __name__ == "__main__":
    run(*sys.argv[1:])
