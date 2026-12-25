#include "BrokerClient.h"

#include "Common.h"
#include "Security.h"

#include <shellapi.h>

#include <vector>

namespace zb {
namespace {

bool QueryCurrentDirectory(std::wstring* directory, std::wstring* error) {
    std::vector<wchar_t> buffer(512);
    for (;;) {
        const DWORD length = GetCurrentDirectoryW(
            static_cast<DWORD>(buffer.size()), buffer.data());
        if (length == 0) {
            if (error) {
                *error = L"无法读取当前目录：" +
                         FormatWin32Error(GetLastError());
            }
            return false;
        }
        if (length < buffer.size()) {
            directory->assign(buffer.data(), length);
            return true;
        }
        if (length >= 32768) {
            if (error) *error = L"当前目录路径过长";
            return false;
        }
        buffer.resize(length + 1);
    }
}

}  // namespace

bool InvokeBroker(Command command, const std::vector<std::wstring>& arguments,
                  Reply* reply, std::wstring* error) {
    if (!reply) return false;
    const std::wstring token = LoadToken();
    if (token.empty()) {
        if (error) *error = L"管理员服务尚未完成初始化";
        return false;
    }

    HANDLE pipe = INVALID_HANDLE_VALUE;
    DWORD openError = ERROR_FILE_NOT_FOUND;
    for (int attempt = 0; attempt < 3; ++attempt) {
        pipe = CreateFileW(ActiveInstance().pipeName.c_str(),
                           GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                           OPEN_EXISTING, 0, nullptr);
        if (pipe != INVALID_HANDLE_VALUE) break;
        openError = GetLastError();
        if (openError != ERROR_PIPE_BUSY) break;
        if (!WaitNamedPipeW(ActiveInstance().pipeName.c_str(), 2000)) {
            openError = GetLastError();
        }
    }
    if (pipe == INVALID_HANDLE_VALUE) {
        if (error) {
            *error = (openError == ERROR_FILE_NOT_FOUND ||
                      openError == ERROR_PATH_NOT_FOUND)
                         ? L"管理员服务未运行"
                         : L"连接管理员服务失败：" +
                               FormatWin32Error(openError);
        }
        return false;
    }

    DWORD mode = PIPE_READMODE_MESSAGE;
    if (!SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr)) {
        const DWORD code = GetLastError();
        CloseHandle(pipe);
        if (error) {
            *error = L"设置管道消息模式失败：" + FormatWin32Error(code);
        }
        return false;
    }

    Message request;
    request.command = command;
    request.arguments.reserve(arguments.size() + 1);
    request.arguments.push_back(token);
    request.arguments.insert(request.arguments.end(), arguments.begin(),
                             arguments.end());
    std::vector<std::uint8_t> frame;
    std::wstring codecError;
    if (!EncodeMessage(request, &frame, &codecError)) {
        CloseHandle(pipe);
        if (error) *error = codecError;
        return false;
    }

    DWORD written = 0;
    const BOOL writeOk =
        WriteFile(pipe, frame.data(), static_cast<DWORD>(frame.size()),
                  &written, nullptr);
    const DWORD writeError = writeOk ? ERROR_SUCCESS : GetLastError();
    if (!writeOk || written != frame.size()) {
        CloseHandle(pipe);
        if (error) {
            *error = L"写入管理员服务失败：" +
                     FormatWin32Error(writeOk ? ERROR_WRITE_FAULT : writeError);
        }
        return false;
    }

    std::vector<std::uint8_t> response(kMaxFrameBytes);
    DWORD received = 0;
    const BOOL readOk =
        ReadFile(pipe, response.data(), static_cast<DWORD>(response.size()),
                 &received, nullptr);
    const DWORD readError = readOk ? ERROR_SUCCESS : GetLastError();
    CloseHandle(pipe);
    if (!readOk) {
        if (error) {
            *error = L"读取管理员服务响应失败：" +
                     FormatWin32Error(readError);
        }
        return false;
    }

