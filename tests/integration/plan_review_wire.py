"""Verify reviewed plans with an installed LLM, released Agent, and a local model fixture."""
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


MODEL = "plan-review-fixture"
ALPHA = "review-workspace-a"
BETA = "review-workspace-b"
CASES = {
    "review-approve": (ALPHA, "APPROVAL-FIXTURE", ["Identify the green binder", "Count the three labels", "Draft the handoff note"]),
    "review-reject": (BETA, "REJECTION-FIXTURE", ["Identify the amber folder", "Record the cabinet number"]),
    "review-move": (ALPHA, "MOVED-FIXTURE", ["Find the purple shelf", "Write its aisle number"]),
}


def classify(packet):
    messages = packet.get("messages", [])
    response_format = packet.get("response_format", {})
    schema = response_format.get("json_schema", {})
    if (packet.get("model") != MODEL or packet.get("stream") is not True or "tools" in packet or
            response_format.get("type") != "json_schema" or schema.get("name") != "loom_plan" or
            schema.get("strict") is not True or [part.get("role") for part in messages] != ["system", "user"] or
            "Propose a concrete ordered plan" not in messages[0].get("content", "")):
        return None
    current = messages[-1].get("content")
    for conversation, (_, prompt, _) in CASES.items():
        if current == f"Prepare the {prompt} checklist.":
            return conversation
    return None


class Drafts(AuditHandler):
    def forward(self, event, _payload):
        steps = CASES[event][2]
        plan = json.dumps({"steps": [{"text": step} for step in steps]})
        choice = {"index": 0, "delta": {"content": plan}, "finish_reason": "stop"}
        data = f"data: {json.dumps({'choices': [choice]})}\n\ndata: [DONE]\n\n".encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


def database(root, mode):
    uri = (root / "history" / "history.sqlite3").as_uri()
    db = sqlite3.connect(uri + "?mode=" + mode, uri=True)
    db.row_factory = sqlite3.Row
    return contextlib.closing(db)


def seed(root):
    with database(root, "rw") as db, db:
        db.execute("PRAGMA foreign_keys=ON")
        db.executemany("INSERT INTO workspaces(id,name) VALUES(?,?)", [(ALPHA, "Review Alpha"), (BETA, "Review Beta")])
        db.executemany("INSERT INTO conversations(id,title,workspace) VALUES(?,?,?)",
                       [(conversation, prompt, workspace) for conversation, (workspace, prompt, _) in CASES.items()])


