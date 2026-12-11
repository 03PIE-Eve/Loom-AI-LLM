"""Drive installed goal search through the real Harness and Files packages."""

import contextlib
from functools import partial
import hashlib
import http.client
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile

from agent_workspace_search_wire import provider_assistant
from goal_control_wire import EMPTY_PARAMETERS, PAUSE, READ, RESPONSE_FORMAT, SEED, USAGE
from local_wire_audit import AuditHandler, audit_model_calls


SEARCH = "search_workspace_text"
QUERY = "LoomGoalSearchNeedle"
PATH = "north/entry.md"
CODE = "63287541"
EXCERPT = f"{QUERY} verification number {CODE}."
NORTH = f"Notebook\nSelected entry\n{EXCERPT}\nPRIVATE_UNMATCHED_NORTH\n".encode()
PROJECTED = {"matches": [{"file": PATH, "line": 3, "excerpt": EXCERPT}], "skipped_files": 0, "truncated": False}
PRIVATE = ("GOAL_PRIVATE_SEED", "PRIVATE_UNMATCHED_NORTH", "PRIVATE_OTHER_FOLDER", "PRIVATE_OTHER_ROOT", "south/entry.md")
EXACT_QUERY = {"type": "object", "properties": {"query": {"type": "string"}}, "required": ["query"],
               "additionalProperties": False}
PHASE = "goal-workspace-search-"


def digest(raw):
    return hashlib.sha256(raw).hexdigest()


def compact(value):
    return json.dumps(value, ensure_ascii=False, separators=(",", ":")).encode()


def fixture(trial, live):
    for directory in ("records/north", "records/south", "other-root/north"):
        (trial / directory).mkdir(parents=True)
    (trial / "records" / PATH).write_bytes(NORTH)
    (trial / "records/south/entry.md").write_text(f"{QUERY} PRIVATE_OTHER_FOLDER 90909090\n", encoding="utf-8")
    (trial / "other-root" / PATH).write_text(f"{QUERY} PRIVATE_OTHER_ROOT 80808080\n", encoding="utf-8")
    common = (f'Call {SEARCH} exactly once with the query "{QUERY}" in the authorized directory. '
              "Wait for its result and report the verification number from the matching excerpt. "
              "Never guess the number or ask for another file reading tool.")
    if live:
        objective = common + " Once verified, put the digits alone in report, with disposition complete."
    else:
        objective = common + (" In round 1 record the verified result and ask to pause before the final report. "
                              "In round 2 verify with a fresh authorized search and then complete.")
    (trial / "objective.txt").write_text(objective, encoding="utf-8")
    return objective


class SearchRound:
    def __init__(self, ordinal):
        self.ordinal = ordinal
        self.requests = []
        self.exchanges = []
        self.usage = []
        self.projected_body = None
        self.report = None
        self.disposition = None

    def call(self, tool):
        return next(((index, assistant["tool_calls"][0]) for index, (name, assistant) in enumerate(self.exchanges, 1)
                     if name == tool), (None, None))

    def offers(self):
        if not self.exchanges:
            return [READ, SEARCH, PAUSE]
        if len(self.exchanges) == 2 or self.exchanges[-1][0] == PAUSE:
            return []
        return [SEARCH, PAUSE] if self.exchanges[-1][0] == READ else [PAUSE]


