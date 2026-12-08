"""Check installed external and builtin skill packets against the advertised identities."""
import contextlib
import hashlib
import json
import os
from pathlib import Path
import re
import sqlite3
import subprocess
import sys
import tempfile

from local_wire_audit import audit_model_calls


ROLE = ("Apply the selected skill instructions to the current user message. "
        "Follow the user's requested language and format.\n\n")
EXTERNAL = "Answer with only the English word Iriswheel. Use this exact spelling."
QUESTIONS = {
    "seed": "SKILL_PRIVATE_HISTORY_831. Reply with the single English word amber.",
    "external": "The picnic moved to Tuesday. Acknowledge this note.",
    "builtin": "请用中文整理会议记录并保留编号。地点为松林会议室，记录编号为648291，后续行动由林青负责。",
    "direct": "Write three cubed as digits only.",
}


def write_fixture(root):
    skill = root / "skills" / "notes"
    skill.mkdir(parents=True)
    data = EXTERNAL.encode()
    (skill / "SKILL.md").write_bytes(data)
    manifest = {
        "schema_version": 1, "id": "test.notes", "version": "1.0.0", "name": "测试整理",
        "description": "Synthetic text-only acceptance skill", "instructions": ["main"],
        "resources": [{"id": "main", "path": "SKILL.md", "kind": "instructions", "media_type": "text/markdown",
                       "size": len(data), "sha256": hashlib.sha256(data).hexdigest()}],
    }
    (skill / "skill.json").write_text(json.dumps(manifest, ensure_ascii=False), encoding="utf-8")
    (root / "questions.json").write_text(json.dumps(QUESTIONS), encoding="utf-8")
    (root / "history.md").write_bytes(b"SKILL_HIST_MAT_831")
    (root / "draft.md").write_bytes(b"SKILL_DRAFT_MAT_831")


def classify(root, request):
    messages = request.get("messages", [])
    expected = {"model": os.environ.get("LOOM_AI_VLLM_MODEL") or "qwen35-4b",
                "stream": True, "stream_options": {"include_usage": True}, "messages": messages}
    if request != expected:
        return None
    for kind, question in QUESTIONS.items():
        if kind == "seed":
            question += "\n\n[history.md]\nSKILL_HIST_MAT_831"
        user = {"role": "user", "content": question}
        if kind in ("direct", "seed"):
            if messages == [user]:
                return kind
            continue
        if len(messages) != 2 or messages[1] != user or set(messages[0]) != {"content", "role"}:
            continue
        first = messages[0]
        if first["role"] != "system" or not first["content"].startswith(ROLE):
            return None
        instructions = first["content"][len(ROLE):]
        if not instructions or (kind == "external" and instructions != EXTERNAL):
            return None
        token = json.loads((root / "identities.json").read_bytes())[kind]
        skill_id = "test.notes" if kind == "external" else "loom.summary"
        digest = hashlib.sha256(instructions.encode()).hexdigest()
        if re.fullmatch(r"skill:" + re.escape(skill_id) + r"@1\.0\.0#[0-9a-f]{64}\." + digest, token):
            return kind
    return None


def verify_history(root):
    tokens = json.loads((root / "identities.json").read_bytes())
    uri = (root / "history" / "history.sqlite3").as_uri() + "?mode=ro"
    with contextlib.closing(sqlite3.connect(uri, uri=True)) as db:
        rows = db.execute("""
            SELECT runs.id, runs.task, tasks.conversation, mode, preset, prompt, status
            FROM runs JOIN tasks ON tasks.id=runs.task ORDER BY runs.rowid
        """).fetchall()
        if len(rows) != 4 or len({row[2] for row in rows}) != 1:
            raise AssertionError("expected all four explicit submissions in one conversation")
        for row, (kind, prompt) in zip(rows, QUESTIONS.items()):
            run, task, _, mode, preset, actual, status = row
            target = tokens.get(kind, "")
            if (mode, preset, actual, status) != ("agent" if target else "direct", target, prompt, "completed"):
                raise AssertionError(f"unexpected persisted skill scope for {kind}")
            activated = db.execute("SELECT update_id,text FROM events WHERE run=? AND kind='skill_activated'", (run,)).fetchall()
            if activated != ([("skill.activated", target)] if target else []):
                raise AssertionError(f"unexpected activation ledger for {kind}: {activated}")
            if target:
                admitted = db.execute("SELECT COUNT(*) FROM materials WHERE task=?", (task,)).fetchone()[0]
                actions = db.execute("""SELECT COUNT(*) FROM events WHERE run=? AND
                    (kind LIKE 'tool_%' OR kind LIKE 'approval_%' OR kind='reference')""", (run,)).fetchone()[0]
                if admitted or actions:
                    raise AssertionError("skill turn admitted materials, citations or tool actions")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="loom-skill-") as temp:
        root = Path(temp)
        write_fixture(root)
        with audit_model_calls(lambda packet: classify(root, packet)) as (endpoint, events):
            env = dict(os.environ, LOOM_AI_VLLM_ENDPOINT=endpoint, LOOM_AI_SKILL_TRIAL=temp)
            subprocess.run([*sys.argv[1:], "live-skills"], env=env, check=True, timeout=210)
            if events != list(QUESTIONS):
                raise AssertionError(f"expected only the four explicit local calls, got {events}")
        verify_history(root)
        print("Verified external slash command, builtin skill, scoped WSL requests, cold history and direct Q&A.")
