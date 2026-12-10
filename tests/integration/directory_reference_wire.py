"""Verify the installed directory-reference UI and the exact synthetic model inputs."""
import contextlib
import hashlib
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile

from local_wire_audit import AuditHandler, audit_model_calls


MODEL = "directory-reference-fixture"
ALPHA = "rdir-private-alpha-root-491"
BETA = "rdir-private-beta-root-491"
STANDALONE = "RDIR_STANDALONE_491 literal @unmanaged"
SELECTED = 'RDIR_DIRECTORY_491 @"allowed/chapter/Sprint Notes/"'
PRIVATE = (ALPHA, BETA, "rdir-local-only-491.md", "RDIR_UNSHARED_BYTES_491", "other-only/", "RDIR_REMOVED_491",
           "RDIR_REPLACED_491")
ANSWERS = {"standalone": "directory reference standalone 491", "directory": "directory reference accepted 491"}


class FixtureResponses(AuditHandler):
    def forward(self, event, _payload):
        choice = {"index": 0, "delta": {"content": ANSWERS[event]}, "finish_reason": "stop"}
        data = f"data: {json.dumps({'choices': [choice]})}\n\ndata: [DONE]\n\n".encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        self.server.events.append(None)
        self.send_error(400, "Directory browsing must stay local")

    do_HEAD = do_GET


def chat_payload(prompt):
    return {"model": MODEL, "messages": [{"role": "user", "content": prompt}], "stream": True,
            "stream_options": {"include_usage": True}}


def select_call(root, request):
    if request == chat_payload(STANDALONE):
        return "standalone"
    if (root / "directory-send-allowed").exists() and request == chat_payload(SELECTED):
        return "directory"
    return None


def seed_paths(root):
    leaf = root / ALPHA / "allowed/chapter/Sprint Notes"
    leaf.mkdir(parents=True)
    (leaf / "rdir-local-only-491.md").write_text("RDIR_UNSHARED_BYTES_491\n", encoding="utf-8")
    (root / ALPHA / "gone").mkdir()
    (root / ALPHA / "retained").mkdir()
    (root / BETA / "other-only").mkdir(parents=True)


def check_history(root):
    uri = (root / "history/history.sqlite3").as_uri() + "?mode=ro"
    with contextlib.closing(sqlite3.connect(uri, uri=True)) as db:
        rows = db.execute("""SELECT tasks.prompt, tasks.mode, runs.status, runs.text, workspaces.name
            FROM runs JOIN tasks ON tasks.id=runs.task JOIN conversations ON conversations.id=tasks.conversation
            LEFT JOIN workspaces ON workspaces.id=conversations.workspace ORDER BY runs.rowid""").fetchall()
        expected = [(STANDALONE, "direct", "completed", ANSWERS["standalone"], None),
                    (SELECTED, "direct", "completed", ANSWERS["directory"], "Directory reference Alpha")]
        if rows != expected or db.execute("SELECT count(*) FROM tasks").fetchone() != (len(expected),):
            raise AssertionError("Conversation history did not contain exactly the two explicit admitted prompts")
        if db.execute("SELECT count(*) FROM materials").fetchone() != (0,):
            raise AssertionError("A directory reference stored a material or its contents")
        events = db.execute("SELECT kind,text FROM events ORDER BY seq").fetchall()
        if any(marker in json.dumps(events, ensure_ascii=False) for marker in PRIVATE):
            raise AssertionError("A directory reference let private data or a rejected draft into conversation events")
        return rows, events


def package_digest(archive, env_name):
    digest = hashlib.sha256(Path(archive).read_bytes()).hexdigest()
    if os.environ.get(env_name, digest).strip().lower() != digest:
        raise AssertionError(f"Installed directory-reference input differs from the expected archive ({env_name})")
    return digest


def exercise(root, files, arguments, endpoint):
    expected_llm = package_digest(arguments[2], "LOOM_AI_DIRECTORY_REFERENCE_LLM_SHA256")
    expected_files = package_digest(files, "LOOM_AI_DIRECTORY_REFERENCE_FILES_SHA256")
    env = dict(os.environ, LOOM_AI_DIRECTORY_REFERENCE_TRIAL=str(root), LOOM_AI_TEST_FILES_PACKAGE=files,
               LOOM_AI_VLLM_ENDPOINT=endpoint, LOOM_AI_VLLM_MODEL=MODEL)

    def phase(name):
        result = subprocess.run([*arguments, "directory-reference-" + name], env=env, timeout=42, capture_output=True)
        sys.stdout.buffer.write(result.stdout)
        sys.stderr.buffer.write(result.stderr)
        sys.stdout.flush()
        sys.stderr.flush()
        result.check_returncode()
        return result.stdout.splitlines()

    installed = phase("init")
    if any(line.encode() not in installed for line in (f"org.loom.ai.llm {expected_llm}",
                                                       f"org.loom.ai.tool.files {expected_files}")):
        raise AssertionError("The installed LLM or Files package digest differed from the fixture input")
    original = check_history(root)
    for name in ("reopen", "replaced-root"):
        phase(name)
        if check_history(root) != original:
            raise AssertionError("A stale directory validation changed the admitted conversation history")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="loom-directory-reference-") as temp:
        root = Path(temp)
        seed_paths(root)
        with audit_model_calls(lambda packet: select_call(root, packet), FixtureResponses, upstream=False) as (endpoint, calls):
            exercise(root, sys.argv[1], sys.argv[2:], endpoint)
            if calls != ["standalone", "directory"]:
                raise AssertionError(f"Unexpected model traffic during directory-reference acceptance: {calls}")
    print("Installed directory references verified two workspace roots, nested browsing, quoted explicit Send, "
          "cold history, and stale-reference rejection without additional requests.")
