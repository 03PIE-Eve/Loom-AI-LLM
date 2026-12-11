"""Audit installed team text, historical results and live role progress."""
import contextlib
import hashlib
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import threading
import time

from local_wire_audit import AuditHandler, audit_model_calls


AGENT_SHA256 = "66fdf8fe468b17681de2993e75394927d6a2e1b4961eb1d31ddf440b334e0268"
PRIOR_LLM_SHA256 = "7482bd204a4d486321dc5cc0d8dc3b6c245572f97cba1c451731bb495f2420dc"
PRIOR_AGENT_SHA256 = "2e64eadb95a75ded6d4a1640071d448b830cc86a0a3b05fd567e2e1e86a2f2e7"
PROGRESS_AGENT_SHA256 = "3471cc3b92e36f96921a26fcf9612c308be50f21eb16d85701569606531b2826"
BUILTIN_TOKEN = ("skill:loom.summary@1.0.0#037566cfd0f4d8b4032d170d02dbb82d57ac5a87fafcbb992f6fb5db2bfbba3c."
                 "9fcbf931fb4f7855887c21ddc2881b3e43b8d68d9fceb4a9bcd80f5a1d3fcb39")
MODEL = os.environ.get("LOOM_AI_VLLM_MODEL") or "qwen35-4b"
REVIEW_PROMPT = ("Review only the text in the next user message. In the user's language, give a concise assessment, "
                 "identify issues supported by the text, and suggest specific improvements. "
                 "If the text is insufficient, say what is missing.")
SUMMARY_PREFIX = ("Apply the selected skill instructions to the current user message. "
                  "Follow the user's requested language and format.\n\n")
SEED = "TEAM-PRIVATE-HISTORY-2601. Reply with the fixture acknowledgement."
SEED_MATERIAL = "TEAM-PRIVATE-HISTORY-MATERIAL-2601"
DIRECT = "TEAM-DIRECT-2601. Say the fixture's independent response."
SCOPES = {
    "team-completed": ("Team originally completed", "team-workspace-a",
                       "TEAM-COMPLETE-2601. The Bluebird archive opens on Monday at 10. Rosa will check the labels."),
    "team-failure": ("Team reviewer failure", "team-workspace-b",
                     "TEAM-FAILURE-2601. The Lantern archive opens on Thursday. Jules will check the labels."),
    "team-cancel": ("Team cancelled transport", "team-workspace-b",
                    "TEAM-CANCEL-2601. The Willow archive opens on Friday. Robin will check the labels."),
    "team-partial": ("Team stopped after summary", "team-workspace-a",
                     "TEAM-PARTIAL-2601. The Orchard archive opens on Tuesday. Pat will check the labels."),
    "team-direct": ("Standalone direct", "team-workspace-a", DIRECT),
}
ANSWERS = {
    "seed": ("Team seed private acknowledgement.", (8, 5, 13)),
    "direct": ("Team standalone fixture response.", (10, 6, 16)),
    ("team-completed", "reviewer"): ("TEAM-REVIEW-COMPLETED-2601. Confirm the archive time zone.", (23, 7, 30)),
    ("team-completed", "summarizer"): ("TEAM-SUMMARY-COMPLETED-2601. Rosa will check the labels.", (31, 11, 42)),
    ("team-failure", "summarizer"): ("TEAM-SUMMARY-SURVIVED-2601. Jules will check the labels.", (26, 8, 34)),
    ("team-partial", "summarizer"): ("TEAM-SUMMARY-BEFORE-STOP-2601. Pat will check the labels.", (28, 9, 37)),
}
ROLES = {"reviewer", "summarizer"}


def sha(data):
    return hashlib.sha256(data).hexdigest()


def digest(fields):
    return sha(json.dumps(fields, ensure_ascii=False, separators=(",", ":")).encode())


