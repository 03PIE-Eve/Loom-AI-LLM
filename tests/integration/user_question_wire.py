"""Verify cold user-question continuation with the published Agent and an installed LLM."""
import contextlib
import hashlib
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile

from local_wire_audit import AuditHandler, audit_model_calls


AGENT_SHA256 = "5c887fa026c818b4e57a1867b99bc5dfc34f3b89dd38f07d936d57e8eebfd7b9"
MODEL = "user-question-fixture"
TOOL = "ask_user_question"
CASES = {
    "question-respond": ("question-workspace-a", "Configure the QUIET-FIXTURE report.", "Which report format?"),
    "question-cancel": ("question-workspace-b", "Configure the STOP-FIXTURE report.", "Which pending report format?"),
    "question-direct": ("question-workspace-a", "Answer the DIRECT-FIXTURE question.", None),
}
REPLIES = {
    "resume": "Quiet fixture completed exactly once.",
    "question-direct": "Direct question fixture response.",
}
ANSWER = {"answers": [
    {"id": "format", "selected": ["PDF"]},
    {"id": "sections", "selected": ["Summary", "Details"], "custom": "Add a reproducible appendix."},
    {"id": "notes", "selected": []},
]}
observed_packets = []


def wire_call(case):
    questions = [
        {"id": "format", "question": CASES[case][2], "header": "Format",
         "options": [{"label": "Markdown", "recommended": True}, {"label": "PDF", "description": "Print-ready"}]},
        {"id": "sections", "question": "Select report sections", "multi_select": True,
         "options": [{"label": "Summary"}, {"label": "Details"}]},
        {"id": "notes", "question": "Add optional notes"},
    ]
    # Retain distinct whitespace in the wire arguments so reserializing is detectable.
    arguments = json.dumps({"questions": questions}, indent=2)
    return {"id": "call-original-" + case, "type": "function", "function": {"name": TOOL, "arguments": arguments}}


def classify(packet):
    observed_packets.append(packet)
    if packet.get("model") != MODEL or packet.get("stream") is not True:
        return None
    messages = packet.get("messages", [])
    if not messages or messages[0].get("role") != "user":
        return None
    tools = packet.get("tools", [])
    original = messages[0].get("content")
    case = next((case_id for case_id, (_, prompt, _) in CASES.items() if prompt == original), None)
    if case == "question-direct":
        return case if len(messages) == 1 and not tools else None
    if case is None or len(tools) != 1 or tools[0].get("type") != "function" or tools[0].get("function", {}).get("name") != TOOL:
        return None
    if len(messages) == 1:
        return case
    if case != "question-respond" or len(messages) != 3:
        return None
    expected_tool_call = wire_call(case)
    if (messages[1].get("role") != "assistant" or messages[1].get("content") != "I need these choices." or
            messages[1].get("tool_calls") != [expected_tool_call] or messages[2].get("role") != "tool" or
            messages[2].get("tool_call_id") != expected_tool_call["id"]):
        return None
    if json.loads(messages[2].get("content", "null")) != ANSWER:
        return None
    return "resume"


class Questions(AuditHandler):
    def forward(self, event, _payload):
        if event in REPLIES:
            choice = {"index": 0, "delta": {"content": REPLIES[event]}, "finish_reason": "stop"}
        else:
            delta = {"content": "I need these choices.", "tool_calls": [{"index": 0, **wire_call(event)}]}
            choice = {"index": 0, "delta": delta, "finish_reason": "tool_calls"}
        packet = {"choices": [choice], "usage": {"prompt_tokens": 16, "completion_tokens": 8, "total_tokens": 24}}
        data = f"data: {json.dumps(packet)}\n\ndata: [DONE]\n\n".encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


def database(root, mode):
    uri = (root / "history" / "history.sqlite3").as_uri()
    return contextlib.closing(sqlite3.connect(uri + "?mode=" + mode, uri=True))


def seed(root):
    with database(root, "rw") as db, db:
        db.execute("PRAGMA foreign_keys=ON")
        db.executemany("INSERT INTO workspaces(id,name) VALUES(?,?)",
                       [("question-workspace-a", "Question Alpha"), ("question-workspace-b", "Question Beta")])
        db.executemany("INSERT INTO conversations(id,title,workspace) VALUES(?,?,?)",
                       [(case, prompt, workspace) for case, (workspace, prompt, _) in CASES.items()])


