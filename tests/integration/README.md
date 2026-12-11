# 独立安装验证

本项目从已安装的 WorkbenchHost SDK、ABI 契约和 Loom 发行目录取得测试入口。探针用发行目录中的 Ela 桌面和工作区扩展管理器装配 Kernel，在隔离测试配置中审核和安装四个独立构建的真实扩展包。默认使用内置离线重放，覆盖正反向安装、单 LLM 首轮与追问、不同主版本的 Agent 服务、完整审批、停用与历史冷启动。

先激活与发行 SDK 一致的 x64 MSVC 工具链，设置 `PLUGIN_RUNTIME_WORKBENCH_SDK`、`PLUGIN_RUNTIME_QT5152_ROOT` 和 `LOOM_AI_CONTRACTS`。宿主装配探针还链接 Loom Release 的私有模块装载库，`LOOM_AI_TEST_MODULE_BUILD` 指向与测试 SDK 同一源码及工具链的 `ela-msvc-release` 构建目录。四个业务包均通过各自仓库的 SDK 消费入口构建。从本目录运行以下命令，将参数替换为本机绝对路径。

```powershell
cmake --preset msvc-release -DLOOM_AI_TEST_RUNTIME=<Loom运行目录> -DLOOM_AI_TEST_MODULE_BUILD=<Loom构建目录> -DLOOM_AI_TEST_LLM=<LLM包> -DLOOM_AI_TEST_AGENT=<Agent包> -DLOOM_AI_TEST_HARNESS=<Harness包> -DLOOM_AI_TEST_MATERIALS=<资料工具包>
cmake --build --preset msvc-release
ctest --preset msvc-release --no-tests=error
```

成功时会在对应构建目录的 `artifacts` 下留下宿主截图。包输入和 Loom 发行目录只读，工作区、历史库与扩展目录均使用本次测试独立的目录。

验证实际升级时，把 `LOOM_AI_TEST_PRIOR_PACKAGES` 设为保留原发布包的绝对目录，其中包括 `loom_ai_llm.pluginpkg`、`loom_ai_agent.pluginpkg` 和 `loom_ai_harness.pluginpkg`。其他参数仍指向本次候选包。用例 `ai.installed_package_upgrade` 先安装旧版并写入问答和批准读取记录，再从同一工作区分别审核、安装三个新版本。第三个进程打开原会话，验证历史和新的审批读取。工作区扩展管理器按模块 ID 与版本保留已安装包的指纹，变更包内容时需递增业务版本。

已启动本机 vLLM 时，可以追加 `-DLOOM_AI_TEST_LIVE_VLLM=ON`，再执行 `ctest --preset msvc-release -L live --no-tests=error`。一项测试只安装 LLM 包，在临时历史库发起固定合成问答。另一项安装全部四包，请求模型调用 `read_material`，验证审批后完成回答并显示资料引用。该用例要求本机模型与解析器支持 Chat Completions 工具调用。计划用例选择「制定计划」预设并勾选一项，在全新进程核对计划步骤、已勾选状态和原 Markdown 报告，并检查全过程无需资料、工具或审批。摘要用例验证单 LLM 预览并应用选定问答的真实模型摘要，重启后比对已存摘要和原始问答，再恢复完整历史。可通过 `LOOM_AI_VLLM_ENDPOINT` 和 `LOOM_AI_VLLM_MODEL` 指定本机部署，默认使用插件的本地地址和模型配置。

## 已安装的 Wuwe 资料工作流

工作流的两项 `live` 用例使用独立的 `workflowDir`、`journalDir` 和会话历史目录。`ai.installed_workflow_vllm` 在四包工作台的「读取资料并生成摘要」预设中发送带校验码的合成资料，实际批准一次读取，在本机模型回答中验证校验码和引用，并在新进程复查工作流时间线。

`ai.installed_workflow_recovery` 需要 Python 3.8 或更高版本。测试的回环 HTTP 服务只接收合成摘要请求。第一次请求抵达表示工具读取已落盘，此时测试暂扣响应并终止隔离的工作台进程。它在冷启动前把这条收据替换为损坏的测试数据，显式重试应结束且模型调用次数保持不变。恢复原收据后，再次从界面确认重试，测试把这次请求转发给已有的本机 vLLM。验收比对三个不同的 Run、同一个任务、唯一的工具记录、审批与完成事件、摘要和引用。另一个独立工作区验证拒绝后没有资料检出或模型请求。

