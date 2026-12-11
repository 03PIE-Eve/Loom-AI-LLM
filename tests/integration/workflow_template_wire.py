"""Audit installed workflow recovery on an isolated loopback model route."""
import contextlib
import hashlib
import html
import json
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import threading
import time

from local_wire_audit import AuditHandler, audit_model_calls


AGENT_SHA256 = "9b5f8921dfc5c8507d4abb5bf4d36f968c166fb19a2c28589bc22767f010a043"
TEMPLATE = "requirements-coverage/v1"
EXTRACT, REVIEW, PUBLISH = "extract-requirements", "review-coverage", "publish-report"
MAIN, CANCEL, DIRECT = "workflow-resume", "workflow-cancel", "workflow-direct"
DIRECT_PROMPT = "Answer the WORKFLOW-DIRECT fixture."
DIRECT_REPLY = "Workflow standalone fixture response."
SCOPES = {
    MAIN: ("workflow-workspace-a", "Workflow Resume", "The report must export Markdown.\nPrinting must retain the legend.",
           "The report exports Markdown.\nLegend behavior is pending."),
    CANCEL: ("workflow-workspace-b", "Workflow Cancel", "The alternate report must export CSV.",
             "The alternate report exports CSV."),
    DIRECT: ("workflow-workspace-a", "Workflow Direct", None, None),
}
INSTRUCTIONS = {
    EXTRACT: "bd70f43e2694a0c8b09cf4bf6887e56158b760dbca24d600f3953936a2ca7a36",
    REVIEW: "1d6575442d8d0642484459398f5c9d89a92fa3d12cc3caee74a1484cb3db188d",
}
EXPECTED = {
    "init": [], "start": ["extract-main", "hold-main"], "resume": ["review-main"],
    "cancel": ["extract-cancel", "hold-cancel"], "reopen": [], "standalone": ["direct"],
}
FIXTURE_OUTPUTS = {
    "extract-main": {"requirements": [
        {"criterion": "Export Markdown", "quote": "The report must export Markdown."},
        {"criterion": "Keep the legend when printing", "quote": "Printing must retain the legend."},
    ]},
    "extract-cancel": {"requirements": [
        {"criterion": "Export CSV", "quote": "The alternate report must export CSV."},
    ]},
    "review-main": {"coverage": [
        {"id": "R1", "status": "covered", "quote": "The report exports Markdown.", "reason": "The format matches."},
        {"id": "R2", "status": "uncertain", "quote": "Legend behavior is pending.", "reason": "Printing behavior is unspecified."},
    ]},
}
FIXTURE_USAGE = {"extract-main": (37, 21, 58), "review-main": (52, 34, 86),
                 "extract-cancel": (18, 12, 30), "direct": (11, 7, 18)}


def digest(value):
    return hashlib.sha256(json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(",", ":")).encode()).hexdigest()


def canonical_requirements(result):
    return [dict(item, id=f"R{index}", criterion=item["criterion"].strip())
            for index, item in enumerate(result["requirements"], 1)]


