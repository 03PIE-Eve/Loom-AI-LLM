"""Only forward the explicitly approved revision from the installed file-search scenario."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from local_wire_audit import audit_model_calls


QUESTION = "Reply with only the verification number from the selected file."
REVISED = "Field notes\nAppendix\nSelected record\nJuniperTrail verification number 84627019.\n"


def fixture(root):
    records = root / "records"
    (records / "north").mkdir(parents=True)
    (records / "south").mkdir()
    (records / "browse.md").write_bytes(b"LEGACY_BROWSER_ONLY\n")
    (records / "north" / "entry.md").write_bytes(b"Field notes\nInitial entry\nJuniperTrail OLD_PRIVATE_339\n")
    (records / "south" / "entry.md").write_bytes(b"South records\nJuniperTrail NEIGHBOR_PRIVATE_339\n")
    (root / "revised.md").write_bytes(REVISED.encode())


def approved_packet(root, packet):
    if not (root / "sending").is_file():
        return None
    expected = {
        "model": os.environ.get("LOOM_AI_VLLM_MODEL") or "qwen35-4b", "stream": True,
        "stream_options": {"include_usage": True},
        "messages": [{"role": "user", "content": QUESTION + "\n\n[north/entry.md]\n" + REVISED}],
    }
    return "approved-revision" if packet == expected else None


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="loom-file-search-") as temp:
        root = Path(temp)
        fixture(root)
        with audit_model_calls(lambda packet: approved_packet(root, packet)) as (endpoint, events):
            env = dict(os.environ, LOOM_AI_VLLM_ENDPOINT=endpoint, LOOM_AI_FILE_SEARCH_FIXTURE=temp,
                       LOOM_AI_TEST_FILES_PACKAGE=sys.argv[1], LOOM_AI_TEST_PRIOR_FILES=sys.argv[2])
            subprocess.run([*sys.argv[3:], "live-file-search"], env=env, timeout=155, check=True)
            if events != ["approved-revision"]:
                raise AssertionError(f"unexpected model calls during installed search: {events}")
    print("One explicitly approved file revision sent. Searching, preview and stale matches made zero model calls.")
