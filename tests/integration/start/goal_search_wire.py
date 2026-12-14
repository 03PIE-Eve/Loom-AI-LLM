"""Check installed goal search across processes, forwarding only approved synthetic input to local vLLM."""
import contextlib
import hashlib
import http.client
import json
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile

from loopback_audit import Audit, audit

TOOL = "search_workspace_text"
QUERY = "LoomGoalSearchNeedle"
CODE = "63287541"
FILE = "north/entry.md"
EXCERPT = f"{QUERY} verification number {CODE}."
NORTH = f"Notebook\nSelected entry\n{EXCERPT}\nPRIVATE_UNMATCHED_NORTH\n".encode()
PROJECTION = {"matches": [{"file": FILE, "line": 3, "excerpt": EXCERPT}], "skipped_files": 0, "truncated": False}
OBJECTIVE = (f'Call {TOOL} exactly once with the query "{QUERY}" in the authorized directory. '
             "Wait for its result and report the verification number from the matching excerpt. "
             "Never guess the number or ask for another file reading tool. "
             "Once verified, put the digits alone in report, with disposition complete.")
PRIVATE = ("PRIVATE_UNMATCHED_NORTH", "PRIVATE_OTHER_FOLDER", "south/entry.md", "90909090")
SYNTHETIC = ("deny", "move", "revoke")
STAGES = ("deny", "inspect", "approve", "reopen")


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def compact(value):
    return json.dumps(value, ensure_ascii=False, separators=(",", ":"))


def digest(content):
    return hashlib.sha256(content).hexdigest()


def fixture(root):
    (root / "objective.txt").write_text(OBJECTIVE, encoding="utf-8")
    (root / "corpus/north").mkdir(parents=True)
    (root / "corpus/south").mkdir()
    (root / "corpus" / FILE).write_bytes(NORTH)
    (root / "corpus/south/entry.md").write_bytes(f"{QUERY} PRIVATE_OTHER_FOLDER 90909090\n".encode())


def assistant(lines):
    """Recover the exact assistant envelope, including streamed argument fragments."""
    text, calls = [], {}
    require(any(line.strip() == b"data: [DONE]" for line in lines), "Incomplete model stream")
    for line in lines:
        if not line.startswith(b"data:") or line[5:].strip() == b"[DONE]":
            continue
        for choice in json.loads(line[5:]).get("choices", []):
            require(choice.get("index", 0) == 0, "Unexpected provider choice")
            delta = choice.get("delta", {})
            text.append(delta.get("content") or "")
            for part in delta.get("tool_calls") or []:
                call = calls.setdefault(part["index"], {"id": "", "type": "function",
                                                        "function": {"name": "", "arguments": ""}})
                call["id"] += part.get("id") or ""
                function = part.get("function") or {}
                for key in ("name", "arguments"):
                    call["function"][key] += function.get(key) or ""
    return {"role": "assistant", "content": "".join(text), "tool_calls": list(calls.values())}


def synthetic(event, stage):
    if event == "search":
        delta = {"role": "assistant", "content": "", "tool_calls": [
            {"index": 0, "id": "goal-search-" + stage, "type": "function",
             "function": {"name": TOOL, "arguments": compact({"query": QUERY})}}]}
    else:
        delta = {"role": "assistant", "content": compact({"report": CODE, "disposition": "complete"})}
    data = {"choices": [{"index": 0, "delta": delta, "finish_reason": "tool_calls" if event == "search" else "stop"}]}
    usage = {"choices": [], "usage": {"prompt_tokens": 73, "completion_tokens": 9, "total_tokens": 82}}
    return [b"data: " + compact(body).encode() + b"\n\n" for body in (data, usage)] + [b"data: [DONE]\n\n"]


