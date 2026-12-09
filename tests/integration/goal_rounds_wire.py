"""Verify actual WSL model work rounds, scoped inputs and an interrupted installed goal."""
import contextlib
import json
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import threading

from local_wire_audit import AuditHandler, audit_model_calls


SEED = "Reply with exactly 49. Do not repeat the unrelated marker GOAL_PRIVATE_SEED."
FOLLOWUP = "What is three times eight? Answer with digits only."
OBJECTIVE = ("Carry out a two-stage codeword exercise. In work round 1, invent one single novel alphabetic "
             "codeword. Put only that word in report, and set disposition to continue. "
             "The exercise remains unfinished until a later round verifies the report. In any work round after "
             "round 1, copy exactly the word from previous_reports[0] into report and set disposition to complete. "
             "No punctuation or extra text in any report.")
SYSTEM = ("Execute one work round for the supplied objective, using the previous reports as progress made on the "
          "same objective. Carry out the work possible in this conversation. Return a concise report in the user's "
          "language and one disposition. Use continue when another round of text work is needed, complete only "
          "when the objective has been met, or blocked when you need user input or an unavailable capability. "
          "Describe only work actually completed. No external tools are available for this round.")
RESPONSE_FORMAT = {"type": "json_schema", "json_schema": {"name": "loom_goal_round", "strict": True, "schema": {
    "type": "object", "additionalProperties": False, "required": ["report", "disposition"], "properties": {
        "report": {"type": "string"}, "disposition": {"type": "string", "enum": ["continue", "complete", "blocked"]}}}}}


class Probe:
    def __init__(self, trial):
        self.trial = trial
        self.phase = ""
        self.release = threading.Event()
        self.replies = {}
        self.model = os.environ.get("LOOM_AI_VLLM_MODEL") or "qwen35-4b"
        (trial / "objective.txt").write_text(OBJECTIVE, encoding="utf-8")

    def classify(self, packet):
        phase = self.phase
        user = {"role": "user", "content": SEED}
        shape = {"model": self.model, "stream": True, "stream_options": {"include_usage": True}, "messages": [user]}
        if phase in ("goal-complete", "goal-crash", "goal-legacy") and packet == shape:
            return "seed"
        shape["messages"] += [{"role": "assistant", "content": "49"}, {"role": "user", "content": FOLLOWUP}]
        if phase == "goal-complete" and packet == shape:
            return "ordinary-followup"
        shape.update(max_tokens=2048, response_format=RESPONSE_FORMAT)
        rounds = {"goal-complete": [1, 2], "goal-crash": [1, 2], "goal-resume": [3]}.get(phase, [])
        for ordinal in rounds:
            if ordinal != 1 and "round-1" not in self.replies:
                continue
            previous = [] if ordinal == 1 else [self.replies["round-1"]["report"]]
            candidate = packet.get("messages", [])
            if len(candidate) != 2 or not isinstance(candidate[1].get("content"), str):
                continue
            try:
                body = json.loads(candidate[1]["content"])
            except ValueError:
                continue
            if body != {"objective": OBJECTIVE, "previous_reports": previous, "round": ordinal}:
                continue
            shape["messages"] = [{"role": "system", "content": SYSTEM},
                                 {"role": "user", "content": candidate[1]["content"]}]
            if packet == shape:
                return "held-round-2" if phase == "goal-crash" and ordinal == 2 else f"round-{ordinal}"
        return None

    def capture_reply(self, event, raw_lines):
        content = []
        for raw in raw_lines:
            if raw.startswith(b"data:") and raw[5:].strip() != b"[DONE]":
                for choice in json.loads(raw[5:]).get("choices", []):
                    part = choice.get("delta", {}).get("content")
                    if part:
                        content.append(part)
        reply = json.loads("".join(content))
        expected = "continue" if event == "round-1" else "complete"
        assert reply.get("disposition") == expected, (event, reply)
        assert isinstance(reply.get("report"), str) and reply["report"].strip(), (event, reply)
        reply["report"] = reply["report"].strip()
        self.replies[event] = reply
        if event == "round-1":
            (self.trial / "first-report.txt").write_text(reply["report"], encoding="utf-8")
        else:
            assert reply["report"] == self.replies["round-1"]["report"], (event, reply)


class GoalHandler(AuditHandler):
    def __init__(self, *args, probe):
        self.probe = probe
        super().__init__(*args)

    def response_lines(self, event, response):
        source = super().response_lines(event, response)
        if event in ("seed", "ordinary-followup"):
            yield from source
            return
        lines = list(source)
        try:
            self.probe.capture_reply(event, lines)
        except (AssertionError, ValueError):
            (self.probe.trial / "invalid-goal-upstream-reply").touch()
            raise
        if event == "held-round-2":
            # The upstream model has actually completed, but Loom has not received a response byte.
            (self.probe.trial / "held-goal-reply").touch()
            self.probe.release.wait(45)
            return
        yield from lines


