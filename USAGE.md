# ZBroker 使用说明

## 文件

发布包只需要一个文件：

```text
ZBroker.exe
```

无参数运行进入管理员托盘服务；带子命令运行则作为命令行客户端。不要复制并
改名客户端：服务端只接受与自身镜像路径完全一致的进程。

## 隔离实例与备用更新

所有命令都接受全局选项 `--instance=<id>`。不写时使用默认实例；写
`--instance=standby` 时使用完全隔离的备用命名空间：

| 资源 | 默认实例 | standby 实例 |
| --- | --- | --- |
| 管道 | `\\.\pipe\ZBroker.Service.v9` | `\\.\pipe\ZBroker.Service.standby.v9` |
| 单例 | `Local\ZBroker.Service.Singleton.v9` | `Local\ZBroker.Service.Singleton.standby.v9` |
| 令牌 | `HKCU\Software\ZBroker\Token` | `HKCU\Software\ZBroker\Instances\standby\Token` |
| 审计 | `%LOCALAPPDATA%\ZBroker\broker-audit.log` | `%LOCALAPPDATA%\ZBroker\instances\standby\broker-audit.log` |

实例名只允许字母、数字、`-`、`_`，最长 32 字符，首字符必须为字母或数字，
并规范化为小写。每个实例仍各自严格单实例，但不同实例可以同时运行。

推荐的无中断更新流程：

```powershell
# 默认实例继续运行，不结束它
powershell -ExecutionPolicy Bypass -File build.ps1 -NoKill
New-Item -ItemType Directory -Force .\standby
Copy-Item .\tmp_fast\no-kill-时间戳\ZBroker.exe .\standby\ZBroker.exe

# 用独立路径、独立实例验证
.\standby\ZBroker.exe --instance=standby ensure
.\standby\ZBroker.exe --instance=standby status
.\standby\ZBroker.exe --instance=standby run --as=guest -- 'cmd.exe /d /c exit 0'
```

默认实例的客户端继续使用原命令，不会连到 standby；验证完成后再选择适当时机
退出旧默认实例并切换到正式构建。`ensure` 内部重新启动自身时会保留同一个
`--instance`，窗口标题和托盘提示也会显示备用实例名。

## 首次启动

```powershell
.\ZBroker.exe ensure
```

- 服务已运行：直接执行认证 `Status` 并返回完整快照。
- 服务未运行：以 `runas` 重新启动同一个 EXE，请求一次 UAC。
- 用户取消 UAC 或 30 秒内未就绪：返回 `ok:false` 和退出码 1。

成功示例：

响应外层保留 `ok/code/message/pid`，`data.service` 包含版本、protocol 9、
实例、worker、暂停状态与原因；`data.tasks/audit/policy/environment/capabilities`
分别提供运行统计、策略、Windows 环境与能力摘要。

也可以直接双击 `ZBroker.exe`。服务启动后会脱离控制台并显示托盘窗口；短时间
保留控制台应用入口是为了让同一 EXE 的脚本调用、管道和退出码可靠。

## 命令

### `status`（旧 `ping` 为兼容别名）

```powershell
.\ZBroker.exe status
.\ZBroker.exe ping
```

验证管道、protocol 9、客户端同路径认证和共享令牌，并返回整个运行情况：
服务版本/PID/启动时间/运行秒数、8 路 worker 的 ready/busy 数、活动/运行中/
已挂起/保留完成任务数、审计总数与各类计数、当前持久策略、暂停状态/原因/时长、
Windows 环境快照和能力目录摘要。`pid` 是管理员服务进程 ID，不是调用方 PID。
暂停期间只要 `AllowBasicResponsesWhilePaused=1`，仍可执行 `status`。

### `capabilities`

```powershell
.\ZBroker.exe capabilities
```

返回固定能力目录（不是调用方可写入的定义）：每项包含 `id/kind/readOnly`、
CLI/API/MCP/UI 暴露面、`allowedWhilePaused`、`enabledNow`、策略门，以及任务
权限档或结构化操作的参数 JSON Schema。Agent 在不确定当前环境、暂停状态或可
调用操作时应先查询本命令。

