"""Installed offline catalog, ordering and export. Populate only a new temporary session history."""
import contextlib
import hashlib
import os
from pathlib import Path
import re
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET


HEADER, TAIL = "项目实测报告", "最后一节完成核对"
BODY = b"PRIVATE-REFERENCE-DO-NOT-EXPORT"
WIDE = ["列" + str(n) for n in range(16)]
REPORT = "\n\n".join(["# " + HEADER, "| " + " | ".join(WIDE) + " |\n|" + "---|" * 16 +
                      "\n| " + " | ".join(f"C{n:02d}" for n in range(16)) + " |",
                      *[f"第{n}项测试。目录边界与多页导出验证。CHECK-{n:03d}" for n in range(95)],
                      "## " + TAIL, "PDF-END-OF-REPORT"])


def history(root, mode="ro"):
    uri = (root / "history" / "history.sqlite3").as_uri() + "?mode=" + mode
    return contextlib.closing(sqlite3.connect(uri, uri=True))


def seed(root):
    project = (root / "project").as_posix()
    with history(root, "rw") as db, db:
        db.execute("PRAGMA foreign_keys=ON")
        db.executemany("INSERT INTO workspaces(id,name,root_path,root_identity) VALUES(?,?,?,?)", [
            ("root", "Project root", project, "fixture-root"),
            ("child", "Source workspace", project + "/src", "fixture-src"),
            ("nested", "Nested workspace", project + "/src/tests", "fixture-tests"),
            ("prefix", "Other workspace", project + "-other", "fixture-other")])
        for name, workspace in [("A1", "root"), ("B", "child"), ("A2", "root"), ("C", "nested"),
                                ("A3", "root"), ("D", "prefix"), ("E", None), ("F", "nested"), ("P", "root")]:
            title = "Nested catalog" if name == "C" else "Test " + name
            db.execute("INSERT INTO conversations(id,title,workspace,pinned,archived) VALUES(?,?,?,?,?)",
                       (name, title, workspace, name == "P", name == "F"))
            db.execute("""INSERT INTO tasks(id,conversation,prompt,provider,model,endpoint,mode)
                       VALUES(?,?,?,'replay','fixture','local:replay','direct')""", (name, name, title + "?"))
            answer = REPORT if name == "A1" else "Answer " + name
            db.execute("INSERT INTO runs(id,task,conversation,attempt,status,text) VALUES(?,?,?,?,'completed',?)",
                       (name, name, name, name + "-attempt", answer))
            db.execute("INSERT INTO admissions(conversation,request_key,fingerprint,run) VALUES(?,?,?,?)",
                       (name, name + "-request", hashlib.sha256(name.encode()).digest(), name))
            if name == "A1":
                db.execute("""INSERT INTO materials(task,id,name,content,sha256,allow_send,approved_endpoint)
                              VALUES('A1','m1','工作记录.txt',?,?,1,'local:replay')""", (BODY, hashlib.sha256(BODY).hexdigest().encode()))
                db.execute("INSERT INTO events(run,update_id,kind,text) VALUES('A1','reference.1','reference','m1')")
            db.execute("INSERT INTO events(run,kind,text) VALUES(?,'completed',?)", (name, answer))


def snapshot(root, expect_move=False):
    with history(root) as source, contextlib.closing(sqlite3.connect(":memory:")) as db:
        source.backup(db)
        if expect_move:
            db.execute("UPDATE conversations SET workspace='child' WHERE id='E'")
        return tuple(db.iterdump())


def check_margins(path, render, number):
    raw = subprocess.check_output([render, "-mono", "-r", "72", "-f", str(number), "-l", str(number), str(path)],
                                  timeout=15)
    mode, size, pixels = raw.split(b"\n", 2)
    width, height = map(int, size.split())
    stride = (width + 7) // 8
    if mode != b"P4" or len(pixels) != height * stride or not any(pixels):
        raise AssertionError("Empty or invalid monochrome page")
    # 16 mm = 45.35 pt. Allow rounding and table rules at the edges of the print rectangle.
    pad = stride * 8 - width
    interior = ((1 << (width - 84)) - 1) << (42 + pad)
    for y in range(height):
        line = int.from_bytes(pixels[y * stride:(y + 1) * stride], "big")
        if line & ~(interior if 42 <= y < height - 42 else 0):
            raise AssertionError(f"Ink outside the A4 print area on page {number}, line {y}")


