"""用一次性副本验证审阅边界。所有改写的清单仅供预览，不参与安装或发布。"""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import zipfile


def sample(root, packages, scenario):
    """仅修改一项声明，保留对照组的原始模块、依赖与压缩方式。"""
    output = root / scenario
    output.mkdir()
    for name in ("ui", "session", "compaction"):
        shutil.copyfile(packages / f"loom_ai_{name}.pluginpkg", output / f"loom_ai_{name}.pluginpkg")
    package = "loom_ai_llm.pluginpkg"
    with zipfile.ZipFile(packages / package) as source, zipfile.ZipFile(output / package, "w") as target:
        for info in source.infolist():
            data = source.read(info)
            if info.filename == "package.json":
                manifest = json.loads(data)
                ui = next(item for item in manifest["companions"] if item["moduleId"] == "org.loom.ai.ui")
                if scenario == "contract8":
                    manifest["workbench"]["contract"] = "8"
                elif scenario == "missing":
                    del manifest["workbench"]
                elif scenario == "range":
                    ui.update(minVersion="0.13.0", maxVersion="0.14.0")
                elif scenario == "source":
                    ui["repositoryId"] += 1
                data = json.dumps(manifest).encode()
            target.writestr(info, data)


def run(exe, runtime, packages):
    """对照组必须通过，四个被修改的包必须拒绝。"""
    with tempfile.TemporaryDirectory(prefix="loom-invalid-") as trial:
        for scenario in ("control", "contract8", "missing", "range", "source"):
            sample(Path(trial), Path(packages), scenario)
        subprocess.run([exe, runtime, trial, "--invalid-packages"], check=True, timeout=60)


if __name__ == "__main__":
    run(*sys.argv[1:])
