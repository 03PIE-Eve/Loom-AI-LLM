"""Audit two authorized UTC Cron summaries in separate installed Loom processes."""

import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import time

from local_wire_audit import AuditHandler, audit_model_calls
from scheduled_workflow_wire import BODY, BODY_BYTES, CONVERSATION, DIGEST, MODEL, NAME, PROMPT, SYSTEM, open_history, seed_history


MINUTE = 60000


def timing(root):
    path = root / "journal/workflow-recurring-schedules/schedules.json"
    entries = json.loads(path.read_bytes())["entries"]
    assert len(entries) == 1, entries
    return entries[0]


def grant(root):
    with open_history(root, "ro") as db:
        db.row_factory = sqlite3.Row
        rows = list(db.execute(
            "SELECT * FROM recurring_workflow_grants_v1 WHERE conversation=?", (CONVERSATION,)))
        assert len(rows) == 1
        return dict(rows[0])


def results(root, definition, endpoint, due_times, exhausted=False):
    current = grant(root)
    assert current["id"] == definition["id"] and current["origin_scope"] == definition["origin_scope"]
    assert (current["approved_runs"], current["state"]) == (2, "exhausted" if exhausted else "armed")
    assert current["material_bytes"] == (b"" if exhausted else BODY_BYTES)
    assert current["material_sha256"] == DIGEST.encode() and current["expires_ms"] == definition["expires_ms"]
    entry = timing(root)
    assert entry["id"] == current["id"] and entry["scope"] == current["origin_scope"]
    assert entry["conversation"] == CONVERSATION and int(entry["first"]) == due_times[0]
    assert entry["title"] == entry["prompt"] == "loom-ai-recurring-workflow"
    assert entry["calendar"] == {"kind": "cron", "zone": "UTC", "hour": 0, "minute": 0,
                                 "weekdays": 0, "expression": "* * * * *"}
    assert int(entry["ack"]) == due_times[-1] and not int(entry["pending"])
    assert entry["cancelled"] == exhausted
    assert int(entry["next"]) == (0 if exhausted else due_times[-1] + MINUTE)

    with open_history(root, "ro") as db:
        slots = db.execute(
            "SELECT pending_ms,disposition,run FROM recurring_workflow_occurrences_v1 "
            "WHERE origin_scope=? AND schedule=? ORDER BY pending_ms",
            (current["origin_scope"], current["id"])).fetchall()
        assert [slot[:2] for slot in slots] == [(due, "admitted") for due in due_times], slots
        run_ids = [slot[2] for slot in slots]
        assert all(run_ids) and len(set(run_ids)) == len(due_times)
        saved = db.execute(
            "SELECT r.id,r.status,r.text,t.id,t.prompt,t.provider,t.model,t.endpoint,t.preset "
            "FROM runs r JOIN tasks t ON t.id=r.task WHERE r.id<>'prior-run' ORDER BY r.rowid").fetchall()
        assert [row[0] for row in saved] == run_ids and len({row[3] for row in saved}) == len(due_times), saved
        assert db.execute("SELECT run,update_id FROM events WHERE kind='decision_allowed' ORDER BY seq").fetchall() == [
            (run, "llm.decision/workflow-read") for run in run_ids]
        for run, state, answer, task, prompt, provider, model, route, preset in saved:
            assert state == "completed" and "91468253071" in answer
            assert (prompt, provider, model, route, preset) == (PROMPT, "vllm", MODEL, endpoint, "material-workflow")
            snapshots = db.execute(
                "SELECT id,name,content,sha256,allow_send,approved_endpoint FROM materials WHERE task=?", (task,)).fetchall()
            assert snapshots == [(current["material_id"], NAME, BODY_BYTES, DIGEST.encode(), 1, endpoint)], snapshots
            steps = db.execute(
                "SELECT update_id FROM events WHERE run=? AND update_id LIKE 'workflow.%' ORDER BY seq", (run,)).fetchall()
            assert [step[0] for step in steps] == ["workflow.read.started", "workflow.read.completed",
                                                   "workflow.summary.started", "workflow.summary.completed"], steps
            assert db.execute("SELECT text FROM events WHERE run=? AND kind='reference'", (run,)).fetchall() == [
                (current["material_id"],)]
            assert db.execute("SELECT count(*) FROM admissions WHERE run=?", (run,)).fetchone() == (1,)

    receipts = {}
    for item in (root / "journal").glob("*.json"):
        encoded = item.read_bytes()
        receipt = json.loads(encoded)
        assert receipt["run"] not in receipts and receipt["action"] == "workflow-read"
        assert receipt["status"] == "completed" and receipt["ownerCheckout"] and receipt["harnessApproved"]
        assert receipt["snapshotSha256"] == receipt["resultSha256"] == DIGEST
        assert receipt["materialId"] == current["material_id"] and receipt["references"] == [current["material_id"]]
        assert b"91468253071" not in encoded
        receipts[receipt["run"]] = encoded
    assert set(receipts) == set(run_ids), receipts
    return slots, entry, receipts


