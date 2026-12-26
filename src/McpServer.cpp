#include "McpServer.h"

#include "BrokerClient.h"
#include "Common.h"
#include "Privilege.h"
#include "Protocol.h"
#include "SystemOperations.h"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace zb {
namespace {

constexpr wchar_t kModernVersion[] = L"2026-07-28";
constexpr wchar_t kLegacyLatestVersion[] = L"2025-11-25";
constexpr wchar_t kServerName[] = L"zbroker";
constexpr wchar_t kServerTitle[] = L"ZBroker";
constexpr wchar_t kServerInstructions[] =
    L"ZBroker executes commands on this local Windows machine through an "
    L"authenticated, policy-controlled provider. Choose the least privilege "
    L"tier that can do the job: prefer guest or standard over admin, and use "
    L"trustedinstaller only for component ownership operations. No shell is "
    L"added implicitly; invoke cmd.exe or PowerShell explicitly when needed. "
    L"Never put passwords, tokens, or other secrets in command_line. Broker "
    L"policy, caller lists, audit logging, and user confirmation prompts "
    L"still apply to every tool call. Long commands may return STILL_RUNNING "
    L"with a task_id; use task status or wait tools rather than guessing. "
    L"Call zbroker_status and zbroker_capabilities first when unsure about "
    L"Windows environment, current pause state, policy, or structured "
    L"operations. While the user has paused the service, only basic queries "
    L"and workload-reducing actions such as terminate/suspend are accepted.";
constexpr std::size_t kMaxMcpLineBytes = 4u * 1024u * 1024u;

json::Value MakeServerInfo() {
    json::Value info = json::Value::MakeObject();
    info.Set(L"name", json::Value::MakeString(kServerName));
    info.Set(L"title", json::Value::MakeString(kServerTitle));
    info.Set(L"version", json::Value::MakeString(kBrokerVersion));
    return info;
}

json::Value MakeModernMeta() {
    json::Value meta = json::Value::MakeObject();
    meta.Set(L"io.modelcontextprotocol/serverInfo", MakeServerInfo());
    return meta;
}

json::Value MakeResult(bool modern, json::Value result) {
    if (!modern) return result;
    json::Value wrapped = json::Value::MakeObject();
    wrapped.Set(L"resultType", json::Value::MakeString(L"complete"));
    for (auto& entry : result.object) {
        wrapped.Set(entry.first, std::move(entry.second));
    }
    if (!wrapped.Find(L"_meta")) wrapped.Set(L"_meta", MakeModernMeta());
    return wrapped;
}

std::wstring SerializeResponse(const json::Value* id, bool isError,
                               json::Value payload) {
    json::Value response = json::Value::MakeObject();
    response.Set(L"jsonrpc", json::Value::MakeString(L"2.0"));
    if (id) {
        response.Set(L"id", *id);
    } else {
        response.Set(L"id", json::Value::MakeNull());
    }
    response.Set(isError ? L"error" : L"result", std::move(payload));
    return json::Stringify(response);
}

std::wstring ErrorResponse(const json::Value* id, int code,
                           const std::wstring& message,
                           json::Value* data = nullptr) {
    json::Value error = json::Value::MakeObject();
    error.Set(L"code", json::Value::MakeNumber(std::to_wstring(code)));
    error.Set(L"message", json::Value::MakeString(message));
    if (data) error.Set(L"data", *data);
    return SerializeResponse(id, true, std::move(error));
}

const json::Value* RequestId(const json::Value& request) {
    const json::Value* id = request.Find(L"id");
    if (!id) return nullptr;
    if (!id->IsString() && !id->IsNumber()) return nullptr;
    return id;
}

bool IsLegacyProtocolVersion(std::wstring_view version) {
    return version == L"2025-11-25" || version == L"2025-06-18" ||
           version == L"2025-03-26" || version == L"2024-11-05";
}

json::Value BuildTools() {
    static const wchar_t kToolsJson[] = LR"JSON([
      {
        "name": "zbroker_status",
        "title": "ZBroker service status",
        "description": "Return a comprehensive structured snapshot of the local ZBroker service: pause state and reason, workers, tasks, audit counters, policy, Windows environment, and capability summary. Read-only.",
        "inputSchema": {
          "type": "object",
          "properties": {},
          "additionalProperties": false
        },
        "annotations": {
          "title": "ZBroker service status",
          "readOnlyHint": true,
          "destructiveHint": false,
          "idempotentHint": true,
          "openWorldHint": false
        }
      },
      {
        "name": "zbroker_capabilities",
        "title": "Discover ZBroker capabilities",
        "description": "Return the fixed capability catalog with parameter schemas, policy gates, surfaces, and whether each capability is currently enabled under the service pause state. Read-only.",
        "inputSchema": {
          "type": "object",
          "properties": {},
          "additionalProperties": false
        },
        "annotations": {
          "title": "Discover ZBroker capabilities",
          "readOnlyHint": true,
          "destructiveHint": false,
          "idempotentHint": true,
          "openWorldHint": false
        }
      },
      {
        "name": "zbroker_environment",
        "title": "Get Windows environment awareness",
        "description": "Return Windows version/build, architecture, session, elevation, integrity level, memory, code pages, paths, and available shell executables. Read-only.",
        "inputSchema": {
          "type": "object",
          "properties": {},
          "additionalProperties": false
        },
        "annotations": {
          "title": "Get Windows environment awareness",
          "readOnlyHint": true,
          "destructiveHint": false,
          "idempotentHint": true,
          "openWorldHint": false
        }
      },
      {
        "name": "zbroker_system_operation",
        "title": "Run structured Windows system operation",
        "description": "Execute one fixed structured operation without shell parsing, using an explicit privilege tier. Read-only operations are environment.get, process.list, process.get, service.query, and filesystem.stat. filesystem.create_directory is mutating, requires confirmation policy, and is rejected while the service is paused.",
        "inputSchema": {
          "type": "object",
          "properties": {
            "operation": {
              "type": "string",
              "enum": ["environment.get", "process.list", "process.get", "service.query", "filesystem.stat", "filesystem.create_directory"],
              "description": "Fixed operation ID from zbroker_capabilities."
            },
            "privilege": {
              "type": "string",
              "enum": ["admin", "standard", "guest", "trustedinstaller"],
              "description": "Explicit token tier used to run the same-EXE operation helper."
            },
            "parameters": {
              "type": "object",
              "default": {},
              "description": "Operation-specific object matching the schema returned by zbroker_capabilities."
            }
          },
          "required": ["operation", "privilege"],
          "additionalProperties": false
        },
        "annotations": {
          "title": "Run structured Windows system operation",
          "readOnlyHint": false,
          "destructiveHint": true,
          "idempotentHint": false,
          "openWorldHint": false
        }
      },
      {
        "name": "zbroker_run",
        "title": "Run command through ZBroker",
        "description": "Execute one command line through the local ZBroker service using an explicit privilege tier. ZBroker policy, caller lists, audit logging, and user confirmation prompts still apply. No shell is added implicitly: invoke cmd.exe or PowerShell explicitly. Do not place passwords, tokens, or other secrets in command_line. Calls may block up to 120 seconds and then return STILL_RUNNING with a task_id.",
        "inputSchema": {
          "type": "object",
          "properties": {
            "command_line": {
              "type": "string",
              "description": "Complete Windows command line. No implicit shell is added."
            },
            "privilege": {
              "type": "string",
              "enum": ["admin", "standard", "guest", "trustedinstaller"],
              "description": "Explicit privilege tier. Prefer standard or guest unless elevation is required."
            },
            "working_directory": {
              "type": "string",
              "description": "Working directory. Omit to inherit the MCP server process directory."
            },
            "capture": {
              "type": "boolean",
              "default": false,
              "description": "Capture bounded stdout/stderr (up to 8000 characters per stream). Requires AllowCapture and runs through cmd.exe."
            },
            "window_mode": {
              "type": "string",
              "enum": ["hidden", "auto"],
              "default": "hidden",
              "description": "hidden uses CREATE_NO_WINDOW; auto is the natural launch class controlled by AllowWindow."
            },
            "console_mode": {
              "type": "string",
              "enum": ["none", "create", "attach", "create_attach"],
              "default": "none",
              "description": "Real console mode. Mutually exclusive with capture and window_mode=auto."
            },
            "console_attach_pid": {
              "type": "integer",
              "minimum": 1,
              "description": "Existing console owner PID when console_mode=attach."
            }
          },
          "required": ["command_line", "privilege"],
          "additionalProperties": false
        },
        "annotations": {
          "title": "Run command through ZBroker",
          "readOnlyHint": false,
          "destructiveHint": true,
          "idempotentHint": false,
          "openWorldHint": true
        }
      },
      {
        "name": "zbroker_list_tasks",
        "title": "List ZBroker tasks",
        "description": "List active and recently completed tasks tracked by the local ZBroker service. Read-only.",
        "inputSchema": {
          "type": "object",
          "properties": {},
          "additionalProperties": false
        },
        "annotations": {
          "title": "List ZBroker tasks",
          "readOnlyHint": true,
          "destructiveHint": false,
          "idempotentHint": true,
          "openWorldHint": false
        }
      },
      {
        "name": "zbroker_task_status",
        "title": "Get ZBroker task status",
        "description": "Query the current state or final result of a ZBroker task by task_id. Read-only.",
        "inputSchema": {
          "type": "object",
          "properties": {
            "task_id": {
              "type": "integer",
              "minimum": 1,
              "description": "Stable ZBroker task ID."
            }
          },
          "required": ["task_id"],
          "additionalProperties": false
        },
        "annotations": {
          "title": "Get ZBroker task status",
          "readOnlyHint": true,
          "destructiveHint": false,
          "idempotentHint": true,
          "openWorldHint": false
        }
      },
      {
        "name": "zbroker_wait_task",
        "title": "Wait for ZBroker task",
        "description": "Wait until a ZBroker task completes or the timeout expires. Read-only; a timeout returns TASK_WAIT_TIMEOUT.",
        "inputSchema": {
          "type": "object",
          "properties": {
            "task_id": {
              "type": "integer",
              "minimum": 1,
              "description": "Stable ZBroker task ID."
            },
            "timeout_ms": {
              "type": "integer",
              "minimum": 0,
              "maximum": 600000,
              "default": 30000,
              "description": "Maximum wait in milliseconds. 0 waits until completion; the server caps at 600000."
            }
          },
          "required": ["task_id"],
          "additionalProperties": false
        },
        "annotations": {
          "title": "Wait for ZBroker task",
          "readOnlyHint": true,
          "destructiveHint": false,
          "idempotentHint": true,
          "openWorldHint": false
        }
      },
      {
        "name": "zbroker_terminate_task",
        "title": "Terminate ZBroker task",
        "description": "Terminate a running ZBroker task, optionally including its process tree. This is destructive and may require interactive user confirmation in ZBroker.",
        "inputSchema": {
          "type": "object",
          "properties": {
            "task_id": {
              "type": "integer",
              "minimum": 1,
              "description": "Stable ZBroker task ID."
            },
            "include_tree": {
              "type": "boolean",
              "default": false,
              "description": "Also terminate descendants in the current task snapshot."
            },
            "reason": {
              "type": "string",
              "description": "Optional termination reason written to the task result and audit log."
            }
          },
          "required": ["task_id"],
          "additionalProperties": false
        },
        "annotations": {
          "title": "Terminate ZBroker task",
          "readOnlyHint": false,
          "destructiveHint": true,
          "idempotentHint": false,
          "openWorldHint": false
        }
      },
      {
        "name": "zbroker_suspend_task",
        "title": "Suspend ZBroker task",
        "description": "Suspend a running ZBroker task using NtSuspendProcess, optionally including its process tree. Requires AllowSuspend.",
        "inputSchema": {
          "type": "object",
          "properties": {
            "task_id": {
              "type": "integer",
              "minimum": 1,
              "description": "Stable ZBroker task ID."
            },
            "include_tree": {
              "type": "boolean",
              "default": false,
              "description": "Also suspend descendants in the current task snapshot."
            }
          },
          "required": ["task_id"],
          "additionalProperties": false
        },
        "annotations": {
          "title": "Suspend ZBroker task",
          "readOnlyHint": false,
          "destructiveHint": false,
          "idempotentHint": true,
          "openWorldHint": false
        }
      },
      {
        "name": "zbroker_resume_task",
        "title": "Resume ZBroker task",
        "description": "Resume a suspended ZBroker task using NtResumeProcess, optionally including its process tree. Requires AllowSuspend.",
        "inputSchema": {
          "type": "object",
          "properties": {
            "task_id": {
              "type": "integer",
              "minimum": 1,
              "description": "Stable ZBroker task ID."
            },
            "include_tree": {
              "type": "boolean",
              "default": false,
              "description": "Also resume descendants in the current task snapshot."
            }
          },
          "required": ["task_id"],
          "additionalProperties": false
        },
        "annotations": {
          "title": "Resume ZBroker task",
          "readOnlyHint": false,
          "destructiveHint": false,
          "idempotentHint": true,
          "openWorldHint": false
        }
      },
      {
        "name": "zbroker_kill_process",
        "title": "Terminate process by PID",
        "description": "Terminate one Windows process by PID through ZBroker. This is destructive and may require interactive user confirmation.",
        "inputSchema": {
          "type": "object",
          "properties": {
            "pid": {
              "type": "integer",
              "minimum": 1,
              "description": "Target process ID. PID 0, PID 4, and the Broker process are protected."
            }
          },
          "required": ["pid"],
          "additionalProperties": false
        },
        "annotations": {
          "title": "Terminate process by PID",
          "readOnlyHint": false,
          "destructiveHint": true,
          "idempotentHint": false,
          "openWorldHint": false
        }
      }
    ])JSON";
    json::Value parsed;
    std::wstring error;
    if (!json::Parse(kToolsJson, &parsed, &error) || !parsed.IsArray()) {
        return json::Value::MakeArray();
    }
    return parsed;
}