def verify_history(probe, endpoint, status, admitted, detail, expected_rounds, ordinary_count):
    # Opening a copy protects an untouched crash journal for the real cold host.
    with tempfile.TemporaryDirectory(prefix="loom-goal-history-") as scratch:
        source = probe.trial / "history/history.sqlite3"
        snapshot = Path(scratch) / source.name
        shutil.copyfile(source, snapshot)
        for suffix in ("-journal", "-wal"):
            sidecar = source.with_name(source.name + suffix)
            if sidecar.is_file():
                shutil.copyfile(sidecar, snapshot.with_name(sidecar.name))
        with contextlib.closing(sqlite3.connect(snapshot)) as db:
            conversation, = db.execute("SELECT id FROM conversations").fetchone()
            goals = db.execute("""SELECT conversation,id,objective,revision,round_limit,admitted_rounds,status,detail,active_run
                                   FROM conversation_goals""").fetchall()
            assert len(goals) == 1, goals
            conversation_id, goal, *state, active = goals[0]
            assert conversation_id == conversation and state == [OBJECTIVE, 1, 3, admitted, status, detail], goals
            runs = db.execute("""SELECT r.id,r.attempt,r.status,r.text,t.prompt,t.mode,t.provider,t.model,t.endpoint,r.conversation
                                  FROM runs r JOIN tasks t ON t.id=r.task ORDER BY r.rowid""").fetchall()
            links = db.execute("SELECT run,goal,revision,ordinal FROM goal_rounds ORDER BY ordinal").fetchall()
            assert len({r[0] for r in runs}) == len({r[1] for r in runs}) == len(runs) == admitted + ordinary_count, runs
            assert all(r[6:] == ("vllm", probe.model, endpoint, conversation) for r in runs), runs
            ordinary = [r[2:6] for r in runs if r[5] == "direct"]
            assert ordinary == [("completed", "49", SEED, "direct"), ("completed", "24", FOLLOWUP, "direct")][:ordinary_count], ordinary
            goal_runs = [r for r in runs if r[5] == "goal"]
            assert links == [(r[0], goal, 1, n) for n, r in enumerate(goal_runs, 1)], links
            expected_report = probe.replies["round-1"]["report"]
            assert [(r[2], r[3], r[4]) for r in goal_runs] == [
                (round_state, expected_report if round_state == "completed" else "", OBJECTIVE) for round_state in expected_rounds], goal_runs
            assert active == (goal_runs[-1][0] if status == "running" else None), goals
            assert not db.execute("SELECT COUNT(*) FROM materials").fetchone()[0], "goal created attached materials"
            assert not db.execute("""SELECT COUNT(*) FROM events WHERE kind LIKE 'tool_%' OR kind LIKE 'approval_%'""").fetchone()[0], \
                "text goal queued a tool or approval"
            return goal, [r[0] for r in goal_runs]


def run(exe, arguments, trial, recovery):
    probe = Probe(trial)
    handler = lambda *args: GoalHandler(*args, probe=probe)
    with audit_model_calls(probe.classify, handler) as (endpoint, events):
        env = dict(os.environ, LOOM_AI_GOAL_TRIAL=str(trial), LOOM_AI_VLLM_ENDPOINT=endpoint)

        def execute(phase):
            probe.phase = phase
            subprocess.run([exe, *arguments, phase], env=env, timeout=160, check=True)

        if not recovery:
            execute("goal-complete")
            assert events == ["seed", "round-1", "round-2", "ordinary-followup"], events
            verify_history(probe, endpoint, "completed", 2, "completed", ["completed", "completed"], 2)
            return
        try:
            execute("goal-crash")
        finally:
            probe.release.set()
        before = ["seed", "round-1", "held-round-2"]
        assert events == before and "held-round-2" in probe.replies, events
        goal, original = verify_history(probe, endpoint, "running", 2, "running", ["completed", "running"], 1)
        execute("goal-inspect")
        assert events == before, "cold launch attempted a model request before user resumption"
        assert (goal, original) == verify_history(probe, endpoint, "paused", 2, "interrupted", ["completed", "interrupted"], 1)
        execute("goal-resume")
        assert events == before + ["round-3"], events
        after, resumed = verify_history(probe, endpoint, "completed", 3, "completed", ["completed", "interrupted", "completed"], 1)
        assert after == goal and resumed[:2] == original and resumed[2] not in original


def run_legacy(prior_agent, exe, arguments, trial):
    probe = Probe(trial)
    probe.phase = "goal-legacy"
    with audit_model_calls(probe.classify) as (endpoint, events):
        env = dict(os.environ, LOOM_AI_GOAL_TRIAL=str(trial), LOOM_AI_VLLM_ENDPOINT=endpoint,
                   LOOM_AI_TEST_GOAL_PRIOR_AGENT=prior_agent)
        subprocess.run([exe, *arguments, "goal-legacy"], env=env, timeout=80, check=True)
        assert events == ["seed"], events
    uri = (trial / "history/history.sqlite3").as_uri() + "?mode=ro"
    with contextlib.closing(sqlite3.connect(uri, uri=True)) as db:
        assert db.execute("SELECT COUNT(*) FROM conversation_goals").fetchone() == (0,)
        assert db.execute("SELECT status,text FROM runs").fetchall() == [("completed", "49")]


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("Goal acceptance needs Python assertions enabled")
    with tempfile.TemporaryDirectory(prefix="loom-goals-legacy-") as legacy:
        run_legacy(sys.argv[1], sys.argv[2], sys.argv[3:], Path(legacy))
    with tempfile.TemporaryDirectory(prefix="loom-goals-complete-") as normal:
        run(sys.argv[2], sys.argv[3:], Path(normal), recovery=False)
    with tempfile.TemporaryDirectory(prefix="loom-goals-recovery-") as recovery_trial:
        run(sys.argv[2], sys.argv[3:], Path(recovery_trial), recovery=True)
    print("Earlier Agent retained direct replies without advertising work rounds.")
    print("Real WSL reports propagated to the next work round. Ordinary Q&A omitted objective and report data.")
    print("Crash held the second upstream reply. Cold open made zero requests, then explicit resume completed a new third Run.")
