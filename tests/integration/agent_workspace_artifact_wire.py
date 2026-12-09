"""Verify installed local search artifacts without enlarging the vLLM projection."""
from contextlib import closing
from functools import partial
import json
import os
from pathlib import Path
import re
import sqlite3
import subprocess
import sys
import tempfile

from agent_workspace_query_wire import valid_tool_set
from agent_workspace_read_wire import CODE, NEEDLE, READ, SEARCH, compact, read_tool_set, sha
from agent_workspace_search_wire import provider_assistant
from local_wire_audit import AuditHandler, audit_model_calls


TOTAL, PROJECTED = 24, 20
PRIVATE = ("PRIVATE_PRECEDING_LINE", "PRIVATE_OTHER_ROOT", "PRIVATE_OTHER_FOLDER",
           "south/readback.md", "other-root-only.md")
PROMPT = (
    f'First call {SEARCH} exactly once with query "{NEEDLE}". '
    f'After the search, call {READ} exactly once for the first relative filename '
    'in the tool result. Copy its path exactly. Then reply with exactly the digits '
    'on the line beginning "Receipt code:" in the read result.'
)


def fixture(root):
    records = root / "records"
    (records / "north").mkdir(parents=True)
    (records / "south").mkdir()
    (root / "other-root").mkdir()
    files = {}
    for index in range(1, TOTAL + 1):
        path = f"north/record-{index:02}.md"
        excerpt = f"{NEEDLE} hit-{index:02}"
        text = f"{excerpt}\nReceipt code: {CODE}\nApproved UTF-8 proof: 🧪\n"
        source = f"PRIVATE_PRECEDING_LINE\nNotebook heading\n{text}".encode()
        (records / path).write_bytes(source)
        files[path] = (excerpt, text, sha(source))
    (records / "south/readback.md").write_bytes(f"{NEEDLE} PRIVATE_OTHER_FOLDER\n".encode())
    (root / "other-root/other-root-only.md").write_bytes(f"{NEEDLE} PRIVATE_OTHER_ROOT\n".encode())
    (root / "read-prompt.txt").write_bytes(PROMPT.encode())
    (root / "full-matches.txt").write_bytes("\n".join(files).encode())
    return files


class Audit:
    def __init__(self, root, files):
        self.root = root
        self.files = files
        self.replies = {}
        self.bodies = {}
        self.projected = []
        self.first = None
        self.followup = None
        self.selected = None
        self.live = True

    def authorized_body(self, phase, assistant, result):
        expected = self.replies.get(phase)
        if (expected is None or not (self.root / f"{phase}-allowed").exists()
                or assistant != expected or set(result) != {"role", "tool_call_id", "content"}
                or result.get("role") != "tool" or result.get("tool_call_id") != expected["tool_calls"][0]["id"]
                or not isinstance(result.get("content"), str)):
            return None
        body = result["content"].encode()
        return body if len(body) <= 4096 else None

    def check_projection(self, body):
        obj = json.loads(body)
        matches = obj.get("matches")
        if (not isinstance(matches, list) or len(matches) != PROJECTED
                or obj != {"matches": matches, "skipped_files": 0, "truncated": True}):
            return False
        paths = []
        for hit in matches:
            path = hit.get("file")
            if path not in self.files or hit != {"file": path, "line": 3, "excerpt": self.files[path][0]}:
                return False
            paths.append(path)
        if len(set(paths)) != PROJECTED:
            return False
        self.projected = paths
        (self.root / "projected-matches.txt").write_bytes("\n".join(paths).encode())
        omitted = sorted(set(self.files) - set(paths))
        (self.root / "artifact-preview-path.txt").write_bytes(omitted[0].encode())
        (self.root / "stale-artifact-preview-path.txt").write_bytes(omitted[1].encode())
        return True

    def classify(self, request):
        messages = request.get("messages", [])
        tools = request.get("tools", [])
        base = {"model": os.environ.get("LOOM_AI_VLLM_MODEL") or "qwen35-4b",
                "stream": True, "stream_options": {"include_usage": True}, "messages": messages}
        wire = json.dumps(request, ensure_ascii=False).replace("\\\\", "/").lower()
        if (not self.live or len(messages) not in (2, 4, 6)
                or any(value.lower() in wire for value in (*PRIVATE, self.root.as_posix()))):
            return None
        system, user = messages[:2]
        if (set(system) != {"role", "content"} or system["role"] != "system"
                or user != {"role": "user", "content": PROMPT}):
            return None
        if len(messages) < 6 and (CODE in wire or "approved utf-8 proof" in wire):
            return None
        if len(messages) == 2:
            if (self.first is not None or request != dict(base, tools=tools) or not valid_tool_set(tools)
                    or any(path in wire for path in self.files)):
                return None
            self.first = messages
            return "search"
        projection = self.authorized_body("search", *messages[2:4])
        if self.first is None or projection is None:
            return None
        if len(messages) == 4:
            if (self.followup is not None or request != dict(base, tools=tools)
                    or not read_tool_set(tools) or not self.check_projection(projection)):
                return None
        if any(path in wire or self.files[path][0].lower() in wire for path in set(self.files) - set(self.projected)):
            return None
        if len(messages) == 4:
            self.bodies["search"] = projection
            self.followup = messages[1:]
            return "read"
        scoped = self.authorized_body("read", *messages[4:])
        if ("read" in self.bodies or request != base or messages[:2] != self.first
                or messages[1:4] != self.followup or projection != self.bodies["search"]
                or scoped is None or json.loads(scoped) != {
                    "file": self.selected, "first_line": 3, "text": self.files[self.selected][1], "truncated": True}):
            return None
        self.bodies["read"] = scoped
        return "answer"


