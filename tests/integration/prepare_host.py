"""仅为安装测试构建私有装载库，并在配置时复核源码、正式 SDK 和链接输入。"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import zipfile

COMMIT = "3c7d30b4e19f0c2378ae169b1646095c59d06e2c20f414a0053aa7139afcc47f"
SDK_SHA256 = "00c5b8ee5ade81ae495ad42e70cf98dfb32547324bab1571eed00e6eb542d9fe"
LIBRARIES = ["src/extensions/plugin_runtime_extension_module_access.lib"] + [
    f"src/module/plugin_runtime_module_{name}.lib" for name in ("abi", "native", "qt", "requests")]


def digest(data):
    return hashlib.sha256(data).hexdigest()


def check_source(loom):
    def git(*args):
        return subprocess.check_output(["git", "-C", str(loom), *args], timeout=60).strip()

    if (git("rev-parse", "HEAD").decode() != COMMIT or git("rev-parse", "--show-prefix")
            or git("status", "--porcelain", "--untracked-files=normal")):
        raise ValueError("需要干净的 Loom 2.2.8 发行提交")


def tree(files):
    """与解压时间和安装路径无关，覆盖实际头文件、导入库、DLL 和 CMake 配置。"""
    return digest(json.dumps(sorted(files), separators=(",", ":")).encode())


def sdk_tree(sdk):
    return tree((p.relative_to(sdk).as_posix(), digest(p.read_bytes())) for p in sdk.rglob("*") if p.is_file())


def verify_sdk(sdk, archive):
    if digest(archive.read_bytes()) != SDK_SHA256:
        raise ValueError("需要正式 Workbench SDK 2.2.8 归档")
    with zipfile.ZipFile(archive) as z:
        expected = tree((f.filename, digest(z.read(f))) for f in z.infolist() if not f.is_dir())
    if sdk_tree(sdk) != expected:
        raise ValueError("SDK 安装树与归档不一致")
    return expected


def check_runtime(sdk, runtime):
    """校验实际加载的工作台和角色副本，防止打包后替换同名文件。"""
    for dll in (sdk / "bin").glob("plugin_runtime_*.dll"):
        if dll.read_bytes() != (runtime / dll.name).read_bytes():
            raise ValueError(f"运行目录与 SDK 不符，检查 {dll.name}")
    system = runtime / "system"
    pins = json.loads(Path(__file__).with_name("installed-packages.json").read_bytes())
    for pin in pins:
        if "role" not in pin:
            continue
        archive = system / "packages" / pin["archive"]
        if digest(archive.read_bytes()) != pin["sha256"]:
            raise ValueError(f"运行目录角色包不符，检查 {pin['role']}")
        with zipfile.ZipFile(archive) as package:
            role = system / pin["role"]
            for name in ("module.json", Path(pin["archive"]).stem + ".dll"):
                if (role / name).read_bytes() != package.read(name):
                    raise ValueError(f"运行角色与归档不符，检查 {name}")


def receipt(build, fingerprint):
    return {"loom": COMMIT, "sdk": SDK_SHA256, "installed": fingerprint,
            "libraries": {path: digest((build / path).read_bytes()) for path in LIBRARIES}}


def prepare(loom, sdk, build, archive):
    check_source(loom)
    fingerprint = verify_sdk(sdk, archive)
    toolset = json.loads((sdk / "sdk-build.json").read_bytes())["vcToolsVersion"]
    if os.environ.get("VCToolsVersion") != toolset:
        raise ValueError(f"请使用发行工具集 {toolset}")
    build.mkdir(parents=True)
    subprocess.run(["cmake", "--preset", "ela-msvc-release", "-B", str(build),
                    "-DBUILD_TESTING=OFF", "-DPLUGIN_RUNTIME_BUILD_EXAMPLES=OFF"], cwd=loom, check=True)
    subprocess.run(["cmake", "--build", str(build), "--target", "plugin_runtime_extension_module_access",
                    "--parallel", "3"], cwd=loom, check=True)
    check_source(loom)
    result = receipt(build, fingerprint)
    (build / "installed-host.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf8")


def verify(loom, sdk, build):
    check_source(loom)
    recorded = json.loads((build / "installed-host.json").read_bytes())
    if receipt(build, sdk_tree(sdk)) != recorded:
        raise ValueError("测试宿主的 SDK 或私有装载库与构建回执不符")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for argument in ("loom", "sdk", "build"):
        parser.add_argument("--" + argument, type=Path, required=True)
    parser.add_argument("--runtime", type=Path, action="append", default=[])
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--archive", type=Path)
    mode.add_argument("--check", action="store_true")
    args = parser.parse_args()
    if args.check:
        verify(args.loom, args.sdk, args.build)
        for root in set(args.runtime):
            check_runtime(args.sdk, root)
    else:
        prepare(args.loom.resolve(), args.sdk.resolve(), args.build.resolve(), args.archive)
