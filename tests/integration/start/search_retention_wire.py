"""Eight installed plugins. No upstream model. Compare a 20-hit wire projection with 24 local hits."""
from contextlib import closing
import hashlib
import json
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile

from loopback_audit import Audit, audit


def require(value, reason):
    if not value:
        raise AssertionError(reason)


def compact(value):
    return json.dumps(value, sort_keys=True, ensure_ascii=False, separators=(",", ":")).encode()


def digest(data):
    return hashlib.sha256(data).hexdigest()


TOOL = "search_workspace_text"
WIRE = "ordinary-search-call"
NEEDLE = "LoomLiteralNeedle"
PROMPT = f'Call {TOOL} once with query "{NEEDLE}". Then answer verified without opening any file.'
SOURCE = "north/entry.txt"
LINES = [f"{NEEDLE} entry {i:02}" for i in range(1, 25)]
CORPUS = ("UNMATCHED_HEADER\nNotebook\n" + "\n".join(LINES) + "\n").encode()
HITS = [{"file": SOURCE, "line": i, "excerpt": text} for i, text in enumerate(LINES, 3)]
PROJECTED = compact({"matches": HITS[:20], "truncated": True, "skipped_files": 0})
FULL = {"kind": "literal", "truncated": False, "skipped_files": 0,
        "hits": [dict(hit, sha256=digest(CORPUS)) for hit in HITS]}
CALL = {"id": WIRE, "type": "function", "function": {"name": TOOL, "arguments": compact({"query": NEEDLE}).decode()}}
ASSISTANT = {"role": "assistant", "content": "", "tool_calls": [CALL]}


class Probe:
    def __init__(self, root, model):
        self.root, self.model = root, model
        self.events, self.errors = [], []
        self.stages = ["measure-search", "search", "measure-report", "report"]
        self.measured = None
        (root / "corpus/north").mkdir(parents=True)
        (root / "corpus/south").mkdir()
        (root / "corpus" / SOURCE).write_bytes(CORPUS)
        (root / "corpus/south/entry.txt").write_bytes(f"{NEEDLE} PRIVATE_SOUTH\n".encode())
        (root / "request.json").write_bytes(compact({"prompt": PROMPT, "needle": NEEDLE, "last": LINES[-1]}))

    def permitted(self, index, path, packet):
        try:
            require(self.stage == "approve" and index == len(self.events) < len(self.stages),
                    "Unexpected generation or replay")
            phase = self.stages[index]
            if phase.startswith("measure-"):
                require(path == "/tokenize" and packet.pop("add_generation_prompt") is True
                        and packet.pop("return_token_strs") is False and "stream" not in packet
                        and "stream_options" not in packet, "Unexpected measurement")
                packet.update(stream=True, stream_options={"include_usage": True})
                self.measured = packet
            else:
                require(path == "/v1/chat/completions" and packet == self.measured, "Generation differs from measurement")
            messages, tools = packet["messages"], packet["tools"]
            require(packet == dict(model=self.model, stream=True, stream_options={"include_usage": True},
                                   messages=messages, tools=tools), "Unexpected request fields")
            require(messages[0]["role"] == "system" and messages[1] == {"role": "user", "content": PROMPT},
                    "Wrong search prompt")
            wire = compact(packet).decode()
            require(all(text not in wire for text in (*LINES[20:], self.root.name, "UNMATCHED_HEADER", "PRIVATE_SOUTH",
                                                       "south/entry.txt")), "Extended results left the approved scope")
            names = [tool["function"]["name"] for tool in tools]
            if phase.endswith("search"):
                require(len(messages) == 2 and SOURCE not in wire and not (self.root / "approved.json").exists()
                        and sorted(names) == sorted([TOOL, "find_workspace_paths", "search_workspace_regex"]),
                        f"Unexpected ordinary search request or early results, offered {names}")
            else:
                require((self.root / "approved.json").exists() and names == ["read_workspace_file"] and
                        messages[2:] == [ASSISTANT, {"role": "tool", "tool_call_id": WIRE, "content": PROJECTED.decode()}]
                        and len(PROJECTED) <= 4096, "Unapproved, changed or unbounded tool result")
            self.events.append(phase)
            return True
        except Exception as error:
            self.errors.append(str(error))
            return False


class Synthetic(Audit):
    def do_POST(self):
        server = self.server
        index = len(server.events)
        server.events.append(False)
        packet = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        if self.headers.get("Authorization") or not server.permitted(index, self.path, packet):
            self.send_error(400, "Unexpected search request")
            return
        server.events[index] = True
        self.send_response(200)
        if self.path == "/tokenize":
            self.send_header("Content-Type", "application/json")
            self.end_headers()
            self.wfile.write(compact({"count": 150, "max_model_len": 4096}))
            return
        delta = dict(ASSISTANT, tool_calls=[dict(CALL, index=0)]) if index == 1 else {
            "role": "assistant", "content": "verified"}
        answer = {"choices": [{"index": 0, "delta": delta, "finish_reason": "tool_calls" if index == 1 else "stop"}]}
        usage = {"choices": [], "usage": {"prompt_tokens": 150, "completion_tokens": 17, "total_tokens": 167}}
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()
        self.wfile.write(b"data: " + compact(answer) + b"\n\ndata: " + compact(usage) + b"\n\ndata: [DONE]\n\n")