仅运行这两项可用 `ctest --preset msvc-release -R installed_workflow --no-tests=error`。四个输入包的实际摘要会写入 CTest 日志，界面截图写入 `artifacts/workflow-*.png`。

## 已安装的工作区文件浏览器

验证工作区文件浏览时，再向安装测试的 CMake 配置传入 `-DLOOM_AI_TEST_FILES=<独立的 Files 插件包>` 和 `-DLOOM_AI_TEST_LIVE_VLLM=ON`。用 `ctest --preset msvc-release -R installed_workspace_files --no-tests=error` 运行。此用例在隔离的工作台中先单装 LLM 完成问答，再安装 Files，分别为两个具名工作区选择本地测试目录。在文件树中预览和切换文件后，只把最后明确加入本轮、获准发送的文件交给本机 WSL vLLM。

回环测试端点核对两次用户提交的实际请求。浏览、预览、重开及切换工作区期间的额外请求会使测试失败。第二个工作台进程复查工作区关联，并用同名新目录替换原根目录，验证旧授权不能读取替换后的目录。成功截图在 `artifacts/files-local-preview.png` 和 `artifacts/files-reopened.png`。

### 消息编辑器的工作区目录引用

传入真实的 LLM 和 Files 插件包，启用 `-DLOOM_AI_TEST_DIRECTORY_REFERENCE=ON` 后运行 `ctest --preset msvc-release -R '^ai\.installed_directory_reference$' --no-tests=error`。此用例使用本地合成回复，无需启动 vLLM。测试单装 LLM 时的普通问答，在各自绑定目录的两个工作区中用点击、Tab、右方向键和 Enter 选择相对目录，冷启动后比对带引号的引用，再分别移除子目录和替换同路径的登记根目录。回环端点与 SQLite 核对仅有两次明确发送，且目录引用只保留相对路径文字。失效时原草稿保留。设置 `LOOM_AI_DIRECTORY_REFERENCE_LLM_SHA256` 和 `LOOM_AI_DIRECTORY_REFERENCE_FILES_SHA256` 可固定验收包的摘要。

### 工作区文件内容搜索

在上述 Files 配置上启用 `-DLOOM_AI_TEST_FILE_SEARCH=ON`，同时传入 `-DLOOM_AI_TEST_PRIOR_FILES=<旧版 Files 0.1.0 包>`。`LOOM_AI_TEST_FILES` 指向支持搜索的新包。运行 `ctest --preset msvc-release -R installed_file_search --no-tests=error`。用例先在旧版浏览器中选择目录并预览文件，在扩展管理器安装新版后重启同一个工作区，再分别搜索整个目录和选定子目录。测试打开具体命中行，在文件被替换后复核旧结果失效，再重新搜索、打开并将新文件加入本轮。回环端点逐字段核对发往本机 WSL vLLM 的唯一请求。定位与过期提示的截图分别在 `artifacts/search-scoped-line.png` 和 `artifacts/search-stale.png`。

## Agent 上下文计量的安装验证

使用已安装的 Contracts 1.24 SDK、LLM 和 Materials 插件包，启用 `-DLOOM_AI_TEST_AGENT_CONTEXT=ON` 后运行 `ctest --preset msvc-release -R '^ai\.installed_agent_context$' --no-tests=error`。用例通过测试 Agent 发起真实的回环请求和资料审批，逐字段比较 `/tokenize` 与生成所用的模型、消息和工具定义。测试覆盖旧问答省略、最近问答和本轮资料回执保留、满预算、无效或重复的凭据，以及不支持计量时的离线 `ModelPort` 回退。回复由本地合成端点提供。可用 `LOOM_AI_AGENT_CONTEXT_LLM_SHA256` 和 `LOOM_AI_AGENT_CONTEXT_MATERIALS_SHA256` 固定验收包摘要。

### 保留大型读取结果并分段引用

使用真实的 LLM、Agent、Harness 和 Files 包，启用 `-DLOOM_AI_TEST_READ_ARTIFACT_REUSE=ON` 后运行 `ctest --preset msvc-release -R '^ai\.installed_read_artifact_reuse$' --no-tests=error`。用例在本机 WSL vLLM 核对搜索、读取、回答各自的计量和生成请求。显式勾选保留后，完整内容由本地 Harness 存储。停用 Files 和 Agent、移除源文件并重启后，测试验证通过当前工作区重新授权查看原文，取消和过长选择不会进入草稿，短片段经独立审批后只随当前问题发送。运行环境可通过 `LOOM_AI_TEST_READ_ARTIFACT_SYNTHETIC=1` 使用合成回环回复，可用 `LOOM_AI_READ_ARTIFACT_REUSE_SHA256` 固定 LLM 包摘要。