class Probe:
    def __init__(self, trial, live):
        self.trial = trial
        self.live = live
        self.objective = fixture(trial, live)
        self.model = os.environ.get("LOOM_AI_VLLM_MODEL") or "qwen35-4b"
        self.phase = ""
        self.current = None
        self.rounds = []
        self.seed = None
        self.requests = []
        self.errors = []

    def select_phase(self, phase):
        self.phase = phase
        self.current = None
        if phase != "inspect":
            self.current = SearchRound(len(self.rounds) + 1)
            self.rounds.append(self.current)

    def classify(self, packet):
        try:
            event = self.verify_request(packet)
        except (AssertionError, KeyError, TypeError, ValueError) as error:
            self.wire_error(f"{self.phase}: {error}")
            return None
        self.requests.append(packet)
        return event

    def wire_error(self, message):
        self.errors.append(message)
        (self.trial / "goal-search-wire-error").touch()

    def verify_request(self, packet):
        messages = packet["messages"]
        base = {"model": self.model, "stream": True, "stream_options": {"include_usage": True}, "messages": messages}
        if messages == [{"role": "user", "content": SEED}]:
            assert self.phase in ("approve", "deny", "revoke", "move") and not self.requests and packet == base, packet
            return "seed"

        current = self.current
        assert self.seed == "49" and current and current.report is None, ("unexpected model call", self.phase, packet)
        assert len(current.requests) == len(current.exchanges) <= 2, (current.ordinal, current.requests, packet)
        encoded = json.dumps(packet, ensure_ascii=False).replace("\\\\", "/")
        assert not any(secret in encoded for secret in (*PRIVATE, self.trial.as_posix())), ("out-of-scope data", packet)

        tools = packet.get("tools", [])
        offers = current.offers()
        assert [tool["function"]["name"] for tool in tools] == offers, ("wrong goal tool offers", tools, offers)
        for tool in tools:
            function = tool["function"]
            parameters = dict(function["parameters"])
            if function["name"] == SEARCH:
                assert set(parameters["properties"]) == {"query"} and parameters["properties"]["query"]["type"] == "string", tool
                parameters["properties"] = {"query": {"type": "string"}}
            expected = EXACT_QUERY if function["name"] == SEARCH else EMPTY_PARAMETERS
            assert tool["type"] == "function" and parameters == expected, tool
        expected = dict(base, max_tokens=2048, chat_template_kwargs={"enable_thinking": False})
        expected.update({"tools": tools} if offers else {"response_format": RESPONSE_FORMAT})
        assert packet == expected, ("unexpected request parameters", packet)

        before = [item.report for item in self.rounds[:-1]]
        assert len(messages) == 2 + 2 * len(current.exchanges), ("unexpected goal continuation", messages)
        assert messages[0]["role"] == "system" and messages[0]["content"], messages[0]
        assert messages[1]["role"] == "user" and json.loads(messages[1]["content"]) == {
            "objective": self.objective, "round": current.ordinal, "previous_reports": before,
        }, messages[1]
        if current.ordinal == 1 and not current.exchanges:
            assert CODE not in encoded, "the search result was included before approval"
        for index, (tool, original) in enumerate(current.exchanges):
            assistant, result = messages[2 + 2 * index:4 + 2 * index]
            call_id = original["tool_calls"][0]["id"]
            assert assistant == original, ("provider call was rewritten", assistant, original)
            assert set(result) == {"role", "tool_call_id", "content"} and result["role"] == "tool" and result["tool_call_id"] == call_id, result
            if tool == SEARCH:
                marker = self.trial / ("allow-pressed" if current.ordinal == 1 else "resume-allow-pressed")
                assert marker.is_file() and marker.read_text(encoding="utf-8") == call_id, ("search result sent without approval", result)
                payload = PROJECTED
                current.projected_body = result["content"].encode()
            elif tool == READ:
                payload = {"status": "running", "objective": self.objective, "round": current.ordinal, "round_limit": 3}
            else:
                payload = {"status": "proposed"}
            assert json.loads(result["content"]) == payload, ("incorrect search or control receipt", result)
        current.requests.append(packet)
        return f"round-{current.ordinal}-step-{len(current.requests)}"

    def capture(self, event, lines):
        assistant = provider_assistant(lines)
        assert any(line.strip() == b"data: [DONE]" for line in lines), (event, b"".join(lines))
        calls = assistant["tool_calls"]
        if event == "seed":
            assert assistant["content"].strip() == "49" and not calls, assistant
            self.seed = "49"
            return
        current = self.current
        packets = (json.loads(line[5:]) for line in lines if line.startswith(b"data:") and line[5:].strip() != b"[DONE]")
        usage = [packet["usage"] for packet in packets if packet.get("usage") is not None]
        assert len(usage) == 1, (event, usage)
        tokens = tuple(usage[0][name] for name in USAGE)
        assert all(isinstance(value, int) and value >= 0 for value in tokens) and tokens[2] == tokens[0] + tokens[1], (event, tokens)
        current.usage.append(tokens)
        if calls:
            assert len(calls) == 1, (event, calls)
            call = calls[0]
            name = call["function"]["name"]
            assert name in current.offers() and call["id"], (event, call, current.offers())
            assert all(call["id"] != previous["tool_calls"][0]["id"] for _, previous in current.exchanges), (event, call)
            assert json.loads(call["function"]["arguments"]) == ({"query": QUERY} if name == SEARCH else {}), (event, call)
            assert name != PAUSE or current.call(SEARCH)[0], ("model proposed a pause before searching", event, call)
            current.exchanges.append((name, assistant))
            return

        response = json.loads(assistant["content"])
        assert set(response) == {"report", "disposition"} and current.projected_body is not None, (event, response)
        report = response["report"].strip()
        assert CODE in report and not any(marker in report for marker in PRIVATE), (event, response)
        if self.live:
            assert report == CODE, (event, response)
        paused = current.call(PAUSE)[0] is not None
        dispositions = ["continue" if paused else "complete"]
        if self.live:
            dispositions.append("blocked")
            if paused:
                dispositions.append("complete")
        assert response["disposition"] in dispositions, (event, response)
        current.report = report
        current.disposition = response["disposition"]
        report_file = "first-report.txt" if current.ordinal == 1 else "second-report.txt"
        (self.trial / report_file).write_text(report, encoding="utf-8")


