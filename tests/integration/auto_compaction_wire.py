"""Exercise installed direct chat against a scoped 4K loopback tokenizer and model."""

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

from image_attachment_wire import EXPECTED_PIXELS, check_image, source_png


CHAT = "/v1/chat/completions"
TOKENIZE = "/tokenize"
LIMIT, BUDGET = 4096, 3072
SUMMARY_SCHEMA = {"type": "json_schema", "json_schema": {"name": "loom_context_summary", "strict": True,
    "schema": {"type": "object", "additionalProperties": False, "required": ["summary"],
               "properties": {"summary": {"type": "string"}}}}}
REPLIES = dict(first="COMPACT_FIRST_73", second="COMPACT_SECOND_18", below="COMPACT_BELOW_42",
               over="COMPACT_OVER_56", follow="COMPACT_REUSED_94", incremental="COMPACT_INCREMENTAL_65")
OVER_REQUESTS = ["measure-over-raw", "measure-over-floor", "measure-prefix-1", "measure-prefix-2",
                 "summary", "measure-over-summary", "over"]
SEED_REQUESTS = ["first", "second", "measure-below", "below", *OVER_REQUESTS]
IMAGE_NAME = "synthetic-existing-image.png"
IMAGE = base64.b64decode("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+/pLYAAAAASUVORK5CYII=")
MATERIAL_NAME = "synthetic-private-record.txt"
MATERIAL = b"DEMO_MATERIAL_BYTES_MUST_STAY_LOCAL_19"
CURRENT_IMAGE_NAME = "approved-current-swatch.png"
CURRENT_MATERIAL_NAME = "approved-current-note.txt"
CURRENT_MATERIAL = b"SYNTHETIC_APPROVED_CURRENT_MATERIAL_42"


def message(role, content):
    return {"role": role, "content": content}


def over_budget(name):
    return [f"measure-{name}-{part}" for part in ("raw", "floor", "prefix-1", "prefix-2")] + [f"summary-{name}"]


def open_history(root, mode):
    uri = (root / "history" / "history.sqlite3").as_uri() + "?mode=" + mode
    return contextlib.closing(sqlite3.connect(uri, uri=True))


def history_digest(conversation, turns):
    digest = hashlib.sha256()
    for fields in [("loom.context-summary.v1", conversation)] + [(row[0], row[2], row[3]) for row in turns]:
        digest.update((json.dumps(fields, ensure_ascii=False, separators=(",", ":")) + "\n").encode())
    return digest.hexdigest().encode()


def seed_history_image(db, task):
    db.execute("INSERT INTO task_image_snapshots_v1(task,name,content,mime_type,sha256) VALUES(?,?,?,?,?)",
               (task, IMAGE_NAME, IMAGE, "image/png", hashlib.sha256(IMAGE).hexdigest().encode()))


