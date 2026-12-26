#include "ActivityModel.h"

#include "Common.h"

#include <algorithm>
#include <cwctype>
#include <unordered_map>

namespace zb {
namespace {

constexpr int kActivityColumnCount = 8;

std::wstring OrDash(const std::wstring& text) {
    return text.empty() ? L"—" : text;
}

wchar_t FoldAsciiCase(wchar_t ch) {
    if (ch >= L'A' && ch <= L'Z') {
        return static_cast<wchar_t>(ch - L'A' + L'a');
    }
    return ch;
}

bool ContainsCaseInsensitive(std::wstring_view haystack,
                             std::wstring_view needle) {
    if (needle.empty()) return true;
    if (needle.size() > haystack.size()) return false;
    const std::size_t limit = haystack.size() - needle.size();
    for (std::size_t start = 0; start <= limit; ++start) {
        bool equal = true;
        for (std::size_t index = 0; index < needle.size(); ++index) {
            if (FoldAsciiCase(haystack[start + index]) !=
                FoldAsciiCase(needle[index])) {
                equal = false;
                break;
            }
        }
        if (equal) return true;
    }
    return false;
}

std::vector<std::wstring> SearchTokens(const std::wstring& query) {
    std::vector<std::wstring> tokens;
    std::wstring current;
    for (const wchar_t ch : query) {
        const bool space =
            ch == L' ' || ch == L'\t' || ch == L'\r' || ch == L'\n' ||
            std::iswspace(ch) != 0;
        if (space) {
            if (!current.empty()) {
                tokens.push_back(std::move(current));
                current.clear();
            }
        } else {
            current.push_back(ch);
        }
    }
    if (!current.empty()) tokens.push_back(std::move(current));
    return tokens;
}

bool FieldsContainAllTokens(const std::vector<std::wstring>& fields,
                            const std::vector<std::wstring>& tokens) {
    for (const auto& token : tokens) {
        bool found = false;
        for (const auto& field : fields) {
            if (ContainsCaseInsensitive(field, token)) {
                found = true;
                break;
            }
        }
        if (!found) return false;
    }
    return true;
}

std::wstring LatestTimeOf(const TaskActivityRow& row) {
    if (!row.hasTask) {
        const AuditEvent* audit = ActivityPrimaryAudit(row);
        return audit ? audit->time : std::wstring();
    }
    std::wstring latest = row.task.info.startedAt;
    if (!row.task.finishedAt.empty() && row.task.finishedAt > latest) {
        latest = row.task.finishedAt;
    }
    if (!row.audits.empty() && row.audits.front().time > latest) {
        latest = row.audits.front().time;
    }
    return latest;
}

std::wstring AuditClientText(const AuditEvent& event) {
    const std::wstring image =
        event.clientImage.empty() ? std::wstring(L"未知镜像")
                                  : FileNameOf(event.clientImage);
    return L"PID " + std::to_wstring(event.clientPid) + L" · " + image;
}

std::wstring AuditTargetText(const AuditEvent& event) {
    if (!event.target.empty()) return event.target;
    return OrDash(event.command);
}

void AppendAuditDetail(std::wstring* detail, const AuditEvent& event,
                       bool withHeading) {
    if (withHeading) {
        *detail += L"\r\n\r\n--- 关联记录 #" +
                   std::to_wstring(event.sequence) + L" · " + event.time +
                   L" ---";
    }
    *detail += L"\r\n时间：" + event.time;
    *detail += L"\r\n客户端 PID：" + std::to_wstring(event.clientPid);
    *detail += L"\r\n客户端镜像：" + OrDash(event.clientImage);
    *detail += L"\r\n调用者镜像：" + OrDash(event.callerImage);
    *detail += L"\r\n命令：" + OrDash(event.command);
    *detail += L"\r\n权限：" + OrDash(event.privilege);
    *detail += L"\r\n目标：" + OrDash(event.target);
    *detail += L"\r\n结果分类：" + ActivityOutcomeText(event.outcome);
    *detail += L"\r\n结果详情：" + OrDash(event.result);
}

}  // namespace

const AuditEvent* ActivityPrimaryAudit(const TaskActivityRow& row) {
    return row.audits.empty() ? nullptr : &row.audits.front();
}

std::vector<TaskActivityRow> MergeTaskActivityRows(
    const std::vector<TaskSnapshot>& tasks,
    const std::vector<AuditEvent>& auditsNewestFirst) {
    std::vector<TaskActivityRow> rows;
    rows.reserve(tasks.size() + auditsNewestFirst.size());

    std::unordered_map<std::uint64_t, std::size_t> taskIndex;
    taskIndex.reserve(tasks.size() * 2 + 1);
    for (const auto& task : tasks) {
        TaskActivityRow row;
        row.hasTask = true;
        row.task = task;
        taskIndex[task.info.id] = rows.size();
        rows.push_back(std::move(row));
    }

    std::unordered_map<std::uint64_t, std::size_t> orphanTaskIndex;
    for (const auto& event : auditsNewestFirst) {
        if (event.taskId != 0) {
            const auto task = taskIndex.find(event.taskId);
            if (task != taskIndex.end()) {
                rows[task->second].audits.push_back(event);
                continue;
            }
            const auto orphan = orphanTaskIndex.find(event.taskId);
            if (orphan != orphanTaskIndex.end()) {
                rows[orphan->second].audits.push_back(event);
                continue;
            }
            TaskActivityRow row;
            row.hasTask = false;
            row.audits.push_back(event);
            orphanTaskIndex[event.taskId] = rows.size();
            rows.push_back(std::move(row));
            continue;
        }
        TaskActivityRow row;
        row.hasTask = false;
        row.audits.push_back(event);
        rows.push_back(std::move(row));
    }

    std::stable_sort(
        rows.begin(), rows.end(),
        [](const TaskActivityRow& left, const TaskActivityRow& right) {
            const bool leftActive = left.hasTask && !left.task.completed;
            const bool rightActive = right.hasTask && !right.task.completed;
            if (leftActive != rightActive) return leftActive;
            const std::wstring leftTime = LatestTimeOf(left);
            const std::wstring rightTime = LatestTimeOf(right);
            if (leftTime != rightTime) return leftTime > rightTime;
            if (left.hasTask != right.hasTask) return left.hasTask;
            if (left.hasTask) {
                return left.task.info.id > right.task.info.id;
            }
            const AuditEvent* leftAudit = ActivityPrimaryAudit(left);
            const AuditEvent* rightAudit = ActivityPrimaryAudit(right);
            return (leftAudit ? leftAudit->sequence : 0) >
                   (rightAudit ? rightAudit->sequence : 0);
        });
    return rows;
}

std::wstring ActivityTaskStateText(const TaskSnapshot& task) {
    if (task.completed) return task.success ? L"已完成" : L"失败";
    return task.suspended ? L"已挂起" : L"运行中";
}

std::wstring ActivityOutcomeText(AuditOutcome outcome) {
    switch (outcome) {
        case AuditOutcome::Info: return L"信息";
        case AuditOutcome::Success: return L"成功";
        case AuditOutcome::Denied: return L"拒绝";
        case AuditOutcome::Failure: return L"失败";
        default: return L"未知";
    }
}

std::wstring ActivityColumnName(int column) {
    switch (column) {
        case 0: return L"时间";
        case 1: return L"对象";
        case 2: return L"状态";
        case 3: return L"权限";
        case 4: return L"命令 / 目标";
        case 5: return L"PID / 客户端";
        case 6: return L"调用者 / 来源";
        case 7: return L"结果 / 详情";
        default: return L"单元格";
    }
}

std::wstring ActivityCellText(const TaskActivityRow& row, int column) {
    if (column < 0 || column >= kActivityColumnCount) return {};
    if (row.hasTask) {
        const TaskSnapshot& task = row.task;
        const TaskInfo& info = task.info;
        switch (column) {
            case 0: return info.startedAt;
            case 1: return L"任务 #" + std::to_wstring(info.id);
            case 2: return ActivityTaskStateText(task);
            case 3: return OrDash(info.privilege);
            case 4: return OrDash(info.command);
            case 5: return std::to_wstring(info.pid);
            case 6:
                if (!info.callerImage.empty()) return info.callerImage;
                return info.uiOrigin ? L"ZBroker 窗口" : L"—";
            case 7:
                if (!task.message.empty()) return task.message;
                if (!task.code.empty()) return task.code;
                if (const AuditEvent* audit = ActivityPrimaryAudit(row)) {
                    return OrDash(audit->result);
                }
                return L"—";
            default: return {};
        }
    }

    const AuditEvent* audit = ActivityPrimaryAudit(row);
    if (!audit) return {};
    switch (column) {
        case 0: return audit->time;
        case 1: return L"请求 #" + std::to_wstring(audit->sequence);
        case 2: return ActivityOutcomeText(audit->outcome);
        case 3: return OrDash(audit->privilege);
        case 4: return AuditTargetText(*audit);
        case 5: return AuditClientText(*audit);
        case 6:
            if (!audit->callerImage.empty()) return audit->callerImage;
            if (!audit->clientImage.empty()) {
                return FileNameOf(audit->clientImage);
            }
            return L"—";
        case 7: return OrDash(audit->result);
        default: return {};
    }
}

std::wstring ActivityCellTooltipText(const TaskActivityRow& row, int column) {
    if (column < 0 || column >= kActivityColumnCount) return {};
    if (row.hasTask) {
        const TaskSnapshot& task = row.task;
        const TaskInfo& info = task.info;
        const AuditEvent* latest = ActivityPrimaryAudit(row);
        switch (column) {
            case 0: {
                std::wstring text =
                    L"对象：任务 #" + std::to_wstring(info.id) +
                    L"\r\n开始时间：" + OrDash(info.startedAt) +
                    L"\r\n结束时间：" +
                    (task.completed ? OrDash(task.finishedAt)
                                    : std::wstring(L"（尚未结束）"));
                if (latest) {
                    text += L"\r\n最近关联记录：" + latest->time +
                            L" · #" + std::to_wstring(latest->sequence);
                }
                return text;
            }
            case 1:
                return L"任务 ID：#" + std::to_wstring(info.id) +
                       L"\r\nPID：" + std::to_wstring(info.pid) +
                       L"\r\n状态：" + ActivityTaskStateText(task) +
                       L"\r\n权限：" + OrDash(info.privilege) +
                       L"\r\n关联审计：" +
                       std::to_wstring(row.audits.size()) + L" 条";
            case 2:
                return L"状态：" + ActivityTaskStateText(task) +
                       L"\r\n结果代码：" + OrDash(task.code) +
                       L"\r\n结果信息：" + OrDash(task.message) +
                       (task.completed
                            ? L"\r\n退出码：" +
                                  std::to_wstring(task.exitCode)
                            : std::wstring());
            case 3:
                return L"权限层：" + OrDash(info.privilege) +
                       L"\r\n任务 ID：#" + std::to_wstring(info.id);
            case 4:
                return L"完整命令行：" + OrDash(info.command) +
                       L"\r\n工作目录：" + OrDash(info.workingDirectory);
            case 5:
                return L"PID：" + std::to_wstring(info.pid) +
                       L"\r\n任务 ID：#" + std::to_wstring(info.id);
            case 6:
                return L"调用者镜像：" + OrDash(info.callerImage) +
                       L"\r\n来源：" +
                       (info.uiOrigin ? std::wstring(L"ZBroker 窗口")
                                      : std::wstring(L"外部进程"));
            case 7: {
                std::wstring text =
                    L"状态：" + ActivityTaskStateText(task) +
                    L"\r\n结果代码：" + OrDash(task.code) +
                    L"\r\n结果信息：" + OrDash(task.message) +
                    L"\r\n关联审计：" +
                    std::to_wstring(row.audits.size()) + L" 条";
                if (task.completed) {
                    text += L"\r\n退出码：" +
                            std::to_wstring(task.exitCode);
                }
                if (latest) {
                    text += L"\r\n最近记录：" + latest->time + L" · " +
                            OrDash(latest->command) + L" · " +
                            ActivityOutcomeText(latest->outcome) +
                            L"\r\n最近结果：" + OrDash(latest->result);
                }
                return text;
            }
            default: return {};
        }
    }

    const AuditEvent* audit = ActivityPrimaryAudit(row);
    if (!audit) return {};
    switch (column) {
        case 0:
            return L"时间：" + audit->time +
                   L"\r\n请求序号：#" + std::to_wstring(audit->sequence) +
                   (audit->taskId != 0
                        ? L"\r\n关联任务：#" +
                              std::to_wstring(audit->taskId)
                        : std::wstring());
        case 1:
            return L"请求序号：#" + std::to_wstring(audit->sequence) +
                   L"\r\n对象类型：仅请求（无任务快照）" +
                   (audit->taskId != 0
                        ? L"\r\n原任务 ID：#" +
                              std::to_wstring(audit->taskId)
                        : std::wstring());
        case 2:
            return L"结果分类：" + ActivityOutcomeText(audit->outcome) +
                   L"\r\n请求序号：#" + std::to_wstring(audit->sequence);
        case 3:
            return L"权限：" + OrDash(audit->privilege) +
                   L"\r\n命令：" + OrDash(audit->command);
        case 4:
            return L"命令：" + OrDash(audit->command) +
                   L"\r\n目标：" + OrDash(audit->target);
        case 5:
            return L"客户端 PID：" + std::to_wstring(audit->clientPid) +
                   L"\r\n客户端镜像：" + OrDash(audit->clientImage) +
                   L"\r\n调用者镜像：" + OrDash(audit->callerImage);
        case 6:
            return L"调用者镜像：" + OrDash(audit->callerImage) +
                   L"\r\n客户端镜像：" + OrDash(audit->clientImage) +
                   L"\r\n关联任务：" +
                   (audit->taskId == 0
                        ? std::wstring(L"—")
                        : L"#" + std::to_wstring(audit->taskId));
        case 7:
            return L"结果分类：" + ActivityOutcomeText(audit->outcome) +
                   L"\r\n结果详情：" + OrDash(audit->result) +
                   (row.audits.size() > 1
                        ? L"\r\n关联记录：" +
                              std::to_wstring(row.audits.size()) + L" 条"
                        : std::wstring());
        default: return {};
    }
}

std::wstring ActivityRowCopyText(const TaskActivityRow& row) {
    std::wstring text;
    for (int column = 0; column < kActivityColumnCount; ++column) {
        if (column != 0) text.push_back(L'\t');
        text += SanitizeOneLine(ActivityCellText(row, column));
    }
    return text;
}

std::wstring ActivityTableCopyText(
    const std::vector<TaskActivityRow>& rows) {
    std::wstring text;
    for (int column = 0; column < kActivityColumnCount; ++column) {
        if (column != 0) text.push_back(L'\t');
        text += ActivityColumnName(column);
    }
    for (const auto& row : rows) {
        text += L"\r\n" + ActivityRowCopyText(row);
    }
    return text;
}

std::wstring ActivityDetailText(const TaskActivityRow& row) {
    std::wstring detail;
    if (row.hasTask) {
        const TaskSnapshot& task = row.task;
        const TaskInfo& info = task.info;
        detail += L"任务 ID：#" + std::to_wstring(info.id);
        detail += L"\r\nPID：" + std::to_wstring(info.pid);
        detail += L"\r\n状态：" + ActivityTaskStateText(task);
        detail += L"\r\n权限：" + OrDash(info.privilege);
        detail += L"\r\n调用者：" + OrDash(info.callerImage);
        detail += L"\r\n来源：" +
                  (info.uiOrigin ? std::wstring(L"ZBroker 窗口")
                                 : std::wstring(L"外部进程"));
        detail += L"\r\n开始时间：" + OrDash(info.startedAt);
        detail += L"\r\n结束时间：" +
                  (task.completed ? OrDash(task.finishedAt)
                                  : std::wstring(L"（尚未结束）"));
        if (task.completed) {
            detail += L"\r\n退出码：" + std::to_wstring(task.exitCode);
        }
        detail += L"\r\n结果代码：" + OrDash(task.code);
        detail += L"\r\n结果信息：" + OrDash(task.message);
        detail += L"\r\n命令行：" + OrDash(info.command);
        detail += L"\r\n工作目录：" + OrDash(info.workingDirectory);
        detail += L"\r\n关联审计记录：" +
                  std::to_wstring(row.audits.size()) + L" 条";
        for (const auto& audit : row.audits) {
            AppendAuditDetail(&detail, audit, true);
        }
        return detail;
    }

    for (std::size_t index = 0; index < row.audits.size(); ++index) {
        if (index == 0) {
            detail += L"请求序号：#" +
                      std::to_wstring(row.audits[index].sequence);
        }
        AppendAuditDetail(&detail, row.audits[index], index != 0);
    }
    return detail;
}

bool ActivityMatchesFilter(const TaskActivityRow& row, int filter,
                           const std::wstring& query) {
    bool statusMatches = true;
    const AuditEvent* primary = ActivityPrimaryAudit(row);
    switch (filter) {
        case 1:
            statusMatches = row.hasTask && !row.task.completed;
            break;
        case 2:
            statusMatches =
                row.hasTask && !row.task.completed && !row.task.suspended;
            break;
        case 3:
            statusMatches =
                row.hasTask && !row.task.completed && row.task.suspended;
            break;
        case 4:
            statusMatches =
                (row.hasTask && row.task.completed && row.task.success) ||
                (!row.hasTask && primary &&
                 primary->outcome == AuditOutcome::Success);
            break;
        case 5:
            statusMatches =
                (row.hasTask && row.task.completed && !row.task.success) ||
                (!row.hasTask && primary &&
                 primary->outcome == AuditOutcome::Failure);
            break;
        case 6:
            statusMatches =
                !row.hasTask && primary &&
                primary->outcome == AuditOutcome::Denied;
            break;
        case 7:
            statusMatches = !row.hasTask;
            break;
        default:
            break;
    }
    if (!statusMatches) return false;

    const std::vector<std::wstring> tokens = SearchTokens(query);
    if (tokens.empty()) return true;
    std::vector<std::wstring> fields;
    fields.reserve(kActivityColumnCount + 8 + row.audits.size() * 10);
    for (int column = 0; column < kActivityColumnCount; ++column) {
        fields.push_back(ActivityCellText(row, column));
    }
    if (row.hasTask) {
        fields.push_back(row.task.info.workingDirectory);
        fields.push_back(row.task.code);
        fields.push_back(row.task.message);
        fields.push_back(row.task.finishedAt);
        fields.push_back(std::to_wstring(row.task.info.id));
        fields.push_back(std::to_wstring(row.task.info.pid));
    }
    for (const auto& audit : row.audits) {
        fields.push_back(std::to_wstring(audit.sequence));
        fields.push_back(std::to_wstring(audit.taskId));
        fields.push_back(std::to_wstring(audit.clientPid));
        fields.push_back(audit.clientImage);
        fields.push_back(audit.callerImage);
        fields.push_back(audit.command);
        fields.push_back(audit.privilege);
        fields.push_back(audit.target);
        fields.push_back(ActivityOutcomeText(audit.outcome));
        fields.push_back(audit.result);
    }
    return FieldsContainAllTokens(fields, tokens);
}

}  // namespace zb
