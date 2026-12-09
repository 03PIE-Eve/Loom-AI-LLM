"""Check that desktop glob, regex, and literal queries stay local across a Files upgrade."""

import contextlib
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile

from local_wire_audit import audit_model_calls


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="loom-workspace-pattern-") as temp:
        with audit_model_calls(lambda _packet: None) as (endpoint, events):
            env = dict(os.environ, LOOM_AI_VLLM_ENDPOINT=endpoint, LOOM_AI_QUERY_TRIAL=temp,
                       LOOM_AI_TEST_FILES_PACKAGE=sys.argv[1], LOOM_AI_TEST_QUERY_PRIOR_FILES=sys.argv[2])
            subprocess.run([*sys.argv[3:], "workspace-query-upgrade"], env=env, timeout=125, check=True)
            if events:
                raise AssertionError("Desktop file patterns generated a model request")
        uri = (Path(temp) / "history/history.sqlite3").as_uri() + "?mode=ro"
        with contextlib.closing(sqlite3.connect(uri, uri=True)) as db:
            for table in ("tasks", "runs", "materials"):
                if db.execute(f"SELECT COUNT(*) FROM {table}").fetchone()[0]:
                    raise AssertionError(f"Desktop file patterns unexpectedly wrote {table} into chat history")
    print("Original Files retained literal search. In-place upgrade enabled local glob and regex without model calls or attached material.")
