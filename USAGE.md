# ZBroker 使用说明

ZBroker 是一个独立运行在 Windows 管理员权限下的本机命令处理服务。
普通权限程序通过 `ZBrokerClient.exe` 提交固定的白名单请求，不需要每次操作都弹
UAC。服务首次启动后常驻托盘，并提供可视请求表格和持久审计日志。

## 文件位置

构建后的程序位于：

```text
x64\Release\ZBroker.exe
x64\Release\ZBrokerClient.exe
```

两个程序必须放在同一目录。`ZBrokerClient.exe` 会从同目录启动
`ZBroker.exe`，服务端也只接受来自该目录可信客户端的请求。

## 快速开始

在当前 PowerShell 中进入 Release 目录：

```powershell
cd C:\project\ZBroker\x64\Release
```

首次启动管理员服务：

```powershell
.\ZBrokerClient.exe ensure
```

Windows 会弹出一次 UAC。授权后服务进入托盘，后续命令不再重复提权。

检查服务状态：

```powershell
.\ZBrokerClient.exe ping
```

成功时输出单行 JSON：

```json
{"ok":true,"message":"管理员服务运行中 · PID 1234 · 已运行 35 秒"}
```

## 命令

### `ensure`

确保管理员服务正在运行。

```powershell
.\ZBrokerClient.exe ensure
```

- 服务未运行：请求一次 UAC 并启动服务。
- 服务已运行：直接返回状态，不再弹 UAC。
- 用户取消 UAC：返回 `ok:false`，不会启动服务。

### `ping`

只检查服务连接、共享令牌和客户端认证是否正常。

```powershell
.\ZBrokerClient.exe ping
```

### `kill`

按 PID 结束进程，不提供按进程名批量结束。

```powershell
.\ZBrokerClient.exe kill --pid=1234
```

限制：

- PID 必须明确且非零。
- 拒绝结束 PID 0、PID 4 和 Broker 自身。
- 调用方应先用任务管理器、`Get-Process` 或项目工具确认目标 PID。

示例：

```powershell
$pidToStop = (Get-Process -Name ZExplorer | Select-Object -First 1).Id
.\ZBrokerClient.exe kill "--pid=$pidToStop"
```

### `run`

使用 Broker 的管理员令牌执行一条子进程命令行。

推荐始终使用 `--` 后跟一个完整命令行字符串：

```powershell
.\ZBrokerClient.exe run -- 'cmd.exe /d /c whoami /all > "%TEMP%\zbroker-whoami.txt"'
```

随后读取结果：

```powershell
Get-Content "$env:TEMP\zbroker-whoami.txt"
```

带空格或引号的命令示例：

```powershell
.\ZBrokerClient.exe run -- '"C:\Program Files\App\app.exe" /admin-task'
```

`run` 的行为：

- 子进程直接使用 `CreateProcessW` 启动，不隐式增加 shell 拼接层。
- Broker 最多等待 120 秒。
- 子进程在 120 秒内退出：返回其退出码结果。
- 120 秒后仍未退出：返回 `ok:true` 和子进程 PID，子进程继续运行。
- `run` 不自动捕获子进程标准输出；需要输出时请自行重定向到文件。
- 请求处理期间管道被当前请求占用，其他客户端可能得到“管道正在被使用”。

保持控制台窗口可见的示例：

```powershell
.\ZBrokerClient.exe run -- 'cmd.exe /d /c start "" cmd.exe /k "whoami /all"'
```

## 管理界面与托盘

直接启动 `ZBroker.exe` 也会请求 UAC 并启动管理界面。正常使用推荐由
`ZBrokerClient.exe ensure` 启动。

管理界面显示最近请求：

- 时间
- 客户端 PID
- 命令
- 目标
- 结果

关闭窗口默认只是隐藏到托盘，不会停止服务。双击托盘图标可重新打开窗口；
托盘菜单和窗口内按钮均可真正退出服务。

## 审计日志

每次请求都会记录到：

```text
%LOCALAPPDATA%\ZBroker\broker-audit.log
```

查看最近记录：

```powershell
Get-Content "$env:LOCALAPPDATA\ZBroker\broker-audit.log" -Tail 50
```

审计内容包括客户端 PID、客户端路径、命令、目标、结果和时间。高风险命令执行前，
调用方必须获得用户明确确认。

## 常见问题

### `管理员服务未运行或连接失败`

先执行：

```powershell
.\ZBrokerClient.exe ensure
```

### `管理员服务尚未完成初始化`

服务刚启动时共享令牌可能还没写入。等待约一秒后重试 `ping`；仍失败时退出托盘中的
旧服务，再执行 `ensure`。

### `所有的管道范例都在使用中`

说明上一条 `run` 请求仍在等待子进程，最长可占用 120 秒。等待该请求返回，或结束对应
子进程后再提交新请求。

### 找不到管理员输出

`run` 不返回子进程标准输出。请在命令内部重定向到明确文件，例如：

```powershell
.\ZBrokerClient.exe run -- 'cmd.exe /d /c whoami > "C:\Temp\result.txt"'
```

### 服务拒绝客户端

确认：

1. `ZBroker.exe` 和 `ZBrokerClient.exe` 位于同一目录。
2. 使用的是本项目的正式构建产物，没有复制或改名客户端。
3. `HKCU\Software\ZBroker` 中的共享令牌存在且服务已完成初始化。

## 构建与测试

```powershell
powershell -ExecutionPolicy Bypass -File build.ps1
```

构建脚本会结束占用输出文件的旧实例、构建两个程序并运行测试。

## 安全边界

- 管道使用本地 Everyone、管理员和 SYSTEM DACL，并设置 Low 完整性标签，
  仅用于允许 Medium 客户端连接。
- 请求认证同时依赖 HKCU 随机令牌和可信客户端镜像路径。
- 消息类型固定为 Ping、KillProcess 和 RunProcess。
- `run` 子进程继承 Broker 的管理员令牌，可能修改系统或用户数据。
- 只应在可信本机环境中使用，并且只执行经过用户确认的命令。
- 同一用户下能读取 HKCU 令牌并运行可信客户端的程序仍处于信任范围内。
