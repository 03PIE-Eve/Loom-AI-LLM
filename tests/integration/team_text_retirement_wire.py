"""Exercise a partial team report across Stop and installed provider retirement."""
import contextlib
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import time

from local_wire_audit import AuditHandler, audit_model_calls
from team_text_wire import BUILTIN_TOKEN, MODEL, REVIEW_PROMPT, SUMMARY_PREFIX, TeamWire, digest, history, sha, stream_handler


AGENT_SHA256 = "2e64eadb95a75ded6d4a1640071d448b830cc86a0a3b05fd567e2e1e86a2f2e7"
CASES = {
    "team-retirement-stop": ("Team stopped after summary", "team-retirement-a", "cancelled",
                             "TEAM-STOP-PARTIAL-2601. The Orchard archive opens on Monday. Pat will label the boxes."),
    "team-retirement-agent": ("Team Agent retirement", "team-retirement-a", "interrupted",
                              "TEAM-AGENT-RETIRE-2601. The Market archive opens on Tuesday. Lee will label the boxes."),
    "team-retirement-llm": ("Team LLM retirement", "team-retirement-b", "interrupted",
                            "TEAM-LLM-RETIRE-2601. The Viaduct archive opens on Wednesday. Sam will label the boxes."),
}
LATE_REVIEW = "TEAM-LATE-REVIEWER-POISON-2601"
LATE_USAGE = (99991, 99992, 199983)
SUMMARY = "TEAM-SUMMARY-SAVED-BEFORE-STOP-2601. The fixture label check remains in the original conversation."
SUMMARY_USAGE = (35, 12, 47)


class RetirementWire(TeamWire):
    def __init__(self, root, live):
        super().__init__(root, live)
        self.late_attempts = {}

    def classify(self, packet):
        messages = packet.get("messages", [])
        if packet != {"model": MODEL, "stream": True, "stream_options": {"include_usage": True}, "messages": messages}:
            return None
        if len(messages) != 2 or set(messages[0]) != {"role", "content"} or messages[0]["role"] != "system":
            return None
        system = messages[0]["content"]
        if system == REVIEW_PROMPT:
            role = "reviewer"
        elif system.startswith(SUMMARY_PREFIX) and sha(system[len(SUMMARY_PREFIX):].encode()) == BUILTIN_TOKEN.rsplit(".", 1)[1]:
            role = "summarizer"
        else:
            return None
        for case, (_, _, _, prompt) in CASES.items():
            if messages[1] == {"role": "user", "content": prompt}:
                return case, role
        return None


def sse(text, usage):
    packet = {"choices": [{"index": 0, "delta": {"content": text}, "finish_reason": "stop"}],
              "usage": dict(zip(("prompt_tokens", "completion_tokens", "total_tokens"), usage))}
    return ("data: " + json.dumps(packet) + "\n\ndata: [DONE]\n\n").encode()


def handler(wire):
    class RetirementStream(stream_handler(wire)):
        def forward(self, event, payload):
            case, role = event
            try:
                wire.wait_for_pair(case, role)
                if role == "summarizer" and wire.live and case == "team-retirement-stop":
                    return AuditHandler.forward(self, event, payload)

                self.send_response(200)
                self.send_header("Content-Type", "text/event-stream")
                self.end_headers()
                self.wfile.flush()
                if role == "summarizer":
                    wire.record(event, SUMMARY, SUMMARY_USAGE)
                    self.wfile.write(sse(SUMMARY, SUMMARY_USAGE))
                    return

                wire.wait_for_receipt("summarizer", "completed")
                (wire.root / (case + "-reviewer-held")).write_text("summary stored, reviewer held\n", encoding="ascii")
                withdrawn = wire.root / (case + "-withdrawn")
                deadline = time.monotonic() + 30
                while not withdrawn.is_file() and time.monotonic() < deadline:
                    time.sleep(0.005)
                if not withdrawn.is_file():
                    raise AssertionError(f"the installed host did not withdraw {case} before the late packet")

                # If the cancellation closed the peer first, the attempted
                # valid SSE cannot arrive. Otherwise all its text and usage
                # still must be rejected by the revoked owner.
                try:
                    self.wfile.write(sse(LATE_REVIEW, LATE_USAGE))
                    self.wfile.flush()
                except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
                    delivery = "client closed"
                else:
                    delivery = "written to socket"
                with wire.lock:
                    wire.late_attempts[case] = delivery
                    wire.lock.notify_all()
            except (AssertionError, KeyError, OSError, ValueError) as error:
                with wire.lock:
                    wire.errors.append(str(error))
                self.close_connection = True

    return RetirementStream