const json::Value& Tools() {
    static const json::Value tools = BuildTools();
    return tools;
}

const json::Value* FindTool(std::wstring_view name) {
    for (const auto& tool : Tools().array) {
        const json::Value* value = tool.Find(L"name");
        if (value && value->IsString() && value->scalar == name) {
            return &tool;
        }
    }
    return nullptr;
}

McpToolOutcome ToolError(std::wstring message) {
    McpToolOutcome outcome;
    outcome.isError = true;
    outcome.text = std::move(message);
    outcome.hasStructured = true;
    outcome.structured = json::Value::MakeObject();
    outcome.structured.Set(L"ok", json::Value::MakeBool(false));
    outcome.structured.Set(L"code",
                           json::Value::MakeString(L"MCP_TOOL_ERROR"));
    outcome.structured.Set(L"message",
                           json::Value::MakeString(outcome.text));
    return outcome;
}

McpToolOutcome BrokerOutcome(bool invoked, const Reply& reply,
                             const std::wstring& transportError) {
    json::Value result = json::Value::MakeObject();
    if (!invoked) {
        result.Set(L"ok", json::Value::MakeBool(false));
        result.Set(L"code",
                   json::Value::MakeString(L"MCP_CLIENT_ERROR"));
        result.Set(L"message", json::Value::MakeString(transportError));
    } else {
        result.Set(L"ok", json::Value::MakeBool(reply.ok));
        result.Set(L"code", json::Value::MakeString(reply.code));
        result.Set(L"message", json::Value::MakeString(reply.message));
        if (reply.pid) {
            result.Set(L"pid", json::Value::MakeNumber(
                                   std::to_wstring(*reply.pid)));
        }
        if (reply.exitCode) {
            result.Set(L"exitCode", json::Value::MakeNumber(
                                        std::to_wstring(*reply.exitCode)));
        }
        if (reply.taskId) {
            result.Set(L"taskId", json::Value::MakeNumber(
                                      std::to_wstring(*reply.taskId)));
        }
        if (!reply.privilege.empty()) {
            result.Set(L"privilege",
                       json::Value::MakeString(reply.privilege));
        }
        if (reply.captureRequested) {
            result.Set(L"stdout", json::Value::MakeString(reply.stdoutText));
            result.Set(L"stderr", json::Value::MakeString(reply.stderrText));
        }
        if (!reply.taskData.empty()) {
            json::Value data;
            std::wstring parseError;
            if (json::Parse(reply.taskData, &data, &parseError)) {
                result.Set(L"data", std::move(data));
            } else {
                result.Set(L"dataText",
                           json::Value::MakeString(reply.taskData));
            }
        }
    }
    McpToolOutcome outcome;
    outcome.isError = !invoked || !reply.ok;
    outcome.hasStructured = true;
    outcome.structured = result;
    outcome.text = json::Stringify(outcome.structured);
    return outcome;
}

