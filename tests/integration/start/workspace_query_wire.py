"""Eight installed plugins. Synthetic by default. --live explicitly opts into local model forwarding."""
import argparse
from contextlib import closing
from hashlib import sha256
import http.client
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import tempfile

from loopback_audit import Audit, audit


TEXT = "search_workspace_text"
GLOB = "find_workspace_paths"
REGEX = "search_workspace_regex"
READ = "read_workspace_file"
PATTERN = "**/*.report.txt"
EXPRESSION = "LoomRegex[0-9]+"
NEEDLE = "LoomReadNeedle"
CODE = "81273564"
TOOLS = {"literal": (TEXT, {"query": NEEDLE}), "glob": (GLOB, {"pattern": PATTERN}),
         "regex": (REGEX, {"pattern": EXPRESSION, "include": PATTERN})}


def check(condition, message):
    if not condition:
        raise AssertionError(message)


def compact(value):
    return json.dumps(value, ensure_ascii=False, separators=(",", ":"), sort_keys=True).encode()


def digest(data):
    return sha256(data).hexdigest()


def load(path):
    return json.loads(path.read_bytes())


class Case:
    def __init__(self, root, name, model):
        self.root, self.name, self.model = root, name, model
        self.kind = "literal" if name.startswith("read") else name.split("-")[0]
        self.read = name.startswith("read")
        self.deny = ("read" if self.read else "search") if name.endswith("-deny") else ""
        self.rounds = 1 + int(self.deny != "search") + int(self.read and not self.deny)
        tool, args = TOOLS[self.kind]
        self.actions = [(tool, args)]
        self.prompt = f"Call {tool} exactly once using {compact(args).decode()}. Wait for the result. "
        self.assistants, self.results, self.errors = [], [], []
        self.measured, self.cold = None, False
        folder = root / "corpus/north"
        folder.mkdir(parents=True)
        other = root / "corpus/south"
        other.mkdir()
        (other / "secret.report.txt").write_bytes(f"PRIVATE_OTHER {NEEDLE} LoomRegex12345678\n".encode())
        (folder / "filtered.txt").write_bytes(b"PRIVATE_FILTERED LoomRegex22345678\n")
        self.protected = ["PRIVATE_", "filtered.txt", "south/", root.name]
        match = ""
        if self.kind == "glob":
            # Modification ordering, deliberately unlike lexical ordering.
            self.prompt += "List the relative filenames. Do not call a second tool."
            self.hits = []
            for i in range(24):
                filename = f"{24 - i:02}.report.txt"
                source = folder / filename
                last = f"PRIVATE_CONTENT_{i:02}"
                source.write_bytes(last.encode())
                changed = 1700000000 + i
                os.utime(source, (changed, changed))
                self.hits.append({"file": "north/" + filename, "modified_utc_ms": changed * 1000})
            self.protected += [row["file"] for row in self.hits[20:]]
        else:
            self.path = "north/sample.report.txt"
            if self.kind == "regex":
                self.prompt += "Report the first matching line and its path. Do not request a file read."
                lines = [f"🧪 LoomRegex{20000000 + i} selected" for i in range(24)]
                match = lines[-1].split()[1]
                self.hits = [dict(file=self.path, line=i, column=3, length=len(match), excerpt=line)
                             for i, line in enumerate(lines, 3)]
                self.protected += [line.split()[1] for line in lines[20:]]
                self.tail = "\n".join(lines) + "\n"
                last = lines[-1]
            else:
                last = NEEDLE + " selected"
                self.tail = f"{last}\nReceipt code: {CODE}\nUTF-8 proof: 🧪\n"
                self.hits = [dict(file=self.path, line=3, excerpt=last)]
                if self.read:
                    self.prompt += (f"Then call {READ} once on the exact relative path from the result. "
                                    'Only the second result contains the answer. Reply with the digits after "Receipt code:".')
                    self.actions.append((READ, {"file": self.path}))
                else:
                    self.prompt += "Cite the matching path and line without calling another tool."
            source = ("PRIVATE_PRECEDING\nNotebook\n" + self.tail).encode()
            (root / "corpus" / self.path).write_bytes(source)
            self.file_digest = digest(source)
        self.prompt = self.prompt.strip()
        self.path = self.hits[-1]["file"]
        self.extended = len(self.hits) > 20
        field = "paths" if self.kind == "glob" else "matches"
        self.expected = [{field: self.hits[:20], "truncated": self.extended, "skipped_files": 0}]
        if self.read:
            self.expected.append(dict(file=self.path, first_line=3, text=self.tail, truncated=True))
        request = dict(kind=self.kind, query=args.get("pattern", NEEDLE), include=args.get("include", ""),
                       deny=self.deny, read=self.read, extended=self.extended, prompt=self.prompt, file=self.path,
                       last=last, match=match)
        (root / "request.json").write_bytes(compact(request))

    def verify_packet(self, index, path, packet):
        check(not self.cold and index < 2 * self.rounds, "unexpected replay or post-denial request")
        round_index = index // 2
        if index % 2 == 0:
            check(path == "/tokenize" and packet.pop("add_generation_prompt") is True and
                  packet.pop("return_token_strs") is False and "stream" not in packet and "stream_options" not in packet,
                  "missing token measurement")
            packet.update(stream=True, stream_options={"include_usage": True})
            self.measured = packet
        else:
            check(path == "/v1/chat/completions" and packet == self.measured, "generation differs from measurement")
        encoded = compact(packet).decode()
        check(all(secret not in encoded for secret in self.protected), "scope or local-only result leaked")
        if round_index < 2:
            check(CODE not in encoded and "UTF-8 proof" not in encoded, "original was read before approval")
        if not round_index:
            check(all(row["file"] not in encoded for row in self.hits), "early file path")
        messages = packet["messages"]
        check(len(messages) == 2 + 2 * round_index and set(messages[0]) == {"role", "content"} and
              messages[0]["role"] == "system" and messages[1] == {"role": "user", "content": self.prompt},
              "unexpected user message or history")
        expected = dict(model=self.model, messages=messages, stream=True, stream_options={"include_usage": True})
        fields = [{TEXT: ["query"], GLOB: ["pattern"], REGEX: ["pattern", "include"]}, {READ: ["file"]}, {}][round_index]
        if fields:
            expected["tools"] = packet["tools"]
            for tool in packet["tools"]:
                name = tool["function"]["name"]
                schema = tool["function"]["parameters"]
                names = fields.pop(name)
                check(tool["type"] == "function" and schema["type"] == "object" and
                      schema["required"] == names[:1] and schema["additionalProperties"] is False and
                      set(schema["properties"]) == set(names) and
                      all(f["type"] == "string" for f in schema["properties"].values()), "unexpected tool schema")
        check(not fields and packet == expected, "unexpected tool or request fields")
        for i, phase in enumerate(("search", "read")):
            marker = self.root / f"{phase}.json"
            if i >= round_index:
                check(not marker.exists(), "tool approval was consumed before the model proposed it")
                continue
            check(load(marker)["allow"] is True, "unapproved data in model request")
            assistant = self.assistants[i]
            body = compact(self.expected[i])
            result = {"role": "tool", "tool_call_id": assistant["tool_calls"][0]["id"], "content": body.decode()}
            check(len(body) <= 4096 and messages[2+2*i:4+2*i] == [assistant, result],
                  "tool body, identifier or assistant changed")
            if len(self.results) == i:
                self.results.append(body)

    def synthetic(self, index):
        if index % 2 == 0:
            return compact({"count": 180, "max_model_len": 8192})
        step = index // 2
        delta = {"role": "assistant", "content": CODE if self.read else "verified"}
        finish = "stop"
        if step < len(self.actions):
            name, args = self.actions[step]
            call = {"index": 0, "id": f"wire-{self.name}-{step}", "type": "function",
                    "function": {"name": name, "arguments": compact(args).decode()}}
            delta.update(content="", tool_calls=[call])
            finish = "tool_calls"
        answer = {"choices": [{"index": 0, "delta": delta, "finish_reason": finish}]}
        usage = {"choices": [], "usage": {"prompt_tokens": 180, "completion_tokens": 9, "total_tokens": 189}}
        return b"data: " + compact(answer) + b"\n\ndata: " + compact(usage) + b"\n\ndata: [DONE]\n\n"

    def inspect_reply(self, index, raw):
        if index % 2 == 0:
            return
        fragments, calls = [], {}
        for line in raw.splitlines():
            if not line.startswith(b"data:") or line[5:].strip() == b"[DONE]":
                continue
            for choice in json.loads(line[5:]).get("choices", []):
                check(choice.get("index", 0) == 0, "multiple choices")
                delta = choice["delta"]
                fragments.append(delta.get("content") or "")
                for part in delta.get("tool_calls") or []:
                    call = calls.setdefault(part["index"], {"id": "", "type": "function",
                                                             "function": {"name": "", "arguments": ""}})
                    call["id"] += part.get("id") or ""
                    for field in ("name", "arguments"):
                        call["function"][field] += (part.get("function") or {}).get(field) or ""
        step = index // 2
        if step < len(self.actions):
            tool, args = self.actions[step]
            check(list(calls) == [0] and calls[0]["id"] and calls[0]["function"]["name"] == tool and
                  json.loads(calls[0]["function"]["arguments"]) == args, f"unexpected {tool} proposal")
            self.assistants.append(dict(role="assistant", content="".join(fragments), tool_calls=[calls[0]]))
        else:
            check(not calls and "".join(fragments).strip(), "missing final answer or unexpected extra tools")