class Probe:
    def __init__(self, root, model, fake):
        self.root, self.model, self.fake = root, model, fake
        self.stage = ""
        self.calls, self.reports = {}, {}
        self.events, self.errors = [], []
        self.projection = None
        fixture(root)

    def permitted(self, index, packet):
        try:
            expected = {"deny": ["search"], "move": ["search"], "revoke": ["search"],
                        "approve": ["search", "report"]}.get(self.stage, [])
            position = len([item for item in self.events if item[0] == self.stage])
            require(position < len(expected) and index == len(self.events), "Unexpected goal request or cold replay")
            event = expected[position]
            self.check_packet(event, packet)
            self.events.append((self.stage, event))
            return True
        except Exception as error:
            self.errors.append(str(error))
            return False

    def check_packet(self, event, packet):
        messages = packet["messages"]
        encoded = compact(packet)
        require(all(value not in encoded for value in (*PRIVATE, self.root.name)), "Private file data or root in request")
        base = {"model": self.model, "stream": True, "stream_options": {"include_usage": True},
                "max_tokens": 2048, "chat_template_kwargs": {"enable_thinking": False}, "messages": messages}
        require(messages[0]["role"] == "system" and TOOL in messages[0]["content"]
                and messages[1]["role"] == "user" and json.loads(messages[1]["content"]) ==
                {"objective": OBJECTIVE, "round": 2 if self.stage == "approve" else 1, "previous_reports": []},
                "Goal or history scope changed")
        if event == "search":
            tools = packet["tools"]
            require(packet == dict(base, tools=tools) and len(tools) == 1 and len(messages) == 2 and CODE not in encoded,
                    "Unapproved contents or tools in search request")
            fn = tools[0]["function"]
            params = fn["parameters"]
            require(tools[0]["type"] == "function" and fn["name"] == TOOL and params["required"] == ["query"]
                    and set(params["properties"]) == {"query"} and not params["additionalProperties"],
                    "Goal search offered a wider capability")
            return
        schema = packet["response_format"]
        require(packet == dict(base, response_format=schema) and schema["json_schema"]["name"] == "loom_goal_round"
                and len(messages) == 4, "Final round must have only one authorized tool exchange")
        require((self.root / "goal-search-approve.json").is_file(), "Result sent before an explicit approval")
        original = self.calls["approve"]
        require(messages[2] == original, "Original provider call changed")
        receipt = messages[3]
        require(receipt == {"role": "tool", "tool_call_id": original["tool_calls"][0]["id"],
                            "content": receipt["content"]} and json.loads(receipt["content"]) == PROJECTION,
                "Wrong search result, excerpt, path or provider call ID")
        self.projection = receipt["content"].encode()

    def response(self, event, lines):
        reply = assistant(lines)
        if event == "search":
            tools = reply["tool_calls"]
            require(len(tools) == 1 and tools[0]["id"] and tools[0]["function"]["name"] == TOOL
                    and json.loads(tools[0]["function"]["arguments"]) == {"query": QUERY},
                    "The model did not request one exact literal search")
            self.calls[self.stage] = reply
        else:
            report = json.loads(reply["content"])
            require(not reply["tool_calls"] and set(report) == {"report", "disposition"}
                    and report["disposition"] == "complete" and CODE in report["report"], "Invalid goal report")
            self.reports[self.stage] = report["report"].strip()


class Handler(Audit):
    def forward(self, index, payload):
        probe = self.server.permitted.__self__
        stage, event = probe.events[index]
        try:
            require(not self.headers.get("Authorization"), "Unexpected credential in isolated goal audit")
            if stage in SYNTHETIC or probe.fake:
                lines = synthetic(event, stage)
            else:
                with contextlib.closing(http.client.HTTPConnection("127.0.0.1", self.server.upstream, timeout=75)) as client:
                    client.request("POST", self.path, payload, {"Content-Type": "application/json", "Accept": "text/event-stream"})
                    response = client.getresponse()
                    require(response.status == 200, f"vLLM returned HTTP {response.status}")
                    lines = list(iter(response.readline, b""))
            probe.response(event, lines)
        except Exception as error:
            probe.errors.append(str(error))
            self.send_error(502, "Goal search audit failed")
            return
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()
        self.wfile.writelines(lines)


def verify_turn(probe, db, row, owner, journal, stage):
    run, status, text, ordinal = row
    approved = stage == "approve"
    marker = json.loads((probe.root / f"goal-search-{stage}.json").read_text(encoding="utf-8"))
    wire = probe.calls[stage]["tool_calls"][0]["id"]
    scope = digest(compact([*owner, "north"]).encode())
    require(marker == {"run": run, "action": journal["action"]} and journal["run"] == run and journal["name"] == TOOL
            and journal["wireCallId"] == wire and journal["scopeSha256"] == scope and journal["generation"],
            "UI action, Harness receipt or directory identity mismatch")
    require(ordinal == (2 if approved else 1) and status == ("completed" if approved else "cancelled")
            and text == probe.reports.get(stage, ""), "Unexpected goal run status or report")
    raw = db.execute("SELECT kind,text FROM events WHERE run=? AND kind LIKE 'goal_workspace_search_%'", (run,)).fetchall()
    events = {key: json.loads(value) for key, value in raw}
    authority = {"version": 1, "workspace": owner[0], "directory": "north", "scope_sha256": scope,
                 "generation": journal["generation"]}
    identity = {"step": 1, "call_id": wire, "action_id": marker["action"], "scope_sha256": scope,
                "generation": journal["generation"]}
    require(len(events) == len(raw) and events.pop("goal_workspace_search_authority") == authority,
            "Duplicate or incorrect goal authority")
    if stage in ("deny", "approve"):
        require(events.pop("goal_workspace_search_decision") ==
                dict(identity, version=1, allow=approved, query_sha256=digest(QUERY.encode())), "Incorrect saved decision")
    if approved:
        result = digest(probe.projection)
        expected = dict(authority, **identity, result_sha256=result, query=QUERY, skipped_files=0, truncated=False,
                        hits=[{"file": FILE, "line": 3, "sha256": digest(NORTH)}])
        require(events.pop("goal_workspace_search_result") == expected and journal["status"] == "completed"
                and journal["harnessApproved"] and journal["ownerCheckout"] and journal["resultSha256"] == result,
                "Missing or mismatched approved receipt")
    else:
        expected = ("denied",) if stage == "deny" else ("cancelled", "unavailable")
        require(journal["status"] in expected and not journal["harnessApproved"] and not journal["ownerCheckout"]
                and "resultSha256" not in journal, "Cancellation did not prevent checkout")
    require(not events, "Unexpected stored goal result or approval")