### `environment`

```powershell
.\ZBroker.exe environment
```

返回受控的 Windows 环境快照：版本/build/UBR、架构、会话 ID、是否提升及完整性
级别、用户 SID、Windows/System/Temp 路径、逻辑处理器、内存、系统盘可用空间、
ANSI/OEM 代码页、区域 ID，以及 `cmd.exe`、Windows PowerShell、PowerShell 7
是否存在及路径。不会倾倒全部环境变量或凭据。

### `system` 结构化系统操作

```powershell
.\ZBroker.exe system process.list --as=standard --params='{"limit":20}'
.\ZBroker.exe system filesystem.stat --as=guest --params='{"path":"C:\\Windows"}'
'{"path":"C:\\Temp\\demo","recursive":true}' | .\ZBroker.exe system filesystem.create_directory --as=standard --params-stdin
```

格式：`system <操作ID> --as=<级别> [--params=<JSON> | --params-file=<路径> |
--params-stdin]`，`--as` 必须显式给出。固定操作由
`capabilities` 返回：

- 只读：`environment.get`、`process.list`、`process.get`、`service.query`
  （仅 SCM 查询，不停止或重配服务）、`filesystem.stat`
- 变更：`filesystem.create_directory`（单层或 `recursive=true`，不覆盖文件）

参数通过 STDIN/管道传给同一 EXE 的 `--system-op` 私有 helper，不拼 shell，
不把参数放进命令行。helper 以所选权限层运行，因此访问检查符合该令牌；
Broker 在启动前执行权限策略、暂停闸门、变更操作确认和审计。

### `kill`

```powershell
.\ZBroker.exe kill --pid=1234
.\ZBroker.exe kill --pid 1234
.\ZBroker.exe kill 1234
```

PID 必须是无符号十进制整数且非零。Broker 拒绝 PID 0、PID 4 和自身；只持有
`PROCESS_TERMINATE` 与 `SYNCHRONIZE` 权限打开目标，调用
`TerminateProcess` 后最多等待 5 秒确认退出。

```json
{"ok":true,"code":"OK","message":"已结束 PID 1234","pid":1234}
```

若 5 秒内仍在退出，返回成功，但消息为“已请求结束…（仍在退出）”。

### `tasks` 与 `terminate-task`

```powershell
.\ZBroker.exe tasks list
.\ZBroker.exe tasks status --id=42
.\ZBroker.exe tasks wait --id=42
.\ZBroker.exe tasks wait --id=42 --timeout-ms=30000
.\ZBroker.exe tasks suspend --id=42 --tree
.\ZBroker.exe tasks resume --id=42 --tree
.\ZBroker.exe tasks terminate --id=42 --tree --reason="用户要求停止"
.\ZBroker.exe terminate-task --id=42
.\ZBroker.exe terminate-task --id=42 --tree --reason="用户要求停止"
.\ZBroker.exe kill-task --task-id 42 --reason "任务无响应"
```

`tasks list` 输出活动任务和最近完成任务（最多保留 500 条）的 JSON 数组。
`tasks status` 查询任务当前状态或历史最终结果。`tasks wait` 阻塞到指定任务
完成，省略 `--timeout-ms` 或设置 0 表示一直等待；完成后返回 PID、退出码、
`taskId`、`code` 与结果消息，超时返回 `TASK_WAIT_TIMEOUT`。
`suspend`/`resume` 调用 `NtSuspendProcess`/`NtResumeProcess`，`--tree` 覆盖
当前快照中的全部后代进程。

按 Broker 任务 ID 终止仍在运行的任务，不需要调用方猜测 PID。`--tree` 会终止
任务管理页统计到的全部后代进程；省略时只终止任务根进程。`--reason` 可写入
终止原因并进入响应、`TaskTerminate` 审计结果和应用执行记录。若持久策略
`ConfirmKill=1`，外部调用者会先看到 ZufyUI 确认框，拒绝原因与确认后的终止原因
都会写入审计。成功响应带 `taskId`、根进程 `pid`、`code:"OK"` 和终止原因；
任务不存在或已退出返回 `TASK_NOT_FOUND`。