def verify_history(root, pending, original=None):
    with database(root, "ro") as db:
        rows = db.execute("""SELECT p.run, p.history_id, p.workspace, p.draft, p.digest, p.state, p.choice,
                   r.conversation, r.text, t.preset, c.workspace AS current_workspace
              FROM plan_reviews_v1 p JOIN runs r ON r.id=p.run
              JOIN tasks t ON t.id=r.task JOIN conversations c ON c.id=r.conversation
              ORDER BY r.rowid""").fetchall()
        if [row["conversation"] for row in rows] != list(CASES) or db.execute("SELECT count(*) FROM runs").fetchone()[0] != len(CASES):
            raise AssertionError("Plan review did not preserve exactly one Run and durable draft per conversation")
        frozen = {}
        for row in rows:
            owner = row["conversation"]
            scope, _, steps = CASES[owner]
            draft_digest = row["digest"]
            if isinstance(draft_digest, bytes):
                draft_digest = draft_digest.decode("ascii")
            digest_input = ["loom.ai.plan-review/v1", row["history_id"], owner, scope, row["run"], steps]
            exact_digest = hashlib.sha256(json.dumps(digest_input, ensure_ascii=False, separators=(",", ":")).encode()).hexdigest()
            if (row["preset"] != "plan-review" or not row["history_id"] or row["workspace"] != scope or
                    json.loads(row["draft"]) != steps or draft_digest != exact_digest):
                raise AssertionError(f"The persisted review changed scope, ordered steps or digest for {owner}")
            frozen[owner] = (row["run"], row["history_id"], row["workspace"], row["draft"], row["digest"])
            if original is not None and frozen[owner] != original[owner]:
                raise AssertionError(f"The later review rewrote the original draft for {owner}")
            state, choice = ("pending", None) if pending else {
                "review-approve": ("approved", "approve"), "review-reject": ("rejected", "reject"), "review-move": ("expired", None),
            }[owner]
            workspace = BETA if not pending and state == "expired" else scope
            if (row["state"], row["choice"], row["current_workspace"]) != (state, choice, workspace):
                raise AssertionError(f"Unexpected review outcome or ownership for {owner}: {dict(row)}")
            publications = [tuple(event) for event in db.execute(
                "SELECT update_id,text FROM events WHERE run=? AND kind='plan_step' ORDER BY seq", (row["run"],))]
            expected = [(f"plan.step.{index}", step) for index, step in enumerate(steps, 1)] if state == "approved" else []
            checklist = "\n".join(f"- [ ] {step}" for step in steps) if state == "approved" else ""
            if publications != expected or (row["text"] if state == "approved" else "") != checklist:
                raise AssertionError(f"The review published an early, duplicate, or changed checklist for {owner}")
            if state != "approved" and any(step in row["text"] for step in steps):
                raise AssertionError(f"A private draft appeared as a final model answer for {owner}")
            if state != "approved":
                public = [event[0] for event in db.execute("SELECT text FROM events WHERE run=?", (row["run"],))]
                if any(step in event for event in public for step in steps):
                    raise AssertionError(f"An unapproved draft step appeared in public events for {owner}")
        return frozen


def exercise(root, args, endpoint, events):
    packages = [("LLM", "org.loom.ai.llm", Path(args[2])), ("AGENT", "org.loom.ai.agent", Path(args[3]))]
    digests = {}
    for role, _, path in packages:
        digest = hashlib.sha256(path.read_bytes()).hexdigest()
        expected = os.environ.get(f"LOOM_AI_PLAN_REVIEW_{role}_PACKAGE_SHA256", digest)
        if digest != expected.strip().lower():
            raise AssertionError(f"Plan review received the wrong {role} candidate archive")
        digests[role] = digest

    env = dict(os.environ, LOOM_AI_PLAN_REVIEW_TRIAL=str(root), LOOM_AI_VLLM_ENDPOINT=endpoint,
               LOOM_AI_VLLM_MODEL=MODEL)

    def phase(name):
        result = subprocess.run([*args, "plan-review-" + name], env=env, timeout=39, capture_output=True)
        sys.stdout.buffer.write(result.stdout)
        sys.stderr.buffer.write(result.stderr)
        sys.stdout.flush()
        sys.stderr.flush()
        result.check_returncode()
        if name == "init":
            for role, module, _ in packages:
                if (f"{module} {digests[role]}").encode("ascii") not in result.stdout.splitlines():
                    raise AssertionError(f"Installed {role} SHA-256 differs from the controlled archive")

    phase("init")
    seed(root)
    phase("draft")
    frozen = verify_history(root, pending=True)
    if events != list(CASES):
        raise AssertionError(f"Each admitted review should make exactly one structured model call: {events}")
    phase("decide")
    verify_history(root, pending=False, original=frozen)
    phase("reopen")
    verify_history(root, pending=False, original=frozen)
    if events != list(CASES):
        raise AssertionError(f"Cold display, approval, rejection, or expiry sent another model request: {events}")
    for role, _, path in packages:
        if hashlib.sha256(path.read_bytes()).hexdigest() != digests[role]:
            raise AssertionError(f"{role} archive changed during acceptance")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="loom-plan-review-") as temp, \
            audit_model_calls(classify, Drafts, upstream=False) as (endpoint, events):
        exercise(Path(temp), sys.argv[1:], endpoint, events)
    print("Installed LLM and Agent preserved exact drafts after restart, approved once, rejected, and expired a moved "
          "draft. Approval, rejection, and reload made zero additional model calls.")
