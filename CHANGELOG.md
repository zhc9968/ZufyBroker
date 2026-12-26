# Changelog

## 2.8.0

- 协议升为 9，管道与单例命名空间切到 `.v9`。用户侧 `ping` 重命名为 `status`
  并扩展为整个 Broker 的结构化运行快照：版本/协议/实例/PID/启动时间、8 路
  worker 的 ready/busy 数、活动/运行中/已挂起/保留完成任务统计、审计计数与
  写盘错误、当前策略、暂停状态与原因/时长、Windows 环境快照、能力目录摘要；
  `ping` 仅保留为兼容别名，MCP 的 `zbroker_status` 同步返回完整 `data`。
- UI 服务概览新增“暂停服务 / 恢复服务”，暂停前用 ZufyUI 确认框填写原因；
  暂停徽章、tooltip、概览提示与 `status` 都显示原因。暂停是服务端闸门：
  不停服务进程、不自动挂起现有任务；默认允许 `status/capabilities/environment`、
  任务查询、只读结构化操作及 terminate/suspend/kill/shutdown，拒绝新任务、
  wait、resume 与变更型操作并返回带原因的 `SERVICE_PAUSED`。UI 进程内仍可
  恢复、改策略、终止/挂起任务；`BrokerService::ResumeTask` 自身也拒绝暂停调用。
- 新增策略 `AllowBasicResponsesWhilePaused`（默认开启）及安全设置实时开关；
  关闭后暂停期间所有管道连接在读帧前静默断开，连 `status` 也不返回任何帧。
- 新增 `environment`、`capabilities` 两个只读查询和 C++ API
  `GetEnvironmentViaBroker`、`ListCapabilitiesViaBroker`、`StatusViaBroker`。
  环境感知覆盖 OS/build/UBR、原生与进程架构、session、提升/完整性、用户 SID、
  路径、处理器/内存/系统盘、代码页/区域、cmd/PowerShell 可用路径。
  能力目录由代码固定生成，包含每项用途、读写性、暴露面、策略门、暂停规则、
  权限档与 JSON 参数 schema。
- 新增固定结构化系统操作 `RunSystemOperation` 与 CLI `system`：
  `environment.get`、`process.list`、`process.get`、`service.query`、
  `filesystem.stat`（只读）和 `filesystem.create_directory`（变更）。Broker
  验证操作/参数/工作目录/权限/确认/暂停，再以同一 EXE 的私有 `--system-op`
  helper 在所选真实令牌下执行；参数经 STDIN UTF-8 JSON 传递，不经过 shell，
  不进入命令行或审计目标。CLI 支持 `--params`、`--params-file`、`--params-stdin`。
- MCP 增加 `zbroker_capabilities`、`zbroker_environment`、
  `zbroker_system_operation`，工具总数从 9 增至 12；MCP 进程仍为普通权限，
  不改策略、不提权，所有新工具继续经过 Broker 管道认证与暂停闸门。
- 安全默认值收紧：新安装默认 `ConfirmRun=true`、`ConfirmKill=true`、
  `ConfirmTrustedInstaller=true`，已有显式策略不被覆盖。`TerminateTask` 与
  `KillProcess` 一样区分 UI 来源，避免窗口已人工确认后重复弹框。
- `CreateProcessW` / `CreateProcessWithTokenW` 不再把 `lpApplicationName` 留空：
  新增安全命令行应用解析，支持带引号路径、唯一无引号带空格路径与 PATH 搜索；
  存在 `Program.exe` / `Program Files\...` 歧义时明确失败，测试覆盖该分支。
- 工程维护：`AGENTS.md` 重写为 protocol 9/暂停/能力/结构化操作的真实约束；
  `build.ps1` 默认只检查 BOM/编码并报错，只有 `-FixEncoding` 才修改源码；
  新增 GitHub Actions CI 与 tag 自动构建、测试、SHA-256、GitHub Release 流程。
  测试覆盖暂停矩阵、静默策略、环境/能力/结构化操作、MCP 接线、路径歧义等；
  测试总数为 `674 passed, 0 failed`。

## 2.7.2

