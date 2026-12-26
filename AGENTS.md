# ZBroker 开发规则

1. ZBroker 是独立项目，不引用 ZExplorer 源码或构建产物。发布形态只有一个
   `ZBroker.exe`；控制台 helper、TSM 操作 helper 等内部角色只能通过同一 EXE
   的私有参数启动，禁止拆出必选的第二个客户端 EXE。
2. IPC 是 protocol 9 固定命令白名单，不能改成任意方法名或动态命令。当前命令：
   `Status`、`KillProcess`、`RunProcess`、`RunInteractive`、`SessionStarted`、
   `SessionInput`、`SessionOutput`、`SessionError`、`SessionEof`、
   `SessionCancel`、`SessionRedirect`、`TerminateTask`、`ListTasks`、
   `GetTaskStatus`、`WaitTask`、`SuspendTask`、`ResumeTask`、
   `ShutdownService`、`RunSystemOperation`、`ListCapabilities`、
   `GetEnvironment`。帧必须保留魔数、版本、精确长度、参数数量与 64 KiB 上限
   校验。`Status` 使用旧 Ping 的数值命令位 1，但对外名称与审计名称必须是
   `Status`；协议 9 使用 `.v9` 管道和单例命名空间。
3. 完整请求必须校验共享令牌和客户端镜像路径，并记录客户端 PID、完整镜像路径、
   命令、目标、结果和结果分类。所有结构化任务审计写入非零 `taskId`。日志字段
   不得用制表符/换行拼接。
4. 管道安全描述符只允许当前用户、Administrators、SYSTEM；Low 完整性标签用于
   允许同用户 Medium 客户端连接。每个管道实例必须有握手与响应超时；服务保持
   8 路 worker，不得恢复为单个阻塞实例。
5. `run`、`kill`、任务树终止、`filesystem.create_directory` 等变更操作属于高
   风险能力。新安装默认 `ConfirmRun=true`、`ConfirmTrustedInstaller=true`、
   `ConfirmKill=true`；UI 自身操作视为人工确认。确认框必须使用 ZufyUI
   MessageBox 并回到 UI 线程，拒绝/终止原因写入回复和审计。
6. 启动外部程序前必须解析明确的 `lpApplicationName`，不能把可执行文件解析继续
   留给 `CreateProcess*(nullptr, commandLine)`。带空格但未加引号且存在多个候选
   路径时必须失败并提示歧义；不得为了兼容性恢复路径猜测。
7. 长命令只能在服务 worker 执行。停止事件必须能打断连接、读写和子进程等待；
   UI 线程不得同步执行长命令或无限期 `join`。
8. 四种执行档位必须使用真实主令牌。`standard` 是 Explorer 的非提升令牌；
   `guest` 从标准主令牌创建受限主令牌，保留 `SeChangeNotifyPrivilege` 等初始化
   必需能力并设置 Low 完整性，禁止恢复 SAFER 的 `0xC0000142` 空壳。
9. TrustedInstaller 只能来自 SCM 确认的服务进程，必须校验服务镜像和令牌身份。
   只允许查询状态和按需启动；禁止申请停止权限、调用
   `ControlService(...STOP)`、停止或重配 Windows Modules Installer，也不得新增
   通用 SYSTEM 提权档位。
10. `--instance=<id>` 是进程级命名空间，必须派生独立 protocol 9 管道、单例、
    令牌、策略与审计。实例名仅允许规范化后的 `[a-z0-9][a-z0-9_-]*`；默认与
    备用实例互不停止、互不覆盖令牌和日志。
11. 持久安全策略只能由提升后的 UI 进程写入每个实例独立的 HKLM `Policy` 键；
    单次命令选项不得改写策略，CLI/MCP 不提供 `policy set`。策略包含
    `AllowBasicResponsesWhilePaused`，默认开启。`--window=auto` 是自然启动类，
    禁止用 `CREATE_NEW_CONSOLE` 冒充。
