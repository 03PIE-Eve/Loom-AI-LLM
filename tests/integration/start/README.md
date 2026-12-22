# 开始页安装测试

## 固定 2.2.8 联装输入

工作台提交为 `3c7d30b4e19f0c2378ae169b1646095c59d06e2c20f414a0053aa7139afcc47f`，SDK 使用[正式包](https://github.com/03PIE-Eve/Loom/releases/tag/sdk-v2.2.8)。按[契约构建说明](https://github.com/03PIE-Eve/Loom-AI-Contracts/tree/ce8a42339c207ce50dd71b094a4ee75a39239921)从提交 `ce8a42339c207ce50dd71b094a4ee75a39239921` 安装 3.2.0。打开对应的 MSVC x64 环境，使用 Qt 5.15.2、Ninja、PluginRuntime 1.0.0 和 Python 3.9 以上版本。

在 LLM 仓根目录运行。示例用 `$loom` 指向干净的发行提交，`$archive` 指向 SDK 压缩包，`$work` 是未创建的验证目录。先按仓库 README 设置三个安装前缀。已有[清单](../installed-packages.json)中的归档时可追加 `--archives <目录>`，否则脚本通过 GitHub CLI 和 curl 下载。

~~~powershell
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$sdk = $env:PLUGIN_RUNTIME_WORKBENCH_SDK
python -I -B -m unittest discover -s tests/integration -p test_installed_inputs.py
python -I -B tests/integration/installed_inputs.py $work --loom $loom
python -I -B tests/integration/prepare_host.py --loom $loom --build "$work/host" --sdk $sdk --archive $archive
Copy-Item "$sdk/bin" "$work/purge/runtime" -Recurse
cmake "-DBUNDLE_INPUT=$work/defaults" "-DBUNDLE_DESTINATION=$work/purge/runtime" `
  "-DBUNDLE_LOCK=$work/bundle-lock.json" -DBUNDLE_WORKBENCH_CONTRACT=9 -P "$loom/cmake/StageDefaultPlugins.cmake"
$env:LOOM_AI_TEST_MODULE_BUILD = "$work/host"
$env:LOOM_AI_TEST_RUNTIME = "$work/purge/runtime"
$env:LOOM_AI_TEST_PACKAGES = "$work/packages"
~~~

归档按各自的正式标签、SHA-256、模块、DLL 和构建时工作台版本固定。三角色按工作台声明排序生成 `bundle-lock.json`。配置时复核源码、正式 SDK 安装树、五个私有库和实际运行的三个角色。发布版 LLM 1.6.0 使用原构建基线 2.2.0。工作流默认选择正式包，仅在手动传入制品编号后才使用通过同仓当前 main 校验的 2.2.8 重建候选，回执单列。

## 选择测试范围

使用 `$work/packages` 验收八包。要验证纯分析，另建仅含 LLM、UI、Session、Compaction、Agent、Harness 的目录。要验证四包，移除后两项。最小三包由测试在审阅时取消压缩。测试工作区只写合成资料，卸载输入由脚本另备在 `$work/purge`。

- `LOOM_AI_TEST_MODULE_BUILD` 指向构建同一提交 Loom 的 CMake 目录，供测试宿主链接私有模块加载器。
- `LOOM_AI_TEST_RUNTIME` 是含 `plugin_runtime_ui.dll`、桌面及工作区扩展模块目录的测试树。可将语言包的 `l10n.desktop.json` 放在根目录。
- `LOOM_AI_TEST_PACKAGES` 是同一批次的四个基础包所在目录。六包场景加入 Agent 和 Harness，实测无附件分析及停用后直接问答。八包再加入 Files 和 Materials。
- `-DLOOM_AI_TEST_ONLINE=ON` 注册 `start.github`，单独在正式发行可用后执行。使用工作台的 GitHub 搜索、配套审阅和安装接口，对照本地已验证的八个归档。目录中有 `loom_ai_capability_bridge.pluginpkg` 时同时核对独立桥。测试只确认在线安装，桥业务激活由桥仓的联装入口验证。
  测试中查询或下载已返回 WinHTTP 超时 12002 时，原操作最多重试两次并逐次记录。尚未完成的请求、限流、版本或摘要不符均直接判失败。安装提交不重试。
- `LOOM_AI_TEST_LIVE_VLLM` 仅在已经启动本机模型时指定。测试默认使用回环端口 8000，可用 `-DLOOM_AI_TEST_PORT=8013` 指定其他本机端口。只发送合成测试提问。省略模型名称时只测试安装与启停。
  `start.direct_vllm` 在最小三包工作区只放行两条指定问题。要求本机模型两轮都仅回答 `42`。检查第二次请求携带第一轮原文、每轮一次推理和一次有效计量。重开进程后检查两条运行记录、会话归属、答案及计量均不变，回放期间没有额外请求。

```powershell
Set-Location tests/integration
cmake --preset msvc-release "-DLOOM_AI_TEST_MODULE_BUILD=$env:LOOM_AI_TEST_MODULE_BUILD" "-DLOOM_AI_TEST_RUNTIME=$env:LOOM_AI_TEST_RUNTIME" "-DLOOM_AI_TEST_PACKAGES=$env:LOOM_AI_TEST_PACKAGES" "-DLOOM_AI_TEST_LIVE_VLLM=$env:LOOM_AI_TEST_LIVE_VLLM"
cmake --build --preset msvc-release
ctest --preset msvc-release -N
ctest --preset msvc-release --no-tests=error --output-on-failure --test-output-size-passed 4194304 --output-junit "$work/installed.xml"
```

`start.file_bindings` 通过真实 Files 声明边和租约检查 Session、UI。先注入同键错型服务，验证两项观察失败时父实例和未发草稿保留。纠正类型后，用扩展管理重建失败的消费者。正常迟到时两个子实例各前进一代，桌面重挂时旧输入框销毁，UI 0.14.4 在新输入框恢复文字，文件面板和服务绑定均保持唯一。撤下 LLM 后 Session 等待，恢复后旧引用失效，换代后的输入框为空。这里的显式恢复通过重新启用插件实现，未改变产品重试策略。

`start.invalid_packages` 在预览阶段分别拒绝契约 8、缺少工作台声明、仅接受上一批 UI 的配套范围和错误仓库标识。对照包必须能预览，所有预览均不得写入安装目录。安装 Materials 时验证引用随代次失效。另有 Harness 时使用独立合成材料所有者核对待审动作撤回和单次核销。开启生命周期测试后，三包问答中卸载并重挂真实桌面，四包单独停用并重挂 UI。

实时测试会在工作目录生成会话截图，并启动新进程验证冷启动后可以从侧栏回看记录。

### 使用回环模拟服务的技能、工作流与诊断验收

- `-DLOOM_AI_TEST_SKILL_MENU=ON` 注册 `start.skill_menu`。需要八个安装包。用两个同名技能版本核对选择前的范围说明、手动执行、自动选技、直接回答和双调用拒绝。三次启动逐条比对七次请求，确保未发送的附件仍在草稿、移走技能后可以回看原版本、停用 Agent 和 Harness 后仍可直接问答。

- `-DLOOM_AI_TEST_WORKFLOW_RECOVERY=ON` 注册 `start.workflow_recovery`。需要基础四包、Agent、Harness 和 Materials。测试仅让自己启动的临时宿主在合成摘要请求开始后以 86 退出。移除合成原件，破坏私有回执，确认重试不能读取或推理，再还原回执。校验同一任务三次运行、一次读取、一次成功摘要、再次冷开无请求。
- `-DLOOM_AI_TEST_DIAGNOSTICS=ON` 注册 `start.diagnostics`。需要基础四包和带 Runtime Logs 的工作台测试树。验证日志来源、关联码、分支与导出范围，以及没有输出服务时的问答。另用两个默认工作区和一个显式历史目录分别写入和冷开，核对三份独立数据库。

这些用例使用 Python 3.9 以上、临时配置、Qt offscreen 和本地回环模拟响应，不需运行 vLLM。测试专用 LLM 应使用编译期隔离的空凭据后端。仅切换 Qt 测试目录不能隔离 Windows 凭据库。

### 自动压缩与 Agent 上下文

两项测试需要 Python 3.9 及以上版本。仅使用临时配置、随机本机回环端口和合成资料，无需模型服务。可单独开启。

- `-DLOOM_AI_TEST_AUTO_PREFIX=ON` 注册 `start.auto_prefix`。要求四个基础包。五次启动覆盖首次压缩、复用、生成摘要途中点击停止、增量合并和冷启动回看。逐次核对计量和推理请求、原始问答、覆盖边界、摘要校验值与取消后保留的草稿。
- `-DLOOM_AI_TEST_AGENT_CONTEXT=ON` 注册 `start.agent_context`。另需 Harness 和 Materials，宿主提供测试 Agent。校验授权前不可读取、删去最早一对问答后的计量内容与实际生成内容相同，拒绝伪造资料、跨任务和重复使用凭据。最后核对历史、快照和批准记录。

### 恢复与离线目录

- `-DLOOM_AI_TEST_RETIREMENT=ON` 注册四项隔离回归。使用同批 UI、Session，另需 LLM、Compaction、Agent 和 Harness。LLM 使用不访问系统凭据的测试后端。运行 `ctest --preset msvc-release -R "question_recovery|team_retirement|template_recovery|template_schedule_receipts" --output-on-failure`。脚本在临时用户目录启动测试宿主和回环模拟服务，检查多批询问跨进程继续及取消、部分失败与 Agent 退役、预约撤销与改模失效、精确到期确认。模板恢复仅让本次创建的宿主在第二阶段请求挂起时以 87 退出，随后验证继续或取消时不会重跑已完成阶段。
- `-DLOOM_AI_TEST_SESSION_CATALOG=ON` 注册 `start.session_catalog`。需要基础四包和 Poppler 的 `pdftotext`、`pdftoppm`。临时库内使用合成记录，检查目录、移动与手动排序、跨会话重开、导出撤销、中文多页报告的可见页边距和内容。Qt 可能在裁剪区外保留一行文字，未裁剪的文本提取结果可能出现重复行。

### 手动卸载的离线验收

`start.installed_purge` 单独构建测试宿主，使用已安装的桌面、工作区扩展和真实插件清理接口。宿主只提供内存模型替身，不安装 LLM，也不调用系统凭据库。每次执行在构建目录的 `trials` 下创建独立测试配置，子进程退出后清除临时目录。测试通过扩展管理服务发起已确认的动作，不操作正式工作台或平台卸载程序。

准备与所用 SDK 匹配的 `LOOM_AI_TEST_MODULE_BUILD`。`LOOM_AI_TEST_PURGE_INPUT` 指向已核验的本地测试副本。其 `runtime/` 与上文的工作台测试树相同，`packages/` 仅放 UI、Session、Files、Harness 四个原生包。开启 Agent 场景时再加入 Agent 和 Materials。选择较短的构建路径，避免 Windows 的文件路径长度限制。

以下示例在 `tests/integration` 下运行，使用支持完全删除的 Agent 和 Harness。

```powershell
cmake --preset msvc-release "-DLOOM_AI_TEST_MODULE_BUILD=$env:LOOM_AI_TEST_MODULE_BUILD" "-DLOOM_AI_TEST_PURGE_INPUT=$env:LOOM_AI_TEST_PURGE_INPUT" -DLOOM_AI_TEST_PURGE=ON -DLOOM_AI_TEST_AGENT_PURGE=ON
cmake --build --preset msvc-release --target loom_ai_installed_purge
ctest --preset msvc-release -R '^start[.]installed_purge$' -V
```

- UI 检查普通卸载后偏好仍在，文件被占用时恢复两份工作区配置。完全删除后重新安装，应恢复默认设置和启用状态。
- Session 检查默认历史、先前指定和当前使用的两份自定义历史、SQLite 附属文件与目录登记。Files 只移除当前实例，重新安装仍可读取合成文档。
- Harness 检查原文副本、动作回执和提醒已消失，原文和同目录文档仍在。
- `LOOM_AI_TEST_AGENT_PURGE=ON` 运行资料摘要、需求覆盖、委派、团队与用户问询，核对检查点、锁文件、回执和提问库已删除，其他插件的历史与文档保留。

### 可选实时场景

在上面的 CMake 配置命令末尾加入下列开关，可单独使用，也可以同时启用。除离线升级外，以下场景都需要设置 `LOOM_AI_TEST_LIVE_VLLM` 并准备对应包，缺少配置或包会导致配置失败。

- `-DLOOM_AI_TEST_REFERENCES=ON` 需要 全部八个包及 Python 3.9 以上。八次启动验证无 Agent 目录文字引用、过期目录和工作区变化时拒绝、同名资料的两次快照、删除原件后只读回看与显式检索模式。回环服务校验四个请求并提供固定回复，模型名仅用于验证路由，不转发到推理服务。

- `-DLOOM_AI_TEST_BUNDLE_BASE=<前一批契约 9 正式包目录>` 启用 `start.bundle_upgrade`。仅用于同一工作台契约内两个入口和全部配套的版本区间同时变化的场景。第一批契约 9 发行包不能用契约 8 包作为起点。前后各提供 LLM、UI、Session、Compaction、Agent、Harness。核对两组配套审阅、确认防重、驻留版本、六包重开和自定义历史目录。
- `-DLOOM_AI_TEST_PREVIOUS_PACKAGES=<前一批包目录>` 启用离线 `start.package_upgrade`。两套包均须从契约 9 源码独立编译，目标 LLM、UI、Session 版本应更高。`next_patch.cmake` 仅用于隔离测试构建，可通过 `-DCMAKE_PROJECT_INCLUDE=<绝对路径>` 生成新补丁版本，禁止发布。验证缺包、审阅后篡改、配套复用、卸载范围、重启前后的实际版本。与文件面板开关合用时，两批各提供八包，目标 Files 版本同样应更高。`start.files_upgrade` 验证损坏副本拒绝、升级、撤下和恢复原包后的历史与权限。
- `-DLOOM_AI_TEST_RETRY=ON` 启用 `start.retry`。需要 Python 3.9 以上。临时回环服务为第二轮模拟一次失败，移除合成原件后重开工作台，先拒绝再确认重试。核验仅发送原提问和原快照，未发草稿保持原样。第三次启动后核对同一任务产生两次不同的运行和尝试，原失败记录未改写。

- `-DLOOM_AI_TEST_LOCAL_CATALOG=ON` 需要四个基础包、Python 3.9 以上。随机回环端口模拟模型列表，核对临时密钥和匿名刷新，仅向本机 vLLM 转发三轮合成问答。通过两次独立启动核对历史全文检索、工作区范围、归档只读和索引偏好。刷新和检索均不应产生额外推理。

- `-DLOOM_AI_TEST_LIFECYCLE=ON` 使用四个基础包，需要 Python 3.9 以上。测试中途停止生成、停用 UI 后后台完成回答、手动预览与还原摘要。在会话设置中先拒绝再同意自动压缩，通过本机模型的 `/tokenize` 实测预算，触发摘要、还原记录并撤销授权。独立用例 `start.measured_attachments` 在三次启动中核对默认关闭、重启保留、切换模型后撤销。逐次对比计量和推理收到的消息，验证包含获准的当轮附件、按次使用历史问答、仅本轮发送及旧附件原文隔离。
- `-DLOOM_AI_TEST_HISTORY=ON` 使用四个基础包和仅文本模型即可。发送合成文档，重开后拒绝再授权使用历史文字，单独引用回答中的部分文字，并验证只发送本轮。
- `-DLOOM_AI_TEST_IMAGES=ON` 使用四个基础包，需要本机 vLLM 已开启图片输入。测试在临时目录绘制几何图，确认发送后移除原件，重开会话核对历史图片字节和授权。复用时测试先取消再只发本轮，随后单独授权历史文字。测试只切换临时工作区内的图片开关，不修改 vLLM 服务。
- `-DLOOM_AI_TEST_FEATURES=ON` 需要全部八个包和支持工具调用及结构化输出的模型。测试计划勾选、资料审批和拒绝、工作区搜索及单独读取授权、用户询问、摘要技能、委派审核、团队双角色和需求覆盖工作流。用例重新打开各项报告，核对导出的 Markdown 与保存的内容。
- `-DLOOM_AI_TEST_PLAN_REVIEW=ON` 需要全部八个包、支持结构化输出的本机模型和 Python 3.9 及以上。独立用例 `start.plan_review` 分三次启动工作台，依次生成两份草案，重开后分别拒绝和批准，再次重开核对决定与清单进度。回环代理只放行生成草案的两次请求。测试核对三次启动前后的运行编号及草案摘要值，确认批准只发布可勾选清单。
- `-DLOOM_AI_TEST_READ_ARTIFACT=ON` 需要全部八个包和支持工具调用的模型。两次读取同一合成文件，核对默认不保留和另外勾选保留的差异。删除测试文件并重开会话，核对本地原文及摘要值。验证 UTF-8 选区超过 4096 字节时禁用引用，正好 4096 字节时可单独确认，仅随本轮问题发送。
- `-DLOOM_AI_TEST_FILE_PANEL=ON` 需要八个包及 Python 3.9 以上版本，仅使用标准库。`start.file_reattach` 在 200 次挂卸后复验面板唯一性、请求数和审批。独立用例 `start.file_panel` 验证字面查找、目录范围、路径通配、正则、失效命中、PNG 像素、PDF 翻页与替换、Markdown 格式切换、冷启动和 Files 停用再启用。临时回环代理只转发两条普通问答和一次确认后的文件发送，核对相对路径留在本地，模型与历史只收到文件名及已批准的版本。用例还只读检查临时会话库，确保预览内容没有写入历史。PDF 与图片均在本地预览，模型无需支持图片输入。
- `-DLOOM_AI_TEST_GOALS=ON` 需要全部八个包。测试自动标题授权、目标暂停与恢复，在新进程核对标题、目标状态和执行记录，并验证清除目标后仍能回看报告。
- `-DLOOM_AI_TEST_GOAL_SEARCH=ON` 启用 `start.goal_search`。需八个包、Python 3.9 以上。目标检索被拒后，重开并重新选定目录和批准查询。批准场景由本机 vLLM 选择工具并汇报，其余场景使用合成响应。核对工具调用编号、回执、工作区直接退役 Files、管理器等待用户停止后停用、移动会话后的取消，冷启动不重发。
- 同一目标检索开关注册 `start.goal_control_synthetic` 和 `start.goal_control_live`，分别用合成流和本机 vLLM 执行目标查询、提出暂停与再启动。核对原始调用编号、用量、报告与暂停共同落盘、用户明确恢复后新建运行和两次静默重开。
- `-DLOOM_AI_TEST_SEARCH_SKILL=ON` 启用 `start.search_skill`。需八个包、Python 3.9 以上。批准场景的两次计量、首次选工具和最终总结均转交本机 vLLM，逐条核对返回的工具编号。种子问答、拒绝与停用场景使用合成响应。检查审批过期、拒绝、Files 停用、21 条命中只发送前 20 条、重开不重放。回答可引用已批准的片段，其他会话事件只留位置和摘要值。技能与目标检索均核对没有额外的本地检索工件。
- `-DLOOM_AI_TEST_WORKSPACE_REVIEW=ON` 启用 `start.workspace_review`。安装 LLM、UI、Session、Compaction 和 Files 五包，使用 Python 3.9 以上。三次启动只连接本机合成服务。核对默认关闭、单轮授权、三种文件变更、模型请求不含文件差异以及重启后只留清单。
- `-DLOOM_AI_TEST_PERIODIC=ON` 启用 `start.periodic`。需八个包和 Python 3.9 以上。跨三个真实 UTC 分钟边界，四次启动工作台，确认拒绝不创建计划、源文档移除后两次到期按快照执行，再次重启不重播。工作台和模型服务应保持可用，单独预留约三分钟。
- `-DLOOM_AI_TEST_REMINDERS=ON` 需要全部八个包。创建并修改合成提醒，先拒绝再确认模型的取消建议。另一个提醒到期后，验证原有草稿未被改写，点击加入草稿才追加内容，始终不自动发送。
- `-DLOOM_AI_TEST_SCHEDULES=ON` 需要全部八个包。通过开始页授权即时资料摘要，分别预约资料摘要和需求覆盖工作流。验证拒绝预约不创建任务、删除合成文件后仍按已确认快照执行，并核对重新打开会话后的报告和执行次数。
- `-DLOOM_AI_TEST_SEARCH_RETENTION=ON` 启用 `start.search_retention`。使用同组八个包和回环合成服务，验证普通字面检索只有前 20 条进入模型，24 条可在本机回看。冷启动后打开第 24 条，篡改测试副本后再启动，只显示原先的 20 条且不会重新查询。
- `-DLOOM_AI_TEST_WORKSPACE_QUERY=ON` 启用 `start.workspace_query`。需要八个包、Python 3.9 以上。每个用例启动独立工作台并再次冷开。默认只使用随机端口的回环合成服务，无需配置模型。分别核验字面检索、路径通配、正则和命中后读取的批准与拒绝，检查每次计量、调用编号、审批与 Harness 回执。路径和正则各验证 24 条命中仅送出前 20 条，并用 Files 打开第 24 条，核对路径和 UTF-16 列位置。
- `-DLOOM_AI_TEST_WORKSPACE_QUERY_LIVE=ON` 可单独启用 `start.workspace_query_live`。另行指定 `LOOM_AI_TEST_LIVE_VLLM` 和 `LOOM_AI_TEST_PORT`。仅将通过同一范围检查的合成请求转交给本机 vLLM，每轮按模型返回的真实调用编号复核后续请求和回执。两种模式的验收结果分开记录。