- 任务管理页完成真正的数据合并：移除上下两个 TableView、双筛选器和 SplitView，
  改为单一 8 列“统一任务与请求”表。`TaskSnapshot` 与 `AuditEvent` 仍是独立
  低层数据源，UI 按结构化 `taskId` 将任务相关审计合并到任务行；没有任务快照
  或 `taskId=0` 的请求保留为“仅请求/请求 #序号”行，不再在两张表重复出现。
  孤立但带相同 `taskId` 的审计事件会按该 ID 归组，不会因任务快照过期丢失或拆分。
- `AuditEvent`/审计 JSONL 新增可选结构化 `taskId`。RunProcess、RunInteractive、
  SessionRedirect、任务终止、挂起、恢复、任务树操作以及 UI 拒绝终止都会写入
  对应任务 ID；`taskId=0` 的无任务事件保持原有 JSON 兼容格式。
- 统一表支持实时关键词搜索与 8 档筛选：全部对象、活动任务、运行中、已挂起、
  已完成/成功、失败、已拒绝、仅请求；标题栏实时统计可见/总数、任务、仅请求与
  活动数。右键菜单按行类型提供复制单元格、整行、完整详情（含任务关联审计历史）、
  终止/挂起/恢复，以及复制当前筛选列表、打开日志、刷新和勾选式“包含子进程树”；
  全部 8 列每个单元格均设置完整 tooltip，最后一列自动填充剩余宽度。
- 刷新模型继续保留增量快照比较与 400ms 节流，避免无变化时重装 TableView 单元格
  provider；窗口缩放时重算最后一列宽度。新增 `ActivityModel` 单元测试覆盖任务/
  审计归并、孤立审计分组、筛选、搜索、详情、tooltip 与制表符复制；测试总数
  提升到 524。

## 2.7.1

- 服务概览移除“最近请求/审计表/筛选”整块，只保留服务状态、统计卡片、PID
  复制和基础操作；相关块完整迁移到任务管理页，任务页通过可拖动上下 SplitView
  统一展示代理任务与最近审计请求，避免两个页面重复。
- 首页增加操作提示与短暂复制反馈，审计复制/筛选/右键菜单/打开日志能力随表
  一起迁移；任务与审计 API 保持完整：CLI `tasks list|status|wait|terminate|
  suspend|resume`、C++ `BrokerClient` 对应函数、MCP 9 个 `zbroker_*` 工具。
- 明确安全边界：持久策略仍只允许提升后的 ZBroker UI 进程写入，刻意不开放
  CLI/MCP `policy set`，否则同用户任意进程都能修改设置；调用者名单改名为
  “来源参考名单（非安全边界）”，提示父进程 ID/镜像可通过
  `PROC_THREAD_ATTRIBUTE_PARENT_PROCESS` 等方式伪造。同用户强防误用依赖
  UI 确认策略，而非父进程名单。

## 2.7.0

- 新增 `ZBroker.exe mcp [--stdio]`：单 EXE 内置 MCP（Model Context Protocol）
  Server，通过 STDIO 逐行 JSON-RPC 2.0 为 Agent 宿主提供工具。MCP 进程以普通
  权限运行，只代理到已认证的 Broker 命名管道，不自行提权、不绕过策略/确认/审计。
- MCP Server 为 dual-era（双代兼容）：同时支持 modern `2026-07-28`
  （`server/discover`、每请求 `_meta`、`resultType`、`ttlMs`/`cacheScope`）
  与 legacy `2025-11-25` 及更早常用版本的 `initialize` 握手。
- 首版暴露 9 个工具：`zbroker_status`、`zbroker_run`、
  `zbroker_list_tasks`、`zbroker_task_status`、`zbroker_wait_task`、
  `zbroker_terminate_task`、`zbroker_suspend_task`、`zbroker_resume_task`、
  `zbroker_kill_process`；每个工具带 JSON Schema、标题、说明与
  `readOnlyHint/destructiveHint/idempotentHint/openWorldHint` 注解。
- `zbroker_run` 强制显式权限层，不隐式套 shell，不把 `admin` 作为默认值；
  支持有界 capture、自然启动类、真实控制台与工作目录，返回结构化结果。
- 新增独立 `MiniJson`（严格 UTF-8 JSON 解析/序列化、Unicode 代理对、数字/对象
  校验）和 MCP 会话测试；测试总数提升到 478。新增中文 [MCP.md](MCP.md)：
  解释 MCP/Host/Client/Server/STDIO/JSON-RPC/Tool/`_meta`/modern/legacy 等术语，
  并给出 Claude Desktop、Cursor、VS Code、Codex 的配置样例和安全边界。