## 委派文字审阅的安装验证

安装支持 `delegated-review` 的 LLM、Agent 和 Harness，在本目录的 CMake 配置中添加 `-DLOOM_AI_TEST_DELEGATED_REVIEW=ON -DLOOM_AI_TEST_LIVE_VLLM=ON`，然后执行 `ctest --preset msvc-release -R installed_delegated_review --no-tests=error`。此项默认关闭，旧版本的四包和五包组合可继续复测。

测试在同一个会话先提交带合成附件的普通问答，再保留另一份附件草稿并选择「委派文字审阅」。回环端点逐字段核对一条审阅请求，实际转发给 WSL vLLM 的两条消息是固定审阅说明和本轮用户文字。用例从回答打开只读子会话，卸载 Agent 和 Harness 后在新进程中从页头目录再次打开。在两条入口路径上，测试先选定另一条父回答，再操作「返回父会话」，核对最终选中的回答与 SQLite 中原始审阅所属的父 Run 一致，同时比对导出的 Markdown 正文。截图保存在 `artifacts/delegated-review.png`、`artifacts/delegated-review-reopened.png`、`artifacts/delegated-child.png` 和 `artifacts/delegated-child-reopened.png`。

## Wuwe 技能安装验证

使用支持 Skills 的 LLM、Agent 及现有 Harness、Materials 成品，将 `-DLOOM_AI_TEST_SKILLS=ON -DLOOM_AI_TEST_LIVE_VLLM=ON` 添加到 CMake 配置。运行 `ctest --preset msvc-release -R installed_skills --no-tests=error`。这个选项默认关闭，既有安装用例仍可用相同参数复测。

测试在临时目录写入原生 Wuwe 清单和一份仅含文字的 `SKILL.md`，清单记录文件字节数和 SHA-256，再将目录作为已安装 Agent 实例的 `skillsDir`。在有历史附件的同一会话，经编辑器 `/` 菜单选择外部技能，经预设选择器调用内置「结构化摘要」。回环代理核对两次技能提交的角色、指令摘要及本轮输入，将通过检查的请求转发至本机 WSL vLLM。冷启动复查已选技能和公开激活记录，再移除目录配置，检查外部命令消失、内置技能可用，以及退出技能后的普通问答。菜单与最终摘要的截图分别在 `artifacts/skills-command.png` 和 `artifacts/skills-summary-report.png`。

## 会话提醒

配置 `-DLOOM_AI_TEST_REMINDERS=ON` 后，以安装好的 LLM 和 Harness 运行 `ctest --preset msvc-release -R installed_reminders --no-tests=error`。用例让宿主初始化 SQLite，在关闭的主历史库中放入空会话。用户创建提醒并退出后，复制实际数据库到另一个工作区，保留同一个会话标识和数据库内记录的随机种子。两个工作区共用测试用的 Harness 提醒目录，到期后先启动副本，验证原提醒仍待投递。原工作区重开时核对收件箱与桌面铃铛，再复查取消、冷启动及加入草稿。测试端点始终拒绝模型请求，并核对请求总数为零。

配置 `-DLOOM_AI_TEST_REMINDER_MANAGEMENT=ON` 后运行 `ctest --preset msvc-release -R '^ai\.installed_reminder_management$' --no-tests=error`。用例核对模型只收到原会话的临时别名、标题和时间，验收查询、新建、拒绝修改、更新、取消、手动编辑及冷启动。默认使用确定性的测试端点。设置 `LOOM_AI_TEST_REMINDER_MANAGEMENT_LIVE=1` 后将已核对的合成请求转发给本机 vLLM。可用 `LOOM_AI_TEST_REMINDER_PRIOR_AGENT` 和 `LOOM_AI_TEST_REMINDER_PRIOR_HARNESS` 指定旧包，分别验收手动提醒回退。

## 直接问答自动压缩

