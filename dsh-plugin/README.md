# ZBroker × DSH 插件交付包

本目录是给 DSH Desktop Next 的 ZBroker 插件交付物。

## 目录

- `SPEC.md`：完整插件开发规格。包含插件类型、manifest、工具注册 API、权限边界、安装与热重载、检查器、测试命令、可修改路径，以及 Agent 真正调用到工具的条件。
- `VERIFICATION.md`：2026-12-26 安装与只读验证记录。
- `zbroker-mcp/`：可直接安装的配置型 MCP bundle。它不包含原生工具代码，只把 `@deepseek-ai/dsh-mcp-client` 插入 profile，并指向 `ZBroker.exe mcp --stdio`。

## 推荐交付路径

1. 先使用 `zbroker-mcp/`，不要先写原生 Host 工具。ZBroker 已经自带 MCP Server 和 9 个 `zbroker_*` 工具。
2. 确认 ZBroker 服务已启动：`ZBroker.exe ensure`，再 `ZBroker.exe ping`。
3. 由 DSH 侧 Agent 通过 `plugin_manager` 的 `install_bundle` 安装绝对路径 `C:\project\ZBroker\dsh-plugin\zbroker-mcp`。不要手写 profile 的 `package.json` 或 `cordis.patch.yml`。
4. 安装后检查 `host / Tool / listTools` 是否出现 9 个 `mcp__zbroker__*` 工具。
5. 先只调用只读工具：`zbroker_status`、`zbroker_list_tasks`、`zbroker_task_status`。`zbroker_run`、`zbroker_terminate_task`、`zbroker_kill_process` 属于高风险操作，提交前必须取得用户明确确认。

## 当前环境事实

- DSH Desktop Next：`2.0.22-next`
- 核心包：`@deepseek-ai/dsh` `0.2.2-rc.1`
- Profile：`desktop`，目录 `C:\Users\25342\.dsh\profiles\desktop`
- Web GUI：`http://127.0.0.1:52667`
- ZBroker 可执行文件：`C:\project\ZBroker\dist\ZBroker.exe`
- 2026-12-26 已安装验证：`Tool.listTools` 已出现 9 个 `mcp__zbroker__*` 工具（安装前没有）；详见 [VERIFICATION.md](C:/project/ZBroker/dsh-plugin/VERIFICATION.md)

## 已核对的 ZBroker MCP 事实

- `mcp --stdio` 以普通权限运行，只通过已认证命名管道调用当前实例 Broker；MCP 进程内不提权，也不绕过策略、确认和审计。
- 支持 modern `2026-07-28` 与 legacy `2025-11-25`；DSH 的 MCP SDK 会优先选择 modern，不可用时回退 legacy。
- `zbroker_run` 可能阻塞最多 120 秒；`zbroker_wait_task` 的 `timeout_ms` 最大 600000，`0` 表示等到完成。
- 因此 bundle 把 DSH 的 `toolCallTimeoutMs` 设为 `620000`，而不是默认的 `60000`。