- 当前 MCP 首版不含 resources/prompts、`progressToken` 进度通知、
  `subscriptions/listen` 事件订阅或 Streamable HTTP；事件订阅 API 为下一优先级。

## 2.6.7

- 重写中英文仓库首页 README，补充项目定位、核心功能、系统要求、快速开始、
  权限分层、运行模式、任务管理、界面、安全策略、C++ 客户端 API、审计边界、
  构建测试、目录结构、贡献方式、第三方组件与许可证状态说明；同时把
  `app.rc`/`app.manifest` 中遗留的 Windows 文件版本从 2.6.3.0 同步为 2.6.7.0。
- 添加根目录 MIT `LICENSE`（Copyright 2026 zhc9968），同步中英文 README
  的许可证段落。
- 服务概览审计表增加顶部实时筛选：关键词输入框在时间、PID、客户端/调用者
  镜像、命令、权限、目标和结果中做不区分 ASCII 大小写的多关键词 AND 匹配；
  结果下拉框提供“全部结果 / 拒绝或失败 / 成功 / 拒绝 / 失败 / 信息”，
  不再把“只看拒绝或失败”放进右键菜单，也不在底部增加按钮。
- 任务管理页增加顶部实时筛选：关键词输入框匹配任务 ID、PID、状态、权限、
  命令、调用者、时间与工作目录；状态下拉框提供“全部状态 / 活动任务 / 运行中 /
  已挂起 / 已完成 / 失败”。筛选周期与列表刷新独立，输入或切换下拉立即生效。
- 表格语义高亮：任务状态列按运行中、已挂起、已完成、失败着色；审计结果列按
  成功、拒绝、失败、信息着色。其它列保持主题默认色，主题切换继续生效。
- 两张表的摘要分别显示“筛选后 / 筛选前”数量，筛选状态变化不会重复绑定表格或
  触发布局；复制全部与右键菜单操作均作用于当前筛选后的可见视图。

## 2.6.6

- 任务页右键菜单中的“包含子进程树”“显示已完成”改为固定文案的勾选项，
  状态变化只改变前面的勾，不再把菜单文字改成“隐藏/显示”或“任务/任务树”；
  终止、挂起、恢复项固定为“终止任务 / 挂起任务 / 恢复任务”，实际是否作用于
  进程树由“包含子进程树”的当前状态决定。
- 移除任务页底部与右键菜单重复的“包含子进程树”“显示已完成”开关，两个选项
  只保留在任务表右键菜单中；底部只保留操作结果和状态反馈。
- 安全设置页移除“立即写回”“重新加载”按钮；所有开关、名单模式和名单内容仍
  实时写入当前实例 HKLM 策略，页面只显示保存结果。
- 任务表右键新增“复制全部任务（制表符分隔）”，审计表右键新增“复制全部审计
  记录（制表符分隔）”；无数据时菜单项保持固定位置但禁用，便于直接导出当前视图。
- 核对代码、测试和文档：`--window=auto` 自然窗口启动类仍是受 `AllowWindow`
  控制的现行能力，并未弃用，因此本轮保持不变。

## 2.6.5

- 服务概览、任务管理、安全设置三页改用真正的 ZufyUI `Page` 容器并设置 16 DIP
  内边距，修复普通 `ColumnBox` 被 `TabView` 包进 `Page` 后 `SetMargin` 不生效、
  卡片和表格贴边的问题。
- 任务管理页移除终止、挂起、恢复、刷新按钮，统一改为表格右键菜单：任意任务行
  支持复制当前单元格、复制制表符分隔整行、复制完整任务详情；未结束任务可按
  是否包含子进程树终止、挂起或恢复，空白/表头区域可刷新和切换“显示已完成”。
- 审计表右键菜单同样支持复制单元格、整行与完整审计详情，并可直接打开审计日志。
- 任务表和审计表的所有单元格通过 `TableView::SetCellToolTip` 提供完整悬停
  tooltip；安全设置开关行、任务开关和服务统计卡片也补充了详细 tooltip。
- 服务概览“服务进程”卡片可点击，点击后复制当前服务 PID 到剪贴板，并在最近
  请求标题区显示复制结果反馈。

## 2.6.4

