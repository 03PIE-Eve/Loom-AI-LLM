"""Audit one installed search and separately approved file read against local WSL vLLM."""
import contextlib
from functools import partial
import hashlib
import json
import os
from pathlib import Path
import re
import sqlite3
import subprocess
import sys
import tempfile

from agent_workspace_query_wire import valid_tool_set
from agent_workspace_search_wire import provider_assistant
from local_wire_audit import AuditHandler, audit_model_calls


SEARCH, READ = "search_workspace_text", "read_workspace_file"
PATH, NEEDLE, CODE = "north/readback.md", "LoomReadNeedle", "81273564"
EXCERPT = f"{NEEDLE} selected record"
APPROVED = f"{EXCERPT}\nReceipt code: {CODE}\nApproved UTF-8 proof: 🧪\n"
PRIVATE = (
    "PRIVATE_PRECEDING_LINE", "PRIVATE_OTHER_ROOT", "PRIVATE_OTHER_FOLDER", "PRIVATE_NEARBY_FILE",
    "south/readback.md", "north/unselected.md", "other-root-only.md", "90908070", "12340099",
)
SOURCE = f"{PRIVATE[0]}\nNotebook heading\n{APPROVED}".encode()
PROMPT = (
    f'First call {SEARCH} exactly once with query "{NEEDLE}". '
    f'After the search results, call {READ} with the exact relative filename returned. '
    'The search excerpt does not contain the answer. Wait for the second tool result, '
    'then reply with exactly the digits after "Receipt code:".'
)
RESULTS = {
    "search": {"matches": [{"file": PATH, "line": 3, "excerpt": EXCERPT}], "skipped_files": 0, "truncated": False},
    "read": {"file": PATH, "first_line": 3, "text": APPROVED, "truncated": True},
}
TOOLS = {"search": (SEARCH, {"query": NEEDLE}), "read": (READ, {"file": PATH})}


def sha(data):
    return hashlib.sha256(data).hexdigest()


def compact(data):
    return json.dumps(data, ensure_ascii=False, separators=(",", ":")).encode()


def fixture(root):
    records = root / "records"
    (records / "north").mkdir(parents=True)
    (records / "south").mkdir()
    (root / "other-root/north").mkdir(parents=True)
    (records / PATH).write_bytes(SOURCE)
    (records / "south/readback.md").write_bytes(f"{NEEDLE} PRIVATE_OTHER_FOLDER 90908070\n".encode())
    (records / "north/unselected.md").write_bytes(b"PRIVATE_NEARBY_FILE\n")
    (root / "other-root" / PATH).write_bytes(f"{NEEDLE} PRIVATE_OTHER_ROOT 12340099\n".encode())
    (root / "other-root/other-root-only.md").write_bytes(b"PRIVATE_OTHER_ROOT\n")
    (root / "read-prompt.txt").write_bytes(PROMPT.encode())


def read_tool_set(tools):
    if len(tools) != 1:
        return False
    tool = tools[0]
    function = tool.get("function", {})
    schema = function.get("parameters", {})
    fields = schema.get("properties", {})
    return (
        set(tool) == {"type", "function"} and tool["type"] == "function" and function.get("name") == READ
        and schema.get("type") == "object" and set(fields) == {"file"} and fields["file"].get("type") == "string"
        and schema.get("required") == ["file"] and schema.get("additionalProperties") is False
    )


class Audit:
    def __init__(self, root):
        self.root = root
        self.first = None
        self.followup = None
        self.replies = {}
        self.bodies = {}

    def authorized_result(self, phase, assistant, result):
        expected = self.replies.get(phase)
        if (
            not (self.root / f"{phase}-allowed").is_file()
            or expected is None or assistant != expected
            or set(result) != {"role", "tool_call_id", "content"} or result["role"] != "tool"
            or result["tool_call_id"] != expected["tool_calls"][0]["id"]
            or not isinstance(result.get("content"), str)
            or json.loads(result["content"]) != RESULTS[phase]
        ):
            return None
        encoded = result["content"].encode()
        return encoded if len(encoded) <= 4096 else None

    def classify(self, request):
        messages = request.get("messages", [])
        base = {
            "model": os.environ.get("LOOM_AI_VLLM_MODEL") or "qwen35-4b",
            "stream": True, "stream_options": {"include_usage": True}, "messages": messages,
        }
        if len(messages) not in (2, 4, 6):
            return None
        encoded = json.dumps(request, ensure_ascii=False).replace("\\\\", "/").lower()
        if any(value.lower() in encoded for value in (*PRIVATE, self.root.as_posix())):
            return None
        system, user = messages[:2]
        if set(system) != {"role", "content"} or system["role"] != "system" or user != {"role": "user", "content": PROMPT}:
            return None
        if len(messages) < 6 and (CODE in encoded or "Approved UTF-8 proof" in json.dumps(request, ensure_ascii=False)):
            return None
        tools = request.get("tools", [])
        if len(messages) == 2:
            if (self.first is not None or request != dict(base, tools=tools) or not valid_tool_set(tools)
                    or PATH.lower() in encoded or not system["content"].startswith(
                        "You can call at most one advertised workspace tool in the user's selected directory.")):
                return None
            self.first = messages
            return "search"
        lookup_body = self.authorized_result("search", *messages[2:4])
        if self.first is None or lookup_body is None:
            return None
        if len(messages) == 4:
            if (self.followup is not None or request != dict(base, tools=tools) or not read_tool_set(tools)
                    or not system["content"].startswith("The preceding tool result is an approved search result")):
                return None
            self.bodies["search"] = lookup_body
            self.followup = messages[1:]
            return "read"
        scoped_body = self.authorized_result("read", *messages[4:])
        if ("read" in self.bodies or request != base or messages[:2] != self.first
                or messages[1:4] != self.followup or scoped_body is None):
            return None
        self.bodies["read"] = scoped_body
        return "answer"


