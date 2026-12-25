#include "BrokerService.h"

#include "Cli.h"
#include "Common.h"
#include "Privilege.h"
#include "Protocol.h"
#include "Security.h"

#include <windows.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace zb {
namespace {

constexpr std::size_t kWorkerCount = 8;
constexpr DWORD kHandshakeTimeoutMs = 5000;
constexpr DWORD kResponseTimeoutMs = 5000;
constexpr DWORD kKillWaitMs = 5000;

enum class IoOutcome {
    Ok,
    StopRequested,
    Timeout,
    TooLarge,
    Failed,
};

IoOutcome WaitForOperation(HANDLE pipe, OVERLAPPED* overlapped,
                           DWORD timeoutMs, HANDLE stopEvent,
                           DWORD* transferred) {
    const HANDLE waits[] = {stopEvent, overlapped->hEvent};
    const DWORD wait =
        WaitForMultipleObjects(2, waits, FALSE, timeoutMs);
    if (wait == WAIT_OBJECT_0) {
        CancelIoEx(pipe, overlapped);
        DWORD ignored = 0;
        GetOverlappedResult(pipe, overlapped, &ignored, TRUE);
        return IoOutcome::StopRequested;
    }
    if (wait == WAIT_TIMEOUT) {
        CancelIoEx(pipe, overlapped);
        DWORD ignored = 0;
        GetOverlappedResult(pipe, overlapped, &ignored, TRUE);
        return IoOutcome::Timeout;
    }
    if (wait != WAIT_OBJECT_0 + 1) return IoOutcome::Failed;

    DWORD count = 0;
    if (GetOverlappedResult(pipe, overlapped, &count, FALSE)) {
        *transferred = count;
        return IoOutcome::Ok;
    }
    return GetLastError() == ERROR_MORE_DATA ? IoOutcome::TooLarge
                                              : IoOutcome::Failed;
}

IoOutcome ConnectPipe(HANDLE pipe, HANDLE event, HANDLE stopEvent) {
    OVERLAPPED overlapped{};
    overlapped.hEvent = event;
    ResetEvent(event);
    if (ConnectNamedPipe(pipe, &overlapped)) return IoOutcome::Ok;
    const DWORD error = GetLastError();
    if (error == ERROR_PIPE_CONNECTED) return IoOutcome::Ok;
    if (error != ERROR_IO_PENDING) {
        return WaitForSingleObject(stopEvent, 0) == WAIT_OBJECT_0
                   ? IoOutcome::StopRequested
                   : IoOutcome::Failed;
    }
    DWORD transferred = 0;
    return WaitForOperation(pipe, &overlapped, INFINITE, stopEvent,
                            &transferred);
}

IoOutcome ReadFrame(HANDLE pipe, HANDLE event, HANDLE stopEvent,
                    std::vector<std::uint8_t>* frame) {
    OVERLAPPED overlapped{};
    overlapped.hEvent = event;
    ResetEvent(event);
    frame->resize(kMaxFrameBytes);
    DWORD read = 0;
    if (ReadFile(pipe, frame->data(), static_cast<DWORD>(frame->size()), &read,
                 &overlapped)) {
        frame->resize(read);
        return IoOutcome::Ok;
    }
    const DWORD error = GetLastError();
    if (error == ERROR_MORE_DATA) return IoOutcome::TooLarge;
    if (error != ERROR_IO_PENDING) {
        return WaitForSingleObject(stopEvent, 0) == WAIT_OBJECT_0
                   ? IoOutcome::StopRequested
                   : IoOutcome::Failed;
    }
    const IoOutcome outcome = WaitForOperation(
        pipe, &overlapped, kHandshakeTimeoutMs, stopEvent, &read);
    if (outcome == IoOutcome::Ok) frame->resize(read);
    return outcome;
}

IoOutcome WriteFrame(HANDLE pipe, HANDLE event, HANDLE stopEvent,
                     const std::vector<std::uint8_t>& frame) {
    OVERLAPPED overlapped{};
    overlapped.hEvent = event;
    ResetEvent(event);
    DWORD written = 0;
    const DWORD length = static_cast<DWORD>(frame.size());
    if (WriteFile(pipe, frame.data(), length, &written, &overlapped)) {
        return written == length ? IoOutcome::Ok : IoOutcome::Failed;
    }
    const DWORD error = GetLastError();
    if (error != ERROR_IO_PENDING) {
        return WaitForSingleObject(stopEvent, 0) == WAIT_OBJECT_0
                   ? IoOutcome::StopRequested
                   : IoOutcome::Failed;
    }
    const IoOutcome outcome = WaitForOperation(
        pipe, &overlapped, kResponseTimeoutMs, stopEvent, &written);
    if (outcome == IoOutcome::Ok && written != length) {
        return IoOutcome::Failed;
    }
    return outcome;
}

IoOutcome WriteFrameBestEffort(HANDLE pipe, HANDLE event,
                               const std::vector<std::uint8_t>& frame) {
    OVERLAPPED overlapped{};
    overlapped.hEvent = event;
    ResetEvent(event);
    DWORD written = 0;
    const DWORD length = static_cast<DWORD>(frame.size());
    if (WriteFile(pipe, frame.data(), length, &written, &overlapped)) {
        return written == length ? IoOutcome::Ok : IoOutcome::Failed;
    }
    if (GetLastError() != ERROR_IO_PENDING) return IoOutcome::Failed;
    if (WaitForSingleObject(event, 1000) != WAIT_OBJECT_0) {
        CancelIoEx(pipe, &overlapped);
        DWORD ignored = 0;
        GetOverlappedResult(pipe, &overlapped, &ignored, TRUE);
        return IoOutcome::Timeout;
    }
    if (!GetOverlappedResult(pipe, &overlapped, &written, FALSE)) {
        return IoOutcome::Failed;
    }
    return written == length ? IoOutcome::Ok : IoOutcome::Failed;
}

Reply ErrorReply(std::wstring code, std::wstring message) {
    Reply reply;
    reply.ok = false;
    reply.code = std::move(code);
    reply.message = std::move(message);
    return reply;
}

}  // namespace

