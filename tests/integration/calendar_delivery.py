"""Verify real calendar reminders across an installed Harness upgrade and cold processes."""
from datetime import datetime, timedelta, timezone
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

from local_wire_audit import audit_model_calls
from reminder_delivery import CONVERSATION, inbox, schedule, seed_conversation


def make_rules():
    # These IANA zones have fixed offsets throughout the fixture. The expected
    # local times are computed independently of Qt and of the Harness scheduler.
    zone, offset = "Asia/Colombo", timedelta(hours=5, minutes=30)
    if datetime.now().astimezone().utcoffset() == offset:
        zone, offset = "Australia/Darwin", timedelta(hours=9, minutes=30)
    tz = timezone(offset)
    due = datetime.fromtimestamp(((int(time.time()) + 25) // 60 + 1) * 60, tz)
    daily = due + timedelta(hours=4)
    weekly = (due + timedelta(days=2)).replace(hour=10, minute=7)
    days = sorted({weekly.isoweekday(), (weekly + timedelta(days=2)).isoweekday()})
    day_names = "、".join("周" + "一二三四五六日"[day - 1] for day in days)

    def rule(kind, title, local, label):
        return dict(kind=kind, title=title, prompt="核对日程：" + title, zone=zone, label=label,
                    local=local.strftime("%Y-%m-%d %H:%M"), epoch=str(int(local.timestamp()) * 1000),
                    clock=local.strftime("%H:%M"))

    expression = f"{due.minute} {due.hour} * * *"
    return [rule("daily", "每日归档", daily, "每日 " + daily.strftime("%H:%M")),
            dict(rule("weekly", "每周核对", weekly, f"每周 {day_names} {weekly:%H:%M}"), days=days),
            dict(rule("cron", "整分投递", due, "Cron " + expression), expression=expression,
                 following=(due + timedelta(days=1)).strftime("%Y-%m-%d %H:%M"))]


def verify_calendar(root, old_harness, args, env):
    def phase(name, inputs=args):
        subprocess.run([*inputs, name], env=env, timeout=45, check=True)

    previous = list(args)
    previous[4] = old_harness
    phase("reminder-init", previous)
    seed_conversation(root, "primary")
    phase("calendar-old")
    rules = make_rules()
    (root / "calendar.json").write_text(json.dumps(rules, ensure_ascii=False), encoding="utf-8")
    phase("calendar-create")
    saved = schedule(root)
    if len(saved) != len(rules):
        raise AssertionError("expected exactly three durable calendar reminders")
    for rule in rules:
        entry = saved[rule["title"]]
        if int(entry["next"]) != int(rule["epoch"]) or not entry["id"] or entry["cancelled"]:
            raise AssertionError(f"wrong first UTC occurrence or identity for {rule['kind']}: {entry}")
    phase("calendar-reopen")
    if schedule(root) != saved or inbox(root, "primary"):
        raise AssertionError("cold reopening changed a rule before the first occurrence")

    daily, weekly, cron = rules
    due = int(cron["epoch"])
    remaining = due / 1000 - time.time()
    if not 0 < remaining < 90:
        raise AssertionError(f"workbench did not stop before the real Cron deadline: {remaining:.2f}s")
    time.sleep(remaining + 0.25)
    phase("calendar-deliver")
    final = schedule(root)
    expected = [(saved[cron["title"]]["id"], due, CONVERSATION, cron["title"], cron["prompt"])]
    cancelled, delivered = final[weekly["title"]], final[cron["title"]]
    if (inbox(root, "primary") != expected or final[daily["title"]] != saved[daily["title"]]
            or cancelled["id"] != saved[weekly["title"]]["id"] or not cancelled["cancelled"]
            or int(cancelled["next"]) or int(cancelled["pending"]) or int(cancelled["ack"])
            or int(delivered["pending"]) or int(delivered["ack"]) != due
            or int(delivered["next"]) != due + 86_400_000):
        raise AssertionError("delivery, next recurrence or cancellation did not persist as expected")
    phase("calendar-final")
    if inbox(root, "primary") != expected or schedule(root) != final:
        raise AssertionError("reopening after cancellation changed the schedule or duplicated the occurrence")
    return cron


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="loom-calendar-") as temp, audit_model_calls(lambda _: None) as (endpoint, events):
        env = dict(os.environ, LOOM_AI_REMINDER_TRIAL=temp, LOOM_AI_VLLM_ENDPOINT=endpoint)
        cron = verify_calendar(Path(temp), sys.argv[1], sys.argv[2:], env)
        if events:
            raise AssertionError(f"calendar emitted {len(events)} model requests")
    print(f"Daily and weekly schedules restored, Cron delivered {cron['local']} {cron['zone']} once, "
          f"next {cron['following']}, weekly cancellation restored. Zero model calls.")