class WorkflowWire:
    def __init__(self, root, live):
        self.root = root
        self.live = live
        self.model = os.environ.get("LOOM_AI_WORKFLOW_TEMPLATE_LIVE_MODEL", "qwen35-4b") if live else "workflow-template-fixture"
        self.phase = "init"
        self.next_event = 0
        self.requests = {}
        self.outputs = {}
        self.usage = {}
        self.released = threading.Event()
        self.lock = threading.Lock()
        self.rejected = []

    def classify(self, packet):
        with self.lock:
            pending = EXPECTED[self.phase][self.next_event:]
            if pending and self.matches(pending[0], packet):
                event = pending[0]
                self.next_event += 1
                self.requests[event] = packet
                return event
            self.rejected.append(packet)
            return None

    def matches(self, event, packet):
        if not isinstance(packet, dict):
            return False
        messages = packet.get("messages")
        baseline = {"model": self.model, "messages": messages, "stream": True,
                    "stream_options": {"include_usage": True}}
        if event == "direct":
            return packet == baseline and messages == [{"role": "user", "content": DIRECT_PROMPT}]
        if packet != {**baseline, "response_format": {"type": "json_object"},
                      "chat_template_kwargs": {"enable_thinking": False}}:
            return False
        if not isinstance(messages, list) or len(messages) != 2 or any(
                not isinstance(m, dict) or set(m) != {"role", "content"} for m in messages):
            return False
        if [m["role"] for m in messages] != ["system", "user"] or any(not isinstance(m["content"], str) for m in messages):
            return False
        extraction = event.startswith("extract-")
        if hashlib.sha256(messages[0]["content"].encode()).hexdigest() != INSTRUCTIONS[EXTRACT if extraction else REVIEW]:
            return False
        case = CANCEL if event.endswith("-cancel") else MAIN
        _, _, requirements, proposal = SCOPES[case]
        if extraction:
            expected = {"requirements": requirements}
        else:
            extracted = self.outputs.get("extract-cancel" if case == CANCEL else "extract-main")
            if not extracted:
                return False
            expected = {"requirements": canonical_requirements(extracted), "proposal": proposal}
        try:
            return json.loads(messages[1]["content"]) == expected
        except ValueError:
            return False


def model_handler(wire):
    class Responses(AuditHandler):
        def forward(self, event, payload):
            released = wire.released
            if event == "hold-main":
                deadline = time.monotonic() + 40
                while not (wire.root / "workflow-template-ui-ready").exists():
                    if time.monotonic() >= deadline or released.wait(0.025):
                        return
                (wire.root / "held-template-review").touch()
            elif event == "hold-cancel":
                (wire.root / "held-template-cancel").touch()
            elif wire.live and event in {"extract-main", "review-main"}:
                super().forward(event, payload)
                return
            else:
                reply = DIRECT_REPLY if event == "direct" else FIXTURE_OUTPUTS[event]
                usage = FIXTURE_USAGE[event]
                with wire.lock:
                    wire.outputs[event], wire.usage[event] = reply, usage
                text = reply if isinstance(reply, str) else json.dumps(reply, ensure_ascii=False)
                choice = {"index": 0, "delta": {"content": text}, "finish_reason": "stop"}
                packet = {"choices": [choice], "usage": dict(zip(("prompt_tokens", "completion_tokens", "total_tokens"), usage))}
                body = f"data: {json.dumps(packet)}\n\ndata: [DONE]\n\n".encode()
                self.send_response(200)
                self.send_header("Content-Type", "text/event-stream")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            released.wait(75)

        def response_lines(self, event, response):
            content, usage = [], None
            for line in super().response_lines(event, response):
                if line.strip() == b"data: [DONE]":
                    with wire.lock:
                        wire.outputs[event] = json.loads("".join(content))
                        wire.usage[event] = usage
                elif line.startswith(b"data: "):
                    packet = json.loads(line[6:])
                    for choice in packet.get("choices", []):
                        content.append(choice.get("delta", {}).get("content") or "")
                    if packet.get("usage"):
                        usage = tuple(packet["usage"][key] for key in ("prompt_tokens", "completion_tokens", "total_tokens"))
                yield line

    return Responses


def seed(root):
    with contextlib.closing(sqlite3.connect((root / "history" / "history.sqlite3").as_uri() + "?mode=rw", uri=True)) as db, db:
        db.execute("PRAGMA foreign_keys=ON")
        db.executemany("INSERT INTO workspaces(id,name) VALUES(?,?)",
                       [("workflow-workspace-a", "Workflow Alpha"), ("workflow-workspace-b", "Workflow Beta")])
        db.executemany("INSERT INTO conversations(id,title,workspace) VALUES(?,?,?)",
                       [(case, title, workspace) for case, (workspace, title, _, _) in SCOPES.items()])


