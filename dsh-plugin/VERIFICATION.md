# ZBroker × DSH 插件安装与只读验证

日期：2026-12-26（Asia/Shanghai）

## 安装结果

- 目标：`C:\project\ZBroker\dsh-plugin\zbroker-mcp`
- 包：`@local/zbroker-mcp` `1.0.0`
- 操作：`plugin_manager` → `install_bundle`
- `application`：`applied`
- `enabled`：`true`
- `changed`：`true`
- `warnings`：`[]`
- 包安装退出码：`0`
- 日志：`C:\Users\25342\.dsh\profiles\desktop\.plugin-manager\logs\operation-2ei4tV\pnpm.log`
- 说明：pnpm 输出里有一行通用的 `[WARN] Issues with peer dependencies found. Run "pnpm peers check" to list them.`；本 bundle 没有依赖，返回的顶层 `warnings` 为空，未阻塞安装。

## Config row

`host / Config / listConfigs`（entry `include:zbroker-mcp`）：

- `id`: `include:zbroker-mcp`
- `patchId`: `zbroker-mcp`
- `name`: `@deepseek-ai/dsh-mcp-client`
- `status`: `schema`（带 Config schema 的已激活行，不是 `inactive` / `absent`）

按包名查询 `@deepseek-ai/dsh-mcp-client` 也返回同一条 entry。

## 工具注册结果

`host / Tool / listTools` 中出现 9 个 `mcp__zbroker__*` 工具：

1. `mcp__zbroker__zbroker_status`
2. `mcp__zbroker__zbroker_run`
3. `mcp__zbroker__zbroker_list_tasks`
4. `mcp__zbroker__zbroker_task_status`
5. `mcp__zbroker__zbroker_wait_task`
6. `mcp__zbroker__zbroker_terminate_task`
7. `mcp__zbroker__zbroker_suspend_task`
8. `mcp__zbroker__zbroker_resume_task`
9. `mcp__zbroker__zbroker_kill_process`

此外还有 DSH 共享的 MCP resource 工具（`list_mcp_resources`、`list_mcp_resource_templates`、`read_mcp_resource`），不计入上述 9 个 ZBroker 工具。

## 只读调用

第一次调用时 ZBroker 管理员服务未运行，两个只读工具都返回：

```json
{"ok":false,"code":"MCP_CLIENT_ERROR","message":"管理员服务未运行"}
```

这是 [MCP.md](C:/project/ZBroker/MCP.md) 描述的预期行为：服务未运行时返回工具错误，而不是在 MCP 进程内偷偷请求 UAC。

随后执行 `C:\project\ZBroker\dist\ZBroker.exe ensure` 启动服务（UAC 已确认），返回：

```json
{"ok":true,"code":"OK","message":"管理员服务运行中 · PID 8004 · 已运行 0 秒","pid":8004}
```

再次调用两个只读工具：

```json
{"ok":true,"code":"OK","message":"管理员服务运行中 · PID 8004 · 已运行 1 秒","pid":8004}
```

```json
{"ok":true,"code":"OK","message":"active=0 completed=0","data":[]}
```

对应调用：`mcp__zbroker__zbroker_status`、`mcp__zbroker__zbroker_list_tasks`。

## 未执行

未调用 `zbroker_run`、`zbroker_kill_process`、`zbroker_terminate_task`、`zbroker_suspend_task`、`zbroker_resume_task` 等高风险工具。

## 当前服务状态

ZBroker 管理员服务保持运行（PID 8004，可能显示托盘窗口）。需要停止时由用户侧操作。