class BrokerService::Impl {
public:
    explicit Impl(std::wstring auditPath)
        : audit_(std::move(auditPath)), startedTick_(GetTickCount64()) {}
    ~Impl() {
        RequestStop();
        WaitForStop(INFINITE);
        JoinWorkers();
        CloseKernelHandles();
    }

    bool Start(std::wstring* error) {
        if (started_) {
            if (error) *error = L"服务已经启动";
            return false;
        }

        std::wstring localError;
        if (!audit_.Initialize(&localError)) {
            if (error) *error = localError;
            return false;
        }
        if (!GenerateAndStoreToken(&token_, &localError)) {
            if (error) *error = localError;
            return false;
        }

        stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        stoppedEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!stopEvent_ || !stoppedEvent_) {
            if (error) {
                *error = L"无法创建服务同步对象：" +
                         FormatWin32Error(GetLastError());
            }
            CloseKernelHandles();
            return false;
        }

        PSECURITY_DESCRIPTOR descriptor = nullptr;
        if (!BuildPipeSecurityDescriptor(&descriptor, &localError,
                                         kEnforcePipeIntegrityLabel)) {
            if (error) *error = localError;
            CloseKernelHandles();
            return false;
        }

        SECURITY_ATTRIBUTES attributes{sizeof(attributes)};
        attributes.lpSecurityDescriptor = descriptor;
        pipes_.resize(kWorkerCount, INVALID_HANDLE_VALUE);
        for (std::size_t index = 0; index < kWorkerCount; ++index) {
            DWORD openMode = PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED;
            if (index == 0) openMode |= FILE_FLAG_FIRST_PIPE_INSTANCE;
            pipes_[index] = CreateNamedPipeW(
                ActiveInstance().pipeName.c_str(), openMode,
                PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT |
                    PIPE_REJECT_REMOTE_CLIENTS,
                static_cast<DWORD>(kWorkerCount),
                static_cast<DWORD>(kMaxFrameBytes),
                static_cast<DWORD>(kMaxFrameBytes), 0, &attributes);
            if (pipes_[index] == INVALID_HANDLE_VALUE) {
                const DWORD code = GetLastError();
                LocalFree(descriptor);
                if (error) {
                    *error = L"无法创建管理员服务管道：" +
                             FormatWin32Error(code);
                }
                CloseKernelHandles();
                return false;
            }
        }
        LocalFree(descriptor);