def synthetic_reply(event):
    tool = {"round-1-step-1": SEARCH, "round-1-step-2": PAUSE, "round-2-step-1": SEARCH}.get(event)
    reports = {"round-1-step-3": (f"Verified north checkpoint {CODE}", "continue"),
               "round-2-step-2": (f"Completed the resumed lookup {CODE}", "complete")}
    if tool:
        arguments = f' {{ "query" : "{QUERY}" }} ' if tool == SEARCH else "{}"
        call = {"index": 0, "id": f"original/{event}.test", "type": "function",
                "function": {"name": tool, "arguments": arguments}}
        delta, finish = {"content": "Requesting the scoped operation.", "tool_calls": [call]}, "tool_calls"
    else:
        if event == "seed":
            text = "49"
        else:
            report, disposition = reports[event]
            text = json.dumps({"report": report, "disposition": disposition})
        delta, finish = {"content": text}, "stop"
    packet = {"choices": [{"index": 0, "delta": delta, "finish_reason": finish}], "usage": USAGE}
    return [b"data: " + compact(packet) + b"\n\n", b"data: [DONE]\n\n"]


class GoalSearchHandler(AuditHandler):
    def __init__(self, *args, probe):
        self.probe = probe
        super().__init__(*args)

    def forward(self, event, payload):
        if self.probe.live:
            try:
                super().forward(event, payload)
            except (OSError, http.client.HTTPException) as error:
                self.probe.wire_error(f"{event}: live transport failed: {error}")
            return
        lines = synthetic_reply(event)
        self.audit_reply(event, lines)
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()
        self.wfile.writelines(lines)

    def response_lines(self, event, response):
        lines = list(super().response_lines(event, response))
        self.audit_reply(event, lines)
        yield from lines

    def audit_reply(self, event, lines):
        try:
            self.probe.capture(event, lines)
        except (AssertionError, KeyError, TypeError, ValueError) as error:
            self.probe.wire_error(f"{event}: {error}. Response excerpt: {b''.join(lines)[:2048]!r}")


def history(trial):
    uri = (trial / "history/history.sqlite3").as_uri() + "?mode=ro"
    return contextlib.closing(sqlite3.connect(uri, uri=True))


