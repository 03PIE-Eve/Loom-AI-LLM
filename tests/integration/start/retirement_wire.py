"""Offline, disposable profiles. No external model, credentials or user files."""
import contextlib
import json
import os
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

MODEL = "synthetic-retirement"
QUESTIONS = [{"id": "format", "question": "Which format?", "header": "Format",
              "options": [{"label": "Markdown", "recommended": True}, {"label": "PDF", "description": "Print-ready"}]},
             {"id": "sections", "question": "Select report sections", "multi_select": True,
              "options": [{"label": "Summary"}, {"label": "Details"}]},
             {"id": "notes", "question": "Add optional notes"}]
CALL = {"id": "call-original-a", "type": "function", "function": {
    "name": "ask_user_question", "arguments": json.dumps({"questions": QUESTIONS}, indent=2)}}
LAST = {"id": "call-original-b", "type": "function", "function": {
    "name": "ask_user_question", "arguments": json.dumps({"questions": [{"id": "length", "question": "How long?"}]})}}
ANSWER = {"answers": [{"id": "format", "selected": ["PDF"]},
                      {"id": "sections", "selected": ["Summary", "Details"], "custom": "Add appendix."},
                      {"id": "notes", "selected": []}]}
REQUIREMENT = {"criterion": "Export Markdown", "quote": "The report must export Markdown."}
PROPOSAL = "The report exports Markdown."
SUMMARY = "TEAM-SUMMARY-SAVED"
SCENARIOS = {
    "question_recovery": [("ask", "answer", "answer-last", "answer-cold"), ("ask", "cancel", "cancel-cold")],
    "team_retirement": [(phase, phase + "-cold") for phase in ("team-fail", "team-stop", "team-agent", "team-wait")],
    "template_recovery": [("template-crash", phase, phase + "-cold") for phase in ("template-resume", "template-cancel")],
    "template_schedule_receipts": [("schedule", "schedule-due", "schedule-cold"),
                                   ("schedule-revoke", "schedule-revoked-cold"),
                                   ("schedule-reroute", "schedule-rerouted-cold")],
}


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def classify(body):
    require(body["model"] == MODEL and body["stream"] is True, "unexpected route")
    messages = body["messages"]
    if body.get("tools"):
        require(len(body["tools"]) == 1 and body["tools"][0]["function"]["name"] == "ask_user_question" and
                messages[0] == {"role": "user", "content": "Configure the report."}, "question scope changed")
        if len(messages) == 1:
            return "question", {"content": "I need these choices.", "tool_calls": [{"index": 0, **CALL}]}
        require(len(messages) in (3, 5) and messages[1] == {
            "role": "assistant", "content": "I need these choices.", "tool_calls": [CALL]} and
            messages[2]["role"] == "tool" and messages[2]["tool_call_id"] == CALL["id"] and
            json.loads(messages[2]["content"]) == ANSWER, f"changed question continuation {messages}")
        if len(messages) == 3:
            return "answer", {"content": "Another question.", "tool_calls": [{"index": 0, **LAST}]}
        require(messages[3] == {"role": "assistant", "content": "Another question.", "tool_calls": [LAST]} and
                messages[4]["role"] == "tool" and messages[4]["tool_call_id"] == LAST["id"] and
                json.loads(messages[4]["content"]) == {"answers": [{"id": "length", "selected": [], "custom": "Short."}]},
                f"changed final answer {messages[3:]}")
        return "last", {"content": "Report ready."}
    if messages == [{"role": "user", "content": "Private seed"}]:
        return "seed", {"content": "Seed stored."}
    require(len(messages) == 2 and [m["role"] for m in messages] == ["system", "user"] and
            all(set(m) == {"role", "content"} for m in messages), f"unexpected history {messages}")
    instruction, data = [m["content"] for m in messages]
    if data == "Synthetic team plan.":
        if instruction.startswith("Apply this summary skill to the current message:\n\n"):
            return "summarizer", {"content": SUMMARY}
        require(instruction.startswith("Review only the text in the next user message."), f"unexpected team role {instruction}")
        return "reviewer", {"content": "POISON"}
    require("Private seed" not in instruction and body.get("response_format") == {"type": "json_object"} and
            body.get("chat_template_kwargs") == {"enable_thinking": False}, "unexpected template settings")
    if json.loads(data) == {"requirements": REQUIREMENT["quote"]}:
        require(PROPOSAL not in instruction, "proposal leaked to extraction")
        return "extract", {"content": json.dumps({"requirements": [REQUIREMENT]})}
    require(json.loads(data) == {"requirements": [dict(REQUIREMENT, id="R1")], "proposal": PROPOSAL},
            f"unexpected review input {data}")
    return "review", {"content": json.dumps({"coverage": [
        {"id": "R1", "status": "covered", "quote": PROPOSAL, "reason": "The format matches."}]})}


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        trial = self.server
        stage = trial.stage
        event = None
        try:
            require(self.path == "/v1/chat/completions" and not self.headers.get("Authorization"), "unexpected address or auth")
            event, delta = classify(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
            trial.events.append(event)
            if stage == "schedule-due":
                timing(trial.root, trial.approval, True)
            if event == "reviewer" and stage == "team-fail":
                self.send_error(503)
                return
            if event == "reviewer" or (event == "review" and stage == "template-crash"):
                (trial.root / "review-entered").touch(exist_ok=False)
                deadline = time.monotonic() + 30
                while not (trial.root / "release").exists() and not trial.exited.wait(0.025):
                    require(time.monotonic() < deadline, "held request not released")
                if event == "review":
                    return
            tokens = 99991 if event == "reviewer" else 35
            packet = {"choices": [{"index": 0, "delta": delta, "finish_reason": "tool_calls" if "tool_calls" in delta else "stop"}],
                      "usage": {"prompt_tokens": tokens, "completion_tokens": 12, "total_tokens": tokens + 12}}
            data = f"data: {json.dumps(packet)}\n\ndata: [DONE]\n\n".encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)
        except ConnectionError:
            if event != "reviewer":
                trial.errors.append(f"connection error {stage}/{event}")
        except Exception as exc:
            trial.errors.append(repr(exc))
            self.send_error(400)
        finally:
            if event == "reviewer" and stage != "team-fail":
                (trial.root / "late").touch()
            if event == "review" and stage == "template-crash":
                trial.drained.set()


