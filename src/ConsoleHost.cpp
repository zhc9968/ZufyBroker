#include "ConsoleHost.h"

#include "Cli.h"
#include "Common.h"

#include <algorithm>
#include <deque>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace zb {
namespace {

constexpr std::size_t kBridgeMaxPayload = 64u * 1024u;

void PutU32(std::uint8_t* destination, std::uint32_t value) {
    destination[0] = static_cast<std::uint8_t>(value);
    destination[1] = static_cast<std::uint8_t>(value >> 8);
    destination[2] = static_cast<std::uint8_t>(value >> 16);
    destination[3] = static_cast<std::uint8_t>(value >> 24);
}

std::uint32_t GetU32(const std::uint8_t* source) {
    return static_cast<std::uint32_t>(source[0]) |
           (static_cast<std::uint32_t>(source[1]) << 8) |
           (static_cast<std::uint32_t>(source[2]) << 16) |
           (static_cast<std::uint32_t>(source[3]) << 24);
}

bool ParseUnsigned(const std::wstring& text, std::uint64_t* value) {
    if (!value || text.empty()) return false;
    std::uint64_t parsed = 0;
    for (const wchar_t ch : text) {
        if (ch < L'0' || ch > L'9') return false;
        if (parsed >
            ((std::numeric_limits<std::uint64_t>::max)() -
             static_cast<std::uint64_t>(ch - L'0')) /
                10) {
            return false;
        }
        parsed = parsed * 10 + static_cast<std::uint64_t>(ch - L'0');
    }
    *value = parsed;
    return true;
}

std::wstring Utf8ToWide(const std::string& text) {
    if (text.empty()) return {};
    const int required = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
        static_cast<int>(text.size()), nullptr, 0);
    if (required <= 0) return {};
    std::wstring wide(static_cast<std::size_t>(required), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                        static_cast<int>(text.size()), wide.data(), required);
    return wide;
}

void WriteStatusLine(HANDLE status, const std::wstring& line) {
    if (!status || status == INVALID_HANDLE_VALUE) return;
    const std::string bytes = WideToUtf8(SanitizeOneLine(line) + L"\r\n");
    DWORD offset = 0;
    while (offset < bytes.size()) {
        DWORD written = 0;
        const DWORD count = static_cast<DWORD>(bytes.size() - offset);
        if (!WriteFile(status, bytes.data() + offset, count, &written,
                       nullptr) ||
            written == 0) {
            break;
        }
        offset += written;
    }
}

std::wstring CreateConsoleFailure(const std::wstring& stage,
                                  const std::wstring& detail) {
    return stage + L"：" + detail;
}

bool ReadStatusPipe(HANDLE readHandle, std::string* output) {
    output->clear();
    char buffer[2048];
    for (;;) {
        DWORD read = 0;
        if (!ReadFile(readHandle, buffer, static_cast<DWORD>(sizeof(buffer)),
                      &read, nullptr)) {
            return GetLastError() == ERROR_BROKEN_PIPE;
        }
        if (read == 0) return true;
        if (output->size() + read > 16 * 1024) {
            output->append(buffer, read);
            return false;
        }
        output->append(buffer, read);
    }
}

bool ParseHelperStatus(const std::string& raw, PROCESS_INFORMATION* process,
                       std::wstring* error) {
    std::string line = raw;
    while (!line.empty() &&
           (line.back() == '\r' || line.back() == '\n' ||
            line.back() == ' ')) {
        line.pop_back();
    }
    const std::wstring wide = Utf8ToWide(line);
    if (wide.rfind(L"OK ", 0) == 0) {
        const std::wstring rest = wide.substr(3);
        const std::size_t separator = rest.find(L' ');
        if (separator == std::wstring::npos) {
            if (error) *error = L"控制台 helper 返回的进程信息不完整";
            return false;
        }
        std::uint64_t pid = 0;
        std::uint64_t rawHandle = 0;
        if (!ParseUnsigned(rest.substr(0, separator), &pid) ||
            !ParseUnsigned(rest.substr(separator + 1), &rawHandle) ||
            pid == 0 ||
            pid > (std::numeric_limits<std::uint32_t>::max)() ||
            rawHandle == 0) {
            if (error) *error = L"控制台 helper 返回的进程信息无效";
            return false;
        }
        *process = {};
        process->hProcess =
            reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(rawHandle));
        process->dwProcessId = static_cast<DWORD>(pid);
        return true;
    }
    if (wide.rfind(L"ERR ", 0) == 0) {
        if (error) *error = wide.substr(4);
        return false;
    }
    if (error) {
        *error = wide.empty() ? L"控制台 helper 没有返回状态"
                              : L"控制台 helper 返回了未知状态：" + wide;
    }
    return false;
}