const json::Value* RequiredString(const json::Value& arguments,
                                  std::wstring_view key) {
    const json::Value* value = arguments.Find(key);
    return (value && value->IsString()) ? value : nullptr;
}

bool OptionalBool(const json::Value& arguments, std::wstring_view key,
                  bool fallback, bool* output) {
    const json::Value* value = arguments.Find(key);
    if (!value) {
        *output = fallback;
        return true;
    }
    if (!value->IsBool()) return false;
    *output = value->boolean;
    return true;
}

bool OptionalString(const json::Value& arguments, std::wstring_view key,
                    std::wstring* output) {
    const json::Value* value = arguments.Find(key);
    if (!value) {
        output->clear();
        return true;
    }
    if (!value->IsString()) return false;
    *output = value->scalar;
    return true;
}

bool RequiredUnsigned(const json::Value& arguments, std::wstring_view key,
                      std::uint64_t* output) {
    const json::Value* value = arguments.Find(key);
    return value && json::TryUnsignedInteger(*value, output);
}

bool OptionalUnsigned(const json::Value& arguments, std::wstring_view key,
                      std::uint64_t fallback, std::uint64_t* output) {
    const json::Value* value = arguments.Find(key);
    if (!value) {
        *output = fallback;
        return true;
    }
    return json::TryUnsignedInteger(*value, output);
}