class ArtifactHandler(AuditHandler):
    def __init__(self, *args, audit):
        self.audit = audit
        super().__init__(*args)

    def response_lines(self, event, response):
        if event == "answer":
            return super().response_lines(event, response)
        lines = list(super().response_lines(event, response))
        assistant = provider_assistant(lines)
        calls = assistant["tool_calls"]
        expected = SEARCH if event == "search" else READ
        if len(calls) != 1 or not calls[0]["id"] or calls[0]["function"]["name"] != expected:
            raise AssertionError(f"Actual vLLM did not request {expected}: {calls}")
        arguments = json.loads(calls[0]["function"]["arguments"])
        if event == "search" and arguments != {"query": NEEDLE}:
            raise AssertionError("Actual vLLM did not request the exact search")
        if event == "read":
            path = arguments.get("file")
            if arguments != {"file": path} or path not in self.audit.projected:
                raise AssertionError("Actual vLLM did not request a projected path")
            self.audit.selected = path
            (self.audit.root / "read-path.txt").write_bytes(path.encode())
        self.audit.replies[event] = assistant
        return lines


def verify_history(root, audit):
    uri = (root / "history/history.sqlite3").as_uri() + "?mode=ro"
    with closing(sqlite3.connect(uri, uri=True)) as db:
        runs = db.execute("SELECT r.id,t.prompt,r.status FROM runs r JOIN tasks t ON t.id=r.task").fetchall()
        if len(runs) != 1 or runs[0][1:] != (PROMPT, "completed"):
            raise AssertionError("Expected exactly one completed search and read Run")
        run = runs[0][0]
        events = db.execute(
            "SELECT update_id,kind FROM events WHERE run=? AND kind IN ('approval_requested','decision_allowed') ORDER BY seq",
            (run,)).fetchall()
        records = db.execute("SELECT text FROM events WHERE run=? AND kind='workspace_search_result'", (run,)).fetchall()
        refs = db.execute("SELECT text FROM events WHERE run=? AND kind='workspace_search_artifact'", (run,)).fetchall()
    if events != [("step-1-action-1", "approval_requested"), ("llm.decision/step-1-action-1", "decision_allowed"),
                  ("step-2-action-1", "approval_requested"), ("llm.decision/step-2-action-1", "decision_allowed")]:
        raise AssertionError("The conversation did not retain both approvals")
    rows = [json.loads(path.read_bytes()) for path in (root / "journal").glob("*.json")]
    receipts = {row["name"]: row for row in rows}
    if len(rows) != 2 or set(receipts) != {SEARCH, READ}:
        raise AssertionError("Local result viewing did not preserve the two original receipts")
    for index, (phase, tool) in enumerate((("search", SEARCH), ("read", READ)), 1):
        row = receipts[tool]
        if (row["run"] != run or row["action"] != f"step-{index}-action-1" or row["status"] != "completed"
                or row["harnessApproved"] is not True or row["ownerCheckout"] is not True
                or row["wireCallId"] != audit.replies[phase]["tool_calls"][0]["id"]
                or row["resultSha256"] != sha(audit.bodies[phase])):
            raise AssertionError(f"Invalid {tool} receipt for the audited projection")
    scope = receipts[SEARCH]["scopeSha256"]
    selected = audit.selected
    digest = audit.files[selected][2]
    if (receipts[READ]["fileSha256"] != digest
            or receipts[READ]["selectionSha256"] != sha(compact([scope, selected, digest, 3]))):
        raise AssertionError("The read receipt did not bind the projected path and source digest")
    artifacts = list((root / "journal/workspace-search-artifacts").glob("*.json"))
    if len(artifacts) != 1:
        raise AssertionError("Expected exactly one durable full artifact")
    record = json.loads(artifacts[0].read_bytes())
    body = record.get("body", {})
    hits = body.get("hits", [])
    expected = {path: {"file": path, "line": 3, "excerpt": excerpt, "sha256": file_sha}
                for path, (excerpt, _, file_sha) in audit.files.items()}
    if (record.get("version") != 1 or record.get("run_id") != run or record.get("action_id") != "step-1-action-1"
            or record.get("scope_sha256") != scope or record.get("projection_sha256") != sha(audit.bodies["search"])
            or not re.fullmatch(r"[0-9a-f]{64}", record.get("id", ""))
            or record.get("sha256") != sha(compact(body)) or len(hits) != TOTAL
            or body != {"kind": "literal", "hits": hits, "skipped_files": 0, "truncated": False}
            or {hit["file"]: hit for hit in hits} != expected
            or [hit["file"] for hit in hits[:PROJECTED]] != audit.projected):
        raise AssertionError("The local artifact lost original hits or did not bind the scope and projection digests")
    if (len(records) != 1 or any(path in records[0][0] for path in set(audit.files) - set(audit.projected))
            or any(excerpt in records[0][0] for excerpt, _, _ in audit.files.values())):
        raise AssertionError("The SQLite event must retain only compact hits and the artifact reference")
    card = json.loads(records[0][0])
    if [hit["file"] for hit in card.get("hits", [])] != audit.projected:
        raise AssertionError("The fallback card lost the projected paths")
    if len(refs) != 1:
        raise AssertionError("Expected one artifact reference on the original completed Run")
    ref = json.loads(refs[0][0])
    owner = ref.pop("owner_sha256", "")
    names = ("version", "id", "action_id", "scope_sha256", "projection_sha256", "sha256")
    if not re.fullmatch(r"[0-9a-f]{64}", owner) or ref != {name: record[name] for name in names}:
        raise AssertionError("The history reference does not bind the committed local artifact")
    saved = {path.relative_to(root): path.read_bytes() for path in (*artifacts, *(root / "journal").glob("*.json"))}
    return saved, records, refs


