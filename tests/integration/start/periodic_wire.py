"""Exercise two approved UTC occurrences in offline workspaces and check the third stays silent."""
import subprocess
import sys
import tempfile
from pathlib import Path

from loopback_audit import audit


STAGES = ("--periodic-create", "--periodic-first", "--periodic-second", "--periodic-reopen")
SEED = [{"role": "user", "content": "请只回复数字 51742。"}]
SUMMARY = [{"role": "system", "content": "Summarize the selected material for the user's request. "
            "Use the attached snapshot as source material. Respond in the user's language."},
           {"role": "user", "content": "请用一句话总结资料，务必原样保留五位活动编号。\n\n[periodic.txt]\n活动编号为 73648。"}]


def run(exe, runtime, packages, model, port):
    def permitted(index, packet):
        return (index < 3 and stage == STAGES[index] and packet.get("model") == model
                and not packet.get("tools") and packet.get("messages") == (SUMMARY if index else SEED))

    with tempfile.TemporaryDirectory(prefix="loom-periodic-") as trial:
        with audit(port, permitted, 3) as local:
            for stage in STAGES:
                subprocess.run([exe, runtime, packages, stage, model, str(local), str(Path(trial).resolve())],
                               check=True, timeout=180)
    print("UTC schedule recovered twice using the approved snapshot and stayed exhausted across another restart.")


if __name__ == "__main__":
    run(*sys.argv[1:])