配置 `-DLOOM_AI_TEST_AUTO_COMPACTION=ON` 后运行 `ctest --preset msvc-release -R '^ai\.installed_auto_compaction$' --no-tests=error`。使用 LLM 0.21.0 或更新的独立安装包，通过模型设置开启自动压缩。测试检查 4096 token 上限内外的实际请求、冷启动无模型请求、后续问答复用摘要、取消后保留草稿以及增量摘要只读取新增覆盖的历史。SQLite 原始问答与摘要覆盖范围会在进程关闭后核对。默认使用确定性的回环测试服务。设置 `LOOM_AI_TEST_AUTO_COMPACTION_ENDPOINT` 为本机 4096 上下文 vLLM 的完整 HTTP `/v1/chat/completions` 地址后，基础验收将已核对的合成请求转发给该服务。可用 `LOOM_AI_TEST_AUTO_COMPACTION_MODEL` 指定模型，默认 `qwen35-4b`。

配置 `-DLOOM_AI_TEST_AUTO_TITLE=ON` 后运行 `ctest --preset msvc-release -R '^ai\.installed_auto_title$' --no-tests=error`。测试通过模型设置启用和关闭首轮自动标题，核对标题只收到有长度上限的首条问题，同时覆盖附件、自定义标题、无效结果、首轮取消和冷启动。设置 `LOOM_AI_TEST_TITLE_ENDPOINT` 为本机 vLLM 的完整回环 HTTP `/v1/chat/completions` 地址后，会额外验收真实模型输出与已保存标题一致。`LOOM_AI_TEST_TITLE_MODEL` 默认使用 `qwen35-4b`。

配置 `-DLOOM_AI_TEST_INDEXED_HISTORY_SEARCH=ON` 后运行 `ctest --preset msvc-release -R '^ai\.installed_indexed_history_search$' --no-tests=error`。测试只安装 LLM，在已初始化的独立历史库填入合成会话，核对默认字面顺序、开启后的相关度顺序、短中文和标点、命中定位、工作区和归档范围、关闭索引及冷启动。全过程核对模型调用数为零、原始历史未改动及历史目录无新增索引文件。

配置 `-DLOOM_AI_TEST_SESSION_CATALOG=ON` 后运行 `ctest --preset msvc-release -R '^ai\.installed_session_catalog$' --no-tests=error`。测试在独立历史库中核对平铺、工作区分组、工作区树、置顶顺序、目录同前缀、归档与工作区筛选、冷启动恢复展开偏好，以及标题和正文搜索命中后的定位。通过现有行菜单移动会话，再核对历史库只发生该会话的归属变更。模型请求数应为零。

配置 `-DLOOM_AI_TEST_SESSION_ORDER=ON` 后运行 `ctest --preset msvc-release -R '^ai\.installed_session_order$' --no-tests=error`。探针独立安装 LLM，从合成历史核对再次提问后的最近顺序、重试和分支、标题筛选下的手动移动、分组和平铺的独立顺序、归档位置、冷启动恢复以及切回最近提问。验收核对安装包摘要、历史库内容和模型请求数。指定 `LOOM_AI_SESSION_ORDER_PACKAGE_SHA256` 可固定待验收的安装包摘要。

配置 `-DLOOM_AI_TEST_REPORT_PDF=ON` 后运行 `ctest --preset msvc-release -R '^ai\.installed_report_pdf$' --no-tests=error`。探针只安装 LLM，从保存的会话、委派审阅及交付物目录导出 PDF。它检查过期保存对话框、保存失败后的重试、原 Markdown 导出、历史内容和模型请求数。产物目录 `artifacts` 保留 PDF 样本，其中 `report-unicode-multipage.pdf` 包含多页正文和中文引用。指定 `LOOM_AI_REPORT_PDF_PACKAGE_SHA256` 可固定待验收的安装包摘要。

配置 `-DLOOM_AI_TEST_DIAGNOSTIC_CODES=ON` 后运行 `ctest --preset msvc-release -R '^ai\.installed_diagnostic_codes$' --no-tests=error`。探针只安装 LLM，使用真实 Ela 和 Run Logs，核对实时和冷启动输出、复制授权、会话及归档范围、分支继承和原有 JSON v1 导出。模型响应由本机回环测试服务器提供。另开进程隔离公开输出服务，验证问答和本地关联码。指定 `LOOM_AI_DIAGNOSTIC_CODES_PACKAGE_SHA256` 可固定待验收的安装包摘要。