        serverImage_ = CanonicalPath(GetModulePath());
        startedTick_ = GetTickCount64();
        activeWorkers_.store(static_cast<int>(kWorkerCount));
        started_ = true;
        try {
            workers_.reserve(kWorkerCount);
            for (std::size_t index = 0; index < kWorkerCount; ++index) {
                HANDLE handle = pipes_[index];
                workers_.emplace_back([this, handle]() { WorkerLoop(handle); });
                pipes_[index] = INVALID_HANDLE_VALUE;
            }
        } catch (...) {
            started_ = false;
            SetEvent(stopEvent_);
            for (std::size_t index = 0; index < kWorkerCount; ++index) {
                if (index >= workers_.size() &&
                    pipes_[index] != INVALID_HANDLE_VALUE) {
                    CloseHandle(pipes_[index]);
                    pipes_[index] = INVALID_HANDLE_VALUE;
                }
            }
            JoinWorkers();
            SetEvent(stoppedEvent_);
            CloseKernelHandles();
            if (error) *error = L"无法创建服务线程";
            return false;
        }

        audit_.Record(GetCurrentProcessId(), serverImage_, L"Service", L"started",
                      AuditOutcome::Info, L"管理员服务已启动");
        return true;
    }

    void RequestStop() {
        if (stopEvent_) SetEvent(stopEvent_);
    }

    bool WaitForStop(DWORD timeoutMs) const {
        return stoppedEvent_ &&
               WaitForSingleObject(stoppedEvent_, timeoutMs) == WAIT_OBJECT_0;
    }

    bool IsStopping() const {
        return stopEvent_ &&
               WaitForSingleObject(stopEvent_, 0) == WAIT_OBJECT_0;
    }

    bool IsStopped() const {
        return stoppedEvent_ &&
               WaitForSingleObject(stoppedEvent_, 0) == WAIT_OBJECT_0;
    }

    AuditLog& Audit() { return audit_; }
    const AuditLog& Audit() const { return audit_; }

