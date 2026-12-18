# Loom AI LLM

## 1.6.0

适配 Windows x64 的 Loom 2.2.0 和工作台契约 9，使用 PluginRuntime 1.0.0、AI Contracts 3.2.0 重新构建。安装时需 UI 和 Session 各 0.14.x，可选 Compaction 0.6.x。旧契约的原生包不能混装，换版须重启。

本次未执行 LLM 测试，模型发现、凭据、计量、流式请求和取消仍待复验。

## 1.5.0

切换至 AI Contracts 3.1.0，更新 UI、Session 和可选压缩的配套范围。模型调用继续使用通用回环网关，无需安装能力桥。

适用于 Windows x64 的 Loom 2.1.0 和工作台契约 8。更新后重启工作台生效。

## 1.4.0

模型网关按配套清单安装 UI 和 Session，可在审阅中取消压缩。基础问答支持回环模型、流式输出、取消及桌面重挂。

适用于 Windows x64 的 Loom 2.1.0 和工作台契约 8。更新后重启工作台生效。
