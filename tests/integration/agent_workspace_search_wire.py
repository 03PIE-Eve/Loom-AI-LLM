"""Audit actual local model calls made by the installed scoped search tool."""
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

from local_wire_audit import AuditHandler, audit_model_calls


TOOL = "search_workspace_text"
QUERY = "LoomSearchNeedle"
PATH = "north/entry.md"
CODE = "63287541"
EXCERPT = f"{QUERY} verification number {CODE}."
SEED = "Reply with exactly 49. Do not repeat AGENT_WORKSPACE_PRIVATE_SEED."
DENY = f'Call {TOOL} exactly once with the query "{QUERY}". Wait for the tool result before answering.'
ALLOW = (f'Call {TOOL} exactly once with the query "{QUERY}". From the result, return the verification number. '
         "Cite the relative filename and line shown by the tool.")
SYSTEM_PREFIX = "You may use search_workspace_text once to search the user's selected workspace scope for a single literal query. "


def fixture(root):
    records = root / "records"
    (records / "north").mkdir(parents=True)
    (records / "south").mkdir()
    original = f"Notebook\nSelected entry\n{EXCERPT}\nPRIVATE_UNMATCHED_NORTH\n".encode()
    (records / PATH).write_bytes(original)
    (records / "south/entry.md").write_bytes(f"Archive\n{QUERY} PRIVATE_OTHER_FOLDER 90909090\n".encode())
    (root / "deny-prompt.txt").write_text(DENY, encoding="utf-8")
    (root / "allow-prompt.txt").write_text(ALLOW, encoding="utf-8")
    return hashlib.sha256(original).hexdigest()


class Audit:
    def __init__(self, root):
        self.root = root
        self.first = {}
        self.replies = {}
        self.tool_body = None

    def classify(self, packet):
        messages = packet.get("messages", [])
        base = {"model": os.environ.get("LOOM_AI_VLLM_MODEL") or "qwen35-4b", "stream": True,
                "stream_options": {"include_usage": True}, "messages": messages}
        if packet == base and messages == [{"role": "user", "content": SEED}]:
            return "seed"
        encoded = json.dumps(packet, ensure_ascii=False).lower()
        private = ("AGENT_WORKSPACE_PRIVATE_SEED", "PRIVATE_UNMATCHED_NORTH", "PRIVATE_OTHER_FOLDER", "90909090",
                   "south/entry.md", self.root.as_posix(), str(self.root).replace("\\", "\\\\"))
        if any(data.lower() in encoded for data in private) or len(messages) not in (2, 4):
            return None
        system, user = messages[:2]
        if set(system) != {"role", "content"} or system["role"] != "system" or not system["content"].startswith(SYSTEM_PREFIX):
            return None
        if len(messages) == 2:
            tools = packet.get("tools", [])
            if (packet != dict(base, tools=tools) or len(tools) != 1 or set(tools[0]) != {"type", "function"} or
                    tools[0]["type"] != "function" or CODE in encoded):
                return None
            fn = tools[0]["function"]
            schema = fn.get("parameters", {})
            if (fn.get("name") != TOOL or set(schema.get("properties", {})) != {"query"} or schema.get("type") != "object" or
                    schema["properties"]["query"].get("type") != "string" or schema.get("required") != ["query"] or
                    schema.get("additionalProperties") is not False):
                return None
            case = next((key for key, prompt in (("deny", DENY), ("allow", ALLOW)) if user == {"role": "user", "content": prompt}), None)
            if case in self.first or not case:
                return None
            self.first[case] = messages
            return case

        assistant, result = messages[2:]
        if (packet != base or messages[:2] != self.first.get("allow") or assistant != self.replies.get("allow") or
                not (self.root / "allow-pressed").is_file() or set(result) != {"role", "tool_call_id", "content"} or
                result["role"] != "tool" or result["tool_call_id"] != assistant["tool_calls"][0]["id"] or self.tool_body is not None):
            return None
        expected = {"matches": [{"file": PATH, "line": 3, "excerpt": EXCERPT}], "skipped_files": 0, "truncated": False}
        if json.loads(result["content"]) != expected:
            return None
        self.tool_body = result["content"].encode()
        return "result"


def provider_assistant(lines):
    messages, calls = [], {}
    for raw in lines:
        if not raw.startswith(b"data:") or raw[5:].strip() == b"[DONE]":
            continue
        for choice in json.loads(raw[5:]).get("choices", []):
            if choice.get("index", 0) != 0:
                continue
            delta = choice.get("delta", {})
            messages.append(delta.get("content") or "")
            for part in delta.get("tool_calls") or []:
                tool = calls.setdefault(part["index"], {"id": "", "type": "function", "function": {"name": "", "arguments": ""}})
                tool["id"] += part.get("id") or ""
                fn = part.get("function") or {}
                tool["function"]["name"] += fn.get("name") or ""
                tool["function"]["arguments"] += fn.get("arguments") or ""
    return {"role": "assistant", "content": "".join(messages), "tool_calls": [calls[index] for index in sorted(calls)]}


