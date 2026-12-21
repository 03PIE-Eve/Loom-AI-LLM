# Loom AI LLM

LLM 1.6.0 使用工作台契约 9。本轮联装目标为 Loom 2.2.8。提供 `loom.ai.gateway`、`loom.ai.model-settings` 和 `loom.ai.model-catalog`。负责本机模型列表、模型设置、系统凭据、上下文用量测量、流式调用和取消。插件不创建页签，也不直接读写会话数据库。

使用可选[能力桥](https://github.com/03PIE-Eve/Loom-AI-Capability-Bridge)时，网关只负责计量、传输通用工具定义和解析模型回包。工具授权、原生审批与动作回执留在各自的插件中。缺少桥和平台服务时仍能直接问答。

## 使用

在 Loom 的扩展管理中安装 LLM。安装预览同时列出必需的 [UI](https://github.com/03PIE-Eve/Loom-AI-UI) 0.14.x、[Session](https://github.com/03PIE-Eve/Loom-AI-Session) 0.14.x 和默认选中的可选 [Compaction](https://github.com/03PIE-Eve/Loom-AI-Compaction) 0.6.x。本地安装时将对应安装包放进同一目录，换版后重启工作台。缺少 UI、Session 或 LLM 时，「开始」页不显示会话箭头。

打开「开始」页抽屉，点击模型名称，再点击「管理模型」。填写本机 vLLM 的回环端点，例如 `http://127.0.0.1:8000/v1/chat/completions`，刷新模型列表或输入模型 ID，保存后即可发送。无需先配置工作区文件夹。图片输入需当前模型已支持并手动开启。停用压缩后仍可短问答。

刷新列表时，当前已保存的端点可以使用原密钥。切换地址或选择清除密钥后默认匿名刷新。新输入的密钥可用于本次刷新，只有保存设置后才会按端点存入 Windows 凭据管理器。

选择完全卸载 LLM 才清理本插件设置和凭据。会话数据由 Session 单独管理。从契约 8 升级前请备份工作区和用户数据，按契约 9 重新安装整套插件。保留原工作台与原配套包用于回退。本版不自动导入旧 LLM 历史和设置。

## 卸载与验证

普通卸载保留模型设置。选择完全清除时，网关移除本地模型设置文件及当前 Windows 用户下所有符合本插件完整目标格式的本机 vLLM 凭据。清理范围可跨工作区。凭据清理失败会返回错误并保留设置文件以便重试，已删除的凭据无法回滚。

为了避免在开发机验证清理时触及真实凭据，网关将清理逻辑与系统调用分开，生产入口绑定 Windows 凭据 API，独立测试只绑定内存替身。运行 `ctest --preset msvc-release -R "^loom_ai[.]gateway_data_isolated$"` 会先检查导入表，再使用独立临时目录验证归属、并发删除、部分失败与重试。此用例不执行系统卸载。

## 开发与验收

[安装测试说明](tests/integration/start/)列出 2.2.8 发行源码、正式包清单和隔离目录。CI 默认验证无推理用例，本机 vLLM 验证另行指定模型。

使用 Windows x64、MSVC、Qt 5.15.2、Workbench SDK 2.2.8（PluginRuntime 1.0.0）和单独安装的 [LoomAiContracts 3.2.0](https://github.com/03PIE-Eve/Loom-AI-Contracts/tree/ce8a42339c207ce50dd71b094a4ee75a39239921)。设置 `PLUGIN_RUNTIME_WORKBENCH_SDK`、`PLUGIN_RUNTIME_QT5152_ROOT`、`LOOM_AI_CONTRACTS`。

```powershell
cmake --preset msvc-release
cmake --build --preset msvc-release
ctest --preset msvc-release
```

[网关设计](docs/gateway-v2.md) · [真实宿主测试](tests/integration/start/)。本地模型联调单独启用。
