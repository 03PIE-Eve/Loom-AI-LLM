# 独立安装验证

本项目从已安装的 WorkbenchHost SDK、ABI 契约和 Loom 发行目录取得测试入口。探针用发行目录中的 Ela 桌面和工作区扩展管理器装配 Kernel，在隔离测试配置中审核和安装四个独立构建的真实扩展包。默认使用内置离线重放，覆盖正反向安装、单 LLM 首轮与追问、不同主版本的 Agent 服务、完整审批、停用与历史冷启动。

先激活与发行 SDK 一致的 x64 MSVC 工具链，设置 `PLUGIN_RUNTIME_WORKBENCH_SDK`、`PLUGIN_RUNTIME_QT5152_ROOT` 和 `LOOM_AI_CONTRACTS`。宿主装配探针还链接 Loom Release 的私有模块装载库，`LOOM_AI_TEST_MODULE_BUILD` 指向与测试 SDK 同一源码及工具链的 `ela-msvc-release` 构建目录。四个业务包均通过各自仓库的 SDK 消费入口构建。从本目录运行以下命令，将参数替换为本机绝对路径。

```powershell
cmake --preset msvc-release -DLOOM_AI_TEST_RUNTIME=<Loom运行目录> -DLOOM_AI_TEST_MODULE_BUILD=<Loom构建目录> -DLOOM_AI_TEST_LLM=<LLM包> -DLOOM_AI_TEST_AGENT=<Agent包> -DLOOM_AI_TEST_HARNESS=<Harness包> -DLOOM_AI_TEST_MATERIALS=<资料工具包>
cmake --build --preset msvc-release
ctest --preset msvc-release --no-tests=error
```

成功时会在对应构建目录的 `artifacts` 下留下宿主截图。包输入和 Loom 发行目录只读，工作区、历史库与扩展目录均使用本次测试独立的目录。

已启动本机 vLLM 时，可以追加 `-DLOOM_AI_TEST_LIVE_VLLM=ON`，再执行 `ctest --preset msvc-release -L live --no-tests=error`。一项测试只安装 LLM 包，在临时历史库发起固定合成问答。另一项安装全部四包，请求模型调用 `read_material`，验证审批后完成回答并显示资料引用。该用例要求本机模型与解析器支持 Chat Completions 工具调用。计划用例选择「制定计划」预设并勾选一项，在全新进程核对计划步骤、已勾选状态和原 Markdown 报告，并检查全过程无需资料、工具或审批。摘要用例验证单 LLM 预览并应用选定问答的真实模型摘要，重启后比对已存摘要和原始问答，再恢复完整历史。可通过 `LOOM_AI_VLLM_ENDPOINT` 和 `LOOM_AI_VLLM_MODEL` 指定本机部署，默认使用插件的本地地址和模型配置。

## 正式启动入口验收

在 Loom 平台源码目录中，用独立发行身份构建主入口。发行身份决定应用数据目录。测试使用新的 `dataDirectory`，避免启动时复用已有扩展目录与偏好。

```powershell
$id = [guid]::NewGuid().ToString()
$dataDirectory = 'LoomAiCheck-' + $id.Substring(0, 8)
$run = New-Item -ItemType Directory -Path (Join-Path $env:TEMP $dataDirectory)
$utf8 = [Text.UTF8Encoding]::new($false)
$identity = @{ windowsAppId=$id; dataDirectory=$dataDirectory; githubOAuthClientId='' }
if (Test-Path -LiteralPath (Join-Path $env:LOCALAPPDATA $dataDirectory)) { throw 'Test identity already exists' }
[IO.File]::WriteAllText("$run/distribution.json", ($identity | ConvertTo-Json), $utf8)
cmake --preset ela-msvc-release -B "$run/platform" -DBUILD_TESTING=OFF "-DPLUGIN_RUNTIME_DISTRIBUTION_FILE=$run/distribution.json"
cmake --build "$run/platform" --target plugin_runtime_workbench
```

将 Loom 发行目录复制到 `$run/runtime`，用 `$run/platform/bin` 下的 `workbench.exe`、`workbench-update.exe` 和三个 `plugin_runtime_*.dll` 替换副本内同名文件。把要测试的扩展包放进副本 `system/packages`，在 `default-extensions.json` 的 `extensions` 数组中添加每个包的 `archive` 文件名和 SHA-256 `sha256`。为工作区创建 `session.yaml`，单装 LLM 时使用以下内容与独立的绝对 `historyDir`，并在该历史目录的 `models.ini` 中设置 `[General]` 分组及 `provider=replay`。

```yaml
formatVersion: 1
modules:
  org.loom.ai.llm: {manifest: module.json}
plugins:
  - id: loom.ai.llm
    plugin: loom.ai.llm
    module: org.loom.ai.llm
    config: {historyDir: D:/work/loom-ai-validation/history}
```

执行 `& "$run/runtime/workbench.exe" --workspace "$run/workspace" --bundle-fallback installer`，在 AI 页实际发送一条消息。完整组合在第二个临时工作区加入 Agent、Harness 和 Materials 对应的模块及实例，并用这一发行身份启动。在测试不同构建产物时重新生成发行身份，避免同版本的已安装记录盖过待测包。

安装测试 `ai.installed_llm_vllm_catalog` 单装 LLM，在命名工作区发起一次 WSL vLLM 合成问答。它从新会话搜索两条公开消息并跳回原回答，在新进程重新载入工作区后重做定位，最后核验未分组范围没有这两条命中。
