# ZBroker

[简体中文](README.md) | [English](README.en.md)

**Windows 本机多权限执行代理、任务管理与交互式 STDIO 服务**

ZBroker 把管理员服务端、托盘管理界面和普通权限命令行客户端合并到同一个
`ZBroker.exe` 中。首次通过 UAC 启动一次后台服务后，普通程序、脚本和自动化
工具可以通过本机命名管道提交受认证、受策略控制、全程审计的命令执行请求。

> **安全提示**
>
> ZBroker 是高权限执行工具，不是安全沙箱。`admin` 与 `trustedinstaller`
> 都拥有很高的系统权限。调用方在提交 `run`、`kill`、任务树操作前必须取得
> 用户明确确认，并坚持最小权限原则。

| 项目 | 信息 |
| --- | --- |
| 当前版本 | 2.8.0 |
| 通信协议 | protocol 9 |
| 支持平台 | Windows 10 / 11 x64 |
| 发布形态 | 单文件 `ZBroker.exe` |
| 开发语言 | C++20 / MSVC |
| 界面库 | ZufyUI 2.3.4（MIT） |
| 使用文档 | [USAGE.md](USAGE.md) |
| MCP 指南 | [MCP.md](MCP.md) |
| 变更记录 | [CHANGELOG.md](CHANGELOG.md) |

## 目录

