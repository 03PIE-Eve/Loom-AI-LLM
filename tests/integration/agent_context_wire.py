"""Check the installed Agent context contract with scoped deterministic vLLM replies."""
import contextlib
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import threading


MODEL = "a04-agent-context-fixture"
OLD = "A04_CONTEXT_OLD_817"
LATEST = "A04_CONTEXT_LATEST_817"
CURRENT = "A04_CONTEXT_MEASURED_817"
FALLBACK = "A04_CONTEXT_FALLBACK_817"
OLD_ANSWER = "A04_CONTEXT_OLD_ANSWER_817"
LATEST_ANSWER = "A04_CONTEXT_LATEST_ANSWER_817"
ANSWER = "A04_CONTEXT_GENERATED_817"
SNAPSHOT = "A04_APPROVED_SNAPSHOT_817\n"
CALL_ID = "a04_real_material_call"
LIMIT = 512
TRIMMED = 173
CHAT = "/v1/chat/completions"
TOKENIZE = "/tokenize"
TOOLS = [{"type": "function", "function": {
    "name": "read_material", "description": "Read a selected text snapshot by materialId.",
    "parameters": {"type": "object", "properties": {"materialId": {"type": "string"}},
                   "required": ["materialId"], "additionalProperties": False},
}}]


def message(role, content, **extra):
    return {"role": role, "content": content, **extra}


def chat_prompt(messages, tools=None):
    prompt = {"model": MODEL, "messages": messages}
    if tools is not None:
        prompt["tools"] = tools
    return prompt


def chat_request(messages, tools=None):
    return {**chat_prompt(messages, tools), "stream": True, "stream_options": {"include_usage": True}}


def stream(delta, finish="stop", usage=None):
    packets = [{"choices": [{"index": 0, "delta": delta, "finish_reason": finish}]}]
    if usage is not None:
        packets.append({"choices": [], "usage": usage})
    return ("".join(f"data: {json.dumps(packet)}\n\n" for packet in packets) + "data: [DONE]\n\n").encode()


class ProofEndpoint:
    def __init__(self):
        self.seen = []
        self.failures = []
        self.measurement = None
        self.material = None
        self.lock = threading.Lock()

    def exercise(self, path, packet):
        with self.lock:
            step = len(self.seen)
            response = self.expected(step, path, packet)
            if response is None:
                self.failures.append((step, path))
            else:
                self.seen.append(path)
            return response

    def expected(self, step, path, packet):
        old_pair = [message("user", OLD), message("assistant", OLD_ANSWER)]
        latest_pair = [message("user", LATEST), message("assistant", LATEST_ANSWER)]
        if step == 0 and path == CHAT and packet == chat_request(old_pair[:1]):
            return "text/event-stream", stream({"content": OLD_ANSWER})
        if step == 1 and path == CHAT and packet == chat_request(old_pair + latest_pair[:1]):
            return "text/event-stream", stream({"content": LATEST_ANSWER})
        if step == 2 and path == CHAT:
            messages = packet.get("messages", [])
            if len(messages) != 5 or not isinstance(messages[-1].get("content"), str):
                return None
            prefix = CURRENT + "\n\nMaterialId: "
            text = messages[-1]["content"]
            identity = text[len(prefix):] if text.startswith(prefix) else ""
            if not identity or identity != identity.strip() or any(char in identity for char in "\n\r,"):
                return None
            if packet != chat_request(old_pair + latest_pair + [message("user", prefix + identity)], TOOLS):
                return None
            self.material = identity
            call = self.tool_call()
            return "text/event-stream", stream({"tool_calls": [{"index": 0, **call}]}, "tool_calls")
        if not self.material:
            return None
        tail = latest_pair + [message("user", CURRENT + "\n\nMaterialId: " + self.material),
                              message("assistant", "", tool_calls=[self.tool_call()]),
                              message("tool", SNAPSHOT, tool_call_id=CALL_ID)]
        if path == TOKENIZE and step in (3, 4):
            prompt = chat_prompt(old_pair + tail if step == 3 else tail, TOOLS)
            if packet != {**prompt, "add_generation_prompt": True, "return_token_strs": False}:
                return None
            if step == 4:
                self.measurement = prompt
            body = {"count": LIMIT if step == 3 else TRIMMED, "max_model_len": LIMIT}
            return "application/json", json.dumps(body).encode()
        if step == 5 and path == CHAT and self.measurement:
            expected = {**self.measurement, "stream": True, "stream_options": {"include_usage": True}}
            if packet != expected:
                return None
            return "text/event-stream", stream({"content": ANSWER}, usage={
                "prompt_tokens": TRIMMED, "completion_tokens": 1, "total_tokens": TRIMMED + 1,
            })
        return None

    def tool_call(self):
        return {"id": CALL_ID, "type": "function", "function": {
            "name": "read_material", "arguments": json.dumps({"materialId": self.material}, separators=(",", ":")),
        }}


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *_args):
        pass

    def do_POST(self):
        packet = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        reply = self.server.proof.exercise(self.path, packet)
        if reply is None:
            self.send_error(400, "Request outside the Agent context fixture")
            return
        content_type, body = reply
        self.send_response(200)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        self.server.proof.exercise(self.path, {})
        self.send_error(400, "Only the admitted fixture calls are expected")

    do_HEAD = do_GET