    std::optional<Command> echoed;
    std::wstring decodeError;
    if (!DecodeReply(response.data(), received, reply, &echoed,
                     &decodeError)) {
        if (error) *error = decodeError;
        return false;
    }
    if (!echoed || *echoed != command) {
        if (error) *error = L"管理员服务响应与原命令不一致";
        return false;
    }
    return true;
}

bool PingBroker(Reply* reply, std::wstring* error) {
    return InvokeBroker(Command::Ping, {}, reply, error);
}

bool EnsureBroker(Reply* reply, std::wstring* error) {
    std::wstring lastError;
    if (PingBroker(reply, &lastError) && reply->ok) return true;

    HANDLE existing = OpenMutexW(SYNCHRONIZE, FALSE,
                                 ActiveInstance().singletonName.c_str());
    if (existing) {
        CloseHandle(existing);
        for (int attempt = 0; attempt < 100; ++attempt) {
            if (PingBroker(reply, &lastError) && reply->ok) return true;
            Sleep(100);
        }
        if (error) {
            *error = L"管理员服务进程存在，但未能在 10 秒内就绪：" +
                     lastError;
        }
        return false;
    }

    const std::wstring self = GetModulePath();
    if (self.empty()) {
        if (error) *error = L"无法确定 ZBroker.exe 路径";
        return false;
    }

    SHELLEXECUTEINFOW execute{sizeof(execute)};
    execute.fMask = SEE_MASK_NOCLOSEPROCESS;
    execute.lpVerb = L"runas";
    execute.lpFile = self.c_str();
    std::wstring parameters = L"--service --hidden-console";
    if (!ActiveInstance().IsDefault()) {
        parameters += L" --instance=" + ActiveInstance().id;
    }
    execute.lpParameters = parameters.c_str();
    execute.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&execute)) {
        const DWORD code = GetLastError();
        if (error) {
            *error = code == ERROR_CANCELLED
                         ? L"用户取消了管理员服务授权"
                         : L"无法启动管理员服务：" +
                               FormatWin32Error(code);
        }
        return false;
    }
    if (execute.hProcess) CloseHandle(execute.hProcess);

    for (int attempt = 0; attempt < 300; ++attempt) {
        if (PingBroker(reply, &lastError) && reply->ok) return true;
        Sleep(100);
    }
    if (error) {
        *error = L"等待管理员服务就绪超时：" + lastError;
    }
    return false;
}

bool KillProcessViaBroker(std::uint32_t pid, Reply* reply,
                          std::wstring* error) {
    return InvokeBroker(Command::KillProcess, {std::to_wstring(pid)}, reply,
                        error);
}

bool RunProcessViaBroker(const std::wstring& commandLine, Reply* reply,
                         std::wstring* error) {
    return RunProcessViaBroker(commandLine, PrivilegeLevel::Admin, reply,
                               error);
}

bool RunProcessViaBroker(const std::wstring& commandLine,
                         PrivilegeLevel privilege, Reply* reply,
                         std::wstring* error,
                         const std::wstring& workingDirectory) {
    return RunProcessViaBroker(commandLine, privilege, RunOptions{}, reply,
                               error, workingDirectory);
}

bool RunProcessViaBroker(const std::wstring& commandLine,
                         PrivilegeLevel privilege, const RunOptions& options,
                         Reply* reply, std::wstring* error,
                         const std::wstring& workingDirectory) {
    std::wstring directory;
    if (workingDirectory.empty()) {
        if (!QueryCurrentDirectory(&directory, error)) return false;
    } else {
        directory = workingDirectory;
    }
    std::wstring flags;
    if (options.capture) flags += L"capture";
    if (options.console) {
        if (!flags.empty()) flags.push_back(L',');
        flags += L"console";
    }
    return InvokeBroker(
        Command::RunProcess,
        {PrivilegeWireName(privilege), flags, commandLine, directory}, reply,
        error);
}

}  // namespace zb