def test(args, root):
    phase = None
    due_by_phase = {}

    def classify(payload):
        if phase not in due_by_phase:
            return None
        messages = [{"role": "system", "content": SYSTEM},
                    {"role": "user", "content": f"{PROMPT}\n\n[{NAME}]\n{BODY}"}]
        if (payload.get("model"), payload.get("stream"), payload.get("messages")) != (MODEL, True, messages):
            return None
        if "tools" in payload or "tool_choice" in payload or int(timing(root)["ack"]) != due_by_phase[phase]:
            return None
        return phase

    class Relay(AuditHandler):
        def response_lines(self, event, response):
            for line in super().response_lines(event, response):
                yield line
                if response.status == 200 and line.strip() == b"data: [DONE]":
                    (root / f"{event}-headless-replied").touch()

    with audit_model_calls(classify, Relay) as (endpoint, events):
        env = dict(os.environ, LOOM_AI_SCHEDULED_TRIAL=str(root),
                   LOOM_AI_VLLM_ENDPOINT=endpoint, LOOM_AI_VLLM_MODEL=MODEL)

        def start(mode, timeout=50):
            nonlocal phase
            phase = mode
            subprocess.run([*args, mode], env=env, check=True, timeout=timeout)

        def offline_until(due):
            remaining = due / 1000 - time.time()
            assert 0 < remaining <= 61, f"host must stop before UTC occurrence {due}, remaining {remaining:.2f}s"
            time.sleep(remaining + 0.15)

        start("scheduled-init")
        seed_history(root)
        start("recurring-create")
        definition = grant(root)
        armed = timing(root)
        first_due = int(armed["first"])
        second_due = first_due + MINUTE
        third_due = second_due + MINUTE
        due_by_phase.update({"recurring-first": first_due, "recurring-second": second_due})
        assert first_due % MINUTE == 0 and int(armed["next"]) == first_due and not int(armed["pending"])
        assert int(armed["ack"]) == 0 and not armed["cancelled"] and not events
        assert definition["state"] == "armed" and definition["endpoint"] == endpoint and definition["approved_runs"] == 2
        assert definition["material_bytes"] == BODY_BYTES and definition["expires_ms"] > third_due

        (root / NAME).write_bytes(b"FIRST_UNAPPROVED_EDIT\n")
        offline_until(first_due)
        start("recurring-first", timeout=115)
        assert events == ["recurring-first"], events
        first = results(root, definition, endpoint, [first_due])

        (root / NAME).write_bytes(b"SECOND_UNAPPROVED_EDIT\n")
        offline_until(second_due)
        start("recurring-second", timeout=115)
        assert events == ["recurring-first", "recurring-second"], events
        final = results(root, definition, endpoint, [first_due, second_due], exhausted=True)
        assert final[0][:1] == first[0] and final[2][first[0][0][2]] == first[2][first[0][0][2]]

        time.sleep(max(0, third_due / 1000 - time.time()) + 0.15)
        start("recurring-reopen")
        assert events == ["recurring-first", "recurring-second"], f"terminal workflow made an extra model request: {events}"
        assert results(root, definition, endpoint, [first_due, second_due], exhausted=True) == final


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("Recurring workflow acceptance needs Python assertions enabled")
    with tempfile.TemporaryDirectory(prefix="loom-recurring-") as temp:
        test(sys.argv[1:], Path(temp))
    print("Two adjacent UTC Cron slots across host restarts, two exact vLLM requests and Run/receipt/ACK pairs, and no third execution.")
