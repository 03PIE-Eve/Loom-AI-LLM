"""Exercise installed Start text skills against a synthetic loopback endpoint, without an upstream."""
import contextlib
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import sqlite3
import subprocess
import sys
import tempfile

from loopback_audit import Audit, audit


MODEL = "synthetic-skill-menu"
QUESTIONS = {
    "seed": "ROUTE_HISTORY_ONLY_583. Reply with the single word apricot.",
    "manual": "Find the 2026 parcel postmark.",
    "activate": "Find the 2027 parcel postmark using the relevant text skill.",
    "ordinary": "What is seven times eight? Answer with digits only.",
    "invalid": "Exercise the synthetic two-call rejection.",
    "basic": "What is forty plus one?",
}
OLDER, NEWER = "test.postmark@1.0.0", "test.postmark@2.0.0"
INSTRUCTIONS = {OLDER: "The 2026 parcel postmark is Coppervane.", NEWER: "The 2027 parcel postmark is Brindlewick."}
CATALOG = {"loom.summary@1.0.0": "结构化摘要 (1.0.0)",
           OLDER: "2026 parcel postmark (1.0.0)", NEWER: "2027 parcel postmark (2.0.0)"}
ROLE = "Apply the selected text skill to this user message. Follow the user's requested language and format.\n\n"
CHOOSE = ("Answer directly, or call skill exactly once to select a published text skill. "
          "The catalog contains names and titles only.\n")
STEPS = ("seed", "manual", "activate", "apply", "ordinary", "invalid", "basic")


def write_fixture(root):
    for year, name in enumerate(INSTRUCTIONS, 2026):
        folder = root / "skills" / str(year)
        folder.mkdir(parents=True)
        data = INSTRUCTIONS[name].encode()
        (folder / "SKILL.md").write_bytes(data)
        manifest = {"schema_version": 1, "id": "test.postmark", "version": name.split("@")[1],
                    "name": f"{year} parcel postmark", "description": f"Synthetic {year} postmark fixture",
                    "instructions": ["main"], "resources": [{"id": "main", "path": "SKILL.md",
                    "kind": "instructions", "media_type": "text/markdown", "size": len(data),
                    "sha256": hashlib.sha256(data).hexdigest()}]}
        (folder / "skill.json").write_text(json.dumps(manifest), encoding="utf-8")
    (root / "questions.json").write_text(json.dumps(QUESTIONS), encoding="utf-8")
    (root / "previous.md").write_bytes(b"PREVIOUS_ATTACHMENT_583")
    (root / "draft.md").write_bytes(b"DRAFT_ATTACHMENT_583")


def verify_disclosure(root):
    versions = json.loads((root / "versions.json").read_text(encoding="utf-8"))
    if versions.keys() != CATALOG.keys():
        raise AssertionError("The UI candidate list differs from the published text skills")
    for name, instructions in INSTRUCTIONS.items():
        digest = hashlib.sha256(instructions.encode()).hexdigest()
        if not re.fullmatch(re.escape("skill:" + name) + r"#[0-9a-f]{64}\." + digest, versions[name]):
            raise AssertionError(f"Incorrect public version binding for {name}")
    return versions


def permitted(root, index, packet):
    if index >= len(STEPS):
        return False
    step = STEPS[index]
    user = QUESTIONS["activate" if step == "apply" else step]
    messages = []
    expected = {"model": MODEL, "stream": True, "stream_options": {"include_usage": True}, "messages": messages}
    if step == "seed":
        user += "\n\n[previous.md]\nPREVIOUS_ATTACHMENT_583"
    elif step in ("manual", "apply"):
        instructions = INSTRUCTIONS[OLDER if step == "manual" else NEWER]
        messages.append({"role": "system", "content": ROLE + instructions})
    elif step in ("activate", "ordinary", "invalid"):
        verify_disclosure(root)
        names = list(CATALOG)
        catalog = [{"label": label, "name": name} for name, label in CATALOG.items()]
        messages.append({"role": "system", "content": CHOOSE + json.dumps(catalog, ensure_ascii=False, separators=(",", ":"))})
        parameters = {"type": "object", "properties": {"name": {"type": "string", "enum": names}},
                      "required": ["name"], "additionalProperties": False}
        expected["tools"] = [{"type": "function", "function": {"name": "skill", "parameters": parameters,
                              "description": "Select one listed text skill for the current user message."}}]
    messages.append({"role": "user", "content": user})
    if packet != expected:
        print(f"Unexpected model request in {step}", flush=True)
        return False
    return True


