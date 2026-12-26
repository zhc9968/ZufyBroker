#pragma once

#include <windows.h>

#include <string>
#include <string_view>

namespace zb {

enum class PrivilegeLevel {
    Admin,
    TrustedInstaller,
    Standard,
    Guest,
};

const wchar_t* PrivilegeWireName(PrivilegeLevel level);
const wchar_t* PrivilegeDisplayName(PrivilegeLevel level);
const wchar_t* PrivilegeDescription(PrivilegeLevel level);
bool ParsePrivilege(std::wstring_view text, PrivilegeLevel* level);

bool ResolveCommandApplication(const std::wstring& commandLine,
                               const std::wstring& workingDirectory,
                               std::wstring* applicationName,
                               std::wstring* error = nullptr);

struct ProcessStdio {
    HANDLE input = nullptr;
    HANDLE output = nullptr;
    HANDLE error = nullptr;
};

// Launches a command with the selected integrity boundary. The returned
// PROCESS_INFORMATION handles are owned by the caller.
bool LaunchProcessWithPrivilege(PrivilegeLevel level,
                                const std::wstring& commandLine,
                                const std::wstring& workingDirectory,
                                PROCESS_INFORMATION* process,
                                std::wstring* error = nullptr,
                                bool visibleWindow = false,
                                const ProcessStdio* stdio = nullptr,
                                DWORD extraCreationFlags = 0);

}  // namespace zb
