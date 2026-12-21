"""联装输入的独立反例。纯内存包不会进入安装目录。"""
import hashlib
import io
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
import zipfile

import installed_inputs as inputs
import prepare_host as host


class PackageInputs(unittest.TestCase):
    def setUp(self):
        pins = json.loads(Path(inputs.__file__).with_name("installed-packages.json").read_bytes())
        self.pins = {p["moduleId"]: p for p in pins}
        self.llm = self.pins[inputs.LLM]
        self.dll = b"fixture"
        self.module = {"moduleId": inputs.LLM, "moduleVersion": self.llm["version"], "library": "loom_ai_llm.dll",
                       "platform": "windows-x64", "sha256": hashlib.sha256(self.dll).hexdigest()}
        self.metadata = {"formatVersion": 2, "workbench": {"contract": "9", "version": self.llm["builtWith"]},
                         "updateSource": inputs.source(self.llm), "repository": inputs.source(self.llm)["repository"],
                         "companions": [
                             dict(inputs.source(self.pins[key]), moduleId=key, optional=optional,
                                  minVersion="0.0.0", maxVersion="1.0.0")
                             for key, optional in inputs.PAIRS[inputs.LLM].items()]}

    def verify(self):
        data = io.BytesIO()
        with zipfile.ZipFile(data, "w") as z:
            z.writestr("module.json", json.dumps(self.module))
            z.writestr("package.json", json.dumps(self.metadata))
            z.writestr("loom_ai_llm.dll", self.dll)
        return inputs.verify_package(data.getvalue(), self.llm, self.pins)

    def test_build_version_is_not_host_version(self):
        self.assertNotEqual(self.llm["builtWith"], inputs.HOST)
        self.assertEqual(self.verify(), self.module["sha256"])
        self.metadata["workbench"]["version"] = inputs.HOST
        self.assertRaises(ValueError, self.verify)

    def test_only_contract_nine_string(self):
        for contract in ("8", 9):
            self.metadata["workbench"]["contract"] = contract
            self.assertRaises(ValueError, self.verify)

    def test_wrong_source(self):
        self.metadata["updateSource"]["repositoryId"] += 1
        self.assertRaises(ValueError, self.verify)

    def test_same_version_changed_dll(self):
        self.dll += b"!"
        self.assertRaises(ValueError, self.verify)

    def test_missing_or_changed_archive(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            self.assertRaises(FileNotFoundError, inputs.release, self.llm, root)
            (root / self.llm["archive"]).write_bytes(b"replacement")
            self.assertRaises(ValueError, inputs.release, self.llm, root)

    def test_missing_or_duplicate_companion(self):
        peers = self.metadata["companions"]
        peers.pop()
        self.assertRaises(ValueError, self.verify)
        peers.append(peers[0])
        self.assertRaises(ValueError, self.verify)

    def test_companion_identity_and_bounds(self):
        peer = self.metadata["companions"][0]
        current = self.pins[peer["moduleId"]]["version"]
        peer["minVersion"] = current
        self.verify()
        for field, invalid in [("maxVersion", current), ("repositoryId", 0), ("optional", True)]:
            with self.subTest(field=field), patch.dict(peer, {field: invalid}):
                self.assertRaises(ValueError, self.verify)

    def test_wrong_host_role(self):
        roles = [{"moduleId": k, "role": p["role"], "archive": p["archive"], **inputs.source(p)}
                 for k, p in self.pins.items() if "role" in p]
        with tempfile.TemporaryDirectory() as tmp:
            defaults = Path(tmp) / "app/plugin_workbench/bundles/default-plugins.json"
            defaults.parent.mkdir(parents=True)
            defaults.write_text(json.dumps({"plugins": roles}), encoding="utf8")
            self.assertEqual(len(inputs.load_pins(Path(tmp), None)[1]["bundles"]), 3)
            roles[0]["role"] = roles[1]["role"]
            defaults.write_text(json.dumps({"plugins": roles}), encoding="utf8")
            self.assertRaises(ValueError, inputs.load_pins, Path(tmp), None)


class HostInputs(unittest.TestCase):
    def test_different_sdk_or_linked_library(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(host, "check_source"):
            root = Path(tmp)
            sdk = root / "sdk"
            sdk.mkdir()
            header = sdk / "header"
            header.write_bytes(b"same SDK")
            for name in host.LIBRARIES:
                path = root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b"same build")
            proof = host.receipt(root, host.sdk_tree(sdk))
            (root / "installed-host.json").write_text(json.dumps(proof), encoding="utf8")
            host.verify(root, sdk, root)
            header.write_bytes(b"other SDK")
            self.assertRaises(ValueError, host.verify, root, sdk, root)
            header.write_bytes(b"same SDK")
            path.write_bytes(b"other build")
            self.assertRaises(ValueError, host.verify, root, sdk, root)


if __name__ == "__main__":
    unittest.main()
