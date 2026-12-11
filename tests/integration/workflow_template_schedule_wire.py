"""Audit a scheduled template across separate installed Loom processes."""

import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

from local_wire_audit import audit_model_calls
from scheduled_workflow_wire import open_history, schedule
from workflow_template_wire import (
    AGENT_SHA256, CANCEL, EXTRACT, MAIN, REVIEW, SCOPES, TEMPLATE, WorkflowWire,
    attempt_states, completed_report, history, model_handler, seed, workflow_state,
)


HARNESS_SHA256 = "1a020467fe9ef853c7b82ea01a06fcc3f52f8f8b13bfad4551ab80ae7ccb3590"
REQUESTS = ("extract-main", "review-main")


def grants(root):
    with open_history(root, "ro") as db:
        rows = db.execute("""SELECT conversation,scope,id,workspace,template,due_ms,
                             max_admitted,state,fields,provider,model,endpoint
                             FROM template_schedule_grants_v1""").fetchall()
        return {row[0]: row[1:] for row in rows}


def occurrences(root):
    with open_history(root, "ro") as db:
        return db.execute("""SELECT scope,schedule,due_ms,disposition,run,acknowledged,dispatch_started
                             FROM template_schedule_occurrences_v1""").fetchall()


class ScheduledWire(WorkflowWire):
    due = 0
    active = None

    def classify(self, packet):
        with self.lock:
            event = REQUESTS[self.next_event] if self.phase == "deliver" and self.next_event < len(REQUESTS) else None
            if event and self.matches(event, packet):
                scope, identifier = self.active
                row = schedule(self.root)[identifier]
                if (row["scope"] == scope and row["conversation"] == MAIN and int(row["ack"]) == self.due and
                        not int(row["pending"]) and not row["cancelled"]):
                    self.next_event += 1
                    self.requests[event] = packet
                    return event
            self.rejected.append(packet)
            return None


def verify_timing(wire, expected, completed=False):
    main, cancelled = expected[MAIN], expected[CANCEL]
    entries = schedule(wire.root)
    assert set(entries) == {main[1], cancelled[1]}, entries
    for scope, identifier, expected_conversation, denied in (
        (*main[:2], MAIN, False), (*cancelled[:2], CANCEL, True),
    ):
        row = entries[identifier]
        assert row["scope"] == scope and row["conversation"] == expected_conversation
        assert row["title"] == row["prompt"] == "loom-ai-scheduled-workflow"
        assert int(row["first"]) == wire.due and not int(row["interval"])
        assert bool(row["cancelled"]) is denied and not int(row["pending"])
        assert int(row["ack"]) == (wire.due if completed and not denied else 0)
        assert int(row["next"]) == (0 if denied or completed else wire.due)


def exercise(args, wire, endpoint, events):
    packages = {"org.loom.ai.llm": Path(args[2]), "org.loom.ai.agent": Path(args[3]), "org.loom.ai.harness": Path(args[4])}
    hashes = {module: hashlib.sha256(path.read_bytes()).hexdigest() for module, path in packages.items()}
    assert hashes["org.loom.ai.agent"] == AGENT_SHA256 and hashes["org.loom.ai.harness"] == HARNESS_SHA256, hashes
    env = dict(os.environ, LOOM_AI_WORKFLOW_TEMPLATE_TRIAL=str(wire.root), LOOM_AI_VLLM_ENDPOINT=endpoint,
               LOOM_AI_VLLM_MODEL=wire.model)

    def phase(name, expected_requests=()):
        with wire.lock:
            wire.phase = name
        first = len(events)
        process = subprocess.run([*args, f"workflow-template-schedule-{name}"], env=env, timeout=165, capture_output=True)
        sys.stdout.buffer.write(process.stdout)
        sys.stderr.buffer.write(process.stderr)
        sys.stdout.flush()
        sys.stderr.flush()
        assert process.returncode == 0 and events[first:] == list(expected_requests) and not wire.rejected, (
            name, process.returncode, events[first:], wire.rejected)
        if name == "init":
            for module, digest in hashes.items():
                assert f"{module} {digest}".encode() in process.stdout.lower().splitlines(), module

    phase("init")
    seed(wire.root)
    wire.due = (int(time.time()) + 32) * 1000
    env["LOOM_AI_WORKFLOW_TEMPLATE_SCHEDULE_DUE_MS"] = str(wire.due)
    phase("create")
    before = grants(wire.root)
    assert set(before) == {MAIN, CANCEL} and not history(wire.root) and not occurrences(wire.root), before
    assert before[MAIN][0] == before[CANCEL][0] and len(before[MAIN][0]) == 64
    for conversation, (scope, identifier, workspace, template, due, cap, state, fields, provider, model, route) in before.items():
        assert scope and identifier and (workspace, template, due, cap) == (SCOPES[conversation][0], TEMPLATE, wire.due, 1)
        assert (provider, model, route) == ("vllm", wire.model, endpoint)
        assert state == ("armed" if conversation == MAIN else "cancelled")
        assert (json.loads(fields) if fields else []) == (
            [["requirements", SCOPES[MAIN][2]], ["proposal", SCOPES[MAIN][3]]] if conversation == MAIN else [])
    verify_timing(wire, before)
    wire.active = before[MAIN][:2]

    phase("deliver", REQUESTS)
    after = history(wire.root)
    assert set(after) == {MAIN}, after
    receipts = occurrences(wire.root)
    assert receipts == [(*wire.active, wire.due, "admitted", after[MAIN]["run"], 1, 1)], receipts
    workflow_state(after[MAIN], MAIN, "completed", ("completed", "completed", "completed"), endpoint, wire, REQUESTS)
    attempt_states(wire, endpoint, after[MAIN], [(EXTRACT, 1, REQUESTS[0], 0), (REVIEW, 1, REQUESTS[1], 0)])
    completed_report(wire, after[MAIN])
    assert grants(wire.root)[MAIN][6] == "exhausted"
    assert grants(wire.root)[CANCEL] == before[CANCEL]
    verify_timing(wire, before, completed=True)
    phase("reopen")
    assert history(wire.root) == after and occurrences(wire.root) == receipts
    verify_timing(wire, before, completed=True)
    assert all(hashlib.sha256(path.read_bytes()).hexdigest() == hashes[module] for module, path in packages.items())


if __name__ == "__main__":
    live = os.environ.get("LOOM_AI_WORKFLOW_TEMPLATE_LIVE") == "1"
    with tempfile.TemporaryDirectory(prefix="loom-workflow-template-schedule-") as directory:
        wire = ScheduledWire(Path(directory), live)

        class Responses(model_handler(wire)):
            def forward(self, event, payload):
                super().forward(event, payload)
                if event == "review-main" and event in wire.outputs:
                    (wire.root / "scheduled-template-model-replied").touch()

        with audit_model_calls(wire.classify, Responses, upstream=live) as (endpoint, events):
            exercise(sys.argv[1:], wire, endpoint, events)
    route = "local WSL vLLM" if live else "synthetic loopback"
    print(f"Scheduled original workflow completed both stages on {route} after the exact Harness ACK. "
          "Revoked and reopened schedules produced zero extra model requests.")
