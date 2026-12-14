"""Exercise installed mentions and historical material previews with synthetic SSE on loopback."""
import contextlib
import hashlib
import json
import sqlite3
import subprocess
import sys
import tempfile
from pathlib import Path

from loopback_audit import Audit, audit


PROMPTS = ["Literal @unmanaged 491", 'Directory question @"allowed/chapter/Sprint Notes/"',
           "First revision 491", "Second revision 491"]
ANSWERS = ["literal 491", "mention 491", "old 491", "new 491"]
BODIES = ["旧版 <i>frozen</i> & alpha\nRDIR_REV_A_491\n", "新版 <b>updated</b>\nRDIR_REV_B_491\n"]
PRIVATE = ["RDIR_NEIGHBOR_491", "RDIR_DESCENDANT_491", "RDIR_BETA_491", "Rejected proof",
           "Rejected missing", "Rejected replacement", "Requested scope"]
STAGES = ("init", "mention", "attach", "update", "reopen", "missing", "replaced", "scopes")


class Fixture(Audit):
    # No upstream, tools, discovery or tokenizer. Only four exact chat requests are permitted.
    def forward(self, index, payload):
        choice = {"index": 0, "delta": {"content": ANSWERS[index]}, "finish_reason": "stop"}
        data = f"data: {json.dumps({'choices': [choice]})}\n\ndata: [DONE]\n\n".encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


def setup(root):
    for folder in ("alpha/allowed/chapter/Sprint Notes", "alpha/shared", "alpha/gone", "beta/shared", "beta/beta-only"):
        (root / folder).mkdir(parents=True)
    (root / "alpha/private-file.txt").write_bytes(PRIVATE[0].encode())
    (root / "alpha/allowed/chapter/Sprint Notes/private-file.md").write_bytes(PRIVATE[1].encode())
    (root / "beta/snapshot.txt").write_bytes(PRIVATE[2].encode())
    (root / "alpha/snapshot.txt").write_bytes(BODIES[0].encode())
    data = {"prompts": PROMPTS, "answers": ANSWERS, "bodies": BODIES}
    (root / "fixture.json").write_bytes(json.dumps(data).encode())


def expected_call(model, index):
    content = PROMPTS[index]
    if index >= 2:
        content += "\n\n[snapshot.txt]\n" + BODIES[index - 2]
    return {"model": model, "stream": True, "stream_options": {"include_usage": True},
            "messages": [{"role": "user", "content": content}]}


def allowed(root, model, stage, index, packet):
    return (0 <= index < len(PROMPTS) and stage == STAGES[index] and
            (root / f"permit-{index}").is_file() and packet == expected_call(model, index))


def check_history(root, count):
    uri = (root / "history/history.sqlite3").as_uri() + "?mode=ro"
    with contextlib.closing(sqlite3.connect(uri, uri=True)) as db:
        rows = db.execute("""SELECT t.prompt,t.mode,r.status,r.text,w.name,r.conversation FROM runs r
                             JOIN tasks t ON t.id=r.task JOIN conversations c ON c.id=r.conversation
                             LEFT JOIN workspaces w ON w.id=c.workspace ORDER BY r.rowid""").fetchall()
        owners = [(root / f"conversation-{i}").read_text(encoding="utf-8") for i in range(count)]
        expected = [(PROMPTS[i], "direct", "completed", ANSWERS[i], "Alpha" if i else None, owners[i])
                    for i in range(count)]
        if rows != expected or len(set(owners)) != min(count, 3) or (count == 4 and owners[2] != owners[3]):
            raise AssertionError("Unexpected run, mode, revision owner or reopened conversation")
        materials = db.execute("""SELECT t.prompt,m.name,m.content,m.sha256,m.allow_send FROM materials m
                                  JOIN tasks t ON t.id=m.task ORDER BY m.rowid""").fetchall()
        expected = [(PROMPTS[i + 2], "snapshot.txt", body.encode(), hashlib.sha256(body.encode()).hexdigest().encode(), 1)
                    for i, body in enumerate(BODIES[:max(0, count - 2)])]
        if materials != expected:
            raise AssertionError("Only the two approved immutable versions should be stored")
        forbidden = PRIVATE + [item.encode().hex().upper() for item in PRIVATE]
        if any(token in sql for sql in db.iterdump() for token in forbidden):
            raise AssertionError("A rejected draft or unapproved neighboring file entered history")


def run(exe, runtime, packages, model, port):
    with tempfile.TemporaryDirectory(prefix="loom-references-") as trial:
        root = Path(trial)
        setup(root)
        active = None

        def permitted(index, packet):
            return allowed(root, model, active, index, packet)

        with audit(port, permitted, len(PROMPTS), Fixture) as local:
            for n, stage in enumerate(STAGES):
                if stage == "update":
                    (root / "alpha/snapshot.txt").write_bytes(BODIES[1].encode())
                elif stage == "reopen":
                    (root / "alpha/snapshot.txt").unlink()
                active = stage
                subprocess.run([exe, runtime, packages, "--references-" + stage, model, str(local), trial],
                               check=True, timeout=50)
                active = None
                check_history(root, min(n + 1, len(PROMPTS)))
    print("Four synthetic direct requests passed. Directory scope changes and historical previews stayed local.")


if __name__ == "__main__":
    run(*sys.argv[1:])