@contextlib.contextmanager
def database(root):
    # Inspect a private copy. Opening a hot journal in place could affect application recovery.
    source = root / "history/history.sqlite3"
    require(source.is_file(), "missing history")
    with tempfile.TemporaryDirectory(dir=root) as trial:
        for suffix in ("", "-journal", "-wal"):
            item = source.with_name(source.name + suffix)
            if item.is_file():
                shutil.copyfile(item, Path(trial) / item.name)
        with contextlib.closing(sqlite3.connect(Path(trial) / source.name)) as db:
            yield db


def timing(root, approved, started=False):
    records = json.loads((root / "journal/workflow-schedules/schedules.json").read_bytes())["entries"]
    require(len(records) == 1, "unexpected number of Harness schedules")
    row = records[0]
    require(row["id"] == approved[0] and row["scope"] == approved[7] and row["conversation"] == approved[8] and
            row["title"] == row["prompt"] == "loom-ai-scheduled-workflow" and
            int(row["first"]) == approved[1] and not int(row["interval"]), "wrong Harness scope or private fields")
    if started:
        require(not row["cancelled"] and int(row["ack"]) == approved[1] and not int(row["pending"]),
                "model dispatch preceded the exact Harness ACK")
    return row


def check(db, stage, prior, endpoint, root):
    def rows(query):
        return db.execute("SELECT " + query).fetchall()

    runs = rows("id,status,text FROM runs ORDER BY rowid")
    if stage.startswith("team-"):
        roles = rows("run,role,status,error,text FROM team_text_roles_v1 ORDER BY role")
        stops = rows("reason FROM team_text_stops_v1")
        usage = rows("calls,reported,input_tokens,output_tokens,total_tokens FROM run_usage")
        reason = "failed" if "fail" in stage else "cancelled" if "stop" in stage or "wait" in stage else "interrupted"
        section = {"failed": "模型调用失败。", "cancelled": "已取消。", "interrupted": "已中断。"}[reason]
        require(len(runs) == 1 and runs[0][1:] == ("completed", f"## 审阅\n\n{section}\n\n## 摘要\n\n{SUMMARY}") and
                len(roles) == 2 and roles[0][:3] == (runs[0][0], "reviewer", reason) and roles[0][4] == "" and
                roles[1] == (runs[0][0], "summarizer", "completed", "", SUMMARY) and
                stops == ([] if reason == "failed" else [(reason,)]) and usage == [(1, 1, 35, 12, 47)],
                f"partial receipt mismatch {runs} {roles} {stops} {usage}")
        return runs, roles, stops, usage
    if stage.startswith("schedule"):
        grants = rows("id,due_ms,model,endpoint,input_digest,approved_ms,max_admitted,scope,conversation,state FROM template_schedule_grants_v1")
        occurrences = rows("schedule,due_ms,disposition,run,acknowledged,dispatch_started FROM template_schedule_occurrences_v1")
        require(len(grants) == 1 and grants[0][2:4] == (MODEL, endpoint) and grants[0][5] < grants[0][1] and
                grants[0][6] == 1 and (not prior or grants[0][:9] == prior[0]), f"wrong approval {grants}")
        approval, status = grants[0][:9], grants[0][9]
        receipt = timing(root, approval, stage in ("schedule-due", "schedule-cold"))
        if stage.startswith(("schedule-revoke", "schedule-reroute")):
            expected = ("cancelled",) if "revoke" in stage else ("route_changed",)
            if stage == "schedule-reroute":
                expected += ("armed",)
            require(status in expected and len(runs) == 1 and not occurrences,
                    f"revocation or rerouting allowed execution {grants} {occurrences}")
            if stage == "schedule-revoked-cold":
                require(receipt["cancelled"], "Harness retained a cancelled schedule")
            return approval, None
        if stage == "schedule":
            require(len(runs) == 1 and not occurrences and status == "armed", "scheduled before due")
            return approval, None
        require(len(runs) == 2 and status == "exhausted" and
                occurrences == [(grants[0][0], grants[0][1], "admitted", runs[1][0], 1, 1)], f"wrong occurrence {grants} {occurrences}")
        prior = approval, runs[1][0]
    if stage.startswith(("template-", "schedule")):
        workflow = rows("run,status,template,input_digest FROM workflow_template_runs_v1")
        attempts = rows("stage,attempt,closed,response IS NOT NULL,payload_digest FROM workflow_stage_attempts_v1 ORDER BY stage,attempt")
        require(len(workflow) == 1 and workflow[0][0] == runs[-1][0] and workflow[0][2] == "requirements-coverage/v1",
                f"wrong workflow {workflow}")
        if stage.startswith("schedule"):
            require(workflow[0][3] == prior[0][4], "changed approved fields")
        else:
            require(len(runs) == 1 and (not prior or prior[0] == runs[0][0]), "created a replacement workflow")
        # 'closed' is the tombstone for an abandoned attempt with no response.
        require(attempts[0][:4] == ("extract-requirements", 1, 0, 1) and
                attempts[1][:2] == ("review-coverage", 1), f"wrong checkpoints {attempts}")
        if stage == "template-crash":
            require(len(attempts) == 2 and attempts[1][2:4] == (0, 0), "missing uncommitted review")
        else:
            cancelled = "cancel" in stage
            require(workflow[0][1] == ("cancelled" if cancelled else "completed") and
                    len(attempts) == (3 if "resume" in stage else 2) and
                    attempts[-1][2:4] == (int(cancelled), int(not cancelled)) and
                    attempts[1][4] == attempts[-1][4] and
                    ("resume" not in stage or attempts[1][2:4] == (1, 0) and attempts[-1][1] == 2),
                    f"wrong resumed attempts {workflow} {attempts}")
        if stage.startswith("schedule"):
            return prior
        return runs[0][0], workflow, attempts
    question = rows("q.run,q.state,b.call_id,b.tool_call,b.submission FROM user_question_runs_v1 q "
                    "JOIN user_question_batches_v1 b ON b.run=q.run ORDER BY b.sequence")
    state = "pending" if stage in ("ask", "answer") else "cancelled" if stage.startswith("cancel") else "completed"
    require(len(runs) == 1 and len(question) == (2 if stage.startswith("answer") else 1) and (not prior or prior[0] == runs[0][0]) and
            question[0][:3] == (runs[0][0], state, CALL["id"]) and json.loads(question[0][3]) == CALL and
            bool(question[0][4]) == stage.startswith("answer"), f"wrong question state {state} {question}")
    if len(question) == 2:
        require(question[1][:3] == (runs[0][0], state, LAST["id"]) and json.loads(question[1][3]) == LAST and
                bool(question[1][4]) == (state == "completed"), "wrong second batch or submission")
    return runs[0][0], runs, question