bool HasEmbeddedNull(const std::wstring& text) {
    return text.find(L'\0') != std::wstring::npos;
}

McpToolOutcome HandleRunTool(const json::Value& arguments) {
    const json::Value* command = RequiredString(arguments, L"command_line");
    if (!command || command->scalar.empty()) {
        return ToolError(L"command_line 必须是非空字符串");
    }
    if (HasEmbeddedNull(command->scalar)) {
        return ToolError(L"command_line 不能包含 NUL 字符");
    }
    const json::Value* privilegeValue =
        RequiredString(arguments, L"privilege");
    if (!privilegeValue) {
        return ToolError(
            L"privilege 必须是 admin、standard、guest 或 trustedinstaller");
    }
    PrivilegeLevel privilege = PrivilegeLevel::Admin;
    if (!ParsePrivilege(privilegeValue->scalar, &privilege)) {
        return ToolError(L"privilege 无效：" + privilegeValue->scalar);
    }
    std::wstring workingDirectory;
    if (!OptionalString(arguments, L"working_directory",
                        &workingDirectory)) {
        return ToolError(L"working_directory 必须是字符串");
    }
    if (HasEmbeddedNull(workingDirectory)) {
        return ToolError(L"working_directory 不能包含 NUL 字符");
    }
    bool capture = false;
    if (!OptionalBool(arguments, L"capture", false, &capture)) {
        return ToolError(L"capture 必须是布尔值");
    }
    const json::Value* windowMode =
        arguments.Find(L"window_mode");
    std::wstring window = L"hidden";
    if (windowMode) {
        if (!windowMode->IsString() ||
            (windowMode->scalar != L"hidden" &&
             windowMode->scalar != L"auto")) {
            return ToolError(L"window_mode 必须是 hidden 或 auto");
        }
        window = windowMode->scalar;
    }
    std::wstring console = L"none";
    const json::Value* consoleValue =
        arguments.Find(L"console_mode");
    if (consoleValue) {
        if (!consoleValue->IsString() ||
            (consoleValue->scalar != L"none" &&
             consoleValue->scalar != L"create" &&
             consoleValue->scalar != L"attach" &&
             consoleValue->scalar != L"create_attach")) {
            return ToolError(
                L"console_mode 必须是 none、create、attach 或 create_attach");
        }
        console = consoleValue->scalar;
    }
    std::uint64_t attachPid = 0;
    if (!OptionalUnsigned(arguments, L"console_attach_pid", 0,
                          &attachPid) ||
        attachPid > 0xFFFFFFFFull) {
        return ToolError(L"console_attach_pid 无效");
    }
    if (console == L"attach" && attachPid == 0) {
        return ToolError(L"console_mode=attach 需要 console_attach_pid");
    }
    if (console != L"none" && (capture || window == L"auto")) {
        return ToolError(
            L"真实控制台模式不能与 capture 或 window_mode=auto 组合");
    }
    RunOptions options;
    options.capture = capture;
    options.visibleWindow = window == L"auto";
    if (console == L"create") options.consoleMode = ConsoleMode::Create;
    else if (console == L"attach") {
        options.consoleMode = ConsoleMode::Attach;
        options.consoleAttachPid = static_cast<std::uint32_t>(attachPid);
    } else if (console == L"create_attach") {
        options.consoleMode = ConsoleMode::CreateAndAttach;
    }
    Reply reply;
    std::wstring error;
    const bool invoked = RunProcessViaBroker(
        command->scalar, privilege, options, &reply, &error,
        workingDirectory);
    return BrokerOutcome(invoked, reply, error);
}

