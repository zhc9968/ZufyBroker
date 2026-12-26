# ZBroker MCP 指南

本文面向第一次接触 MCP 的 ZBroker 用户，解释术语、连接方式、工具语义和安全边界。
MCP 的具体线上格式以
[Model Context Protocol Specification](https://modelcontextprotocol.io/specification/latest)
为准。

## 先懂几个术语

| 术语 | 中文解释 | 在 ZBroker 中对应什么 |
| --- | --- | --- |
| Agent | 智能体：能理解目标、规划步骤并调用工具的 AI 程序 | 你使用的 AI 客户端或自动化 Agent |
| MCP | Model Context Protocol，模型上下文协议；一套让 Agent 发现和调用外部能力的标准 | ZBroker 通过 `mcp` 子命令说这套协议 |
| Host | 宿主：承载 Agent 和 MCP 客户端的应用 | Claude Desktop、Cursor、VS Code、Codex 等 |
| MCP Client | 宿主内部的协议连接器 | 宿主自己启动并连接 `ZBroker.exe mcp --stdio` |
| MCP Server | MCP 服务端：向宿主提供工具、资源等能力 | `ZBroker.exe mcp --stdio` 进程 |
| Transport | 传输层：协议消息怎样在客户端和服务端之间传递 | 当前只支持 STDIO（标准输入输出） |
| STDIO | Standard Input/Output；子进程的标准输入和标准输出 | 宿主启动 ZBroker MCP 进程，逐行交换 JSON-RPC |
| JSON-RPC 2.0 | 用 JSON 表示请求、响应和通知的远程过程调用格式 | 每个 MCP 请求/响应/通知都是 JSON-RPC 对象 |
| Tool | 工具：Agent 可根据 JSON Schema（参数结构约束）调用的函数 | ZBroker 的 `zbroker_run`、`zbroker_list_tasks` 等 |
| Resource | 资源：供模型读取的只读上下文，例如文件或状态快照 | 当前版本暂未暴露 MCP resources |
| Prompt | 提示模板：宿主提供给用户的预置工作流 | 当前版本暂未暴露 MCP prompts |
| Capability | 能力：客户端和服务端声明自己支持哪些功能 | ZBroker 声明 `tools` 能力 |
| `_meta` | MCP 请求/响应附带的协议元数据 | modern 版本在 `_meta` 中携带协议版本和客户端能力 |
| modern | MCP 新代协议：每个请求自带 `_meta`，没有 `initialize` 会话握手 | ZBroker 支持 `2026-07-28` |
| legacy | MCP 旧代协议：先用 `initialize` 协商版本和能力 | ZBroker 兼容 `2025-11-25` 及更早常用版本 |
| `server/discover` | modern 的能力发现请求 | 客户端可先询问版本、能力和服务端身份 |
| progressToken | 客户端放进请求 `_meta` 的进度令牌 | 为后续长任务进度通知预留；当前版本尚未发送进度流 |
| `subscriptions/listen` | modern 的订阅长请求，用于接收列表或资源更新通知 | 当前版本尚未实现事件订阅推送 |

## 架构：MCP 进程不提权

```text
Agent Host（Claude / Cursor / VS Code / Codex）
        │  STDIO：逐行 JSON-RPC；stdout 只允许 MCP JSON
        ▼
ZBroker.exe mcp --stdio
        │  普通权限进程；只做协议转换和参数校验
        │  已认证的本机命名管道
        ▼
ZBroker 管理员服务（已由 ensure 启动）
        │  当前实例 HKLM 策略、调用者名单、确认框、审计
        ▼
目标子进程（admin / standard / guest / trustedinstaller）
```

MCP Server 本身以普通权限运行，**不会因为 Agent 调用它而获得管理员令牌**。
真正提权只发生在已经启动的 ZBroker 管理员服务中，且仍然经过原有管道令牌、同路径
镜像认证、持久策略、用户确认和审计。MCP Server 进程退出或崩溃不会自动提升权限，
也不会改变 Broker 的安全策略。

## 快速接入

### 1. 先启动 ZBroker 服务

```powershell
.\dist\ZBroker.exe ensure
.\dist\ZBroker.exe status
```

如果服务未运行，Agent 调用 `zbroker_status` 或 `zbroker_run` 会得到
`MCP_CLIENT_ERROR` 工具错误，而不是在 MCP 进程里偷偷请求 UAC。若用户在 UI
暂停服务：基础响应开启时，agent 可从 `zbroker_status.data.service` 读取
`paused/pauseReason`，只读工具与终止/挂起仍可用，其它调用返回
`SERVICE_PAUSED`；基础响应关闭时管道静默断开，MCP 层表现为客户端连接错误。

### 2. 配置宿主启动 MCP Server

通用命令：

```text
命令：C:\Tools\ZBroker\ZBroker.exe
参数：mcp --stdio
```

#### Claude Desktop

配置文件位置通常为 `%APPDATA%\Claude\claude_desktop_config.json`：

```json
{
  "mcpServers": {
    "zbroker": {
      "command": "C:\\Tools\\ZBroker\\ZBroker.exe",
      "args": ["mcp", "--stdio"]
    }
  }
}
```

#### Cursor

项目级 `.cursor/mcp.json` 或用户级配置：

```json
{
  "mcpServers": {
    "zbroker": {
      "type": "stdio",
      "command": "C:\\Tools\\ZBroker\\ZBroker.exe",
      "args": ["mcp", "--stdio"]
    }
  }
}
```

#### VS Code（当前 Copilot / Agent 的 portable 配置）

工作区 `.mcp.json` 或用户级 `mcp-config.json`：

```json
{
  "mcpServers": {
    "zbroker": {
      "type": "stdio",
      "command": "C:\\Tools\\ZBroker\\ZBroker.exe",
      "args": ["mcp", "--stdio"],
      "tools": ["*"]
    }
  }
}
```

VS Code 旧式 `.vscode/mcp.json` 的 `servers` 格式属于旧 editor-managed 配置，
新项目优先使用官方当前推荐的 `mcpServers` portable 配置。

#### Codex

`%USERPROFILE%\.codex\config.toml` 或项目 `.codex/config.toml`：

```toml
[mcp_servers.zbroker]
command = 'C:\Tools\ZBroker\ZBroker.exe'
args = ["mcp", "--stdio"]
```

也可以使用 Codex CLI 的等价命令添加（路径按实际安装位置替换）：

```powershell
codex mcp add zbroker -- "C:\Tools\ZBroker\ZBroker.exe" mcp --stdio
```

### 3. 在宿主中确认工具

大多数宿主会显示 MCP Server 的工具列表，并在第一次调用前要求用户确认。你应确认：

- 服务器显示为 `zbroker`；
- 工具数量为 12；
- 工具名称以 `zbroker_` 开头；
- 权限层参数没有被宿主自动改成 `admin`；
- 宿主不会把密码或令牌放进 `command_line`。

ZufyUI 确认框、ZBroker 自身策略、宿主工具确认是三层独立机制，不能互相替代。

## 工具清单

| 工具 | 读写/危险性 | 作用 |
| --- | --- | --- |
| `zbroker_status` | 只读 | 完整服务/暂停/worker/任务/审计/策略/环境快照 |
| `zbroker_capabilities` | 只读 | 能力目录、参数 schema、策略与暂停可用性 |
| `zbroker_environment` | 只读 | Windows 版本、架构、会话、完整性、内存、代码页与 shell |
| `zbroker_system_operation` | 混合 | 固定结构化操作；只读与变更型共用，需显式权限层 |
| `zbroker_run` | 写 / 有破坏性 | 用显式权限层运行一条命令；可捕获有界输出、启用自然启动类或真实控制台 |
| `zbroker_list_tasks` | 只读 | 列出活动与最近完成任务 |
| `zbroker_task_status` | 只读 | 按任务 ID 查询状态与最终结果 |
| `zbroker_wait_task` | 只读、阻塞 | 等待任务完成或超时 |
| `zbroker_terminate_task` | 写 / 有破坏性 | 按任务 ID 终止单进程或进程树 |
| `zbroker_suspend_task` | 写 | 按任务 ID 挂起任务或进程树 |
| `zbroker_resume_task` | 写 | 按任务 ID 恢复任务或进程树 |
| `zbroker_kill_process` | 写 / 有破坏性 | 按 PID 结束单个进程 |

### `zbroker_run` 参数

```json
{
  "command_line": "cmd.exe /d /c whoami /groups",
  "privilege": "standard",
  "working_directory": "C:\\work",
  "capture": true,
  "window_mode": "hidden",
  "console_mode": "none"
}
```

- `command_line` 必填；是完整 Windows 命令行。ZBroker 不隐式添加 shell。
- `privilege` 必填：`admin`、`standard`、`guest` 或 `trustedinstaller`。
  MCP 工具没有默认 `admin`，模型必须显式选择。
- `capture=true` 时要求 `AllowCapture=1`，经 `cmd.exe /d /s /c` 执行，
  stdout/stderr 各最多返回 8000 字符。
- `window_mode=auto` 受 `AllowWindow=1` 约束。
- `console_mode=create|attach|create_attach` 受 `AllowConsole=1` 约束，
  与 `capture`、`window_mode=auto` 互斥。
- 调用可能阻塞最多 120 秒；超时返回 `STILL_RUNNING` 和 `task_id`，之后用
  `zbroker_task_status`、`zbroker_wait_task` 或终止工具继续管理。

### `zbroker_system_operation` 参数

```json
{
  "operation": "process.list",
  "privilege": "standard",
  "parameters": {"nameContains": "cmd", "limit": 20}
}
```

`operation` 与 `privilege` 必填，`parameters` 是对应 schema 的对象。当前固定
操作：`environment.get`、`process.list`、`process.get`、`service.query`、
`filesystem.stat`（只读）与 `filesystem.create_directory`（变更）。参数由 MCP
进程序列化后走 Broker 管道与 STDIN helper，不经过 shell。变更型操作遵守
`ConfirmRun` 并写 `Operation` 审计；暂停期间只读操作在基础响应开启时可用，
变更操作返回 `SERVICE_PAUSED`。

## 协议兼容

`ZBroker.exe mcp --stdio` 是 dual-era（双代兼容）服务端：

- **modern `2026-07-28`**：支持 `server/discover`、`tools/list`、`tools/call`；
  每个请求必须带 `_meta.io.modelcontextprotocol/protocolVersion` 和
  `_meta.io.modelcontextprotocol/clientCapabilities`；支持结果 `resultType`、
  `ttlMs`、`cacheScope` 和 `_meta.io.modelcontextprotocol/serverInfo`。
- **legacy `2025-11-25` 及更早常用版本**：支持 `initialize`、
  `notifications/initialized`、`ping`、`tools/list`、`tools/call`；
  按 legacy 格式返回结果，不带 modern 的 `resultType`。

stdio 规则：

- 一行一个 JSON-RPC 消息，不允许在消息中嵌入未转义换行。
- stdout 只能写合法 MCP 消息，任何调试文字都必须写 stderr。
- 客户端关闭 stdin 后，MCP Server 应及时退出。
- 当前 MCP Server 单进程单线程处理请求；`tools/call` 的 `zbroker_wait_task`
  是阻塞工具调用，宿主应给它足够超时。

## 安全建议

- 不要把 ZBroker MCP 同时配置给不可信的 Agent 或共享给未知用户。
- 新安装默认 `ConfirmRun=true`、`ConfirmTrustedInstaller=true`、
  `ConfirmKill=true`，并保留调用者黑白名单；MCP 进程也会走这些策略。
- 优先使用 `guest` 或 `standard`；`admin` 只用于确有必要且用户明确确认的操作。
- 不要把密码、访问令牌、私钥放在 `command_line`、`working_directory` 或工具
  描述中。需要 stdin 秘密输入的长期会话不在本版本 MCP 工具中暴露。
- 工具返回的 stdout/stderr、任务字段和审计字段可能包含应用输出；宿主与模型
  应按敏感数据同样处理。
- 本版本没有公开 HTTP 端口，因此不会暴露 DNS rebinding（DNS 重绑定）问题；
  如果后续增加 Streamable HTTP，必须同时实现 Origin/Host 校验与鉴权。

## 当前版本边界与后续

当前 2.8.0 聚焦工具调用与系统感知，尚未实现：

- MCP resources / prompts；
- `progressToken` 对应的 `notifications/progress` 实时进度通知；
- modern `subscriptions/listen` 的任务/审计事件订阅流；
- Streamable HTTP（带 Origin/Host 校验的 HTTP 传输）；
- 交互式 `run_interactive` 工具（当前需要 Agent 使用任务工具管理非交互任务）。

下一步优先级最高的项目级能力是**事件订阅 API**：让宿主订阅任务生命周期、审计
事件和终端输出，从而减少轮询，并为长时间 Agent 工作流提供实时状态。

## 手工验证

在 PowerShell 中不通过宿主，直接观察协议握手：

```powershell
@'
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-11-25","capabilities":{},"clientInfo":{"name":"manual","version":"1"}}}
{"jsonrpc":"2.0","id":2,"method":"tools/list","params":{}}
'@ | .\dist\ZBroker.exe mcp --stdio
```

使用官方 Inspector CLI：

```powershell
npx -y @modelcontextprotocol/inspector --cli --method tools/list -- `
  "C:\Tools\ZBroker\ZBroker.exe" mcp --stdio
```

注意 `--` 后的全部内容都是 MCP Server 的命令和参数；`--method tools/list` 属于
Inspector 自己的选项。