private:
    void WorkerLoop(HANDLE pipe) {
        HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (event) {
            while (!IsStopping()) {
                const IoOutcome connected = ConnectPipe(pipe, event, stopEvent_);
                if (connected == IoOutcome::StopRequested) break;
                if (connected != IoOutcome::Ok) {
                    if (IsStopping()) break;
                    DisconnectNamedPipe(pipe);
                    Sleep(10);
                    continue;
                }

                HandleConnection(pipe, event);
                DisconnectNamedPipe(pipe);
            }
            CloseHandle(event);
        }
        CloseHandle(pipe);
        if (activeWorkers_.fetch_sub(1) == 1) SetEvent(stoppedEvent_);
    }

    void HandleConnection(HANDLE pipe, HANDLE event) {
        DWORD clientPid = 0;
        GetNamedPipeClientProcessId(pipe, &clientPid);
        std::wstring clientImage =
            CanonicalPath(ProcessImagePath(clientPid));
        const std::wstring auditImage =
            clientImage.empty() ? L"PID " + std::to_wstring(clientPid)
                                : clientImage;

        std::vector<std::uint8_t> requestFrame;
        const IoOutcome read =
            ReadFrame(pipe, event, stopEvent_, &requestFrame);
        if (read != IoOutcome::Ok) {
            if (read == IoOutcome::StopRequested) return;
            const std::wstring detail =
                read == IoOutcome::Timeout
                    ? L"读取请求超时"
                    : (read == IoOutcome::TooLarge ? L"请求超过协议上限"
                                                    : L"读取请求失败");
            audit_.Record(clientPid, auditImage, L"Protocol", L"",
                          AuditOutcome::Denied, detail);
            SendReply(pipe, event, Command::Ping,
                      ErrorReply(L"INVALID_REQUEST", detail));
            return;
        }

        Message message;
        std::wstring decodeError;
        if (!DecodeMessage(requestFrame.data(), requestFrame.size(), &message,
                           &decodeError) ||
            message.arguments.empty()) {
            if (decodeError.empty()) decodeError = L"缺少认证字段";
            audit_.Record(clientPid, auditImage, L"Protocol", L"",
                          AuditOutcome::Denied, decodeError);
            SendReply(pipe, event, Command::Ping,
                      ErrorReply(L"INVALID_REQUEST", decodeError));
            return;
        }

        const Command command = message.command;
        if (!SameExecutablePath(serverImage_, clientImage)) {
            audit_.Record(clientPid, auditImage, CommandName(command), L"",
                          AuditOutcome::Denied, L"拒绝：客户端镜像路径不匹配");
            SendReply(pipe, event, command,
                      ErrorReply(L"FORBIDDEN_CLIENT",
                                 L"客户端进程未获授权"));
            return;
        }
        if (!ConstantTimeEquals(message.arguments[0], token_)) {
            audit_.Record(clientPid, auditImage, CommandName(command), L"",
                          AuditOutcome::Denied, L"拒绝：共享令牌不匹配");
            SendReply(pipe, event, command,
                      ErrorReply(L"AUTH_FAILED", L"认证失败"));
            return;
        }

        Reply reply;
        switch (command) {
            case Command::Ping:
                reply = HandlePing(clientPid, auditImage, message.arguments);
                break;
            case Command::KillProcess:
                reply = HandleKill(clientPid, auditImage, message.arguments);
                break;
            case Command::RunProcess:
                reply = HandleRun(clientPid, auditImage, message.arguments);
                break;
            default:
                reply = ErrorReply(L"UNKNOWN_COMMAND", L"未知命令");
                audit_.Record(clientPid, auditImage, CommandName(command), L"",
                              AuditOutcome::Denied, L"拒绝：未知命令");
                break;
        }
        SendReply(pipe, event, command, reply);
    }

    Reply HandlePing(DWORD clientPid, const std::wstring& clientImage,
                     const std::vector<std::wstring>& arguments) {
        if (arguments.size() != 1) {
            audit_.Record(clientPid, clientImage, L"Ping", L"",
                          AuditOutcome::Denied, L"Ping 参数数量无效");
            return ErrorReply(L"INVALID_ARGUMENTS", L"Ping 不接受额外参数");
        }
        const ULONGLONG seconds = (GetTickCount64() - startedTick_) / 1000;
        Reply reply;
        reply.ok = true;
        reply.code = L"OK";
        reply.message = L"管理员服务运行中 · PID " +
                        std::to_wstring(GetCurrentProcessId()) + L" · 已运行 " +
                        std::to_wstring(seconds) + L" 秒";
        reply.pid = GetCurrentProcessId();
        audit_.Record(clientPid, clientImage, L"Ping", L"",
                      AuditOutcome::Success, L"成功");
        return reply;
    }

    Reply HandleKill(DWORD clientPid, const std::wstring& clientImage,
                     const std::vector<std::wstring>& arguments) {
        std::uint32_t pidValue = 0;
        if (arguments.size() != 2 || !ParsePid(arguments[1], &pidValue)) {
            audit_.Record(clientPid, clientImage, L"KillProcess", L"",
                          AuditOutcome::Denied, L"PID 参数无效");
            return ErrorReply(L"INVALID_ARGUMENTS", L"PID 参数无效");
        }

        const DWORD targetPid = static_cast<DWORD>(pidValue);
        std::wstring target = ProcessImagePath(targetPid);
        if (target.empty()) target = L"PID " + std::to_wstring(targetPid);
        if (targetPid == 0 || targetPid == 4 ||
            targetPid == GetCurrentProcessId()) {
            audit_.Record(clientPid, clientImage, L"KillProcess", target,
                          AuditOutcome::Denied, L"拒绝：受保护 PID");
            return ErrorReply(L"PROTECTED_PID", L"拒绝结束受保护进程");
        }

        HANDLE process =
            OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, targetPid);
        if (!process) {
            const DWORD code = GetLastError();
            const std::wstring detail = L"无法打开进程：" +
                                        FormatWin32Error(code);
            audit_.Record(clientPid, clientImage, L"KillProcess", target,
                          AuditOutcome::Failure, detail);
            return ErrorReply(L"OPEN_PROCESS_FAILED", detail);
        }

        Reply reply;
        if (!TerminateProcess(process, 1)) {
            const DWORD code = GetLastError();
            CloseHandle(process);
            const std::wstring detail =
                L"结束进程失败：" + FormatWin32Error(code);
            audit_.Record(clientPid, clientImage, L"KillProcess", target,
                          AuditOutcome::Failure, detail);
            return ErrorReply(L"TERMINATE_FAILED", detail);
        }

        const DWORD wait = WaitForSingleObject(process, kKillWaitMs);
        CloseHandle(process);
        reply.ok = true;
        reply.code = L"OK";
        reply.pid = targetPid;
        reply.message =
            wait == WAIT_OBJECT_0
                ? L"已结束 PID " + std::to_wstring(targetPid)
                : L"已请求结束 PID " + std::to_wstring(targetPid) +
                      L"（仍在退出）";
        audit_.Record(clientPid, clientImage, L"KillProcess", target,
                      AuditOutcome::Success, reply.message);
        return reply;
    }

    Reply HandleRun(DWORD clientPid, const std::wstring& clientImage,
                    const std::vector<std::wstring>& arguments) {
        if (arguments.size() != 4) {
            audit_.Record(clientPid, clientImage, L"RunProcess", L"",
                          AuditOutcome::Denied, L"RunProcess 参数数量无效");
            return ErrorReply(L"INVALID_ARGUMENTS",
                              L"RunProcess 需要权限级别、命令与工作目录");
        }
        PrivilegeLevel privilege{};
        if (!ParsePrivilege(arguments[1], &privilege)) {
            audit_.Record(clientPid, clientImage, L"RunProcess", L"",
                          AuditOutcome::Denied, L"未知权限级别：" + arguments[1]);
            return ErrorReply(L"INVALID_PRIVILEGE",
                              L"未知权限级别：" + arguments[1]);
        }
        const std::wstring privilegeName = PrivilegeWireName(privilege);
        const std::wstring& commandLine = arguments[2];
        const std::wstring& workingDirectory = arguments[3];
        if (commandLine.empty() || commandLine.size() >= 32767) {
            audit_.Record(clientPid, clientImage, L"RunProcess", commandLine,
                          AuditOutcome::Denied, L"命令行为空或超过 Windows 上限",
                          privilegeName);
            return ErrorReply(L"INVALID_COMMAND",
                              L"命令行为空或超过 Windows 32767 字符上限");
        }
        const DWORD attributes = GetFileAttributesW(workingDirectory.c_str());
        if (workingDirectory.empty() ||
            attributes == INVALID_FILE_ATTRIBUTES ||
            (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            audit_.Record(clientPid, clientImage, L"RunProcess", commandLine,
                          AuditOutcome::Denied, L"工作目录不存在或不可用",
                          privilegeName);
            return ErrorReply(L"INVALID_WORKING_DIRECTORY",
                              L"当前工作目录在管理员服务中不可用");
        }

        PROCESS_INFORMATION process{};
        std::wstring launchError;
        if (!LaunchProcessWithPrivilege(privilege, commandLine,
                                        workingDirectory, &process,
                                        &launchError)) {
            const std::wstring detail =
                std::wstring(PrivilegeDisplayName(privilege)) +
                L" 权限启动失败：" + launchError;
            audit_.Record(clientPid, clientImage, L"RunProcess", commandLine,
                          AuditOutcome::Failure, detail, privilegeName);
            Reply reply = ErrorReply(L"CREATE_PROCESS_FAILED", detail);
            reply.privilege = privilegeName;
            return reply;
        }
        CloseHandle(process.hThread);

        const HANDLE waits[] = {process.hProcess, stopEvent_};
        const DWORD wait =
            WaitForMultipleObjects(2, waits, FALSE, kRunTimeoutMs);
        if (wait == WAIT_OBJECT_0 + 1) {
            CloseHandle(process.hProcess);
            const std::wstring detail =
                L"服务正在停止；子进程 PID " +
                std::to_wstring(process.dwProcessId) + L" 继续运行";
            audit_.Record(clientPid, clientImage, L"RunProcess", commandLine,
                          AuditOutcome::Failure, detail, privilegeName);
            Reply reply = ErrorReply(L"SERVICE_STOPPING", detail);
            reply.pid = process.dwProcessId;
            reply.privilege = privilegeName;
            return reply;
        }
        if (wait == WAIT_TIMEOUT) {
            CloseHandle(process.hProcess);
            const std::wstring detail =
                L"已启动，120 秒内未退出；子进程 PID " +
                std::to_wstring(process.dwProcessId) + L" 仍在运行";
            audit_.Record(clientPid, clientImage, L"RunProcess", commandLine,
                          AuditOutcome::Info, detail, privilegeName);
            Reply reply;
            reply.ok = true;
            reply.code = L"STILL_RUNNING";
            reply.message = L"子进程已启动，120 秒内未退出";
            reply.pid = process.dwProcessId;
            reply.privilege = privilegeName;
            return reply;
        }

        DWORD exitCode = static_cast<DWORD>(-1);
        const bool exitCodeOk =
            wait == WAIT_OBJECT_0 &&
            GetExitCodeProcess(process.hProcess, &exitCode) != FALSE;
        const DWORD exitCodeError = exitCodeOk ? ERROR_SUCCESS : GetLastError();
        CloseHandle(process.hProcess);
        if (!exitCodeOk) {
            const std::wstring detail =
                L"等待进程失败：" + FormatWin32Error(exitCodeError);
            audit_.Record(clientPid, clientImage, L"RunProcess", commandLine,
                          AuditOutcome::Failure, detail, privilegeName);
            Reply reply = ErrorReply(L"WAIT_FAILED", detail);
            reply.privilege = privilegeName;
            return reply;
        }

        Reply reply;
        reply.pid = process.dwProcessId;
        reply.exitCode = exitCode;
        reply.privilege = privilegeName;
        if (exitCode == 0) {
            reply.ok = true;
            reply.code = L"OK";
            reply.message = L"执行成功";
            audit_.Record(clientPid, clientImage, L"RunProcess", commandLine,
                          AuditOutcome::Success, L"退出码 0", privilegeName);
        } else {
            reply.ok = false;
            reply.code = L"PROCESS_EXIT_NONZERO";
            reply.message = L"进程退出码 " + std::to_wstring(exitCode);
            audit_.Record(clientPid, clientImage, L"RunProcess", commandLine,
                          AuditOutcome::Failure,
                          L"退出码 " + std::to_wstring(exitCode), privilegeName);
        }
        return reply;
    }

    void SendReply(HANDLE pipe, HANDLE event, Command command,
                   const Reply& reply) {
        std::vector<std::uint8_t> frame;
        if (!EncodeReply(command, reply, &frame)) return;
        if (IsStopping()) {
            WriteFrameBestEffort(pipe, event, frame);
        } else {
            WriteFrame(pipe, event, stopEvent_, frame);
        }
    }

    void JoinWorkers() {
        for (auto& worker : workers_) {
            if (worker.joinable()) worker.join();
        }
        workers_.clear();
    }

    void CloseKernelHandles() {
        for (HANDLE& pipe : pipes_) {
            if (pipe != INVALID_HANDLE_VALUE) {
                CloseHandle(pipe);
                pipe = INVALID_HANDLE_VALUE;
            }
        }
        pipes_.clear();
        if (stopEvent_) {
            CloseHandle(stopEvent_);
            stopEvent_ = nullptr;
        }
        if (stoppedEvent_) {
            CloseHandle(stoppedEvent_);
            stoppedEvent_ = nullptr;
        }
    }

    AuditLog audit_;
    std::wstring token_;
    std::wstring serverImage_;
    HANDLE stopEvent_ = nullptr;
    HANDLE stoppedEvent_ = nullptr;
    std::vector<HANDLE> pipes_;
    std::vector<std::thread> workers_;
    std::atomic<int> activeWorkers_{0};
    ULONGLONG startedTick_ = 0;
    bool started_ = false;
};

BrokerService::BrokerService(std::wstring auditPath)
    : impl_(std::make_unique<Impl>(std::move(auditPath))) {}

BrokerService::~BrokerService() = default;

bool BrokerService::Start(std::wstring* error) {
    return impl_->Start(error);
}

void BrokerService::RequestStop() {
    impl_->RequestStop();
}

bool BrokerService::WaitForStop(unsigned long timeoutMs) const {
    return impl_->WaitForStop(timeoutMs);
}

bool BrokerService::IsStopping() const {
    return impl_->IsStopping();
}

bool BrokerService::IsStopped() const {
    return impl_->IsStopped();
}

AuditLog& BrokerService::Audit() {
    return impl_->Audit();
}

const AuditLog& BrokerService::Audit() const {
    return impl_->Audit();
}

}  // namespace zb