- [项目简介](#项目简介)
- [核心功能](#核心功能)
- [系统要求](#系统要求)
- [快速开始](#快速开始)
- [MCP 与 Agent 接入](#mcp-与-agent-接入)
- [权限分层](#权限分层)
- [运行模式](#运行模式)
- [任务管理](#任务管理)
- [管理界面](#管理界面)
- [安全策略](#安全策略)
- [隔离实例与安全更新](#隔离实例与安全更新)
- [CLI 与 C++ 客户端 API](#cli-与-c-客户端-api)
- [Native System API 路线图](#native-system-api-路线图)
- [审计与安全边界](#审计与安全边界)
- [构建与测试](#构建与测试)
- [项目结构](#项目结构)
- [开发与贡献](#开发与贡献)
- [许可证](#许可证)

## 项目简介

在 Windows 上，普通权限脚本经常需要少量管理员能力；一个进程里同时完成
UAC、权限降级、任务跟踪、STDIO 中转和审计也很容易变成难以维护的专用脚本。
ZBroker 将这些问题收拢到一个本机代理中：

- **一次提权，长期服务**：`ensure` 触发一次 UAC，之后普通权限命令行通过
  命名管道调用已认证服务，不需要每次重新提权。
- **按需选择真实权限层**：每次运行显式选择 `admin`、`standard`、`guest` 或
  `trustedinstaller`，响应和审计都回显实际使用的权限层。
- **任务可管理**：运行中的任务有稳定的任务 ID、PID、状态、退出码和结果，
  可按任务或进程树终止、挂起、恢复，也可以阻塞等待完成。
- **长连接与真实控制台**：支持交互式 STDIO 原始字节中转、真实控制台分配、
  附加已有控制台、把运行中任务的 STDIO 重定向到新控制台。
- **策略与审计**：每个实例有独立 HKLM 安全策略、调用者父进程名单、确认策略
  和 JSON Lines 审计日志。
- **服务暂停闸门**：管理 UI 可暂停整个服务并填写原因；暂停时基础查询与终止/
  挂起可用，创建和恢复任务被服务端拒绝；可关闭“暂停后允许基础响应”实现完全
  静默。
- **Agent 系统感知**：`status`、`environment`、`capabilities` 返回结构化环境、
  当前暂停/策略/任务状态和带参数 schema 的能力目录。
- **结构化系统操作**：固定目录（进程/服务/文件元数据/目录创建等）以 STDIN
  JSON 调用同一 EXE helper，不走 shell，仍受权限层、策略、确认、暂停与审计约束。
- **单文件分发**：发布物只有一个 `ZBroker.exe`，服务端与客户端不会因版本
  或路径不一致而拆成两个组件。

ZBroker 当前仅提供 Windows 本机能力，不提供网络监听服务、跨用户代理或远程
主机管理接口。

## 核心功能

- **单文件双角色**：无参数或 `serve` 启动管理员托盘服务；带 `ensure`、
  `status`、`capabilities`、`environment`、`system`、`run`、`kill`、`tasks`
  等子命令时作为客户端运行；旧 `ping` 保留为 `status` 兼容别名。
- **固定白名单协议**：protocol 9 帧包含魔数、版本、命令、参数数量、精确长度
  与 64 KiB 上限校验；消息类型固定，不支持发送任意脚本或任意协议对象。
- **四种主令牌权限层**：`admin`、`standard`、`guest`、
  `trustedinstaller`，每次响应和审计均带 `privilege`。
- **并发本机管道**：8 个命名管道实例并行服务，握手与响应都有超时；一个
  长命令等待子进程时不会阻塞其它客户端。
- **任务生命周期**：`tasks list|status|wait|terminate|suspend|resume`，
  服务保留最近 500 条完成记录；挂起与恢复使用
  `NtSuspendProcess` / `NtResumeProcess`。
- **交互式 STDIO**：`run --interactive` 保持客户端存活，原始字节在
  stdin/stdout/stderr 之间双向转发；stdin 中的敏感内容不会写入命令行、
  任务目标或审计。
- **真实控制台三种模式**：`--console=create`、`--console=attach:<PID>`、
  `--console=create-attach`，并有对应的运行中任务 STDIO 重定向能力。
- **实时管理界面**：服务概览、运行命令、任务管理、安全设置四页；表格支持
  实时筛选、语义着色、完整 tooltip、右键复制和任务操作；服务概览可暂停/恢复
  服务闸门并显示暂停原因。
- **MCP Server（Agent 工具协议）**：`ZBroker.exe mcp --stdio` 作为普通权限
  MCP Server，兼容 modern `2026-07-28` 与 legacy `2025-11-25`，向 Agent
  暴露 12 个受策略、暂停闸门与审计约束的工具。
- **隔离实例**：`--instance=<id>` 派生独立管道、单例互斥体、HKCU 令牌与
  审计文件，可用于备用版本无中断验证和并行运行。
- **结构化审计**：记录时间、客户端 PID、完整镜像路径、命令、权限、目标、
  结果与分类；默认实例和备用实例各自独立保存。

## 系统要求

### 运行

- Windows 10 或 Windows 11，x64。
- 需要管理员账户完成首次 UAC 授权。
- 发布版 `ZBroker.exe` 使用静态 C++ 运行库，不要求单独安装 VC++ 运行库。
- 当前仓库未配置 Authenticode 代码签名证书。自行构建或下载的二进制首次
  启动时，Windows 可能提示“未知发布者”；请核对来源和 SHA-256。

### 构建

- 支持 C++20 的 Visual Studio MSVC x64 工具链。
- Windows SDK。
- PowerShell 5.1 或更高版本（用于 `build.ps1` 与 `tools/run_tests.ps1`）。

`build.ps1` 会通过 Visual Studio Installer 的 `vswhere` 自动定位最新可用的
x64 C++ 工具链。

## 快速开始

### 1. 获取或构建

从 GitHub / Gitee Releases 下载 `ZBroker.exe`，或从源码构建：

```powershell
powershell -ExecutionPolicy Bypass -File build.ps1
```

发布产物位于 `dist\ZBroker.exe`。开发期间若不希望触碰正在运行的默认服务：

```powershell
powershell -ExecutionPolicy Bypass -File build.ps1 -NoKill
```

`-NoKill` 会把结果写入 `tmp_fast\no-kill-<时间戳>\ZBroker.exe`，不会结束
任何正在运行的实例。

### 2. 启动管理员服务

```powershell
.\dist\ZBroker.exe ensure
.\dist\ZBroker.exe status
.\dist\ZBroker.exe capabilities
.\dist\ZBroker.exe environment
```

`ensure` 在服务未运行时通过 `runas` 启动同一个 EXE 并请求一次 UAC；成功后，
管理员服务以托盘程序常驻。也可以直接双击 `ZBroker.exe`。
`status` 返回单行 JSON，`data` 中包含服务、worker、暂停原因、任务/审计统计、
当前策略、Windows 环境快照和能力摘要。

结构化系统操作需显式提供权限层；复杂或敏感参数可走文件或 STDIN：

```powershell
.\dist\ZBroker.exe system process.list --as=standard --params='{"limit":20}'
'{"path":"C:\\Windows"}' | .\dist\ZBroker.exe system filesystem.stat --as=standard --params-stdin
```

### 3. 运行命令

不指定 `--as` 时沿用兼容行为使用 `admin`。不确定命令是否需要管理员能力时，
应显式选择 `standard` 或 `guest`：

```powershell
.\dist\ZBroker.exe run --as=standard -- 'cmd.exe /d /c whoami /groups'
.\dist\ZBroker.exe run --as=guest -- 'cmd.exe /d /c whoami /groups'
.\dist\ZBroker.exe run --as=admin -- 'cmd.exe /d /c whoami /all'
```

`trustedinstaller` 只应用于确实需要组件所有权的操作：

```powershell
.\dist\ZBroker.exe run --as=trustedinstaller -- 'whoami.exe /user'
```

### 4. 查看任务

```powershell
.\dist\ZBroker.exe tasks list
.\dist\ZBroker.exe tasks status --id=42
.\dist\ZBroker.exe tasks wait --id=42 --timeout-ms=30000
```

CLI 向标准输出写单行 UTF-8 JSON，并用进程退出码表示命令级成功或失败。
完整命令、参数和错误码见 [USAGE.md](USAGE.md)。

## MCP 与 Agent 接入

MCP（Model Context Protocol，模型上下文协议）是 Agent 宿主发现和调用外部工具
的标准。ZBroker 内置一个标准输入输出（STDIO，Standard Input/Output）MCP
Server，入口为：

```powershell
.\dist\ZBroker.exe mcp --stdio
```

这个 MCP Server 进程以**普通用户权限**运行，不自行提权；它只把 Agent 的工具
调用转换为对 ZBroker 管理员服务的本机命名管道请求。真正的提权、策略检查、
确认框和审计仍由已启动的 Broker 服务完成。

当前暴露 12 个工具：

- `zbroker_status`：完整服务、暂停/策略/任务/审计/环境快照
- `zbroker_capabilities`：能力目录、参数 schema、策略与暂停可用性
- `zbroker_environment`：Windows 版本、架构、会话、完整性、内存、代码页与 shell
- `zbroker_system_operation`：固定结构化系统操作（只读或变更型）
- `zbroker_run`：显式选择 `admin/standard/guest/trustedinstaller` 运行命令
- `zbroker_list_tasks`、`zbroker_task_status`、`zbroker_wait_task`：查询/等待任务
- `zbroker_terminate_task`、`zbroker_suspend_task`、`zbroker_resume_task`：管理任务
- `zbroker_kill_process`：按 PID 结束进程

MCP 配置示例（Claude Desktop / Cursor / VS Code / Codex）见
[MCP.md](MCP.md)。所有工具都保留 Broker 的调用者策略、用户确认和审计；
`zbroker_run` 与 `zbroker_system_operation` 强制显式权限层，不隐式添加 shell，
也不把 `admin` 设为默认值。服务暂停时，Agent 可据 `zbroker_status` 的
`pauseReason` 向用户说明暂停原因；变更操作返回 `SERVICE_PAUSED`。
当前版本尚未实现 MCP 进度通知、事件订阅、resources/prompts 和 HTTP 传输。

### DSHNext / DeepSeek Harness 插件

仓库的 [dsh-plugin/](dsh-plugin/) 提供已验证的 DSHNext 配置型 MCP bundle
`@local/zbroker-mcp`。它把 DSH 的 `@deepseek-ai/dsh-mcp-client` 指向
`ZBroker.exe mcp --stdio`，自动在 DSH Agent 中注册对应 12 个
`mcp__zbroker__*` 工具。DSH Desktop Next `2.0.22-next` 已实测安装并通过
只读调用验证，安装说明、完整规格和记录见
[dsh-plugin/README.md](dsh-plugin/README.md)。

## 权限分层

每次 `run` 都可以显式选择目标权限层；省略时兼容使用 `admin`。响应会带
`"privilege"`，避免调用方猜测实际执行层。

| 权限层 | 令牌来源 | 典型用途 |
| --- | --- | --- |
| `admin` | 当前提升后的 Broker 管理员主令牌 | 需要管理员权限、且调用方明确确认过的命令 |
| `standard` | 当前交互用户 Explorer 的非提升主令牌 | 普通用户上下文、不应持有管理员能力的任务 |
| `guest` | 从 `standard` 主令牌派生的受限主令牌，Low 完整性 | 运行来源或行为不确定的命令，限制写入与危险特权 |
| `trustedinstaller` | 从 SCM 确认的 `TrustedInstaller.exe` 服务进程复制的 TI 主令牌 | 需要 TrustedInstaller 组件所有权的操作 |

`guest` 不是 Windows 内置 Guest 账户，也不会创建新用户。它仍代表当前用户，
只是降低完整性、禁用最大特权集合并保留目录遍历等初始化必需能力，因此
**不是网络或内核级恶意代码容器**。

### TrustedInstaller 的保守策略

- 只从 SCM 返回、镜像确认为 `TrustedInstaller.exe`、令牌身份匹配的服务进程
  复制主令牌。
- 服务正在运行时直接复用；服务已停止时只按需请求启动并等待就绪。
- 不申请 `SERVICE_STOP`，不调用 `ControlService(...STOP)`，不停止、重启或
  重配 Windows Modules Installer，不干扰系统更新和组件维护。
- 服务被系统禁用时返回错误，不自动启用，也不提供通用 `SYSTEM` 提权档位。

## 运行模式

| 模式 | 参数 | 说明 |
| --- | --- | --- |
| 隐藏启动类 | 默认、`--window=hidden` | 添加 `CREATE_NO_WINDOW`；控制台程序不显示窗口，GUI 程序自行决定 |
| 自然启动类 | `--window=auto` | 不强制 `CREATE_NO_WINDOW` 或 `CREATE_NEW_CONSOLE`，由目标程序和系统决定窗口，受 `AllowWindow` 约束 |
| 有界捕获 | `--capture` | 单次经 `cmd.exe /d /s /c` 执行，stdout/stderr 各最多返回 8000 字符；不改写默认无 shell 语义 |
| 交互式 STDIO | `--interactive --encoding=<enc>` | 客户端长连接，原始字节双向中转；默认建议 `raw`，支持 `utf8/gbk/oem/ansi/utf16le/auto` |
| 真实控制台 | `--console=create`、`attach:<PID>`、`create-attach` | 分配新控制台、附加已有控制台或分配并绑定新控制台；受 `AllowConsole` 约束 |

`--capture`、`--window=auto`、`--interactive` 与真实控制台模式互斥。运行中的
窗口内交互任务可以通过“分配新控制台并重定向”或
`BrokerInteractiveSession::RedirectToConsole` 把 STDIO 切换到新开的真实
控制台，目标 PID、任务 ID、进程和令牌保持不变。

## 任务管理

Broker 启动的每个任务都会分配稳定的 `taskId`，并记录根进程 PID、权限层、
命令行、工作目录、调用者镜像和时间信息。服务保留活动任务和最近 500 条完成
记录。

```powershell
.\dist\ZBroker.exe tasks list
.\dist\ZBroker.exe tasks status --id=42
.\dist\ZBroker.exe tasks wait --id=42
.\dist\ZBroker.exe tasks wait --id=42 --timeout-ms=30000
.\dist\ZBroker.exe tasks terminate --id=42 --reason="用户要求停止"
.\dist\ZBroker.exe tasks terminate --id=42 --tree --reason="清理任务树"
.\dist\ZBroker.exe tasks suspend --id=42 --tree
.\dist\ZBroker.exe tasks resume --id=42 --tree
```

- `tasks wait` 阻塞到任务结束；省略 `--timeout-ms` 或传 `0` 表示一直等待，
  超时返回 `TASK_WAIT_TIMEOUT`。
- `--tree` 覆盖当前任务管理快照中可确认的全部后代进程。
- 终止原因会写入任务结果、`TaskTerminate` 审计和 UI 状态反馈。
- 挂起/恢复受持久策略 `AllowSuspend` 控制。

## 管理界面

ZBroker 启动后显示四页管理窗口，并在系统托盘保留入口：

- **服务概览**：服务 PID、审计统计卡片和基础操作；点击“服务进程”卡片复制
  PID。提供“暂停服务 / 恢复服务”按钮和 ZufyUI 原因确认框；暂停时状态徽章、
  tooltip 与提示行显示原因。暂停后 UI 仍可修改策略、查看任务、终止或挂起任务。
- **运行命令**：选择权限层、命令行和工作目录；左侧显示结构化应用执行记录，
  右侧是单一可编辑交互终端，支持历史输出、拖选复制、编码切换、发送 STDIN 和
  真实控制台重定向。
- **任务管理**：单一“统一任务与请求”表。结构化 `taskId` 相同的审计记录合并到
  对应任务行，没有任务快照的请求显示为“仅请求”；支持活动/运行中/已挂起/
  已完成/失败/已拒绝/仅请求筛选、关键词搜索、语义着色、全单元格 tooltip，
  以及右键复制、终止、挂起、恢复、打开日志和刷新。最后一列自动填充剩余宽度。
- **安全设置**：四档权限开关、确认策略、捕获/自然窗口/真实控制台/挂起能力、
  “暂停后允许基础响应”（默认开启）和调用者黑白名单；修改后实时写入当前实例的
  HKLM 策略并立即生效。

主窗口和 ZufyUI 确认框都显式关闭 UI Automation。管理员窗口不依赖普通权限
UIA/CUA 操作；自动化应使用 CLI、命名管道和审计日志。

## 安全策略

持久策略由提升后的服务写入每个实例独立的 HKLM 策略键，普通 CLI 参数不能
覆盖：

- `AllowAdmin`、`AllowStandard`、`AllowGuest`、`AllowTrustedInstaller`
- `ConfirmRun`、`ConfirmTrustedInstaller`、`ConfirmKill`
- `AllowCapture`、`AllowWindow`、`AllowConsole`、`AllowSuspend`
- `AllowBasicResponsesWhilePaused`（默认开启）
- `CallerMode=off|whitelist|blacklist` 与 `CallerList`

外部高权限请求命中确认策略时显示 ZufyUI 模态确认框，用户拒绝或终止任务时可
填写原因。调用者名单按父进程 EXE 名或完整路径匹配，它是来源策略，不会替代
共享令牌和同路径镜像认证。

新安装默认 `ConfirmRun=true`、`ConfirmTrustedInstaller=true`、
`ConfirmKill=true`。这些是持久默认值，已有实例显式保存的策略不会被覆盖。

### 服务暂停边界

暂停是服务端闸门，不是停止进程，也不会自动挂起现有任务。`AllowBasicResponsesWhilePaused=true`
时：

- 允许：`status`、`capabilities`、`environment`、任务列表/状态、只读结构化操作，
  以及减少工作量的 `terminate`、`suspend`、`kill`、`shutdown-instance`；
- 拒绝：`run`、交互任务创建、`wait`、`resume`、变更型结构化操作，统一返回
  `SERVICE_PAUSED` 并包含暂停原因；
- 管理 UI 通过进程内受控接口继续暂停/恢复、改策略、查看日志和终止/挂起任务；
  `BrokerService::ResumeTask` 自身也拒绝暂停状态下被 UI 直接调用。

当该设置为 `false` 时，暂停期间所有管道连接在读帧前直接断开，不返回任何帧，
连 `status` 也不响应；只有进程内 UI 操作仍有效。

## 隔离实例与安全更新

每个 `--instance=<id>` 使用独立的管道、单例互斥体、HKCU 令牌键与审计路径。
实例名只允许小写字母、数字、`-`、`_`，首字符必须为字母或数字，最长 32 字符。

推荐的候选验证流程：

```powershell
powershell -ExecutionPolicy Bypass -File build.ps1 -NoKill
New-Item -ItemType Directory -Force .\standby
Copy-Item .\tmp_fast\no-kill-<时间戳>\ZBroker.exe .\standby\ZBroker.exe
.\standby\ZBroker.exe --instance=standby ensure
.\standby\ZBroker.exe --instance=standby status
.\standby\ZBroker.exe --instance=standby run --as=guest -- 'cmd.exe /d /c exit 0'
```

默认与备用实例互不停止、互不覆盖令牌和日志。升级前应退出旧默认实例，避免
同时保留两个不同版本的服务进程。

## CLI 与 C++ 客户端 API

### CLI

- `status`：完整服务运行情况与环境快照；`ping` 为兼容别名。
- `capabilities` / `environment`：能力发现与 Windows 环境感知。
- `system <操作ID> --as=<级别> [--params|--params-file|--params-stdin]`：固定
  结构化系统操作。
- `ensure`：确保服务运行，必要时请求一次 UAC。
- `run`：按指定权限层提交命令，可选择隐藏/自然启动类、捕获、交互 STDIO
  或真实控制台模式。
- `kill`：按 PID 结束单个进程，拒绝 PID 0、PID 4 和服务自身。
- `tasks` / `terminate-task`：列出、查询、等待、终止、挂起和恢复任务。
- `shutdown-instance` / `restart-instance`：优雅停止或重启当前实例。
- `mcp [--stdio]`：作为 MCP Server 向 Agent 暴露 ZBroker 工具。
- `help`、`version`：帮助与版本信息。

### C++ 客户端

公开客户端入口位于 [`src/BrokerClient.h`](src/BrokerClient.h)，包括：

- `StatusViaBroker`（`PingBroker` 兼容别名）、`EnsureBroker`、`InvokeBroker`、
  `ListCapabilitiesViaBroker`、`GetEnvironmentViaBroker`、
  `RunSystemOperationViaBroker`
- `RunProcessViaBroker`
- `KillProcessViaBroker`
- `ListTasksViaBroker`、`GetTaskStatusViaBroker`、`WaitTaskViaBroker`
- `TerminateTaskViaBroker`、`SuspendTaskViaBroker`、`ResumeTaskViaBroker`
- `ShutdownServiceViaBroker`
- `BrokerInteractiveSession`：`Start`、`SendInput`、`CloseInput`、
  `RedirectToConsole`、`Wait`、`Result`

ZBroker 目前没有公开的 HTTP/REST/gRPC 服务。客户端通过本机命名管道使用
protocol 9；服务端只接受与自身完整镜像路径一致、持有该实例共享令牌的客户端。
协议帧上限为 64 KiB payload，最多 64 个命令行参数。

## Native System API 路线图

> 本节是后续规划，不代表 2.8.0 已全部实现。2.8.0 已落地的是
> `capabilities`、`environment` 和固定 `RunSystemOperation` 目录：
> `environment.get`、`process.list`、`process.get`、`service.query`、
> `filesystem.stat`、`filesystem.create_directory`。

ZBroker 的下一阶段目标不是把每个 Win32 API 暴露成一个 MCP 工具，而是建立
**领域级、固定白名单、可审计的 Native System API**：让 Agent 面对稳定的业务
语义，由 Broker 内部组合一个或多个原生 API，并统一处理参数 Schema、权限层、
暂停闸门、确认策略、超时、取消、结果验证和审计。

### 设计原则

- 按领域建模，例如 `process.inspect`、`security.inspect_token`、
  `service.inspect`、`filesystem.inspect_security`，不暴露原始 API 函数名。
- 只读查询和变更操作分开；固定目录仍由代码生成，不接受调用方注册任意
  Win32 API 或加载高权限 DLL。
- 所有操作仍在所选 `admin/standard/guest/trustedinstaller` 真实令牌下执行，
  策略、确认、暂停和审计由 Broker 服务端决定，不能相信客户端声明。
- 结果必须区分“确实不存在”“无权限读取”“当前系统不支持”“未知/已退出”，
  不能把所有失败折叠为空字符串；进程身份至少使用 PID + 创建时间，避免 PID
  复用。大型 ACL、组列表和进程结果需要分页或游标，不能突破 64 KiB 协议限制。

### 建议优先级

1. 升级能力注册模型：增加 `domain`、细分风险等级、暂停类别、确认类别、单项
   超时、最大结果大小、敏感字段脱敏和稳定错误码，并让 Schema、CLI 帮助、MCP
   描述与参数校验共享同一份定义。
2. 用 Windows Job Object（内核维护的进程组）强化任务树和生命周期：新任务可在
   `CREATE_SUSPENDED` 后加入 Job 再恢复，减少仅靠父子 PID 快照造成的断链、
   PID 复用和取消不完整问题。
3. 首批只读 Inspector：Process（镜像、父进程、创建时间、session、基础令牌
   摘要、完整性）、Token（SID、组、特权、提升/受限状态）、Service（状态、
   配置、依赖和账户摘要）、File Security（所有者、DACL/SACL 读取、继承、
   重解析点和明确访问掩码的 `AccessCheck`）。SACL（系统访问控制列表）和
   安全描述符只读本身也需要字段级脱敏与权限失败语义。
4. 在现有事件订阅 API 上统一实现文件、注册表、服务、设备和进程监控：必须
   复用 Task ID，支持取消、超时、背压和缓冲溢出提示，不另造一套异步体系。
5. 最后再加入受控变更操作。服务控制必须使用受保护服务黑名单，绝不操作
   TrustedInstaller、Windows Update、Defender 等关键服务；注册表写入、ACL
   修改等安全敏感操作应单独分级、默认关闭并强确认。

### 暂不开放

- 不对外暴露 `SetThreadToken`、`ImpersonateLoggedOnUser` 或
  `AdjustTokenPrivileges`（调整访问令牌特权）；令牌创建、复制和提权仍只属于
  Broker 内部权限层实现。`AdjustTokenPrivileges` 只能启用令牌原本已有的特权，
  不能凭空增加权限。
- 不把通过 `NtQueryInformationProcess`（NT 原生接口，不是稳定公开 Win32 API）
  读取任意进程 PEB/命令行作为基础能力；它易受版本、位数、保护进程和权限影响，
  命令行也经常包含敏感信息。
- 不早期开放任意注册表写入、`RegSetKeySecurity` 或 `SetFileSecurityW`；不把
  “测试文件能否被打开”宣称为可靠的“文件是否被占用”判断。
- 不在第一阶段做窗口自动化。窗口句柄属于具体窗口站和登录会话，ZBroker 也
  明确关闭 UIA（UI Automation）；窗口存在、可见和可交互是不同概念。

## 审计与安全边界

### 审计日志

默认实例：

```text
%LOCALAPPDATA%\ZBroker\broker-audit.log
```

备用实例：

```text
%LOCALAPPDATA%\ZBroker\instances\<instance>\broker-audit.log
```

磁盘日志每行一个 UTF-8 JSON 对象，记录序号、时间、可选的关联 `taskId`、
客户端 PID、完整镜像路径、命令、权限层、目标、结果分类和结果详情。UI 内存
保留最近 250 条审计，任务管理器保留最近 500 条完成任务；统一表按 `taskId`
把任务相关审计并入任务行，其余请求独立显示。日志只追加不轮转，需要由部署者归档。

示例：

```json
{"seq":7,"taskId":42,"time":"2026-12-25 21:00:00.123","pid":5678,"image":"C:\\Apps\\ZBroker\\ZBroker.exe","command":"RunProcess","privilege":"guest","target":"cmd.exe /d /c whoami","outcome":"ok","result":"退出码 0"}
```

### 边界与限制

- 同用户下拥有相同 `ZBroker.exe` 路径和令牌访问能力的高权限代码仍可能滥用
  Broker；它不是跨用户隔离或恶意代码沙箱。
- `admin` 与 `trustedinstaller` 子进程继承高权限，必须谨慎使用。
- `guest` 是 Low 完整性受限主令牌，不是 Windows Guest 用户或内核沙箱。
- 审计日志是审查记录，不是防篡改账本；同一用户可改写或删除
  `%LOCALAPPDATA%` 下的文件。
- 发布二进制未配置 Authenticode 证书，UAC 可能显示未知发布者。
- `--window=auto` 只代表自然启动类，不保证控制台 STDIO 绑定或输入可用。
- 捕获模式 stdout/stderr 各最多返回 8000 字符，不用于完整日志收集。

## 构建与测试

```powershell
powershell -ExecutionPolicy Bypass -File build.ps1
powershell -ExecutionPolicy Bypass -File tools\run_tests.ps1
```

`build.ps1` 默认生成 `dist\ZBroker.exe`，并清理旧的客户端/调试残留；
`-NoKill` 不结束运行中实例，`-SkipTests` 只构建不运行测试。正常构建只检查
源码/脚本编码，发现异常会失败并提示显式运行 `build.ps1 -FixEncoding`，不再
静默改写工作区。

`.github/workflows/ci.yml` 在 main/PR 上构建并测试；推送 `v*` 标签会触发
`release.yml`，重新构建测试、生成 `ZBroker.exe.sha256` 并创建 GitHub Release。

测试脚本以 `/W4 /WX`、C++20 和 x64 编译测试程序，覆盖协议往返与畸形帧、
CLI 解析、Windows 参数引用、JSON 转义、并发审计、管道安全描述符、隔离实例、
权限层、长命令与停止、任务列表/等待/挂起/恢复、暂停闸门与静默策略、环境感知、
能力目录、结构化操作、应用路径歧义、交互式 STDIO 与 decoder 等。
最近一次 Release 构建后测试结果为 `674 passed, 0 failed`。

## 项目结构

```text
ZBroker/
├─ src/                     # 服务、客户端、协议、策略、审计、UI 与终端模型
├─ tests/                   # 核心单元/回环测试
├─ tools/
│  └─ run_tests.ps1         # /W4 /WX 测试构建与执行
├─ third_party/
│  └─ ZufyUI/               # 固定版本 UI 头文件快照（MIT）
├─ app.ico
├─ app.manifest             # asInvoker、DPI/Common Controls/长路径等配置
├─ app.rc                   # 图标与 Windows 版本资源
├─ build.ps1                # Release/Debug 构建入口
├─ ZBroker.vcxproj          # MSVC x64 C++20 项目
├─ USAGE.md                 # 完整 CLI、界面、策略与错误码文档
├─ MCP.md                   # MCP 术语、Agent 配置、工具协议与边界
├─ dsh-plugin/              # DSHNext/DeepSeek Harness 插件 bundle 与验证记录
├─ CHANGELOG.md             # 版本变更
├─ AGENTS.md                # 本仓库开发约束与验证门禁
├─ README.md                # 中文项目首页
└─ README.en.md             # English project homepage
```

## 开发与贡献

1. 阅读 [AGENTS.md](AGENTS.md) 的工程约束、安全边界与验证门禁。
2. 保持单文件 `ZBroker.exe` 发布形态，不拆出必选客户端 EXE；不绕过命名管道
   认证、共享令牌、同路径校验和审计。
3. 改动协议、权限、安全策略、任务管理或终端行为时同步更新
   [USAGE.md](USAGE.md)，并为新增边界补充测试。
4. 提交前运行 `powershell -ExecutionPolicy Bypass -File tools\run_tests.ps1`
   与 `git diff --check`。
5. 报告问题时请附上 Windows 版本、`ZBroker.exe version`、复现命令、期望结果、
   实际结果和必要的脱敏日志；不要在公开 issue 中粘贴令牌、密码或敏感命令。
6. 安全问题请优先通过代码托管平台提供的私密安全报告渠道联系维护者，不要在
   公开 issue 中直接发布可利用细节。

## 第三方组件

- **ZufyUI 2.3.4**：上游为
  [zhc9968/ZufyUI](https://github.com/zhc9968/ZufyUI)，commit
  `2df7afb501d89e2474a9ae3f1b9f0a7ed7754c43`，许可证见
  [third_party/ZufyUI/LICENSE](third_party/ZufyUI/LICENSE)，快照说明见
  [third_party/ZufyUI/UPSTREAM.md](third_party/ZufyUI/UPSTREAM.md)。
- ZBroker 自身使用的其它依赖和构建要求见 [ZBroker.vcxproj](ZBroker.vcxproj)。

## 许可证

本项目采用 **MIT License**，版权人为 **zhc9968**，年份为 **2026**。
完整条款见根目录 [LICENSE](LICENSE)。

第三方组件 ZufyUI 使用独立的 MIT 许可证，见
[third_party/ZufyUI/LICENSE](third_party/ZufyUI/LICENSE)。
