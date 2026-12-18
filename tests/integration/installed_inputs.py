"""按精确发行版本和当前主线候选准备宿主离线验收包，不执行插件。"""
import hashlib
import io
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import zipfile

DEFAULTS = {
    "desktop": "ce099243bbb3dfebfcd47b4d9a07614be4ef3112b8e718276b9d68c60a19fce9",
    "runtime-logs": "4783c63317841f644ed06dd151b8ee5920f58e65f539cadda0a5b456791d13bb",
    "workspace-extensions": "087b49abf169deb353d5299f435b93ad8e8bfde7dc63fb3501b840d9b24a1098",
}
PEERS = {
    "UI": "0.14.0", "Session": "0.14.0", "Compaction": "0.6.0",
    "Agent": "0.26.0", "Harness": "0.18.0", "Tool-Files": "0.10.0", "Tool-Materials": "0.5.0",
}


def api(path):
    """只通过 gh 向 GitHub API 发送工作流令牌。"""
    return subprocess.check_output(["gh", "api", "repos/" + path], timeout=180)


def checked(data, digest):
    """按 GitHub 指定的归档摘要校验实际下载字节。"""
    if digest != "sha256:" + hashlib.sha256(data).hexdigest():
        raise ValueError("制品摘要不匹配")
    return data


def candidate():
    """只接受同一仓库当前 main 提交上由发行工作流成功构建的双文件归档。"""
    repo = os.environ["GITHUB_REPOSITORY"]
    sha = os.environ["GITHUB_SHA"]
    artifact_id = os.environ["CANDIDATE_ID"]
    if repo != "03PIE-Eve/Loom-AI-LLM" or not re.fullmatch("[1-9][0-9]*", artifact_id):
        raise ValueError("无效的仓库或制品编号")
    path = f"{repo}/actions/artifacts/{artifact_id}"
    item = json.loads(api(path))
    source = item["workflow_run"]
    run = json.loads(api(f"{repo}/actions/runs/{source['id']}"))
    if (item["expired"] or str(item["id"]) != artifact_id or item["name"] != "plugin-release-assets"
            or source["head_sha"] != sha or source["head_branch"] != "main"
            or source["repository_id"] != source["head_repository_id"]
            or source["repository_id"] != int(os.environ["GITHUB_REPOSITORY_ID"])
            or run["path"] != ".github/workflows/release-artifacts.yml" or run["conclusion"] != "success"
            or run["head_sha"] != sha or run["head_branch"] != "main" or run["head_repository"]["full_name"] != repo
            or run["event"] != "workflow_dispatch" or json.loads(api(f"{repo}/branches/main"))["commit"]["sha"] != sha):
        raise ValueError("候选未通过当前提交的主线发行检查")
    archive = checked(api(path + "/zip"), item["digest"])
    name = "loom_ai_llm.pluginpkg"
    with zipfile.ZipFile(io.BytesIO(archive)) as package:
        if sorted(package.namelist()) != [name, "plugin-release.json"]:
            raise ValueError("候选归档路径或文件数量错误")
        manifest = json.loads(package.read("plugin-release.json"))
        if (manifest["moduleId"] != "org.loom.ai.llm" or manifest["version"] != "1.6.0"
                or manifest["workbenchContract"] != "9" or manifest["workbenchVersion"] != "2.2.0"
                or manifest["platform"] != "windows-x64" or manifest["asset"]["name"] != name):
            raise ValueError("候选发行清单不匹配")
        data = checked(package.read(name), "sha256:" + manifest["asset"]["sha256"])
    print(f"run={run['id']} artifact={artifact_id} commit={sha} digest={item['digest']}")
    return data, {"run": run["id"], "artifact": item["id"], "sha": sha, "digest": item["digest"]}


def release(repo, version, name):
    """按仓库与正式标签选择唯一的指定资产，并核对下载摘要。"""
    result = json.loads(api(f"03PIE-Eve/{repo}/releases/tags/v{version}"))
    if result["draft"] or result["prerelease"] or result["tag_name"] != "v" + version:
        raise ValueError(f"{repo} 缺少指定正式版")
    asset, = (a for a in result["assets"] if a["name"] == name and a["state"] == "uploaded")
    data = subprocess.check_output(["curl.exe", "--fail", "--silent", "--show-error", "--location",
                                    "--proto", "=https", "--retry", "2",
                                    f"https://github.com/03PIE-Eve/{repo}/releases/download/v{version}/{name}"],
                                   timeout=180)
    return checked(data, asset["digest"])


def prepare(root):
    """分离卸载测试输入，记录候选与所有配套的摘要供发行复核。"""
    llm, evidence = candidate()
    for subdir in ("packages", "defaults", "purge/packages"):
        (root / subdir).mkdir(parents=True)
    defaults = json.loads(Path("loom/app/plugin_workbench/bundles/default-plugins.json").read_bytes())
    for role in defaults["plugins"]:
        archive = role["archive"]
        data = release(role["repository"].split("/")[-1], "2.2.0", archive)
        (root / "defaults" / archive).write_bytes(checked(data, "sha256:" + DEFAULTS[role["role"]]))
    for peer, version in {"LLM": "1.6.0", **PEERS}.items():
        stem = "loom_ai_" + peer.lower().replace("-", "_")
        name = stem + ".pluginpkg"
        data = llm if peer == "LLM" else release("Loom-AI-" + peer, version, name)
        with zipfile.ZipFile(io.BytesIO(data)) as package:
            module = json.loads(package.read("module.json"))
            if (module["moduleId"] != "org." + stem.replace("_", ".") or module["moduleVersion"] != version
                    or json.loads(package.read("package.json"))["workbench"] != {"version": "2.2.0", "contract": "9"}):
                raise ValueError(f"{peer} 的模块或版本不匹配")
        (root / "packages" / name).write_bytes(data)
        if peer not in ("LLM", "Compaction"):
            (root / "purge/packages" / name).write_bytes(data)
    evidence["packages"] = {p.name: hashlib.sha256(p.read_bytes()).hexdigest()
                            for p in sorted(root.glob("*/*.pluginpkg"))}
    (root / "inputs.json").write_text(json.dumps(evidence, indent=2) + "\n", encoding="utf8")
    print(json.dumps(evidence, indent=2))


if __name__ == "__main__":
    prepare(Path(sys.argv[1]))