def history(root):
    # Recovery of a hot journal must not change the database the next host will open.
    with tempfile.TemporaryDirectory(prefix="loom-workflow-template-history-") as directory:
        source = root / "history" / "history.sqlite3"
        db_path = Path(directory) / source.name
        for suffix in ("", "-wal", "-journal"):
            candidate = source.with_name(source.name + suffix)
            if candidate.exists():
                shutil.copyfile(candidate, db_path.with_name(db_path.name + suffix))
        with contextlib.closing(sqlite3.connect(db_path)) as db:
            db.row_factory = sqlite3.Row
            rows = db.execute("""SELECT r.id AS run,r.task,r.conversation,r.status,r.text,t.preset,t.model,t.endpoint,
                   w.history_id,w.workspace,w.template,w.input_digest,w.binding_digest,w.fields,w.stages,w.status AS workflow_status,
                   w.revoked,u.calls,u.reported,u.input_tokens,u.output_tokens,u.total_tokens
                FROM runs r JOIN tasks t ON t.id=r.task LEFT JOIN workflow_template_runs_v1 w ON r.id=w.run
                LEFT JOIN run_usage u ON r.id=u.run ORDER BY r.rowid""").fetchall()
            attempts = db.execute("""SELECT run,stage,attempt,payload_digest,closed,response,response_digest
                FROM workflow_stage_attempts_v1 ORDER BY stage,attempt""").fetchall()
    result = {}
    for row in rows:
        case = row["conversation"]
        if case in result:
            raise AssertionError(f"Multiple Runs in {case}")
        result[case] = dict(row, attempts=[dict(item) for item in attempts if item["run"] == row["run"]])
    return result


def stage_digest(endpoint, packet):
    payload = {key: value for key, value in packet.items() if key not in {"stream", "stream_options"}}
    return digest(["loom.ai.workflow-model-request/v1", endpoint, payload]).encode()


def attempt_states(wire, endpoint, record, expected):
    attempts = record["attempts"]
    if len(attempts) != len(expected):
        raise AssertionError(f"Wrong number of stage attempts: {attempts}")
    for row, (stage, attempt, event, closed) in zip(attempts, expected):
        payload_digest = stage_digest(endpoint, wire.requests[event])
        if (row["stage"], row["attempt"], row["payload_digest"]) != (stage, attempt, payload_digest):
            raise AssertionError(f"Wrong stage dispatch identity: {row}")
        if closed is not None and row["closed"] != closed:
            raise AssertionError(f"Wrong interrupted attempt state: {row}")
        output = wire.outputs.get(event)
        if output is None:
            if row["response"] is not None or row["response_digest"] is not None:
                raise AssertionError(f"Held request acquired a response: {row}")
        else:
            receipt = digest(["loom.ai.workflow-stage-receipt/v1", record["run"], TEMPLATE,
                              record["binding_digest"].decode(), stage, payload_digest.decode(), output]).encode()
            if json.loads(row["response"]) != output or row["response_digest"] != receipt:
                raise AssertionError(f"The saved structured response or receipt changed: {row}")


