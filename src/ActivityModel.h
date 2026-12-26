#pragma once

#include "BrokerService.h"

#include <cstdint>
#include <string>
#include <vector>

namespace zb {

// One row in the unified task/request table. Task rows own every audit event
// carrying the same structured taskId. Request-only rows keep their own audit
// events (usually one; orphaned task audit events with the same taskId are
// grouped so they never disappear or duplicate rows).
struct TaskActivityRow {
    bool hasTask = false;
    TaskSnapshot task;
    std::vector<AuditEvent> audits;
};

const AuditEvent* ActivityPrimaryAudit(const TaskActivityRow& row);
std::vector<TaskActivityRow> MergeTaskActivityRows(
    const std::vector<TaskSnapshot>& tasks,
    const std::vector<AuditEvent>& auditsNewestFirst);

std::wstring ActivityTaskStateText(const TaskSnapshot& task);
std::wstring ActivityOutcomeText(AuditOutcome outcome);
std::wstring ActivityColumnName(int column);
std::wstring ActivityCellText(const TaskActivityRow& row, int column);
std::wstring ActivityCellTooltipText(const TaskActivityRow& row, int column);
std::wstring ActivityRowCopyText(const TaskActivityRow& row);
std::wstring ActivityTableCopyText(
    const std::vector<TaskActivityRow>& rows);
std::wstring ActivityDetailText(const TaskActivityRow& row);

bool ActivityMatchesFilter(const TaskActivityRow& row, int filter,
                           const std::wstring& query);

}  // namespace zb