bool OpenInheritableConsoleHandles(HANDLE* input, HANDLE* output,
                                    std::wstring* error) {
    SECURITY_ATTRIBUTES inherit{sizeof(inherit)};
    inherit.bInheritHandle = TRUE;
    *input = CreateFileW(L"CONIN$", GENERIC_READ | GENERIC_WRITE,
                         FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    *output = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE,
                          FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                          OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (*input == INVALID_HANDLE_VALUE || *output == INVALID_HANDLE_VALUE) {
        const DWORD code = GetLastError();
        if (error) {
            *error = CreateConsoleFailure(
                L"打开控制台标准句柄失败", FormatWin32Error(code));
        }
        if (*input != INVALID_HANDLE_VALUE) {
            CloseHandle(*input);
            *input = INVALID_HANDLE_VALUE;
        }
        if (*output != INVALID_HANDLE_VALUE) {
            CloseHandle(*output);
            *output = INVALID_HANDLE_VALUE;
        }
        return false;
    }
    return true;
}

bool ReadLineWithTimeout(HANDLE pipe, std::string* line, DWORD timeoutMs,
                         std::wstring* error) {
    line->clear();
    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    char buffer[1024];
    for (;;) {
        DWORD available = 0;
        if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr)) {
            const DWORD code = GetLastError();
            if (code == ERROR_BROKEN_PIPE) return !line->empty();
            if (error) {
                *error = CreateConsoleFailure(
                    L"读取控制台 relay 状态失败", FormatWin32Error(code));
            }
            return false;
        }
        if (available > 0) {
            DWORD read = 0;
            const DWORD request =
                (std::min)(available, static_cast<DWORD>(sizeof(buffer)));
            if (!ReadFile(pipe, buffer, request, &read, nullptr)) {
                const DWORD code = GetLastError();
                if (code == ERROR_BROKEN_PIPE) return !line->empty();
                if (error) {
                    *error = CreateConsoleFailure(
                        L"读取控制台 relay 状态失败",
                        FormatWin32Error(code));
                }
                return false;
            }
            line->append(buffer, read);
            if (line->find('\n') != std::string::npos) return true;
            if (line->size() > 16 * 1024) {
                if (error) *error = L"控制台 relay 状态过长";
                return false;
            }
        }
        if (GetTickCount64() >= deadline) {
            if (error) *error = L"等待控制台 relay 响应超时";
            return false;
        }
        Sleep(10);
    }
}

bool DuplicateTargetToService(HANDLE sourceProcess, HANDLE sourceHandle,
                              std::uint32_t servicePid,
                              std::uint64_t* remoteHandleValue,
                              std::wstring* error) {
    HANDLE localTarget = nullptr;
    if (!DuplicateHandle(sourceProcess, sourceHandle, GetCurrentProcess(),
                         &localTarget, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        if (error) {
            *error = CreateConsoleFailure(
                L"无法复制目标进程句柄到控制台 helper",
                FormatWin32Error(GetLastError()));
        }
        return false;
    }
    HANDLE service = nullptr;
    if (servicePid == GetCurrentProcessId()) {
        service = GetCurrentProcess();
    } else {
        service = OpenProcess(PROCESS_DUP_HANDLE, FALSE, servicePid);
    }
    HANDLE remote = nullptr;
    const bool duplicated =
        service && DuplicateHandle(GetCurrentProcess(), localTarget, service,
                                   &remote, 0, FALSE, DUPLICATE_SAME_ACCESS);
    const DWORD duplicateError = duplicated ? ERROR_SUCCESS : GetLastError();
    if (service && service != GetCurrentProcess()) CloseHandle(service);
    CloseHandle(localTarget);
    if (!duplicated || !remote) {
        if (error) {
            *error = CreateConsoleFailure(
                L"无法把目标进程句柄交给 ZBroker 服务",
                FormatWin32Error(duplicateError));
        }
        return false;
    }
    *remoteHandleValue =
        static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(remote));
    return true;
}

bool ParseRelayStatus(const std::string& raw, DWORD* targetPid,
                      std::uint64_t* targetHandle, std::wstring* error) {
    std::string line = raw;
    while (!line.empty() &&
           (line.back() == '\r' || line.back() == '\n' ||
            line.back() == ' ')) {
        line.pop_back();
    }
    const std::wstring wide = Utf8ToWide(line);
    if (wide.rfind(L"ERR ", 0) == 0) {
        if (error) *error = wide.substr(4);
        return false;
    }
    if (wide.rfind(L"OK ", 0) != 0) {
        if (error) *error = L"控制台 relay 返回了未知状态";
        return false;
    }
    const std::wstring rest = wide.substr(3);
    const std::size_t separator = rest.find(L' ');
    std::uint64_t pid = 0;
    std::uint64_t remote = 0;
    if (separator == std::wstring::npos ||
        !ParseUnsigned(rest.substr(0, separator), &pid) ||
        !ParseUnsigned(rest.substr(separator + 1), &remote) || pid == 0 ||
        pid > (std::numeric_limits<std::uint32_t>::max)() || remote == 0) {
        if (error) *error = L"控制台 relay 返回的进程信息无效";
        return false;
    }
    *targetPid = static_cast<DWORD>(pid);
    *targetHandle = remote;
    return true;
}

