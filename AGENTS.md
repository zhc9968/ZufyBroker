# ZBroker 开发规则

1. ZBroker 是独立项目，不引用 ZExplorer 源码或构建产物。
2. IPC 只允许固定消息类型。`RunProcess` 使用 `CreateProcessW` 执行客户端命令行，
   必须始终按高风险能力审计；不得再增加隐式 shell 拼接层。
3. 所有请求必须校验共享令牌，并记录客户端 PID、镜像路径、命令、目标和结果。
4. 管道必须设置 Low 完整性标签，以允许 Medium 客户端连接；认证必须由随机令牌
   与可信客户端镜像路径共同完成。
5. `run` / `kill` 等高风险命令必须由调用方获得用户明确确认。
6. `.h/.cpp` 使用 UTF-8 BOM；`.ps1` 与 `.md` 使用纯 ASCII/UTF-8 无 BOM。
7. 不允许在 Broker UI 线程同步执行长耗时命令。

## TableView 列模型规则（必须遵守）

- 创建审计表时先 `SetColumnCount(5)`，再设置表头和初始列宽；此时 `colCount_`
  才非零，列宽设置才真正生效。
- `RefreshTable()` 只允许更新 `SetCellLabelProvider(rows, 5, ...)` 和状态文本，
  不得重复设置表头或列宽。
- `SetCellLabelProvider` 在列数不变时不会重置列模型；重复设置列宽会覆盖用户拖动
  的结果，导致 400ms 定时刷新时列宽弹回默认值。
