# ZBroker

ZBroker 是一个独立的 Windows 本机多权限处理服务。它把管理员权限的服务端、
托盘管理界面和普通权限命令行客户端合并到了同一个 `ZBroker.exe`：
双击启动服务，带子命令调用则充当客户端。

完整命令、JSON 返回格式、审计与故障排查见 [USAGE.md](USAGE.md)。

## 快速开始

构建需要 Visual Studio 的 x64 C++ 工具链：

```powershell
powershell -ExecutionPolicy Bypass -File build.ps1
```

构建输出是可直接分发的 `dist\ZBroker.exe`。开发时若不想触碰正在运行的
`dist` 服务，可加 `-NoKill`，输出会写到
`tmp_fast\no-kill-时间戳\ZBroker.exe`。

更新/验证候选版本时，把候选 EXE 放到独立的 `standby\ZBroker.exe`，用
`--instance=standby` 启动。它拥有独立的管道、单例互斥体、HKCU 令牌和审计
目录，不会停掉或污染默认实例：

```powershell
Copy-Item .\tmp_fast\no-kill-时间戳\ZBroker.exe .\standby\ZBroker.exe
.\standby\ZBroker.exe --instance=standby ensure
.\standby\ZBroker.exe --instance=standby ping
```

首次启动：

```powershell
.\ZBroker.exe ensure
.\ZBroker.exe ping
```

`ensure` 会请求一次 UAC；授权后，同一个 EXE 以管理员身份常驻托盘。
后续普通权限调用不需要再次提权：

```powershell
.\ZBroker.exe kill --pid=1234
.\ZBroker.exe run -- 'cmd.exe /d /c whoami /all > "%TEMP%\zbroker-whoami.txt"'
.\ZBroker.exe run --as=standard -- 'cmd.exe /d /c whoami /groups'
.\ZBroker.exe run --as=guest -- 'cmd.exe /d /c whoami /groups'
.\ZBroker.exe run --as=trustedinstaller -- 'whoami.exe /user'
```

客户端向标准输出写单行 UTF-8 JSON，并返回适合脚本判断的进程退出码。

## 设计

- **单文件双角色**：无参数或 `serve` 启动管理员托盘服务；`ensure`、`ping`、
  `kill`、`run` 作为客户端。旧的 `--client <命令>` 形式继续接受。
- **协议白名单**：消息使用固定枚举，包含 `Ping`、`KillProcess`、`RunProcess`、
  `TerminateTask` 和交互 Session 帧，使用带魔数、版本、精确长度和 64 KiB
  上限的 protocol 8 帧；
  响应包含权限、任务 ID
  和可选的有界 stdout/stderr。
- **四档权限层**：`admin`（旧调用默认）、`trustedinstaller`、`standard`、
  `guest`。每次响应和审计都会带实际选择的 `privilege`。
- **真实主令牌**：标准用户来自 Explorer 的非提升主令牌；访客由该主令牌执行
  `CreateRestrictedToken(DISABLE_MAX_PRIVILEGE)` 并降至 Low 完整性，保留
  `SeChangeNotifyPrivilege` 等启动必需能力。
- **克制的 TI 路径**：TrustedInstaller 仅从 SCM 确认的
  `TrustedInstaller.exe` 服务进程复制主令牌。只查询状态并按需启动服务，
  从不申请停止权限、不停止或重配 Windows Modules Installer。
- **并发管道**：8 个命名管道实例并行服务。握手与响应各有 5 秒超时；一个
  `run` 等待子进程时不会冻结 UI，也不会堵住其他客户端。
- **隔离实例**：`--instance=<id>` 为每个实例派生独立的命名管道、单实例
  互斥体、HKCU 令牌键与审计路径。默认实例与备用实例可同时运行，各自仍严格
  单实例；实例名只允许字母、数字、`-`、`_`。
- **严格进程认证**：管道 DACL 只授予当前用户、Administrators 和 SYSTEM，
  并设置 Low 完整性标签。客户端还必须来自与管理员服务完全相同的 EXE 路径，
  并提交管理员服务生成的 256 位随机令牌。
- **非阻塞关闭**：停止事件会打断等待中的子进程、连接和 I/O；UI 只负责发起
  停止并轮询状态，不在 UI 线程 `join` 工作线程。
- **结构化审计**：每个事件包含序号、时间、客户端 PID、客户端完整镜像路径、
  命令、权限层、目标、结果与分类；内存保留最近 250 条，磁盘使用 JSON Lines。
- **窗口内运行页**：第二页可直接选择权限层、命令与工作目录，后台提交到同一
  protocol/认证/审计链，不阻塞 UI 线程。
- **持久安全策略**：每个实例独立的 HKLM 策略控制四档权限、run/TI/kill 确认、
  stdout/stderr 捕获、自然窗口类、真实控制台、NT 挂起/恢复及调用者父进程黑/白名单。
  安全设置页的开关、名单模式和名单内容变更后实时写回并立即生效。