def workflow_state(record, case, status, stage_statuses, endpoint, wire, completed_events):
    workspace, _, requirements, proposal = SCOPES[case]
    fields = [["requirements", requirements], ["proposal", proposal]]
    input_digest = digest(["loom.ai.workflow-input/v1", TEMPLATE, fields])
    binding = digest(["loom.ai.workflow-route/v1", record["history_id"], case, workspace, record["task"], record["run"],
                      TEMPLATE, input_digest, "vllm", wire.model, endpoint]).encode()
    if (not record["history_id"] or record["revoked"] != 0 or record["workspace"] != workspace or
            record["workflow_status"] != status or record["status"] != status or record["template"] != TEMPLATE or
            record["preset"] != "workflow-template" or record["model"] != wire.model or record["endpoint"] != endpoint or
            json.loads(record["fields"]) != fields or record["input_digest"] != input_digest.encode() or
            record["binding_digest"] != binding):
        raise AssertionError(f"Unexpected {case} scope or lifecycle: {record}")
    extract_status, review_status, publish_status = stage_statuses
    expected_stages = [[EXTRACT, "提取验收项", extract_status, [["requirements-analyst", "需求分析", extract_status]]],
                       [REVIEW, "复核方案覆盖", review_status, [["coverage-reviewer", "覆盖复核", review_status]]],
                       [PUBLISH, "生成审阅报告", publish_status, []]]
    if json.loads(record["stages"]) != expected_stages or (status != "completed" and record["text"]):
        raise AssertionError(f"Unexpected stages or report before publication: {record}")
    counts = [wire.usage[event] for event in completed_events]
    if any(value is None for value in counts):
        raise AssertionError("The upstream model omitted usage for a committed stage")
    usage = tuple(record[key] for key in ("calls", "reported", "input_tokens", "output_tokens", "total_tokens"))
    if usage != (len(counts), len(counts), *(sum(values) for values in zip(*counts))):
        raise AssertionError(f"Only committed model calls should contribute to usage: {usage}, {counts}")


def completed_report(wire, record):
    source = SCOPES[MAIN][2]
    proposal = SCOPES[MAIN][3]
    extracted = wire.outputs["extract-main"]["requirements"]
    reviewed = wire.outputs["review-main"]["coverage"]
    if len(extracted) != 2 or any(not row["quote"].strip() or row["quote"] not in line
                                  for row, line in zip(extracted, source.splitlines())):
        raise AssertionError(f"Extraction did not produce the two original source-backed requirements: {extracted}")
    by_id = {row["id"]: row for row in reviewed}
    if (len(reviewed) != 2 or set(by_id) != {"R1", "R2"} or by_id["R1"]["status"] != "covered" or
            by_id["R2"]["status"] not in {"partial", "missing", "uncertain"} or
            by_id["R1"]["quote"] not in proposal.splitlines()[0]):
        raise AssertionError(f"Review did not distinguish the covered export from the unresolved legend: {reviewed}")
    report = html.unescape(record["text"])
    if not report.startswith("# 需求与方案对照审阅\n") or any(
            report.count(f"| {key} |") != 1 or (row["quote"] and (row["quote"] not in proposal or row["quote"] not in report))
            for key, row in by_id.items()):
        raise AssertionError(f"The final report does not preserve the canonical evidence: {report}")


