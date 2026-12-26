#include "Cli.h"

#include "Common.h"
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
    if (EqualsIgnoreCase(verb, L"mcp")) {
        if (tokens.size() == 1 ||
            (tokens.size() == 2 &&
             EqualsIgnoreCase(tokens[1], L"--stdio"))) {
            parsed->action = Action::Mcp;
            return true;
        }
        if (error) *error = L"用法：ZBroker.exe mcp [--stdio]";
        return false;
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
    if (EqualsIgnoreCase(verb, L"status") ||
        EqualsIgnoreCase(verb, L"ping")) {
        if (tokens.size() != 1) {
            if (error) *error = L"status 不接受参数";
            return false;
        }
        parsed->action = Action::Status;
        return true;
    }
    if (EqualsIgnoreCase(verb, L"capabilities")) {
        if (tokens.size() != 1) {
            if (error) *error = L"capabilities 不接受参数";
            return false;
        }
        parsed->action = Action::Capabilities;
        return true;
    }
    if (EqualsIgnoreCase(verb, L"environment")) {
        if (tokens.size() != 1) {
            if (error) *error = L"environment 不接受参数";
            return false;
        }
        parsed->action = Action::Environment;
        return true;
    }
    if (EqualsIgnoreCase(verb, L"system")) {
        if (tokens.size() < 2 || tokens[1].empty() ||
            tokens[1].rfind(L"--", 0) == 0) {
            if (error) {
                *error =
                    L"用法：ZBroker.exe system <操作ID> --as=<权限层> "
                    L"[--params=<JSON> | --params-file=<路径> | --params-stdin]";
            }
            return false;
        }
        parsed->action = Action::System;
        parsed->operationId = tokens[1];
        bool privilegeSpecified = false;
        bool paramsSpecified = false;
        for (std::size_t i = 2; i < tokens.size(); ++i) {
            const std::wstring& token = tokens[i];
            std::wstring privilegeText;
            if (StartsWithIgnoreCase(token, L"--as=")) {
                privilegeText = token.substr(5);
            } else if (StartsWithIgnoreCase(token, L"--privilege=")) {
                privilegeText = token.substr(12);
            } else if (EqualsIgnoreCase(token, L"--as") ||
                       EqualsIgnoreCase(token, L"--privilege")) {
                if (i + 1 >= tokens.size()) {
                    if (error) *error = L"--as 后缺少权限层";
                    return false;
                }
                privilegeText = tokens[++i];
            }
            if (!privilegeText.empty()) {
                if (!ParsePrivilege(privilegeText, &parsed->privilege)) {
                    if (error) {
                        *error = L"未知权限层：" + privilegeText;
                    }
                    return false;
                }
                privilegeSpecified = true;
                continue;
            }
            if (EqualsIgnoreCase(token, L"--params-stdin")) {
                if (paramsSpecified) {
                    if (error) *error = L"参数来源只能指定一次";
                    return false;
                }
                parsed->operationParamsStdin = true;
                paramsSpecified = true;
                continue;
            }
            if (StartsWithIgnoreCase(token, L"--params-file=")) {
                if (paramsSpecified) {
                    if (error) *error = L"参数来源只能指定一次";
                    return false;
                }
                parsed->operationParamsFile = token.substr(14);
                if (parsed->operationParamsFile.empty()) {
                    if (error) *error = L"--params-file 后缺少路径";
                    return false;
                }
                paramsSpecified = true;
                continue;
            }
            if (EqualsIgnoreCase(token, L"--params-file")) {
                if (paramsSpecified || i + 1 >= tokens.size()) {
                    if (error) {
                        *error = paramsSpecified
                                     ? L"参数来源只能指定一次"
                                     : L"--params-file 后缺少路径";
                    }
                    return false;
                }
                parsed->operationParamsFile = tokens[++i];
                paramsSpecified = true;
                continue;
            }
            if (StartsWithIgnoreCase(token, L"--params=")) {
                if (paramsSpecified) {
                    if (error) *error = L"参数来源只能指定一次";
                    return false;
                }
                parsed->operationParams = token.substr(9);
                paramsSpecified = true;
                continue;
            }
            if (EqualsIgnoreCase(token, L"--params")) {
                if (paramsSpecified || i + 1 >= tokens.size()) {
                    if (error) {
                        *error = paramsSpecified
                                     ? L"参数来源只能指定一次"
                                     : L"--params 后缺少 JSON";
                    }
                    return false;
                }
                parsed->operationParams = tokens[++i];
                paramsSpecified = true;
                continue;
            }
            if (error) *error = L"未知的 system 选项：" + token;
            return false;
        }
        if (!privilegeSpecified) {
            if (error) *error = L"system 必须显式指定 --as=<权限层>";
            return false;
        }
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
    if (EqualsIgnoreCase(verb, L"tasks") ||
        EqualsIgnoreCase(verb, L"task")) {
        if (tokens.size() < 2) {
            if (error) {
                *error =
                    L"用法：ZBroker.exe tasks "
                    L"list|status|wait|terminate|suspend|resume ...";
            }
            return false;
        }
        parsed->action = Action::Tasks;
        std::wstring operation = tokens[1];
        for (wchar_t& ch : operation) {
            if (ch >= L'A' && ch <= L'Z') {
                ch = static_cast<wchar_t>(ch - L'A' + L'a');
            }
        }
        if (operation == L"ls") operation = L"list";
        if (operation == L"kill") operation = L"terminate";
        parsed->taskOperation = operation;
        if (operation == L"list") {
            if (tokens.size() != 2) {
                if (error) *error = L"tasks list 不接受额外参数";
                return false;
            }
            return true;
        }
        if (operation != L"status" && operation != L"wait" &&
            operation != L"terminate" && operation != L"suspend" &&
            operation != L"resume") {
            if (error) *error = L"未知任务操作：" + tokens[1];
            return false;
        }
        for (std::size_t i = 2; i < tokens.size(); ++i) {
            const std::wstring& token = tokens[i];
            std::wstring idText;
            if (EqualsIgnoreCase(token, L"--tree")) {
                parsed->taskTree = true;
                continue;
            }
            if (StartsWithIgnoreCase(token, L"--id=")) {
                idText = token.substr(5);
            } else if (EqualsIgnoreCase(token, L"--id")) {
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
            } else if (StartsWithIgnoreCase(token, L"--timeout-ms=")) {
                const std::wstring value = token.substr(13);
                if (value == L"0") {
                    parsed->taskTimeoutMs = 0;
                } else if (!ParseTaskId(value, &parsed->taskTimeoutMs)) {
                    if (error) *error = L"无效等待超时：" + value;
                    return false;
                }
                continue;
            } else if (EqualsIgnoreCase(token, L"--timeout-ms")) {
                if (i + 1 >= tokens.size()) {
                    if (error) *error = L"--timeout-ms 后缺少毫秒数";
                    return false;
                }
                const std::wstring value = tokens[++i];
                if (value == L"0") {
                    parsed->taskTimeoutMs = 0;
                } else if (!ParseTaskId(value, &parsed->taskTimeoutMs)) {
                    if (error) *error = L"无效等待超时：" + value;
                    return false;
                }
                continue;
            } else {
                if (error) *error = L"未知的 tasks 选项：" + token;
                return false;
            }
            if (!ParseTaskId(idText, &parsed->taskId)) {
                if (error) *error = L"无效的任务 ID：" + idText;
                return false;
            }
        }
        if (parsed->taskId == 0) {
            if (error) *error = L"tasks " + operation + L" 需要 --id=<任务ID>";
            return false;
        }
        return true;
    }
    if (EqualsIgnoreCase(verb, L"shutdown-instance") ||
        EqualsIgnoreCase(verb, L"shutdown")) {
        if (tokens.size() != 1) {
            if (error) *error = L"shutdown-instance 不接受额外参数";
            return false;
        }
        parsed->action = Action::Shutdown;
        return true;
    }
    if (EqualsIgnoreCase(verb, L"restart-instance") ||
        EqualsIgnoreCase(verb, L"restart")) {
        if (tokens.size() != 1) {
            if (error) *error = L"restart-instance 不接受额外参数";
            return false;
        }
        parsed->action = Action::Restart;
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
        L"ZBroker - 单 EXE 管理员服务、权限分层、任务管理与交互 STDIO\n"
        L"\n"
        L"一、基础命令\n"
        L"  ZBroker.exe                              启动服务与托盘界面\n"
        L"  ZBroker.exe ensure                       确保服务运行（必要时 UAC）\n"
        L"  ZBroker.exe status                       完整服务、任务、审计、策略与环境快照\n"
        L"  ZBroker.exe capabilities                 发现固定能力目录、参数 schema 与当前可用性\n"
        L"  ZBroker.exe environment                  获取 Windows 环境感知快照\n"
        L"  ZBroker.exe system <操作ID> --as=<级别> [--params=<JSON>|--params-file=<路径>|--params-stdin]\n"
        L"      执行固定的结构化系统操作；先运行 capabilities 查看操作与参数 schema\n"
        L"  ZBroker.exe version                      显示版本与协议版本\n"
        L"  ZBroker.exe help | /help | /? | -help | /h | -h | --help\n"
        L"  ZBroker.exe shutdown-instance            停止当前实例\n"
        L"  ZBroker.exe restart-instance             停止后重新确保实例运行\n"
        L"  ZBroker.exe mcp [--stdio]               作为 MCP server 通过 STDIO 服务 Agent\n"
        L"      modern 2026-07-28 + legacy 2025-11-25；工具经认证 Broker 执行并审计\n"
        L"\n"
        L"二、任务管理\n"
        L"  ZBroker.exe tasks list\n"
        L"      输出活动与最近完成任务的 JSON 数组（含 taskId、PID、状态、\n"
        L"      权限、命令、开始/结束时间、退出码和结果）。\n"
        L"  ZBroker.exe tasks status --id=<任务ID>\n"
        L"      查询任务当前状态；活动任务返回 TASK_RUNNING/TASK_SUSPENDED，\n"
        L"      已完成任务返回最终 code/exitCode。\n"
        L"  ZBroker.exe tasks wait --id=<任务ID> [--timeout-ms=<毫秒>]\n"
        L"      阻塞直到任务完成；--timeout-ms=0 或省略表示一直等待。超时返回\n"
        L"      TASK_WAIT_TIMEOUT，任务不存在返回 TASK_NOT_FOUND。\n"
        L"  ZBroker.exe tasks terminate --id=<任务ID> [--tree] [--reason=<原因>]\n"
        L"  ZBroker.exe terminate-task --id=<任务ID> [--tree] [--reason=<原因>]\n"
        L"      按任务 ID 终止根进程；--tree 同时终止快照中的全部后代进程。\n"
        L"  ZBroker.exe tasks suspend --id=<任务ID> [--tree]\n"
        L"  ZBroker.exe tasks resume  --id=<任务ID> [--tree]\n"
        L"      使用 NtSuspendProcess / NtResumeProcess 挂起或恢复任务。\n"
        L"  ZBroker.exe kill --pid=<PID>\n"
        L"      按 PID 结束单个进程并等待退出。\n"
        L"\n"
        L"三、运行命令\n"
        L"  ZBroker.exe run [选项] -- <完整命令行>\n"
        L"  客户端按 Windows 命令行规则引用多个参数，不额外添加 shell；需要\n"
        L"  cmd 语法时请显式写 cmd.exe /d /c ...。\n"
        L"\n"
        L"  权限层 --as=<级别>（省略为 admin）：\n"
        L"    admin             当前提升后的管理员主令牌\n"
        L"    trustedinstaller  受校验的 TrustedInstaller 服务主令牌\n"
        L"    standard          当前用户 Explorer 的非提升主令牌\n"
        L"    guest             保留目录遍历能力的 Low 完整性受限主令牌\n"
        L"\n"
        L"  单次选项（不改写持久策略）：\n"
        L"    --capture         经 cmd.exe 捕获有界 stdout/stderr 到响应字段\n"
        L"    --window=hidden   默认：CREATE_NO_WINDOW\n"
        L"    --window=auto     自然启动类；不强制新控制台，也不保证 STDIO 绑定\n"
        L"    --console=create  创建全新真实控制台\n"
        L"    --console=attach:<PID>\n"
        L"                      把 STDIO 重定向到 PID 所在已有控制台\n"
        L"    --console=create-attach\n"
        L"                      创建真实控制台并把 STDIO 重定向到它\n"
        L"    --console         create 的简写\n"
        L"    --interactive     长连接：stdin/stdout/stderr 原始字节实时双向中转\n"
        L"    --encoding=<enc>  raw|utf8|gbk|oem|ansi|utf16le|auto（默认 raw）\n"
        L"\n"
        L"  --console=* 受 AllowConsole 约束；--window=auto 受 AllowWindow 约束。\n"
        L"  --capture、--window、--interactive 与真实控制台模式互斥。\n"
        L"  run 默认最多等待 120 秒；超时返回 STILL_RUNNING 和可继续管理的 taskId。\n"
        L"  run --interactive 返回的 SessionStarted 提供 PID/taskId；重定向到真实\n"
        L"  控制台返回 REDIRECTED，后续结果可从 tasks wait/status 获取。\n"
        L"\n"
        L"四、全局选项与隔离实例\n"
        L"  --instance=<id>   使用隔离实例；管道、单例、令牌和审计互相独立。\n"
        L"                    id 仅允许小写字母、数字、-、_，最长 32 字符。\n"
        L"  --client <命令>   旧调用兼容形式，等价于直接写子命令。\n"
        L"\n"
        L"五、策略与结果\n"
        L"  HKLM 每实例 Policy 由管理窗口“安全设置”实时维护；普通调用参数不能\n"
        L"  绕过权限层、ConfirmRun/ConfirmTrustedInstaller/ConfirmKill、\n"
        L"  AllowCapture/AllowWindow/AllowConsole/AllowSuspend 或调用者名单。\n"
        L"  响应为 JSON；成功退出码为 0，业务失败为 1。常见 code：OK、\n"
        L"  USER_DENIED、PRIVILEGE_DENIED、TASK_NOT_FOUND、TASK_WAIT_TIMEOUT、\n"
        L"  PROCESS_EXIT_NONZERO、STILL_RUNNING、REDIRECTED。\n";
}

std::wstring VersionText() {
    return std::wstring(L"ZBroker ") + kBrokerVersion +
           L" (protocol 9, pause gate, environment, capabilities, system operations)";
}

}  // namespace zb
