"""Verify installed goal control over synthetic or unmodified local vLLM streams."""

import contextlib
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import time

from goal_rounds_wire import RESPONSE_FORMAT, SEED
from local_wire_audit import AuditHandler, audit_model_calls


READ = "get_current_goal"
PAUSE = "propose_goal_pause"
FIRST_REPORT = "Quartz checkpoint recorded"
SECOND_REPORT = "Quartz checkpoint verified"
OBJECTIVE = (
    "Perform a checkpoint exercise. Select the branch that matches the numeric round in the user JSON. "
    f"IF round = 2 and previous_reports contains '{FIRST_REPORT}', the checkpoint is already recorded. "
    f"Immediately return the report '{SECOND_REPORT}' with disposition 'complete'. No tool is needed in round 2. "
    f"IF round = 1, first call {READ} exactly once. After its result, call {PAUSE} exactly once. "
    f"After the pause proposal receipt, return the report '{FIRST_REPORT}' with disposition 'continue'. "
    "The pause is intentional in round 1 only. "
    "Every report must contain only its specified phrase, without punctuation or formatting."
)
EXPECTED_STEPS = {"seed": (), "read": (READ, PAUSE), "pause": (PAUSE,), "report": (),
                  "resume": (READ, PAUSE), "resume-after-read": (PAUSE,), "resume-final": ()}
EMPTY_PARAMETERS = {"type": "object", "properties": {}, "additionalProperties": False}
USAGE = {"prompt_tokens": 16, "completion_tokens": 8, "total_tokens": 24}


