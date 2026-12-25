#include "BrokerClient.h"

#include "BrokerProtocol.h"
#include "platform/PathUtil.h"

#include <shellapi.h>
#include <windows.h>

namespace ze::broker {

namespace {

std::wstring LoadToken() {
    DWORD type = 0;
    DWORD bytes = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, kRegistryKey, kTokenValue,
                     RRF_RT_REG_SZ, &type, nullptr, &bytes) != ERROR_SUCCESS ||
        bytes < sizeof(wchar_t)) {
        return {};
    }
    std::wstring token(bytes / sizeof(wchar_t), L'\0');
    if (RegGetValueW(HKEY_CURRENT_USER, kRegistryKey, kTokenValue,
                     RRF_RT_REG_SZ, &type, token.data(), &bytes) != ERROR_SUCCESS) {
        return {};
    }
    while (!token.empty() && token.back() == L'\0') token.pop_back();
    return token;
}

bool CallBroker(Command command, const std::vector<std::wstring>& arguments,
                std::vector<std::wstring>* reply, std::wstring* error) {
    const std::wstring token = LoadToken();
    if (token.empty()) {
        if (error) *error = L"管理员服务尚未完成初始化";
        return false;
    }

    HANDLE pipe = CreateFileW(kPipeName, GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                              OPEN_EXISTING, 0, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) {
        if (error) *error = L"管理员服务未运行或连接失败：" +
                            platform::FormatWin32Error(GetLastError());
        return false;
    }

    DWORD mode = PIPE_READMODE_MESSAGE;
    SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr);

    std::vector<std::wstring> args;
    args.reserve(arguments.size() + 1);
    args.push_back(token);
    args.insert(args.end(), arguments.begin(), arguments.end());
    const auto frame = Encode(command, args);
    DWORD written = 0;
    if (!WriteFile(pipe, frame.data(), static_cast<DWORD>(frame.size()),
                   &written, nullptr)) {
        if (error) *error = L"写入管理员服务管道失败：" +
                            platform::FormatWin32Error(GetLastError());
        CloseHandle(pipe);
        return false;
    }

    std::vector<char> buffer(kMaxPayloadBytes + 8);
    DWORD read = 0;
    if (!ReadFile(pipe, buffer.data(), static_cast<DWORD>(buffer.size()),
                  &read, nullptr)) {
        if (error) *error = L"读取管理员服务响应失败：" +
                            platform::FormatWin32Error(GetLastError());
        CloseHandle(pipe);
        return false;
    }
    CloseHandle(pipe);

    Command replyType{};
    std::vector<std::wstring> response;
    if (!Decode(buffer.data(), read, &replyType, &response) || response.empty()) {
        if (error) *error = L"管理员服务响应格式错误";
        return false;
    }
    const bool ok = response[0] == L"1";
    if (reply) *reply = std::move(response);
    if (!ok && error) {
        *error = response.size() > 1 ? response[1] : L"管理员服务拒绝请求";
    }
    return ok;
}

} // namespace

bool BrokerAlive() {
    return WaitNamedPipeW(kPipeName, 0) != FALSE;
}

bool EnsureBroker(std::wstring* error) {
    if (BrokerAlive()) return true;

    wchar_t self[MAX_PATH]{};
    if (!GetModuleFileNameW(nullptr, self, MAX_PATH)) {
        if (error) *error = L"无法获取 ZBroker 路径";
        return false;
    }

    std::wstring serviceExe = self;
    const std::size_t slash = serviceExe.find_last_of(L"\\/");
    if (slash != std::wstring::npos)
        serviceExe = serviceExe.substr(0, slash + 1) + L"ZBroker.exe";

    SHELLEXECUTEINFOW sei{ sizeof(sei) };
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"runas";
    sei.lpFile = serviceExe.c_str();
    sei.lpParameters = L"--service";
    sei.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&sei)) {
        if (error) {
            *error = GetLastError() == ERROR_CANCELLED
                ? L"用户取消了管理员服务授权"
                : L"无法启动管理员服务：" +
                  platform::FormatWin32Error(GetLastError());
        }
        return false;
    }
    if (sei.hProcess) CloseHandle(sei.hProcess);

    for (int i = 0; i < 120; ++i) {
        if (BrokerAlive() && !LoadToken().empty()) return true;
        Sleep(100);
    }
    if (error) *error = L"等待管理员服务就绪超时";
    return false;
}

bool PingBroker(std::wstring* detail, std::wstring* error) {
    std::vector<std::wstring> reply;
    if (!CallBroker(Command::Ping, {}, &reply, error)) return false;
    if (detail) {
        *detail = reply.size() > 2 ? reply[2] : L"管理员服务运行中";
    }
    return true;
}

bool KillProcessViaBroker(std::uint32_t pid, std::wstring* error) {
    if (pid == 0 || pid == 4) {
        if (error) *error = L"拒绝结束系统 PID";
        return false;
    }
    std::vector<std::wstring> reply;
    return CallBroker(Command::KillProcess, { std::to_wstring(pid) },
                      &reply, error);
}

bool RunProcessViaBroker(const std::wstring& commandLine, std::wstring* message,
                         std::wstring* error) {
    if (commandLine.empty()) {
        if (error) *error = L"命令行不能为空";
        return false;
    }
    std::vector<std::wstring> reply;
    if (!CallBroker(Command::RunProcess, { commandLine }, &reply, error))
        return false;
    if (message) *message = reply.size() > 1 ? reply[1] : L"命令已执行";
    return true;
}

} // namespace ze::broker