- 修复终端、执行记录和调用者名单被聚焦后 UI 线程持续满速重绘：ZufyUI 2.3.4
  的 `TextEdit` 把光标闪烁视为常驻动画，窗口会按 vblank 无限重绘。Broker 改用
  自己的 16ms UI 定时器以 530ms 节拍绘制光标；命令/目录 `TextBox` 和确认框输入
  使用常亮光标，不再常驻动画。
- 输出刷新改为每 50ms 一批、每批最多 32 KiB（20Hz）。10 万行历史下 29 KiB
  追加约 3.7ms，与 7 KiB 批次成本接近而吞吐约 4 倍，既保持输入响应也加快排空。
- `TerminalBuffer::Trim` 不再在每个输出批次扫描全部历史行检查列宽；行宽已由
  写入和 CSI 路径增量限幅，并新增超宽输入与 CSI 光标前移的回归断言。
- 审计表、任务表、统计标签改为仅在快照或文本确实变化时更新，消除 400ms
  定时刷新引发的无意义整窗布局与重绘。

## 2.6.3

- `TerminalBuffer` 在每批输出期间记录轻量文本变更提示：纯追加、
  “删除前缀 + 追加”、尾字符覆盖和清屏。`TerminalEdit` 对纯追加/滑窗直接调用
  `ReplaceRange`，不再每次扫描比较几十 MB 的完整 transcript；只有覆盖进度字符、
  CSI 改写等罕见路径回退通用 diff。
- TerminalBuffer 增加追加、覆盖和批量裁剪的 diff 提示断言。

## 2.6.2

- STDIO 原始字节链路与显示解码解耦：协议、客户端回调和 UI 会话状态只保存原始
  bytes + 流类型；右侧编码下拉框是唯一解码决策。
- 编码下拉框运行中切换立即生效：重置 stdout/stderr 增量解码器，并用最多 64 MiB
  的原始输出历史按新编码重放整个可见会话。默认选择 OEM，匹配 `cmd.exe` 管道
  代码页，也可实时切到 UTF-8、GBK、ANSI 或 UTF-16LE。
- 移除受控制台控制事件影响的非确定性 ConsoleBridge 单元测试；其余任务、协议、
  流式解码、虚拟终端与中转测试保持通过。

## 2.6.1

- 更新 ZufyUI 到 `v2.3.4`（commit
  `2df7afb501d89e2474a9ae3f1b9f0a7ed7754c43`）：`TextEdit` 使用轻量行 metrics
  和可见视口 LRU DWrite layout，绘制、选区、行号和命中测试只处理可见行。
- `TerminalBuffer` 恢复 100000 行滚动历史；内部维护增量 `text_` 镜像并通过
  `TextView()` 零拷贝提供，避免每批输出重建整份字符串。历史满时按 8192 行批量
  回收，摊薄文本前缀擦除成本。
- `TerminalEdit` 直接读取 TerminalBuffer 视图，使用 `ReplaceRange` 执行滑动窗口
  的前缀删除/尾部插入；4 MiB 队列背压和 16ms/32 KiB UI 时间片保持不变。
- 协议与 UI 回调层全程保留原始字节，不做服务端解码；编码下拉框运行中实时生效：
  切换后重置双流增量解码器，并用有界原始输出历史（64 MiB）按新编码重放当前会话；
  UI 默认编码改为符合 `cmd.exe` 管道输出的 OEM。

## 2.6.0

- 协议升为 8，新增 `ListTasks`、`GetTaskStatus`、`WaitTask`、
  `SuspendTask`、`ResumeTask`、`ShutdownService`。Reply 增加任务 JSON 数据字段，
  修复超大 64 位任务 ID 解码溢出判断。
- 服务维护活动任务与最近 500 条完成记录，并通过条件变量通知等待者；
  `WaitTask --id` 默认无限阻塞直到退出，支持毫秒超时与非阻塞状态查询。
- CLI 新增 `tasks list|status|wait|terminate|suspend|resume`、
  `shutdown-instance`、`restart-instance`；`help` 扩展为按基础命令、任务管理、
  run 选项、隔离实例、策略与常见结果分组的详细说明。
- UI 任务管理页显示活动、已挂起和最近完成任务，可切换“显示已完成”，并展示
  开始/结束时间、最终结果与退出码。