class Probe:
    def __init__(self, trial, live):
        self.trial = trial
        self.live = live
        self.model = os.environ.get("LOOM_AI_VLLM_MODEL") or "qwen35-4b"
        self.phase = ""
        self.steps = []
        self.requests = {}
        self.receipts = {}
        self.reports = {}
        self.usage = {}
        self.errors = []
        (trial / "objective.txt").write_text(OBJECTIVE, encoding="utf-8")
        (trial / "expected-first-report.txt").write_text(FIRST_REPORT, encoding="utf-8")

    def classify(self, packet):
        plan = {"goal-control-start": ["seed", "read", "pause", "report"], "goal-control-resume": self.resume_steps()}
        try:
            planned = plan.get(self.phase, [])
            assert len(self.steps) < len(planned), ("unexpected generation", self.phase, packet)
            event = planned[len(self.steps)]
            self.verify_request(event, packet)
        except (AssertionError, KeyError, ValueError) as error:
            self.errors.append(f"{self.phase}: {error}")
            return None
        self.steps.append(event)
        self.requests[event] = packet
        return event

    def resume_steps(self):
        # A live model retains the same approved tool authority when the user resumes the goal.
        if self.tool_name("resume") == PAUSE:
            return ["resume", "resume-final"]
        if self.tool_name("resume-after-read") == PAUSE:
            return ["resume", "resume-after-read", "resume-final"]
        if self.tool_name("resume") == READ:
            return ["resume", "resume-after-read"]
        return ["resume"]

    def tool_name(self, event):
        receipt = self.receipts.get(event)
        return receipt["tool_calls"][0]["function"]["name"] if receipt else None

    def verify_request(self, event, packet):
        messages = packet["messages"]
        common = {"model": self.model, "stream": True, "stream_options": {"include_usage": True}, "messages": messages}
        if event == "seed":
            assert packet == common and messages == [{"role": "user", "content": SEED}], (event, packet)
            return

        tools = packet.get("tools", [])
        assert tuple(tool["function"]["name"] for tool in tools) == EXPECTED_STEPS[event], (event, tools)
        for tool in tools:
            assert tool["type"] == "function" and tool["function"]["parameters"] == EMPTY_PARAMETERS, (event, tool)
        expected = dict(common, max_tokens=2048, chat_template_kwargs={"enable_thinking": False})
        if tools:
            expected["tools"] = tools
        else:
            expected["response_format"] = RESPONSE_FORMAT
        assert packet == expected, (event, packet)

        exchanges = {"read": [], "pause": ["read"], "report": ["read", "pause"],
                     "resume": [], "resume-after-read": ["resume"], "resume-final": self.resume_steps()[:-1]}[event]
        assert len(messages) == 2 + 2 * len(exchanges), (event, messages)
        assert messages[0]["role"] == "system" and messages[0]["content"], (event, messages[0])
        assert messages[1]["role"] == "user", (event, messages[1])
        ordinal = 2 if event.startswith("resume") else 1
        previous = [FIRST_REPORT] if ordinal == 2 else []
        assert json.loads(messages[1]["content"]) == {"objective": OBJECTIVE, "round": ordinal,
                                                       "previous_reports": previous}, (event, messages[1])
        for index, exchange in enumerate(exchanges):
            assistant, result = messages[2 + 2 * index:4 + 2 * index]
            original = self.receipts[exchange]
            assert assistant == original, (event, assistant, original)
            call_id = original["tool_calls"][0]["id"]
            assert set(result) == {"role", "tool_call_id", "content"}, (event, result)
            assert result["role"] == "tool" and result["tool_call_id"] == call_id, (event, result)
            expected_payload = ({"status": "running", "objective": OBJECTIVE, "round": ordinal, "round_limit": 3}
                                if self.tool_name(exchange) == READ else {"status": "proposed"})
            assert json.loads(result["content"]) == expected_payload, (event, result)

    def capture_reply(self, event, lines):
        content = []
        calls = {}
        finish = None
        done = False
        for line in lines:
            if not line.startswith(b"data:"):
                continue
            data = line[5:].strip()
            if data == b"[DONE]":
                done = True
                continue
            packet = json.loads(data)
            if packet.get("usage") is not None:
                usage = packet["usage"]
                self.usage[event] = tuple(usage[key] for key in USAGE)
            for choice in packet["choices"]:
                finish = choice.get("finish_reason") or finish
                delta = choice["delta"]
                content.append(delta.get("content") or "")
                for part in delta.get("tool_calls") or []:
                    call = calls.setdefault(part["index"], {"id": "", "type": "function", "function": {"name": "", "arguments": ""}})
                    call["id"] += part.get("id") or ""
                    for field in call["function"]:
                        call["function"][field] += (part.get("function") or {}).get(field) or ""
        assert done and event in self.usage, (event, "incomplete stream or missing usage", b"".join(lines))
        text = "".join(content)
        if event == "seed":
            assert finish == "stop" and text.strip() == "49" and not calls, (event, finish, text, calls)
        elif event in ("read", "pause") or (event.startswith("resume") and self.live and calls):
            assert finish == "tool_calls" and set(calls) == {0}, (event, finish, text, calls)
            original = calls[0]
            offered = {"read": (READ,), "pause": (PAUSE,)}.get(event, EXPECTED_STEPS[event])
            assert original["id"] and original["function"]["name"] in offered, (event, original)
            assert json.loads(original["function"]["arguments"]) == {}, (event, original)
            self.receipts[event] = {"role": "assistant", "content": text, "tool_calls": [original]}
        else:
            assert finish == "stop" and not calls, (event, finish, text, calls)
            reports = (FIRST_REPORT,) if event == "report" else (SECOND_REPORT,)
            dispositions = ("continue",) if event == "report" else ("complete",)
            if self.live and event == "resume-final":
                # The model chose to pause again, and may still report the same checkpoint as unfinished.
                reports = (FIRST_REPORT, SECOND_REPORT)
            accepted_pause = (event == "report" and self.tool_name("pause") == PAUSE) or (
                event == "resume-final" and any(self.tool_name(step) == PAUSE for step in ("resume", "resume-after-read")))
            if self.live and accepted_pause:
                dispositions = ("continue", "complete", "blocked")
            reply = json.loads(text)
            assert set(reply) == {"report", "disposition"} and reply["report"] in reports and reply["disposition"] in dispositions, (event, text)
            report = reply["report"]
            self.reports[event] = report
            file = "first-report.txt" if event == "report" else "second-report.txt"
            (self.trial / file).write_text(report, encoding="utf-8")