def validate(root, model, endpoint):
    approval = json.loads((root / "approved.json").read_bytes())
    journal, = [json.loads(path.read_bytes()) for path in (root / "journal").glob("*.json")]
    uri = (root / "history/history.sqlite3").as_uri() + "?mode=ro"
    with closing(sqlite3.connect(uri, uri=True)) as db:
        run, = db.execute("""SELECT r.id,r.status,r.text,t.mode,t.preset,t.prompt,t.model,t.endpoint
                             FROM runs r JOIN tasks t ON t.id=r.task""").fetchall()
        owner, = db.execute("SELECT id,root_path,root_identity FROM workspaces").fetchall()
        events = db.execute("SELECT kind,update_id,text FROM events WHERE run=? ORDER BY seq", (run[0],)).fetchall()
        require(not db.execute("SELECT COUNT(*) FROM materials").fetchone()[0], "Search created a material")
    scope = digest(compact([*owner, "north"]))
    require(run == (approval["run"], "completed", "verified", "agent", "workspace-search", PROMPT, model, endpoint)
            and owner[0] == approval["workspace"] and Path(owner[1]).resolve() == (root / "corpus").resolve(),
            "Expected one ordinary literal search")
    require(journal["run"] == run[0] and journal["action"] == approval["action"] and journal["name"] == TOOL
            and journal["wireCallId"] == WIRE and journal["status"] == "completed" and journal["ownerCheckout"]
            and journal["harnessApproved"] and journal["scopeSha256"] == scope
            and journal["resultSha256"] == digest(PROJECTED), "Receipt did not bind the exact projection")
    require(not any(kind in ("skill_activated", "workspace_read_artifact") or
                    any(item in text for item in (*LINES, "PRIVATE_SOUTH", "UNMATCHED_HEADER"))
                    for kind, _, text in events), "Unexpected skill, read or excerpt in conversation history")
    records = [(kind, json.loads(text)) for kind, key, text in events if not key and kind.startswith("workspace_search_")]
    require(len(records) == 2, "Expected one compact result and one artifact reference")
    metadata = dict(records)
    hits = [{k: v for k, v in item.items() if k != "excerpt"} for item in FULL["hits"][:20]]
    require(metadata["workspace_search_result"] == dict(version=1, workspace=owner[0], directory="north",
            scope_sha256=scope, query=NEEDLE, hits=hits, truncated=True, skipped_files=0), "Wrong stored projection")
    pointer = metadata["workspace_search_artifact"]
    identity = dict(version=1, id=pointer["id"], action_id=approval["action"], scope_sha256=scope,
                    projection_sha256=digest(PROJECTED), sha256=digest(compact(FULL)))
    require(pointer == dict(identity, owner_sha256=pointer["owner_sha256"]), "Artifact binding mismatch")
    path, = (root / "journal/workspace-search-artifacts").glob("*.json")
    expected = dict(identity, run_id=run[0], body=FULL)
    require(path.read_bytes() == compact(expected), "Local artifact failed verification")
    return run, events, journal, path


def run(exe, runtime, packages, model, unused_port):
    with tempfile.TemporaryDirectory(prefix="loom-match-") as trial:
        root = Path(trial)
        probe = Probe(root, model)
        with audit(0, probe.permitted, len(probe.stages), Synthetic) as local:
            endpoint = f"http://127.0.0.1:{local}/v1/chat/completions"
            for stage in ("approve", "reopen", "corrupt"):
                probe.stage = stage
                if stage == "corrupt":
                    path = previous[-1]
                    data = json.loads(path.read_bytes())
                    data["body"]["hits"][-1]["excerpt"] = "forged"
                    path.write_bytes(compact(data))
                try:
                    subprocess.run([exe, runtime, packages, "--search-retention-" + stage, model, str(local), trial],
                                   check=True, timeout=60)
                except subprocess.SubprocessError as error:
                    raise RuntimeError(f"{stage}: {probe.events}, audit: {probe.errors}") from error
                require(probe.events == probe.stages and not probe.errors, "Unexpected wire activity")
                if stage == "corrupt":
                    require(path.read_bytes() == compact(data), "Invalid artifact was regenerated")
                    continue
                current = validate(root, model, endpoint)
                if stage == "reopen":
                    require(current == previous, "Cold open changed the authorization or search")
                previous = current
    print("Ordinary literal search sent 20 hits. Files opened hit 24 after restart. Tampering left 20 safe rows.")


if __name__ == "__main__":
    run(*sys.argv[1:])
