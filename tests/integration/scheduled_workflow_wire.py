"""Audit one installed scheduled summary across stopped and page-free hosts."""

import contextlib
import hashlib
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import time

from local_wire_audit import AuditHandler, audit_model_calls


CONVERSATION = "scheduled-proof-conversation"
NAME = "scheduled-proof.md"
REVOKED = "scheduled-revoked.md"
PROMPT = "Respond with only the verification code from the scheduled document."
BODY = "Sample label: 榆树.\nVerification code: 91468253071.\n"
BODY_BYTES = BODY.encode("utf-8")
DIGEST = hashlib.sha256(BODY_BYTES).hexdigest()
SYSTEM = "Summarize the selected material for the user's request. Use the attached snapshot as source material. Respond in the user's language."
MODEL = os.environ.get("LOOM_AI_VLLM_MODEL") or "qwen35-4b"


def open_history(root, mode):
    uri = (root / "history/history.sqlite3").as_uri()
    return contextlib.closing(sqlite3.connect(uri + "?mode=" + mode, uri=True))


def seed_history(root):
    # The installed LLM created this history. Seed an unrelated completed turn without using a model.
    with open_history(root, "rw") as db:
        db.execute("INSERT INTO conversations(id,title,preferred_preset) VALUES(?,?,?)",
                   (CONVERSATION, "Scheduled workflow acceptance", "analysis"))
        db.execute("INSERT INTO tasks(id,conversation,prompt,provider,model,endpoint,mode) VALUES(?,?,?,?,?,?,?)",
                   ("prior-task", CONVERSATION, "UNRELATED_OLD_QUESTION", "replay", "replay", "local:replay", "direct"))
        db.execute("INSERT INTO runs(id,task,conversation,attempt,status,text) VALUES(?,?,?,?,?,?)",
                   ("prior-run", "prior-task", CONVERSATION, "prior-attempt", "completed", "UNRELATED_OLD_ANSWER"))
        db.commit()


def grants(root):
    with open_history(root, "ro") as db:
        db.row_factory = sqlite3.Row
        return {row["material_name"]: dict(row) for row in
                db.execute("SELECT * FROM scheduled_workflow_grants_v1 WHERE conversation=?", (CONVERSATION,))}


def schedule(root):
    path = root / "journal/workflow-schedules/schedules.json"
    entries = json.loads(path.read_bytes())["entries"]
    records = {entry["id"]: entry for entry in entries}
    assert len(entries) == len(records), "duplicate schedule identifiers in Harness"
    return records


def checked_receipt(root, approved, revoked, endpoint, due):
    final = grants(root)
    assert final[NAME]["state"] == "admitted" and not final[NAME]["material_bytes"]
    assert final[REVOKED]["state"] == "cancelled" and final[REVOKED]["run"] is None
    assert final[NAME]["id"] == approved and final[REVOKED]["id"] == revoked
    assert final[NAME]["expires_ms"] > due
    run = final[NAME]["run"]
    assert run, "no durable Run for the authorized occurrence"

    with open_history(root, "ro") as db:
        predicted = db.execute(
            "SELECT r.id,r.status,r.text,t.id,t.prompt,t.provider,t.model,t.endpoint,t.preset "
            "FROM runs r JOIN tasks t ON t.id=r.task WHERE r.id<>'prior-run'").fetchall()
        assert len(predicted) == 1, predicted
        actual_run, status, answer, task, prompt, provider, model, route, preset = predicted[0]
        assert actual_run == run and status == "completed" and "91468253071" in answer
        assert (prompt, provider, model, route, preset) == (PROMPT, "vllm", MODEL, endpoint, "material-workflow")
        snapshot = db.execute("SELECT id,name,content,sha256,allow_send,approved_endpoint FROM materials WHERE task=?",
                              (task,)).fetchall()
        assert len(snapshot) == 1 and snapshot[0][1:] == (NAME, BODY_BYTES, DIGEST.encode(), 1, endpoint)
        decisions = db.execute("SELECT run,update_id FROM events WHERE kind='decision_allowed'").fetchall()
        assert decisions == [(run, "llm.decision/workflow-read")], decisions
        steps = db.execute(
            "SELECT update_id FROM events WHERE run=? AND update_id LIKE 'workflow.%' ORDER BY seq",
            (run,)).fetchall()
        assert [step[0] for step in steps] == ["workflow.read.started", "workflow.read.completed",
                                              "workflow.summary.started", "workflow.summary.completed"], steps
        assert db.execute("SELECT text FROM events WHERE run=? AND kind='reference'", (run,)).fetchall() == [(snapshot[0][0],)]
        assert db.execute("SELECT count(*) FROM admissions WHERE run=?", (run,)).fetchone() == (1,)

    files = list((root / "journal").glob("*.json"))
    assert len(files) == 1, files
    receipt_bytes = files[0].read_bytes()
    receipt = json.loads(receipt_bytes)
    assert receipt["run"] == run and receipt["action"] == "workflow-read"
    assert receipt["status"] == "completed" and receipt["ownerCheckout"] and receipt["harnessApproved"]
    assert receipt["snapshotSha256"] == receipt["resultSha256"] == DIGEST
    assert receipt["materialId"] == snapshot[0][0] and receipt["references"] == [snapshot[0][0]]
    assert b"91468253071" not in receipt_bytes and b"76310429852" not in receipt_bytes

    records = schedule(root)
    assert set(records) == {approved, revoked}
    first = records[approved]
    assert not first["cancelled"] and int(first["ack"]) == due and not int(first["pending"]) and not int(first["next"])
    denied = records[revoked]
    assert denied["cancelled"] and not int(denied["ack"]) and not int(denied["pending"]) and not int(denied["next"])
    for record in records.values():
        assert record["scope"] == final[NAME]["origin_scope"] and record["conversation"] == CONVERSATION
        assert record["title"] == record["prompt"] == "loom-ai-scheduled-workflow"
        assert int(record["first"]) == due and not int(record["interval"])
    return run, records, receipt_bytes