def seed(root, include_partial=False):
    uri = (root / "history" / "history.sqlite3").as_uri() + "?mode=rw"
    with contextlib.closing(sqlite3.connect(uri, uri=True)) as db, db:
        db.execute("PRAGMA foreign_keys=ON")
        db.executemany("INSERT INTO workspaces(id,name) VALUES(?,?)",
                       [("team-workspace-a", "Team Workspace A"), ("team-workspace-b", "Team Workspace B")])
        db.executemany("INSERT INTO conversations(id,title,workspace) VALUES(?,?,?)",
                       [(case, title, workspace) for case, (title, workspace, _) in SCOPES.items()
                        if include_partial or case != "team-partial"])
    (root / "parent-context.md").write_text(SEED_MATERIAL, encoding="utf-8")
    (root / "team-draft.md").write_text("TEAM-DRAFT-PRIVATE-2601", encoding="utf-8")


class TeamWire:
    def __init__(self, root, live, progress=False):
        self.root = root
        self.live = live
        self.progress = progress
        self.lock = threading.Condition()
        self.arrived = {}
        self.finished = []
        self.outputs = {}
        self.errors = []
        self.release_cancel = threading.Event()
        self.release_partial = threading.Event()

    def classify(self, packet):
        messages = packet.get("messages", [])
        expected = {"model": MODEL, "stream": True, "stream_options": {"include_usage": True}, "messages": messages}
        if packet != expected:
            return None
        if messages == [{"role": "user", "content": SEED + "\n\n[parent-context.md]\n" + SEED_MATERIAL}]:
            return "seed"
        if messages == [{"role": "user", "content": DIRECT}]:
            return "direct"
        if len(messages) != 2 or set(messages[0]) != {"role", "content"} or messages[0]["role"] != "system":
            return None
        system = messages[0]["content"]
        if system == REVIEW_PROMPT:
            role = "reviewer"
        elif (system.startswith(SUMMARY_PREFIX) and
              sha(system[len(SUMMARY_PREFIX):].encode()) == BUILTIN_TOKEN.rsplit(".", 1)[1]):
            role = "summarizer"
        else:
            return None
        for case, (_, _, prompt) in SCOPES.items():
            if case != "team-direct" and messages[1] == {"role": "user", "content": prompt}:
                return case, role
        return None

    def wait_for_pair(self, case, role):
        with self.lock:
            admitted = self.arrived.setdefault(case, set())
            if role in admitted:
                raise AssertionError(f"duplicate gateway request for {case}/{role}")
            admitted.add(role)
            if admitted == ROLES:
                if case == "team-cancel":
                    (self.root / "team-text-cancel-held").write_text("both role requests held\n", encoding="ascii")
                if self.progress and case == "team-completed":
                    (self.root / "team-text-progress-held").touch()
                self.lock.notify_all()
            if not self.lock.wait_for(lambda: admitted == ROLES, timeout=12):
                raise AssertionError(f"roles did not overlap before replying: {case}/{role}")

    def wait_for_receipt(self, role, status):
        deadline = time.monotonic() + (62 if self.live else 45 if self.progress else 15)
        while time.monotonic() < deadline:
            for receipt in (self.root / "agent-workflows" / "delegations").glob("*/receipt.json"):
                try:
                    record = json.loads(receipt.read_bytes())
                except (OSError, ValueError):
                    continue
                children = {item["role"]: item["status"] for item in record.get("children", [])}
                if len(children) == 2 and children[role] == status and other_role(role, children) == "started":
                    return
            time.sleep(0.025)
        raise AssertionError(f"the Agent did not settle {role} as {status} while its sibling was held")

    def wait_for_progress_gate(self, role):
        gate = self.root / ("team-text-progress-release-" + role)
        deadline = time.monotonic() + 50
        while time.monotonic() < deadline:
            if gate.is_file():
                return
            time.sleep(0.025)
        raise AssertionError(f"the installed UI did not finish checking the held {role}")

    def record(self, event, text, usage):
        with self.lock:
            if event in self.outputs:
                raise AssertionError(f"duplicate response for {event}")
            self.outputs[event] = (text, usage)
            self.finished.append(event)


def other_role(role, children):
    return children["summarizer" if role == "reviewer" else "reviewer"]