- 新增 `StreamingTextDecoder`：按 stdout/stderr 分别保留 UTF-8、GBK、OEM、
  ANSI、UTF-16LE 的跨 chunk 尾字节，修复多字节字符被网络分块拆开时的乱码。

## 2.5.0

- 修复 `dir /s` 等短时间洪峰仍卡死 UI：交互输出队列改为 4 MiB 有界队列，
  条件变量把背压传回读取线程、命名管道和目标 stdout，避免一次轮询吞下全部积压。
- UI 以 16ms 调度、每 tick 最多处理 32 KiB 输出并释放队列空间；终端文本最多每
  50ms 合成一次，队列排空时立即刷新。单次 UI 调用压到一帧工作量内，输入、按钮、
  任务管理和服务管道持续可响应。
- 9001 行滚动历史继续使用 ZufyUI `ReplaceRange` 增量删除前缀/插入新行，未修改
  行复用 DWrite layout。

## 2.4.9

- 修复 `cmd -> dir /s` 大输出洪峰仍导致 UI 无响应：ZufyUI TextEdit 即便复用行
  layout，也会为全部历史行常驻 `IDWriteTextLayout`；100000 行缓冲把私有内存推到
  约 937 MB。滚动历史调整为 Windows cmd 默认量级 9001 行，单行仍为 32768 列。
- 运行会话独立使用 100ms UI 轮询，尽快消费并释放输出 chunk；刷新时无新输出则
  不构造整份 transcript，也不调用 `TextEdit::SetText`。
- 滑动历史更新改用 `TextEdit::ReplaceRange`：先删除过期行前缀，再在当前输入前
  插入新增输出，避免“首尾都变化”让前后缀 diff 退化成整文档替换。9001 行压力
  探针连续处理 120 批输出约 203 ms，行 layout 创建数从 108 万降到约 2.1 万，
  工作集约 35 MB。
- 静态 layout 缓存、输入行增量编辑与 2.3.3 的增量行缓存保留；文档明确不再使用
  128 KiB 截断。

## 2.4.8

- 更新 ZufyUI 正式快照到 `v2.3.3`（commit
  `1e4f4aa53cc059bc940ecdfaef34375303a32a74`）：`TextEdit` 支持增量区间编辑、
  行索引/行 layout 缓存迁移、局部失效、增量撤销重做与只读 `GetTextView()`。
- `TerminalEdit` 改用零拷贝文本视图同步草稿，不再在每个输入字符上复制整份
  transcript；组合文本通过右值 `SetText(std::wstring&&)` 传入，只对前后缀差异
  区间更新，未变化的输出行复用已有 DWrite layout。
- 单一终端输入流保持不变；“输出追加到历史末尾但位于当前输入之前”现在只重建
  新增输出行与当前输入行，不再全量重建长滚动历史。

## 2.4.7

- 协议升为 7，新增 `TerminateTask`。客户端 API
  `TerminateTaskViaBroker(taskId, includeTree, reply, error, reason)` 与 CLI
  `terminate-task --id=<任务ID> [--tree] [--reason=<原因>]` 可按任务 ID 结束
  指定任务，不再要求调用方猜 PID。
- `TerminateTask` 响应包含任务 ID、根 PID、结果和原因；`ConfirmKill=1` 时走
  ZufyUI 确认并记录拒绝/终止原因。`TaskTerminate` 审计使用真实调用者 PID、镜像
  和父进程镜像，应用执行记录与调用方响应都能看到。
- 新增集成测试：通过 `cmd.exe` 启动子进程探针，验证子进程继承 STDIO 后仍持续
  接收 stdin、持续回传 stdout 到交互会话；子进程退出后调用者收到最终
  `taskId/pid/exitCode`，审计写入 `RunInteractive` 成功事件。
- `RunInteractive` 结束审计结果现在包含 `任务 #ID 退出码 N`；重定向会话结束后，
  应用执行记录据此补报 `WINDOW_CONSOLE_DONE · task=#ID · exit=N`。

## 2.4.6

- 保持 Windows Terminal/cmd 式单一终端输入流：输出与当前一行命令仍在同一个
  `TextEdit`，不拆出独立输入栏或额外边框控件。
- 历史区拖拽改为安全 COPY：从历史选区拖入输入区时只复制到当前草稿，不执行
  MOVE、剪切或改写 transcript；输入区自身的拖拽仍保持普通文本编辑行为。
