"""Exercise installed path and regex tools with the actual WSL model."""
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

from agent_workspace_search_wire import SEED, provider_assistant
from local_wire_audit import AuditHandler, audit_model_calls


GLOB, REGEX = "find_workspace_paths", "search_workspace_regex"
GLOB_PATTERN, REGEX_PATTERN = "**/*.report.md", "LoomRegex[0-9]+"
PATH, CODE = "north/current.report.md", "24789163"
MATCH = f"LoomRegex{CODE}"
EXCERPT = f"🧪 {MATCH} scoped number"
SYSTEM_PREFIX = "You can call at most one advertised workspace tool in the user's selected directory. "
PROPOSALS = {
    "deny": (GLOB, {"pattern": GLOB_PATTERN},
             f'Call {GLOB} exactly once with pattern "{GLOB_PATTERN}". Wait for approval before answering.'),
    "glob": (GLOB, {"pattern": GLOB_PATTERN},
             f'Call {GLOB} exactly once with pattern "{GLOB_PATTERN}". Return the relative path from the result.'),
    "regex": (REGEX, {"pattern": REGEX_PATTERN, "include": GLOB_PATTERN},
              f'Call {REGEX} exactly once with pattern "{REGEX_PATTERN}" and include "{GLOB_PATTERN}". '
              "Return the eight-digit verification number from the matched line."),
}


def fixture(root):
    records = root / "records"
    (records / "north").mkdir(parents=True)
    (records / "south").mkdir()
    source = f"Notebook\nSelected entry\n{EXCERPT}\nPRIVATE_UNMATCHED_NORTH\n".encode()
    selected = records / PATH
    selected.write_bytes(source)
    (records / "north/filtered.txt").write_text("LoomRegex11123456 PRIVATE_FILTERED\n", encoding="utf-8")
    (records / "south/current.report.md").write_text("LoomRegex99987654 PRIVATE_OTHER_FOLDER\n", encoding="utf-8")
    for case, (_, _, prompt) in PROPOSALS.items():
        (root / f"{case}-prompt.txt").write_text(prompt, encoding="utf-8")
    return hashlib.sha256(source).hexdigest(), selected.stat().st_mtime_ns // 1_000_000


def valid_tool_set(tools):
    fields = {"search_workspace_text": {"query"}, GLOB: {"pattern"}, REGEX: {"pattern", "include"}}
    if len(tools) != len(fields):
        return False
    for tool in tools:
        if set(tool) != {"type", "function"} or tool["type"] != "function":
            return False
        fn = tool["function"]
        properties = fields.pop(fn.get("name"), None)
        required = "query" if fn.get("name") == "search_workspace_text" else "pattern"
        schema = fn.get("parameters", {})
        if (properties is None or schema.get("type") != "object" or
                set(schema.get("properties", {})) != properties or schema.get("required") != [required] or
                schema.get("additionalProperties") is not False or
                any(value.get("type") != "string" for value in schema["properties"].values())):
            return False
    return not fields


class Audit:
    def __init__(self, root, modified):
        self.root = root
        self.first = {}
        self.replies = {}
        self.bodies = {}
        self.results = {
            "glob": {"paths": [{"file": PATH, "modified_utc_ms": modified}], "skipped_files": 0, "truncated": False},
            "regex": {"matches": [{"file": PATH, "line": 3, "column": 3, "length": len(MATCH), "excerpt": EXCERPT}],
                      "skipped_files": 0, "truncated": False},
        }

    def classify(self, packet):
        messages = packet.get("messages", [])
        base = {"model": os.environ.get("LOOM_AI_VLLM_MODEL") or "qwen35-4b", "stream": True,
                "stream_options": {"include_usage": True}, "messages": messages}
        if packet == base and messages == [{"role": "user", "content": SEED}]:
            return "seed"
        encoded = json.dumps(packet, ensure_ascii=False).lower().replace("\\\\", "/")
        private = ("AGENT_WORKSPACE_PRIVATE_SEED", "PRIVATE_UNMATCHED_NORTH", "PRIVATE_FILTERED",
                   "PRIVATE_OTHER_FOLDER", "south/current.report.md", "north/filtered.txt", self.root.as_posix())
        if any(value.lower() in encoded for value in private) or len(messages) not in (2, 4):
            return None
        system, user = messages[:2]
        if (set(system) != {"role", "content"} or system["role"] != "system" or
                not system["content"].startswith(SYSTEM_PREFIX)):
            return None
        case = next((name for name, (_, _, prompt) in PROPOSALS.items()
                     if user == {"role": "user", "content": prompt}), None)
        if case is None:
            return None
        if len(messages) == 2:
            tools = packet.get("tools", [])
            if (case in self.first or packet != dict(base, tools=tools) or not valid_tool_set(tools) or
                    CODE in encoded or PATH in encoded):
                return None
            self.first[case] = messages
            return case
        assistant, result = messages[2:]
        if (case not in self.results or case in self.bodies or packet != base or messages[:2] != self.first.get(case) or
                assistant != self.replies.get(case) or not (self.root / f"{case}-pressed").is_file() or
                set(result) != {"role", "tool_call_id", "content"} or result["role"] != "tool" or
                result["tool_call_id"] != assistant["tool_calls"][0]["id"] or
                json.loads(result["content"]) != self.results[case]):
            return None
        self.bodies[case] = result["content"].encode()
        return f"{case}-result"