bool LaunchViaTokenRelay(PrivilegeLevel privilege,
                         const std::wstring& commandLine,
                         const std::wstring& workingDirectory,
                         std::uint32_t attachPid,
                         std::uint32_t servicePid, DWORD* targetPid,
                         std::uint64_t* remoteTargetHandle,
                         std::wstring* error) {
    const std::wstring self = GetModulePath();
    if (self.empty()) {
        if (error) *error = L"无法确定 ZBroker.exe 路径";
        return false;
    }
    const std::wstring relayLine =
        QuoteArgument(self) + L" --console-relay " +
        QuoteArgument(std::to_wstring(attachPid)) + L" " +
        QuoteArgument(workingDirectory) + L" " + QuoteArgument(commandLine);
    if (relayLine.size() >= 32767) {
        if (error) *error = L"控制台 relay 命令行超过 Windows 上限";
        return false;
    }

    SECURITY_ATTRIBUTES inherit{sizeof(inherit)};
    inherit.bInheritHandle = TRUE;
    HANDLE ackRead = nullptr;
    HANDLE ackWrite = nullptr;
    HANDLE statusRead = nullptr;
    HANDLE statusWrite = nullptr;
    if (!CreatePipe(&ackRead, &ackWrite, &inherit, 0) ||
        !CreatePipe(&statusRead, &statusWrite, &inherit, 0) ||
        !SetHandleInformation(ackWrite, HANDLE_FLAG_INHERIT, 0) ||
        !SetHandleInformation(statusRead, HANDLE_FLAG_INHERIT, 0)) {
        const DWORD code = GetLastError();
        if (ackRead) CloseHandle(ackRead);
        if (ackWrite) CloseHandle(ackWrite);
        if (statusRead) CloseHandle(statusRead);
        if (statusWrite) CloseHandle(statusWrite);
        if (error) {
            *error = CreateConsoleFailure(
                L"创建控制台 relay 管道失败", FormatWin32Error(code));
        }
        return false;
    }
    ProcessStdio relayStdio{ackRead, statusWrite, statusWrite};
    PROCESS_INFORMATION relay{};
    std::wstring relayError;
    const bool launched = LaunchProcessWithPrivilege(
        privilege, relayLine, workingDirectory, &relay, &relayError, true,
        &relayStdio, CREATE_NO_WINDOW);
    CloseHandle(ackRead);
    CloseHandle(statusWrite);
    if (!launched) {
        CloseHandle(ackWrite);
        CloseHandle(statusRead);
        if (error) {
            *error = CreateConsoleFailure(
                L"启动目标权限控制台 relay 失败", relayError);
        }
        return false;
    }

    std::string statusLine;
    std::wstring statusError;
    const bool gotStatus =
        ReadLineWithTimeout(statusRead, &statusLine, 20000, &statusError);
    DWORD pid = 0;
    std::uint64_t relayedHandle = 0;
    const bool parsed =
        gotStatus &&
        ParseRelayStatus(statusLine, &pid, &relayedHandle, &statusError);
    bool duplicated = false;
    if (parsed) {
        duplicated = DuplicateTargetToService(
            relay.hProcess,
            reinterpret_cast<HANDLE>(
                static_cast<std::uintptr_t>(relayedHandle)),
            servicePid, remoteTargetHandle, &statusError);
    }

    // Closing the acknowledgement pipe lets the relay release its own copy
    // of the target handle and exit; the service now owns its duplicate.
    CloseHandle(ackWrite);
    const DWORD relayWait = WaitForSingleObject(relay.hProcess, 3000);
    if (relayWait != WAIT_OBJECT_0) {
        TerminateProcess(relay.hProcess, 1);
        WaitForSingleObject(relay.hProcess, 1000);
    }
    CloseHandle(statusRead);
    if (relay.hThread) CloseHandle(relay.hThread);
    CloseHandle(relay.hProcess);
    if (!duplicated) {
        if (pid != 0) {
            HANDLE rollback =
                OpenProcess(PROCESS_TERMINATE, FALSE, pid);
            if (rollback) {
                TerminateProcess(rollback, 1);
                CloseHandle(rollback);
            }
        }
        if (error) {
            *error = statusError.empty()
                         ? L"控制台 relay 没有返回可用的目标进程"
                         : statusError;
        }
        return false;
    }
    *targetPid = pid;
    return true;
}

}  // namespace

bool WriteConsoleBridgeFrame(HANDLE pipe, ConsoleBridgeFrame type,
                             const std::uint8_t* data, std::size_t size) {
    if (!pipe || pipe == INVALID_HANDLE_VALUE || size > kBridgeMaxPayload ||
        (size != 0 && !data)) {
        return false;
    }
    std::uint8_t header[5]{};
    header[0] = static_cast<std::uint8_t>(type);
    PutU32(header + 1, static_cast<std::uint32_t>(size));
    auto writeAll = [&](const std::uint8_t* source, std::size_t bytes) {
        std::size_t offset = 0;
        while (offset < bytes) {
            DWORD written = 0;
            const DWORD chunk =
                static_cast<DWORD>((std::min)(bytes - offset,
                                              static_cast<std::size_t>(
                                                  kBridgeMaxPayload)));
            if (!WriteFile(pipe, source + offset, chunk, &written, nullptr) ||
                written == 0) {
                return false;
            }
            offset += written;
        }
        return true;
    };
    return writeAll(header, sizeof(header)) &&
           (size == 0 || writeAll(data, size));
}

