#include "pch.h"
#include "BrokerApp.h"
#include "BrokerClient.h"

#include <string>
#include <vector>

namespace {

std::vector<std::wstring> Arguments() {
    int count = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!argv) return {};
    std::vector<std::wstring> result;
    for (int i = 1; i < count; ++i) result.emplace_back(argv[i]);
    LocalFree(argv);
    return result;
}

bool Has(const std::vector<std::wstring>& args, const wchar_t* value) {
    for (const auto& arg : args)
        if (_wcsicmp(arg.c_str(), value) == 0) return true;
    return false;
}

std::wstring ValueOf(const std::vector<std::wstring>& args,
                     const wchar_t* prefix) {
    const std::wstring p = prefix;
    for (const auto& arg : args) {
        if (arg.rfind(p, 0) == 0) return arg.substr(p.size());
    }
    return {};
}

std::string Utf8(const std::wstring& text) {
    if (text.empty()) return {};
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, text.data(),
                                          static_cast<int>(text.size()),
                                          nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) return {};
    std::string out(static_cast<size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        out.data(), bytes, nullptr, nullptr);
    return out;
}

std::wstring JsonEscape(std::wstring text) {
    std::wstring out;
    for (wchar_t c : text) {
        if (c == L'\\' || c == L'"') out.push_back(L'\\');
        if (c == L'\r' || c == L'\n') {
            out += L"\\n";
        } else {
            out.push_back(c);
        }
    }
    return out;
}

int ClientMain(const std::vector<std::wstring>& args) {
    AttachConsole(ATTACH_PARENT_PROCESS);
    const std::wstring command = ValueOf(args, L"--client=").empty()
        ? (args.size() >= 2 && args[0] == L"--client" ? args[1] : std::wstring())
        : ValueOf(args, L"--client=");

    bool ok = false;
    std::wstring message;
    std::wstring error;
    if (command == L"ensure") {
        ok = ze::broker::EnsureBroker(&error);
        if (ok) ok = ze::broker::PingBroker(&message, &error);
    } else if (command == L"ping") {
        ok = ze::broker::PingBroker(&message, &error);
    } else if (command == L"kill") {
        const std::wstring pidText = ValueOf(args, L"--pid=");
        const DWORD pid = pidText.empty() ? 0 : static_cast<DWORD>(_wtoi(pidText.c_str()));
        if (pid == 0) {
            error = L"缺少 --pid=<进程ID>";
        } else {
            ok = ze::broker::KillProcessViaBroker(pid, &error);
            if (ok) message = L"已结束 PID " + std::to_wstring(pid);
        }
    } else {
        error = L"用法：ZBroker.exe --client ping | ensure | kill --pid=<pid>";
    }

    const std::wstring result =
        std::wstring(L"{\"ok\":") + (ok ? L"true" : L"false") +
        L",\"message\":\"" + JsonEscape(ok ? message : error) + L"\"}\r\n";
    const std::string bytes = Utf8(result);
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    if (output && output != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(output, bytes.data(), static_cast<DWORD>(bytes.size()),
                  &written, nullptr);
    }
    return ok ? 0 : 1;
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int) {
    const auto args = Arguments();
    if (Has(args, L"--client") || !ValueOf(args, L"--client=").empty())
        return ClientMain(args);
    return ze::broker::RunBrokerMode();
}