- **任务客户端与页面**：`tasks list|status|wait|terminate|suspend|resume`
  提供完整的任务 ID 管理，`wait` 阻塞等待最终退出码；服务保留最近 500 条完成
  记录。UI 任务页同时显示活动与最近完成任务，可切换是否显示历史。挂起/恢复调用
  ntdll 的 `NtSuspendProcess` / `NtResumeProcess`。
- **实例控制**：`shutdown-instance` 通过已认证协议优雅停止当前实例，
  `restart-instance` 在旧实例完全退出后重新 `ensure` 同一实例。
- **长连接 STDIO 会话**：`run --interactive` 保持客户端进程存活，原始字节经
  Base64 帧双向中转 stdin/stdout/stderr；敏感参数只在 stdin 传输，不进入
  命令行与审计。UI 右栏是单一可编辑终端：输出与当前一行命令在同一输入流，
  Enter 发送、↑/↓ 历史、Ctrl+U 清行、Ctrl+D 结束输入；左栏是应用执行记录。
  子进程继承 STDIO 管道后可继续持续转发输入/输出；会话结束时调用者收到最终
  `exitCode/taskId/pid` 回复，同时写入 `RunInteractive` 审计并由应用执行记录显示。
  若会话先被 `REDIRECTED` 到真实控制台，原调用者先收到重定向结果，后续退出由
  `RunInteractive` 审计的任务 ID/退出码驱动应用执行记录补报 `WINDOW_CONSOLE_DONE`。
  输出按 stdio 流使用增量解码器，UTF-8/GBK/OEM/ANSI/UTF-16 多字节字符跨越
  网络分块时不会拆坏。
- **真实控制台任务**：API/CLI 独立支持 `--console=create`（新分配控制台）、
  `--console=attach:<PID>`（把 stdin/stdout/stderr 重定向到已有控制台）与
  `--console=create-attach`（分配新控制台并重定向）。标准/访客/TI 档通过
  目标令牌下的短生命周期同 EXE relay 避免 `CreateProcessWithTokenW` 默认另建
  控制台。普通界面只暴露两个按钮：空闲时为“窗口内控制台运行 / 自然控制台运行”；
  窗口内任务运行时第一按钮变为带“挂起任务/恢复任务”菜单的“结束任务”分割按钮，
  第二按钮变为“分配新控制台并重定向”：它把**当前运行中任务的 STDIO**桥接到新
  控制台，目标 PID/任务 ID/执行过程不变，成功后窗口立即解除跟踪并可开始下一任务。
  “自然控制台运行”则是独立的非窗口跟踪任务，结果由应用执行记录和审计跟踪。
- **自然窗口模式**：`--window=auto` 只表示不强制 `CREATE_NO_WINDOW` 的自然启动类，
  由目标程序/系统决定窗口，不再被当作真实控制台绑定接口。
- **ZufyUI 模态确认**：确认框复用 ZufyUI MessageBox；主窗口和确认框均关闭 UIA。
- **审计表可读性**：拒绝原因与终止原因保留在结果列并写入磁盘审计日志；所有单元格
  都有完整 tooltip，最后一列随窗口与前四列宽度变化自动填充剩余空间。
- **新版 ZufyUI**：固定到 `v2.3.4` 正式快照；`TextEdit` 使用轻量行 metrics +
  可见视口 LRU DWrite layout，完整历史可保留 100000 行而 layout 缓存保持常量级。

## 安全边界

`run` 省略 `--as` 时沿用旧行为使用 `admin`，子进程继承 Broker 的管理员令牌。
`standard` 与 `guest` 用于调用方不确定命令是否应持有管理员能力时显式降权；
`trustedinstaller` 只应用于确实需要该组件所有权的操作。随机令牌、同路径镜像
认证和管道 DACL 不能把同一用户下的可信客户端本身变成安全沙箱。

调用方在提交 `run`、`kill` 前必须获得用户明确确认。Broker 不提供交互式逐次
授权，也不会捕获子进程标准输出；需要输出时请在命令内重定向到文件。

审计日志位于 `%LOCALAPPDATA%\ZBroker\broker-audit.log`。同一用户可以改写或
删除它，因此它是可审查记录，不是防篡改账本。

## 测试

```powershell
powershell -ExecutionPolicy Bypass -File tools\run_tests.ps1
```

测试以 `/W4 /WX` 编译并运行，覆盖协议往返与畸形帧、回复解析、严格 PID 与
命令行解析、Windows 参数引用、JSON 转义、并发审计、250 条保留上限和管道
安全描述符。回环测试还会在隔离命名空间真实启动 8 实例服务，验证认证拒绝、
`run` 成功/非零退出/重定向、`kill`、审计字段、停滞连接隔离和快速停止。

## 版本与升级

当前版本为 2.6.6，默认实例使用 `ZBroker.Service.v8` 管道和 protocol 8。
`--instance=standby` 使用 `ZBroker.Service.standby.v8`、独立单例、独立令牌
和独立审计目录。
它与 2.0.x 及更早版本的管道协议不兼容。升级前先从旧托盘菜单退出旧服务；
不要同时保留两个版本的托盘服务。
