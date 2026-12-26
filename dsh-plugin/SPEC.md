# ZBroker × DSH 插件开发规格

面向给 DSH Desktop Next 编写 ZBroker 插件的实现者。

## 0. 结论与交付物

**首选路线不是重写工具，而是配置型 MCP bundle。** ZBroker 已经自带 `ZBroker.exe mcp --stdio`，当前暴露 12 个 `zbroker_*` 工具（见 [MCP.md](../MCP.md)）。只需把 `@deepseek-ai/dsh-mcp-client` 这一行插入 profile，工具就会以 `mcp__zbroker__<rawName>` 的形式成为 Agent 工具。

本目录已包含：

- [SPEC.md](C:/project/ZBroker/dsh-plugin/SPEC.md)：本规格。
- [README.md](C:/project/ZBroker/dsh-plugin/README.md)：交付说明与验收清单。
- [zbroker-mcp/](C:/project/ZBroker/dsh-plugin/zbroker-mcp)：可直接安装的配置型 MCP bundle。
  - [package.json](C:/project/ZBroker/dsh-plugin/zbroker-mcp/package.json)
  - [cordis.patch.yml](C:/project/ZBroker/dsh-plugin/zbroker-mcp/cordis.patch.yml)
  - [locale/en.json](C:/project/ZBroker/dsh-plugin/zbroker-mcp/locale/en.json)
  - [locale/zh.json](C:/project/ZBroker/dsh-plugin/zbroker-mcp/locale/zh.json)
  - [icon.svg](C:/project/ZBroker/dsh-plugin/zbroker-mcp/icon.svg)

当前环境：

- DSH Desktop Next `2.0.22-next`，核心包 `@deepseek-ai/dsh` `0.2.2-rc.1`。
- Profile：`desktop`，目录 `C:\Users\25342\.dsh\profiles\desktop`。
- Web GUI：`http://127.0.0.1:52667`。
- ZBroker 可执行文件：[dist/ZBroker.exe](C:/project/ZBroker/dist/ZBroker.exe)。
- `dsh` CLI 不在本环境 PATH 上；用检查器和读取 profile 文件代替 `dsh --dump-config`。
- 历史安装验证时 `host / Tool / listTools` 从无到有出现 9 个 `mcp__zbroker__*`；2.8.0 起目录扩展到 12 个，见 [VERIFICATION.md](VERIFICATION.md)。

## 1. 插件作用位置与类型

DSH 的插件统一是 **bundle**：一个声明了 `dsh.bundle.patch` 的 npm 包，patch 再插入一条或多条插件 row。分四类：

| 类型 | 形态 | 入口 | 适合 |
|---|---|---|---|
| 配置型 MCP bundle | 只有 `package.json` + `cordis.patch.yml` | patch 插入 `@deepseek-ai/dsh-mcp-client` | **ZBroker 的首选** |
| Host 插件 | `package.json` + `index.js`，patch 插入自己的包名 | `export function apply(ctx, config)` 或 Service class | 原生工具、事件监听、提供 Service |
| Web UI 插件 | Host + `client.js`，`dsh.client` 段 | `window.__ModuleLoader__.load({ id, factory })` | 页面、面板、装饰 |
| Host + Client 混合 | 上面两者并存 | 同上 | UI 操作同时暴露给 Agent |

ZBroker 第一版采用 **MCP 连接型 bundle**：Host 侧、MCP 连接、Agent 工具入口，不含 Web UI。工具名形如 `mcp__zbroker__zbroker_run`。

如果后续要写原生 Host 插件：`index.js` 必须二选一导出

- `export function apply(ctx, config) {}`（可带 `export const inject`、`export const Config`），或
- 一个 Service class 作为 default export。

不要混用。资源在 `apply` 内用 `ctx.effect` 或 `ctx.on` 注册，并返回清理函数。

## 2. 目录与 manifest

### 2.1 已交付的配置型 MCP bundle