- `TerminalEdit` 在普通字符输入时只同步本地草稿，不再主动调用整框 `SetText`；
  只有真实输出变化、历史导航或提交清行才重置组合文本。
- 删除 128 KiB 显示截断；输出 chunk 消费后立即释放，`TerminalBuffer` 滚动历史
  上限提高到 100000 行、单行 32768 列。
- 修复 redirected console 的输入即时可见与重复回显：保留控制台本地行编辑，精确
  去重目标 stdout 回传的同一命令回显。

## 2.4.5

- 修复会话重定向到真实控制台后输入行显示两次，同时保持正常行编辑与即时输入可见：
  桥接控制台保留 `ENABLE_ECHO_INPUT` 本地行编辑，对目标程序经 stdout 回传的
  同一条命令行做精确去重，只显示一次。
- 应用执行记录改为纯行为字段日志（`WINDOW_CONSOLE_START/DONE`、
  `NATURAL_CONSOLE_START/DONE`、`REDIRECT_TO_CONSOLE`、PID、任务 ID、
  code、exit、privilege、message），移除解释性说明句。
- 修复终端历史框选后按 `Ctrl` 即丢失选区：修饰键 KeyDown 与控制字符 WM_CHAR
  不再触发光标回输入区，`Ctrl+C` 可正常复制框选内容。

## 2.4.4

- 协议升为 6，新增 `SessionRedirect` 与 C++ 客户端
  `BrokerInteractiveSession::RedirectToConsole`。运行页“分配新控制台并重定向”
  不再启动新任务，而是给当前运行中的 PID/任务 ID 增加同 EXE 控制台桥接 helper：
  目标进程、令牌与执行保持不变，只把有效 stdin/stdout/stderr 从窗口管道切换到
  新开的 `ZBroker Console`；成功后 UI 收到 `REDIRECTED` 并立即空闲。
- “自然控制台运行”明确为独立非窗口跟踪任务，窗口不进入忙碌态，可直接再运行；
  后台结果回填左侧应用执行记录并写审计表。
- 控制台桥接 helper 支持所选编码、原始输出流、控制台输入回传和显式 Shutdown，
  单元测试覆盖编码参数、Ready 帧、输出帧与正常退出。

## 2.4.3

- 运行页收敛为用户级两按钮状态机：空闲时为“窗口内控制台运行 / 自然控制台运行”；
  窗口内任务运行时第一按钮变为 `SplitButton`“结束任务”，右侧下拉提供“挂起任务 /
  恢复任务”，菜单不写回、点击即执行，主内容随挂起状态手动切换为“恢复任务”，
  任务结束恢复默认状态；空闲状态不挂菜单，下拉箭头禁用。
- 窗口内任务运行时第二按钮改为“分配新控制台并重定向”并保持启用；任务结束后恢复
  “自然控制台运行”。API/CLI 的 create/attach/create-attach 独立能力不受影响。
- `BrokerInteractiveSession` 记录 `SessionStarted` 中的 PID 与任务 ID，运行页可
  在会话存续期间直接结束、挂起或恢复该任务。
- 任务终止确认框支持填写“终止原因”，确认后写入 `TaskTerminate` 审计结果与磁盘
  日志，拒绝时同样记录拒绝原因；任务管理页和窗口内结束任务共享该审计链路。

## 2.4.2

- 新增真实控制台三模式：`--console=create` 直接分配新控制台，
  `--console=attach:<PID>` 经短生命周期 helper 附加并把 stdin/stdout/stderr
  重定向到已有控制台，`--console=create-attach` 分配新控制台后显式绑定标准句柄。
  服务进程自身永不 `AttachConsole`，多个控制台任务可并行。
  非管理员档使用目标令牌 relay 脱离隐藏控制台后再附加/分配控制台，避免
  `CreateProcessWithTokenW` 默认新控制台让重定向失效。
- 运行页新增真实控制台模式下拉框与执行按钮，默认“新控制台并重定向”；安全策略把
  `AllowWindow`（自然启动类）与 `AllowConsole`（真实控制台分配/重定向）拆分。
  `--capture`、`--window`、`--interactive` 与真实控制台冲突返回 `CONSOLE_MODE_CONFLICT`。