12. 服务暂停只能由进程内 UI 调用 `BrokerService::PauseService` /
    `ResumeService` 控制并记录暂停原因，不新增管道暂停命令。暂停闸门必须在
    服务端执行：
    - 基础策略开启时，只放行 `Status`、`ListCapabilities`、`GetEnvironment`、
      `ListTasks`、`GetTaskStatus`、只读结构化操作，以及减少工作量的
      `TerminateTask`、`SuspendTask`、`KillProcess`、`ShutdownService`；
    - 创建任务、`WaitTask`、`ResumeTask`、变更型操作返回
      `SERVICE_PAUSED`，消息必须包含暂停原因；
    - 基础策略关闭时，暂停期间所有管道连接在读帧前静默断开，不返回任何帧；
      UI 的进程内暂停/恢复、策略、终止、挂起和已启动会话清理继续可用；
    - `BrokerService::ResumeTask` 自身也必须拒绝暂停中的 UI 直接调用，不能只
      依赖客户端或管道分支。
13. 任务管理必须跟踪 Broker 启动的运行中任务；终止可单进程或进程树，挂起/恢复
    使用 ntdll `NtSuspendProcess` / `NtResumeProcess`，受 `AllowSuspend` 约束。
    服务保留活动任务和最近 500 条完成任务，所有操作写审计。
14. 交互会话通过 Session 帧实时中转原始字节；敏感 stdin 不得写入命令行、任务
    目标或审计。UI 编码必须显式选择，CLI 重定向默认 raw，捕获解码不得靠猜。
15. 系统环境感知使用受控的 `SystemSnapshot` 字段（OS/架构/会话/完整性/内存/
    代码页/路径/工具），不得倾倒全部环境变量或凭据。
16. 能力发现返回固定目录、参数 schema、策略门与暂停可用性；目录必须由代码内
    固定清单生成，不能接受调用方注入的能力定义。
17. 结构化系统操作只能来自固定目录。参数通过 STDIN UTF-8 JSON 传给同一 EXE 的
    `--system-op` helper，不经过 shell；Broker 负责显式权限层、策略、确认、暂停
    闸门和审计。helper 只执行当前令牌允许的访问，禁止在 broker 高权限上下文中
    绕过所选权限层直接执行操作。
18. 主窗口和 ZufyUI MessageBox 均显式关闭 UIA。管理员应用不得依赖普通权限
    CUA/UIA 验证；回归测试使用 CLI、管道、文件和进程状态。
19. `.h/.cpp` 使用 UTF-8 BOM；`.md` 与 `.ps1` 使用 UTF-8 无 BOM，PowerShell
    脚本保持 Windows 5.1 可解析。`build.ps1` 默认只检查编码，只有显式
    `-FixEncoding` 才能修改源码。
20. UI 使用 `third_party/ZufyUI` 的正式提交快照。更新时必须记录上游版本和
    commit，确认上游已提交且干净后整份复制公共头；不得复制缓存、Demo 或
    `temp/`。
21. `mcp [--stdio]` 必须作为普通权限 MCP Server 运行，只通过已认证协议 9 管道
    调用当前实例 Broker，不得在 MCP 进程内提权或绕过策略/确认/暂停/审计。
    stdout 只能写合法 JSON-RPC/MCP 消息；同时兼容 modern `2026-07-28` 与
    legacy `2025-11-25`。当前 12 个工具必须包含 `zbroker_status`、
    `zbroker_capabilities`、`zbroker_environment`、
    `zbroker_system_operation`；`zbroker_run` 与结构化操作必须显式给权限层。

## TableView 列模型

- 创建统一任务与请求表时先 `SetColumnCount(8)`，再设置表头和初始列宽。
- `Refresh()` 只更新 `SetCellLabelProvider(rows, 8, ...)`、状态和统计，不重复
  设置表头或列宽。
- 列宽是用户状态；400ms 定时刷新不得让它弹回默认值。

## 验证门禁

- `build.ps1 -NoKill` 不得结束任何正在运行的服务。
- 默认构建的唯一发布产物是 `dist/ZBroker.exe`；正式 Release 另附 SHA-256。
- `tools/run_tests.ps1` 必须以 `/W4 /WX` 编译并通过测试；新增协议、暂停、
  能力、环境、结构化操作、解析、审计或安全边界必须先补断言。
- 回环测试在 `ZBROKER_TEST_NAMESPACE` 下使用隔离管道与 HKCU 测试策略键；
  正式构建不得定义该宏，持久策略仍写 HKLM。
- 提交前检查 `git diff --check`、编码（默认构建检查）、文档版本/测试数与
  是否有构建产物误入版本库。