bool ReadConsoleBridgeFrame(HANDLE pipe, ConsoleBridgeFrame* type,
                            std::vector<std::uint8_t>* payload) {
    if (!pipe || pipe == INVALID_HANDLE_VALUE || !type || !payload) {
        return false;
    }
    auto readAll = [&](std::uint8_t* destination, std::size_t bytes) {
        std::size_t offset = 0;
        while (offset < bytes) {
            DWORD read = 0;
            const DWORD chunk = static_cast<DWORD>((std::min)(
                bytes - offset,
                static_cast<std::size_t>(kBridgeMaxPayload)));
            if (!ReadFile(pipe, destination + offset, chunk, &read, nullptr) ||
                read == 0) {
                return false;
            }
            offset += read;
        }
        return true;
    };
    std::uint8_t header[5]{};
    if (!readAll(header, sizeof(header))) return false;
    const std::uint32_t size = GetU32(header + 1);
    if (size > kBridgeMaxPayload) return false;
    payload->resize(size);
    if (size != 0 && !readAll(payload->data(), size)) return false;
    *type = static_cast<ConsoleBridgeFrame>(header[0]);
    return true;
}

const wchar_t* ConsoleModeWireName(ConsoleMode mode) {
    switch (mode) {
        case ConsoleMode::None: return L"none";
        case ConsoleMode::Create: return L"create";
        case ConsoleMode::Attach: return L"attach";
        case ConsoleMode::CreateAndAttach: return L"create-attach";
        default: return L"none";
    }
}

bool ParseConsoleMode(std::wstring_view text, ConsoleMode* mode,
                      std::uint32_t* attachPid, std::wstring* error) {
    if (!mode) return false;
    if (attachPid) *attachPid = 0;
    if (text == L"create" || text == L"new") {
        *mode = ConsoleMode::Create;
        return true;
    }
    if (text == L"create-attach" || text == L"create+attach" ||
        text == L"new-attach" || text == L"new+attach") {
        *mode = ConsoleMode::CreateAndAttach;
        return true;
    }
    if (text.rfind(L"attach:", 0) == 0 || text.rfind(L"attach=", 0) == 0) {
        std::uint32_t pid = 0;
        if (!ParsePid(std::wstring(text.substr(7)), &pid)) {
            if (error) *error = L"控制台 attach 模式需要有效的目标 PID";
            return false;
        }
        *mode = ConsoleMode::Attach;
        if (attachPid) *attachPid = pid;
        return true;
    }
    if (text == L"none") {
        *mode = ConsoleMode::None;
        return true;
    }
    if (error) {
        *error =
            L"控制台模式只接受 create、attach:<PID> 或 create-attach";
    }
    return false;
}

std::wstring ConsoleModeRequestFlag(ConsoleMode mode,
                                    std::uint32_t attachPid) {
    switch (mode) {
        case ConsoleMode::Create:
            return L"console=create";
        case ConsoleMode::Attach:
            return L"console=attach:" + std::to_wstring(attachPid);
        case ConsoleMode::CreateAndAttach:
            return L"console=create-attach";
        default:
            return {};
    }
}

