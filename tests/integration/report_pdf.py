"""Exercise installed standalone report export against cold, synthetic history."""
import contextlib
import hashlib
import os
from pathlib import Path
import re
import sqlite3
import subprocess
import sys
import tempfile

from local_wire_audit import RejectModelTraffic, audit_model_calls


REPORT_TITLE = "项目实测报告"
REPORT_TAIL = "最后一节 完成核对"
REFERENCE_NAME = "工作记录.txt"
PRIVATE_REFERENCE_BODY = b"PDF-PRIVATE-REFERENCE-BODY"
PDF_FILES = {
    "report-unicode-multipage.pdf": 2,
    "report-second-conversation.pdf": 1,
    "report-delegated.pdf": 1,
    "report-deliverable.pdf": 1,
    "report-reopened.pdf": 2,
}
MARKDOWN = "report-unicode-multipage.md"


def history(root, mode):
    uri = (root / "history" / "history.sqlite3").as_uri()
    return contextlib.closing(sqlite3.connect(uri + "?mode=" + mode, uri=True))


def add_report(db, conversation, run, report, preset=""):
    task = run + "-task"
    db.execute("""INSERT INTO tasks(id,conversation,prompt,provider,model,endpoint,mode,preset)
        VALUES(?,?,?,'replay','fixture','local:replay',?,?)""",
               (task, conversation, "请审核保存的测试报告", "agent" if preset else "direct", preset))
    db.execute("INSERT INTO runs(id,task,conversation,attempt,status,text) VALUES(?,?,?,?,'completed',?)",
               (run, task, conversation, run + "-attempt", report))
    db.execute("INSERT INTO admissions(conversation,request_key,fingerprint,run) VALUES(?,?,?,?)",
               (conversation, run + "-request", hashlib.sha256(run.encode()).digest(), run))
    if preset == "delegated-review":
        child = hashlib.sha256(("loom.ai.delegated-review/v1/" + run).encode()).hexdigest()
        db.executemany("INSERT INTO events(run,update_id,kind,text) VALUES(?,?,?,?)", [
            (run, "delegation.started", "delegation_started", child),
            (run, "delegation.completed", "delegation_completed", child),
        ])
    if run == "pdf-main-run":
        material = "pdf-report-material"
        db.execute("""INSERT INTO materials(task,id,name,content,sha256,allow_send,approved_endpoint)
            VALUES(?,?,?,?,?,0,'')""", (task, material, REFERENCE_NAME, PRIVATE_REFERENCE_BODY,
                                        hashlib.sha256(PRIVATE_REFERENCE_BODY).hexdigest().encode()))
        db.execute("INSERT INTO events(run,update_id,kind,text) VALUES(?,'reference.1','reference',?)", (run, material))
    db.execute("INSERT INTO events(run,kind,text) VALUES(?,'completed',?)", (run, report))


def seed_reports(root):
    lines = [f"# {REPORT_TITLE}", "", "跨页正文和引用验证，保留原始 Unicode。", ""]
    for section in range(1, 18):
        lines.extend([f"## 第 {section:02d} 节 交付摘要", ""])
        for item in range(1, 6):
            lines.append(f"{item}. 功能验证已完成，原始记录留在工作区。Test {section:02d}-{item}: stable report ordering.")
        lines.append("")
    lines.extend([f"## {REPORT_TAIL}", "", "PDF-END-OF-REPORT", ""])
    report = "\n".join(lines)
    with history(root, "rw") as db, db:
        db.execute("PRAGMA foreign_keys=ON")
        db.executemany("INSERT INTO conversations(id,title) VALUES(?,?)",
                       [("pdf-main", "交付报告"), ("pdf-other", "其他会话报告")])
        add_report(db, "pdf-main", "pdf-main-run", report)
        add_report(db, "pdf-main", "pdf-alternate-run", "# PDF-ALTERNATE-ANSWER\n\n同一会话的另一份报告。")
        add_report(db, "pdf-main", "pdf-delegated-run", "# 委派审阅正文\n\nPDF-DELEGATED-REPORT", "delegated-review")
        add_report(db, "pdf-main", "pdf-plan-run", "# 安装发布计划\n\nPDF-DELIVERABLE-PLAN", "plan")
        add_report(db, "pdf-other", "pdf-other-run", "# 另一个会话\n\nPDF-SECOND-CONVERSATION")
    return report