class Fixture:
    def __init__(self, root, upstream):
        self.root = root
        self.upstream = upstream
        self.model = os.environ.get("LOOM_AI_TEST_AUTO_COMPACTION_MODEL", "qwen35-4b") if upstream else "loom-compaction-fixture"
        self.endpoint = ""
        self.expected = []
        self.events = []
        self.errors = []
        self.answers = {}
        self.summary = ""
        self.release_cancel = threading.Event()
        self.prompts = {
            "first": ("Synthetic cabinet record. Keep the identifier RAVEN207 for a later comparison. "
                      + "amber " * 2200 + "End of filler. Reply with exactly " + REPLIES["first"]),
            "second": "Add the shelf label FALCON308. Reply with exactly " + REPLIES["second"],
            "below": "Briefly acknowledge the next record. Reply with exactly " + REPLIES["below"],
            "over": ("Here is more synthetic filler. " + "maple " * 1250
                     + "End of filler. Reply with exactly " + REPLIES["over"]),
            "follow": "This is a new turn after reloading the conversation. Reply with exactly " + REPLIES["follow"],
            "cancel": "This draft must never be submitted. " + "cedar " * 2000 + "End of cancelled fixture.",
            "incremental": ("This is additional material for the same synthetic conversation. " + "maple " * 2000
                            + "End of filler. Reply with exactly " + REPLIES["incremental"]),
        }
        for name, prompt in self.prompts.items():
            (root / (name + ".txt")).write_text(prompt, encoding="utf-8")

    def user(self, name):
        return message("user", self.prompts[name])

    def turns(self, *names):
        return [entry for name in names for entry in (self.user(name), message("assistant", self.answers[name]))]

    def compacted(self):
        assert self.summary
        return message("user", "以下是先前问答的摘要，供本轮参考。\n"
                       + json.dumps({"conversation_summary": self.summary}, ensure_ascii=False, separators=(",", ":")))

    def check_summary_prefix(self, messages, count, incremental=False):
        prior = (["below", "over"] if incremental else ["first", "second"])[:count]
        assert len(messages) == 2 and messages[0]["role"] == "system" and messages[1]["role"] == "user"
        scope = [
            {"question": self.prompts[name], "answer": self.answers[name]} for name in prior]
        if incremental:
            assert "previous summary and the newly covered public conversation turns" in messages[0]["content"]
            scope = {"previous_summary": self.summary, "turns": scope}
        else:
            assert "only the supplied public conversation" in messages[0]["content"]
        assert json.loads(messages[1]["content"]) == scope, "summary received turns outside its audited prefix"

    def check_messages(self, operation, messages):
        if operation == "first":
            assert messages == [self.user("first")]
        elif operation == "second":
            assert messages == self.turns("first") + [self.user("second")]
        elif operation in ("measure-below", "below"):
            assert messages == self.turns("first", "second") + [self.user("below")]
        elif operation == "measure-over-raw":
            assert messages == self.turns("first", "second", "below") + [self.user("over")]
        elif operation == "measure-over-floor":
            assert messages == self.turns("below") + [self.user("over")]
        elif operation.startswith("measure-prefix-") or operation == "summary":
            self.check_summary_prefix(messages, 1 if operation == "measure-prefix-1" else 2)
        elif operation in ("measure-over-summary", "over"):
            assert messages == [self.compacted()] + self.turns("below") + [self.user("over")]
        elif operation in ("measure-follow", "follow"):
            assert messages == [self.compacted()] + self.turns("below", "over") + [self.user("follow")]
        elif operation in ("measure-incremental-summary", "incremental"):
            assert messages == [self.compacted()] + self.turns("follow") + [self.user("incremental")]
        else:
            name = "cancel" if "cancel" in operation else "incremental"
            if operation.endswith("-raw"):
                assert messages == [self.compacted()] + self.turns("below", "over", "follow") + [self.user(name)]
            elif operation.endswith("-floor"):
                assert messages == self.turns("follow") + [self.user(name)]
            else:
                assert operation in (f"measure-{name}-prefix-1", f"measure-{name}-prefix-2", f"summary-{name}")
                self.check_summary_prefix(messages, 1 if operation.endswith("-prefix-1") else 2, incremental=True)

    def admit(self, path, packet):
        assert self.expected, f"unexpected installed traffic to {path}"
        operation = self.expected[0]
        messages = packet["messages"]
        shape = {"model": self.model, "messages": messages}
        self.check_messages(operation, messages)
        if operation.startswith("measure-"):
            shape.update(add_generation_prompt=True, return_token_strs=False)
            assert path == TOKENIZE and shape == packet, f"incorrect tokenizer request for {operation}"
        else:
            shape.update(stream=True, stream_options={"include_usage": True})
            if operation.startswith("summary"):
                shape.update(max_tokens=1024, response_format=SUMMARY_SCHEMA)
            assert path == CHAT and shape == packet, f"incorrect chat request for {operation}"
        self.events.append(self.expected.pop(0))
        return operation

    def tokenize(self, operation, packet, response):
        if response is None:
            count = 24
            for msg in packet["messages"]:
                content = msg["content"]
                count += 6 + (len(content.split()) if isinstance(content, str)
                              else len(content[0]["text"].split()) + 96)
            response = json.dumps({"count": count, "max_model_len": LIMIT}).encode()
        tokens = json.loads(response)
        assert type(tokens["count"]) is int and tokens["max_model_len"] == LIMIT, (operation, tokens.get("max_model_len"))
        if operation.endswith("-raw"):
            assert tokens["count"] > BUDGET, (operation, tokens["count"])
        else:
            assert 0 < tokens["count"] < BUDGET, (operation, tokens["count"])
        return response

    def reply(self, operation, response):
        if response is None:
            if operation.startswith("summary"):
                summary = "Cabinet RAVEN207. Shelf FALCON308."
                if operation == "summary-incremental":
                    summary += " Incorporated the two later records."
                content = json.dumps({"summary": summary})
            else:
                content = REPLIES[operation]
            packet = {"choices": [{"index": 0, "delta": {"content": content}, "finish_reason": "stop"}]}
            response = f"data: {json.dumps(packet)}\n\ndata: [DONE]\n\n".encode()
        content = []
        for line in response.splitlines():
            if line.startswith(b"data:") and line[5:].strip() != b"[DONE]":
                for choice in json.loads(line[5:]).get("choices", []):
                    if part := choice.get("delta", {}).get("content"):
                        content.append(part)
        result = "".join(content)
        if operation.startswith("summary"):
            self.summary = json.loads(result)["summary"].strip()
            assert "RAVEN207" in self.summary and "FALCON308" in self.summary, "summary omitted the synthetic identifiers"
        else:
            assert result.strip() == REPLIES[operation], f"unexpected controlled answer for {operation}"
            self.answers[operation] = result
        return response

    def verify_history(self, *names, covered=2):
        with open_history(self.root, "ro") as db:
            turns = db.execute("""SELECT r.id,t.conversation,t.prompt,r.text,r.status,t.model,t.endpoint,t.provider,t.mode
                FROM runs r JOIN tasks t ON t.id=r.task ORDER BY r.rowid""").fetchall()
            assert len(turns) == len(names), "extra model work became a public run"
            conversation = turns[0][1]
            for row, name in zip(turns, names):
                assert row[1:] == (conversation, self.prompts[name], self.answers[name], "completed", self.model,
                                   self.endpoint, "vllm", "direct"), f"raw history differs for {name}"
            stored = db.execute("SELECT conversation,end_run,text,model,endpoint,digest FROM conversation_summaries").fetchall()
            assert len(stored) == 1 and stored[0][:5] == (
                conversation, turns[covered - 1][0], self.summary, self.model, self.endpoint), "saved summary covered the wrong turns or route"
            assert stored[0][5] == history_digest(conversation, turns[:covered]), (
                "saved summary digest differs from the exact preserved prefix")
            return turns, stored