class WorkspaceReadHandler(AuditHandler):
    def __init__(self, *args, audit):
        self.audit = audit
        super().__init__(*args)

    def response_lines(self, event, response):
        if event not in TOOLS:
            return super().response_lines(event, response)
        lines = list(super().response_lines(event, response))
        assistant = provider_assistant(lines)
        calls = assistant["tool_calls"]
        tool, args = TOOLS[event]
        if (len(calls) != 1 or not calls[0]["id"] or calls[0]["function"]["name"] != tool
                or json.loads(calls[0]["function"]["arguments"]) != args):
            raise AssertionError(f"Actual local model did not request the exact {event} operation: {calls}")
        if event == "read" and calls[0]["id"] == self.audit.replies["search"]["tool_calls"][0]["id"]:
            raise AssertionError("Distinct provider requests reused a wire call ID")
        self.audit.replies[event] = assistant
        return lines


def verify_history(root, audit, source=SOURCE):
    uri = (root / "history/history.sqlite3").as_uri() + "?mode=ro"
    with contextlib.closing(sqlite3.connect(uri, uri=True)) as db:
        runs = db.execute("""SELECT r.id,t.prompt,r.status,t.mode,t.preset
                             FROM runs r JOIN tasks t ON t.id=r.task""").fetchall()
        if len(runs) != 1 or runs[0][1:] != (PROMPT, "completed", "agent", "workspace-search"):
            raise AssertionError("Expected one completed Agent Run for both approvals")
        run = runs[0][0]
        decisions = db.execute(
            "SELECT update_id,kind,text FROM events WHERE run=? AND kind IN "
            "('approval_requested','decision_allowed','decision_denied') ORDER BY seq",
            (run,),
        ).fetchall()
        search_record = db.execute(
            "SELECT text FROM events WHERE run=? AND kind='workspace_search_result'", (run,)
        ).fetchall()
    expected_events = [
        ("step-1-action-1", "approval_requested", NEEDLE),
        ("llm.decision/step-1-action-1", "decision_allowed", NEEDLE),
        ("step-2-action-1", "approval_requested", PATH),
        ("llm.decision/step-2-action-1", "decision_allowed", PATH),
    ]
    if len(decisions) != len(expected_events) or any(
        actual[:2] != expected[:2] or expected[2] not in actual[2] or CODE in actual[2]
        for actual, expected in zip(decisions, expected_events)
    ):
        raise AssertionError("The conversation did not record separate search and read approvals")
    rows = [path.read_text(encoding="utf-8") for path in (root / "journal").glob("*.json")]
    journal = {row["name"]: row for row in map(json.loads, rows)}
    if len(rows) != 2 or set(journal) != {SEARCH, READ}:
        raise AssertionError("Search and read must retain separate Harness receipts")
    if any(value in row for row in rows for value in (*PRIVATE, PATH, CODE, NEEDLE, "Approved UTF-8 proof")):
        raise AssertionError("Harness journal retained raw workspace data")
    for index, (phase, (tool, _)) in enumerate(TOOLS.items(), 1):
        row = journal[tool]
        if (row["run"] != run or row["action"] != f"step-{index}-action-1"
                or row["wireCallId"] != audit.replies[phase]["tool_calls"][0]["id"]
                or row["status"] != "completed" or row["harnessApproved"] is not True or row["ownerCheckout"] is not True
                or not row["generation"] or row["resultSha256"] != sha(audit.bodies[phase])):
            raise AssertionError(f"The {phase} receipt did not bind the exact authorized model result")
    scope = journal[SEARCH]["scopeSha256"]
    file_sha = sha(source)
    if (not re.fullmatch(r"[\da-f]{64}", scope) or journal[READ]["fileSha256"] != file_sha
            or journal[READ]["selectionSha256"] != sha(compact([scope, PATH, file_sha, 3]))):
        raise AssertionError("The read receipt did not verify the discovered digest, path, scope and starting line")
    if len(search_record) != 1 or CODE in search_record[0][0]:
        raise AssertionError("The original result card was lost or retained file bytes")
    card = json.loads(search_record[0][0])
    if (card.get("directory") != "north" or card.get("query") != NEEDLE or card.get("scope_sha256") != scope
            or card.get("hits") != [{"file": PATH, "line": 3, "sha256": file_sha}]):
        raise AssertionError("The original result card no longer matches the verified search")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="loom-agent-read-") as temp:
        root = Path(temp)
        fixture(root)
        audit = Audit(root)
        with audit_model_calls(audit.classify, partial(WorkspaceReadHandler, audit=audit)) as (endpoint, events):
            env = dict(os.environ, LOOM_AI_VLLM_ENDPOINT=endpoint, LOOM_AI_TEST_FILES_PACKAGE=sys.argv[1],
                       LOOM_AI_AGENT_WORKSPACE_READ_TRIAL=str(root))
            subprocess.run([*sys.argv[2:], "live-agent-workspace-read"], env=env, timeout=300, check=True)
            if events != ["search", "read", "answer"]:
                raise AssertionError(f"Unexpected local model traffic across approval and cold reopen: {events}")
        verify_history(root, audit)
    print("Three actual local WSL vLLM requests, two separate approvals, and two matching Harness receipts shared one Run.")
    print("The exact approved excerpt reached only the final model request. No cross-root or preceding-line content was sent.")