def stream_handler(wire):
    class ReplyStream(AuditHandler):
        def response_lines(self, event, upstream):
            text = []
            usage = None
            for line in iter(upstream.readline, b""):
                if line.startswith(b"data:"):
                    packet = line[5:].strip()
                    if packet == b"[DONE]":
                        if not "".join(text).strip() or usage is None:
                            raise AssertionError(f"local model omitted text or usage for {event}")
                        wire.record(event, "".join(text), usage)
                    elif packet:
                        payload = json.loads(packet)
                        for item in payload.get("choices", []):
                            if item.get("index", 0) == 0:
                                text.append(item.get("delta", {}).get("content") or "")
                        if payload.get("usage") is not None:
                            values = payload["usage"]
                            usage = tuple(values[key] for key in ("prompt_tokens", "completion_tokens", "total_tokens"))
                yield line

        def forward(self, event, payload):
            try:
                if isinstance(event, tuple):
                    case, role = event
                    wire.wait_for_pair(case, role)
                    if case == "team-cancel":
                        if not wire.release_cancel.wait(50):
                            raise AssertionError("the installed Stop action never ended the held request")
                        return
                    if case == "team-partial" and role == "reviewer":
                        wire.wait_for_receipt("summarizer", "completed")
                        (wire.root / "team-text-partial-held").write_text("summary settled\n", encoding="ascii")
                        if not wire.release_partial.wait(50):
                            raise AssertionError("the installed Stop action never ended the second role")
                        return
                    if case == "team-completed" and role == "reviewer":
                        wire.wait_for_receipt("summarizer", "completed")
                    if wire.progress and case == "team-completed":
                        wire.wait_for_progress_gate(role)
                    if case == "team-failure" and role == "reviewer":
                        wire.record(event, None, None)
                        self.send_error(502, "Synthetic private provider failure")
                        return
                    if case == "team-failure" and role == "summarizer":
                        wire.wait_for_receipt("reviewer", "failed")
                    if wire.live and case == "team-completed":
                        return super().forward(event, payload)
                text, usage = ANSWERS[event]
                wire.record(event, text, usage)
                packet = {"choices": [{"index": 0, "delta": {"content": text}, "finish_reason": "stop"}],
                          "usage": dict(zip(("prompt_tokens", "completion_tokens", "total_tokens"), usage))}
                self.send_response(200)
                self.send_header("Content-Type", "text/event-stream")
                self.end_headers()
                self.wfile.write(("data: " + json.dumps(packet) + "\n\ndata: [DONE]\n\n").encode())
                if wire.progress and event == ("team-completed", "reviewer"):
                    self.wfile.flush()
                    (wire.root / "team-text-progress-reviewer-returned").touch()
            except (AssertionError, KeyError, OSError, ValueError) as error:
                with wire.lock:
                    wire.errors.append(str(error))
                self.close_connection = True

    return ReplyStream


def history(root):
    uri = (root / "history" / "history.sqlite3").as_uri() + "?mode=ro"
    with contextlib.closing(sqlite3.connect(uri, uri=True)) as db:
        db.row_factory = sqlite3.Row
        turns = db.execute("""
            SELECT r.id,r.task,r.conversation,r.status,r.text,t.prompt,t.mode,t.preset,t.endpoint,c.workspace,
                   u.calls,u.reported,u.input_tokens,u.output_tokens,u.total_tokens
            FROM runs r JOIN tasks t ON t.id=r.task JOIN conversations c ON c.id=r.conversation
            LEFT JOIN run_usage u ON u.run=r.id ORDER BY r.rowid
        """).fetchall()
        team = {}
        for turn in turns:
            run = turn["id"]
            scope = db.execute("SELECT * FROM team_text_runs_v1 WHERE run=?", (run,)).fetchone()
            if scope is None:
                continue
            children = db.execute("SELECT role,child,status,error,text FROM team_text_roles_v1 WHERE run=? ORDER BY role", (run,)).fetchall()
            unrelated = db.execute("""SELECT kind FROM events WHERE run=? AND
                (kind LIKE 'tool_%' OR kind LIKE 'approval_%' OR kind LIKE 'delegation_%' OR kind='reference')""", (run,)).fetchall()
            if unrelated or db.execute("SELECT count(*) FROM materials WHERE task=?", (turn["task"],)).fetchone()[0]:
                raise AssertionError("team Run retained attachment grants, tool actions, or single-role public events")
            case = turn["conversation"]
            if case in team:
                raise AssertionError(f"more than one team parent Run for {case}")
            team[case] = (dict(turn), dict(scope), [dict(role) for role in children])
        return [dict(turn) for turn in turns], team