目录：`C:\project\ZBroker\dsh-plugin\zbroker-mcp\`。

`package.json`：

```json
{
  "name": "@local/zbroker-mcp",
  "version": "1.0.0",
  "private": true,
  "type": "module",
  "exports": {
    "./locale/*.json": "./locale/*.json",
    "./icon": "./icon.svg"
  },
  "files": ["cordis.patch.yml", "locale/*.json", "icon.svg"],
  "dsh": { "bundle": { "patch": "./cordis.patch.yml" } }
}
```

`cordis.patch.yml`：

```yaml
- insert:
    - id: zbroker-mcp
      name: '@deepseek-ai/dsh-mcp-client'
      config:
        serverName: zbroker
        transport: stdio
        command: 'C:\project\ZBroker\dist\ZBroker.exe'
        args: ['mcp', '--stdio']
        cwd: 'C:\project\ZBroker'
        failOnStartupError: true
        toolCallTimeoutMs: 620000
```

配置要点：

- `serverName` 必须是 `[A-Za-z0-9_-]{1,32}`，同一 scope 内唯一；决定工具前缀。
- `transport: stdio` 用 `command`/`args`/`env`/`cwd`。MCP client 会先启动临时 probe 进程协商，再起服务进程。
- `toolCallTimeoutMs` 默认 `60000`，不够。`zbroker_run` 可阻塞 120 秒；`zbroker_wait_task` 的 `timeout_ms` 最大 600000，因此设为 `620000`。若模型传 `timeout_ms: 0`（等到完成），仍可能超过任何有限客户端超时；优先使用有界等待。
- `failOnStartupError: true` 让初次握手或工具同步失败时拒绝激活；只有确实想“连不上也照常启动”才设 false。
- stdio 会剔除名字匹配 `KEY|PASSWORD|SECRET|TOKEN` 的环境变量和 `DSH_*`；ZBroker 不需要 `env`。需要凭据时显式写在 `env` 或用 `!!js` 引用已有凭据，不要把密钥写进 `command_line`、工具描述或聊天文本。
- ZBroker 的 MCP 进程是普通权限，只走已认证命名管道调用当前实例 Broker，不会提权；插件不得绕过它的 `ConfirmRun`、`ConfirmKill`、`ConfirmTrustedInstaller` 策略、调用者黑白名单和审计。

显示资源：

- `locale/en.json` 和 `locale/zh.json` 提供 `meta.title`、`meta.description`。用户语言以外至少覆盖中英文。
- `icon.svg` 是原创图标，≤ 256 KiB，随包分发。安装后要核对列表里的标题、描述和渲染出的图标，不能只确认文件名。
- 本地目录安装链接的是 checkout，`files` 不筛选链接目录；但将来打包发布时必须把 patch、locale、icon 和所有运行时文件列入 `files`，并核对真实打包清单。

### 2.2 原生 Host 插件最小结构（仅在需要原生工具时）

```text
zbroker-tools/
  package.json
  cordis.patch.yml
  index.js
  locale/en.json
  locale/zh.json
  icon.svg
```

```json
{
  "name": "@local/zbroker-tools",
  "version": "1.0.0",
  "private": true,
  "type": "module",
  "exports": {
    ".": "./index.js",
    "./locale/*.json": "./locale/*.json",
    "./icon": "./icon.svg"
  },
  "files": ["index.js", "cordis.patch.yml", "locale/*.json", "icon.svg"],
  "dsh": { "bundle": { "patch": "./cordis.patch.yml" } }
}
```

```yaml
- insert:
    - id: zbroker-tools
      name: '@local/zbroker-tools'
```

`index.js` 见第 3 节。建议先只注册一个 `zbroker_status`，跑通链路后再扩展到全部 12 个。

## 3. 工具注册 API、参数 schema、返回结构、权限声明

### 3.1 注册 API

```js
export const inject = ['tools']