### `run`

四档权限必须按命令意图显式选择；省略 `--as` 时仍使用 `admin`，保证旧脚本
兼容。响应会带 `"privilege"`，避免调用方猜测实际执行层。

| 档位 | 令牌与适用场景 |
| --- | --- |
| `admin` | Broker 当前提升后的管理员主令牌；兼容默认行为 |
| `trustedinstaller` | 从 SCM 确认的 `TrustedInstaller.exe` 服务进程复制的 TI 主令牌；用于组件所有权操作 |
| `standard` | 当前交互用户 Explorer 的非提升标准主令牌；不继承可提升管理员能力 |
| `guest` | 从标准主令牌创建的受限主令牌，移除危险特权并设置 Low 完整性；保留目录遍历等必需能力，用于未知或不可信命令 |

`guest` 不是登录 Windows 内置 Guest 账户，也不会创建新用户；它仍代表当前
用户，只是降低完整性、禁用最大特权集合并限制写入。因此它不是网络或内核级
恶意代码容器。

TI 档位遵守保守的服务策略：

- 服务已经运行：直接复制该服务进程的令牌，不停止或重启它。
- 服务已停止：只按需请求启动并等待运行，不修改启动类型、账户或配置。
- 不申请 `SERVICE_STOP`，任何情况下都不调用 `ControlService(...STOP)`；
  不干扰可能正在进行的 Windows Update/组件维护。
- 服务被系统禁用：返回错误，不自动改为启用。
- 只接受 SCM 返回 PID、镜像为 `TrustedInstaller.exe` 且令牌属于系统服务身份
  的对象；不使用任意 SYSTEM 进程，也不启动独立的 SYSTEM 执行层。

推荐把完整命令放在 `--` 后的单个参数中，ZBroker 会原样交给
对应权限层的进程创建 API：

```powershell
.\ZBroker.exe run -- 'cmd.exe /d /c whoami /all > "%TEMP%\zbroker-whoami.txt"'
.\ZBroker.exe run -- '"C:\Program Files\App\app.exe" /admin-task'
.\ZBroker.exe run --as=standard -- 'cmd.exe /d /c whoami /groups'
.\ZBroker.exe run --as=guest -- 'cmd.exe /d /c exit 0'
.\ZBroker.exe run --as=trustedinstaller -- 'whoami.exe /user'
.\ZBroker.exe run --as=guest --capture -- 'echo hello& whoami /groups'
.\ZBroker.exe run --as=standard --window=auto -- 'cmd.exe /d /c echo visible'
.\ZBroker.exe run --as=standard --console=create -- 'cmd.exe /k'
.\ZBroker.exe run --console=attach:1234 -- 'cmd.exe /k'
.\ZBroker.exe run --console=create-attach -- 'cmd.exe /k'
.\ZBroker.exe run --interactive --as=standard --encoding=utf8 -- 'tool.exe --password-stdin'
```

也可以传多个参数，客户端会按 Windows 命令行规则加引号并用空格连接：

```powershell
.\ZBroker.exe run --as=standard cmd.exe /d /c echo hello
```

行为：

- 子进程使用所选档位的真实 `TokenPrimary`，不隐式增加 shell 层。
- `standard`/`guest` 通过 `CreateProcessWithTokenW` 启动；`guest` 的
  `CreateRestrictedToken` 保留 `SeChangeNotifyPrivilege`，避免控制台程序在
  初始化阶段出现 `0xC0000142`。
- `trustedinstaller` 使用从 TI 服务复制的 `TokenPrimary`，不是直接对 Broker
  自己的令牌提权。
- `--capture` 是单次显式选项：服务经 `cmd.exe /d /s /c` 分组命令并把
  stdout/stderr 重定向到 Low 完整性临时文件，最多各返回 8000 字符，随后删除。
  它不改变默认 run 的无 shell 语义。
- `--window=hidden` 是默认启动类，只添加 `CREATE_NO_WINDOW`；控制台程序不显示
  控制台，GUI 程序仍自行决定是否显示窗口。
