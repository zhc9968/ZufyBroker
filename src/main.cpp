#include "BrokerClient.h"
#include "BrokerService.h"
#include "BrokerWindow.h"
#include "Cli.h"
#include "Common.h"
#include "ConsoleHost.h"
#include "McpServer.h"
#include "MiniJson.h"
#include "Protocol.h"
#include "SystemOperations.h"

#include <shellapi.h>
#include <windows.h>

#include <optional>
#include <string>
#include <vector>

namespace {

bool ParseUnsignedPid(const std::wstring& text, std::uint32_t* value) {
    if (!value || text.empty()) return false;
    std::uint64_t parsed = 0;
    for (const wchar_t ch : text) {
        if (ch < L'0' || ch > L'9') return false;
        parsed = parsed * 10 + static_cast<unsigned>(ch - L'0');
        if (parsed > 0xFFFFFFFFull) return false;
    }
    *value = static_cast<std::uint32_t>(parsed);
    return true;
}

void WriteConsoleText(const std::wstring& text) {
    if (text.empty()) return;
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!output || output == INVALID_HANDLE_VALUE) return;

    DWORD mode = 0;
    if (GetConsoleMode(output, &mode)) {
        DWORD written = 0;
        WriteConsoleW(output, text.data(), static_cast<DWORD>(text.size()),
                      &written, nullptr);
        return;
    }

    const std::string bytes = zb::WideToUtf8(text);
    DWORD written = 0;
    WriteFile(output, bytes.data(), static_cast<DWORD>(bytes.size()), &written,
              nullptr);
}

std::wstring JsonMessage(bool ok, const std::wstring& message,
                         const std::wstring& code,
                         const zb::Reply* reply = nullptr) {
    std::wstring json = L"{\"ok\":";
    json += ok ? L"true" : L"false";
    json += L",\"code\":\"";
    json += zb::JsonEscape(code.empty() ? (ok ? L"OK" : L"ERROR") : code);
    json += L"\",\"message\":\"";
    json += zb::JsonEscape(message);
    json += L"\"";
    if (reply && reply->pid) {
        json += L",\"pid\":" + std::to_wstring(*reply->pid);
    }
    if (reply && reply->exitCode) {
        json += L",\"exitCode\":" + std::to_wstring(*reply->exitCode);
    }
    if (reply && reply->taskId) {
        json += L",\"taskId\":" + std::to_wstring(*reply->taskId);
    }
    if (reply && !reply->privilege.empty()) {
        json += L",\"privilege\":\"" + zb::JsonEscape(reply->privilege) + L"\"";
    }
    if (reply && reply->captureRequested) {
        json += L",\"stdout\":\"" + zb::JsonEscape(reply->stdoutText) + L"\"";
        json += L",\"stderr\":\"" + zb::JsonEscape(reply->stderrText) + L"\"";
    }
    if (reply && !reply->taskData.empty()) {
        zb::json::Value data;
        std::wstring parseError;
        if (zb::json::Parse(reply->taskData, &data, &parseError)) {
            json += L",\"data\":" + zb::json::Stringify(data);
        } else {
            json += L",\"dataText\":\"" +
                    zb::JsonEscape(reply->taskData) + L"\"";
        }
    }
    json += L"}\r\n";
    return json;
}

int WriteReply(const zb::Reply& reply) {
    WriteConsoleText(JsonMessage(reply.ok, reply.message, reply.code, &reply));
    return reply.ok ? 0 : 1;
}

int WriteFailure(const std::wstring& message,
                 const std::wstring& code = L"CLIENT_ERROR") {
    WriteConsoleText(JsonMessage(false, message, code));
    return 1;
}