export function apply(ctx) {
  ctx.effect(() => ctx.tools.register({
    name: 'zbroker_status',
    description: 'Check the local ZBroker service, protocol, and authentication status.',
    parameters: {
      type: 'object',
      properties: {},
      additionalProperties: false
    },
    output: {
      schema: {
        type: 'object',
        properties: { running: { type: 'boolean' } },
        required: ['running']
      },
      render: (_args, value) => [
        { type: 'text', text: JSON.stringify(value) }
      ]
    },
    async execute(_args, exec) {
      // 这里执行真正的 ZBroker 调用；使用 exec.signal 响应取消
      return { running: true }
    }
  }))
}
```

确切契约来自当前安装版的 `Service.listService("tools")`：

- `register(definition: ToolDefinition, options?: { when?: (context) => boolean | Promise<boolean> }): () => void`
- scope 由调用上下文决定，默认全局；同一层重名和保留名 `run_code` 会失败。
- scoped 注册遮蔽全局；隐藏工具用 `ctx.tools.restrict()`，单调拒绝用 `ctx.tools.guard()`。
- `ToolDefinition`：
  - `name`、`description`、`parameters`（JSON Schema；模型只看这三个）
  - `output: { schema, render(args, value): ContentBlock[], presentationMeta? }`，必填
  - `execute(args, exec): Promise<unknown>`，返回 `output.schema` 声明的 JSON 值
  - 可选：`deferLoading`、`timeoutMs`、`isConcurrencySafe`、`presentCall`、`presentResult`、`projectContent`、`finalizeContent`
- `execute` 抛 Error 会变成普通工具错误结果（模型看到 `Error: <message>`），不会结束整轮。成功时返回 canonical JSON 值，`render` 转成模型可见的 `ContentBlock[]`。
- `timeoutMs` 只是声明，注册表不强制截止时间；真正执行超时策略需要 `@deepseek-ai/dsh-tool-call-timeout-policy`。
- `presentCall`/`presentResult` 是 Host-local 消费者用的；内置 Web Client 不消费它们，客户端通过 `tool.call.toolview` 选择渲染器。

也可以引入 `@deepseek-ai/dsh-tools` 的 `defineTool` 帮助器，用 DSL 写 `parameters: { path: { type: 'string', required: true } }`。但对无依赖的纯 JS bundle，直接用上面的原始 JSON Schema 最稳。

### 3.2 权限声明

`ToolDefinition` 没有 `permissions`/`danger` 字段，manifest 里也没有插件权限声明。不要凭空添加一个并指望它生效。DSH 侧实际的三层是：

1. `ctx.tools.restrict({ allow, deny })`：对某个 Agent 隐藏工具；
2. `ctx.tools.guard((exec) => string | undefined)`：同步、单调拒绝；返回原因即拒绝；
3. `tools/pre-execute` / approval：可返回 allow/deny/**ask**；需要等待用户的决策用这个，而不是 async guard。

ZBroker 的 `privilege` 是业务参数，不是 DSH 权限声明：schema 里应是 required + enum（`admin`/`standard`/`guest`/`trustedinstaller`），绝不能默认 `admin`，插件也不得自动补默认值。即使 DSH 允许调用，ZBroker 服务端仍走 `ConfirmRun`、`ConfirmKill`、`ConfirmTrustedInstaller`、调用者黑白名单和审计；两层独立，不能互相替代。按 ZBroker 规则 5，`run`/`kill` 提交前必须取得用户明确确认。

MCP 工具自带的 `annotations`（`readOnlyHint`、`destructiveHint` 等）是服务端描述信息，不能当作 DSH 的授权声明；授权仍由上述 DSH 管道和 ZBroker 自身策略决定。

## 4. 构建、加载、热重载、检查器、测试

### 4.1 构建

- 配置型 MCP bundle 与纯 JS bundle：无需构建。
- JS 语法与 JSON 检查：

```powershell
node --check C:\project\ZBroker\dsh-plugin\zbroker-mcp\index.js
node -e "JSON.parse(require('fs').readFileSync('C:\\project\\ZBroker\\dsh-plugin\\zbroker-mcp\\package.json','utf8'))"
node -e "for (const f of ['en','zh']) JSON.parse(require('fs').readFileSync('C:\\project\\ZBroker\\dsh-plugin\\zbroker-mcp\\locale\\'+f+'.json','utf8'))"
```

- TypeScript 自行编译成原生 ESM；Client 编译产物必须是 `window.__ModuleLoader__.load({ id, factory })` 形式。
- `dsh` CLI 不在本环境 PATH 上，`dsh --profile ... --dump-config` 用不了；用检查器 + 读 profile 文件代替。
- 模板必须先复制到工作区再检查或安装，不要在 DSH 安装目录里原地操作。

### 4.2 加载与安装

由 DSH 侧 Agent 通过 `plugin_manager` 执行：

- `action: "install_bundle"`，`target: "C:\\project\\ZBroker\\dsh-plugin\\zbroker-mcp"`。
- 当前文件策略是 `danger-full-access`；每个 `plugin_manager` action 都需要这个级别。
- 不要手写 profile 的 `C:\Users\25342\.dsh\profiles\desktop\package.json` 或 `cordis.patch.yml`；不要在 `$DSH_HOME` 下建包；不要在 profile 目录跑 pnpm；`install_bundle` 负责这些。
- 安装后看返回的 `application` 和 `warnings` 判断是否生效，不看日志或进程列表。新 row 用免审批的 `cordis_inspect_query` 确认：`Config.listConfigs` 按 name 或 entry，或 `Tool.listTools`。不要只看 `list_plugins`。
- `list_plugins` 的 `failed` 需要诊断，`overridden` 表示更高优先级层赢了，`restart-required` 表示没生效。

### 4.3 热重载

- 新安装 bundle 可走 HMR 激活。
- 替换已安装包需要重启才加载新的 JS 模块代。
- MCP 配置项支持就地重连 server，工具名保持不变。
- 本环境没有 `pnpm run dev:web` watcher 在跑；改 Client 文件不要承诺自动刷新，装好/改好后刷新 `http://127.0.0.1:52667` 再验证。
- 改 Host JS 后最稳是重启 DSH。