class AttachedHistoryFixture(Fixture):
    def __init__(self, root):
        super().__init__(root, upstream=None)
        self.prompts["covered"] = "Oversized current draft. " + "cedar " * 3300 + "End of fixture."
        (root / "covered.txt").write_text(self.prompts["covered"], encoding="utf-8")

    def check_messages(self, operation, messages):
        if operation == "below":
            assert messages == [self.user("below")], "current-only consent allowed prior messages"
        elif operation == "measure-covered-raw":
            assert messages == [self.compacted(), self.user("covered")], "fully covered history exposed raw turns"
        else:
            super().check_messages(operation, messages)

    def admit(self, path, packet):
        wire = json.dumps(packet)
        for attachment in (IMAGE_NAME, MATERIAL_NAME, MATERIAL.decode(), base64.b64encode(IMAGE).decode(), "data:image/"):
            assert attachment not in wire, "an attachment entered the compaction wire"
        return super().admit(path, packet)

    def seed_attachments(self):
        # Keep the package-generated tasks and Run identities. Supply synthetic snapshots to their existing history rows.
        with open_history(self.root, "rw") as db:
            db.execute("PRAGMA foreign_keys = ON")
            tasks = db.execute("SELECT task FROM runs ORDER BY rowid").fetchall()
            assert len(tasks) == 2 and tasks[0] != tasks[1]
            seed_history_image(db, tasks[0][0])
            db.execute("""INSERT INTO materials(task,id,name,content,sha256,allow_send,approved_endpoint)
                       VALUES(?,?,?,?,?,1,?)""",
                       (tasks[1][0], "fixture-text-material", MATERIAL_NAME, MATERIAL,
                        hashlib.sha256(MATERIAL).hexdigest().encode(), self.endpoint))
            db.commit()

    def verify_attachments(self):
        with open_history(self.root, "ro") as db:
            assert db.execute("""SELECT t.prompt,i.name,i.content,i.mime_type,i.sha256
                         FROM task_image_snapshots_v1 i JOIN tasks t ON t.id=i.task""").fetchall() == [
                             (self.prompts["first"], IMAGE_NAME, IMAGE, "image/png",
                              hashlib.sha256(IMAGE).hexdigest().encode())]
            assert db.execute("""SELECT t.prompt,m.name,m.content,m.sha256,m.allow_send,m.approved_endpoint
                         FROM materials m JOIN tasks t ON t.id=m.task""").fetchall() == [
                             (self.prompts["second"], MATERIAL_NAME, MATERIAL,
                              hashlib.sha256(MATERIAL).hexdigest().encode(), 1, self.endpoint)]

    def fully_cover(self, turns):
        conversation = turns[0][1]
        self.summary = "Cabinet RAVEN207. Shelf FALCON308. Later records acknowledged."
        with open_history(self.root, "rw") as db:
            updated = db.execute("UPDATE conversation_summaries SET end_run=?,text=?,digest=? WHERE conversation=?",
                                 (turns[-1][0], self.summary, history_digest(conversation, turns), conversation))
            assert updated.rowcount == 1
            db.commit()


