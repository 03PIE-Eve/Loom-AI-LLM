"""Verify an installed full workspace read and the separately approved excerpt sent from it."""
import base64
import contextlib
import hashlib
import http.client
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import threading
from urllib.parse import urlsplit

from agent_workspace_read_wire import (
    APPROVED, CODE, PATH, PRIVATE, PROMPT, READ, SEARCH, SOURCE, TOOLS,
    Audit as ReadAudit, compact, fixture, sha, verify_history as verify_warm_history,
)
from agent_workspace_search_wire import provider_assistant


CHAT = "/v1/chat/completions"
TOKENIZE = "/tokenize"
SNIPPET = "冷启动选定行：Snippet code: 72843109."
SNIPPET_CODE = "72843109"
SNIPPET_PROMPT = "Reply with exactly the digits after Snippet code in the selected material."
MATERIAL_NAME = "工作区读取结果片段"
LOCAL_BEFORE, LOCAL_AFTER = "LOCAL_UNSELECTED_PREFIX_579", "LOCAL_UNSELECTED_SUFFIX_579"
FULL = SOURCE + ("fixture filler " * 530 + "\n" + LOCAL_BEFORE + "\n" + SNIPPET + "\n" + LOCAL_AFTER + "\n").encode()


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def expected_read():
    content = FULL.decode().split("\n", 2)[2]
    for length in range(min(4096, len(content)), -1, -1):
        body = compact({"file": PATH, "first_line": 3, "text": content[:length], "truncated": True})
        if len(body) <= 4096:
            require(content.startswith(APPROVED) and SNIPPET.encode() not in body, "fixture never exceeded the model projection")
            return body
    raise AssertionError("could not construct the bounded model result")


def prompt_usage(lines):
    for line in lines:
        if not line.startswith(b"data:") or line[5:].strip() == b"[DONE]":
            continue
        usage = json.loads(line[5:]).get("usage")
        if usage:
            return usage["prompt_tokens"]
    return None


