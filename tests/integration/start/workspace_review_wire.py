"""Audit one opted-in turn against an installed host and local synthetic SSE replies."""
import contextlib
import json
import sqlite3
import subprocess
import sys
import tempfile
from pathlib import Path

from loopback_audit import Audit, audit


FIRST = "What is thirteen squared? Answer with digits only."
FOLLOWUP = "What is six times seven? Answer with digits only."
ANSWERS = ("169", "42")
PRIVATE = "REVIEW_PRIVATE_"
KEEP, BEFORE, AFTER = (PRIVATE + suffix for suffix in ("KEEP", "BEFORE", "AFTER"))
NEW_A, NEW_B, GONE = (PRIVATE + suffix for suffix in ("NEW_A", "NEW_B", "GONE"))
CHANGES = [
    dict(path="notes/entry.md", kind="modified", added=1, removed=1,
         lines=[f"2\t\t- {BEFORE}", f"\t2\t+ {AFTER}"]),
    dict(path="arrival.txt", kind="added", added=2, removed=0, lines=[f"\t1\t+ {NEW_A}", f"\t2\t+ {NEW_B}"]),
    dict(path="departure.txt", kind="removed", added=0, removed=1, lines=[f"1\t\t- {GONE}"]),
]


class SyntheticReply(Audit):
    def forward(self, index, payload):
        # Never call the upstream model. File mutations have already occurred at the request boundary.
        choice = {"index": 0, "delta": {"content": ANSWERS[index]}, "finish_reason": "stop"}
        body = f"data: {json.dumps({'choices': [choice]})}\n\ndata: [DONE]\n\n".encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def setup(root):
    (root / "records/notes").mkdir(parents=True)
    (root / "records/notes/entry.md").write_bytes(f"{KEEP}\n{BEFORE}\n{KEEP}".encode())
    (root / "records/departure.txt").write_bytes(GONE.encode())
    (root / "records/unchanged.md").write_bytes(b"REVIEW_PRIVATE_STABLE")
    (root / "neighbor.txt").write_bytes(b"REVIEW_PRIVATE_OUTSIDE")
    data = dict(changes=CHANGES, prompts=[FIRST, FOLLOWUP], answers=ANSWERS)
    (root / "fixture.json").write_bytes(json.dumps(data).encode())


def expected_packet(model, index):
    messages = [dict(role="user", content=FIRST)]
    if index:
        messages += [dict(role="assistant", content=ANSWERS[0]), dict(role="user", content=FOLLOWUP)]
    return dict(model=model, stream=True, stream_options={"include_usage": True}, messages=messages)


def on_request(root, model, stage, index, packet):
    if (stage != "live" or index not in (0, 1) or packet != expected_packet(model, index)
            or not (root / f"send-{index}").is_file()):
        return False
    records = root / "records"
    if index == 0:
        # The installed Session must have finished its first capture before generating this request.
        if (records / "arrival.txt").exists() or not (records / "departure.txt").is_file():
            return False
        (records / "arrival.txt").write_bytes(f"{NEW_A}\n{NEW_B}".encode())
        (records / "notes/entry.md").write_bytes(f"{KEEP}\n{AFTER}\n{KEEP}".encode())
        (records / "departure.txt").unlink()
        (root / "neighbor.txt").write_bytes(b"REVIEW_PRIVATE_CHANGED_OUTSIDE")
    else:
        if not (records / "arrival.txt").exists() or (records / "followup.txt").exists():
            return False
        # Opening the first card again must use the frozen report, never this newer file.
        (records / "notes/entry.md").write_bytes(b"REVIEW_PRIVATE_AFTER_REVIEW")
        (records / "followup.txt").write_bytes(b"REVIEW_PRIVATE_UNTRACKED_TURN")
    return True


def check_history(root):
    uri = (root / "history/history.sqlite3").as_uri() + "?mode=ro"
    with contextlib.closing(sqlite3.connect(uri, uri=True)) as db:
        rows = db.execute("""SELECT r.id, r.conversation, t.mode, t.prompt, r.text, r.status, w.name
                             FROM runs r JOIN tasks t ON t.id=r.task JOIN conversations c ON c.id=r.conversation
                             LEFT JOIN workspaces w ON w.id=c.workspace ORDER BY r.rowid""").fetchall()
        expected = [("direct", prompt, ANSWERS[i], "completed", "Review notebook")
                    for i, prompt in enumerate((FIRST, FOLLOWUP))]
        if len(rows) != 2 or [row[2:] for row in rows] != expected or rows[0][1] != rows[1][1]:
            raise AssertionError("Expected one reviewed answer and one ordinary follow-up in the same conversation")
        events = db.execute("""SELECT run, kind, update_id, text FROM events
                               WHERE kind LIKE 'workspace_review%' ORDER BY seq""").fetchall()
        if ([row[:3] for row in events] != [(rows[0][0], "workspace_review_requested", None),
                                             (rows[0][0], "workspace_review", None)] or events[0][3] != ""):
            raise AssertionError("Review evidence must be owned by Session and restricted to the first run")
        data = json.loads(events[1][3])
        files = [{**{key: value for key, value in row.items() if key != "lines"}, "truncated": False}
                 for row in CHANGES]
        if (set(data) != {"state", "files", "startedAtUtcMs", "endedAtUtcMs"} or data["state"] != "complete"
                or not 0 < data["startedAtUtcMs"] <= data["endedAtUtcMs"]
                or sorted(data["files"], key=lambda f: f["path"]) != sorted(files, key=lambda f: f["path"])):
            raise AssertionError("Wrong metadata or unexpected content in saved review")
        if (db.execute("SELECT count(*) FROM materials").fetchone()[0] or
                any(PRIVATE in line or PRIVATE.encode().hex().upper() in line.upper() for line in db.iterdump())):
            raise AssertionError("Review leaked file contents or created a material")
        return rows, events


def run(exe, runtime, packages, model, port):
    with tempfile.TemporaryDirectory(prefix="loom-workspace-review-") as trial:
        root = Path(trial)
        setup(root)
        active = None

        def permitted(index, packet):
            return on_request(root, model, active, index, packet)

        with audit(port, permitted, 2, SyntheticReply) as local:
            for stage in ("base", "live", "reopen"):
                active = stage
                subprocess.run([exe, runtime, packages, "--workspace-review-" + stage, model, str(local), trial],
                               check=True, timeout=65)
                active = None
                if stage == "live":
                    saved = check_history(root)
                    # Keep the directory identity but remove all three observed sources before cold opening.
                    (root / "records/notes/entry.md").unlink()
                    (root / "records/arrival.txt").unlink()
                    (root / "records/departure.txt").write_bytes(b"REVIEW_PRIVATE_REPLACEMENT")
                elif stage == "reopen" and check_history(root) != saved:
                    raise AssertionError("Cold open changed task history or review metadata")
    print("Installed review passed: three local changes, two exact direct requests and one metadata-only review.")


if __name__ == "__main__":
    run(*sys.argv[1:])