McpToolOutcome HandleSystemOperationTool(const json::Value& arguments) {
    const json::Value* operation = RequiredString(arguments, L"operation");
    if (!operation || operation->scalar.empty()) {
        return ToolError(L"operation 必须是结构化操作 ID");
    }
    if (!FindSystemOperation(operation->scalar)) {
        return ToolError(L"未知结构化操作：" + operation->scalar);
    }
    const json::Value* privilegeValue =
        RequiredString(arguments, L"privilege");
    if (!privilegeValue) {
        return ToolError(
            L"privilege 必须是 admin、standard、guest 或 trustedinstaller");
    }
    PrivilegeLevel privilege = PrivilegeLevel::Admin;
    if (!ParsePrivilege(privilegeValue->scalar, &privilege)) {
        return ToolError(L"privilege 无效：" + privilegeValue->scalar);
    }
    json::Value parameters = json::Value::MakeObject();
    if (const json::Value* value = arguments.Find(L"parameters")) {
        if (!value->IsObject()) {
            return ToolError(L"parameters 必须是 JSON 对象");
        }
        parameters = *value;
    }
    Reply reply;
    std::wstring error;
    const bool invoked = RunSystemOperationViaBroker(
        operation->scalar, privilege, json::Stringify(parameters), &reply,
        &error);
    return BrokerOutcome(invoked, reply, error);
}

McpToolOutcome HandleTaskTool(const std::wstring& name,
                              const json::Value& arguments) {
    std::uint64_t taskId = 0;
    if (!RequiredUnsigned(arguments, L"task_id", &taskId) ||
        taskId == 0) {
        return ToolError(L"task_id 必须是大于 0 的无符号整数");
    }
    bool includeTree = false;
    if (!OptionalBool(arguments, L"include_tree", false,
                      &includeTree)) {
        return ToolError(L"include_tree 必须是布尔值");
    }
    Reply reply;
    std::wstring error;
    bool invoked = false;
    if (name == L"zbroker_task_status") {
        invoked = GetTaskStatusViaBroker(
            static_cast<std::uint64_t>(taskId), &reply, &error);
    } else if (name == L"zbroker_wait_task") {
        std::uint64_t timeout = 30000;
        if (!OptionalUnsigned(arguments, L"timeout_ms", 30000,
                              &timeout) ||
            timeout > 600000) {
            return ToolError(
                L"timeout_ms 必须在 0..600000 之间");
        }
        invoked = WaitTaskViaBroker(
            static_cast<std::uint64_t>(taskId), timeout, &reply,
            &error);
    } else if (name == L"zbroker_terminate_task") {
        std::wstring reason;
        if (!OptionalString(arguments, L"reason", &reason)) {
            return ToolError(L"reason 必须是字符串");
        }
        if (HasEmbeddedNull(reason)) {
            return ToolError(L"reason 不能包含 NUL 字符");
        }
        invoked = TerminateTaskViaBroker(
            static_cast<std::uint64_t>(taskId), includeTree, &reply,
            &error, reason);
    } else if (name == L"zbroker_suspend_task") {
        invoked = SuspendTaskViaBroker(
            static_cast<std::uint64_t>(taskId), includeTree, &reply,
            &error);
    } else {
        invoked = ResumeTaskViaBroker(
            static_cast<std::uint64_t>(taskId), includeTree, &reply,
            &error);
    }
    return BrokerOutcome(invoked, reply, error);
}