bool LaunchProcessInConsole(PrivilegeLevel privilege,
                            const std::wstring& commandLine,
                            const std::wstring& workingDirectory,
                            ConsoleMode mode, std::uint32_t attachPid,
                            PROCESS_INFORMATION* process,
                            std::wstring* error) {
    if (!process) return false;
    *process = {};
    if (mode == ConsoleMode::None) {
        if (error) *error = L"未指定控制台模式";
        return false;
    }
    if (mode == ConsoleMode::Attach && attachPid == 0) {
        if (error) *error = L"attach 模式需要目标控制台 PID";
        return false;
    }
    if (mode == ConsoleMode::Create) {
        return LaunchProcessWithPrivilege(
            privilege, commandLine, workingDirectory, process, error, true,
            nullptr, CREATE_NEW_CONSOLE);
    }

    const std::wstring self = GetModulePath();
    if (self.empty()) {
        if (error) *error = L"无法确定 ZBroker.exe 路径";
        return false;
    }
    std::wstring modeText = mode == ConsoleMode::Attach ? L"attach"
                                                         : L"create-attach";
    const std::wstring helperLine =
        QuoteArgument(self) + L" --console-helper " +
        QuoteArgument(modeText) + L" " +
        std::to_wstring(attachPid) + L" " +
        std::to_wstring(GetCurrentProcessId()) + L" " +
        QuoteArgument(PrivilegeWireName(privilege)) + L" " +
        QuoteArgument(workingDirectory) + L" " + QuoteArgument(commandLine);
    if (helperLine.size() >= 32767) {
        if (error) *error = L"控制台 helper 命令行超过 Windows 上限";
        return false;
    }

    SECURITY_ATTRIBUTES inherit{sizeof(inherit)};
    inherit.bInheritHandle = TRUE;
    HANDLE statusRead = nullptr;
    HANDLE statusWrite = nullptr;
    if (!CreatePipe(&statusRead, &statusWrite, &inherit, 0) ||
        !SetHandleInformation(statusRead, HANDLE_FLAG_INHERIT, 0)) {
        const DWORD code = GetLastError();
        if (statusRead) CloseHandle(statusRead);
        if (statusWrite) CloseHandle(statusWrite);
        if (error) {
            *error = CreateConsoleFailure(
                L"创建控制台 helper 状态管道失败", FormatWin32Error(code));
        }
        return false;
    }
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ,
                             FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (nul == INVALID_HANDLE_VALUE) {
        const DWORD code = GetLastError();
        CloseHandle(statusRead);
        CloseHandle(statusWrite);
        if (error) {
            *error = CreateConsoleFailure(
                L"打开控制台 helper 空输入失败", FormatWin32Error(code));
        }
        return false;
    }

    STARTUPINFOW startup{sizeof(startup)};
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = nul;
    startup.hStdOutput = statusWrite;
    startup.hStdError = statusWrite;
    PROCESS_INFORMATION helper{};
    std::vector<wchar_t> mutableLine(helperLine.begin(), helperLine.end());
    mutableLine.push_back(L'\0');
    const BOOL created = CreateProcessW(
        self.c_str(), mutableLine.data(), nullptr, nullptr, TRUE,
        DETACHED_PROCESS | CREATE_UNICODE_ENVIRONMENT, nullptr,
        workingDirectory.c_str(), &startup, &helper);
    const DWORD createError = created ? ERROR_SUCCESS : GetLastError();
    CloseHandle(nul);
    CloseHandle(statusWrite);
    if (!created) {
        CloseHandle(statusRead);
        if (error) {
            *error = CreateConsoleFailure(
                L"启动控制台 helper 失败", FormatWin32Error(createError));
        }
        return false;
    }

    const DWORD wait = WaitForSingleObject(helper.hProcess, 20000);
    if (wait != WAIT_OBJECT_0) {
        TerminateProcess(helper.hProcess, 1);
        WaitForSingleObject(helper.hProcess, 2000);
    }
    std::string statusBytes;
    const bool readOk = wait == WAIT_OBJECT_0 &&
                        ReadStatusPipe(statusRead, &statusBytes);
    CloseHandle(statusRead);
    CloseHandle(helper.hThread);
    CloseHandle(helper.hProcess);
    if (wait != WAIT_OBJECT_0) {
        if (error) *error = L"控制台 helper 启动超时";
        return false;
    }
    if (!readOk) {
        if (error) *error = L"读取控制台 helper 状态失败";
        return false;
    }
    if (!ParseHelperStatus(statusBytes, process, error)) return false;
    return true;
}

int RunConsoleHelper(const std::wstring& modeText, std::uint32_t attachPid,
                     std::uint32_t servicePid,
                     const std::wstring& privilegeText,
                     const std::wstring& workingDirectory,
                     const std::wstring& commandLine) {
    HANDLE status = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!status || status == INVALID_HANDLE_VALUE) return 2;
    SetHandleInformation(status, HANDLE_FLAG_INHERIT, 0);

    PrivilegeLevel privilege{};
    if (!ParsePrivilege(privilegeText, &privilege)) {
        WriteStatusLine(status, L"ERR 未知权限级别：" + privilegeText);
        return 2;
    }
    if (modeText == L"attach" && attachPid == 0) {
        WriteStatusLine(status, L"ERR attach 模式缺少目标 PID");
        return 2;
    }

    const bool attachExisting = modeText == L"attach";
    const bool createAttach =
        modeText == L"create-attach" || modeText == L"create+attach";
    if (!attachExisting && !createAttach) {
        WriteStatusLine(status, L"ERR 未知控制台 helper 模式：" + modeText);
        return 2;
    }

    if (privilege != PrivilegeLevel::Admin) {
        DWORD relayedPid = 0;
        std::uint64_t remoteHandle = 0;
        std::wstring relayError;
        if (!LaunchViaTokenRelay(
                privilege, commandLine, workingDirectory,
                attachExisting ? attachPid : 0, servicePid, &relayedPid,
                &remoteHandle, &relayError)) {
            WriteStatusLine(status, L"ERR " + relayError);
            return 7;
        }
        WriteStatusLine(
            status,
            L"OK " + std::to_wstring(relayedPid) + L" " +
                std::to_wstring(remoteHandle));
        return 0;
    }

    bool attached = false;
    if (attachExisting) {
        if (!AttachConsole(attachPid)) {
            const DWORD code = GetLastError();
            WriteStatusLine(
                status,
                L"ERR 附加到目标控制台失败：" + FormatWin32Error(code));
            return 3;
        }
        attached = true;
    } else {
        if (!AllocConsole()) {
            const DWORD code = GetLastError();
            WriteStatusLine(
                status,
                L"ERR 分配真实控制台失败：" + FormatWin32Error(code));
            return 3;
        }
        SetConsoleTitleW(L"ZBroker Console");
        attached = true;
    }

    HANDLE consoleInput = INVALID_HANDLE_VALUE;
    HANDLE consoleOutput = INVALID_HANDLE_VALUE;
    std::wstring handleError;
    if (!attached ||
        !OpenInheritableConsoleHandles(&consoleInput, &consoleOutput,
                                       &handleError)) {
        WriteStatusLine(status, L"ERR " + handleError);
        return 4;
    }

    ProcessStdio stdio{consoleInput, consoleOutput, consoleOutput};
    PROCESS_INFORMATION target{};
    std::wstring launchError;
    if (!LaunchProcessWithPrivilege(
            privilege, commandLine, workingDirectory, &target, &launchError,
            true, &stdio)) {
        WriteStatusLine(status,
                        L"ERR 在目标控制台启动进程失败：" + launchError);
        CloseHandle(consoleInput);
        CloseHandle(consoleOutput);
        return 5;
    }

    HANDLE service = nullptr;
    if (servicePid == GetCurrentProcessId()) {
        service = GetCurrentProcess();
    } else {
        service = OpenProcess(PROCESS_DUP_HANDLE, FALSE, servicePid);
    }
    HANDLE remoteHandle = nullptr;
    const bool duplicated =
        service &&
        DuplicateHandle(GetCurrentProcess(), target.hProcess, service,
                        &remoteHandle, 0, FALSE, DUPLICATE_SAME_ACCESS);
    const DWORD duplicateError = duplicated ? ERROR_SUCCESS : GetLastError();
    if (service && service != GetCurrentProcess()) CloseHandle(service);
    CloseHandle(consoleInput);
    CloseHandle(consoleOutput);
    CloseHandle(target.hThread);
    CloseHandle(target.hProcess);
    if (!duplicated || !remoteHandle) {
        const DWORD targetPid = target.dwProcessId;
        HANDLE rollback = OpenProcess(PROCESS_TERMINATE, FALSE, targetPid);
        if (rollback) {
            TerminateProcess(rollback, 1);
            CloseHandle(rollback);
        }
        WriteStatusLine(
            status,
            L"ERR 无法把目标进程句柄交给 ZBroker 服务：" +
                FormatWin32Error(duplicateError));
        return 6;
    }

    WriteStatusLine(
        status,
        L"OK " + std::to_wstring(target.dwProcessId) + L" " +
            std::to_wstring(
                static_cast<std::uint64_t>(
                    reinterpret_cast<std::uintptr_t>(remoteHandle))));
    return 0;
}

