# 开始页安装测试

使用独立的测试配置和真实工作台模块。运行前安装当前 SDK、Qt 和 LoomAiContracts。打开 MSVC x64 终端，设置与仓库 README 相同的环境变量。

- `LOOM_AI_TEST_MODULE_BUILD` 指向构建同版本 Loom 的 CMake 目录，供测试宿主链接私有模块加载器。
- `LOOM_AI_TEST_RUNTIME` 是含 `plugin_runtime_ui.dll`、桌面及工作区扩展模块目录的测试树。可将语言包的 `l10n.desktop.json` 放在根目录。
- `LOOM_AI_TEST_PACKAGES` 是同一批次的四个基础包所在目录。加入 Agent 包时还需同时提供 Harness、Files 和 Materials。
- `LOOM_AI_TEST_LIVE_VLLM` 仅在已经启动本机模型时指定。测试使用回环端口 8000，只发送合成测试提问。省略时只测试安装与启停。

```powershell
Set-Location tests/integration
cmake --preset msvc-release "-DLOOM_AI_TEST_MODULE_BUILD=$env:LOOM_AI_TEST_MODULE_BUILD" "-DLOOM_AI_TEST_RUNTIME=$env:LOOM_AI_TEST_RUNTIME" "-DLOOM_AI_TEST_PACKAGES=$env:LOOM_AI_TEST_PACKAGES" "-DLOOM_AI_TEST_LIVE_VLLM=$env:LOOM_AI_TEST_LIVE_VLLM"
cmake --build --preset msvc-release
ctest --preset msvc-release
```

实时测试会在工作目录生成会话截图，并启动新进程验证冷启动后可以从侧栏回看记录。