def inspect_pdf(path, tool, render, main):
    data = path.read_bytes()
    end = re.search(rb"startxref\s+(\d+)\s+%%EOF\s*\Z", data)
    if not data.startswith(b"%PDF-") or not end or data[int(end[1]):][:4] != b"xref" or b"/ToUnicode" not in data:
        raise AssertionError("Invalid PDF structure or missing character map")
    raw = subprocess.check_output([tool, "-bbox-layout", "-enc", "UTF-8", str(path), "-"], timeout=15)
    pages = list(ET.fromstring(raw).iterfind(".//{*}page"))
    if len(pages) < (2 if main else 1):
        raise AssertionError(f"Unexpected page count in {path.name}")
    words = []
    for number, page in enumerate(pages, 1):
        width, height = float(page.get("width")), float(page.get("height"))
        if abs(width - 595) > 1 or abs(height - 842) > 1:
            raise AssertionError("Report is not A4 portrait")
        check_margins(path, render, number)
        for word in page.iterfind(".//{*}word"):
            left, top, right, bottom = [float(word.get(k)) for k in ("xMin", "yMin", "xMax", "yMax")]
            # Qt may encode a clipped copy of the next page's first line outside
            # the print rectangle. The monochrome check above covers actual ink.
            if top >= height - 45 or bottom <= 45:
                continue
            if min(left, top, width - right, height - bottom) < 34:
                raise AssertionError(f"Text outside the printable area: {word.text}, {left, top, right, bottom}")
            words.append(word.text or "")
    text = "".join(words)
    if main and re.findall(r"CHECK-\d{3}", text) != [f"CHECK-{n:03d}" for n in range(95)]:
        raise AssertionError("Missing, repeated or reordered item in printable text")
    if main and not all(f"C{n:02d}" in text for n in range(16)):
        raise AssertionError("A wide table column was lost")
    required = [HEADER, TAIL, "工作记录.txt", "PDF-END-OF-REPORT", "C15", "CHECK-094"] if main else ["AnswerB"]
    if not all(value in text for value in required) or "PRIVATE-REFERENCE" in text or (not main and HEADER in text):
        raise AssertionError(f"Wrong PDF contents in {path.name}: {text[:135]!r} ... {text[-100:]!r}")
    print(path.name, len(pages), "pages; checked Unicode text and printable area")
    return text


def main(exe, runtime, packages, tool, render):
    with tempfile.TemporaryDirectory(prefix="cc-") as trial:
        root = Path(trial).resolve()
        env = os.environ.copy()
        for key in ("USERPROFILE", "APPDATA", "LOCALAPPDATA", "TEMP", "TMP"):
            env[key] = str(root)
        env["QT_QPA_PLATFORM"] = "offscreen"

        def run(phase):
            subprocess.run([exe, runtime, packages, "--session-catalog-" + phase, "offline", "0", root.as_posix()],
                           env=env, cwd=root, timeout=36, check=True)
        run("init")
        seed(root)
        expected = snapshot(root, expect_move=True)
        for stage in ("arrange", "export", "reopen"):
            run(stage)
            if snapshot(root) != expected:
                raise AssertionError(f"History changed beyond the approved workspace move in {stage}")
        first = inspect_pdf(root / "report.pdf", tool, render, True)
        if first != inspect_pdf(root / "reopened.pdf", tool, render, True):
            raise AssertionError("Report changed on cold open")
        inspect_pdf(root / "other.pdf", tool, render, False)
        body = (root / "report.md").read_text(encoding="utf-8")
        if not body.startswith(REPORT) or "工作记录.txt" not in body or BODY.decode() in body:
            raise AssertionError("Markdown did not retain the exact source and safe reference metadata")
        for stale in ("cancelled.pdf", "changed-owner.pdf"):
            if (root / stale).exists():
                raise AssertionError(f"Stale file picker wrote {stale}")
        for name in ("start-session-tree.png", "report.pdf", "reopened.pdf", "other.pdf", "report.md"):
            shutil.copyfile(root / name, Path.cwd() / name)


if __name__ == "__main__":
    main(*sys.argv[1:])