def seed(root):
    uri = (root / "history" / "history.sqlite3").as_uri() + "?mode=rw"
    with contextlib.closing(sqlite3.connect(uri, uri=True)) as db, db:
        db.execute("PRAGMA foreign_keys=ON")
        db.executemany("INSERT INTO workspaces(id,name) VALUES(?,?)",
                       [("team-retirement-a", "Team Retirement A"), ("team-retirement-b", "Team Retirement B")])
        db.executemany("INSERT INTO conversations(id,title,workspace) VALUES(?,?,?)",
                       [(case, title, workspace) for case, (title, workspace, _, _) in CASES.items()])


def snapshot(root):
    turns, teams = history(root)
    uri = (root / "history" / "history.sqlite3").as_uri() + "?mode=ro"
    with contextlib.closing(sqlite3.connect(uri, uri=True)) as db:
        stops = dict(db.execute("SELECT run,reason FROM team_text_stops_v1"))
        usage_events = {}
        for run, text in db.execute("SELECT run,text FROM events WHERE kind='model_usage' ORDER BY seq"):
            usage_events.setdefault(run, []).append(json.loads(text))
    return turns, teams, stops, usage_events


def verify_partial(wire, snapshot_data, case):
    turns, teams, stops, usage_events = snapshot_data
    run, scope, roles = teams[case]
    _, workspace, reason, prompt = CASES[case]
    if (run["status"], run["mode"], run["preset"], run["workspace"], run["prompt"], scope["finalized"], stops.get(run["id"])) != (
            "completed", "agent", "team-text", workspace, prompt, 1, reason):
        raise AssertionError(f"{case}: original parent or durable first stop reason changed")
    if sum(turn["conversation"] == case for turn in turns) != 1 or len(roles) != 2:
        raise AssertionError(f"{case}: original submitted parent or child count changed")
    reviewed, summarized = roles
    output, usage = wire.outputs[(case, "summarizer")]
    if (reviewed["role"], reviewed["status"], reviewed["text"], reviewed["error"]) != ("reviewer", reason, "", "") or (
            summarized["role"], summarized["status"], summarized["text"], summarized["error"]) != ("summarizer", "completed", output, ""):
        raise AssertionError(f"{case}: late reviewer text was retained or the already accepted summary was changed")
    disposition = "已取消。" if reason == "cancelled" else "已中断。"
    if run["text"] != f"## 审阅\n\n{disposition}\n\n## 摘要\n\n{output}" or LATE_REVIEW in run["text"]:
        raise AssertionError(f"{case}: wrong public report after stopping the incomplete role")
    actual_usage = tuple(run[key] for key in ("calls", "reported", "input_tokens", "output_tokens", "total_tokens"))
    expected_event = dict(zip(("completedCalls", "reportedCalls", "inputTokens", "outputTokens", "totalTokens"), (1, 1, *usage)))
    if actual_usage != (1, 1, *usage) or usage_events.get(run["id"]) != [expected_event]:
        raise AssertionError(f"{case}: late reviewer tokens entered history or the prior summary was counted twice")

    parent_key = sha(("loom.ai.delegated-review-receipt/v1/" + run["id"]).encode())
    receipt = json.loads((wire.root / "agent-workflows" / "delegations" / parent_key / "receipt.json").read_bytes())
    agent_roles = {child["role"]: child for child in receipt["children"]}
    child = agent_roles["summarizer"]
    if (receipt["format"], receipt["parent"], child["child"], child["status"]) != (3, parent_key, summarized["child"], "completed"):
        raise AssertionError(f"{case}: published Agent did not preserve the already settled sibling")
    expected = digest(["loom.ai.team-text-board-outcome/v3", "summarizer", child["child"], "summarizer", "text-summary",
                       child["generation"], "completed", "none", output])
    if child["outcome_sha256"] != expected or agent_roles["reviewer"]["status"] == "completed":
        raise AssertionError(f"{case}: Agent receipt recorded a late reviewer outcome or changed the summary outcome digest")


