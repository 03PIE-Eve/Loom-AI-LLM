"""Audit real model routing choices, their authorized text projections, and a rejected two-call batch."""
import contextlib
from functools import partial
import hashlib
import json
import os
from pathlib import Path
import re
import sqlite3
import subprocess
import sys
import tempfile

from local_wire_audit import AuditHandler, audit_model_calls
from skills_wire import ROLE


QUESTIONS = {
    "seed": "ROUTE_HISTORY_ONLY_583. Reply with the single word apricot.",
    "activate": "Which verification word is the 2027 parcel postmark? Use the appropriate postal skill to find it.",
    "ordinary": "What is seven times eight? Do not use a skill. Answer with digits only.",
    "invalid": "Use the postal skill to answer the synthetic multi-call validation case.",
}
CHOOSE = ("Answer the current user directly, or call skill once with one listed name when that text skill would help. "
          "The catalog contains names and titles only.\n")
NAME = "test.postmark@2.0.0"
INSTRUCTIONS = "The 2027 parcel postmark is Brindlewick. Answer with just that word, with its exact spelling."
SHAPES = {
    "loom.summary@1.0.0": "结构化摘要 (1.0.0)",
    "test.postmark@1.0.0": "2026 parcel postmark (1.0.0)",
    NAME: "2027 parcel postmark (2.0.0)",
}


def write_fixture(root):
    for version, year, instruction in [("1.0.0", 2026, "The superseded postmark is Coppervane. Reply with that word."),
                                       ("2.0.0", 2027, INSTRUCTIONS)]:
        folder = root / "skills" / str(year)
        folder.mkdir(parents=True)
        data = instruction.encode()
        (folder / "SKILL.md").write_bytes(data)
        manifest = {"schema_version": 1, "id": "test.postmark", "version": version, "name": f"{year} parcel postmark",
                    "description": f"Synthetic {year} postmark fixture", "instructions": ["main"],
                    "resources": [{"id": "main", "path": "SKILL.md", "kind": "instructions", "media_type": "text/markdown",
                                   "size": len(data), "sha256": hashlib.sha256(data).hexdigest()}]}
        (folder / "skill.json").write_text(json.dumps(manifest), encoding="utf-8")
    (root / "questions.json").write_text(json.dumps(QUESTIONS), encoding="utf-8")
    (root / "previous.md").write_bytes(b"PREVIOUS_ROUTING_ATTACHMENT_583")
    (root / "draft.md").write_bytes(b"DRAFT_ROUTING_ATTACHMENT_583")


def classify(packet):
    messages = packet.get("messages", [])
    base = {"model": os.environ.get("LOOM_AI_VLLM_MODEL") or "qwen35-4b", "stream": True,
            "stream_options": {"include_usage": True}, "messages": messages}
    seed = QUESTIONS["seed"] + "\n\n[previous.md]\nPREVIOUS_ROUTING_ATTACHMENT_583"
    if packet == base and messages == [{"role": "user", "content": seed}]:
        return "seed"
    if len(messages) != 2 or set(messages[0]) != {"role", "content"} or messages[0]["role"] != "system":
        return None
    system = messages[0]["content"]
    user = messages[1]
    activate = {"role": "user", "content": QUESTIONS["activate"]}
    if packet == base and system == ROLE + INSTRUCTIONS and user == activate:
        return "apply"
    if not system.startswith(CHOOSE):
        return None
    catalog = json.loads(system[len(CHOOSE):])
    if (not isinstance(catalog, list) or len(catalog) != len(SHAPES) or
            any(set(row) != {"name", "label"} or SHAPES.get(row["name"]) != row["label"] for row in catalog)):
        return None
    names = [r["name"] for r in catalog]
    if set(names) != SHAPES.keys():
        return None
    parameters = {"type": "object", "properties": {"name": {"type": "string", "enum": names}},
                  "required": ["name"], "additionalProperties": False}
    base["tools"] = [{"type": "function", "function": {"name": "skill",
                     "description": "Select one listed text skill for the current user message.", "parameters": parameters}}]
    if packet != base:
        return None
    return next(("choose-" + case for case in ("activate", "ordinary", "invalid")
                 if user == {"role": "user", "content": QUESTIONS[case]}), None)