- `--window=auto` 不添加 `CREATE_NO_WINDOW`，也不强制 `CREATE_NEW_CONSOLE`。
  这只是自然启动类：GUI/后台程序自行决定窗口，不能保证目标控制台输入可用。
  受持久策略 `AllowWindow=1` 约束，否则返回 `WINDOW_MODE_DENIED`。
- `--console=create` 显式使用 `CREATE_NEW_CONSOLE` 为新进程分配真实控制台窗口，
  标准句柄由该控制台初始化；`--console` 是它的简写。
- `--console=attach:<PID>` 启动短生命周期同 EXE helper。`admin` 档由 helper
  `AttachConsole(PID)` 并打开 `CONIN$`/`CONOUT$`；`standard`/`guest`/
  `trustedinstaller` 档由目标令牌下的同 EXE relay 先脱离隐藏控制台，再附加到
  PID 所在控制台并用普通 `CreateProcessW` 启动目标，避免
  `CreateProcessWithTokenW` 默认新建控制台。PID 必须是当前会话中已附加控制台的
  进程，且目标令牌需有权限访问该控制台；跨身份/低完整性访问被系统拒绝时可改用
  `create-attach`。
- `--console=create-attach` 分配真实新控制台并把目标 stdin/stdout/stderr 显式
  绑定到该控制台的 `CONIN$`/`CONOUT$`。`admin` 档由 helper `AllocConsole`，
  非管理员档由目标令牌 relay `AllocConsole` 后以普通 `CreateProcessW` 继承，
  控制台标题为 `ZBroker Console`。它和 `create`、`attach` 是三个独立能力。
- 三种真实控制台模式受持久策略 `AllowConsole=1` 约束，否则返回
  `CONSOLE_MODE_DENIED`；`--capture`、`--window=auto`、`--interactive` 与它们互斥，
  冲突时返回 `CONSOLE_MODE_CONFLICT`。长驻 GUI 服务自身从不调用 `AttachConsole`，
  因此多个控制台任务互不影响。
- 工作目录取客户端提交请求时的当前目录；环境变量继承管理员服务启动时的环境。
- 不捕获 stdout/stderr，需要输出时在命令内重定向。
- 默认隐藏启动使用 `CREATE_NO_WINDOW`，不继承客户端标准句柄；显式控制台模式下
  标准句柄直接属于目标控制台，不经过管道或右侧终端。
- 最多等待 120 秒，但服务停止事件会提前打断等待。
- 正常退出 0：`ok:true`、`code:"OK"`，带子进程 `pid` 与 `exitCode:0`。
- 非零退出：`ok:false`、`code:"PROCESS_EXIT_NONZERO"`，退出码 1，带
  `pid` 与真实 `exitCode`。
- 120 秒内未退出：`ok:true`、`code:"STILL_RUNNING"`，带 `pid`，子进程继续
  运行。

超时示例：

```json
{"ok":true,"code":"STILL_RUNNING","message":"子进程已启动，120 秒内未退出","pid":4321,"privilege":"admin"}
```

### 长连接交互会话

```powershell
$env:APP_SECRET | .\ZBroker.exe run --interactive --as=standard `
  --encoding=utf8 -- 'app.exe --password-stdin'
