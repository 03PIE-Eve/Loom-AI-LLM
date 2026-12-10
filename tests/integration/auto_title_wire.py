"""Verify that installed automatic titles see only the bounded first question."""
import contextlib
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import threading
import time
from urllib.parse import urlsplit

from local_wire_audit import AuditHandler, audit_model_calls


MODEL = "local-title-fixture"
PREFIX = "TITLE_FIRST_PROMPT "
BOUNDED = PREFIX + "\u9898" * (1023 - len(PREFIX))
FIRST_PROMPT = BOUNDED + "\U0001f680 beyond the title boundary"
MATERIAL = "SYNTHETIC_ATTACHMENT_EXCLUDED_FROM_TITLE"
MATERIAL_FILE = "approved-title-note.txt"
GENERATED = "Focused synthetic thread"
MANUAL = "Manually chosen title"
LIVE_PROMPT = "Which planet is called the Red Planet? Reply with its name only."


def chat_payload(model, messages):
    return {"model": model, "messages": messages, "stream": True, "stream_options": {"include_usage": True}}


def chat_question(prompt):
    return [{"role": "user", "content": prompt}]


def title_request(packet, model, prompt):
    messages = packet.get("messages")
    if not isinstance(messages, list) or len(messages) != 2:
        return False
    system = messages[0]
    if not isinstance(system, dict) or set(system) != {"role", "content"} or system["role"] != "system":
        return False
    instruction = system["content"]
    if not isinstance(instruction, str) or not instruction or MATERIAL in instruction or prompt in instruction:
        return False
    response_format = packet.get("response_format", {})
    wrapped = response_format.get("json_schema", {})
    schema = wrapped.get("schema", {})
    properties = schema.get("properties", {})
    return (
        set(response_format) == {"type", "json_schema"}
        and response_format["type"] == "json_schema"
        and wrapped.get("name") == "loom_conversation_title" and wrapped.get("strict") is True
        and schema.get("type") == "object" and schema.get("additionalProperties") is False
        and schema.get("required") == ["title"] and set(properties) == {"title"}
        and properties["title"].get("type") == "string"
        and messages[1:] == chat_question(prompt)
        and packet == {
            **chat_payload(model, messages), "response_format": response_format, "max_tokens": 128,
            "temperature": 0, "chat_template_kwargs": {"enable_thinking": False},
        }
    )


def write_json(root, name, value):
    (root / name).write_text(json.dumps(value), encoding="utf-8")


def run_host(args, root, endpoint, model, phase, timeout):
    env = dict(os.environ, LOOM_AI_AUTO_TITLE_TRIAL=str(root), LOOM_AI_VLLM_ENDPOINT=endpoint,
               LOOM_AI_VLLM_MODEL=model)
    subprocess.run([*args, phase], env=env, check=True, timeout=timeout)


def audited_sequence(expected):
    accepted = 0
    lock = threading.Lock()

    def classify(packet):
        nonlocal accepted
        with lock:
            if accepted >= len(expected):
                return None
            event, accepts = expected[accepted]
            if not accepts(packet):
                return None
            accepted += 1
            return event

    return classify


def history(root):
    uri = (root / "history/history.sqlite3").as_uri() + "?mode=ro"
    with contextlib.closing(sqlite3.connect(uri, uri=True)) as db:
        return db.execute("""
            SELECT tasks.prompt, runs.status, runs.text, conversations.title, conversations.id
            FROM runs JOIN tasks ON tasks.id=runs.task
            JOIN conversations ON conversations.id=runs.conversation ORDER BY runs.rowid
        """).fetchall()


def fixture_case(name, prompt, display_title=None):
    return {"prompt": prompt, "answer": "TITLE_FIXTURE_REPLY_" + name.upper(),
            "expectedTitle": prompt if display_title is None else display_title}


