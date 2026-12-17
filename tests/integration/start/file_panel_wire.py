"""Forward only the three expected test prompts to the local vLLM server."""
import contextlib
import shutil
import sqlite3
import subprocess
import sys
import tempfile
from pathlib import Path

from loopback_audit import audit


FIRST = "What is nine squared? Answer with digits only."
FOLLOWUP = "What is thirteen plus thirteen? Answer with digits only."
QUESTION = "Reply with only the verification number from the selected file."
REVISION = "Field notes\nAppendix\nSelected record\nJuniperTrail verification number 84627019.\n"
# The local confirmation identifies the directory. Only the basename crosses
# the model boundary and enters the saved material metadata.
FILE = "entry.md"


def expected_calls(model):
    first = {"role": "user", "content": FIRST}
    sequences = [
        [first],
        [first, {"role": "assistant", "content": "81"}, {"role": "user", "content": FOLLOWUP}],
        [{"role": "user", "content": f"{QUESTION}\n\n[{FILE}]\n{REVISION}"}],
    ]
    return [{"model": model, "stream": True, "stream_options": {"include_usage": True}, "messages": seq}
            for seq in sequences]


def check_history(root):
    uri = (root / "history/history.sqlite3").as_uri() + "?mode=ro"
    with contextlib.closing(sqlite3.connect(uri, uri=True)) as db:
        turns = db.execute("""SELECT tasks.prompt, runs.conversation, runs.status FROM runs
                              JOIN tasks ON tasks.id=runs.task ORDER BY runs.rowid""").fetchall()
        if ([row[0] for row in turns] != [FIRST, FOLLOWUP, QUESTION]
                or any(row[2] != "completed" for row in turns)
                or turns[0][1] != turns[1][1] or turns[2][1] == turns[0][1]):
            raise AssertionError("File panel changed the number or owners of the three expected answers")
        attached = db.execute("SELECT name, content FROM materials").fetchall()
        if attached != [(FILE, REVISION.encode())]:
            raise AssertionError("Only the explicitly approved revision should be persisted as a material")
        forbidden = ["MEDIA_PRIVATE_MARKDOWN", "swatches.png", "document.pdf", "notes.md",
                     "%PDF-", "OLD_PRIVATE_339", "NEIGHBOR_PRIVATE_339"]
        forbidden += [marker.encode().hex().upper() for marker in forbidden]
        if any(marker in line for line in db.iterdump() for marker in forbidden):
            raise AssertionError("Local previews or unapproved file revisions entered the conversation history")


def run(exe, runtime, packages, model, port, scenario="normal", candidate=None):
    with tempfile.TemporaryDirectory(prefix="loom-file-panel-") as trial:
        root = Path(trial)
        records = root / "records"
        (records / "north").mkdir(parents=True)
        (records / "south").mkdir()
        (records / "north" / FILE).write_bytes(b"Field notes\nInitial entry\nJuniperTrail OLD_PRIVATE_339\n")
        (records / "south/entry.md").write_bytes(b"South records\nJuniperTrail NEIGHBOR_PRIVATE_339\n")
        (root / "revised.md").write_bytes(REVISION.encode())
        expected = expected_calls(model)

        def permitted(index, packet):
            return (index < len(expected) and packet == expected[index]
                    and (root / f"permit-{index}").is_file())

        with audit(port, permitted, len(expected)) as local:
            stages = {
                "normal": ["--file-panel", "--file-panel-reopen"],
                "stress": ["--file-panel-stress", "--file-panel-reopen"],
                "update": ["--file-panel-update", "--file-panel-withdraw", "--file-panel-restore"],
            }[scenario]
            if candidate:
                name = "loom_ai_tool_files.pluginpkg"
                shutil.copyfile(Path(candidate) / name, root / name)
            for index, stage in enumerate(stages):
                subprocess.run([exe, runtime, packages, stage, model, str(local), trial],
                               check=True, timeout=480 if not index else 55)
                check_history(root)
        check_history(root)
        print("Only two direct prompts and the approved revision reached vLLM. No local preview entered history.")


if __name__ == "__main__":
    run(*sys.argv[1:])