def verify_history(probe, endpoint, stages):
    require(not any(p.is_file() for p in (probe.root / "journal" / "workspace-search-artifacts").rglob("*")),
            "Goal search retained extended hits outside the approved projection")
    uri = (probe.root / "history/history.sqlite3").as_uri() + "?mode=ro"
    receipts = [json.loads(path.read_text(encoding="utf-8")) for path in (probe.root / "journal").glob("*.json")]
    with contextlib.closing(sqlite3.connect(uri, uri=True)) as db:
        owner, = db.execute("SELECT id,root_path,root_identity FROM workspaces WHERE name='Goal corpus'").fetchall()
        require(Path(owner[1]).resolve() == (probe.root / "corpus").resolve() and owner[2], "Unexpected workspace root")
        saved, = db.execute("""SELECT conversation,id,objective,revision,round_limit,admitted_rounds,status,active_run
                              FROM conversation_goals""").fetchall()
        conversation, goal = saved[:2]
        require(saved[2:] == (OBJECTIVE, 1, 2, len(stages), "completed" if "approve" in stages else "paused", None),
                "Wrong goal owner, status or round budget")
        moved = db.execute("SELECT workspace FROM conversations WHERE id=?", (conversation,)).fetchone()[0] != owner[0]
        require(moved == ("move" in stages), "Unexpected workspace change")
        rows = db.execute("""SELECT r.id,r.status,r.text,g.ordinal FROM runs r JOIN tasks t ON r.task=t.id
                             JOIN goal_rounds g ON g.run=r.id
                             WHERE r.conversation=? AND g.goal=? AND g.revision=1 AND t.prompt=? AND t.mode='goal'
                               AND t.provider='vllm' AND t.model=? AND t.endpoint=? ORDER BY g.ordinal""",
                          (conversation, goal, OBJECTIVE, probe.model, endpoint)).fetchall()
        require(len(stages) == len(rows) == len(receipts) == db.execute("SELECT count(*) FROM runs").fetchone()[0],
                "Unexpected number of runs or action journals")
        require(not db.execute("SELECT count(*) FROM materials").fetchone()[0], "Search created a material")
        for stage, row in zip(stages, rows):
            receipt, = [item for item in receipts if item["run"] == row[0]]
            verify_turn(probe, db, row, owner, receipt, stage)
        events = db.execute("SELECT run,kind,text FROM events ORDER BY seq").fetchall()
        require(not any(value in compact(events) for value in (*PRIVATE, EXCERPT)), "Raw excerpt stored in events")
        return saved, rows, events, sorted(receipts, key=lambda item: item["run"])


def run(exe, runtime, packages, model, port, mode="live"):
    require(mode in ("live", "synthetic"), "Expected live or synthetic mode")
    for stages in (STAGES, ("revoke",), ("move",)):
        with tempfile.TemporaryDirectory(prefix="loom-goal-search-") as trial:
            probe = Probe(Path(trial), model, mode == "synthetic")
            with audit(port, probe.permitted, 3 if stages == STAGES else 1, Handler) as local:
                endpoint = f"http://127.0.0.1:{local}/v1/chat/completions"
                active = []
                for stage in stages:
                    probe.stage = stage
                    if stage not in ("inspect", "reopen"):
                        active.append(stage)
                    try:
                        subprocess.run([exe, runtime, packages, f"--goal-search-{stage}", model, str(local), trial],
                                       check=True, timeout=180 if stage == "approve" else 45)
                    except subprocess.SubprocessError as error:
                        raise RuntimeError(f"{stage} failed. Requests: {probe.events}, audit: {probe.errors}") from error
                    require(not probe.errors, f"Wire errors during {stage}: {probe.errors}")
                    current = verify_history(probe, endpoint, active)
                    if stage in ("inspect", "reopen"):
                        require(previous == current, "A cold reopen changed the goal, receipts, runs or public events")
                    previous = current
    print(f"{mode}: one denied search, explicit retry with a fresh approval, Files retirement and workspace move. "
          "Only the approved scope reached the model and both cold opens were silent.")


if __name__ == "__main__":
    run(*sys.argv[1:])