def fake_reply(event):
    def sse(delta, finish=None, usage=None):
        packet = {"choices": [{"index": 0, "delta": delta, "finish_reason": finish}], "usage": usage}
        return f"data: {json.dumps(packet)}\n\n".encode()

    if event in ("read", "pause"):
        # Split call strings across SSE chunks so normalization of the original provider ID or arguments is observable.
        first = {"index": 0, "id": "call-original-", "type": "function",
                 "function": {"name": "get_current" if event == "read" else "propose_goal", "arguments": " {\n"}}
        second = {"index": 0, "id": f"{event}/test.001",
                  "function": {"name": "_goal" if event == "read" else "_pause", "arguments": "  } "}}
        return [sse({"content": f"Preparing the {event} tool.", "tool_calls": [first]}),
                sse({"tool_calls": [second]}, "tool_calls", USAGE), b"data: [DONE]\n\n"]
    if event == "seed":
        content = "49"
    else:
        report, disposition = (FIRST_REPORT, "continue") if event == "report" else (SECOND_REPORT, "complete")
        content = json.dumps({"report": report, "disposition": disposition})
    return [sse({"content": content}, "stop", USAGE), b"data: [DONE]\n\n"]


class GoalControlHandler(AuditHandler):
    def __init__(self, *args, probe):
        self.probe = probe
        super().__init__(*args)

    def forward(self, event, payload):
        if event == "report":
            # The final request already contains the accepted proposal receipt. Give the installed
            # UI a chance to confirm the goal is still running before releasing its final report.
            (self.probe.trial / "goal-report-pending").touch()
            deadline = time.monotonic() + 10
            while not (self.probe.trial / "goal-running-confirmed").is_file():
                if time.monotonic() >= deadline:
                    self.probe.errors.append("The installed UI did not confirm the goal was still running after the pause receipt")
                    self.send_error(408, self.probe.errors[-1])
                    return
                time.sleep(0.025)
        if self.probe.live:
            super().forward(event, payload)
            return
        lines = fake_reply(event)
        self.probe.capture_reply(event, lines)
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()
        self.wfile.writelines(lines)

    def response_lines(self, event, response):
        lines = list(super().response_lines(event, response))
        try:
            self.probe.capture_reply(event, lines)
        except (AssertionError, KeyError, ValueError) as error:
            self.probe.errors.append(f"{event}: {error}. Upstream response: {b''.join(lines)!r}")
        yield from lines


def history(trial):
    uri = (trial / "history" / "history.sqlite3").as_uri() + "?mode=ro"
    return contextlib.closing(sqlite3.connect(uri, uri=True))


