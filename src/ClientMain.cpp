#include "BrokerClient.h"

#include <windows.h>

#include <string>

namespace {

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
        if (c == L'\r' || c == L'\n') out += L"\\n";
        else out.push_back(c);
    }
    return out;
}

std::wstring QuoteArg(const std::wstring& value) {
    if (value.find_first_of(L" \t\"") == std::wstring::npos) return value;
    std::wstring out = L"\"";
    for (wchar_t c : value) {
        if (c == L'"') out.push_back(L'\\');
        out.push_back(c);
    }
    out.push_back(L'"');
    return out;
}

int WriteResult(bool ok, const std::wstring& message) {
    const std::wstring text =
        std::wstring(L"{\"ok\":") + (ok ? L"true" : L"false") +
        L",\"message\":\"" + JsonEscape(message) + L"\"}\r\n";
    const std::string bytes = Utf8(text);
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    if (output && output != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(output, bytes.data(), static_cast<DWORD>(bytes.size()),
                  &written, nullptr);
    }
    return ok ? 0 : 1;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    using namespace ze::broker;
    if (argc < 2)
        return WriteResult(false, L"用法：ZBrokerClient.exe ping | ensure | kill --pid=<pid>");

    const std::wstring command = argv[1];
    std::wstring message;
    std::wstring error;
    if (command == L"ensure") {
        bool ok = EnsureBroker(&error);
        if (ok) ok = PingBroker(&message, &error);
        return WriteResult(ok, ok ? message : error);
    }
    if (command == L"ping") {
        const bool ok = PingBroker(&message, &error);
        return WriteResult(ok, ok ? message : error);
    }
    if (command == L"kill") {
        DWORD pid = 0;
        for (int i = 2; i < argc; ++i) {
            const std::wstring arg = argv[i];
            if (arg.rfind(L"--pid=", 0) == 0)
                pid = static_cast<DWORD>(_wtoi(arg.c_str() + 6));
        }
        if (pid == 0) return WriteResult(false, L"缺少 --pid=<进程ID>");
        const bool ok = KillProcessViaBroker(pid, &error);
        return WriteResult(ok, ok ? L"已结束 PID " + std::to_wstring(pid) : error);
    }
    if (command == L"run") {
        std::wstring commandLine;
        int first = 2;
        if (argc > 2 && std::wstring(argv[2]) == L"--") ++first;
        if (first < argc && argc == first + 1) {
            // The caller supplied one already-formed command line. Preserve it
            // byte-for-byte and let CreateProcessW parse argv[0].
            commandLine = argv[first];
        } else {
            for (int i = first; i < argc; ++i) {
                if (!commandLine.empty()) commandLine.push_back(L' ');
                commandLine += QuoteArg(argv[i]);
            }
        }
        if (commandLine.empty())
            return WriteResult(false, L"用法：ZBrokerClient.exe run -- <command line>");
        const bool ok = RunProcessViaBroker(commandLine, &message, &error);
        return WriteResult(ok, ok ? message : error);
    }
    return WriteResult(false, L"未知命令：" + command);
}