class WorkspaceQueryHandler(AuditHandler):
    def __init__(self, *args, audit):
        self.audit = audit
        super().__init__(*args)

    def response_lines(self, event, response):
        if event not in PROPOSALS:
            return super().response_lines(event, response)
        lines = list(super().response_lines(event, response))
        assistant = provider_assistant(lines)
        calls = assistant["tool_calls"]
        tool, arguments, _ = PROPOSALS[event]
        if len(calls) != 1 or not calls[0]["id"] or calls[0]["function"]["name"] != tool or \
                json.loads(calls[0]["function"]["arguments"]) != arguments:
            raise AssertionError(f"actual model did not issue a single {event} proposal: {calls}")
        self.audit.replies[event] = assistant
        return lines


def verify_history(root, audit, digest):
    uri = (root / "history/history.sqlite3").as_uri() + "?mode=ro"
    with contextlib.closing(sqlite3.connect(uri, uri=True)) as db:
        runs = db.execute("""SELECT r.id,t.conversation,t.prompt,r.status,t.mode,t.preset
                             FROM runs r JOIN tasks t ON t.id=r.task ORDER BY r.rowid""").fetchall()
        expected = [(SEED, "completed", "direct", "")] + [
            (prompt, "cancelled" if case == "deny" else "completed", "agent", "workspace-search")
            for case, (_, _, prompt) in PROPOSALS.items()
        ]
        if [row[2:] for row in runs] != expected or len({row[1] for row in runs}) != 1:
            raise AssertionError(f"incorrect durable query run outcomes: {runs}")
        matches = dict(db.execute("SELECT run,text FROM events WHERE kind='workspace_search_result'"))
        if set(matches) != {runs[2][0], runs[3][0]}:
            raise AssertionError("history must keep results solely for the two approved runs")

    receipt_files = (root / "journal").glob("*.json")
    journal = [json.loads(path.read_text(encoding="utf-8")) for path in receipt_files]
    journal = [row for row in journal if row.get("name") in (GLOB, REGEX)]
    receipts = {row["run"]: row for row in journal}
    if len(journal) != 3 or set(receipts) != {row[0] for row in runs[1:]}:
        raise AssertionError("the journal must contain exactly one receipt per proposed query")
    for (run, *_), (case, (tool, arguments, _)) in zip(runs[1:], PROPOSALS.items()):
        row = receipts[run]
        approved = case != "deny"
        if (row["name"] != tool or row["wireCallId"] != audit.replies[case]["tool_calls"][0]["id"] or
                row["action"] != "step-1-action-1" or not row["generation"] or
                row["status"] != ("completed" if approved else "denied") or
                row["harnessApproved"] is not approved or row["ownerCheckout"] is not approved or
                re.fullmatch(r"[\da-f]{64}", row["scopeSha256"]) is None):
            raise AssertionError(f"{case} receipt changed the model wire ID, scope, or decision")
        if not approved:
            if "resultSha256" in row:
                raise AssertionError("denied query recorded a result")
            continue
        if row.get("resultSha256") != hashlib.sha256(audit.bodies[case]).hexdigest():
            raise AssertionError(f"{case} receipt does not attest the exact result body")
        hit = {"file": PATH}
        if case == "regex":
            hit.update(line=3, column=3, length=len(MATCH), sha256=digest)
        card = json.loads(matches[run])
        if (card["version"] != 2 or card["kind"] != case or card["directory"] != "north" or
                card["query"] != arguments["pattern"] or card["include"] != arguments.get("include", "") or
                card["hits"] != [hit] or card["scope_sha256"] != row["scopeSha256"] or CODE in matches[run]):
            raise AssertionError(f"{case} card retained private content or lost reusable match metadata")
    if len({row["scopeSha256"] for row in journal}) != 1:
        raise AssertionError("different queries used a different authorized scope")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="loom-agent-query-") as temp:
        root = Path(temp)
        digest, modified = fixture(root)
        audit = Audit(root, modified)
        with audit_model_calls(audit.classify, partial(WorkspaceQueryHandler, audit=audit)) as (endpoint, events):
            env = dict(os.environ, LOOM_AI_VLLM_ENDPOINT=endpoint, LOOM_AI_TEST_FILES_PACKAGE=sys.argv[1],
                       LOOM_AI_AGENT_WORKSPACE_QUERY_TRIAL=str(root))
            subprocess.run([*sys.argv[2:], "live-agent-workspace-query"], env=env, timeout=350, check=True)
            if events != ["seed", "deny", "glob", "glob-result", "regex", "regex-result"]:
                raise AssertionError(f"unexpected requests during approval, query or cold reopen: {events}")
        verify_history(root, audit, digest)
    print("Actual local WSL model ran one approved path query and one scoped regex; denial made no checkout.")
    print("Both caller IDs and exact result bytes matched the Harness journal and the reopened result cards.")