def verify_search_run(db, run, current, scope_digest, workspace, journal, case):
    step, call = current.call(SEARCH)
    assert call and journal["wireCallId"] == call["id"] and journal["name"] == SEARCH, (call, journal)
    action = f"step-{step}-action-1"
    generation = journal["generation"]
    assert journal["action"] == action and journal["scopeSha256"] == scope_digest and generation, journal
    rows = db.execute("""SELECT kind,text FROM events WHERE run=? AND kind IN ('goal_workspace_search_authority',
                        'goal_workspace_search_decision','goal_workspace_search_result','goal_control_paused') ORDER BY seq""", (run,)).fetchall()
    events = {kind: json.loads(payload) for kind, payload in rows}
    assert len(events) == len(rows), rows
    authority = {"version": 1, "workspace": workspace, "directory": "north", "generation": generation, "scope_sha256": scope_digest}
    assert events.pop("goal_workspace_search_authority") == authority, events
    identity = {"action_id": action, "call_id": call["id"], "step": step, "generation": generation, "scope_sha256": scope_digest}
    if case != "revoke":
        assert events.pop("goal_workspace_search_decision") == {
            "version": 1, "allow": case != "deny", "query_sha256": digest(QUERY.encode()), **identity,
        }, events
    if case != "approve":
        expected = ("denied",) if case == "deny" else ("cancelled", "unavailable")
        assert (journal["status"] in expected and not journal["harnessApproved"] and not journal["ownerCheckout"] and
                "resultSha256" not in journal and not events), (journal, events)
        assert current.projected_body is None and current.report is None, current.report
        assert db.execute("SELECT COUNT(*) FROM events WHERE run=? AND kind IN ('workspace_search_result','workspace_search_artifact')",
                          (run,)).fetchone() == (0,)
        return

    result_digest = digest(current.projected_body)
    assert (journal["status"], journal["harnessApproved"], journal["ownerCheckout"], journal["resultSha256"]) == (
        "completed", True, True, result_digest), journal
    assert events.pop("goal_workspace_search_result") == {
        "version": 1, "query": QUERY, "workspace": workspace, "directory": "north", "truncated": False, "skipped_files": 0,
        "hits": [{"file": PATH, "line": 3, "sha256": digest(NORTH)}], "result_sha256": result_digest, **identity,
    }, events
    pause_step, pause = current.call(PAUSE)
    if pause:
        assert events.pop("goal_control_paused") == {"action": PAUSE, "call_id": pause["id"], "step": pause_step}, events
    assert not events, events


def verify_history(probe, endpoint, case):
    rows = [json.loads(path.read_text(encoding="utf-8")) for path in (probe.trial / "journal").glob("*.json")]
    receipts = {row["run"]: row for row in rows if row.get("name") == SEARCH}
    with history(probe.trial) as db:
        (conversation, workspace, root, root_identity), = db.execute(
            "SELECT c.id,w.id,w.root_path,w.root_identity FROM conversations c JOIN workspaces w ON c.workspace=w.id").fetchall()
        original, move = workspace, None
        if case == "move":
            move = json.loads((probe.trial / "move-owner.json").read_text(encoding="utf-8"))
            assert (conversation, workspace) == (move["conversation"], move["destination"]), move
            original = move["original"]
            assert original != workspace, move
            root, root_identity = db.execute("SELECT root_path,root_identity FROM workspaces WHERE id=?", (original,)).fetchone()
        (owner, goal, objective, revision, limit, count, status, detail, active), = db.execute(
            "SELECT conversation,id,objective,revision,round_limit,admitted_rounds,status,detail,active_run FROM conversation_goals").fetchall()
        last = probe.rounds[-1]
        goal_status = (("paused", "model_paused") if last.call(PAUSE)[0] else ("completed", "completed")) if case == "approve" else ("paused", "paused")
        if case == "move":
            goal_status = ("paused", "scope_changed")
        elif case == "approve" and not last.call(PAUSE)[0] and last.disposition == "blocked":
            goal_status = ("blocked", "model_blocked")
        assert (owner, objective, revision, limit, count, status, detail, active) == (
            conversation, probe.objective, 1, 3, len(probe.rounds), *goal_status, None), (status, detail, active)
        scope_digest = digest(compact([original, root, root_identity, "north"]))
        runs = db.execute("""SELECT r.id,r.attempt,r.status,r.text,t.mode,t.prompt,t.provider,t.model,t.endpoint,r.conversation
                             FROM runs r JOIN tasks t ON t.id=r.task ORDER BY r.rowid""").fetchall()
        assert len(runs) == len({run[0] for run in runs}) == len({run[1] for run in runs}) == count + 1, runs
        assert all(run[6:] == ("vllm", probe.model, endpoint, conversation) for run in runs), runs
        assert runs[0][2:6] == ("completed", "49", "direct", SEED), runs[0]
        linked = db.execute("SELECT run,goal,revision,ordinal FROM goal_rounds ORDER BY ordinal").fetchall()
        assert linked == [(run[0], goal, 1, i) for i, run in enumerate(runs[1:], 1)], linked
        if move:
            assert linked[0][0] == move["run"], (move, linked)
        assert set(receipts) == {run[0] for run in runs[1:]} and len(rows) == count, rows
        expected_status = "completed" if case == "approve" else "cancelled"
        for run, current in zip(runs[1:], probe.rounds):
            assert run[2:6] == (expected_status, current.report or "", "goal", probe.objective), run
            verify_search_run(db, run[0], current, scope_digest, original, receipts[run[0]], case)
            if case == "approve":
                usage = db.execute("SELECT calls,reported,input_tokens,output_tokens,total_tokens FROM run_usage WHERE run=?",
                                   (run[0],)).fetchone()
                totals = tuple(sum(values) for values in zip(*current.usage))
                calls = len(current.requests)
                assert len(current.usage) == calls and usage == (calls, calls, *totals), (run[0], current.usage, usage)
        assert db.execute("SELECT COUNT(*) FROM materials").fetchone() == (0,)
        private_ids = [conversation, workspace, original, goal, root, root_identity, *(part for run in runs for part in run[:2])]
        for packet in probe.requests:
            wire = json.dumps(packet, ensure_ascii=False).replace("\\\\", "/")
            assert not any(identifier in wire for identifier in private_ids if identifier), ("private owner data on wire", wire)
        return goal, [(run[0], run[1]) for run in runs[1:]]