class RoutingHandler(AuditHandler):
    def __init__(self, *args, observed):
        self.observed = observed
        super().__init__(*args)

    def forward(self, event, payload):
        if event != "choose-invalid":
            return super().forward(event, payload)
        calls = [{"index": n, "id": f"batch_{n}", "type": "function",
                  "function": {"name": "skill", "arguments": json.dumps({"name": name})}}
                 for n, name in enumerate((NAME, "test.postmark@1.0.0"))]
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()
        chunk = {"choices": [{"index": 0, "delta": {"role": "assistant", "tool_calls": calls}, "finish_reason": None}]}
        end = {"choices": [{"index": 0, "delta": {}, "finish_reason": "tool_calls"}]}
        for item in (chunk, end):
            self.wfile.write(b"data: " + json.dumps(item).encode() + b"\n\n")
        self.wfile.write(b"data: [DONE]\n\n")

    def response_lines(self, event, response):
        calls = {}
        for raw in super().response_lines(event, response):
            if raw.startswith(b"data:") and raw[5:].strip() != b"[DONE]":
                for choice in json.loads(raw[5:]).get("choices", []):
                    for call in choice.get("delta", {}).get("tool_calls", []):
                        value = calls.setdefault(call["index"], ["", ""])
                        function = call.get("function") or {}
                        value[0] += function.get("name") or ""
                        value[1] += function.get("arguments") or ""
            yield raw
        self.observed[event] = [(name, json.loads(args)) for name, args in calls.values()]


def verify_history(root):
    token = (root / "routing-token.txt").read_text(encoding="utf-8")
    digest = hashlib.sha256(INSTRUCTIONS.encode()).hexdigest()
    if not re.fullmatch(r"skill:test\.postmark@2\.0\.0#[0-9a-f]{64}\." + digest, token):
        raise AssertionError("incorrect public token for the actual projected instructions")
    uri = (root / "history/history.sqlite3").as_uri() + "?mode=ro"
    with contextlib.closing(sqlite3.connect(uri, uri=True)) as db:
        runs = db.execute("""SELECT r.id,r.task,t.conversation,t.prompt,r.status,t.mode,t.preset,r.text
                             FROM runs r JOIN tasks t ON t.id=r.task ORDER BY r.rowid""").fetchall()
        if len(runs) != len(QUESTIONS) or len({r[2] for r in runs}) != 1:
            raise AssertionError("expected all routing outcomes in the same conversation as the standalone seed")
        for (run, task, _, prompt, status, mode, preset, answer), (case, question) in zip(runs, QUESTIONS.items()):
            if (prompt != question or status != ("failed" if case == "invalid" else "completed") or
                    (mode, preset) != (("direct", "") if case == "seed" else ("agent", "skill-routing"))):
                raise AssertionError(f"wrong durable mode or result for {case}")
            if case == "invalid" and "invalid skill choice" not in answer.lower():
                raise AssertionError(f"unexpected rejection reason for the two validly encoded calls: {answer}")
            events = db.execute("SELECT update_id,kind,text FROM events WHERE run=? AND kind LIKE 'skill_%' ORDER BY seq", (run,)).fetchall()
            expected = []
            if case == "activate":
                expected = [("skill.selected", "skill_selected", token), ("skill.activated", "skill_activated", token)]
            elif case == "ordinary":
                expected = [("skill.direct", "skill_direct", "")]
            if events != expected:
                raise AssertionError(f"wrong public lifecycle for {case}: {events}")
            if case != "seed":
                materials = db.execute("SELECT COUNT(*) FROM materials WHERE task=?", (task,)).fetchone()[0]
                actions = db.execute("""SELECT COUNT(*) FROM events WHERE run=? AND
                    (kind LIKE 'tool_%' OR kind LIKE 'approval_%' OR kind='reference')""", (run,)).fetchone()[0]
                if materials or actions:
                    raise AssertionError("routing admitted materials, external tool actions or references")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="loom-skill-routing-") as temp:
        root = Path(temp)
        write_fixture(root)
        actual_calls = {}
        with audit_model_calls(classify, partial(RoutingHandler, observed=actual_calls)) as (endpoint, events):
            env = dict(os.environ, LOOM_AI_VLLM_ENDPOINT=endpoint, LOOM_AI_SKILL_TRIAL=temp)
            subprocess.run([*sys.argv[1:], "live-skill-routing"], env=env, check=True, timeout=200)
            if events != ["seed", "choose-activate", "apply", "choose-ordinary", "choose-invalid"]:
                raise AssertionError(f"unexpected routing or post-rejection model requests: {events}")
        if actual_calls != {"seed": [], "choose-activate": [("skill", {"name": NAME})], "apply": [], "choose-ordinary": []}:
            raise AssertionError(f"actual SSE tool decisions differ from the installed results: {actual_calls}")
        verify_history(root)
    print("WSL chose test.postmark@2.0.0, used its verified instructions, and answered a second question directly. "
          "A two-call proposal was rejected. Durable token and private attachment boundaries verified.")