def verify_team(wire, case, state, *, retired=False):
    rows, teams = state
    run, scope, roles = teams[case]
    _, workspace, prompt = SCOPES[case]
    cancelled = case == "team-cancel"
    expected_status = "cancelled" if cancelled else "completed"
    if (run["status"], run["mode"], run["preset"], run["workspace"], run["prompt"]) != (
            expected_status, "agent", "team-text", workspace, prompt):
        raise AssertionError(f"team parent lost its original workspace, prompt or terminal status: {case}")
    if ((scope["workspace"], scope["definition"], scope["summary_token"], scope["finalized"]) !=
            (workspace, "review-and-summary/v1", BUILTIN_TOKEN, 1) or len(roles) != 2):
        raise AssertionError(f"wrong frozen identity or role count: {case}")
    input_digest = scope["input_digest"].decode("ascii")
    binding_digest = scope["binding_digest"].decode("ascii")
    scope_fields = [scope["history_id"], case, workspace, run["task"], run["id"], scope["definition"],
                    scope["summary_token"], input_digest]
    if input_digest != digest(["loom.ai.team-text-input/v1", prompt]):
        raise AssertionError("approved current text digest differs from the stored scope")
    if binding_digest != digest(["loom.ai.team-text-route/v1", scope_fields, "vllm", MODEL, run["endpoint"]]):
        raise AssertionError("approved route digest differs from the original model scope")
    if [role["role"] for role in roles] != ["reviewer", "summarizer"]:
        raise AssertionError("wrong role order or duplicate role ID")
    used = []
    sections = []
    for role in roles:
        name = role["role"]
        child_id = digest(["loom.ai.team-text-child/v1", scope_fields, binding_digest, name])
        model_text, usage = wire.outputs.get((case, name), (None, None))
        stopped_role = cancelled or (case == "team-partial" and name == "reviewer")
        desired = ("interrupted" if retired else "cancelled") if stopped_role else (
            "failed" if model_text is None else "completed")
        if role["child"] != child_id or role["status"] != desired:
            raise AssertionError(f"wrong child identity or outcome for {case}/{name}: {role}")
        if desired == "failed" and role["error"] != "model_failed":
            raise AssertionError(f"wrong typed provider failure for {case}/{name}: {role['error']}")
        if desired == "completed":
            if role["text"] != model_text:
                raise AssertionError("original role output was lost or attributed to another role")
            used.append(usage)
            sections.append(role["text"])
        elif role["text"]:
            raise AssertionError("a failed or cancelled child exposed text")
        else:
            sections.append({"cancelled": "已取消。", "interrupted": "已中断。", "failed": "模型调用失败。"}[desired])
    counters = tuple(run[key] for key in ("calls", "reported", "input_tokens", "output_tokens", "total_tokens"))
    expected_usage = (len(used), len(used), *(sum(values) for values in zip(*used))) if used else (None,) * 5
    if counters != expected_usage:
        raise AssertionError(f"wrong parent usage for {case}: {counters} versus {expected_usage}")
    if run["text"] != f"## 审阅\n\n{sections[0]}\n\n## 摘要\n\n{sections[1]}":
        raise AssertionError("the original Run report does not project the exact ordered role sections")
    parent_key = sha(("loom.ai.delegated-review-receipt/v1/" + run["id"]).encode())
    agent = json.loads((wire.root / "agent-workflows" / "delegations" / parent_key / "receipt.json").read_bytes())
    expected_children = [{key: role[key] for key in ("role", "child", "status")} for role in roles]
    actual_children = [{key: role[key] for key in ("role", "child", "status")} for role in agent["children"]]
    if retired:
        # The Agent can acknowledge cancellation of its worker during retirement;
        # the LLM's first stop reason determines the visible original outcome.
        for child in actual_children:
            if child["role"] == "reviewer" and child["status"] == "cancelled":
                child["status"] = "interrupted"
    if agent["parent"] != parent_key or actual_children != expected_children:
        raise AssertionError("released Agent receipt disagrees with the original LLM run roles")
    if sum(row["conversation"] == case for row in rows) != (2 if case == "team-completed" else 1):
        raise AssertionError("the installed team created an unexpected extra parent conversation Run")