class Handler(Audit):
    def do_POST(self):
        server = self.server
        case = server.permitted
        index = len(server.events)
        server.events.append(False)
        try:
            check(not self.headers.get("Authorization"), "expected a credential-free test endpoint")
            payload = self.rfile.read(int(self.headers["Content-Length"]))
            case.verify_packet(index, self.path, json.loads(payload))
            if server.upstream:
                with closing(http.client.HTTPConnection("127.0.0.1", server.upstream, timeout=75)) as connection:
                    connection.request("POST", self.path, payload, {"Content-Type": "application/json"})
                    response = connection.getresponse()
                    check(response.status == 200, "loopback model failed")
                    body = response.read()
            else:
                body = case.synthetic(index)
            case.inspect_reply(index, body)
            server.events[index] = True
        except Exception as error:
            case.errors.append(str(error))
            self.send_error(400, "Unexpected request or response in workspace audit")
            return
        self.send_response(200)
        self.send_header("Content-Type", "application/json" if index % 2 == 0 else "text/event-stream")
        self.end_headers()
        self.wfile.write(body)


def verify_records(case, endpoint):
    root = case.root
    with closing(sqlite3.connect((root / "history/history.sqlite3").as_uri() + "?mode=ro", uri=True)) as db:
        run, = db.execute("""SELECT r.id,r.status,r.text,t.mode,t.preset,t.prompt,t.model,t.endpoint
                             FROM runs r JOIN tasks t ON t.id=r.task""").fetchall()
        owner, = db.execute("SELECT id,root_path,root_identity FROM workspaces").fetchall()
        events = db.execute("SELECT kind,update_id,text FROM events WHERE run=? ORDER BY seq", (run[0],)).fetchall()
        check(not db.execute("SELECT COUNT(*) FROM materials").fetchone()[0], "query created materials")
    check(run[3:] == ("agent", "workspace-search", case.prompt, case.model, endpoint) and
          run[1] == ("cancelled" if case.deny else "completed") and
          Path(owner[1]).resolve() == (root / "corpus").resolve(), "unexpected run outcome or workspace")
    if not case.deny:
        check(run[2].strip() and (not case.read or CODE in run[2]), "missing approved answer")
    scope = digest(compact([*owner, "north"]))
    journal = [load(path) for path in sorted((root / "journal").glob("*.json"))]
    check(len(journal) == len(case.actions) == len(case.assistants), "wrong receipt count")
    approvals = [item for item in events if item[0] in ("approval_requested", "decision_allowed", "decision_denied")]
    check(len(approvals) == 2 * len(journal), "not exactly one approval and decision per tool")
    for i, (tool, args) in enumerate(case.actions):
        phase = "read" if i else "search"
        approved = phase != case.deny
        marker = load(root / f"{phase}.json")
        row, = [record for record in journal if record["name"] == tool]
        check(marker == dict(run=run[0], workspace=owner[0], action=row["action"], allow=approved) and
              row["run"] == run[0] and row["wireCallId"] == case.assistants[i]["tool_calls"][0]["id"] and
              row["generation"] and row["harnessApproved"] is approved and row["ownerCheckout"] is approved and
              row["status"] == ("completed" if approved else "denied"), "receipt identity or checkout mismatch")
        request, decision = approvals[2*i:2*i+2]
        summary = request[2]
        check(request[:2] == ("approval_requested", marker["action"]) and
              decision == ("decision_allowed" if approved else "decision_denied",
                           "session.decision/" + marker["action"], summary) and
              all(fragment in summary for fragment in (endpoint, case.model, "north", *args.values())),
              "saved approval and user decision changed scope or order")
        if i == 0:
            check(row["scopeSha256"] == scope, "wrong approved scope")
            if tool != TEXT:
                check(row["querySha256"] == digest(compact([tool, args["pattern"], args.get("include", "")])),
                      "query receipt changed pattern or filter")
        else:
            check(row["action"] != load(root / "search.json")["action"] and
                  row["selectionSha256"] == digest(compact([scope, case.path, case.file_digest, 3])),
                  "read approval did not bind the selected path, file digest and line")
            check(row.get("fileSha256") == (case.file_digest if approved else None), "unexpected original checkout")
        if approved:
            check(row["resultSha256"] == digest(case.results[i]), "receipt does not attest the model projection")
        else:
            check("resultSha256" not in row, "denied tool retained a result")
    check([text for kind, _, text in events if kind == "completed"] == ([] if case.deny else [run[2]]),
          "completion event differs from the public answer")
    check(not any(kind in ("skill_activated", "workspace_read_artifact") for kind, _, _ in events),
          "unexpected automatic skill or original retention")
    # The public final answer may quote approved text. Receipts and approval events may not.
    check(not any(text in compact([journal, events]).decode() for text in case.protected),
          "private source or local-only match was copied into history")
    metadata = compact([journal, [item for item in events if item[0] != "completed"]]).decode()
    check(not any(text in metadata for text in ["UTF-8 proof", CODE] +
                  [row["excerpt"] for row in case.hits if "excerpt" in row]),
          "raw text was copied into a receipt or metadata event")
    records = [(kind, json.loads(text)) for kind, key, text in events if not key and
               kind in ("workspace_search_result", "workspace_search_artifact")]
    paths = list((root / "journal/workspace-search-artifacts").glob("*.json"))
    retained = b""
    if case.deny:
        check(not records and not paths, "denied task published a result")
    else:
        request = load(root / "request.json")
        full_hits = case.hits if case.kind == "glob" else [dict(hit, sha256=case.file_digest) for hit in case.hits]
        hits = [{k: v for k, v in hit.items() if k not in ("excerpt", "modified_utc_ms")} for hit in full_hits[:20]]
        meta = dict(workspace=owner[0], directory="north", scope_sha256=scope, query=request["query"],
                    hits=hits, truncated=case.extended, skipped_files=0, version=1)
        if case.kind != "literal":
            meta.update(version=2, kind=case.kind, include=request["include"])
        check(len(records) == 1 + int(case.extended) and dict(records)["workspace_search_result"] == meta,
              "durable card lost path, line, UTF-16 column or matched length")
        if case.extended:
            pointer = dict(records)["workspace_search_artifact"]
            full = dict(kind=case.kind, truncated=False, skipped_files=0, hits=full_hits)
            identity = dict(version=1, id=pointer["id"], action_id=load(root / "search.json")["action"],
                            scope_sha256=scope, projection_sha256=digest(case.results[0]), sha256=digest(compact(full)))
            check(pointer == dict(identity, owner_sha256=pointer["owner_sha256"]), "wrong search artifact binding")
            path, = paths
            retained = path.read_bytes()
            check(retained == compact(dict(identity, run_id=run[0], body=full)), "local artifact payload changed")
        else:
            check(not paths, "unexpected extra search result")
    return run, events, journal, retained