bool Utf8ToWideStrict(const std::string& bytes, std::wstring* output) {
    output->clear();
    if (bytes.empty()) return true;
    const int chars = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(),
        static_cast<int>(bytes.size()), nullptr, 0);
    if (chars <= 0) return false;
    output->resize(static_cast<std::size_t>(chars));
    return MultiByteToWideChar(
               CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(),
               static_cast<int>(bytes.size()), output->data(), chars) == chars;
}

bool WriteAll(HANDLE handle, const void* data, std::size_t size) {
    const auto* bytes = static_cast<const unsigned char*>(data);
    std::size_t offset = 0;
    while (offset < size) {
        DWORD written = 0;
        const DWORD chunk = static_cast<DWORD>(
            (std::min<std::size_t>)(size - offset, 64u * 1024u));
        if (!WriteFile(handle, bytes + offset, chunk, &written, nullptr) ||
            written == 0) {
            return false;
        }
        offset += written;
    }
    return true;
}

bool WriteStdoutLine(const std::wstring& line) {
    std::string bytes = WideToUtf8(line);
    bytes.push_back('\n');
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!output || output == INVALID_HANDLE_VALUE) return false;
    return WriteAll(output, bytes.data(), bytes.size());
}

class StdioLineReader {
public:
    bool ReadLine(std::string* line, bool* tooLarge) {
        *tooLarge = false;
        for (;;) {
            const std::size_t newline = buffer_.find('\n');
            if (newline != std::string::npos) {
                *line = buffer_.substr(0, newline);
                buffer_.erase(0, newline + 1);
                if (!line->empty() && line->back() == '\r') {
                    line->pop_back();
                }
                return true;
            }
            if (buffer_.size() > kMaxMcpLineBytes) {
                *tooLarge = true;
                buffer_.clear();
                return true;
            }
            unsigned char chunk[8192];
            DWORD read = 0;
            HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
            if (!input || input == INVALID_HANDLE_VALUE ||
                !ReadFile(input, chunk, sizeof(chunk), &read, nullptr) ||
                read == 0) {
                if (!buffer_.empty()) {
                    *line = std::move(buffer_);
                    buffer_.clear();
                    if (!line->empty() && line->back() == '\r') {
                        line->pop_back();
                    }
                    return true;
                }
                return false;
            }
            buffer_.append(reinterpret_cast<const char*>(chunk), read);
        }
    }

private:
    std::string buffer_;
};

}  // namespace

McpSession::McpSession(McpToolHandler handler)
    : handler_(handler ? std::move(handler) : HandleBrokerMcpTool) {}

std::wstring McpSession::HandleLine(std::wstring_view line) {
    json::Value request;
    std::wstring parseError;
    if (!json::Parse(line, &request, &parseError)) {
        return ErrorResponse(nullptr, -32700,
                             L"Parse error: " + parseError);
    }
    if (!request.IsObject()) {
        return ErrorResponse(nullptr, -32600, L"Invalid Request");
    }
    return HandleRequest(request);
}