def run_case(mode, case, files, exe, args, temp):
    trial = temp / f"{temp.name}-{case}"
    evidence = (Path(args[-1]) / f"goal-workspace-search-{mode}").resolve()
    evidence.mkdir(parents=True, exist_ok=True)
    probe = Probe(trial, mode == "live")
    handler = partial(GoalSearchHandler, probe=probe)
    with audit_model_calls(probe.classify, handler, upstream=probe.live) as (endpoint, events):
        env = dict(os.environ, LOOM_AI_GOAL_TRIAL=str(trial), LOOM_AI_VLLM_ENDPOINT=endpoint, LOOM_AI_TEST_FILES_PACKAGE=files)

        def execute(phase):
            probe.select_phase(phase)
            try:
                subprocess.run([exe, *args[:-1], str(evidence), PHASE + phase], env=env,
                               timeout=145 if probe.live else 28, check=True)
            except (subprocess.CalledProcessError, subprocess.TimeoutExpired) as error:
                raise AssertionError(f"{phase} failed after {events}. Wire diagnostics: {probe.errors}") from error
            assert not probe.errors, probe.errors

        execute(case)
        before = list(events)
        if case != "approve":
            assert before == ["seed", "round-1-step-1"], before
            verify_history(probe, endpoint, case)
            return

        assert before[0] == "seed" and before[1:] == [f"round-1-step-{i}" for i in range(1, len(before))], before
        goal, original = verify_history(probe, endpoint, case)
        execute("inspect")
        assert events == before, ("cold open issued a model request before explicit resume", events)
        assert verify_history(probe, endpoint, case) == (goal, original)
        if probe.live:
            return

        assert before == ["seed", "round-1-step-1", "round-1-step-2", "round-1-step-3"], before
        execute("resume")
        assert events == before + ["round-2-step-1", "round-2-step-2"], events
        same_goal, resumed = verify_history(probe, endpoint, case)
        assert same_goal == goal and resumed[:1] == original and resumed[1] != original[0], resumed


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("Goal workspace search acceptance needs Python assertions enabled")
    mode, files, exe, *args = sys.argv[1:]
    assert mode in ("synthetic", "live") and len(args) == 6
    with tempfile.TemporaryDirectory(prefix="loom-goal-workspace-") as root:
        for case in (("approve",) if mode == "live" else ("approve", "deny", "revoke", "move")):
            run_case(mode, case, files, exe, args, Path(root))
    print(f"{mode}: approved north goal search matched the original provider call and Harness receipt. Cold open was silent.")
    if mode == "synthetic":
        print("Explicit resume used a fresh Run and approval. Denial, Files retirement and a concurrent workspace move made no checkout or model continuation.")
