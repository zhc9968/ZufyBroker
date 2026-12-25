# Changelog

## 2.2.0

### 隔离备用实例

- 新增全局 `--instance=<id>`；实例名严格规范化为小写字母、数字、`-`、`_`。
- 每个实例派生独立命名管道、单实例互斥体、HKCU 令牌子键和
  `%LOCALAPPDATA%\ZBroker\instances\<id>\broker-audit.log`。
- 默认实例名称、注册表和审计路径保持不变；默认与 `standby` 可同时运行，
  两边各自保持单实例。
- 备用实例窗口标题、托盘提示与服务概览明确标记实例名。
- `ensure` 会用同一实例参数重新启动自身；客户端、UI 运行页与审计均自动绑定
  当前实例。

## 2.1.0

### 权限分层

- `run` 新增 `--as=admin|trustedinstaller|standard|guest`，省略时继续使用
  `admin`；回复与审计新增 `privilege` 字段。
- `standard` 从当前交互用户 Explorer 的非提升主令牌启动子进程。
- `guest` 从标准主令牌创建受限主令牌，保留 `SeChangeNotifyPrivilege` 等
  启动必需能力并降至 Low 完整性，不再使用会导致 `0xC0000142` 的 SAFER
  空壳令牌。
- `trustedinstaller` 从 SCM 确认的 TrustedInstaller 服务进程复制
  `TokenPrimary`，校验服务镜像与令牌身份，不增加通用 SYSTEM 执行层。
- TI 服务路径只申请 `SERVICE_QUERY_STATUS | SERVICE_START`；服务已运行直接
  复用，停止时仅按需启动，任何情况下不停止、不重配 Windows Modules Installer。

### UI

- 主窗口改为“服务概览 / 运行命令”两页 TabView。
- 运行页提供四档权限下拉框、命令行、工作目录、执行状态与累计执行记录。
- 运行请求由后台客户端线程提交，UI 轮询结果，不在界面线程等待长命令。
- 审计表的命令列显示 `命令 · 权限层`，运行页默认显式选择标准用户。

### 协议

- protocol 升为 3，命名管道与单例名称升为 v3；运行请求帧包含权限层，
  响应包含实际权限层，协议旧版本不混用。

## 2.0.0

### 单文件

- 将管理员托盘服务与命令行客户端合并为唯一的 `ZBroker.exe`。
- `build.ps1` 的 Release 产物固定为 `dist\ZBroker.exe`，移除第二个客户端工程。
- CLI 改为控制台入口，确保 PowerShell/cmd 能等待进程、捕获 UTF-8 JSON 并读取退出码。

### 协议与服务

- 升级为 protocol 2，增加魔数、版本、标志、命令、精确长度和参数数量校验。
- 使用 8 个并发的可重叠 I/O 命名管道实例。
- 握手和响应设置 5 秒超时；停止事件可取消连接、读写和子进程等待。
- `run` 返回真实子进程 PID 与退出码，支持客户端当前工作目录；超时后 PID 不再丢失。
- `kill` 使用严格的无符号 PID 解析，并在 `TerminateProcess` 后等待退出。

### 安全与审计

- 管道 DACL 从 Everyone 收紧为当前用户、Administrators、SYSTEM，并保留 Low 完整性标签。
- 只信任与管理员服务完全同路径的客户端镜像，因此复制或改名后的 EXE 无法连接。
- 审计改为 UTF-8 JSON Lines；每条记录包含序号、PID、完整镜像路径、命令、目标、结果和分类。
- 共享令牌、竞争操作、JSON 转义、文件路径和中文文本均使用明确的 UTF-8/UTF-16 边界。

### UI 与工程

- 接入正式提交的 ZufyUI 头文件快照；应用代码使用新版模块化公共头。
- 重做托盘仪表盘：服务状态、PID、成功/拒绝/失败统计、最近请求表和一键打开日志。
- 界面停止流程改为异步轮询，不在 UI 线程等待工作线程。
- 初始化 Git 仓库并保留重写前基线；补充协议、CLI、审计、安全描述符和真实管道回环测试。
