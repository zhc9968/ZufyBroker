#include "Cli.h"

#include "ConsoleHost.h"
#include "Protocol.h"

#include <algorithm>
#include <cwctype>
#include <limits>

namespace zb {
namespace {

bool EqualsIgnoreCase(const std::wstring& left, const wchar_t* right) {
    return _wcsicmp(left.c_str(), right) == 0;
}

bool StartsWithIgnoreCase(const std::wstring& value, const wchar_t* prefix) {
    const std::size_t length = wcslen(prefix);
    return value.size() >= length &&
           _wcsnicmp(value.c_str(), prefix, length) == 0;
}

bool ParseTaskId(const std::wstring& text, std::uint64_t* taskId) {
    if (!taskId || text.empty()) return false;
    std::uint64_t value = 0;
    for (const wchar_t ch : text) {
        if (ch < L'0' || ch > L'9') return false;
        const std::uint64_t digit = static_cast<std::uint64_t>(ch - L'0');
        if (value >
            ((std::numeric_limits<std::uint64_t>::max)() - digit) / 10) {
            return false;
        }
        value = value * 10 + digit;
    }
    if (value == 0) return false;
    *taskId = value;
    return true;
}

}  // namespace

bool ParsePid(const std::wstring& text, std::uint32_t* pid) {
    if (!pid || text.empty()) return false;
    std::uint64_t value = 0;
    for (const wchar_t ch : text) {
        if (ch < L'0' || ch > L'9') return false;
        value = value * 10 + static_cast<unsigned>(ch - L'0');
        if (value > (std::numeric_limits<std::uint32_t>::max)()) return false;
    }
    if (value == 0) return false;
    *pid = static_cast<std::uint32_t>(value);
    return true;
}

std::wstring QuoteArgument(const std::wstring& argument) {
    if (!argument.empty() &&
        argument.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        return argument;
    }

    std::wstring result = L"\"";
    std::size_t backslashes = 0;
    for (const wchar_t ch : argument) {
        if (ch == L'\\') {
            ++backslashes;
            continue;
        }
        if (ch == L'"') {
            result.append(backslashes * 2 + 1, L'\\');
            result.push_back(L'"');
            backslashes = 0;
            continue;
        }
        result.append(backslashes, L'\\');
        backslashes = 0;
        result.push_back(ch);
    }
    result.append(backslashes * 2, L'\\');
    result.push_back(L'"');
    return result;
}

std::wstring BuildRunCommandLine(const std::vector<std::wstring>& arguments,
                                 std::size_t first) {
    std::wstring result;
    for (std::size_t index = first; index < arguments.size(); ++index) {
        if (!result.empty()) result.push_back(L' ');
        result += QuoteArgument(arguments[index]);
    }
    return result;
}

bool ParseCommandLine(const std::vector<std::wstring>& arguments,
                      ParsedCommand* parsed, std::wstring* error) {
    if (!parsed) return false;
    *parsed = {};
    if (arguments.empty()) return true;

    std::vector<std::wstring> filtered;
    filtered.reserve(arguments.size());
    bool afterDoubleDash = false;
    for (std::size_t i = 0; i < arguments.size(); ++i) {
        const std::wstring& argument = arguments[i];
        if (!afterDoubleDash && argument == L"--") {
            afterDoubleDash = true;
            filtered.push_back(argument);
            continue;
        }
        if (!afterDoubleDash && StartsWithIgnoreCase(argument, L"--instance=")) {
            std::wstring normalized;
            if (!NormalizeInstanceId(argument.substr(11), &normalized, error)) {
                return false;
            }
            parsed->instanceId = std::move(normalized);
            continue;
        }
        if (!afterDoubleDash && EqualsIgnoreCase(argument, L"--instance")) {
            if (i + 1 >= arguments.size()) {
                if (error) *error = L"--instance 后缺少实例名";
                return false;
            }
            std::wstring normalized;
            if (!NormalizeInstanceId(arguments[++i], &normalized, error)) {
                return false;
            }
            parsed->instanceId = std::move(normalized);
            continue;
        }
        filtered.push_back(argument);
    }
    if (filtered.empty()) {
        parsed->action = Action::Serve;
        return true;
    }

    std::vector<std::wstring> tokens;
    tokens.reserve(filtered.size());
    std::size_t index = 0;
    if (EqualsIgnoreCase(filtered[0], L"--client")) {
        if (filtered.size() < 2) {
            if (error) *error = L"--client 后缺少命令";
            return false;
        }
        index = 1;
    } else if (StartsWithIgnoreCase(filtered[0], L"--client=")) {
        tokens.push_back(filtered[0].substr(9));
        if (tokens[0].empty()) {
            if (error) *error = L"--client= 后缺少命令";
            return false;
        }
        index = 1;
    }
    tokens.insert(tokens.end(), filtered.begin() + static_cast<long long>(index),
                  filtered.end());
    if (tokens.empty()) return true;

    const std::wstring& verb = tokens[0];
    if (EqualsIgnoreCase(verb, L"serve") ||
        EqualsIgnoreCase(verb, L"--service")) {
        parsed->action = Action::Serve;
        for (std::size_t i = 1; i < tokens.size(); ++i) {
            if (EqualsIgnoreCase(tokens[i], L"--hidden-console")) {
                parsed->hideServiceConsole = true;
            } else {
                if (error) *error = L"serve 不接受参数：" + tokens[i];
                return false;
            }
        }
        return true;
    }
    if (EqualsIgnoreCase(verb, L"help") ||
        EqualsIgnoreCase(verb, L"--help") ||
        EqualsIgnoreCase(verb, L"-help") ||
        EqualsIgnoreCase(verb, L"/help") ||
        EqualsIgnoreCase(verb, L"/h") ||
        EqualsIgnoreCase(verb, L"-h") ||
        EqualsIgnoreCase(verb, L"/?") ||
        EqualsIgnoreCase(verb, L"-?")) {
        if (tokens.size() != 1) {
            if (error) *error = L"help 不接受参数";
            return false;
        }
        parsed->action = Action::Help;
        return true;
    }
    if (EqualsIgnoreCase(verb, L"version") ||
        EqualsIgnoreCase(verb, L"--version")) {
        if (tokens.size() != 1) {
            if (error) *error = L"version 不接受参数";
            return false;
        }
        parsed->action = Action::Version;
        return true;
    }
    if (EqualsIgnoreCase(verb, L"ping") ||
        EqualsIgnoreCase(verb, L"status")) {
        if (tokens.size() != 1) {
            if (error) *error = L"ping 不接受参数";
            return false;
        }
        parsed->action = Action::Ping;
        return true;
    }
    if (EqualsIgnoreCase(verb, L"ensure")) {
        if (tokens.size() != 1) {
            if (error) *error = L"ensure 不接受参数";
            return false;
        }
        parsed->action = Action::Ensure;
        return true;
    }
    if (EqualsIgnoreCase(verb, L"kill")) {
        parsed->action = Action::Kill;
        if (tokens.size() == 2) {
            std::wstring pidText = tokens[1];
            if (StartsWithIgnoreCase(pidText, L"--pid=")) {
                pidText.erase(0, 6);
            } else if (EqualsIgnoreCase(pidText, L"--pid")) {
                if (error) *error = L"--pid 后缺少进程 ID";
                return false;
            }
            if (!ParsePid(pidText, &parsed->pid)) {
                if (error) *error = L"无效的进程 ID：" + tokens[1];
                return false;
            }
            return true;
        }
        if (tokens.size() == 3 &&
            EqualsIgnoreCase(tokens[1], L"--pid")) {
            if (!ParsePid(tokens[2], &parsed->pid)) {
                if (error) *error = L"无效的进程 ID：" + tokens[2];
                return false;
            }
            return true;
        }
        if (error) *error = L"用法：ZBroker.exe kill --pid=<进程ID>";
        return false;
    }
    if (EqualsIgnoreCase(verb, L"terminate-task") ||
        EqualsIgnoreCase(verb, L"kill-task")) {
        parsed->action = Action::TerminateTask;
        for (std::size_t i = 1; i < tokens.size(); ++i) {
            const std::wstring& token = tokens[i];
            std::wstring idText;
            if (EqualsIgnoreCase(token, L"--tree")) {
                parsed->taskTree = true;
                continue;
            }
            if (StartsWithIgnoreCase(token, L"--id=")) {
                idText = token.substr(5);
            } else if (StartsWithIgnoreCase(token, L"--task-id=")) {
                idText = token.substr(10);
            } else if (EqualsIgnoreCase(token, L"--id") ||
                       EqualsIgnoreCase(token, L"--task-id")) {
                if (i + 1 >= tokens.size()) {
                    if (error) *error = L"--id 后缺少任务 ID";
                    return false;
                }
                idText = tokens[++i];
            } else if (StartsWithIgnoreCase(token, L"--reason=")) {
                parsed->taskReason = token.substr(9);
                continue;
            } else if (EqualsIgnoreCase(token, L"--reason")) {
                if (i + 1 >= tokens.size()) {
                    if (error) *error = L"--reason 后缺少原因";
                    return false;
                }
                parsed->taskReason = tokens[++i];
                continue;
            } else {
                if (error) *error = L"未知的 terminate-task 选项：" + token;
                return false;
            }
            if (!ParseTaskId(idText, &parsed->taskId)) {
                if (error) *error = L"无效的任务 ID：" + idText;
                return false;
            }
        }
        if (parsed->taskId == 0) {
            if (error) {
                *error =
                    L"用法：ZBroker.exe terminate-task --id=<任务ID> "
                    L"[--tree] [--reason=<原因>]";
            }
            return false;
        }
        return true;
    }
    if (EqualsIgnoreCase(verb, L"run")) {
        parsed->action = Action::Run;
        std::size_t first = 1;
        while (first < tokens.size()) {
            const std::wstring& token = tokens[first];
            std::wstring privilegeText;
            if (token == L"--") {
                ++first;
                break;
            }
            if (EqualsIgnoreCase(token, L"--capture")) {
                parsed->captureOutput = true;
                ++first;
                continue;
            }
            if (EqualsIgnoreCase(token, L"--console")) {
                parsed->consoleMode = ConsoleMode::Create;
                parsed->consoleAttachPid = 0;
                ++first;
                continue;
            }
            if (StartsWithIgnoreCase(token, L"--console=")) {
                std::wstring consoleError;
                if (!ParseConsoleMode(token.substr(10),
                                      &parsed->consoleMode,
                                      &parsed->consoleAttachPid,
                                      &consoleError)) {
                    if (error) *error = consoleError;
                    return false;
                }
                ++first;
                continue;
            }
            if (EqualsIgnoreCase(token, L"--interactive")) {
                parsed->interactive = true;
                ++first;
                continue;
            }
            if (StartsWithIgnoreCase(token, L"--encoding=")) {
                if (!ParseTextEncoding(token.substr(11),
                                       &parsed->encoding)) {
                    if (error) {
                        *error =
                            L"未知编码；可用 raw、utf8、gbk、oem、ansi、utf16le、auto";
                    }
                    return false;
                }
                ++first;
                continue;
            }
            if (StartsWithIgnoreCase(token, L"--window=")) {
                const std::wstring mode = token.substr(9);
                if (EqualsIgnoreCase(mode, L"auto") ||
                    EqualsIgnoreCase(mode, L"normal") ||
                    EqualsIgnoreCase(mode, L"visible")) {
                    parsed->visibleWindow = true;
                } else if (EqualsIgnoreCase(mode, L"hidden") ||
                           EqualsIgnoreCase(mode, L"none")) {
                    parsed->visibleWindow = false;
                } else {
                    if (error) {
                        *error = L"--window 只接受 auto 或 hidden";
                    }
                    return false;
                }
                ++first;
                continue;
            }
            if (StartsWithIgnoreCase(token, L"--as=")) {
                privilegeText = token.substr(5);
                ++first;
            } else if (StartsWithIgnoreCase(token, L"--privilege=")) {
                privilegeText = token.substr(12);
                ++first;
            } else if (EqualsIgnoreCase(token, L"--as") ||
                       EqualsIgnoreCase(token, L"--privilege")) {
                if (first + 1 >= tokens.size()) {
                    if (error) *error = L"--as 后缺少权限级别";
                    return false;
                }
                privilegeText = tokens[first + 1];
                first += 2;
            } else if (token.rfind(L"--", 0) == 0) {
                if (error) *error = L"未知的 run 选项：" + token;
                return false;
            } else {
                break;
            }
            if (!ParsePrivilege(privilegeText, &parsed->privilege)) {
                if (error) {
                    *error = L"未知权限级别：" + privilegeText +
                             L"（可用 admin、trustedinstaller、standard、guest）";
                }
                return false;
            }
        }
        if (first >= tokens.size()) {
            if (error) *error = L"用法：ZBroker.exe run -- <完整命令行>";
            return false;
        }
        if (tokens.size() == first + 1) {
            parsed->processCommandLine = tokens[first];
        } else {
            parsed->processCommandLine =
                BuildRunCommandLine(tokens, first);
        }
        if (parsed->processCommandLine.empty()) {
            if (error) *error = L"命令行不能为空";
            return false;
        }
        return true;
    }

    if (error) *error = L"未知命令：" + verb;
    return false;
}

std::wstring UsageText() {
    return
        L"ZBroker 2.4 - 交互 STDIO、策略与任务管理\n"
        L"\n"
        L"用法：\n"
        L"  ZBroker.exe                       启动管理员服务与托盘界面\n"
        L"  ZBroker.exe ensure                确保服务运行（必要时请求一次 UAC）\n"
        L"  ZBroker.exe ping                  检查服务、协议与认证\n"
        L"  ZBroker.exe kill --pid=<PID>      结束指定进程并等待退出\n"
        L"  ZBroker.exe terminate-task --id=<任务ID> [--tree] [--reason=<原因>]\n"
        L"                                    按任务 ID 结束任务（可选任务树）\n"
        L"  ZBroker.exe run [--as=<级别>] -- <命令行>\n"
        L"    [--capture] [--window=auto|hidden] 以指定权限层启动子进程\n"
        L"  ZBroker.exe help | /help | /? | -help | /h | -h\n"
        L"  ZBroker.exe version               显示帮助或版本\n"
        L"  全局选项：--instance=<id>         使用隔离的备用实例（独立管道/令牌/审计）\n"
        L"\n"
        L"run 权限级别（省略时为 admin，保持向后兼容）：\n"
        L"  admin              提升后的管理员令牌\n"
        L"  trustedinstaller   TrustedInstaller 组件令牌（第二层）\n"
        L"  standard           当前用户的标准/非提升令牌\n"
        L"  guest              受限且低完整性的访客令牌\n"
        L"\n"
        L"run 单次选项（不写入持久设置）：\n"
        L"  --capture          显式经 cmd.exe 捕获有界 stdout/stderr\n"
        L"  --window=hidden    默认：CREATE_NO_WINDOW，控制台程序不显示窗口\n"
        L"  --window=auto      不强制新控制台；cmd 等按自然启动类显示窗口，GUI 自行决定\n"
        L"  --console=create   为新进程分配真实 Windows 控制台（CREATE_NEW_CONSOLE）\n"
        L"  --console=attach:<PID>\n"
        L"                     把 stdin/stdout/stderr 重定向到 PID 所在控制台\n"
        L"  --console=create-attach\n"
        L"                     分配新控制台并把 stdin/stdout/stderr 重定向到它\n"
        L"  --console          create 的简写；真实控制台受 AllowConsole 持久策略约束\n"
        L"  --interactive      长连接会话：stdin/stdout/stderr 原始字节实时中转\n"
        L"  --encoding=<enc>   raw|utf8|gbk|oem|ansi|utf16le|auto（默认 raw）\n"
        L"\n"
        L"持久安全策略在管理窗口的设置页修改，普通调用参数不能绕过。\n"
        L"兼容旧调用：ZBroker.exe --client <命令>\n"
        L"run 最多等待 120 秒；超时会返回仍存活子进程的 PID。\n";
}

std::wstring VersionText() {
    return L"ZBroker 2.4.8 (protocol 7, incremental terminal TextEdit)";
}

}  // namespace zb