### 4.4 检查器

先 `cordis_inspect_list`，再 `cordis_inspect_query`。当前可用：

- Host：`Service.listService`（不带 service 是目录，带 `tools` 是精确契约）、`Event.listEvents`、`Config.listConfigs`、`Tool.listTools`
- Client：`Service.listService`、`Event.listEvents`、`Builtin.listBuiltins`、`Slots.listSubTree`、`Theme.listTokens`

查询已安装 MCP client 的完整 Config schema：

```json
{"entry": "include:zbroker-mcp"}
```

或按包名：

```json
{"name": "@deepseek-ai/dsh-mcp-client"}
```

连接后的 ground truth 是 `host / Tool / listTools`，确认出现 `mcp__zbroker__zbroker_status` 等名字。

### 4.5 测试命令

先确保 Broker 在运行（是否需要 UAC 由用户侧处理）：

```powershell
cd C:\project\ZBroker
.\dist\ZBroker.exe ensure
.\dist\ZBroker.exe ping
```

不经过 Host 直接验 MCP 协议：

```powershell
@'
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-11-25","capabilities":{},"clientInfo":{"name":"manual","version":"1"}}}
{"jsonrpc":"2.0","id":2,"method":"tools/list","params":{}}
'@ | .\dist\ZBroker.exe mcp --stdio
```

官方 Inspector：

```powershell
npx -y @modelcontextprotocol/inspector --cli --method tools/list -- `
  "C:\project\ZBroker\dist\ZBroker.exe" mcp --stdio