def snapshot(root):
    with history(root, "ro") as db:
        return list(db.iterdump()), db.execute("PRAGMA user_version").fetchone()


def verify_pdf(path, minimum_pages):
    pdf = path.read_bytes()
    trailer = re.search(rb"startxref\s+(\d+)\s+%%EOF\s*\Z", pdf)
    if not pdf.startswith(b"%PDF-") or not trailer:
        raise AssertionError(f"Invalid PDF header or trailer in {path.name}")
    offset = int(trailer[1])
    pages = len(re.findall(rb"/Type\s*/Page\b", pdf))
    if pdf[offset:offset + 4] != b"xref" or pages < minimum_pages:
        raise AssertionError(f"Invalid PDF cross reference or only {pages} pages in {path.name}")
    if b"/ToUnicode" not in pdf:
        raise AssertionError(f"Missing text mapping in Unicode PDF {path.name}")
    return pages


def exercise(root, arguments, endpoint):
    package = Path(arguments[2])
    evidence = Path(arguments[-1])
    evidence.mkdir(parents=True, exist_ok=True)
    for name in (*PDF_FILES, MARKDOWN):
        (evidence / name).unlink(missing_ok=True)

    digest = hashlib.sha256(package.read_bytes()).hexdigest()
    expected = os.environ.get("LOOM_AI_REPORT_PDF_PACKAGE_SHA256", digest)
    if digest != expected.strip().lower():
        raise AssertionError("Report PDF did not receive the expected candidate archive")
    env = dict(os.environ, LOOM_AI_REPORT_PDF_TRIAL=str(root), LOOM_AI_VLLM_ENDPOINT=endpoint,
               LOOM_AI_VLLM_MODEL="report-pdf-fixture")

    for phase in ("init", "export", "reopen"):
        result = subprocess.run([*arguments, "report-pdf-" + phase], env=env, timeout=40, capture_output=True)
        sys.stdout.buffer.write(result.stdout)
        sys.stderr.buffer.write(result.stderr)
        sys.stdout.flush()
        sys.stderr.flush()
        result.check_returncode()
        if phase == "init":
            if ("org.loom.ai.llm " + digest).encode("ascii") not in result.stdout.splitlines():
                raise AssertionError("The installed report PDF archive digest differs from the candidate")
            report = seed_reports(root)
            original = snapshot(root)
        elif snapshot(root) != original:
            raise AssertionError("Opening or exporting a report modified the authoritative history")

    markdown = (evidence / MARKDOWN).read_text(encoding="utf-8")
    expected_markdown = report + f"\n## 引用资料\n\n    {REFERENCE_NAME} · pdf-report-material\n"
    if markdown != expected_markdown:
        raise AssertionError("Exported Markdown changed its report, Unicode reference, or source boundary")

    pages = {name: verify_pdf(evidence / name, minimum) for name, minimum in PDF_FILES.items()}
    if pages["report-unicode-multipage.pdf"] != pages["report-reopened.pdf"]:
        raise AssertionError("Cold reopening changed the original report pagination")
    if hashlib.sha256(package.read_bytes()).hexdigest() != digest:
        raise AssertionError("The candidate archive changed during report PDF acceptance")
    print(f"Verified report PDF page counts {pages}")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="loom-report-pdf-") as temp, \
            audit_model_calls(lambda _: None, RejectModelTraffic, upstream=False) as (endpoint, events):
        exercise(Path(temp), sys.argv[1:], endpoint)
        if events:
            raise AssertionError(f"Report export made {len(events)} unexpected model requests")
    print("Installed standalone LLM exported ordinary, delegated and catalog reports, preserved Markdown and history, "
          "rejected stale save pickers, recovered from a failed save, and sent no model requests.")
