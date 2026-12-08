# 模型调用边界

LLM 插件拥有模型配置、凭据和传输。直接问答和 Agent 使用同一个网关。每次调用接受一次配置和输入快照，返回公开文本、工具请求或明确的失败状态。工具执行和权限审批由调用方的执行服务负责。

业务线程调用阻塞式 `runModel`，同一线程接收文本增量。取消谓词与界面寿命分开管理。禁用插件时先请求停止，等待工作线程退出，再销毁回调接收者。WinHTTP 使用异步句柄，等待传输通知时可观察取消，退出前等到系统释放回调资源。

适配器从 Windows 访问 WSL 提供的本机 vLLM Chat Completions。默认端点为 `http://127.0.0.1:8000/v1/chat/completions`。允许回环 HTTP 或 HTTPS；`localhost` 固定连接 IPv4 回环地址。每次请求直连且关闭重定向。本地服务可无密钥运行；若配置密钥，Windows 凭据管理器按完整的 vLLM 端点保存。发出请求前匹配已批准的端点和资料许可。模型调用方仅提交本轮允许的历史、附件和工具结果。

重放适配器与本地服务使用同一组请求类型和资料许可检查。重放可以按给定 `MaterialId` 请求一次 `read_material`，收到工具结果后返回确定性文本。vLLM 使用 Chat Completions SSE 流，支持文本增量、函数调用参数的分片合并与提供方报告的用量。实际工具调用取决于模型和服务端解析器配置。[vLLM 服务文档](https://docs.vllm.ai/en/latest/serving/online_serving/) · [模型用量](../../docs/model-usage.md)