- 终端支持自由鼠标拖选历史文本、Ctrl+C 复制、Ctrl+A 全选；输出追加时按选区偏移
  重映射并保留选择，不再强制光标回输入区。提交不再额外插入空行；
  左右文本区使用 Consolas 等宽字体。
- 用户拒绝确认框可填写原因，原因写入回复与审计；所有页面与卡片统一增加边距，
  移除人为加速的 Tab 切换时间。
- 安全设置页的权限层、确认、捕获、自然窗口、真实控制台、挂起与调用者名单修改后
  实时写回当前实例 HKLM 策略，无需再点击保存。
- 服务概览审计表把拒绝原因保留在“结果”列，为全部单元格设置完整 tooltip；
  最后一列随表格与前四列宽度变化自动填充剩余空间。
- `help` 同时接受 `/help`、`/?`、`-help`、`/h`、`-h`、`--help` 与 `-?`。

## 2.4.1

- 删除运行页 Send、EOF 按钮；交互终端改为原地编辑：
  Enter 提交当前行，↑/↓ 浏览历史，Ctrl+U 清空草稿，Ctrl+D 结束输入。
- 专用 `TerminalEdit` 固定历史输出边界，Backspace/Delete/选择/鼠标不能改写历史 transcript。
- 新增 `TerminalBuffer`：消费 ANSI CSI/SGR、OSC 标题，处理 `\\r` 进度覆盖、`\\b`、Tab、
  清行与清屏等常见控制序列，输出按 stdout/stderr 实际到达顺序增量显示。
- 输出增量刷新不再整框重置；界面更新时保留当前输入、光标相对位置和编辑历史。
- 客户端交互读句柄改为 Overlapped + cancelEvent；活动会话销毁、EOF/Ctrl+D 或 UI 关闭
  不再等待子进程自然退出。服务端取消交互会话时终止整棵任务树，避免孙进程继承
  STDIO 句柄导致永久等待。
- 回归测试新增 ANSI/CR/退格/Tab 终端缓冲断言和活动长任务取消时延断言。

## 2.4.0

- 协议升为 5，新增 `RunInteractive` 与 SessionStarted/Input/Output/Error/Eof/Cancel 流式消息。
- `run --interactive` 为长连接会话：stdin/stdout/stderr 原始字节以 Base64 分块双向中转，
  敏感 stdin 不进入命令行、任务目标或审计日志。
- 新增 `--encoding=raw|utf8|gbk|oem|ansi|utf16le|auto`；UI 交互终端明确选择编码，
  批处理捕获也按指定代码页解码。
- 运行页整体可滚动；左右 SplitView 分隔，两侧最小宽度分别为 330/380 DIP。
- 左侧为应用执行记录，右侧为单一可编辑 STDIO 终端：stdout/stderr 实时回填，可直接
  在末尾输入一行并按发送图标提交，STDIN 不再使用独立大文本框。
- `--window=hidden|auto` 区分隐藏控制台与自然启动类；`--console` 仅作 auto 兼容别名，
  不再使用 `CREATE_NEW_CONSOLE` 强制新控制台。

## 2.3.0

### 安全策略与参数

- 每个实例使用独立 HKLM `Policy` 键，保存允许权限层、确认策略、捕获、控制台、
  挂起/恢复和调用者父进程黑/白名单；服务每次请求重新读取。
- `--as`、`--capture`、`--console` 是单次参数；权限/确认/能力开关是持久策略。
- `--capture` 显式经 cmd 执行并把 stdout/stderr 有界返回，协议响应和 CLI JSON
  包含输出；窗口运行页直接显示。
- `--console` 仅在 `AllowConsole=1` 时使用 `CREATE_NEW_CONSOLE`，否则返回
  `CONSOLE_DENIED`。
- 调用者名单可按父进程镜像名或完整路径匹配，支持关闭/白名单/黑名单；窗口
  自身豁免，且不替代令牌与同路径 EXE 认证。

### 确认、任务和 NT 控制

- 外部 run/TI/kill 的确认框改为 ZufyUI MessageBox，并通过 UI 队列显示；
  UI 发起的运行由点击按钮视为人工确认。
- 主窗口关闭 UIA，ZufyUI 确认框也显式关闭 UIA。
- 新增任务管理页，展示任务 ID、PID、状态、权限、命令、调用者和开始时间。
- 支持单任务/子进程树终止，支持 `NtSuspendProcess` /
  `NtResumeProcess` 挂起和恢复，并审计 TaskTerminate/TaskSuspend/TaskResume。