def run_offline(args, root):
    fixture = {
        "default": fixture_case("default", "Default title option is off"),
        "enabled": fixture_case("enabled", FIRST_PROMPT, GENERATED),
        "followup": fixture_case("followup", "Follow-up request only", GENERATED),
        "invalid": fixture_case("invalid", "Invalid title leaves this fallback"),
        "race": fixture_case("race", "A title request races with a manual edit", MANUAL),
        "canceled": fixture_case("canceled", "Canceled first reply retains this fallback"),
        "disabled": fixture_case("disabled", "Title option was explicitly turned off"),
        "materialFile": MATERIAL_FILE,
    }
    write_json(root, "title-fixture.json", fixture)
    (root / MATERIAL_FILE).write_text(MATERIAL, encoding="utf-8")
    expected_titles = [case["expectedTitle"] for name, case in fixture.items()
                       if name not in {"materialFile", "followup"}]
    write_json(root, "expected-titles.json", expected_titles)

    steps = []
    responses = {}
    titles = {"enabled": GENERATED, "invalid": 4, "race": "Late model title"}
    for name, case in fixture.items():
        if name == "materialFile":
            continue
        prompt = case["prompt"] + (f"\n\n[{MATERIAL_FILE}]\n{MATERIAL}" if name == "enabled" else "")
        packet = chat_payload(MODEL, chat_question(prompt))
        event = name + "-chat"
        steps.append((event, lambda submitted, packet=packet: submitted == packet))
        responses[event] = case["answer"]
        if name in titles:
            title = BOUNDED if name == "enabled" else case["prompt"]
            event = name + "-title"
            steps.append((event, lambda submitted, title=title: title_request(submitted, MODEL, title)))
            responses[event] = json.dumps({"title": titles[name]})

    class FixtureResponses(AuditHandler):
        def forward(self, event, _payload):
            if event in {"race-title", "canceled-chat"}:
                (root / (event + "-held")).touch()
                deadline = time.monotonic() + 12
                while not (root / (event + "-release")).exists():
                    if time.monotonic() >= deadline:
                        self.send_error(500, "The installed test never released the held response")
                        return
                    time.sleep(0.02)

            choice = {"index": 0, "delta": {"content": responses[event]}, "finish_reason": "stop"}
            data = f"data: {json.dumps({'choices': [choice]})}\n\ndata: [DONE]\n\n".encode()
            try:
                self.send_response(200)
                self.send_header("Content-Type", "text/event-stream")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)
            except (BrokenPipeError, ConnectionResetError):
                if event not in {"race-title", "canceled-chat"}:
                    raise
            finally:
                (root / (event + "-finished")).touch()

    expected_calls = [event for event, _accepts in steps]
    with audit_model_calls(audited_sequence(steps), FixtureResponses, upstream=False) as (endpoint, events):
        try:
            run_host(args, root, endpoint, MODEL, "auto-title-seed", 36)
            run_host(args, root, endpoint, MODEL, "auto-title-reopen", 36)
        except subprocess.CalledProcessError as error:
            raise AssertionError(f"Installed title test failed after audited calls {events}") from error
        assert events == expected_calls, f"Unexpected automatic title traffic: {events}"

    rows = history(root)
    expected_rows = [
        (case["prompt"], "cancelled" if name == "canceled" else "completed",
         "\u5df2\u505c\u6b62" if name == "canceled" else case["answer"], case["expectedTitle"])
        for name, case in fixture.items() if name != "materialFile"
    ]
    assert [stored[:4] for stored in rows] == expected_rows, "Title generation changed the ordinary turn records"
    assert rows[1][4] == rows[2][4] and len({row[4] for row in rows}) == len(expected_titles)


def run_live(args, root, upstream):
    route = urlsplit(upstream)
    assert route.path == "/v1/chat/completions" and not route.query and not route.fragment, (
        "LOOM_AI_TEST_TITLE_ENDPOINT requires a complete loopback /v1/chat/completions URL")
    model = os.environ.get("LOOM_AI_TEST_TITLE_MODEL", "qwen35-4b")
    write_json(root, "title-fixture.json", {"prompt": LIVE_PROMPT})
    steps = [("live-chat", lambda packet: packet == chat_payload(model, chat_question(LIVE_PROMPT))),
             ("live-title", lambda packet: title_request(packet, model, LIVE_PROMPT))]
    output = []

    class LiveResponses(AuditHandler):
        def response_lines(self, event, response):
            for line in super().response_lines(event, response):
                if event == "live-title" and line.startswith(b"data:") and line.strip() != b"data: [DONE]":
                    choices = json.loads(line[5:]).get("choices") or []
                    if choices:
                        output.append(choices[0].get("delta", {}).get("content") or "")
                yield line

    with audit_model_calls(audited_sequence(steps), LiveResponses, endpoint_url=upstream) as (endpoint, events):
        try:
            run_host(args, root, endpoint, model, "auto-title-live", 105)
        except subprocess.CalledProcessError as error:
            raise AssertionError(f"Installed live title test failed after audited calls {events}") from error
        generated = json.loads("".join(output))["title"]
        title = " ".join(generated.split())
        assert title and title != LIVE_PROMPT and len(title.encode("utf-16-le")) // 2 <= 64
        rows = history(root)
        assert len(rows) == 1 and rows[0][0:2] == (LIVE_PROMPT, "completed") and "mars" in rows[0][2].lower()
        assert rows[0][3] == title, "stored title differed from the real model's authorized result"
        write_json(root, "expected-titles.json", [title])
        run_host(args, root, endpoint, model, "auto-title-reopen", 36)
        assert events == ["live-chat", "live-title"], f"Unexpected real automatic title traffic: {events}"
    print("Real loopback vLLM produced one bounded first-question title and the installed package reopened it.")


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("Installed title acceptance needs Python assertions enabled")
    with tempfile.TemporaryDirectory(prefix="loom-title-") as temp:
        root = Path(temp)
        offline = root / (root.name + "-offline")
        offline.mkdir()
        run_offline(sys.argv[1:], offline)
        print("Default off, bounded first question without the approved attachment, no follow-up title, "
              "invalid-output fallback, manual rename wins, canceled first answer, explicit opt-out and cold reopen.")
        endpoint = os.environ.get("LOOM_AI_TEST_TITLE_ENDPOINT")
        if endpoint:
            live = root / (root.name + "-live")
            live.mkdir()
            run_live(sys.argv[1:], live, endpoint)