bool ReadBoundedStream(HANDLE input, std::size_t limit, std::string* bytes) {
    bytes->clear();
    if (!input || input == INVALID_HANDLE_VALUE) return false;
    char buffer[8192];
    for (;;) {
        DWORD read = 0;
        if (!ReadFile(input, buffer, sizeof(buffer), &read, nullptr)) {
            return GetLastError() == ERROR_BROKEN_PIPE;
        }
        if (read == 0) return true;
        if (bytes->size() + read > limit) return false;
        bytes->append(buffer, read);
    }
}

bool ReadParamsFile(const std::wstring& path, std::size_t limit,
                    std::string* bytes) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    const bool ok = ReadBoundedStream(file, limit, bytes);
    CloseHandle(file);
    return ok;
}

bool LaunchElevatedService(bool hideOwnedConsole) {
    if (hideOwnedConsole) {
        DWORD processes[4]{};
        if (GetConsoleProcessList(processes, 4) == 1) {
            if (HWND console = GetConsoleWindow()) {
                ShowWindowAsync(console, SW_HIDE);
            }
        }
    }

    const std::wstring self = zb::GetModulePath();
    if (self.empty()) {
        MessageBoxW(nullptr, L"无法确定 ZBroker.exe 的路径。",
                    L"ZBroker 启动失败", MB_OK | MB_ICONERROR);
        return false;
    }

    SHELLEXECUTEINFOW execute{sizeof(execute)};
    execute.fMask = SEE_MASK_NOCLOSEPROCESS;
    execute.lpVerb = L"runas";
    execute.lpFile = self.c_str();
    execute.lpParameters = L"--service --hidden-console";
    execute.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&execute)) {
        const DWORD error = GetLastError();
        const std::wstring message =
            error == ERROR_CANCELLED
                ? L"用户取消了管理员服务授权。"
                : L"无法以管理员身份启动服务：" +
                      zb::FormatWin32Error(error);
        MessageBoxW(nullptr, message.c_str(), L"ZBroker 启动失败",
                    MB_OK | MB_ICONERROR);
        return false;
    }
    if (execute.hProcess) CloseHandle(execute.hProcess);
    return true;
}