```

- 客户端进程会一直存活到子进程退出，stdin/stdout/stderr 以原始字节分块双向中转。
- 敏感内容只在 stdin 管道经过；命令行、任务目标与审计日志都看不到 stdin 正文。
- `--encoding` 可取 `raw|utf8|gbk|oem|ansi|utf16le|auto`。CLI 重定向管道默认建议
  `raw`，由两端程序自行约定；真实控制台可按所选代码页设置 Console CP。
- 会话自动出现在任务管理页，可按单进程或进程树终止、挂起、恢复。
- `--interactive` 与 UI 输出中转受 `AllowCapture` 持久策略控制。
- `--interactive` 不能与 `--window=auto`、`--console=create`、`attach`、
  `create-attach` 组合；匿名管道与真实控制台同时存在会产生“假控制台”，
  因此返回 `CONSOLE_MODE_CONFLICT`。
- 运行中的交互会话可通过协议 `SessionRedirect` 或 C++ 客户端
  `BrokerInteractiveSession::RedirectToConsole(encoding)` 请求迁移 STDIO。
  服务端为**同一个运行中任务**启动同 EXE 控制台桥接 helper，把当前有效
  stdin/stdout/stderr 从窗口管道切换到新分配的 `ZBroker Console` 窗口；
  目标 PID、任务 ID、进程令牌与执行本身都不改变。成功后客户端收到
  `code:"REDIRECTED"` 并解除窗口内跟踪，任务继续留在任务管理与审计中。
  该操作每次实时检查持久策略 `AllowConsole`。
- 会话未被重定向时，持有 `BrokerInteractiveSession` 的调用者通过 `Wait/Result`
  收到最终 PID、任务 ID 与退出码；重定向后的调用先收到 `REDIRECTED`，后续终止
  由 `RunInteractive` 审计中的 `任务 #ID 退出码` 驱动窗口“应用执行记录”补报
  `WINDOW_CONSOLE_DONE`，审计表始终可见。

### `mcp`

```powershell
.\ZBroker.exe mcp
.\ZBroker.exe mcp --stdio
```

作为 MCP（Model Context Protocol，模型上下文协议）Server 通过标准输入输出
（STDIO）与 Agent 宿主通信。MCP 进程以普通权限运行，只把工具调用转换为对当前
实例 Broker 的认证管道请求；真正的提权、策略、确认框和审计仍由已启动的管理员
服务完成。

支持 modern `2026-07-28`（`server/discover` + 每请求 `_meta`）与 legacy
`2025-11-25`（`initialize` 握手）两代协议。当前提供 `zbroker_status`、
`zbroker_capabilities`、`zbroker_environment`、`zbroker_system_operation`、
`zbroker_run`、`zbroker_list_tasks`、`zbroker_task_status`、
`zbroker_wait_task`、`zbroker_terminate_task`、`zbroker_suspend_task`、
`zbroker_resume_task`、`zbroker_kill_process` 十二个工具。

`zbroker_run` 强制显式指定 `admin/standard/guest/trustedinstaller`，不隐式添加
shell，也不默认使用管理员。完整术语、Claude Desktop / Cursor / VS Code /
Codex 配置和工具参数见 [MCP.md](MCP.md)。

### `help` / `version`

```powershell
.\ZBroker.exe help
.\ZBroker.exe /help
.\ZBroker.exe /?
.\ZBroker.exe -help
.\ZBroker.exe /h
.\ZBroker.exe -h
.\ZBroker.exe version
```

### 实例停止与重启

```powershell
.\ZBroker.exe shutdown-instance
.\ZBroker.exe restart-instance
```

`shutdown-instance` 通过已认证协议停止当前实例，响应先返回再触发服务停止；
若 `ConfirmKill=1` 会先显示 ZufyUI 确认框。`restart-instance` 先优雅停止，
等待旧管道退出后调用 `ensure` 重新启动同一实例；普通权限调用可能需要一次 UAC。

### 旧调用形式

下列形式仍可解析，等价于直接写子命令：

```powershell
.\ZBroker.exe --client status
.\ZBroker.exe --client=ensure
```

## 管理界面与托盘

窗口有四页：

- **服务概览**：服务 PID、审计统计卡片与基础操作。点击“服务进程”卡片会复制
  当前服务 PID；统计卡片提供完整内容 tooltip。操作区新增“暂停服务 / 恢复服务”：
  暂停前使用 ZufyUI 确认框填写原因，状态徽章、tooltip 和提示行持续显示原因与
  暂停时长。暂停后 UI 进程内仍可恢复、改策略、看日志、终止或挂起任务。