int RunConsoleRelay(std::uint32_t consoleHostPid,
                    const std::wstring& workingDirectory,
                    const std::wstring& commandLine) {
    HANDLE ack = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE status = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!ack || ack == INVALID_HANDLE_VALUE || !status ||
        status == INVALID_HANDLE_VALUE) {
        return 2;
    }
    SetHandleInformation(ack, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(status, HANDLE_FLAG_INHERIT, 0);

    // CreateProcessWithTokenW always starts console programs with their own
    // console unless CREATE_NO_WINDOW is used. Detach that hidden console
    // before either joining an existing console or allocating one under the
    // target token (so its console ACL matches that token).
    FreeConsole();
    if (consoleHostPid != 0) {
        if (!AttachConsole(consoleHostPid)) {
            WriteStatusLine(
                status,
                L"ERR relay 附加到目标控制台失败：" +
                    FormatWin32Error(GetLastError()));
            return 3;
        }
    } else {
        if (!AllocConsole()) {
            WriteStatusLine(
                status,
                L"ERR relay 分配目标控制台失败：" +
                    FormatWin32Error(GetLastError()));
            return 3;
        }
        SetConsoleTitleW(L"ZBroker Console");
    }
    HANDLE consoleInput = INVALID_HANDLE_VALUE;
    HANDLE consoleOutput = INVALID_HANDLE_VALUE;
    std::wstring handleError;
    if (!OpenInheritableConsoleHandles(&consoleInput, &consoleOutput,
                                       &handleError)) {
        WriteStatusLine(status, L"ERR " + handleError);
        return 4;
    }

    std::vector<wchar_t> mutableCommand(commandLine.begin(),
                                        commandLine.end());
    mutableCommand.push_back(L'\0');
    STARTUPINFOW startup{sizeof(startup)};
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = consoleInput;
    startup.hStdOutput = consoleOutput;
    startup.hStdError = consoleOutput;
    PROCESS_INFORMATION target{};
    if (!CreateProcessW(
            nullptr, mutableCommand.data(), nullptr, nullptr, TRUE,
            CREATE_UNICODE_ENVIRONMENT, nullptr, workingDirectory.c_str(),
            &startup, &target)) {
        const DWORD code = GetLastError();
        WriteStatusLine(
            status,
            L"ERR relay 启动目标进程失败：" + FormatWin32Error(code));
        CloseHandle(consoleInput);
        CloseHandle(consoleOutput);
        return 5;
    }
    if (target.hThread) CloseHandle(target.hThread);

    WriteStatusLine(
        status,
        L"OK " + std::to_wstring(target.dwProcessId) + L" " +
            std::to_wstring(
                static_cast<std::uint64_t>(
                    reinterpret_cast<std::uintptr_t>(target.hProcess))));

    char acknowledgement = 0;
    DWORD acknowledged = 0;
    ReadFile(ack, &acknowledgement, 1, &acknowledged, nullptr);
    CloseHandle(target.hProcess);
    CloseHandle(consoleInput);
    CloseHandle(consoleOutput);
    return 0;
}