def verify_history(probe, endpoint, resumed):
    with history(probe.trial) as db:
        (conversation, workspace), = db.execute("SELECT id,workspace FROM conversations").fetchall()
        (owner, goal, objective, revision, limit, admitted, status, detail, active), = db.execute(
            """SELECT conversation,id,objective,revision,round_limit,admitted_rounds,status,detail,active_run
               FROM conversation_goals""").fetchall()
        paused_again = resumed and probe.resume_steps()[-1] == "resume-final"
        expected_status = ("completed", "completed") if resumed and not paused_again else ("paused", "model_paused")
        expected = (2 if resumed else 1, *expected_status)
        assert (owner, objective, revision, limit, admitted, status, detail, active) == (
            conversation, OBJECTIVE, 1, 3, *expected, None), (owner, revision, limit, admitted, status, detail, active)
        runs = db.execute("""SELECT r.id,r.attempt,r.status,r.text,t.prompt,t.mode,t.provider,t.model,t.endpoint,r.conversation
                             FROM runs r JOIN tasks t ON t.id=r.task ORDER BY r.rowid""").fetchall()
        assert len(runs) == len({r[0] for r in runs}) == len({r[1] for r in runs}) == admitted + 1, runs
        assert all(r[6:] == ("vllm", probe.model, endpoint, conversation) for r in runs), runs
        assert runs[0][2:6] == ("completed", "49", SEED, "direct"), runs[0]
        reports = [probe.reports["report"]]
        if resumed:
            reports.append(probe.reports[probe.resume_steps()[-1]])
        assert [r[2:6] for r in runs[1:]] == [("completed", report, OBJECTIVE, "goal") for report in reports], runs
        links = db.execute("SELECT run,goal,revision,ordinal FROM goal_rounds ORDER BY ordinal").fetchall()
        assert links == [(r[0], goal, revision, i) for i, r in enumerate(runs[1:], 1)], links
        audit = [(run, json.loads(payload)) for run, payload in db.execute(
            "SELECT run,text FROM events WHERE kind='goal_control_paused' ORDER BY seq")]
        call_ids = {event: receipt["tool_calls"][0]["id"] for event, receipt in probe.receipts.items()}
        assert len(set(call_ids.values())) == len(call_ids), call_ids
        expected_audit = [(runs[1][0], {"action": PAUSE, "call_id": call_ids["pause"], "step": 2})]
        if paused_again:
            event = probe.resume_steps()[-2]
            expected_audit.append((runs[2][0], {"action": PAUSE, "call_id": call_ids[event], "step": len(probe.resume_steps()) - 1}))
        assert audit == expected_audit, (audit, expected_audit)
        assert db.execute("SELECT COUNT(*) FROM materials").fetchone() == (0,)
        other = db.execute("SELECT kind FROM events WHERE kind LIKE 'tool_%' OR kind LIKE 'approval_%'").fetchall()
        assert not other, ("goal used a general tool or approval channel", other)
        batches = [(runs[1][0], ["read", "pause", "report"])]
        if resumed:
            batches.append((runs[2][0], probe.resume_steps()))
        for run, steps in batches:
            usage = db.execute("SELECT calls,reported,input_tokens,output_tokens,total_tokens FROM run_usage WHERE run=?",
                               (run,)).fetchone()
            totals = tuple(sum(values) for values in zip(*(probe.usage[step] for step in steps)))
            assert usage == (len(steps), len(steps), *totals), (steps, usage, totals)

        private_ids = [conversation, workspace, goal, *(part for row in runs for part in row[:2])]
        for event, request in probe.requests.items():
            wire = json.dumps(request, ensure_ascii=False)
            assert SEED not in wire or event == "seed", ("unrelated conversation context", event)
            assert all(identifier not in wire for identifier in private_ids if identifier), ("owner ID escaped onto the wire", event)
        return goal, [(run[0], run[1]) for run in runs[1:]]


def run(mode, exe, args, trial):
    live = mode == "live"
    assert mode in ("live", "synthetic") and len(args) == 6, (mode, args)
    evidence = (Path(args[-1]) / f"goal-control-{mode}").resolve()
    evidence.mkdir(parents=True, exist_ok=True)
    probe = Probe(trial, live)
    handler = lambda *args: GoalControlHandler(*args, probe=probe)
    with audit_model_calls(probe.classify, handler, upstream=live) as (endpoint, events):
        env = dict(os.environ, LOOM_AI_GOAL_TRIAL=str(trial), LOOM_AI_VLLM_ENDPOINT=endpoint)

        def execute(phase, timeout):
            probe.phase = phase
            probe.steps.clear()
            try:
                subprocess.run([exe, *args[:-1], str(evidence), phase], env=env, timeout=timeout if live else 25, check=True)
            except (subprocess.CalledProcessError, subprocess.TimeoutExpired) as error:
                raise AssertionError(f"{phase} failed after {events}. Wire diagnostics: {probe.errors}") from error
            assert not probe.errors, probe.errors

        execute("goal-control-start", 145)
        before = ["seed", "read", "pause", "report"]
        assert events == before, events
        assert (trial / "goal-running-confirmed").is_file(), "The UI did not observe a pending proposal before settlement"
        goal, original = verify_history(probe, endpoint, resumed=False)
        execute("goal-control-inspect", 30)
        assert events == before, ("cold open dispatched a model request before the user's resume action", events)
        assert verify_history(probe, endpoint, resumed=False) == (goal, original)
        execute("goal-control-resume", 105)
        assert events == before + probe.resume_steps(), events
        same_goal, new_runs = verify_history(probe, endpoint, resumed=True)
        assert same_goal == goal and new_runs[:1] == original and new_runs[1] != original[0], (same_goal, new_runs)
    print(f"{mode}: original call IDs and scoped receipts verified, pause and report committed once, cold open silent, explicit resume allocated a fresh Run.")


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("Goal control acceptance needs Python assertions enabled")
    with tempfile.TemporaryDirectory(prefix="loom-goal-control-") as root:
        run(sys.argv[1], sys.argv[2], sys.argv[3:], Path(root))
