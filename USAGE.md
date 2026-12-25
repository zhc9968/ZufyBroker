# ZBroker 使用说明

## 文件

发布包只需要一个文件：

```text
ZBroker.exe
```

无参数运行进入管理员托盘服务；带子命令运行则作为命令行客户端。不要复制并
改名客户端：服务端只接受与自身镜像路径完全一致的进程。

## 首次启动

```powershell
.\ZBroker.exe ensure
```

- 服务已运行：直接执行认证 `Ping` 并返回状态。
- 服务未运行：以 `runas` 重新启动同一个 EXE，请求一次 UAC。
- 用户取消 UAC 或 30 秒内未就绪：返回 `ok:false` 和退出码 1。

成功示例：

```json
{"ok":true,"code":"OK","message":"管理员服务运行中 · PID 1234 · 已运行 35 秒","pid":1234}
```

也可以直接双击 `ZBroker.exe`。服务启动后会脱离控制台并显示托盘窗口；短时间
保留控制台应用入口是为了让同一 EXE 的脚本调用、管道和退出码可靠。

## 命令

### `ping` / `status`

```powershell
.\ZBroker.exe ping
.\ZBroker.exe status
```

验证管道、protocol 2、客户端同路径认证和共享令牌。`pid` 字段是管理员服务
进程 ID，不是调用方 PID。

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

### `run`

推荐把完整命令放在 `--` 后的单个参数中，ZBroker 会原样交给
`CreateProcessW`：

```powershell
.\ZBroker.exe run -- 'cmd.exe /d /c whoami /all > "%TEMP%\zbroker-whoami.txt"'
.\ZBroker.exe run -- '"C:\Program Files\App\app.exe" /admin-task'
```

也可以传多个参数，客户端会按 Windows 命令行规则加引号并用空格连接：

```powershell
.\ZBroker.exe run cmd.exe /d /c echo hello
```

行为：

- 子进程使用 Broker 的管理员令牌，不隐式增加 shell 层。
- 工作目录取客户端提交请求时的当前目录；环境变量继承管理员服务启动时的环境。
- 不捕获 stdout/stderr，需要输出时在命令内重定向。
- 子进程 `CREATE_NO_WINDOW` 启动，不继承客户端标准句柄。
- 最多等待 120 秒，但服务停止事件会提前打断等待。
- 正常退出 0：`ok:true`、`code:"OK"`，带子进程 `pid` 与 `exitCode:0`。
- 非零退出：`ok:false`、`code:"PROCESS_EXIT_NONZERO"`，退出码 1，带
  `pid` 与真实 `exitCode`。
- 120 秒内未退出：`ok:true`、`code:"STILL_RUNNING"`，带 `pid`，子进程继续
  运行。

超时示例：

```json
{"ok":true,"code":"STILL_RUNNING","message":"子进程已启动，120 秒内未退出","pid":4321}
```

### `help` / `version`

```powershell
.\ZBroker.exe help
.\ZBroker.exe version
```

### 旧调用形式

下列形式仍可解析，等价于直接写子命令：

```powershell
.\ZBroker.exe --client ping
.\ZBroker.exe --client=ensure
```

## 管理界面与托盘

界面显示服务 PID、审计事件统计以及最近请求：

- 时间
- 客户端 PID 与镜像名（悬停显示完整路径）
- 命令
- 目标（完整命令或被结束进程路径）
- 结果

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
{"seq":7,"time":"2026-12-25 21:00:00.123","pid":5678,"image":"C:\\Apps\\ZBroker\\ZBroker.exe","command":"RunProcess","target":"cmd.exe /d /c whoami","outcome":"ok","result":"退出码 0"}
```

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
- `CREATE_PROCESS_FAILED`、`WAIT_FAILED`、`SERVICE_STOPPING`

## 故障排查

### 管理员服务未运行

先运行 `ZBroker.exe ensure`。若已有旧版 0.1.x 托盘服务，请先从旧托盘退出；
2.0.0 使用独立管道与 protocol 2，并会轮换 HKCU 中的共享令牌。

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