- **运行命令**：选择四档权限之一、输入原始命令行与工作目录，在后台提交给
  同一个客户端管道。默认选中“标准用户”，避免窗口里无意以管理员执行。
  页面整体可滚动，运行区使用可拖动 SplitView，左右最小宽度 330/380 DIP。
  普通用户只看到两个按钮：空闲时是“窗口内控制台运行”和“自然控制台运行”。
  “窗口内控制台运行”在右侧终端实时中转 STDIO；任务运行时第一按钮变为
  `SplitButton`：主区域默认“结束任务”，右侧下拉提供“挂起任务/恢复任务”，
  下拉项不写回，点击即执行；挂起成功后主区域切换为“恢复任务”，恢复、拒绝或
  结束后回到“结束任务”，会话结束恢复“窗口内控制台运行”。空闲状态下不挂菜单，
  下拉箭头禁用。“自然控制台运行”是独立的非窗口跟踪任务：窗口保持空闲，可立即
  开始下一个任务，完成后由左栏“应用执行记录”和统一任务与请求表记录结果。窗口内任务运行时，
  第二按钮改为“分配新控制台并重定向”并保持可用：它不会新开任务，而是把**正在
  运行的这个任务**的标准输入输出桥接到新开的真实控制台，成功后窗口同样立即恢复
  空闲；任务结束后按钮恢复“自然控制台运行”。CLI/API 仍保留独立 `create`/
  `attach`/`create-attach` 三种能力供程序单独控制。
- **任务管理**：单一“统一任务与请求”表，每 400ms 刷新。任务快照和最近 250
  条审计是两份低层数据源，但 UI 只显示一张表：审计事件通过结构化 `taskId`
  合并到对应任务行，没有任务快照的请求以及普通审计事件显示为“请求 #序号”。
  顶部关键词输入框匹配任务与全部关联审计字段，下拉框实时筛选：全部对象 /
  活动任务 / 运行中 / 已挂起 / 已完成或成功 / 失败 / 已拒绝 / 仅请求。
  状态列按运行中、已挂起、已完成、失败、成功、拒绝、信息着色。
  终止、挂起、恢复、复制、打开日志、刷新和“包含子进程树”全部在表格右键菜单中，
  页面底部不再放置重复按钮；“包含子进程树”是固定文案勾选项，只更新勾选状态。
  右键任务行可复制当前单元格、制表符分隔整行、任务与全部关联记录详情，并执行
  终止/挂起/恢复；右键请求行可复制对应内容与完整审计详情；右键空白处可刷新。
  全部 8 列每个单元格都有完整 tooltip。挂起/恢复使用 ntdll 的
  `NtSuspendProcess` / `NtResumeProcess`，受 `AllowSuspend` 策略约束。
- **安全设置**：修改持久策略、调用者名单和“暂停后允许基础响应”（默认开启）。
  策略保存在当前实例独立的 HKLM 键；
  开关、名单模式和名单内容修改后实时写回并立即对后续请求生效，页面不提供重复的
  “刷新/立即写回”按钮，只显示实时保存结果。窗口自身不受调用者名单限制。

运行页使用长连接交互会话。左栏“应用执行记录”只显示权限、PID、任务、退出码、
结果和审计摘要；右栏是单一可编辑 STDIO 终端，输出与当前一行命令保持在同一输入流。
stdout/stderr 按到达顺序回填，完整历史保留 100000 行、单行 32768 列，不再有
128 KiB 截断。虚拟视口只为当前可见行创建 DWrite layout，普通字符输入
只更新当前草稿；只有输出追加、历史导航、提交清行等
真实文本变化才重置组合视图。会话输出队列上限 4 MiB，UI 以 20Hz 刷新终端，
每批最多消费 32 KiB，超量时向管道和目标 stdout 传递背压；
队列中的输出不会被丢弃。
输入区支持 Enter 发送、↑/↓ 浏览历史、Ctrl+U 清空
草稿、Ctrl+D 结束子进程输入；协议始终传输原始字节，右侧编码下拉框实时决定输入
编码与输出解码。默认 OEM（与 cmd 管道代码页一致），运行中切换会立即重置解码器
并重放最近最多 64 MiB 的原始输出。敏感草稿不会进入左侧记录或审计。终端和左侧
记录使用 Consolas 等宽字体。
历史输出可自由框选、
Ctrl+C 复制，拖入输入区时按 COPY 插入当前草稿，不会 MOVE、剪切或改写历史；
输入区内部仍可正常拖拽编辑。左栏“应用执行记录”只写结构化行为字段，例如
`WINDOW_CONSOLE_START`、`NATURAL_CONSOLE_DONE`、`REDIRECT_TO_CONSOLE`、
`pid`、`task`、`code`、`exit`、`privilege` 与 `message`，不写解释性长句。