std::wstring McpSession::HandleRequest(const json::Value& request) {
    const json::Value* version = request.Find(L"jsonrpc");
    const json::Value* methodValue = request.Find(L"method");
    const json::Value* id = RequestId(request);
    const bool hasIdMember = request.Find(L"id") != nullptr;
    if (hasIdMember && !id) {
        return ErrorResponse(nullptr, -32600,
                             L"JSON-RPC id 必须是字符串或数字");
    }
    if (!version || !version->IsString() ||
        version->scalar != L"2.0" || !methodValue ||
        !methodValue->IsString()) {
        return ErrorResponse(id, -32600, L"Invalid Request");
    }
    const std::wstring& method = methodValue->scalar;
    const json::Value* paramsValue = request.Find(L"params");
    json::Value emptyParams = json::Value::MakeObject();
    if (paramsValue && !paramsValue->IsObject()) {
        return id ? ErrorResponse(id, -32602, L"params 必须是对象")
                  : std::wstring();
    }
    const json::Value& params = paramsValue ? *paramsValue : emptyParams;

    if (!id) {
        if (method == L"notifications/initialized" ||
            method == L"notifications/cancelled" ||
            method.rfind(L"notifications/", 0) == 0) {
            return {};
        }
        return {};
    }

    const json::Value* metaValue = params.Find(L"_meta");
    const bool claimsModern =
        metaValue && metaValue->IsObject() &&
        metaValue->Find(L"io.modelcontextprotocol/protocolVersion") != nullptr;

    if (claimsModern) {
        if (!metaValue->IsObject()) {
            return ErrorResponse(id, -32602, L"_meta 必须是对象");
        }
        const json::Value* protocolVersion =
            metaValue->Find(L"io.modelcontextprotocol/protocolVersion");
        const json::Value* capabilities =
            metaValue->Find(L"io.modelcontextprotocol/clientCapabilities");
        if (!protocolVersion || !protocolVersion->IsString()) {
            return ErrorResponse(
                id, -32602,
                L"缺少 io.modelcontextprotocol/protocolVersion");
        }
        if (!capabilities || !capabilities->IsObject()) {
            return ErrorResponse(
                id, -32602,
                L"缺少 io.modelcontextprotocol/clientCapabilities");
        }
        if (protocolVersion->scalar != kModernVersion) {
            json::Value data = json::Value::MakeObject();
            json::Value supported = json::Value::MakeArray();
            supported.Push(json::Value::MakeString(kModernVersion));
            data.Set(L"supported", std::move(supported));
            data.Set(L"requested",
                     json::Value::MakeString(protocolVersion->scalar));
            return ErrorResponse(id, -32022, L"Unsupported protocol version",
                                 &data);
        }
        if (method == L"server/discover") {
            json::Value result = json::Value::MakeObject();
            json::Value versions = json::Value::MakeArray();
            versions.Push(json::Value::MakeString(kModernVersion));
            result.Set(L"supportedVersions", std::move(versions));
            json::Value capabilitiesResult = json::Value::MakeObject();
            json::Value tools = json::Value::MakeObject();
            tools.Set(L"listChanged", json::Value::MakeBool(false));
            capabilitiesResult.Set(L"tools", std::move(tools));
            result.Set(L"capabilities", std::move(capabilitiesResult));
            result.Set(L"instructions",
                       json::Value::MakeString(kServerInstructions));
            result.Set(L"ttlMs",
                       json::Value::MakeNumber(L"3600000"));
            result.Set(L"cacheScope",
                       json::Value::MakeString(L"public"));
            return SerializeResponse(
                id, false, MakeResult(true, std::move(result)));
        }
        if (method == L"tools/list") {
            json::Value result = json::Value::MakeObject();
            result.Set(L"tools", Tools());
            result.Set(L"ttlMs", json::Value::MakeNumber(L"60000"));
            result.Set(L"cacheScope",
                       json::Value::MakeString(L"public"));
            return SerializeResponse(
                id, false, MakeResult(true, std::move(result)));
        }
        if (method == L"tools/call") {
            return BuildToolCallResult(id, params, true);
        }
        return ErrorResponse(id, -32601,
                             L"Method not found: " + method);
    }

    if (method == L"initialize") {
        const json::Value* requested = params.Find(L"protocolVersion");
        if (!requested || !requested->IsString()) {
            return ErrorResponse(id, -32602,
                                 L"initialize 缺少 protocolVersion");
        }
        legacyProtocolVersion_ =
            IsLegacyProtocolVersion(requested->scalar)
                ? requested->scalar
                : kLegacyLatestVersion;
        legacyInitialized_ = true;
        json::Value result = json::Value::MakeObject();
        result.Set(L"protocolVersion",
                   json::Value::MakeString(legacyProtocolVersion_));
        json::Value capabilities = json::Value::MakeObject();
        json::Value tools = json::Value::MakeObject();
        tools.Set(L"listChanged", json::Value::MakeBool(false));
        capabilities.Set(L"tools", std::move(tools));
        result.Set(L"capabilities", std::move(capabilities));
        result.Set(L"serverInfo", MakeServerInfo());
        result.Set(L"instructions",
                   json::Value::MakeString(kServerInstructions));
        return SerializeResponse(id, false, std::move(result));
    }
    if (method == L"ping") {
        return SerializeResponse(id, false, json::Value::MakeObject());
    }
    if (!legacyInitialized_) {
        return ErrorResponse(id, -32002,
                             L"Server not initialized");
    }
    if (method == L"tools/list") {
        json::Value result = json::Value::MakeObject();
        result.Set(L"tools", Tools());
        return SerializeResponse(id, false, std::move(result));
    }
    if (method == L"tools/call") {
        return BuildToolCallResult(id, params, false);
    }
    return ErrorResponse(id, -32601, L"Method not found: " + method);
}