def exercise(args, wire, endpoint, events):
    llm, agent = [Path(arg) for arg in args[2:4]]
    llm_digest = sha(llm.read_bytes())
    if (llm_digest != os.environ.get("LOOM_AI_TEAM_RETIREMENT_LLM_PACKAGE_SHA256", llm_digest).strip().lower() or
            sha(agent.read_bytes()) != AGENT_SHA256):
        raise AssertionError("unexpected candidate LLM or released Agent 0.17.0 archive")
    env = dict(os.environ, LOOM_AI_TEAM_RETIREMENT_TRIAL=str(wire.root), LOOM_AI_VLLM_ENDPOINT=endpoint, LOOM_AI_VLLM_MODEL=MODEL)

    def phase(name, expected_calls):
        start = len(events)
        process = subprocess.run([*args, name], env=env, timeout=110, capture_output=True)
        sys.stdout.buffer.write(process.stdout)
        sys.stderr.buffer.write(process.stderr)
        sys.stdout.flush()
        sys.stderr.flush()
        if process.returncode or wire.errors or set(events[start:]) != set(expected_calls) or len(events[start:]) != len(expected_calls):
            raise AssertionError(f"{name}: child={process.returncode}, calls={events[start:]}, errors={wire.errors}")
        if name == "team-retirement-init":
            for role, expected in {"org.loom.ai.llm": llm_digest, "org.loom.ai.agent": AGENT_SHA256}.items():
                if f"{role} {expected}".encode("ascii") not in process.stdout.splitlines():
                    raise AssertionError(f"Installed {role} does not match the verified archive")

    phase("team-retirement-init", [])
    seed(wire.root)
    for case in CASES:
        phase(case, [(case, "reviewer"), (case, "summarizer")])
        with wire.lock:
            wire.lock.wait_for(lambda: case in wire.late_attempts, timeout=3)
            delivery = wire.late_attempts.get(case)
        if delivery is None:
            raise AssertionError(f"{case}: no late SSE was attempted after revocation")
        current = snapshot(wire.root)
        verify_partial(wire, current, case)
        print(f"Original parent {current[1][case][0]['id']}: {CASES[case][2]} reviewer, kept summary and 1 model call; late SSE {delivery}",
              flush=True)
    terminal = snapshot(wire.root)
    if set(terminal[2]) != {team[0]["id"] for team in terminal[1].values()}:
        raise AssertionError("team parent stop records changed their original Run ownership")
    phase("team-retirement-reopen", [])
    if snapshot(wire.root) != terminal:
        raise AssertionError("cold reopen changed the original Run, stop reason, partial report or usage")
    if sha(llm.read_bytes()) != llm_digest or sha(agent.read_bytes()) != AGENT_SHA256:
        raise AssertionError("a package changed during installed retirement acceptance")


if __name__ == "__main__":
    live = os.environ.get("LOOM_AI_TEAM_RETIREMENT_LIVE") == "1"
    with tempfile.TemporaryDirectory(prefix="loom-team-retire-") as directory:
        wire = RetirementWire(Path(directory), live)
        with audit_model_calls(wire.classify, handler(wire), upstream=live) as (endpoint, events):
            exercise(sys.argv[1:], wire, endpoint, events)
    route = "one local WSL vLLM summary" if live else "synthetic loopback replies"
    print(f"Installed team retirement used {route}. Stop and both provider toggles kept the settled sibling and original Run; "
          "valid late SSE did not change text or usage, and cold reopen sent no model request.")
