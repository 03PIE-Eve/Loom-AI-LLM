"""按精确发行版本和当前主线候选准备宿主离线验收包，不执行插件。"""
import argparse
import hashlib
import io
import json
import os
from pathlib import Path
import re
import subprocess
import zipfile

HOST = "2.2.8"
LLM = "org.loom.ai.llm"
CORE = {"org.loom.ai." + name for name in (
    "llm", "ui", "session", "compaction", "agent", "harness", "tool.files", "tool.materials")}
BRIDGE = {"org.loom.ai.capability.bridge"} | {"org.loom.platform." + name for name in (
    "permission", "capability", "task", "storage", "observability")}
PAIRS = {
    LLM: {"org.loom.ai.ui": False, "org.loom.ai.session": False, "org.loom.ai.compaction": True},
    "org.loom.ai.agent": {"org.loom.ai.harness": False},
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
                or manifest["workbenchContract"] != "9" or manifest["workbenchVersion"] != HOST
                or manifest["platform"] != "windows-x64" or manifest["asset"]["name"] != name):
            raise ValueError("候选发行清单不匹配")
        data = checked(package.read(name), "sha256:" + manifest["asset"]["sha256"])
    print(f"run={run['id']} artifact={artifact_id} commit={sha} digest={item['digest']}")
    return data, {"run": run["id"], "artifact": item["id"], "sha": sha, "digest": item["digest"]}


def release(pin, archives):
    """本地缓存与正式下载共用仓库锁中的字节摘要。"""
    repo, tag, name = pin["repository"], pin["tag"], pin["archive"]
    if archives:
        data = (archives / name).read_bytes()
    else:
        result = json.loads(api(f"{repo}/releases/tags/{tag}"))
        if result["draft"] or result["prerelease"] or result["tag_name"] != tag:
            raise ValueError(f"{repo} 缺少指定正式版")
        asset, = (a for a in result["assets"] if a["name"] == name and a["state"] == "uploaded")
        data = subprocess.check_output(["curl.exe", "--fail", "--silent", "--show-error", "--location",
                                        "--proto", "=https", "--retry", "2",
                                        f"https://github.com/{repo}/releases/download/{tag}/{name}"], timeout=180)
        checked(data, asset["digest"])
    return checked(data, "sha256:" + pin["sha256"])


def source(pin):
    """平台服务归档没有更新地址，来源由正式标签与摘要固定。"""
    if "repositoryId" not in pin:
        return None
    return {"repository": "https://github.com/" + pin["repository"], "repositoryId": pin["repositoryId"]}


def version(text):
    if not re.fullmatch(r"(?:0|[1-9][0-9]*)(?:\.(?:0|[1-9][0-9]*)){2}", text):
        raise ValueError("无效发布版本")
    return tuple(map(int, text.split(".")))


def companions(module_id, peers, pins):
    """强制三包问答、可选压缩及 Agent 的 Harness 依赖，范围为左闭右开。"""
    expected = PAIRS.get(module_id, {})
    if len(peers) != len(expected) or {x["moduleId"] for x in peers} != expected.keys():
        raise ValueError(f"{module_id} 的配套集合不匹配")
    for peer in peers:
        key = peer["moduleId"]
        pin = pins[key]
        if (peer["optional"] is not expected[key]
                or any(peer[k] != v for k, v in source(pin).items())
                or not version(peer["minVersion"]) <= version(pin["version"]) < version(peer["maxVersion"])):
            raise ValueError(f"{key} 的配套范围、来源或必选性不匹配")