std::wstring McpSession::BuildToolCallResult(const json::Value* id,
                                             const json::Value& params,
                                             bool modern) {
    const json::Value* name = params.Find(L"name");
    if (!name || !name->IsString()) {
        return ErrorResponse(id, -32602, L"tools/call 缺少工具名称");
    }
    if (!FindTool(name->scalar)) {
        return ErrorResponse(id, -32602,
                             L"Unknown tool: " + name->scalar);
    }
    json::Value emptyArguments = json::Value::MakeObject();
    const json::Value* arguments = params.Find(L"arguments");
    if (arguments && !arguments->IsObject()) {
        McpToolOutcome outcome =
            ToolError(L"arguments 必须是 JSON 对象");
        json::Value result = json::Value::MakeObject();
        json::Value content = json::Value::MakeArray();
        json::Value text = json::Value::MakeObject();
        text.Set(L"type", json::Value::MakeString(L"text"));
        text.Set(L"text", json::Value::MakeString(outcome.text));
        content.Push(std::move(text));
        result.Set(L"content", std::move(content));
        result.Set(L"isError", json::Value::MakeBool(true));
        return SerializeResponse(id, false,
                                 MakeResult(modern, std::move(result)));
    }
    McpToolOutcome outcome =
        handler_(name->scalar, arguments ? *arguments : emptyArguments);
    json::Value result = json::Value::MakeObject();
    json::Value content = json::Value::MakeArray();
    json::Value text = json::Value::MakeObject();
    text.Set(L"type", json::Value::MakeString(L"text"));
    text.Set(L"text", json::Value::MakeString(outcome.text));
    content.Push(std::move(text));
    result.Set(L"content", std::move(content));
    result.Set(L"isError", json::Value::MakeBool(outcome.isError));
    if (outcome.hasStructured) {
        result.Set(L"structuredContent", std::move(outcome.structured));
    }
    return SerializeResponse(id, false,
                             MakeResult(modern, std::move(result)));
}

McpToolOutcome HandleBrokerMcpTool(const std::wstring& name,
                                   const json::Value& arguments) {
    if (!arguments.IsObject()) {
        return ToolError(L"工具参数必须是对象");
    }
    if (name == L"zbroker_status") {
        Reply reply;
        std::wstring error;
        const bool invoked = StatusViaBroker(&reply, &error);
        return BrokerOutcome(invoked, reply, error);
    }
    if (name == L"zbroker_capabilities") {
        Reply reply;
        std::wstring error;
        const bool invoked = ListCapabilitiesViaBroker(&reply, &error);
        return BrokerOutcome(invoked, reply, error);
    }
    if (name == L"zbroker_environment") {
        Reply reply;
        std::wstring error;
        const bool invoked = GetEnvironmentViaBroker(&reply, &error);
        return BrokerOutcome(invoked, reply, error);
    }
    if (name == L"zbroker_system_operation") {
        return HandleSystemOperationTool(arguments);
    }
    if (name == L"zbroker_run") return HandleRunTool(arguments);
    if (name == L"zbroker_list_tasks") {
        Reply reply;
        std::wstring error;
        const bool invoked = ListTasksViaBroker(&reply, &error);
        return BrokerOutcome(invoked, reply, error);
    }
    if (name == L"zbroker_task_status" ||
        name == L"zbroker_wait_task" ||
        name == L"zbroker_terminate_task" ||
        name == L"zbroker_suspend_task" ||
        name == L"zbroker_resume_task") {
        return HandleTaskTool(name, arguments);
    }
    if (name == L"zbroker_kill_process") {
        std::uint64_t pid = 0;
        if (!RequiredUnsigned(arguments, L"pid", &pid) ||
            pid == 0 || pid > 0xFFFFFFFFull) {
            return ToolError(L"pid 必须是有效的非零 32 位整数");
        }
        Reply reply;
        std::wstring error;
        const bool invoked = KillProcessViaBroker(
            static_cast<std::uint32_t>(pid), &reply, &error);
        return BrokerOutcome(invoked, reply, error);
    }
    return ToolError(L"Unknown tool");
}

int RunMcpStdioServer() {
    McpSession session;
    StdioLineReader reader;
    std::string lineBytes;
    for (;;) {
        bool tooLarge = false;
        if (!reader.ReadLine(&lineBytes, &tooLarge)) break;
        if (tooLarge) {
            const std::wstring error =
                ErrorResponse(nullptr, -32700,
                              L"MCP message exceeds 4 MiB line limit");
            if (!WriteStdoutLine(error)) return 1;
            continue;
        }
        if (lineBytes.empty()) continue;
        std::wstring line;
        if (!Utf8ToWideStrict(lineBytes, &line)) {
            const std::wstring error =
                ErrorResponse(nullptr, -32700,
                              L"Parse error: invalid UTF-8");
            if (!WriteStdoutLine(error)) return 1;
            continue;
        }
        std::wstring response;
        try {
            response = session.HandleLine(line);
        } catch (...) {
            response = ErrorResponse(nullptr, -32603,
                                     L"Internal server error");
        }
        if (!response.empty() && !WriteStdoutLine(response)) return 1;
    }
    return 0;
}

}  // namespace zb
