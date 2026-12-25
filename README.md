# ZBroker

ZBroker 是一个独立的 Windows 管理员处理服务。低权限客户端通过本机命名管道提交
固定白名单命令，不需要每次请求 UAC。服务以管理员身份常驻托盘，并提供可审查的
请求表格和持久日志。

完整命令、示例、故障排查和安全说明见 [USAGE.md](USAGE.md)。

## 构建

```powershell
powershell -ExecutionPolicy Bypass -File build.ps1
```

输出：

```text
x64\Release\ZBroker.exe
x64\Release\ZBrokerClient.exe
```

## 启动服务

直接运行 `ZBroker.exe`，或调用：

```powershell
.\ZBrokerClient.exe ensure
```

首次启动会请求一次 UAC。服务保持托盘运行，后续客户端调用不再弹 UAC。

## 客户端

```powershell
.\ZBrokerClient.exe ping
.\ZBrokerClient.exe kill --pid=1234
.\ZBrokerClient.exe run -- "cmd.exe /c whoami > C:\temp\admin-result.txt"
```

输出为单行 JSON：

```json
{"ok":true,"message":"管理员服务运行中 ..."}
```

其他 AI/自动化程序只需调用同目录的 `ZBrokerClient.exe`，不需要接入 C++ 代码。

## 安全边界

- IPC 消息类型固定；`run` 使用 Broker 的管理员令牌调用 `CreateProcessW`，
  客户端传入的是一条子进程命令行。
- 命名管道使用本地 Everyone + 管理员 + System DACL，并设置 Low 完整性标签，
  让 Medium 低权限客户端可以连接；真正的访问控制由令牌和客户端镜像路径完成。
- 客户端必须提供 HKCU 中由管理员服务生成的随机令牌。
- 客户端镜像只能是同一安装目录的 `ZBroker.exe` 或 `ZBrokerClient.exe`。
- 每次请求记录 PID、客户端路径、命令、目标和结果。
- 审计日志：`%LOCALAPPDATA%\ZBroker\broker-audit.log`

请仅把 ZBroker 用于可信本机自动化。DACL 的 Everyone 只解决 Medium 客户端连接
问题，不能替代进程认证；令牌保存在 HKCU，同一用户下取得令牌并执行受信客户端的
代码仍属于信任范围。`run` 会让子进程继承 Broker 的管理员令牌，调用方必须在提交
前获得用户明确确认。