class CurrentAttachmentFixture(Fixture):
    def __init__(self, root, image):
        super().__init__(root, upstream=None)
        self.image = image
        self.attachment = root / (CURRENT_IMAGE_NAME if image else CURRENT_MATERIAL_NAME)
        self.original = source_png(EXPECTED_PIXELS) if image else CURRENT_MATERIAL
        self.replacement = source_png(list(reversed(EXPECTED_PIXELS))) if image else b"REPLACED_AFTER_FIRST_TOKENIZE"
        self.normalized = {}
        self.attachment.write_bytes(self.original)

    def seed_prior_image(self):
        with open_history(self.root, "rw") as db:
            db.execute("PRAGMA foreign_keys = ON")
            tasks = db.execute("SELECT task FROM runs ORDER BY rowid").fetchall()
            assert len(tasks) == 3
            seed_history_image(db, tasks[0][0])
            db.commit()

    def check_messages(self, operation, messages):
        if operation == "measure-current-unsupported":
            name = "cancel"
        elif operation in ("measure-current-only", "follow"):
            name = "follow"
        elif operation in ("measure-over-raw", "measure-over-floor", "measure-over-summary", "over"):
            name = "over"
        else:
            return super().check_messages(operation, messages)
        prompt = self.prompts[name]
        if self.image:
            url = messages[-1]["content"][1]["image_url"]["url"]
            prefix = "data:image/png;base64,"
            assert url.startswith(prefix)
            encoded = base64.b64decode(url[len(prefix):], validate=True)
            assert self.normalized.setdefault(name, encoded) == encoded, "current PNG changed after preflight"
            check_image(encoded)
            content = [{"type": "text", "text": prompt}, {"type": "image_url", "image_url": {"url": url}}]
        else:
            content = f"{prompt}\n\n[{CURRENT_MATERIAL_NAME}]\n{CURRENT_MATERIAL.decode()}"
        assert messages[-1] == message("user", content), "the final user message differs from the approved attachment"
        if name in ("cancel", "follow"):
            assert len(messages) == 1, "current-only consent allowed earlier messages"
        else:
            super().check_messages(operation, messages[:-1] + [self.user(name)])

    def admit(self, path, packet):
        operation = super().admit(path, packet)
        if operation == "measure-over-raw":
            self.attachment.write_bytes(self.replacement)
        return operation

    def verify_snapshots(self, *names):
        images = [(self.prompts["first"], IMAGE_NAME, IMAGE)]
        materials = []
        if self.image:
            images += [(self.prompts[name], CURRENT_IMAGE_NAME, self.normalized[name]) for name in names]
        else:
            materials += [(self.prompts[name], CURRENT_MATERIAL_NAME, CURRENT_MATERIAL) for name in names]
        with open_history(self.root, "ro") as db:
            assert db.execute("""SELECT t.prompt,i.name,i.content,i.mime_type,i.sha256
                             FROM task_image_snapshots_v1 i JOIN tasks t ON t.id=i.task ORDER BY t.rowid""").fetchall() == [
                (prompt, name, body, "image/png", hashlib.sha256(body).hexdigest().encode()) for prompt, name, body in images]
            assert db.execute("""SELECT t.prompt,m.name,m.content,m.sha256,m.allow_send,m.approved_endpoint
                             FROM materials m JOIN tasks t ON t.id=m.task ORDER BY t.rowid""").fetchall() == [
                (prompt, name, body, hashlib.sha256(body).hexdigest().encode(), 1, self.endpoint) for prompt, name, body in materials]


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        self.server.fixture.errors.append(f"unexpected GET {self.path}")
        self.send_error(400)

    def do_POST(self):
        fixture = self.server.fixture
        operation = fixture.expected[0] if fixture.expected else "unexpected request"
        try:
            payload = self.rfile.read(int(self.headers["Content-Length"]))
            packet = json.loads(payload)
            operation = fixture.admit(self.path, packet)
            if operation == "measure-current-unsupported":
                self.send_error(404)
                return
            if operation == "summary-cancel":
                (fixture.root / "held-auto-summary").touch()
                fixture.release_cancel.wait(40)
                return
            upstream = self.forward(fixture.upstream, payload) if fixture.upstream else None
            tokenize = self.path == TOKENIZE
            response = fixture.tokenize(operation, packet, upstream) if tokenize else fixture.reply(operation, upstream)
        except (AssertionError, KeyError, TypeError, ValueError, OSError) as error:
            fixture.errors.append(f"{operation} at {self.path}: {error}")
            self.send_error(400)
            return
        self.send_response(200)
        self.send_header("Content-Type", "application/json" if tokenize else "text/event-stream")
        self.send_header("Content-Length", str(len(response)))
        self.end_headers()
        self.wfile.write(response)

    def forward(self, endpoint, payload):
        client = http.client.HTTPConnection(endpoint.hostname, endpoint.port, timeout=55)
        try:
            client.request("POST", self.path, payload, {"Content-Type": "application/json"})
            response = client.getresponse()
            assert response.status == 200, f"local upstream returned HTTP {response.status}"
            return response.read()
        finally:
            client.close()