## 持久策略与单次参数

单次参数只影响当前 `run`：`--as`、`--capture`、`--interactive`、
`--window=hidden|auto`、`--console=create|attach:<PID>|create-attach`、
`--encoding`、命令行与工作目录。
持久策略由安全设置页写入 HKLM，普通 CLI 参数不能覆盖：

- `AllowAdmin/AllowStandard/AllowGuest/AllowTrustedInstaller`
- `ConfirmRun/ConfirmTrustedInstaller/ConfirmKill`
- `AllowCapture/AllowWindow/AllowConsole/AllowSuspend`
- `AllowBasicResponsesWhilePaused`（默认开启）
- `CallerMode=off|whitelist|blacklist` 与 `CallerList`

新安装默认 `ConfirmRun=true`、`ConfirmTrustedInstaller=true`、
`ConfirmKill=true`。已有实例已经明确写入的持久值不会被自动覆盖。

外部高权限请求需要确认时会弹出 ZufyUI 模态框；拒绝时可在弹窗填写原因，
原因会进入回复与审计。窗口运行页的 Run 点击本身视为人工确认。调用者名单按
父进程 EXE 名（不含分隔符）或完整路径匹配。它只是来源策略，不会替代共享令牌
与同路径客户端认证。

### 服务暂停闸门

暂停由 UI 调用服务进程内接口完成，不开放 CLI/MCP 暂停命令，也不能由普通客户端
伪造。暂停不会停止服务进程，也不会自动挂起现有任务。服务端在管道入口统一判断：

- `AllowBasicResponsesWhilePaused=1`：
  - 放行 `Status`、`ListCapabilities`、`GetEnvironment`、`ListTasks`、
    `GetTaskStatus`、只读 `RunSystemOperation`；
  - 放行减少工作量的 `TerminateTask`、`SuspendTask`、`KillProcess`、
    `ShutdownService`；
  - 拒绝 `RunProcess`、`RunInteractive`、`WaitTask`、`ResumeTask` 和变更型
    `RunSystemOperation`，返回 `SERVICE_PAUSED`，消息含暂停原因。
- `AllowBasicResponsesWhilePaused=0`：暂停期间所有管道连接在读取请求帧前直接
  断开，不发送任何响应，连 `Status` 也表现为连接失败；UI 的进程内操作仍有效。
- UI 直接调用 `BrokerService::ResumeTask` 也会检查暂停状态并写拒绝审计，不能
  绕过管道闸门恢复任务。
- 已经接受的交互会话继续处理其既有生命周期；新的创建/恢复请求不会接受。

统一任务与请求表为“时间 / 对象 / 状态 / 权限 / 命令或目标 / PID或客户端 /
调用者或来源 / 结果或详情”八列。拒绝原因、终止原因和失败详情直接保留在结果列
及完整详情中，不拆成额外列；每个单元格都有完整内容 tooltip，右键还可复制
单元格、整行、完整详情或当前筛选列表的全部行，避免长目标或原因被省略号截断后
无法查看。最后一列在表格宽度、前七列宽度或纵向滚动条状态变化时自动填充剩余
宽度。
任务管理页和运行页结束窗口内任务时，ZufyUI 确认框中的“终止原因”在确认或拒绝
时都会写入结果的 `TaskTerminate` 审计事件（磁盘 JSON Lines 与管理界面的结果列），
拒绝原因与终止原因都不会只停留在状态栏；结构化 `taskId` 同步写入相关审计事件，
因此任务操作会立即归并到同一任务行。

主窗口与 ZufyUI 确认框显式关闭 UI Automation。管理员窗口无法被普通权限的
UIA/CUA 操作是预期行为；自动化应使用 CLI、管道和审计日志。