```

DSH 侧验证顺序：

1. 安装 bundle，确认 `application` 生效。
2. `cordis_inspect_query` 的 `host / Tool / listTools` 出现 12 个 `mcp__zbroker__*`。
3. 先调用只读工具：`mcp__zbroker__zbroker_status`、`mcp__zbroker__zbroker_list_tasks`。
4. `zbroker_run`、`zbroker_terminate_task`、`zbroker_kill_process` 属于高风险操作，按 ZBroker 规则 5 必须先取得用户明确确认，再测试。

ZBroker 自身的回归门禁（不动 C++ 就不必跑）：`tools\run_tests.ps1` 以 `/W4 /WX` 编译并测试；`build.ps1 -NoKill` 不得结束正在运行的服务；默认产物只有 `dist/ZBroker.exe`。

## 5. 最小示例与可改/不可改路径

### 5.1 最小可运行示例

就是第 2.1 节的 5 个文件：`package.json` + `cordis.patch.yml` + `locale/en.json` + `locale/zh.json` + `icon.svg`。没有 `index.js`、没有 `client.js`、没有依赖。行插入 `@deepseek-ai/dsh-mcp-client`，`serverName: zbroker`，stdio 指向 [ZBroker.exe](C:/project/ZBroker/dist/ZBroker.exe)。

官方模板（复制到工作区后改，不要原地检查或安装）：

- [mcp-bundle.md](<C:/Program Files/DSH NEXT/resources/app.asar.unpacked/node_modules/@deepseek-ai/dsh-agent-preset/skills/cordis-plugin-development/references/mcp-bundle.md>)
- [templates/mcp/package.json](<C:/Program Files/DSH NEXT/resources/app.asar.unpacked/node_modules/@deepseek-ai/dsh-agent-preset/skills/cordis-plugin-development/templates/mcp/package.json>)
- [templates/mcp/cordis.patch.yml](<C:/Program Files/DSH NEXT/resources/app.asar.unpacked/node_modules/@deepseek-ai/dsh-agent-preset/skills/cordis-plugin-development/templates/mcp/cordis.patch.yml>)

### 5.2 可修改路径

- 整个 `C:\project`；当前会话为 `danger-full-access`。
- 建议交付目录：`C:\project\ZBroker\dsh-plugin\`。
- 测试临时脚本可放 `C:\project\ZBroker\work\...`；注意 `work/` 被 `.gitignore` 忽略，不要把交付物放那里。

### 5.3 不可修改或不要修改

- `C:\Program Files\DSH NEXT\...`，包括 `app.asar` 和安装目录下的任何文件。
- `C:\Users\25342\.dsh\...`，包括 `$DSH_HOME`、profile 的 `package.json` 和 `cordis.patch.yml`。
- 其他项目目录。
- 不要替换应用根、不要在 `document.body` 追加第二个应用、不要用 iframe 承载插件页。
- 不要把插件源码放进 ZBroker 的 `dist/`、`x64/`、`work/`。
- ZBroker 仓库内继续遵守 [AGENTS.md](C:/project/ZBroker/AGENTS.md)：`.h/.cpp` 使用 UTF-8 BOM；`.ps1` 和 `.md` 使用纯 ASCII/UTF-8 无 BOM；PowerShell 脚本保持 Windows PowerShell 5.1 可解析；`tools/run_tests.ps1` 门禁不得绕过。

## 6. 如何让里面的 AI 真正调用到插件

- **MCP 路线**：bundle 安装、`ZBroker.exe` 可启动、初次 `tools/list` 成功后，`dsh-mcp-client` 会把每个 MCP 工具注册到 `ctx.tools`，名字为 `mcp__zbroker__<rawName>`。注册即进入模型的工具列表，注册表会自动把 schema 送入系统提示装配，不需要手写 prompt section，也不需要额外注入消息。
- 模型看到的每个工具只有名字、描述和 input schema。ZBroker MCP Server 的 `description` 和参数描述质量很重要；`zbroker_run` 的描述必须明确“必须显式 privilege，不隐式加 shell，不默认 admin”。
- **原生 Host 路线**：同样，`ctx.tools.register()` 后自动可见；注册是 scope 感知的，默认全局。只有用 `ctx.tools.restrict()` 或 Agent preset 才能从某个 Agent 隐藏。
- 验证“AI 真的能调用”的唯一标准是 `host / Tool / listTools` 返回该工具，然后发起一次真实调用看结果；安装成功或 row 出现都不算。
- 12 个工具：`zbroker_status`、`zbroker_capabilities`、`zbroker_environment`、`zbroker_system_operation`、`zbroker_run`、`zbroker_list_tasks`、`zbroker_task_status`、`zbroker_wait_task`、`zbroker_terminate_task`、`zbroker_suspend_task`、`zbroker_resume_task`、`zbroker_kill_process`。
- 如果 MCP 工具没出现，按顺序查：`application` / `warnings` → `Config.listConfigs` 的 row 是否 active → `failOnStartupError` 是否导致激活失败 → `serverName` 是否冲突 → `ZBroker.exe mcp --stdio` 单独能否 `tools/list` → 当前 Agent 是否被 `restrict`。
- 历史安装前 `Tool.listTools` 没有任何 `mcp__*`；当时的 2.7.x bundle 出现 9 个 `mcp__zbroker__*`，2.8.0 扩展到 12 个（见 [VERIFICATION.md](VERIFICATION.md)）。
- 验收提示词示例：“调用 zbroker 的状态工具检查服务，再列出当前任务，只做只读操作，不要运行任何命令。”观察它是否选 `mcp__zbroker__zbroker_status` / `mcp__zbroker__zbroker_list_tasks`。
- 当前会话审批提示是关闭的；如果某个工具调用因审批策略被自动拒绝，由用户调整策略或显式确认；不要靠把 `privilege` 改成 `admin` 或绕过 Broker 确认来“让它跑通”。
- 如果确实要加偏置提示，只能在 Host 插件里用 `ctx.systemPrompt.section()` 增加文字；不要监听 `system-prompt/assemble` 偷改工具集合。ZBroker 走 MCP 时不需要这一步。

## 7. 交接与下一步

1. 使用 `C:\project\ZBroker\dsh-plugin\zbroker-mcp` 作为 `install_bundle` 的 target。
2. 安装前先 `ZBroker.exe ensure` 和 `ping`。
3. 安装后确认 12 个 `mcp__zbroker__*` 工具，只读调用通过后再考虑高风险调用。
4. 如需原生 UI、工具卡片、流式结果或自定义 guard，再按需要增加 Host/Client 插件；不要在 MCP 路线跑通前先写重复的 12 个原生工具。

## 8. 官方参考

- [host-plugin.md](<C:/Program Files/DSH NEXT/resources/app.asar.unpacked/node_modules/@deepseek-ai/dsh-agent-preset/skills/cordis-plugin-development/references/host-plugin.md>)
- [ui-plugin.md](<C:/Program Files/DSH NEXT/resources/app.asar.unpacked/node_modules/@deepseek-ai/dsh-agent-preset/skills/cordis-plugin-development/references/ui-plugin.md>)
- [mcp-bundle.md](<C:/Program Files/DSH NEXT/resources/app.asar.unpacked/node_modules/@deepseek-ai/dsh-agent-preset/skills/cordis-plugin-development/references/mcp-bundle.md>)
- [practices.md](<C:/Program Files/DSH NEXT/resources/app.asar.unpacked/node_modules/@deepseek-ai/dsh-agent-preset/skills/cordis-plugin-development/references/practices.md>)
- [@deepseek-ai/dsh-tools README](<C:/Program Files/DSH NEXT/resources/app.asar/node_modules/@deepseek-ai/dsh-tools/README.md>)
- [@deepseek-ai/dsh-mcp-client README](<C:/Program Files/DSH NEXT/resources/app.asar/node_modules/@deepseek-ai/dsh-mcp-client/README.md>)