int RunService(bool hideOwnedConsole) {
    if (!zb::IsElevated()) {
        return LaunchElevatedService(hideOwnedConsole) ? 0 : 1;
    }

    FreeConsole();

    HANDLE singleton = CreateMutexW(
        nullptr, TRUE, zb::ActiveInstance().singletonName.c_str());
    const DWORD singletonError = GetLastError();
    if (!singleton) {
        const std::wstring message =
            L"无法创建服务单例对象：" + zb::FormatWin32Error(singletonError);
        MessageBoxW(nullptr, message.c_str(), L"ZBroker 启动失败",
                    MB_OK | MB_ICONERROR);
        return 1;
    }
    if (singletonError == ERROR_ALREADY_EXISTS) {
        CloseHandle(singleton);
        return 0;
    }

    zb::BrokerService service(
        zb::AuditPathForInstance(zb::ActiveInstance().id));
    std::wstring error;
    if (!service.Start(&error)) {
        MessageBoxW(nullptr, error.c_str(), L"ZBroker 启动失败",
                    MB_OK | MB_ICONERROR);
        if (singleton) CloseHandle(singleton);
        return 1;
    }

    int result = 0;
    {
        zb::BrokerWindow window(service);
        if (window.Start()) {
            window.Run();
        } else {
            result = 1;
            service.RequestStop();
            service.WaitForStop(5000);
        }
    }

    service.RequestStop();
    service.WaitForStop(5000);
    if (singleton) CloseHandle(singleton);
    return result;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    using namespace zb;
    std::vector<std::wstring> arguments;
    arguments.reserve(argc > 1 ? static_cast<std::size_t>(argc - 1) : 0);
    for (int index = 1; index < argc; ++index) {
        arguments.emplace_back(argv[index]);
    }
    if (!arguments.empty() && arguments[0] == L"--system-op") {
        if (arguments.size() != 2 || arguments[1].empty()) return 2;
        return RunSystemOperationHelper(arguments[1]);
    }
    if (!arguments.empty() && arguments[0] == L"--console-helper") {
        if (arguments.size() != 7) {
            WriteFailure(L"控制台 helper 参数数量无效",
                         L"INVALID_HELPER_ARGUMENTS");
            return 1;
        }
        std::uint32_t attachPid = 0;
        std::uint32_t servicePid = 0;
        if (!ParseUnsignedPid(arguments[2], &attachPid) ||
            !ParsePid(arguments[3], &servicePid)) {
            WriteFailure(L"控制台 helper 的 PID 无效",
                         L"INVALID_HELPER_ARGUMENTS");
            return 1;
        }
        return RunConsoleHelper(arguments[1], attachPid, servicePid,
                                arguments[4], arguments[5], arguments[6]);
    }
    if (!arguments.empty() && arguments[0] == L"--console-relay") {
        std::uint32_t consoleHostPid = 0;
        if (arguments.size() != 4 ||
            !ParseUnsignedPid(arguments[1], &consoleHostPid)) {
            WriteFailure(L"控制台 relay 参数无效",
                         L"INVALID_RELAY_ARGUMENTS");
            return 1;
        }
        return RunConsoleRelay(consoleHostPid, arguments[2], arguments[3]);
    }
    if (!arguments.empty() && arguments[0] == L"--console-bridge") {
        if (arguments.size() != 2) {
            WriteFailure(L"控制台 bridge 参数无效",
                         L"INVALID_BRIDGE_ARGUMENTS");
            return 1;
        }
        return RunConsoleBridge(arguments[1]);
    }

    ParsedCommand parsed;
    std::wstring parseError;
    if (!ParseCommandLine(arguments, &parsed, &parseError)) {
        return WriteFailure(parseError, L"INVALID_ARGUMENTS");
    }
    if (!SetActiveInstance(parsed.instanceId, &parseError)) {
        return WriteFailure(parseError, L"INVALID_INSTANCE");
    }

    switch (parsed.action) {
        case Action::Help:
            WriteConsoleText(UsageText());
            return 0;
        case Action::Version:
            WriteConsoleText(VersionText() + L"\r\n");
            return 0;
        case Action::Serve:
            return RunService(parsed.hideServiceConsole ||
                              arguments.empty());
        case Action::Mcp:
            return RunMcpStdioServer();
        case Action::Status:
        case Action::Capabilities:
        case Action::Environment:
        case Action::Ensure: {
            Reply reply;
            std::wstring error;
            bool invoked = false;
            if (parsed.action == Action::Status) {
                invoked = StatusViaBroker(&reply, &error);
            } else if (parsed.action == Action::Capabilities) {
                invoked = ListCapabilitiesViaBroker(&reply, &error);
            } else if (parsed.action == Action::Environment) {
                invoked = GetEnvironmentViaBroker(&reply, &error);
            } else {
                invoked = EnsureBroker(&reply, &error);
            }
            return invoked ? WriteReply(reply) : WriteFailure(error);
        }
        case Action::System: {
            std::string parameterBytes;
            if (!parsed.operationParamsFile.empty()) {
                if (!ReadParamsFile(parsed.operationParamsFile,
                                    64u * 1024u, &parameterBytes)) {
                    return WriteFailure(
                        L"无法读取参数文件或文件超过 64 KiB",
                        L"INVALID_OPERATION_PARAMETERS");
                }
            } else if (parsed.operationParamsStdin) {
                if (!ReadBoundedStream(GetStdHandle(STD_INPUT_HANDLE),
                                       64u * 1024u, &parameterBytes)) {
                    return WriteFailure(
                        L"无法读取 STDIN 参数或输入超过 64 KiB",
                        L"INVALID_OPERATION_PARAMETERS");
                }
            }
            const std::wstring paramsJson =
                parsed.operationParamsFile.empty() &&
                        !parsed.operationParamsStdin
                    ? parsed.operationParams
                    : Utf8ToWide(parameterBytes);
            Reply reply;
            std::wstring error;
            return RunSystemOperationViaBroker(
                       parsed.operationId, parsed.privilege, paramsJson,
                       &reply, &error)
                       ? WriteReply(reply)
                       : WriteFailure(error);
        }
        case Action::Kill: {
            Reply reply;
            std::wstring error;
            return KillProcessViaBroker(parsed.pid, &reply, &error)
                       ? WriteReply(reply)
                       : WriteFailure(error);
        }
        case Action::TerminateTask: {
            Reply reply;
            std::wstring error;
            return TerminateTaskViaBroker(parsed.taskId, parsed.taskTree,
                                          &reply, &error,
                                          parsed.taskReason)
                       ? WriteReply(reply)
                       : WriteFailure(error);
        }
        case Action::Tasks: {
            Reply reply;
            std::wstring error;
            bool invoked = false;
            if (parsed.taskOperation == L"list") {
                invoked = ListTasksViaBroker(&reply, &error);
                if (invoked && reply.ok) {
                    WriteConsoleText(reply.taskData + L"\r\n");
                    return 0;
                }
            } else if (parsed.taskOperation == L"status") {
                invoked =
                    GetTaskStatusViaBroker(parsed.taskId, &reply, &error);
            } else if (parsed.taskOperation == L"wait") {
                invoked = WaitTaskViaBroker(parsed.taskId,
                                            parsed.taskTimeoutMs, &reply,
                                            &error);
            } else if (parsed.taskOperation == L"terminate") {
                invoked = TerminateTaskViaBroker(
                    parsed.taskId, parsed.taskTree, &reply, &error,
                    parsed.taskReason);
            } else if (parsed.taskOperation == L"suspend") {
                invoked = SuspendTaskViaBroker(
                    parsed.taskId, parsed.taskTree, &reply, &error);
            } else {
                invoked = ResumeTaskViaBroker(
                    parsed.taskId, parsed.taskTree, &reply, &error);
            }
            return invoked ? WriteReply(reply) : WriteFailure(error);
        }
        case Action::Shutdown: {
            Reply reply;
            std::wstring error;
            return ShutdownServiceViaBroker(&reply, &error)
                       ? WriteReply(reply)
                       : WriteFailure(error);
        }
        case Action::Restart: {
            Reply pong;
            std::wstring pingError;
            if (StatusViaBroker(&pong, &pingError) && pong.ok) {
                Reply stopped;
                std::wstring stopError;
                if (!ShutdownServiceViaBroker(&stopped, &stopError)) {
                    return WriteFailure(stopError);
                }
                for (int attempt = 0; attempt < 100; ++attempt) {
                    Reply probe;
                    std::wstring probeError;
                    if (!StatusViaBroker(&probe, &probeError) ||
                        !probe.ok) {
                        break;
                    }
                    Sleep(50);
                }
            }
            Reply started;
            std::wstring startError;
            return EnsureBroker(&started, &startError)
                       ? WriteReply(started)
                       : WriteFailure(startError);
        }
        case Action::Run: {
            Reply reply;
            std::wstring error;
            RunOptions options;
            options.capture = parsed.captureOutput;
            options.visibleWindow = parsed.visibleWindow;
            options.interactive = parsed.interactive;
            options.consoleMode = parsed.consoleMode;
            options.consoleAttachPid = parsed.consoleAttachPid;
            options.encoding = parsed.encoding;
            if (options.interactive) {
                return RunInteractiveCommand(parsed.processCommandLine,
                                             parsed.privilege, options,
                                             parsed.encoding);
            }
            return RunProcessViaBroker(parsed.processCommandLine,
                                       parsed.privilege, options, &reply,
                                       &error)
                       ? WriteReply(reply)
                       : WriteFailure(error);
        }
    }
    return WriteFailure(L"未知命令");
}
