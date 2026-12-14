"""Only synthetic catalog and conversation traffic is permitted on this loopback port."""
import json
import subprocess
import sys
import tempfile

from loopback_audit import Audit, audit


PROMPTS = [
    "BeaconAlpha 航标一。仅回复数字 21。",
    "BeaconBeta 航标二。仅回复数字 22。",
    "BeaconGamma 航标三。仅回复数字 23。",
]


def run(exe, runtime, packages, model, port):
    identities = ["Bearer synthetic-loom-test", None]
    received = []

    class Catalog(Audit):
        def do_GET(self):
            index = len(received)
            valid = (not reopened and self.path == "/v1/models" and index < len(identities)
                     and self.headers.get("Authorization") == identities[index])
            received.append(valid)
            if not valid:
                self.send_error(400, "Unexpected catalog request")
                return
            payload = json.dumps({"data": [{"id": model}, {"id": model}, {"id": "alternate"}]}).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)

        def do_POST(self):
            if "Authorization" in self.headers:
                self.server.events.append(False)
                self.send_error(400, "Unexpected credential on a chat request")
                return
            super().do_POST()

    def permitted(index, packet):
        if reopened or index >= len(PROMPTS) or packet.get("model") != model:
            return False
        messages = packet.get("messages", [])
        if index == 1:
            if (len(messages) != 3 or messages[0] != {"role": "user", "content": PROMPTS[0]}
                    or messages[1].get("role") != "assistant" or messages[1].get("content", "").strip() != "21"):
                return False
        elif len(messages) != 1:
            return False
        return messages[-1] == {"role": "user", "content": PROMPTS[index]}

    with tempfile.TemporaryDirectory(prefix="loom-history-search-") as trial:
        with audit(port, permitted, len(PROMPTS), Catalog) as local:
            for reopened in (False, True):
                stage = "--reopen-catalog" if reopened else "--catalog"
                subprocess.run([exe, runtime, packages, stage, model, str(local), trial],
                               check=True, timeout=240 if not reopened else 45)
        if received != [True, True]:
            raise AssertionError("Expected one temporary key and one anonymous catalog request")
    print("Two catalog refreshes and three approved chat requests. No model calls from history search.")


if __name__ == "__main__":
    run(*sys.argv[1:])