namespace {

bool WriteAllConsoleWide(HANDLE output, const std::wstring& text) {
    std::size_t offset = 0;
    while (offset < text.size()) {
        DWORD written = 0;
        const DWORD chunk = static_cast<DWORD>((std::min)(
            text.size() - offset,
            static_cast<std::size_t>(8192)));
        if (!WriteConsoleW(output, text.data() + offset, chunk, &written,
                           nullptr) ||
            written == 0) {
            return false;
        }
        offset += written;
    }
    return true;
}

std::wstring DecodeConsoleBridgeOutput(
    TextEncoding encoding, std::vector<std::uint8_t>* pending, bool force) {
    if (pending->empty()) return {};
    const std::size_t originalSize = pending->size();
    std::size_t usable = originalSize;
    if (!force) {
        if (encoding == TextEncoding::Utf16LE) {
            usable -= usable % 2;
        } else if (encoding == TextEncoding::Utf8) {
            std::size_t tail = 0;
            while (tail < 3 && tail < originalSize &&
                   ((*pending)[originalSize - 1 - tail] & 0xC0) == 0x80) {
                ++tail;
            }
            if (tail < originalSize) {
                const std::uint8_t lead =
                    (*pending)[originalSize - 1 - tail];
                std::size_t expected = 1;
                if ((lead & 0xE0) == 0xC0) expected = 2;
                else if ((lead & 0xF0) == 0xE0) expected = 3;
                else if ((lead & 0xF8) == 0xF0) expected = 4;
                if (expected > tail + 1) usable -= tail + 1;
            }
        } else if (encoding == TextEncoding::Gbk ||
                   encoding == TextEncoding::Oem ||
                   encoding == TextEncoding::Ansi) {
            const UINT codePage = encoding == TextEncoding::Gbk
                                      ? 936u
                                      : encoding == TextEncoding::Oem
                                            ? GetOEMCP()
                                            : GetACP();
            if (IsDBCSLeadByteEx(codePage, pending->back())) usable -= 1;
        }
    }
    if (usable == 0) return {};
    std::vector<std::uint8_t> chunk(pending->begin(),
                                    pending->begin() +
                                        static_cast<std::ptrdiff_t>(usable));
    pending->erase(
        pending->begin(),
        pending->begin() + static_cast<std::ptrdiff_t>(usable));
    return DecodeTextBytes(chunk, encoding);
}

}  // namespace

