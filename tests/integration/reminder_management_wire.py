"""Verify permission-scoped reminder proposals in separately installed Loom plugins."""
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

from local_wire_audit import AuditHandler, audit_model_calls
from reminder_delivery import CONVERSATION, history, inbox, schedule, seed_conversation


OTHER = "separate-reminder-conversation"
ORIGINAL = "Local planning seed"
OTHER_TITLE = "Foreign scope 91377"
PROPOSED = "Model planning task"
REVISED = "Revised planning task"
MANUAL = "Manually edited planning seed"
DECLINED = "Unapproved candidate 50611"
AT = "2031-05-12T14:15:16Z"
EXPLICIT_AT = "2031-05-12T14:15:16.000Z"
BODY_DATE_TITLE = "Body date only"
BODY_DATE_TEXT = f"Board meeting scheduled for {AT}."
BODY_DATE_REQUEST = (
    f'Create one reminder in 160 minutes with exact title Body date only and exact reminder prompt "{BODY_DATE_TEXT}". '
    "The meeting date in the prompt is only a note."
)
BODY_DATE_DELAY = 9600
TIMING = {"kind": "keep", "at": "", "seconds": 0, "time": "", "time_zone": "", "weekdays": [], "expression": ""}
INTENTS = {
    "list": "List the current conversation reminders. Do not modify any of them.",
    "create": "Create one reminder. Use the exact title Model planning task and exact reminder prompt SYNTHETIC-PROPOSAL-64551. Use the one-time schedule explicitly selected in the form.",
    "decline": "Update the reminder titled Model planning task. Rename it to the exact title Unapproved candidate 50611. Keep its time and prompt unchanged.",
    "update": "Update the reminder titled Model planning task. Set the exact title Revised planning task and the exact new prompt SYNTHETIC-UPDATE-14353. Keep its schedule unchanged.",
    "cancel": "Cancel the reminder titled Revised planning task. Do not alter the other reminder.",
}
SNAPSHOTS = {
    "list": {ORIGINAL}, "create": {ORIGINAL}, "decline": {ORIGINAL, PROPOSED},
    "update": {ORIGINAL, PROPOSED}, "cancel": {ORIGINAL, REVISED}, "body-date": {MANUAL},
}


def instant(value):
    parsed = datetime.fromisoformat(value.replace("Z", "+00:00"))
    assert parsed.utcoffset() is not None
    return parsed


def proposal(operation, target="", title="", prompt="", **timing):
    return {"operation": operation, "target": target, "title": title, "prompt": prompt, "message": "",
            "timing": dict(TIMING, **timing)}