def test(args, root):
    phase = None
    approved = None
    due = 0

    def classify(payload):
        if phase != "scheduled-deliver" or not approved:
            return None
        messages = [{"role": "system", "content": SYSTEM},
                    {"role": "user", "content": f"{PROMPT}\n\n[{NAME}]\n{BODY}"}]
        if (payload.get("model"), payload.get("stream"), payload.get("messages")) != (MODEL, True, messages):
            return None
        if "tools" in payload or "tool_choice" in payload:
            return None
        if int(schedule(root)[approved]["ack"]) != due:
            return None
        return phase

    class Relay(AuditHandler):
        def response_lines(self, event, response):
            for line in super().response_lines(event, response):
                yield line
                if response.status == 200 and line.strip() == b"data: [DONE]":
                    (root / "headless-model-replied").touch()

    with audit_model_calls(classify, Relay) as (endpoint, events):
        env = dict(os.environ, LOOM_AI_SCHEDULED_TRIAL=str(root),
                   LOOM_AI_VLLM_ENDPOINT=endpoint, LOOM_AI_VLLM_MODEL=MODEL)

        def start(name, timeout=40):
            nonlocal phase
            phase = "scheduled-" + name
            subprocess.run([*args, phase], env=env, check=True, timeout=timeout)

        start("init")
        seed_history(root)
        start("create")
        rows = grants(root)
        assert set(rows) == {NAME, REVOKED} and not events
        positive, negative = rows[NAME], rows[REVOKED]
        approved, revoked, due = positive["id"], negative["id"], positive["due_ms"]
        assert positive["state"] == "armed" and positive["material_bytes"] == BODY_BYTES and positive["run"] is None
        assert positive["material_sha256"] == DIGEST.encode() and positive["endpoint"] == endpoint
        assert negative["state"] == "cancelled" and negative["run"] is None
        assert negative["due_ms"] == due
        actual = schedule(root)
        assert set(actual) == {approved, revoked} and int(actual[approved]["next"]) == due
        assert not int(actual[approved]["ack"])

        # Changing the source after confirming must not change the admitted immutable snapshot.
        (root / NAME).write_bytes(b"CHANGED_FILE_AFTER_CONSENT\n")
        remaining = due / 1000 - time.time()
        assert 0 < remaining <= 15, f"expected the original host to be offline before due time, remaining {remaining:.2f}s"
        time.sleep(remaining + 0.15)
        start("deliver", timeout=115)
        assert events == ["scheduled-deliver"], events
        first = checked_receipt(root, approved, revoked, endpoint, due)
        deliverable = json.loads((root / "scheduled-deliver-deliverable.json").read_bytes())
        assert deliverable["run"] == first[0] and "91468253071" in deliverable["markdown"], deliverable
        start("reopen")
        assert events == ["scheduled-deliver"], f"cold reopen, catalog navigation, or a revoked grant made another model request: {events}"
        assert checked_receipt(root, approved, revoked, endpoint, due) == first, "cold reopen changed the admitted facts"
        assert json.loads((root / "scheduled-reopen-deliverable.json").read_bytes()) == deliverable


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("Scheduled workflow acceptance needs Python assertions enabled")
    with tempfile.TemporaryDirectory(prefix="loom-scheduled-") as temp:
        test(sys.argv[1:], Path(temp))
    print("One headless local vLLM request, one exact approved snapshot, one Run and receipt, one timing ACK, and zero calls for catalog navigation, revocation, or reopen.")
