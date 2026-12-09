# Loom AI LLM

LLM 是提供 AI 会话页的独立 Qt 业务插件。页签及打开命令归属当前插件实例。会话页通过控制器连接公开历史与模型适配器，单装后即可使用。相邻业务仓通过安装的公共契约接入。

## 构建和验收

使用与安装 SDK 一致的 x64 MSVC、动态 CRT 和 Qt 5.15.2。在开发者终端将 `PLUGIN_RUNTIME_WORKBENCH_SDK`、`PLUGIN_RUNTIME_QT5152_ROOT` 指向安装前缀。

```powershell
cmake --preset msvc-release
cmake --build --preset msvc-release
ctest --preset msvc-release
cmake --build --preset msvc-release --target loom_ai_llm_package
```

插件通过扩展管理器安装。实例配置可以指定绝对路径 `historyDir`，也可以在页签中选择本次使用的数据目录。真实模型使用本机 vLLM 的 OpenAI 兼容接口，默认地址为 `http://127.0.0.1:8000/v1/chat/completions`，默认模型为 `qwen35-4b`。服务启用认证时可按端点将密钥保存在 Windows 凭据管理器。离线重放模式用于可复现的回归测试。

已启动本机 vLLM 后，可在配置阶段设置 `-DLOOM_AI_LIVE_VLLM_TESTS=ON`，并执行 `ctest --preset msvc-release -L live --output-on-failure`。测试在临时历史库中发送合成消息，验证连续两轮回答和取消。可通过 `LOOM_AI_VLLM_ENDPOINT`、`LOOM_AI_VLLM_MODEL` 指定其他本机部署。

## 会话目标

启用支持目标运行的 Agent 后，通过「目标」或输入 `/goal` 打开目标面板。填写目标和最大工作轮数，核对接收模型与端点后启动。Agent 使用 Wuwe 执行各轮，会话展示已完成的报告。暂停执行、切换会话或退出工作台会解除续跑许可。打开原会话后可以查看已完成的报告，再通过目标面板选择恢复。

## 工作区文件

安装独立的工作区文件插件后，在 AI 页左侧选择一个命名工作区，点击「浏览工作区文件」并选择目录。目录树按需展开，选择 UTF-8 文件可在右栏预览。要将该文件用于当前问题，请点「加入本轮资料」，再在输入框下确认本轮资料将发往的模型端点。发送时重新核对目录身份、文件摘要和会话归属，历史保存本轮受理的确切字节。清除关联可随时解除工作区与目录的绑定。

Markdown 文件可在原文和格式化视图间切换。格式化视图在本机解析文档，嵌入图片使用空白占位，链接仅显示文字。装有 Files 0.4.0 时，右栏也可预览 PNG、JPEG、BMP、GIF 首帧、WebP 和 PDF。图片可适应窗口或以原始预览尺寸查看。PDF 翻页核对首次打开的文件摘要，源文件修改后可以点击「重新读取首页」。图片和 PDF 预览的数据仅用于本机展示。

同时启用支持工作区检索的 Agent 和 Harness 后，在相应会话中选择预设「查找工作区内容」。可选择整个已关联的目录，或先在文件树中选定子目录。发送前确认本机模型和目录范围。模型提出查询后，单独批准才能检索并发送受限的匹配节录。「本轮工作区匹配」保留相对路径、行号和摘要，重开后仍可验证原文件并定位匹配行。
