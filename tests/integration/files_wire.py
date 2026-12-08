"""Audit the two explicit model sends in the installed Files UI scenario."""
import json
import os
import subprocess
import sys

from local_wire_audit import audit_model_calls


def files_scope(request):
    text = json.dumps(request["messages"], ensure_ascii=False)
    if any(marker in text for marker in ("LOOM_NEIGHBOR_PRIVATE", "LOOM_OTHER_ROOT_PRIVATE", "LOOM_REPLACED_ROOT_PRIVATE")):
        return None
    if "seven times nine" in text and "8147302659" not in text:
        return "standalone"
    if "numeric verification code" in text and "8147302659" in text:
        return "selected"
    return None


if __name__ == "__main__":
    with audit_model_calls(files_scope) as (endpoint, events):
        env = dict(os.environ, LOOM_AI_VLLM_ENDPOINT=endpoint, LOOM_AI_TEST_FILES_PACKAGE=sys.argv[1])
        subprocess.run([*sys.argv[2:], "live-files"], env=env, timeout=180, check=True)
        if events != ["standalone", "selected"]:
            raise AssertionError(f"unexpected calls from Files scenario: {events}")
        print("Two deliberate sends to WSL vLLM; no model calls during file browsing, preview, root switch or reopen.")