def launch(exe, runtime, packages, scenario):
    for stages in SCENARIOS[scenario]:
        with tempfile.TemporaryDirectory(prefix="rt-") as path, ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
            root = server.root = Path(path).resolve()
            (root / "private-retirement-test").touch(exist_ok=False)
            port = server.server_port
            env = dict(os.environ, QT_QPA_PLATFORM="offscreen")
            for key in ("USERPROFILE", "APPDATA", "LOCALAPPDATA", "TEMP", "TMP"):
                env[key] = str(root)
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            previous = None
            try:
                for phase in stages:
                    if phase in ("schedule-due", "schedule-revoked-cold", "schedule-rerouted-cold"):
                        server.approval = previous[0]
                        time.sleep(max(0, previous[0][1] / 1000 + 0.25 - time.time()))
                    server.stage, server.events, server.errors = phase, [], []
                    server.exited, server.drained = threading.Event(), threading.Event()
                    args = [exe, runtime, packages, "--retire-" + phase, MODEL, str(port), root.as_posix()]
                    try:
                        child = subprocess.run(args, cwd=root, env=env, timeout=42)
                    finally:
                        server.exited.set()
                    if phase == "template-crash" and child.returncode == 87:
                        require(server.drained.wait(3), "held review never exited")
                    expected = {"ask": ["question"], "answer": ["answer"], "answer-last": ["last"], "schedule": ["seed"],
                                "schedule-revoke": ["seed"], "schedule-reroute": ["seed"],
                                "template-crash": ["extract", "review"], "template-resume": ["review"],
                                "schedule-due": ["extract", "review"]}.get(phase, [])
                    if phase in ("team-fail", "team-stop", "team-agent", "team-wait"):
                        expected = ["reviewer", "summarizer"]
                    print(f"{phase}: exit={child.returncode}, requests={server.events}, errors={server.errors}", flush=True)
                    require(not server.errors and sorted(server.events) == expected and
                            child.returncode == (87 if phase == "template-crash" else 0), f"unexpected host outcome {phase}")
                    with database(root) as db:
                        current = check(db, phase, previous, f"http://127.0.0.1:{port}/v1/chat/completions", root)
                    if phase.endswith("-cold"):
                        require(current == previous, "reopening changed terminal receipts")
                    previous = current
            finally:
                server.shutdown()
                thread.join()


if __name__ == "__main__":
    launch(*sys.argv[1:])