@contextlib.contextmanager
def installed_phases(fixture, args, **variant):
    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        server.fixture = fixture
        fixture.endpoint = f"http://127.0.0.1:{server.server_port}{CHAT}"
        worker = threading.Thread(target=server.serve_forever, daemon=True)
        worker.start()
        env = dict(os.environ, LOOM_AI_AUTO_COMPACTION_TRIAL=str(fixture.root), LOOM_AI_VLLM_ENDPOINT=fixture.endpoint,
                   LOOM_AI_VLLM_MODEL=fixture.model)
        env.pop("LOOM_AI_AUTHORIZED_HISTORY_TRIAL", None)
        env.pop("LOOM_AI_CURRENT_ATTACHMENT_TRIAL", None)
        env.update(variant)

        def phase(name, expected):
            fixture.expected = list(expected)
            start = len(fixture.events)
            process = subprocess.run([*args, "auto-compaction-" + name], env=env, check=False, timeout=220)
            assert process.returncode == 0 and not fixture.errors and fixture.events[start:] == expected, (
                name, fixture.events[start:], fixture.expected, fixture.errors)

        try:
            yield phase
        finally:
            fixture.release_cancel.set()
            server.shutdown()
            worker.join()


def run(root, args, upstream):
    fixture = Fixture(root, upstream)
    with installed_phases(fixture, args) as phase:
        phase("seed", SEED_REQUESTS)
        original = ("first", "second", "below", "over")
        before = fixture.verify_history(*original)
        phase("reopen", [])
        assert fixture.verify_history(*original) == before, "cold reopen modified the summary or history"
        phase("reuse", ["measure-follow", "follow"])
        turns, stored = fixture.verify_history(*original, "follow")
        assert (turns[:-1], stored) == before, "resuming with the summary modified existing history"
        if not upstream:
            phase("cancel", over_budget("cancel"))
            fixture.release_cancel.set()
            assert fixture.verify_history(*original, "follow") == (turns, stored), (
                "cancelling an in-flight summary changed durable history")
        phase("incremental", over_budget("incremental") + ["measure-incremental-summary", "incremental"])
        expanded, replacement = fixture.verify_history(*original, "follow", "incremental", covered=4)
        assert expanded[:-1] == turns and replacement != stored, "incremental compaction rewrote prior turns or kept the old summary"