def exercise(args, wire, endpoint, events):
    packages = [("LLM", "org.loom.ai.llm", Path(args[2])), ("AGENT", "org.loom.ai.agent", Path(args[3]))]
    hashes = {}
    for role, _, path in packages:
        actual = hashlib.sha256(path.read_bytes()).hexdigest()
        expected = os.environ.get(f"LOOM_AI_WORKFLOW_TEMPLATE_{role}_PACKAGE_SHA256", AGENT_SHA256 if role == "AGENT" else actual)
        if actual != expected.strip().lower() or (role == "AGENT" and actual != AGENT_SHA256):
            raise AssertionError(f"The workflow fixture received the wrong {role} package")
        hashes[role] = actual
    env = dict(os.environ, LOOM_AI_WORKFLOW_TEMPLATE_TRIAL=str(wire.root), LOOM_AI_VLLM_ENDPOINT=endpoint,
               LOOM_AI_VLLM_MODEL=wire.model)

    def phase(name):
        with wire.lock:
            wire.phase, wire.next_event = name, 0
            wire.released = threading.Event()
        first = len(events)
        try:
            process = subprocess.run([*args, "workflow-template-" + name], env=env, timeout=95, capture_output=True)
        finally:
            wire.released.set()
        sys.stdout.buffer.write(process.stdout)
        sys.stderr.buffer.write(process.stderr)
        sys.stdout.flush()
        sys.stderr.flush()
        if process.returncode or events[first:] != EXPECTED[name]:
            raise AssertionError(f"Failed {name} ({process.returncode}), model events {events[first:]}, rejected {wire.rejected}")
        if name == "init":
            for role, module, _ in packages:
                if f"{module} {hashes[role]}".encode() not in process.stdout.splitlines():
                    raise AssertionError(f"The installed {role} digest does not match the fixture package")

    phase("init")
    seed(wire.root)
    phase("start")
    first = history(wire.root)
    if set(first) != {MAIN}:
        raise AssertionError(f"Expected a single started workflow: {first}")
    workflow_state(first[MAIN], MAIN, "running", ("completed", "running", "pending"), endpoint, wire, ["extract-main"])
    attempt_states(wire, endpoint, first[MAIN], [(EXTRACT, 1, "extract-main", 0), (REVIEW, 1, "hold-main", 0)])

    phase("resume")
    resumed = history(wire.root)
    if set(resumed) != {MAIN} or any(resumed[MAIN][field] != first[MAIN][field] for field in ("run", "task", "binding_digest")):
        raise AssertionError("Recovery did not settle the same frozen Run")
    if wire.requests["hold-main"] != wire.requests["review-main"]:
        raise AssertionError("Recovery dispatched different approved review bytes")
    workflow_state(resumed[MAIN], MAIN, "completed", ("completed", "completed", "completed"), endpoint, wire,
                   ["extract-main", "review-main"])
    attempt_states(wire, endpoint, resumed[MAIN], [(EXTRACT, 1, "extract-main", 0), (REVIEW, 1, "hold-main", 1),
                                                   (REVIEW, 2, "review-main", 0)])
    completed_report(wire, resumed[MAIN])

    phase("cancel")
    final = history(wire.root)
    if set(final) != {MAIN, CANCEL} or final[MAIN] != resumed[MAIN]:
        raise AssertionError("Cancelling in the second workspace changed the completed workflow")
    workflow_state(final[CANCEL], CANCEL, "cancelled", ("completed", "cancelled", "pending"), endpoint, wire, ["extract-cancel"])
    attempt_states(wire, endpoint, final[CANCEL], [(EXTRACT, 1, "extract-cancel", 0), (REVIEW, 1, "hold-cancel", 1)])

    phase("reopen")
    if history(wire.root) != final:
        raise AssertionError("Read-only cold reopen modified a terminal workflow")
    phase("standalone")
    standalone = history(wire.root)
    if (set(standalone) != {MAIN, CANCEL, DIRECT} or any(standalone[case] != final[case] for case in final) or
            standalone[DIRECT]["status"] != "completed" or standalone[DIRECT]["text"] != DIRECT_REPLY or
            standalone[DIRECT]["workflow_status"] is not None or standalone[DIRECT]["attempts"]):
        raise AssertionError("The independent direct answer changed workflow history")
    for role, _, path in packages:
        if hashlib.sha256(path.read_bytes()).hexdigest() != hashes[role]:
            raise AssertionError(f"The {role} package changed during acceptance")


if __name__ == "__main__":
    live = os.environ.get("LOOM_AI_WORKFLOW_TEMPLATE_LIVE") == "1"
    with tempfile.TemporaryDirectory(prefix="loom-workflow-template-") as directory:
        wire = WorkflowWire(Path(directory), live)
        with audit_model_calls(wire.classify, model_handler(wire), upstream=live) as (endpoint, events):
            exercise(sys.argv[1:], wire, endpoint, events)
    route = "local WSL vLLM" if live else "synthetic loopback"
    print(f"Installed LLM and Agent audited the two stages on {route}, resumed only the interrupted review in its original Run, "
          "preserved stage receipts and actual usage, cancelled another workspace, and reopened the report with no model traffic.")