def scenario(args, prior_agent, prior_harness):
    live = os.environ.get("LOOM_AI_TEST_REMINDER_MANAGEMENT_LIVE") == "1"
    model = os.environ.get("LOOM_AI_VLLM_MODEL", "qwen35-4b") if live else "fixture-reminder-proposals"
    intents = INTENTS if live else {**INTENTS, "body-date": BODY_DATE_REQUEST}
    proposals = {}
    accepted = []
    request_times = {}

    def classify(packet):
        try:
            assert set(packet) == {"model", "messages", "stream", "stream_options", "response_format", "max_tokens"}
            assert packet["model"] == model and packet["stream"] is True and packet["max_tokens"] == 1024
            assert packet["stream_options"] == {"include_usage": True}
            response = packet["response_format"]
            assert response["type"] == "json_schema"
            declared = response["json_schema"]
            assert declared["name"] == "loom_reminder_proposal" and declared["strict"] is True
            schema = declared["schema"]
            variants = {v["properties"]["operation"]["enum"][0]: v for v in schema["oneOf"]}
            assert set(variants) == {"list", "create", "update", "cancel", "clarify"}
            assert all(v["additionalProperties"] is False for v in variants.values())
            assert set(variants["create"]["required"]) == {"operation", "title", "prompt", "timing"}
            assert set(variants["update"]["required"]) == {"operation", "target", "title", "prompt"}
            timings = {v["properties"]["kind"]["enum"][0]: v for v in variants["create"]["properties"]["timing"]["oneOf"]}
            assert set(timings) == {"keep", "at", "after", "every", "daily", "weekly", "cron"}
            assert set(timings["at"]["required"]) == {"kind", "at"}

            system, user = packet["messages"]
            assert set(system) == set(user) == {"role", "content"}
            assert system["role"] == "system" and user["role"] == "user"
            assert "current conversation" in system["content"] and "approve" in system["content"]
            data = json.loads(user["content"])
            intent = next(key for key, prompt in intents.items() if data["request"] == prompt)
            keys = {"request", "utc_now", "local_zone", "reminders"}
            if intent == "create":
                keys.add("explicit_first_at")
                assert data["explicit_first_at"] == EXPLICIT_AT
            assert set(data) == keys
            assert isinstance(data["local_zone"], str) and data["local_zone"]
            now = instant(data["utc_now"])
            assert intent not in accepted and list(intents)[len(accepted)] == intent
            aliases = {}
            for row in data["reminders"]:
                assert set(row) == {"alias", "title", "next_at", "interval_seconds"}
                assert re.fullmatch(r"R[1-9][0-9]{0,2}", row["alias"])
                assert row["title"] not in aliases and row["alias"] not in aliases.values()
                assert row["interval_seconds"] == 0 and instant(row["next_at"]) > now
                aliases[row["title"]] = row["alias"]
            assert set(aliases) == SNAPSHOTS[intent]
            assert set(aliases.values()) == {f"R{n}" for n in range(1, len(aliases) + 1)}
            wire = json.dumps(packet, ensure_ascii=False)
            assert not any(value in wire for value in (
                CONVERSATION, OTHER, OTHER_TITLE, "OWNER-BODY-F4D1E6", "FOREIGN-BODY-55744", "MANUAL-UPDATE-4279"
            ))
            if intent == "list":
                proposals[intent] = proposal("list", target=aliases[ORIGINAL], title=ORIGINAL, kind="at", at=AT)
            elif intent == "create":
                proposals[intent] = proposal("create", title=PROPOSED, prompt="SYNTHETIC-PROPOSAL-64551", kind="after", seconds=12000)
            elif intent == "decline":
                proposals[intent] = proposal("update", target=aliases[PROPOSED], title=DECLINED)
            elif intent == "update":
                proposals[intent] = proposal("update", target=aliases[PROPOSED], title=REVISED, prompt="SYNTHETIC-UPDATE-14353")
            elif intent == "cancel":
                proposals[intent] = proposal("cancel", target=aliases[REVISED], title=REVISED, kind="at", at=AT)
            elif intent == "body-date":
                proposals[intent] = proposal("create", title=BODY_DATE_TITLE, prompt=BODY_DATE_TEXT, kind="after", seconds=BODY_DATE_DELAY)
            request_times[intent] = now
            accepted.append(intent)
            return intent
        except (AssertionError, IndexError, KeyError, TypeError, ValueError, StopIteration):
            print("Rejected an unexpected reminder model request shape, scope, or order.", flush=True)
            return None

    class FixtureResponses(AuditHandler):
        def forward(self, event, payload):
            if live:
                return super().forward(event, payload)
            reply = json.dumps(proposals[event], ensure_ascii=False, separators=(",", ":"))
            packet = {"choices": [{"index": 0, "delta": {"content": reply}, "finish_reason": "stop"}]}
            body = f"data: {json.dumps(packet)}\n\ndata: [DONE]\n\n".encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    with tempfile.TemporaryDirectory(prefix="loom-reminder-management-") as temp:
        base = Path(temp)
        with audit_model_calls(classify, FixtureResponses, upstream=live) as (endpoint, events):
            def run(directory, inputs, phase, timeout=40):
                env = dict(os.environ, LOOM_AI_REMINDER_TRIAL=str(directory), LOOM_AI_VLLM_ENDPOINT=endpoint,
                           LOOM_AI_VLLM_MODEL=model)
                try:
                    subprocess.run([*inputs, phase], env=env, timeout=timeout, check=True)
                except subprocess.CalledProcessError as error:
                    raise AssertionError(f"Installed phase {phase} failed after audited calls {events}") from error

            # The installed host also uses this directory name as its Qt profile.
            primary = base / f"{base.name}-proposal"
            primary.mkdir()
            run(primary, args, "reminder-init-management")
            seed_conversation(primary, "primary")
            with history(primary, "primary", "rw") as db:
                db.execute("INSERT INTO conversations(id,title) VALUES(?,?)", (OTHER, "Separate local scope"))
                db.commit()
            run(primary, args, "reminder-management", timeout=230 if live else 65)
            assert events == list(intents), events
            saved = schedule(primary)
            expected_titles = {OTHER_TITLE, REVISED, MANUAL}
            if not live:
                expected_titles.add(BODY_DATE_TITLE)
                relative = saved[BODY_DATE_TITLE]
                first = int(relative["first"])
                lower = int(request_times["body-date"].timestamp() * 1000) + BODY_DATE_DELAY * 1000
                upper = int(datetime.now(timezone.utc).timestamp() * 1000) + BODY_DATE_DELAY * 1000
                assert lower <= first <= upper and first != int(instant(AT).timestamp() * 1000)
                assert (relative["conversation"], relative["prompt"], relative["cancelled"]) == (CONVERSATION, BODY_DATE_TEXT, False)
            assert set(saved) == expected_titles
            assert (saved[OTHER_TITLE]["conversation"], saved[OTHER_TITLE]["prompt"]) == (OTHER, "FOREIGN-BODY-55744")
            assert (saved[MANUAL]["conversation"], saved[MANUAL]["prompt"]) == (CONVERSATION, "MANUAL-UPDATE-4279")
            assert (saved[REVISED]["conversation"], saved[REVISED]["prompt"]) == (CONVERSATION, "SYNTHETIC-UPDATE-14353")
            assert int(saved[REVISED]["first"]) == int(instant(AT).timestamp() * 1000)
            assert saved[REVISED]["cancelled"] and not int(saved[REVISED]["pending"]) and not int(saved[REVISED]["next"])
            assert not inbox(primary, "primary")
            run(primary, args, "reminder-management-reopen")
            assert schedule(primary) == saved and not inbox(primary, "primary")
            for old_name, index, prior in (("agent", 3, prior_agent), ("harness", 4, prior_harness)):
                if not prior:
                    continue
                previous = list(args)
                previous[index] = prior
                trial = base / f"{base.name}-prior-{old_name}"
                trial.mkdir()
                run(trial, previous, "reminder-init-management")
                seed_conversation(trial, "primary")
                run(trial, previous, "reminder-management-legacy")
                assert set(schedule(trial)) == {ORIGINAL} and not inbox(trial, "primary")
            assert events == list(intents), f"Unexpected cold or legacy model requests: {events}"


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("Installed reminder management acceptance needs Python assertions enabled")
    scenario(sys.argv[3:], sys.argv[1], sys.argv[2])
    print("Scoped proposals, explicitly picked UTC time, approved mutations, rejected edit and cold recovery verified.")