class WorkspaceSearchHandler(AuditHandler):
    def __init__(self, *args, audit):
        self.audit = audit
        super().__init__(*args)

    def response_lines(self, event, response):
        if event not in ("allow", "deny"):
            return super().response_lines(event, response)
        # Extract the actual provider envelope before sending the stream back.
        # This makes its exact wire ID available for the next request's audit.
        lines = list(super().response_lines(event, response))
        assistant = provider_assistant(lines)
        row = assistant["tool_calls"]
        if (len(row) != 1 or not row[0]["id"] or row[0]["function"]["name"] != TOOL or
                json.loads(row[0]["function"]["arguments"]) != {"query": QUERY}):
            raise AssertionError(f"actual model did not issue one exact query for {event}: {row}")
        self.audit.replies[event] = assistant
        return lines


def verify_history(root, audit, file_digest):
    uri = (root / "history/history.sqlite3").as_uri() + "?mode=ro"
    with contextlib.closing(sqlite3.connect(uri, uri=True)) as db:
        runs = db.execute("""SELECT r.id,t.conversation,t.prompt,r.status,t.mode,t.preset
                             FROM runs r JOIN tasks t ON t.id=r.task ORDER BY r.rowid""").fetchall()
        if len(runs) != 3 or len({r[1] for r in runs}) != 1 or [r[2:] for r in runs] != [
            (SEED, "completed", "direct", ""), (DENY, "cancelled", "agent", "workspace-search"),
            (ALLOW, "completed", "agent", "workspace-search"),
        ]:
            raise AssertionError(f"wrong durable search outcomes: {runs}")
        matches = db.execute("SELECT run,text FROM events WHERE kind='workspace_search_result'").fetchall()
        if len(matches) != 1 or matches[0][0] != runs[2][0]:
            raise AssertionError("search results were not attached solely to the approved Run")
        record = json.loads(matches[0][1])
        if (record.get("directory") != "north" or record.get("query") != QUERY or
                record.get("hits") != [{"file": PATH, "line": 3, "sha256": file_digest}] or
                re.fullmatch(r"[\da-f]{64}", record.get("scope_sha256", "")) is None or CODE in matches[0][1]):
            raise AssertionError("persisted search card lost its verification metadata or kept raw excerpts")

    journal = [json.loads(path.read_text(encoding="utf-8")) for path in (root / "journal").glob("*.json")]
    by_run = {row["run"]: row for row in journal if row.get("name") == TOOL}
    if set(by_run) != {runs[1][0], runs[2][0]}:
        raise AssertionError("expected one execution receipt per search Run")
    for index, status, approval in [(1, "denied", False), (2, "completed", True)]:
        row = by_run[runs[index][0]]
        case = "allow" if approval else "deny"
        if (row["wireCallId"] != audit.replies[case]["tool_calls"][0]["id"] or row["action"] != "step-1-action-1" or
                row["status"] != status or row["harnessApproved"] != approval or row["ownerCheckout"] != approval or
                row["scopeSha256"] != record["scope_sha256"] or not row["generation"]):
            raise AssertionError("receipt does not bind the actual wire identity, scope and decision")
        if approval and row.get("resultSha256") != hashlib.sha256(audit.tool_body).hexdigest():
            raise AssertionError("receipt does not prove the exact model-visible body")
        if not approval and "resultSha256" in row:
            raise AssertionError("denied search retained a result digest")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="loom-agent-search-") as temp:
        root = Path(temp)
        # The host derives its test application identity from the trial basename.
        primary, legacy = root / f"{root.name}-primary", root / f"{root.name}-legacy"
        legacy.mkdir()
        file_digest = fixture(primary)
        audit = Audit(primary)
        with audit_model_calls(audit.classify, partial(WorkspaceSearchHandler, audit=audit)) as (endpoint, events):
            env = dict(os.environ, LOOM_AI_VLLM_ENDPOINT=endpoint,
                       LOOM_AI_TEST_FILES_PACKAGE=sys.argv[1], LOOM_AI_TEST_SEARCH_PRIOR_HARNESS=sys.argv[2])
            for directory, phase in ((legacy, "legacy-agent-workspace-search"), (primary, "live-agent-workspace-search")):
                subprocess.run([*sys.argv[3:], phase], env=dict(env, LOOM_AI_AGENT_WORKSPACE_SEARCH_TRIAL=str(directory)),
                               timeout=270, check=True)
            if events != ["seed", "deny", "allow", "result"]:
                raise AssertionError(f"unexpected requests during workspace search or cold reopen: {events}")
        verify_history(primary, audit, file_digest)
    print("Actual WSL wire call ID and scoped result matched the approved Harness receipt. Denial made no checkout or follow-up request.")
    print("Installed result opened the verified line, retained its receipt after restart, and refused replacement bytes.")