配置 `-DLOOM_AI_TEST_PLAN_REVIEW=ON` 并提供 `LOOM_AI_TEST_LLM` 和 `LOOM_AI_TEST_AGENT` 后运行 `ctest --preset msvc-release -R '^ai\.installed_plan_review$' --no-tests=error`。探针在两个工作区生成三份草案，验证冷启动恢复、Agent 暂时停用、明确批准和拒绝、跨会话及移组后的旧操作，以及批准后的清单只发布一次。回环服务核对每份草案仅发起一次结构化模型请求。指定 `LOOM_AI_PLAN_REVIEW_LLM_PACKAGE_SHA256` 和 `LOOM_AI_PLAN_REVIEW_AGENT_PACKAGE_SHA256` 可固定两份安装包。

配置 `-DLOOM_AI_TEST_CALENDAR=ON` 和 `-DLOOM_AI_TEST_PRIOR_HARNESS=<Harness 0.3.0 包>` 后，可用 `ctest --preset msvc-release -R installed_calendar --no-tests=error` 单独验收日历。用例先在安装旧 Harness 的工作区检查固定间隔编辑器，审核安装新 Harness，再通过同一会话创建每日、每周和五字段 Cron 规则。测试进程根据当前 UTC 时间推算下一次整分，在非本机 IANA 时区校对实际列表的当地日期、时间与规则。工作台退出后自然经过 Cron 时刻，再次启动时核对收件箱、桌面通知与下次执行时间，随后取消日程并冷启动复查。测试使用独立历史目录和调度目录，整个流程的模型调用数须为零。之前的安装验收可保留原包并关闭此选项。

## 回合文件变更审阅

在本机 vLLM 安装验收配置上开启 `-DLOOM_AI_TEST_WORKSPACE_REVIEW=ON`，将 `LOOM_AI_TEST_FILES` 指向提供差异审阅的新 Files 包，将 `LOOM_AI_TEST_REVIEW_PRIOR_FILES` 指向仅提供浏览和搜索的 0.2.0 包。运行 `ctest --preset msvc-release -R installed_workspace_review --no-tests=error`。探针先在旧版本关联目录，再原地升级。用户勾选本轮审阅后，本机测试代理收到首条问答才在该目录增、改、删合成文件，核对请求后转发给 WSL 模型。工作台完成回答时，测试逐项检查相对路径、增删行数和只读差异，随后在同一会话发送普通追问。重启后再次打开清单，核对正文释放提示，并从 SQLite 检查入库的回合元数据及问答。上一个版本的测试保留原有开关和包输入。

## 模型选择 Skill

开启本机 vLLM 和 `-DLOOM_AI_TEST_SKILL_ROUTING=ON` 后运行 `ctest --preset msvc-release -R installed_skill_routing --no-tests=error`。用例在可信目录准备两个不同版本的同名技能，每份指令含独立的合成校验词。先验证单装 LLM 的普通问答，再安装 Agent 并显式选「自动选择技能」。回环代理核对公布的目录与函数枚举，从 WSL 流式回答中读取实际选择的版本，再比对下一次请求中的精确技能指令和本轮问题。第二个问题要求模型直接作答。另向同一入口返回合成的违规工具批次，检查回合终止与后续请求数。重开后从界面及历史库核验成功激活的精确身份。

## 工作区图片、PDF 与 Markdown 预览

开启本机 vLLM 和 `-DLOOM_AI_TEST_MEDIA_PREVIEW=ON`，将 `LOOM_AI_TEST_FILES` 指向支持媒体预览的包，将 `LOOM_AI_TEST_MEDIA_PRIOR_FILES` 指向 0.3.0 Files 包，运行 `ctest --preset msvc-release -R installed_media_preview --no-tests=error`。用例先通过单装 LLM 完成一次问答，再关联目录、验证旧 Files 的文本读取并原地升级。探针用 Qt 生成双色 PNG 和每页底色不同的 PDF，从工作台实际显示的图像取样，检查翻页及回到上一页。替换同路径 PDF 后验证旧快照不能继续翻页，并重新打开新版。Markdown 的原文和格式预览使用同一份文本。随后发出普通追问，回环代理和历史库分别核对全过程的模型请求与附件数。

## 单 LLM 图片问答

配置 `-DLOOM_AI_TEST_IMAGE_ATTACHMENT=ON` 后运行 `ctest --preset msvc-release -R '^ai\.installed_image_attachment$' --no-tests=error`。用例只安装 LLM，验证模型设置、图片逐轮确认、源文件替换拒绝、模型请求中的完整像素、后续纯文本以及冷启动历史。默认由测试回环端点返回流式回答。试验使用合成图片，验收截图位于 `artifacts/image-answer.png` 和 `artifacts/image-reopened.png`。