def run_attached_history(root, args):
    fixture = AttachedHistoryFixture(root)
    with installed_phases(fixture, args, LOOM_AI_AUTHORIZED_HISTORY_TRIAL="1") as phase:
        phase("seed", ["first", "second"])
        fixture.seed_attachments()
        phase("reuse", ["below", *OVER_REQUESTS])
        original = ("first", "second", "below", "over")
        before = fixture.verify_history(*original)
        phase("reopen", [])
        assert fixture.verify_history(*original) == before, "cold reopen changed the authorized summary or raw history"
        fixture.verify_attachments()
        fixture.fully_cover(before[0])
        covered = fixture.verify_history(*original, covered=len(original))
        phase("incremental", ["measure-covered-raw"])
        assert fixture.verify_history(*original, covered=len(original)) == covered, (
            "over-budget fully covered history changed the saved summary or admitted the draft")
        fixture.verify_attachments()


def run_current_attachment(root, args, image):
    fixture = CurrentAttachmentFixture(root, image)
    with installed_phases(fixture, args, LOOM_AI_CURRENT_ATTACHMENT_TRIAL="image" if image else "material") as phase:
        phase("seed", ["first", "second", "below"])
        fixture.seed_prior_image()
        phase("reuse", OVER_REQUESTS)
        original = ("first", "second", "below", "over")
        before = fixture.verify_history(*original)
        fixture.verify_snapshots("over")
        assert fixture.attachment.read_bytes() == fixture.replacement, "compaction did not exercise source replacement"
        fixture.attachment.write_bytes(fixture.original)
        phase("incremental", ["measure-current-unsupported", "measure-current-only", "follow"])
        turns, stored = fixture.verify_history(*original, "follow")
        assert (turns[:-1], stored) == before, "declining earlier history changed the saved summary"
        fixture.verify_snapshots("over", "follow")


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("Installed compaction acceptance needs Python assertions enabled")
    upstream = None
    if endpoint := os.environ.get("LOOM_AI_TEST_AUTO_COMPACTION_ENDPOINT"):
        upstream = urlsplit(endpoint)
        assert (upstream.scheme == "http" and upstream.hostname in ("127.0.0.1", "localhost", "::1")
                and not upstream.username and not upstream.password and upstream.path == CHAT
                and not upstream.query and not upstream.fragment), "optional real fixture must use a local HTTP chat endpoint"
    with tempfile.TemporaryDirectory(prefix="loom-compaction-wire-") as temp:
        run(Path(temp), sys.argv[1:], upstream)
    print("Installed automatic compaction measured the 4K budget, retained raw turns, and advanced the exact incremental prefix after a silent reopen.")
    if not upstream:
        with tempfile.TemporaryDirectory(prefix="loom-attached-compaction-wire-") as temp:
            run_attached_history(Path(temp), sys.argv[1:])
        print("Offline acceptance also preserved the draft and prior snapshot on cancel.")
        print("Attached history required consent, kept all source bytes local and used one summary-only budget check when fully covered.")
        for image in (False, True):
            with tempfile.TemporaryDirectory(prefix="loom-current-attachment-wire-") as temp:
                run_current_attachment(Path(temp), sys.argv[1:], image)
        print("Current text and PNG preflight used frozen snapshots, kept them out of summaries and preserved drafts when tokenization failed.")