def main():
    files_package, previous_harness, *args = sys.argv[1:]
    with tempfile.TemporaryDirectory(prefix="loom-search-artifact-") as temp:
        root = Path(temp)
        audit = Audit(root, fixture(root))
        with audit_model_calls(audit.classify, partial(ArtifactHandler, audit=audit)) as (endpoint, calls):
            env = dict(os.environ, LOOM_AI_VLLM_ENDPOINT=endpoint, LOOM_AI_TEST_FILES_PACKAGE=files_package,
                       LOOM_AI_TEST_ARTIFACT_PRIOR_HARNESS=previous_harness, LOOM_AI_ARTIFACT_TRIAL=temp)
            subprocess.run([*args, "live-agent-workspace-artifact"], env=env, timeout=260, check=True)
            if calls != ["search", "read", "answer"]:
                raise AssertionError(f"Expected three model requests after two approvals: {calls}")
            committed = verify_history(root, audit)
            audit.live = False
            (root / "records/north/record-new.md").write_bytes(f"{NEEDLE} newly added after completion\n".encode())
            for phase in ("reopen", "legacy", "restore"):
                timeout = 45 if phase == "reopen" else 70
                subprocess.run([*args, f"{phase}-agent-workspace-artifact"], env=env, timeout=timeout, check=True)
                if calls != ["search", "read", "answer"]:
                    raise AssertionError(f"Viewing saved results in {phase} made a model request: {calls}")
                if verify_history(root, audit) != committed:
                    raise AssertionError(f"Viewing saved results in {phase} changed the committed artifact or receipts")
    print("24 original local hits, 20 model hits, two distinct approvals, and three real local vLLM requests.")
    print("Cold reopen and Harness 0.7.0 rollback reuse the same history with zero model requests.")


if __name__ == "__main__":
    main()