配置 `-DLOOM_AI_TEST_HISTORY_IMAGE_REUSE=ON` 后运行 `ctest --preset msvc-release -R '^ai\.installed_history_image_reuse$' --no-tests=error`。用例在两个会话保存同名但像素不同的图片，删除源文件后检查历史引用、取消和更换模型端点后的重新授权。当前端点对比计量与生成的完整本轮输入和用量。冷启动用例检查原快照和新快照，并确认摘要不匹配的图片无法复用。默认使用本机合成回复，设置 `LOOM_AI_TEST_HISTORY_IMAGE_REUSE_ENDPOINT` 和 `LOOM_AI_TEST_HISTORY_IMAGE_REUSE_MODEL` 可使用已启用视觉能力的本机 vLLM。

本机视觉模型就绪后，可将 `LOOM_AI_TEST_IMAGE_ENDPOINT` 设为它的完整回环 HTTP `/v1/chat/completions` 地址，将 `LOOM_AI_TEST_IMAGE_MODEL` 设为模型 ID。模型 ID 默认采用 `qwen35-4b`。测试先在回环代理核对合成图片像素和发送范围，再转发请求并核对模型识别出的颜色。它用同一回答作为后续纯文本请求的验收基准。

## 会话目标工作轮与恢复

开启本机 vLLM 和 `-DLOOM_AI_TEST_GOAL_ROUNDS=ON`，将 `LOOM_AI_TEST_GOAL_PRIOR_AGENT` 指向支持技能的 Agent 0.4.0 包，运行 `ctest --preset msvc-release -R installed_goal_rounds --no-tests=error`。测试先验证旧 Agent 可用于原有安装组合下的直接问答，单装 LLM 的直接问答完成后再启用新版 Agent。使用 `/goal` 启动文本目标，从本机模型返回中读出第一轮实际生成的词，核对后续请求使用相同报告。普通追问只使用普通会话历史。

恢复用例在 WSL 实际完成第二次回复后拦住响应，终止桌面进程。冷启动显示已完成的第一轮报告和第二轮的中断状态。首次打开期间模型请求为零。选择恢复后，第三轮使用已提交的第一轮报告，生成新运行记录并完成目标。测试核对同一目标、会话、修订号及三个不同的运行记录。

## Agent 工作区检索

开启本机 vLLM 和 `-DLOOM_AI_TEST_AGENT_WORKSPACE_SEARCH=ON`，为 `LOOM_AI_TEST_FILES` 提供支持检索的 Files 包，为 `LOOM_AI_TEST_SEARCH_PRIOR_HARNESS` 提供旧 Harness 包。运行 `ctest --preset msvc-release -R installed_agent_workspace_search --no-tests=error`。旧 Harness 保留现有 Agent 预设。测试随后使用新版安装组合，在两个子目录放置相同查询词和不同内容，从界面只选择其一。回环代理核对实际 WSL 返回的原始工具调用标识和参数。批准后，第二次模型请求只包含获准目录的匹配节录，工具正文摘要与已提交的 Harness 收据相同。拒绝的运行保持未取用范围、无结果和无模型续调。

开启 `-DLOOM_AI_TEST_WORKSPACE_QUERY=ON`，将 `LOOM_AI_TEST_FILES` 指向 Files 0.5.0，将 `LOOM_AI_TEST_QUERY_PRIOR_FILES` 指向 0.4.0 包。运行 `ctest --preset msvc-release -R '^ai\.installed_workspace_query$' --no-tests=error`。用例验证旧包的字面查找并原地更新同一工作区，在右栏验证子目录范围、递归与花括号通配、忽略文件、路径筛选、UTF-16 列和零宽正则命中。替换文件使旧命中失效，冷启动后重新查询得到新版本。回环审计和 SQLite 核对全程零模型请求和零会话材料。截图保存在 `artifacts/workspace-pattern-*.png`。

探针从结果卡打开已核验的文件行。冷启动后用保存的命中元数据再次打开，替换原文件后检查旧卡片拒绝预览新版内容。测试同时核对 SQLite 持久化的摘要、相对路径和行号。截图写入 `artifacts/agent-search-*.png`。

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