def exercise(args, wire, endpoint, events):
    prior_file = Path(args.pop()) if not wire.progress and len(args) == 8 else None
    packages = [("LLM", "org.loom.ai.llm", Path(args[2])), ("AGENT", "org.loom.ai.agent", Path(args[3]))]
    fingerprints = {role: sha(path.read_bytes()) for role, _, path in packages}
    expected_llm = os.environ.get("LOOM_AI_TEAM_TEXT_LLM_PACKAGE_SHA256", fingerprints["LLM"]).strip().lower()
    expected_agent = PROGRESS_AGENT_SHA256 if wire.progress else PRIOR_AGENT_SHA256 if prior_file else AGENT_SHA256
    if fingerprints != {"LLM": expected_llm, "AGENT": expected_agent}:
        raise AssertionError("incorrect released Agent or candidate LLM archive")
    if prior_file and (sha(prior_file.read_bytes()) != PRIOR_LLM_SHA256 or expected_llm == PRIOR_LLM_SHA256):
        raise AssertionError("team result upgrade requires the public previous LLM and a distinct candidate")
    env = dict(os.environ, LOOM_AI_TEAM_TEXT_TRIAL=str(wire.root), LOOM_AI_VLLM_ENDPOINT=endpoint, LOOM_AI_VLLM_MODEL=MODEL,
               LOOM_AI_TEAM_TEXT_LIVE="1" if wire.live else "0")

    def phase(name, expected_calls, *, prior=False):
        start = len(events)
        phase_args = args.copy()
        if prior:
            phase_args[2] = str(prior_file)
        child = subprocess.run([*phase_args, "team-text-" + name], env=env, timeout=110, capture_output=True)
        sys.stdout.buffer.write(child.stdout)
        sys.stderr.buffer.write(child.stderr)
        sys.stdout.flush()
        sys.stderr.flush()
        if child.returncode or wire.errors or set(events[start:]) != set(expected_calls) or len(events[start:]) != len(expected_calls):
            raise AssertionError(f"{name}: child={child.returncode}, calls={events[start:]}, errors={wire.errors}")
        if name in {"init", "results-upgrade"}:
            installed = {"org.loom.ai.llm": PRIOR_LLM_SHA256 if prior else fingerprints["LLM"]}
            if name == "init":
                installed["org.loom.ai.agent"] = fingerprints["AGENT"]
            for module, package_digest in installed.items():
                if f"{module} {package_digest}".encode("ascii") not in child.stdout.splitlines():
                    raise AssertionError(f"Installed {module} does not match the verified archive")

    phase("init", [], prior=bool(prior_file))
    seed(wire.root, include_partial=bool(prior_file) or wire.progress)
    phase("progress-complete" if wire.progress else "completed",
          ["seed", ("team-completed", "reviewer"), ("team-completed", "summarizer")], prior=bool(prior_file))
    before = history(wire.root)
    verify_team(wire, "team-completed", before)
    if wire.progress:
        returned = (wire.root / "team-text-progress-original-run").read_text(encoding="ascii")
        if returned != before[1]["team-completed"][0]["id"]:
            raise AssertionError("the original question and answer navigation did not use the stored Run ID")
    if wire.finished != ["seed", ("team-completed", "summarizer"), ("team-completed", "reviewer")]:
        raise AssertionError("installed model dispatch did not settle roles in reverse order")
    phase("failure", [("team-failure", "reviewer"), ("team-failure", "summarizer")], prior=bool(prior_file))
    try:
        phase("progress-cancel" if wire.progress else "cancel",
              [("team-cancel", "reviewer"), ("team-cancel", "summarizer")], prior=bool(prior_file))
    finally:
        wire.release_cancel.set()
    if prior_file or wire.progress:
        try:
            phase("progress-retire" if wire.progress else "partial",
                  [("team-partial", "reviewer"), ("team-partial", "summarizer")], prior=bool(prior_file))
        finally:
            wire.release_partial.set()
    completed = history(wire.root)
    cases = ("team-completed", "team-failure", "team-cancel")
    if prior_file or wire.progress:
        cases += ("team-partial",)
    for case in cases:
        verify_team(wire, case, completed, retired=wire.progress and case == "team-partial")
        run, _, roles = completed[1][case]
        states = ", ".join(f"{role['role']}={role['status']}" for role in roles)
        print(f"Original parent {run['id']}: {states}; accepted model calls {run['calls'] or 0}", flush=True)
    if completed[1]["team-completed"] != before[1]["team-completed"]:
        raise AssertionError("another conversation modified the completed team parent")
    if prior_file:
        results = []
        for case in ("team-completed", "team-failure", "team-partial"):
            run, _, roles = completed[1][case]
            results.append({"conversation": case, "run": run["id"], "prompt": run["prompt"], "roles": roles})
        (wire.root / "team-results-expected.json").write_text(json.dumps(results, ensure_ascii=False), encoding="utf-8")
        phase("results-upgrade", [])
        phase("results-legacy-agent", [])
        phase("results-remove-agent", [])
        phase("results-standalone", [])
        if sha(prior_file.read_bytes()) != PRIOR_LLM_SHA256:
            raise AssertionError("public previous LLM changed during acceptance")
    elif wire.progress:
        phase("progress-reopen", [])
    else:
        phase("reopen", [])
    if history(wire.root) != completed:
        raise AssertionError("cold reopen changed settled team results, usage or stored Run identities")
    phase("standalone", ["direct"])
    direct, teams = history(wire.root)
    if teams != completed[1] or direct[:-1] != completed[0] or direct[-1]["conversation"] != "team-direct" or direct[-1]["text"] != ANSWERS["direct"][0]:
        raise AssertionError("standalone direct Q&A changed team history or was not persisted independently")
    for role, _, path in packages:
        if sha(path.read_bytes()) != fingerprints[role]:
            raise AssertionError(f"{role} package changed during installed acceptance")


if __name__ == "__main__":
    args = sys.argv[1:]
    progress = bool(args) and args[0] == "--progress"
    if progress:
        args.pop(0)
    upgrade = not progress and len(args) == 8
    live = not (upgrade or progress) and os.environ.get("LOOM_AI_TEAM_TEXT_LIVE") == "1"
    with tempfile.TemporaryDirectory(prefix="loom-team-text-") as directory:
        wire = TeamWire(Path(directory), live, progress)
        with audit_model_calls(wire.classify, stream_handler(wire), upstream=live) as (endpoint, events):
            exercise(args, wire, endpoint, events)
    if upgrade:
        print("With the updated installed LLM, the original completed, failed and partially cancelled team roles opened "
              "and returned to their exact Runs with the old Agent and after uninstall, with no model requests during views.")
    if progress:
        print("Released Agent 0.18.0 supplied two running members, independently completed the summary, and restored the "
              "cold receipt. The original question and answer were located without additional model requests.")
    print(f"Team text installed {'local WSL vLLM' if live else 'synthetic loopback'} accepted exact current-text packets, "
          "overlapped both roles, isolated one failure, saved usage and original report, stopped both requests, "
          "reopened without model traffic, and answered with standalone LLM.")