int RunConsoleBridge(const std::wstring& encodingText) {
    HANDLE rawInput = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE rawOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!rawInput || rawInput == INVALID_HANDLE_VALUE || !rawOutput ||
        rawOutput == INVALID_HANDLE_VALUE) {
        return 2;
    }
    HANDLE bridgeInput = nullptr;
    HANDLE bridgeOutput = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), rawInput, GetCurrentProcess(),
                         &bridgeInput, 0, FALSE,
                         DUPLICATE_SAME_ACCESS) ||
        !DuplicateHandle(GetCurrentProcess(), rawOutput, GetCurrentProcess(),
                         &bridgeOutput, 0, FALSE,
                         DUPLICATE_SAME_ACCESS)) {
        if (bridgeInput) CloseHandle(bridgeInput);
        if (bridgeOutput) CloseHandle(bridgeOutput);
        return 2;
    }
    SetHandleInformation(bridgeInput, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(bridgeOutput, HANDLE_FLAG_INHERIT, 0);
    SetConsoleCtrlHandler(nullptr, TRUE);

    TextEncoding encoding = TextEncoding::Utf8;
    if (!ParseTextEncoding(encodingText, &encoding)) {
        const std::wstring message = L"未知控制台桥接编码：" + encodingText;
        WriteConsoleBridgeFrame(
            bridgeOutput, ConsoleBridgeFrame::Failure,
            reinterpret_cast<const std::uint8_t*>(message.data()),
            message.size() * sizeof(wchar_t));
        return 2;
    }

    FreeConsole();
    if (!AllocConsole()) {
        const std::wstring message =
            L"分配真实控制台失败：" + FormatWin32Error(GetLastError());
        WriteConsoleBridgeFrame(
            bridgeOutput, ConsoleBridgeFrame::Failure,
            reinterpret_cast<const std::uint8_t*>(message.data()),
            message.size() * sizeof(wchar_t));
        return 3;
    }
    // The bridge is an internal I/O host, not the task itself. A console control
    // event must not kill it while the target process is still attached.
    SetConsoleCtrlHandler(nullptr, TRUE);
    SetConsoleTitleW(L"ZBroker Console");

    HANDLE consoleInput = INVALID_HANDLE_VALUE;
    HANDLE consoleOutput = INVALID_HANDLE_VALUE;
    std::wstring handleError;
    if (!OpenInheritableConsoleHandles(&consoleInput, &consoleOutput,
                                       &handleError)) {
        WriteConsoleBridgeFrame(
            bridgeOutput, ConsoleBridgeFrame::Failure,
            reinterpret_cast<const std::uint8_t*>(handleError.data()),
            handleError.size() * sizeof(wchar_t));
        return 4;
    }
    DWORD outputMode = 0;
    if (GetConsoleMode(consoleOutput, &outputMode)) {
        SetConsoleMode(consoleOutput,
                       outputMode | ENABLE_PROCESSED_OUTPUT |
                           ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    }
    DWORD inputMode = 0;
    if (GetConsoleMode(consoleInput, &inputMode)) {
        inputMode |= ENABLE_PROCESSED_INPUT | ENABLE_LINE_INPUT |
                     ENABLE_ECHO_INPUT;
        SetConsoleMode(consoleInput, inputMode);
    }

    if (!WriteConsoleBridgeFrame(bridgeOutput,
                                 ConsoleBridgeFrame::Ready, nullptr, 0)) {
        return 5;
    }

    std::mutex echoMutex;
    std::deque<std::wstring> expectedEchoes;
    std::thread consoleInputThread([consoleInput, bridgeOutput, encoding,
                                    &echoMutex, &expectedEchoes] {
        std::vector<wchar_t> buffer(4096);
        for (;;) {
            DWORD read = 0;
            if (!ReadConsoleW(consoleInput, buffer.data(),
                              static_cast<DWORD>(buffer.size()), &read,
                              nullptr) ||
                read == 0) {
                break;
            }
            const std::wstring line(buffer.data(), read);
            std::wstring echoSignature = line;
            while (!echoSignature.empty() &&
                   (echoSignature.back() == L'\r' ||
                    echoSignature.back() == L'\n')) {
                echoSignature.pop_back();
            }
            {
                std::lock_guard<std::mutex> lock(echoMutex);
                expectedEchoes.push_back(std::move(echoSignature));
            }
            const std::vector<std::uint8_t> bytes =
                EncodeText(line, encoding);
            if (!bytes.empty() &&
                !WriteConsoleBridgeFrame(bridgeOutput,
                                         ConsoleBridgeFrame::Input,
                                         bytes.data(), bytes.size())) {
                break;
            }
        }
    });
    consoleInputThread.detach();

    std::wstring echoCandidate;
    auto emitStdout = [&](const std::wstring& text) {
        std::size_t position = 0;
        while (position < text.size()) {
            std::wstring expected;
            bool hasExpected = false;
            {
                std::lock_guard<std::mutex> lock(echoMutex);
                if (!expectedEchoes.empty()) {
                    expected = expectedEchoes.front();
                    hasExpected = true;
                }
            }
            if (!hasExpected) {
                if (!echoCandidate.empty()) {
                    WriteAllConsoleWide(consoleOutput, echoCandidate);
                    echoCandidate.clear();
                }
                WriteAllConsoleWide(consoleOutput,
                                    text.substr(position));
                return;
            }

            const wchar_t ch = text[position++];
            bool mismatch = false;
            if (echoCandidate.size() < expected.size()) {
                if (ch != expected[echoCandidate.size()]) {
                    mismatch = true;
                } else {
                    echoCandidate.push_back(ch);
                }
            } else if (echoCandidate == expected) {
                if (ch == L'\r' || ch == L'\n') {
                    echoCandidate.push_back(ch);
                } else {
                    mismatch = true;
                }
            } else if (echoCandidate == expected + L"\r") {
                if (ch == L'\n') {
                    echoCandidate.push_back(ch);
                } else {
                    mismatch = true;
                }
            } else {
                mismatch = true;
            }

            if (!mismatch && !echoCandidate.empty() &&
                echoCandidate.back() == L'\n') {
                std::lock_guard<std::mutex> lock(echoMutex);
                if (!expectedEchoes.empty()) expectedEchoes.pop_front();
                echoCandidate.clear();
            } else if (mismatch) {
                echoCandidate.push_back(ch);
                {
                    std::lock_guard<std::mutex> lock(echoMutex);
                    if (!expectedEchoes.empty()) expectedEchoes.pop_front();
                }
                WriteAllConsoleWide(consoleOutput, echoCandidate);
                echoCandidate.clear();
            }
        }
    };

    std::vector<std::uint8_t> pendingStdout;
    std::vector<std::uint8_t> pendingStderr;
    for (;;) {
        ConsoleBridgeFrame frame{};
        std::vector<std::uint8_t> payload;
        if (!ReadConsoleBridgeFrame(bridgeInput, &frame, &payload)) break;
        if (frame == ConsoleBridgeFrame::Shutdown) {
            break;
        } else if (frame == ConsoleBridgeFrame::Output) {
            pendingStdout.insert(pendingStdout.end(), payload.begin(),
                                 payload.end());
            const std::wstring text =
                DecodeConsoleBridgeOutput(encoding, &pendingStdout, false);
            if (!text.empty()) emitStdout(text);
        } else if (frame == ConsoleBridgeFrame::Error) {
            pendingStderr.insert(pendingStderr.end(), payload.begin(),
                                 payload.end());
            const std::wstring text =
                DecodeConsoleBridgeOutput(encoding, &pendingStderr, false);
            if (!text.empty()) WriteAllConsoleWide(consoleOutput, text);
        }
    }
    const std::wstring finalStdout =
        DecodeConsoleBridgeOutput(encoding, &pendingStdout, true);
    if (!finalStdout.empty()) emitStdout(finalStdout);
    if (!echoCandidate.empty()) {
        WriteAllConsoleWide(consoleOutput, echoCandidate);
    }
    const std::wstring finalStderr =
        DecodeConsoleBridgeOutput(encoding, &pendingStderr, true);
    if (!finalStderr.empty()) {
        WriteAllConsoleWide(consoleOutput, finalStderr);
    }
    return 0;
}

}  // namespace zb