def verify_package(data, pin, pins):
    """归档摘要通过后逐项检查声明和库。构建版本与运行宿主分开核对。"""
    key, name = pin["moduleId"], pin["archive"]
    with zipfile.ZipFile(io.BytesIO(data)) as package:
        if len(package.namelist()) != len(set(package.namelist())):
            raise ValueError(f"{name} 中存在重复条目")
        module = json.loads(package.read("module.json"))
        meta = json.loads(package.read("package.json"))
        if (module["moduleId"] != key or module["moduleVersion"] != pin["version"]
                or module["platform"] != "windows-x64" or module["library"] != Path(name).stem + ".dll"
                or meta["formatVersion"] != 2 or meta["workbench"] != {"version": pin["builtWith"], "contract": "9"}
                or meta.get("updateSource") != source(pin)
                or meta.get("repository") != (source(pin) or {}).get("repository")):
            raise ValueError(f"{name} 的模块、来源或工作台不匹配")
        checked(package.read(module["library"]), "sha256:" + module["sha256"])
        companions(key, meta.get("companions", []), pins)
        return module["sha256"]


def load_pins(loom, additional):
    """只允许额外加入桥和五项平台服务，禁止覆盖正式基础包。"""
    items = json.loads(Path(__file__).with_name("installed-packages.json").read_bytes())
    if additional:
        items.extend(json.loads(additional.read_bytes()))
    pins = {x["moduleId"]: x for x in items}
    roles = json.loads((loom / "app/plugin_workbench/bundles/default-plugins.json").read_bytes())["plugins"]
    required = CORE | {x["moduleId"] for x in roles} | (BRIDGE if additional else set())
    if (len(roles) != 3 or len(items) != len(required) or set(pins) != required
            or len({x["archive"] for x in items}) != len(items)):
        raise ValueError("联装清单缺包或包含重复项")
    for key, pin in pins.items():
        if (not re.fullmatch(r"[a-z0-9_]+\.pluginpkg", pin["archive"])
                or not re.fullmatch(r"03PIE-Eve/Loom-[a-zA-Z0-9-]+", pin["repository"])
                or not pin["tag"].startswith("v") or version(pin["tag"][1:]) < version(pin["version"])
                or not re.fullmatch(r"[0-9a-f]{64}", pin["sha256"])
                or ("role" in pin) != (key not in CORE | BRIDGE)):
            raise ValueError(f"{key} 的归档信息无效")
    for role in roles:
        pin = pins[role["moduleId"]]
        if (pin["role"] != role["role"] or pin["archive"] != role["archive"]
                or source(pin) != {k: role[k] for k in ("repository", "repositoryId")}):
            raise ValueError("工作台角色来源不匹配")
    return pins, {"formatVersion": 2, "bundles": [
        {k: pins[r["moduleId"]][k] for k in ("role", "archive", "version", "sha256")} for r in roles]}


def prepare(root, loom, archives, additional):
    """所有输入通过校验后再写新目录。卸载场景单列六包，排除 LLM 和压缩。"""
    if root.exists():
        raise FileExistsError("联装测试要求新目录")
    pins, bundle_lock = load_pins(loom, additional)
    evidence = {"host": HOST, "contract": "9", "packages": {}}
    pending = {}
    for key, pin in pins.items():
        if key == LLM and os.environ.get("CANDIDATE_ID"):
            data, evidence["candidate"] = candidate()
            pin = dict(pin, builtWith=HOST, tag=None, sha256=hashlib.sha256(data).hexdigest())
        else:
            data = release(pin, archives)
        dll = verify_package(data, pin, pins)
        name = pin["archive"]
        evidence["packages"][name] = dict(pin, librarySha256=dll)
        pending[Path("defaults" if "role" in pin else "packages") / name] = data
        if key in CORE - {LLM, "org.loom.ai.compaction"}:
            pending[Path("purge/packages") / name] = data
    root.mkdir(parents=True)
    for path, data in pending.items():
        (root / path).parent.mkdir(parents=True, exist_ok=True)
        (root / path).write_bytes(data)
    for name, document in [("bundle-lock.json", bundle_lock), ("inputs.json", evidence)]:
        (root / name).write_text(json.dumps(document, indent=2) + "\n", encoding="utf8")
    print(json.dumps(evidence, indent=2))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    parser.add_argument("--loom", type=Path, default=Path("loom"))
    parser.add_argument("--archives", type=Path, help="已下载的正式归档目录，省略时按锁下载")
    parser.add_argument("--additional", type=Path, help="能力桥仓的 platform-packages.json")
    prepare(**vars(parser.parse_args()))