界面在任务管理页统一显示任务与请求：

- 时间（任务行展示开始时间，tooltip 含结束时间与最近关联事件）
- 对象（任务 `#ID` 或请求 `#序号`）
- 状态与语义颜色
- 权限层
- 命令或请求目标
- 作用进程 PID 或客户端 PID/镜像
- 调用者镜像与来源
- 结果详情、拒绝/终止原因与关联审计数量

关闭窗口只会隐藏到托盘；单击或双击托盘图标重新显示。托盘菜单可显示窗口、
打开审计日志或退出管理员服务。

退出时 UI 先发停止事件，再在定时器中等待工作线程结束。正在等待的子进程不会
被结束，它会继续运行；客户端因服务停止而无法收到最终结果时，应结合子进程
PID 与审计日志确认状态。

## 审计日志

位置：

```text
%LOCALAPPDATA%\ZBroker\broker-audit.log
```

每行一个 UTF-8 JSON 对象：

```json
{"seq":7,"taskId":42,"time":"2026-12-25 21:00:00.123","pid":5678,"image":"C:\\Apps\\ZBroker\\ZBroker.exe","command":"RunProcess","privilege":"guest","target":"cmd.exe /d /c whoami","outcome":"ok","result":"退出码 0"}
```

`taskId` 仅在事件关联具体任务时非零，并在磁盘 JSON 中出现；
`outcome` 为 `info`、`ok`、`denied` 或 `failure`。所有完整请求都同时记录
客户端 PID 和客户端镜像路径；畸形帧、超时、路径不符、令牌错误和未知命令也
会留下记录。日志只追加不轮转，需要时由运维归档。

## 错误码

客户端自身错误通常返回：

- `INVALID_ARGUMENTS`：命令行或参数不合法。
- `CLIENT_ERROR`：服务未运行、连接/读写失败、超时或响应无效。

服务端已处理的请求可能返回：

- `OK`、`STILL_RUNNING`、`PROCESS_EXIT_NONZERO`
- `AUTH_FAILED`、`FORBIDDEN_CLIENT`
- `INVALID_REQUEST`、`INVALID_ARGUMENTS`、`UNKNOWN_COMMAND`
- `PROTECTED_PID`、`OPEN_PROCESS_FAILED`、`TERMINATE_FAILED`
- `INVALID_COMMAND`、`INVALID_WORKING_DIRECTORY`
- `INVALID_PRIVILEGE`
- `SERVICE_PAUSED`（附用户暂停原因）
- `CREATE_PROCESS_FAILED`、`WAIT_FAILED`、`SERVICE_STOPPING`
- `UNKNOWN_OPERATION`、`INVALID_OPERATION_PARAMETERS`、`OPERATION_TIMEOUT`

## 故障排查

### 管理员服务未运行

先运行 `ZBroker.exe ensure`。若已有旧版托盘服务，请先从旧托盘退出；
2.8.0 使用 `.v9` 独立管道与 protocol 9，并会轮换当前实例自己的 HKCU 令牌；
旧 protocol 8 服务不会与新客户端混用。

### 认证失败 / 客户端未获授权

确认客户端就是当前服务正在使用的那个绝对路径下的 `ZBroker.exe`。复制到
其他目录、改名或使用旧客户端都会被拒绝。

### 连接失败或管道忙

服务有 8 个并发实例；正常不会因一个长命令全部占满。所有实例均忙或服务刚
启动时，`ensure` 会等待就绪。仍未恢复时退出托盘服务后重新 `ensure`。

### run 输出在哪里

`run` 不代理 stdout/stderr。使用 `cmd /c ... > file`，或直接启动一个会自行
写日志的程序。

## 构建与测试

```powershell
powershell -ExecutionPolicy Bypass -File build.ps1
powershell -ExecutionPolicy Bypass -File tools\run_tests.ps1
```

`build.ps1` 默认生成单文件发布包 `dist\ZBroker.exe`；`-NoKill` 输出到
`tmp_fast\no-kill-时间戳`，不会碰正在运行的服务。`-SkipTests` 可只构建。
