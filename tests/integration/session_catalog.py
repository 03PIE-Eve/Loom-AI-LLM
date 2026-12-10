"""Exercise the installed LLM session catalog with a closed, seeded history."""
import contextlib
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile

from local_wire_audit import RejectModelTraffic, audit_model_calls


def history(root, mode):
    uri = (root / "history" / "history.sqlite3").as_uri()
    return contextlib.closing(sqlite3.connect(uri + "?mode=" + mode, uri=True))


def seed_history(root):
    # Use the package's actual history schema and leave the GUI to open it cold.
    registered_root = "C:/catalog-layout-fixture/project"
    with history(root, "rw") as db, db:
        db.execute("PRAGMA foreign_keys=ON")
        db.executemany("INSERT INTO workspaces(id,name,root_path,root_identity) VALUES(?,?,?,?)", [
            ("catalog-root", "Project root", registered_root, "fixture-root"),
            ("catalog-child", "Source workspace", registered_root + "/src", "fixture-src"),
            ("catalog-nested", "Test workspace", registered_root + "/src/tests", "fixture-tests"),
            ("catalog-prefix", "Prefix sibling", registered_root + "-other", "fixture-sibling"),
            ("catalog-no-root", "Unbound workspace", "", ""),
        ])
        conversations = [
            ("older-pin", "Older pinned note", "catalog-root", 1, 0, "Pinned catalog fixture answer."),
            ("ordinary-root", "Root ordinary note", "catalog-root", 0, 0, "Root catalog fixture answer."),
            ("source-note", "Source catalog note", "catalog-child", 0, 0, "Source catalog fixture answer."),
            ("nested-note", "Nested catalog note", "catalog-nested", 0, 0, "Nested catalog location verified."),
            ("prefix-note", "Prefix catalog note", "catalog-prefix", 0, 0, "Prefix catalog fixture answer."),
            ("unbound-note", "Unbound catalog note", "catalog-no-root", 0, 0, "Unbound catalog fixture answer."),
            ("ungrouped-note", "Ungrouped catalog note", None, 0, 0, "Ungrouped catalog fixture answer."),
            ("archived-note", "Archived catalog note", "catalog-nested", 0, 1, "Archived catalog fixture answer."),
        ]
        for conversation, title, workspace, pinned, archived, answer in conversations:
            db.execute("INSERT INTO conversations(id,title,workspace,pinned,archived) VALUES(?,?,?,?,?)",
                       (conversation, title, workspace, pinned, archived))
            task = conversation + "-task"
            db.execute("""INSERT INTO tasks(id,conversation,prompt,provider,model,endpoint,mode)
                VALUES(?,?,?,'replay','fixture','local:replay','direct')""", (task, conversation, title + " question."))
            db.execute("INSERT INTO runs(id,task,conversation,attempt,status,text) VALUES(?,?,?,?,'completed',?)",
                       (conversation + "-run", task, conversation, conversation + "-attempt", answer))


def snapshot(root):
    with history(root, "ro") as db:
        return list(db.iterdump()), db.execute("PRAGMA user_version").fetchone()


def exercise(root, arguments, endpoint):
    env = dict(os.environ, LOOM_AI_SESSION_CATALOG_TRIAL=str(root), LOOM_AI_VLLM_ENDPOINT=endpoint,
               LOOM_AI_VLLM_MODEL="session-catalog-fixture")

    def phase(name):
        subprocess.run([*arguments, "session-catalog-" + name], check=True, timeout=39, env=env)

    phase("init")
    seed_history(root)
    original, version = snapshot(root)
    for name in ("organize", "reopen"):
        phase(name)
        if snapshot(root) != (original, version):
            raise AssertionError("A layout or navigation action changed the authoritative history")

    phase("move")
    # Restore the expected original membership in a private in-memory copy to compare every row.
    with history(root, "ro") as db, contextlib.closing(sqlite3.connect(":memory:")) as restored:
        if db.execute("PRAGMA user_version").fetchone() != version:
            raise AssertionError("Session catalog changed the authoritative history version")
        db.backup(restored)
        if restored.execute("SELECT workspace FROM conversations WHERE id='unbound-note'").fetchone() != ("catalog-prefix",):
            raise AssertionError("The existing row action did not move the intended conversation")
        restored.execute("UPDATE conversations SET workspace='catalog-no-root' WHERE id='unbound-note'")
        if list(restored.iterdump()) != original:
            raise AssertionError("Moving one conversation changed unrelated history data")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="loom-session-catalog-") as temp, \
            audit_model_calls(lambda _: None, RejectModelTraffic, upstream=False) as (endpoint, events):
        exercise(Path(temp), sys.argv[1:], endpoint)
        if events:
            raise AssertionError(f"Session catalog sent {len(events)} unexpected model requests")
    print("Installed session catalog verified three views, tree boundaries, pinned ordering, archive and workspace scope, "
          "cold collapse preferences, search reveal, existing row actions, and zero model requests.")