def verify_runs(root, phase, initial=None):
    expected = {"question-respond": ("awaiting_input", ""), "question-cancel": ("awaiting_input", "")}
    if phase != "draft":
        expected = {"question-respond": ("completed", REPLIES["resume"]),
                    "question-cancel": ("cancelled", None), "question-direct": ("completed", REPLIES["question-direct"])}
    with database(root, "ro") as db:
        rows = db.execute("""SELECT r.conversation, r.id, r.status, r.text, t.preset
              FROM runs r JOIN tasks t ON t.id=r.task ORDER BY r.rowid""").fetchall()
    if len(rows) != len(expected) or {row[0] for row in rows} != expected.keys():
        raise AssertionError(f"Each admitted conversation must have a single Run through suspension and continuation: {rows}")
    for case, run, status, text, preset in rows:
        desired, final = expected[case]
        if status != desired or (final is not None and text != final):
            raise AssertionError(f"Unexpected {phase} lifecycle: {(case, status, text)}")
        if case != "question-direct" and (preset != "user-question" or (initial and initial[case] != run)):
            raise AssertionError("The persisted preset or original Run identity changed")
    return {case: run for case, run, *_ in rows}


def exercise(root, args, endpoint, events):
    packages = [("LLM", "org.loom.ai.llm", Path(args[2])), ("AGENT", "org.loom.ai.agent", Path(args[3]))]
    digests = {}
    for role, _, path in packages:
        digest = hashlib.sha256(path.read_bytes()).hexdigest()
        expected = os.environ.get(f"LOOM_AI_USER_QUESTION_{role}_PACKAGE_SHA256", AGENT_SHA256 if role == "AGENT" else digest)
        if digest != expected.strip().lower() or (role == "AGENT" and digest != AGENT_SHA256):
            raise AssertionError(f"User question fixture received the wrong {role} package")
        digests[role] = digest
    env = dict(os.environ, LOOM_AI_USER_QUESTION_TRIAL=str(root), LOOM_AI_VLLM_ENDPOINT=endpoint,
               LOOM_AI_VLLM_MODEL=MODEL)

    def phase(name):
        process = subprocess.run([*args, "user-question-" + name], env=env, timeout=50, capture_output=True)
        sys.stdout.buffer.write(process.stdout)
        sys.stderr.buffer.write(process.stderr)
        sys.stdout.flush()
        sys.stderr.flush()
        if process.returncode:
            print(f"User-question fixture observed events: {events}", file=sys.stderr, flush=True)
            print(json.dumps(observed_packets, ensure_ascii=False, indent=2), file=sys.stderr, flush=True)
            try:
                with database(root, "ro") as db:
                    print(f"Run states: {db.execute('SELECT conversation,status,text FROM runs').fetchall()}",
                          file=sys.stderr, flush=True)
            except sqlite3.Error:
                pass
        process.check_returncode()
        if name == "init":
            for role, module, _ in packages:
                if f"{module} {digests[role]}".encode("ascii") not in process.stdout.splitlines():
                    raise AssertionError(f"Installed {role} does not match the verified archive")

    phase("init")
    seed(root)
    phase("draft")
    initial = verify_runs(root, "draft")
    if events != ["question-respond", "question-cancel"]:
        raise AssertionError(f"Draft generation sent unexpected requests: {events}")
    phase("resolve")
    verify_runs(root, "resolve", initial)
    phase("reopen")
    verify_runs(root, "reopen", initial)
    if events != ["question-respond", "question-cancel", "resume", "question-direct"]:
        raise AssertionError(f"Unexpected model continuation, cancellation, cold display or direct Q&A traffic: {events}")
    for role, _, path in packages:
        if hashlib.sha256(path.read_bytes()).hexdigest() != digests[role]:
            raise AssertionError(f"{role} package changed during acceptance")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="loom-user-question-") as directory, \
            audit_model_calls(classify, Questions, upstream=False) as (endpoint, events):
        exercise(Path(directory), sys.argv[1:], endpoint, events)
    print("Installed LLM and released Agent continued the original user question with an exact tool call and one "
          "structured answer. Cancellation and terminal reopen sent no model traffic. Standalone Q&A worked.")