def check_history(site, turns, material=None):
    db_path = (site / "history/history.sqlite3").as_uri() + "?mode=ro"
    with contextlib.closing(sqlite3.connect(db_path, uri=True)) as db:
        rows = db.execute("""SELECT tasks.prompt, tasks.mode, runs.status, runs.text
                             FROM runs JOIN tasks ON tasks.id=runs.task ORDER BY runs.rowid""").fetchall()
        if len(rows) != len(turns) or any(row[:3] != (prompt, mode, "completed") or
                                          (expected != row[3] if material else expected not in row[3])
                                          for row, (prompt, mode, expected) in zip(rows, turns)):
            raise AssertionError("The admitted Agent context history was changed or did not complete")
        attachments = db.execute("SELECT id,content,allow_send FROM materials").fetchall()
        expected = [(material, SNAPSHOT.encode(), 1)] if material else []
        if attachments != expected:
            raise AssertionError("The fixture did not retain exactly the approved snapshot")
        decisions = db.execute("SELECT kind FROM events WHERE kind IN ('approval_requested','decision_allowed') ORDER BY seq").fetchall()
        if decisions != ([("approval_requested",), ("decision_allowed",)] if material else []):
            raise AssertionError("The material continuation did not have one recorded owner approval")


def archive_digest(path, variable):
    digest = hashlib.sha256(Path(path).read_bytes()).hexdigest()
    if os.environ.get(variable, digest).strip().lower() != digest:
        raise AssertionError(f"Unexpected installed Agent context input: {variable}")
    return digest


def verify_installed(root, endpoint, proof, arguments):
    llm = archive_digest(arguments[2], "LOOM_AI_AGENT_CONTEXT_LLM_SHA256")
    materials = archive_digest(arguments[5], "LOOM_AI_AGENT_CONTEXT_MATERIALS_SHA256")
    env = dict(os.environ, LOOM_AI_AGENT_CONTEXT_TRIAL=str(root), LOOM_AI_VLLM_ENDPOINT=endpoint, LOOM_AI_VLLM_MODEL=MODEL)
    for phase in ("measured", "fallback"):
        result = subprocess.run([*arguments, "agent-context-" + phase], env=env, timeout=44, capture_output=True)
        sys.stdout.buffer.write(result.stdout)
        sys.stderr.buffer.write(result.stderr)
        sys.stdout.flush()
        sys.stderr.flush()
        if result.returncode:
            raise AssertionError(f"Installed Agent context phase {phase} failed after {proof.seen}. Rejected calls: {proof.failures}")
        lines = result.stdout.splitlines()
        if ("org.loom.ai.llm " + llm).encode() not in lines or (
                phase == "measured" and ("org.loom.ai.tool.materials " + materials).encode() not in lines):
            raise AssertionError("The reviewed package digest did not match the installed extension")
    if proof.seen != [CHAT, CHAT, CHAT, TOKENIZE, TOKENIZE, CHAT] or proof.failures:
        raise AssertionError(f"Unexpected Agent context traffic: {proof.seen}, rejected {proof.failures}")
    check_history(root / "measured", [(OLD, "direct", OLD_ANSWER), (LATEST, "direct", LATEST_ANSWER),
                                      (CURRENT, "agent", ANSWER)], proof.material)
    check_history(root / "fallback", [(FALLBACK, "agent", FALLBACK)])


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="loom-agent-context-") as temp, ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        trial = Path(temp)
        (trial / "measured").mkdir()
        (trial / "measured/agent-context-fixture.md").write_bytes(SNAPSHOT.encode())
        server.proof = ProofEndpoint()
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            verify_installed(trial, f"http://127.0.0.1:{server.server_port}{CHAT}", server.proof, sys.argv[1:])
        finally:
            server.shutdown()
            thread.join()
    print("Installed Agent context verified owner approval, prompt parity, historical-pair omission, "
          "budget and receipt rejection, exact scoped calls, and legacy replay fallback.")
