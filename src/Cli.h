#pragma once

#include "Privilege.h"
#include "Protocol.h"
#include "TextCodec.h"

#include <cstdint>
#include <string>
#include <vector>

namespace zb {

enum class Action {
    Serve,
    Help,
    Version,
    Status,
    Capabilities,
    Environment,
    System,
    Ensure,
    Kill,
    TerminateTask,
    Tasks,
    Shutdown,
    Restart,
    Run,
    Mcp,
};

struct ParsedCommand {
    Action action = Action::Serve;
    std::uint32_t pid = 0;
    std::uint64_t taskId = 0;
    bool taskTree = false;
    std::wstring taskReason;
    std::wstring taskOperation;
    std::uint64_t taskTimeoutMs = 0;
    std::wstring processCommandLine;
    std::wstring operationId;
    std::wstring operationParams = L"{}";
    std::wstring operationParamsFile;
    bool operationParamsStdin = false;
    PrivilegeLevel privilege = PrivilegeLevel::Admin;
    std::wstring instanceId;
    bool captureOutput = false;
    bool visibleWindow = false;
    bool interactive = false;
    ConsoleMode consoleMode = ConsoleMode::None;
    std::uint32_t consoleAttachPid = 0;
    TextEncoding encoding = TextEncoding::Raw;
    bool hideServiceConsole = false;
};

bool ParseCommandLine(const std::vector<std::wstring>& arguments,
                      ParsedCommand* parsed, std::wstring* error = nullptr);
bool ParsePid(const std::wstring& text, std::uint32_t* pid);
std::wstring QuoteArgument(const std::wstring& argument);
std::wstring BuildRunCommandLine(const std::vector<std::wstring>& arguments,
                                 std::size_t first);
std::wstring UsageText();
std::wstring VersionText();

}  // namespace zb
