#pragma once

#include "Privilege.h"
#include "Protocol.h"

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace zb {

enum class ConsoleBridgeFrame : std::uint8_t {
    Output = 1,
    Error = 2,
    Input = 3,
    Ready = 4,
    Failure = 5,
    Shutdown = 6,
};

bool WriteConsoleBridgeFrame(HANDLE pipe, ConsoleBridgeFrame type,
                             const std::uint8_t* data, std::size_t size);
bool ReadConsoleBridgeFrame(HANDLE pipe, ConsoleBridgeFrame* type,
                            std::vector<std::uint8_t>* payload);

const wchar_t* ConsoleModeWireName(ConsoleMode mode);

// Parses the single-request console flag value: create, attach:<pid> or
// create-attach. attachPid is required only for Attach.
bool ParseConsoleMode(std::wstring_view text, ConsoleMode* mode,
                      std::uint32_t* attachPid = nullptr,
                      std::wstring* error = nullptr);

// Builds the protocol flag fragment (console=<mode>) for a run request.
std::wstring ConsoleModeRequestFlag(ConsoleMode mode,
                                    std::uint32_t attachPid);

// Launches a target with an explicit console relationship. Create uses
// CREATE_NEW_CONSOLE directly. Attach and CreateAndAttach use a short-lived
// helper process so the long-running GUI broker never attaches its own
// console. The returned process handle belongs to the caller and refers to the
// target, not to the helper.
bool LaunchProcessInConsole(PrivilegeLevel privilege,
                            const std::wstring& commandLine,
                            const std::wstring& workingDirectory,
                            ConsoleMode mode, std::uint32_t attachPid,
                            PROCESS_INFORMATION* process,
                            std::wstring* error = nullptr);

// Internal same-EXE helper entry point. argv contains the internal helper
// arguments after --console-helper:
//   mode attachPid servicePid privilege workingDirectory commandLine
int RunConsoleHelper(const std::wstring& modeText, std::uint32_t attachPid,
                     std::uint32_t servicePid,
                     const std::wstring& privilegeText,
                     const std::wstring& workingDirectory,
                     const std::wstring& commandLine);

// Internal same-EXE relay entry point for non-admin token tiers. The relay is
// started under the target token with a hidden console, detaches it, then
// either attaches to consoleHostPid or allocates a fresh visible console under
// the target token. It launches the target with inherited CONIN$/CONOUT$
// handles and returns its process handle to the elevated helper.
int RunConsoleRelay(std::uint32_t consoleHostPid,
                    const std::wstring& workingDirectory,
                    const std::wstring& commandLine);

// Internal same-EXE bridge for redirecting an already-running interactive
// session's effective stdin/stdout/stderr to a newly allocated console.
int RunConsoleBridge(const std::wstring& encodingText);

}  // namespace zb
