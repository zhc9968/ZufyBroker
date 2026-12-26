#pragma once

#include "MiniJson.h"

#include <string>
#include <string_view>
#include <vector>

namespace zb {

enum class SystemOperationRisk {
    ReadOnly,
    Mutating,
};

struct SystemOperationSpec {
    std::wstring id;
    std::wstring title;
    std::wstring description;
    SystemOperationRisk risk = SystemOperationRisk::ReadOnly;
    std::wstring parametersSchema;
};

const std::vector<SystemOperationSpec>& ListSystemOperations();
const SystemOperationSpec* FindSystemOperation(std::wstring_view id);
json::Value SystemOperationsMetadataJson();

bool ValidateSystemOperation(const std::wstring& id,
                             const std::wstring& parametersJson,
                             json::Value* parameters = nullptr,
                             std::wstring* errorCode = nullptr,
                             std::wstring* error = nullptr);

// Executes one fixed operation in the current process identity. On success,
// resultJson is a JSON object containing the operation's data payload.
bool ExecuteLocalSystemOperation(const std::wstring& id,
                                 const std::wstring& parametersJson,
                                 std::wstring* resultJson,
                                 std::wstring* errorCode = nullptr,
                                 std::wstring* error = nullptr);

// Private same-EXE helper entry point. Parameters arrive on stdin as UTF-8
// JSON; stdout receives one JSON envelope and never sees shell parsing.
int RunSystemOperationHelper(const std::wstring& operationId);

}  // namespace zb