class Synthetic(Audit):
    def do_POST(self):
        if self.headers.get("Authorization") is not None:
            self.server.events.append(False)
            self.send_error(400, "Synthetic skill test uses no credentials")
            return
        super().do_POST()

    def forward(self, index, payload):
        step = STEPS[index]
        delta = {"role": "assistant"}
        if step in ("activate", "invalid"):
            names = (NEWER,) if step == "activate" else (NEWER, OLDER)
            delta["tool_calls"] = [{"index": n, "id": f"batch_{n}", "type": "function",
                                    "function": {"name": "skill", "arguments": json.dumps({"name": name})}}
                                   for n, name in enumerate(names)]
            finish = "tool_calls"
        else:
            delta["content"] = {"seed": "apricot", "manual": "Coppervane", "apply": "Brindlewick",
                                "ordinary": "56", "basic": "41"}[step]
            finish = "stop"
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()
        for value, reason in ((delta, None), ({}, finish)):
            chunk = {"choices": [{"index": 0, "delta": value, "finish_reason": reason}]}
            self.wfile.write(b"data: " + json.dumps(chunk).encode() + b"\n\n")
        self.wfile.write(b"data: [DONE]\n\n")


def verify_history(root):
    binding = verify_disclosure(root)
    uri = (root / "history/history.sqlite3").as_uri() + "?mode=ro"
    with contextlib.closing(sqlite3.connect(uri, uri=True)) as db:
        runs = db.execute("""SELECT r.id,r.task,t.conversation,t.prompt,r.status,t.mode,t.preset
                             FROM runs r JOIN tasks t ON t.id=r.task ORDER BY r.rowid""").fetchall()
        if len(runs) != len(QUESTIONS) or len({r[2] for r in runs[:-1]}) != 1 or runs[-1][2] == runs[0][2]:
            raise AssertionError("Wrong conversation or run count after cold open and direct fallback")
        for (run, task, _, prompt, status, mode, preset), (case, question) in zip(runs, QUESTIONS.items()):
            expected = ("agent", binding[OLDER] if case == "manual" else "skill-routing")
            if case in ("seed", "basic"):
                expected = ("direct", "")
            if prompt != question or status != ("failed" if case == "invalid" else "completed") or (mode, preset) != expected:
                raise AssertionError(f"Wrong durable mode, question or result for {case}")
            materials = db.execute("SELECT name FROM materials WHERE task=?", (task,)).fetchall()
            if materials != ([("previous.md",)] if case == "seed" else []):
                raise AssertionError(f"Unexpected material for {case}")
            actions = db.execute("""SELECT COUNT(*) FROM events WHERE run=? AND
                (kind LIKE 'tool_%' OR kind LIKE 'approval_%' OR kind='reference')""", (run,)).fetchone()[0]
            if case != "seed" and actions:
                raise AssertionError(f"Unexpected tool, approval or reference in {case}")


def main(exe, runtime, packages):
    with tempfile.TemporaryDirectory(prefix="sm-") as temp:
        root = Path(temp).resolve()
        write_fixture(root)
        env = os.environ.copy()
        for key in ("USERPROFILE", "APPDATA", "LOCALAPPDATA", "TEMP", "TMP"):
            env[key] = str(root)
        env["QT_QPA_PLATFORM"] = "offscreen"
        with audit(0, lambda i, body: permitted(root, i, body), len(STEPS), Synthetic) as port:
            for phase in ("active", "cold", "basic"):
                if phase == "cold":
                    (root / "skills").rename(root / "skills-off")
                subprocess.run([exe, runtime, packages, "--skill-menu-" + phase, MODEL, str(port), root.as_posix()],
                               env=env, cwd=root, timeout=45, check=True)
        verify_history(root)
        for name in ("start-text-skill.png", "start-text-routing.png", "start-text-skills-cold.png"):
            shutil.copyfile(root / name, Path.cwd() / name)


if __name__ == "__main__":
    main(*sys.argv[1:])