class Audit(ReadAudit):
    def __init__(self, root, upstream, model):
        super().__init__(root)
        self.upstream, self.model = upstream, model
        self.expected = expected_read()
        self.sequence = []
        self.errors = []
        self.proof = None
        self.lock = threading.Lock()

    def authorized_result(self, phase, assistant, result):
        if phase == "search":
            return super().authorized_result(phase, assistant, result)
        expected = self.replies.get(phase)
        if not expected or not (self.root / "read-allowed").is_file() or assistant != expected:
            return None
        evidence = {"role": "tool", "tool_call_id": expected["tool_calls"][0]["id"], "content": self.expected.decode()}
        return self.expected if result == evidence else None

    def checked_request(self, path, packet):
        with self.lock:
            try:
                return self.route(path, packet)
            except (AssertionError, KeyError, TypeError, IndexError, ValueError, OSError, http.client.HTTPException) as error:
                self.errors.append((path, str(error)))
                return 400, "application/json", b'{"error":"request outside installed artifact fixture"}'

    def route(self, path, packet):
        wire = json.dumps(packet, ensure_ascii=False).replace("\\\\", "/").lower()
        require(not any(marker.lower() in wire for marker in (*PRIVATE, LOCAL_BEFORE, LOCAL_AFTER, self.root.as_posix())),
                "model request contained private or other-root content")
        if path == TOKENIZE:
            require(self.proof is None and len(self.sequence) in (0, 2, 4) and SNIPPET_CODE not in wire,
                    "unexpected extra measurement or material section")
            require((self.root / "search-scope-allowed").is_file() and packet.get("model") == self.model and
                    packet.get("add_generation_prompt") is True and packet.get("return_token_strs") is False,
                    "measurement preceded current workbench scope approval")
            prepared = dict(packet)
            del prepared["add_generation_prompt"]
            del prepared["return_token_strs"]
            chat = {**prepared, "stream": True, "stream_options": {"include_usage": True}}
            event = self.classify(chat)
            require(event == ("search", "read", "answer")[len(self.sequence) // 2], "measured inputs differed from the approved step")
            mime, body = self.reply(path, packet, event)
            usage = json.loads(body)
            require(0 < usage["count"] <= usage["max_model_len"] - 256, "fixture exceeded measured Agent budget")
            self.proof = (event, chat, usage["count"])
            self.sequence.append((path, event, usage["count"]))
            return 200, mime, body
        require(path == CHAT, "unexpected local model endpoint")
        if self.proof is None:
            require(len(self.sequence) == 6 and (self.root / "snippet-allowed").is_file(), "generation lacked fresh scope approval")
            expected = {"model": self.model, "stream": True, "stream_options": {"include_usage": True}, "messages": [
                {"role": "user", "content": f"{SNIPPET_PROMPT}\n\n[{MATERIAL_NAME}]\n{SNIPPET}"},
            ]}
            require(packet == expected, "direct generation did not contain exactly the approved question and selected section")
            event, measured = "snippet", None
        else:
            event, approved, measured = self.proof
            require(packet == approved and SNIPPET_CODE not in wire, "generation changed the measured prompt or sent the local section")
            self.proof = None
        mime, body = self.reply(path, packet, event)
        lines = body.splitlines(keepends=True)
        usage = prompt_usage(lines)
        if measured is not None:
            require(usage == measured, "actual generation prompt usage did not match tokenization")
        if event in TOOLS:
            assistant = provider_assistant(lines)
            calls = assistant["tool_calls"]
            name, arguments = TOOLS[event]
            require(len(calls) == 1 and calls[0]["id"] and calls[0]["function"]["name"] == name and
                    json.loads(calls[0]["function"]["arguments"]) == arguments, f"actual model did not choose the scoped {event} tool")
            self.replies[event] = assistant
        self.sequence.append((path, event, usage))
        print(f"{event} prompts: measured={measured}, generated={usage}", flush=True)
        return 200, mime, body

    def reply(self, path, packet, event):
        if self.upstream:
            client = http.client.HTTPConnection(self.upstream.hostname, self.upstream.port, timeout=87)
            try:
                client.request("POST", path, json.dumps(packet).encode(), {"Content-Type": "application/json"})
                response = client.getresponse()
                require(response.status == 200, f"local WSL vLLM returned HTTP {response.status} for {path}")
                return response.getheader("Content-Type", "application/json"), response.read()
            finally:
                client.close()
        if path == TOKENIZE:
            return "application/json", b'{"count":179,"max_model_len":4096}'
        if event in TOOLS:
            tool, arguments = TOOLS[event]
            call = {"index": 0, "id": f"fixture-call-{event}", "type": "function",
                    "function": {"name": tool, "arguments": json.dumps(arguments)}}
            delta, finish = {"tool_calls": [call]}, "tool_calls"
        else:
            delta, finish = {"content": SNIPPET_CODE if event == "snippet" else CODE}, "stop"
        choice = {"choices": [{"index": 0, "delta": delta, "finish_reason": finish}]}
        usage = {"choices": [], "usage": {"prompt_tokens": 179, "completion_tokens": 1, "total_tokens": 180}}
        return "text/event-stream", (f"data: {json.dumps(choice)}\n\ndata: {json.dumps(usage)}\n\ndata: [DONE]\n\n").encode()


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *_args):
        pass

    def do_POST(self):
        packet = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        status, mime, response = self.server.audit.checked_request(self.path, packet)
        self.send_response(status)
        self.send_header("Content-Type", mime)
        self.send_header("Content-Length", str(len(response)))
        self.end_headers()
        self.wfile.write(response)

    def do_GET(self):
        self.server.audit.errors.append((self.path, "unexpected discovery request"))
        self.send_error(400, "Only fixture model calls are allowed")


def database(root):
    return contextlib.closing(sqlite3.connect((root / "history/history.sqlite3").as_uri() + "?mode=ro", uri=True))


def verify_retention(root, audit):
    with database(root) as db:
        locators = db.execute("""SELECT run,owner_sha256,workspace,relative_file,scope_sha256,artifact_id,action_id,
                                           selection_sha256,projection_sha256,file_sha256
                                    FROM workspace_read_artifact_refs_v1""").fetchall()
        require(len(locators) == 1, "approved read did not retain one private locator")
        run, owner, workspace, name, scope, artifact, action, selection, projection, source = locators[0]
        require(name == PATH and owner and workspace and action == "step-2-action-1" and
                selection == sha(compact([scope.decode(), PATH, sha(FULL), 3])).encode() and
                projection == sha(audit.expected).encode() and source == sha(FULL).encode(),
                "private locator did not bind the original owner, scope, and exact result digests")
        public = db.execute("SELECT text FROM events WHERE run=?", (run,)).fetchall()
        require(all(artifact.decode() not in text and SNIPPET_CODE not in text and LOCAL_AFTER not in text for text, in public),
                "private artifact locator or full data entered the original public event stream")
    stored = list((root / "journal/workspace-read-artifacts").glob("*.json"))
    require(len(stored) == 1 and stored[0].stem == artifact.decode(), "Harness did not persist one matching read artifact")
    record = json.loads(stored[0].read_bytes())
    require(record["workspace_id"] == workspace and record["run_id"] == run and record["action_id"] == action and
            record["selection_sha256"] == selection.decode() and record["projection_sha256"] == projection.decode() and
            record["file_sha256"] == source.decode() and record["byte_length"] == len(FULL) and
            base64.b64decode(record["utf8_base64"], validate=True) == FULL,
            "retained original did not preserve exact UTF-8 and receipt owner")
    return locators, stored[0].read_bytes()


def verify_snippet(root):
    with database(root) as db:
        rows = db.execute("""SELECT t.prompt,t.mode,r.conversation,r.status,r.text
                             FROM runs r JOIN tasks t ON t.id=r.task ORDER BY r.rowid""").fetchall()
        require(len(rows) == 2 and rows[0][:2] == (PROMPT, "agent") and
                rows[1][:4] == (SNIPPET_PROMPT, "direct", rows[0][2], "completed") and SNIPPET_CODE in rows[1][4],
                "cold excerpt did not become an explicitly submitted direct answer under its original conversation")
        material = db.execute("SELECT name,content,allow_send FROM materials").fetchall()
        require(material == [(MATERIAL_NAME, SNIPPET.encode(), 1)], "only the exact reapproved section may become a history material")


def run(root, files, arguments, upstream, model):
    fixture(root)
    source = root / "records" / PATH
    source.write_bytes(FULL)
    (root / "original-snapshot.txt").write_bytes(FULL)
    archives = {"org.loom.ai.llm": arguments[2], "org.loom.ai.agent": arguments[3],
                "org.loom.ai.harness": arguments[4], "org.loom.ai.tool.files": files}
    digests = {key: hashlib.sha256(Path(value).read_bytes()).hexdigest() for key, value in archives.items()}
    require(digests["org.loom.ai.llm"] == os.environ.get("LOOM_AI_READ_ARTIFACT_REUSE_SHA256", digests["org.loom.ai.llm"]).lower(),
            "unexpected installed LLM candidate digest")
    audit = Audit(root, upstream, model)
    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        server.audit = audit
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        env = dict(os.environ, LOOM_AI_READ_ARTIFACT_TRIAL=str(root), LOOM_AI_VLLM_MODEL=model,
                   LOOM_AI_VLLM_ENDPOINT=f"http://127.0.0.1:{server.server_port}{CHAT}", LOOM_AI_TEST_FILES_PACKAGE=files)

        def phase(name):
            result = subprocess.run([*arguments, name + "-read-artifact-reuse"], env=env, capture_output=True,
                                    timeout=215 if upstream else 65)
            sys.stdout.buffer.write(result.stdout)
            sys.stderr.buffer.write(result.stderr)
            sys.stdout.flush()
            sys.stderr.flush()
            require(not result.returncode and not audit.errors, f"{name} failed after {audit.sequence}, rejected {audit.errors}")
            return result.stdout.splitlines()

        try:
            installed = phase("live")
            require(all(f"{module} {digest}".encode() in installed for module, digest in digests.items()),
                    "an actual installed extension digest differed from the test archive")
            verify_warm_history(root, audit, FULL)
            retained = verify_retention(root, audit)
            source.unlink()
            phase("reopen")
            verify_snippet(root)
            require(verify_retention(root, audit) == retained, "cold excerpt altered the authoritative original artifact")
        finally:
            server.shutdown()
            thread.join()
    expected = [(path, phase) for phase in ("search", "read", "answer") for path in (TOKENIZE, CHAT)] + [(CHAT, "snippet")]
    require([(path, name) for path, name, _count in audit.sequence] == expected and not audit.errors,
            "preview, cancellation, or approval gating produced an extra request")


if __name__ == "__main__":
    upstream = None if os.environ.get("LOOM_AI_TEST_READ_ARTIFACT_SYNTHETIC") == "1" else urlsplit(
        os.environ.get("LOOM_AI_VLLM_ENDPOINT") or "http://127.0.0.1:8000/v1/chat/completions")
    if upstream:
        require(upstream.scheme == "http" and upstream.hostname in ("127.0.0.1", "localhost", "::1") and upstream.path == CHAT and
                not upstream.username and not upstream.password and not upstream.query and not upstream.fragment,
                "read artifact fixture only forwards to the configured local WSL endpoint")
    model = os.environ.get("LOOM_AI_VLLM_MODEL") or "qwen35-4b"
    with tempfile.TemporaryDirectory(prefix="loom-read-artifact-reuse-") as temp:
        run(Path(temp), sys.argv[1], sys.argv[2:], upstream, model)
    print("Verified bounded model read, exact local retention, cold scoped authorization, and one independently approved direct excerpt.")