- `AllowSuspend` 持久策略控制外部/管理面挂起恢复能力。
- 协议升为 4；运行响应新增 `taskId`、捕获标志、stdout 和 stderr。

## 2.2.0

### 隔离备用实例

- 新增全局 `--instance=<id>`；实例名严格规范化为小写字母、数字、`-`、`_`。
- 每个实例派生独立命名管道、单实例互斥体、HKCU 令牌子键和
  `%LOCALAPPDATA%\ZBroker\instances\<id>\broker-audit.log`。
- 默认实例名称、注册表和审计路径保持不变；默认与 `standby` 可同时运行，
  两边各自保持单实例。
- 备用实例窗口标题、托盘提示与服务概览明确标记实例名。
- `ensure` 会用同一实例参数重新启动自身；客户端、UI 运行页与审计均自动绑定
  当前实例。

## 2.1.0

### 权限分层

- `run` 新增 `--as=admin|trustedinstaller|standard|guest`，省略时继续使用
  `admin`；回复与审计新增 `privilege` 字段。
- `standard` 从当前交互用户 Explorer 的非提升主令牌启动子进程。
- `guest` 从标准主令牌创建受限主令牌，保留 `SeChangeNotifyPrivilege` 等
  启动必需能力并降至 Low 完整性，不再使用会导致 `0xC0000142` 的 SAFER
  空壳令牌。
- `trustedinstaller` 从 SCM 确认的 TrustedInstaller 服务进程复制
  `TokenPrimary`，校验服务镜像与令牌身份，不增加通用 SYSTEM 执行层。
- TI 服务路径只申请 `SERVICE_QUERY_STATUS | SERVICE_START`；服务已运行直接
  复用，停止时仅按需启动，任何情况下不停止、不重配 Windows Modules Installer。

### UI

- 主窗口改为“服务概览 / 运行命令”两页 TabView。
- 运行页提供四档权限下拉框、命令行、工作目录、执行状态与累计执行记录。
- 运行请求由后台客户端线程提交，UI 轮询结果，不在界面线程等待长命令。
- 审计表的命令列显示 `命令 · 权限层`，运行页默认显式选择标准用户。

### 协议

- protocol 升为 3，命名管道与单例名称升为 v3；运行请求帧包含权限层，
  响应包含实际权限层，协议旧版本不混用。

## 2.0.0

### 单文件

- 将管理员托盘服务与命令行客户端合并为唯一的 `ZBroker.exe`。
- `build.ps1` 的 Release 产物固定为 `dist\ZBroker.exe`，移除第二个客户端工程。
- CLI 改为控制台入口，确保 PowerShell/cmd 能等待进程、捕获 UTF-8 JSON 并读取退出码。

### 协议与服务

- 升级为 protocol 2，增加魔数、版本、标志、命令、精确长度和参数数量校验。
- 使用 8 个并发的可重叠 I/O 命名管道实例。
- 握手和响应设置 5 秒超时；停止事件可取消连接、读写和子进程等待。
- `run` 返回真实子进程 PID 与退出码，支持客户端当前工作目录；超时后 PID 不再丢失。
- `kill` 使用严格的无符号 PID 解析，并在 `TerminateProcess` 后等待退出。

### 安全与审计

- 管道 DACL 从 Everyone 收紧为当前用户、Administrators、SYSTEM，并保留 Low 完整性标签。
- 只信任与管理员服务完全同路径的客户端镜像，因此复制或改名后的 EXE 无法连接。
- 审计改为 UTF-8 JSON Lines；每条记录包含序号、PID、完整镜像路径、命令、目标、结果和分类。
- 共享令牌、竞争操作、JSON 转义、文件路径和中文文本均使用明确的 UTF-8/UTF-16 边界。

### UI 与工程

- 接入正式提交的 ZufyUI 头文件快照；应用代码使用新版模块化公共头。
- 重做托盘仪表盘：服务状态、PID、成功/拒绝/失败统计、最近请求表和一键打开日志。
- 界面停止流程改为异步轮询，不在 UI 线程等待工作线程。
- 初始化 Git 仓库并保留重写前基线；补充协议、CLI、审计、安全描述符和真实管道回环测试。