def run(args):
    model, port = args.live or ("synthetic-query", 0)
    if args.live:
        check(0 < int(port) < 65536, "invalid local model port")
    for name in ("read", "read-deny", "literal", "literal-deny", "glob-deny", "regex-deny", "glob", "regex"):
        with tempfile.TemporaryDirectory(prefix="loom-wq-") as trial:
            case = Case(Path(trial), name, model)
            with audit(port, case, 2 * case.rounds, Handler) as local:
                endpoint = f"http://127.0.0.1:{local}/v1/chat/completions"
                for stage in ("--workspace-query", "--workspace-query-reopen"):
                    case.cold = stage.endswith("-reopen")
                    try:
                        subprocess.run([args.exe, args.runtime, args.packages, stage, model, str(local), trial],
                                       check=True, timeout=180 if args.live else 45)
                        check(not case.errors, "unexpected loopback requests")
                        saved = verify_records(case, endpoint)
                        if case.cold:
                            check(saved == previous, "reopening rewrote history, receipt or artifact")
                        previous = saved
                    except Exception as error:
                        raise RuntimeError(f"{name} {stage}, audit {case.errors}") from error
            print(f"{name}: {case.rounds} measured calls, {len(case.actions)} receipts, cold open verified", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("exe")
    parser.add_argument("runtime")
    parser.add_argument("packages")
    parser.add_argument("--live", nargs=2, metavar=("MODEL", "PORT"))
    run(parser.parse_args())
