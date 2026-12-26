# ZBroker 开发规则

1. ZBroker 是独立项目，不引用 ZExplorer 源码或构建产物。发布形态只有一个
   `ZBroker.exe`，禁止重新拆出必选的第二个客户端 EXE。
2. IPC 只允许固定消息类型：`Ping`、`KillProcess`、`RunProcess`。协议 3 的
   `RunProcess` 必须显式携带 `admin`、`trustedinstaller`、`standard` 或
   `guest`，回复与审计必须回显该权限层。帧必须保留
   魔数、版本、精确长度、参数数量与 64 KiB 上限校验。`RunProcess` 最终直接
   调用 `CreateProcessW`，不得添加隐式 shell 拼接层。
3. 完整请求必须校验共享令牌和客户端镜像路径，并在结束前记录客户端 PID、
   完整镜像路径、命令、目标、结果和结果分类。日志不得用制表符/换行拼接。
4. 管道安全描述符只允许当前用户、Administrators、SYSTEM；Low 完整性标签
   用于允许同用户的 Medium 客户端连接。每个管道实例必须有握手与响应超时，
   不得恢复为单个阻塞实例。
5. `run` / `kill` 是高风险能力。调用方必须在提交前取得用户明确确认；文档
   不得暗示 Broker 是跨用户或同用户代码的沙箱。
6. 长命令只能在服务线程执行。停止事件必须能打断连接、读写和子进程等待；
   UI 线程不得同步执行长命令或无限期 `join`。
7. 四种执行档位必须使用真实主令牌。`standard` 是 Explorer 的非提升令牌；
   `guest` 从标准主令牌创建受限主令牌，保留 `SeChangeNotifyPrivilege` 等
   初始化必需能力并设置 Low 完整性，禁止恢复 SAFER 的 `0xC0000142` 空壳。
8. TrustedInstaller 只能来自 SCM 确认的服务进程，必须校验服务镜像和令牌
   身份。只允许查询状态和按需启动；禁止申请停止权限、调用
   `ControlService(...STOP)`、停止或重配 Windows Modules Installer，也不得
   新增通用 SYSTEM 提权档位。
9. `--instance=<id>` 是进程级命名空间，必须派生独立管道、单例、令牌与审计；
   默认实例的旧名称不可改变。实例名仅允许规范化后的 `[a-z0-9][a-z0-9_-]*`，
   不得用环境变量或未校验字符串拼接内核对象名。默认与备用实例互不停止、
   互不覆盖令牌和日志。
10. 持久安全策略只能由提升后的服务写入每个实例独立的 HKLM `Policy` 键；
    单次 `--as/--capture/--interactive/--window/--encoding` 不得改写策略。
    `--window=auto` 是自然启动类，禁止用 `CREATE_NEW_CONSOLE` 冒充。确认框必须使用 ZufyUI
    MessageBox 并回到 UI 线程，禁止恢复 worker 线程原生 MessageBoxW。
11. 主窗口、ZufyUI MessageBox 均显式关闭 UIA；管理员应用不得依赖普通权限
    CUA/UIA 验证，回归测试使用 CLI、管道、文件与进程状态。
12. 任务管理必须跟踪 Broker 启动的运行中任务；终止可单进程或进程树，
    挂起/恢复使用 ntdll `NtSuspendProcess` / `NtResumeProcess`，受
    `AllowSuspend` 策略约束，所有操作写审计。
13. 交互会话通过 Session 帧实时中转原始字节；敏感 stdin 不得写入命令行、
    任务目标或审计。UI 编码必须显式选择，CLI 重定向默认 raw，捕获解码不得靠猜。
14. `.h/.cpp` 使用 UTF-8 BOM；`.ps1` 与 `.md` 使用纯 ASCII/UTF-8 无 BOM。
   PowerShell 脚本保持 Windows PowerShell 5.1 可解析。
15. UI 使用 `third_party/ZufyUI` 的正式提交快照。更新时必须记录上游版本和
   commit，先确认上游工作区已提交且干净，再整份复制公共头；不得复制未提交
   文件、构建缓存、Demo 产物或 `temp/`。
16. `mcp [--stdio]` 必须作为普通权限 MCP Server 运行，只通过已认证命名管道
    调用当前实例 Broker，不得在 MCP 进程内提权或绕过策略/确认/审计。STDIO
    的 stdout 只能写合法 JSON-RPC/MCP 消息，日志只能写 stderr；同时兼容
    modern `2026-07-28` 与 legacy `2025-11-25`。`zbroker_run` 必须要求显式
    权限层，不得隐式添加 shell，不得默认使用 `admin`。

## TableView 列模型

- 创建统一任务与请求表时先 `SetColumnCount(8)`，再设置表头和初始列宽。
- `Refresh()` 只允许更新 `SetCellLabelProvider(rows, 8, ...)`、状态和统计，
  不得重复设置表头或列宽。
- 列宽是用户状态；400ms 定时刷新不得让它弹回默认值。

## 验证门禁

- `build.ps1 -NoKill` 不得结束任何正在运行的服务。
- 默认构建的唯一发布产物是 `dist/ZBroker.exe`。
- `tools/run_tests.ps1` 必须以 `/W4 /WX` 编译并通过测试；新增协议、解析、
  审计或安全边界必须先补对应断言。回环测试只可编译到
  `ZBROKER_TEST_NAMESPACE` 的隔离管道/注册表；正式构建不得定义该宏。
- 提交前检查 `git diff --check`、脚本 ASCII/BOM 和是否有构建产物误入版本库。
