#include "BrokerClient.h"

#include "Common.h"
#include "ConsoleHost.h"
#include "Security.h"

#include <shellapi.h>

#include <atomic>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <thread>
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

bool ParseDecimal64(const std::wstring& text, std::uint64_t* value) {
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

bool StatusViaBroker(Reply* reply, std::wstring* error) {
    return InvokeBroker(Command::Status, {}, reply, error);
}

bool PingBroker(Reply* reply, std::wstring* error) {
    return StatusViaBroker(reply, error);
}

bool ListCapabilitiesViaBroker(Reply* reply, std::wstring* error) {
    return InvokeBroker(Command::ListCapabilities, {}, reply, error);
}

bool GetEnvironmentViaBroker(Reply* reply, std::wstring* error) {
    return InvokeBroker(Command::GetEnvironment, {}, reply, error);
}

bool RunSystemOperationViaBroker(const std::wstring& operationId,
                                 PrivilegeLevel privilege,
                                 const std::wstring& parametersJson,
                                 Reply* reply, std::wstring* error) {
    std::wstring directory;
    if (!QueryCurrentDirectory(&directory, error)) return false;
    return InvokeBroker(
        Command::RunSystemOperation,
        {operationId, PrivilegeWireName(privilege), parametersJson,
         directory},
        reply, error);
}

bool EnsureBroker(Reply* reply, std::wstring* error) {
    std::wstring lastError;
    if (StatusViaBroker(reply, &lastError) && reply->ok) return true;

    HANDLE existing = OpenMutexW(SYNCHRONIZE, FALSE,
                                 ActiveInstance().singletonName.c_str());
    if (existing) {
        CloseHandle(existing);
        for (int attempt = 0; attempt < 100; ++attempt) {
            if (StatusViaBroker(reply, &lastError) && reply->ok) return true;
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
            if (StatusViaBroker(reply, &lastError) && reply->ok) return true;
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

bool TerminateTaskViaBroker(std::uint64_t taskId, bool includeTree,
                            Reply* reply, std::wstring* error,
                            const std::wstring& reason) {
    return InvokeBroker(Command::TerminateTask,
                        {std::to_wstring(taskId),
                         includeTree ? L"tree" : L"", reason},
                        reply, error);
}

bool ListTasksViaBroker(Reply* reply, std::wstring* error) {
    return InvokeBroker(Command::ListTasks, {}, reply, error);
}

bool GetTaskStatusViaBroker(std::uint64_t taskId, Reply* reply,
                            std::wstring* error) {
    return InvokeBroker(Command::GetTaskStatus, {std::to_wstring(taskId)},
                        reply, error);
}

bool WaitTaskViaBroker(std::uint64_t taskId, std::uint64_t timeoutMs,
                       Reply* reply, std::wstring* error) {
    return InvokeBroker(Command::WaitTask,
                        {std::to_wstring(taskId),
                         std::to_wstring(timeoutMs)},
                        reply, error);
}

bool SuspendTaskViaBroker(std::uint64_t taskId, bool includeTree,
                          Reply* reply, std::wstring* error) {
    return InvokeBroker(Command::SuspendTask,
                        {std::to_wstring(taskId), includeTree ? L"tree" : L""},
                        reply, error);
}

bool ResumeTaskViaBroker(std::uint64_t taskId, bool includeTree,
                         Reply* reply, std::wstring* error) {
    return InvokeBroker(Command::ResumeTask,
                        {std::to_wstring(taskId), includeTree ? L"tree" : L""},
                        reply, error);
}

bool ShutdownServiceViaBroker(Reply* reply, std::wstring* error) {
    return InvokeBroker(Command::ShutdownService, {}, reply, error);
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
    if (options.visibleWindow) {
        if (!flags.empty()) flags.push_back(L',');
        flags += L"window";
    }
    if (options.consoleMode != ConsoleMode::None) {
        if (!flags.empty()) flags.push_back(L',');
        flags += ConsoleModeRequestFlag(options.consoleMode,
                                        options.consoleAttachPid);
    }
    if (options.encoding != TextEncoding::Auto) {
        if (!flags.empty()) flags.push_back(L',');
        flags += L"encoding=" +
                 std::wstring(TextEncodingWireName(options.encoding));
    }
    return InvokeBroker(
        Command::RunProcess,
        {PrivilegeWireName(privilege), flags, commandLine, directory}, reply,
        error);
}

class BrokerInteractiveSession::Impl
    : public std::enable_shared_from_this<BrokerInteractiveSession::Impl> {
public:
    ~Impl() { Shutdown(); }

    bool Start(const std::wstring& command, PrivilegeLevel privilege,
               const RunOptions& options, OutputHandler handler,
               std::wstring* error, const std::wstring& workingDirectory) {
        outputHandler = std::move(handler);
        const std::wstring token = LoadToken();
        if (token.empty()) {
            if (error) *error = L"管理员服务尚未完成初始化";
            return false;
        }
        for (int attempt = 0; attempt < 3; ++attempt) {
            pipe = CreateFileW(
                ActiveInstance().pipeName.c_str(),
                GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                FILE_FLAG_OVERLAPPED,
                nullptr);
            if (pipe != INVALID_HANDLE_VALUE) break;
            const DWORD code = GetLastError();
            if (code != ERROR_PIPE_BUSY) {
                if (error) {
                    *error = L"连接管理员服务失败：" +
                             FormatWin32Error(code);
                }
                return false;
            }
            if (!WaitNamedPipeW(ActiveInstance().pipeName.c_str(), 2000)) {
                if (error) {
                    *error = L"等待管理员服务管道超时";
                }
                return false;
            }
        }
        if (pipe == INVALID_HANDLE_VALUE) {
            if (error) *error = L"管理员服务未运行";
            return false;
        }
        DWORD mode = PIPE_READMODE_MESSAGE;
        if (!SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr)) {
            if (error) *error = L"设置管道消息模式失败";
            CloseHandle(pipe);
            pipe = INVALID_HANDLE_VALUE;
            return false;
        }
        if (!DuplicateHandle(GetCurrentProcess(), pipe, GetCurrentProcess(),
                             &readPipe, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
            if (error) *error = L"复制交互管道读取句柄失败";
            CloseHandle(pipe);
            pipe = INVALID_HANDLE_VALUE;
            return false;
        }
        cancelEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        writeEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!cancelEvent || !writeEvent) {
            if (error) *error = L"创建交互管道事件失败";
            return false;
        }

        std::wstring directory;
        if (workingDirectory.empty()) {
            if (!QueryCurrentDirectory(&directory, error)) return false;
        } else {
            directory = workingDirectory;
        }
        std::wstring flags = L"interactive,encoding=" +
                             std::wstring(TextEncodingWireName(options.encoding));
        if (options.visibleWindow) flags += L",window";
        if (options.consoleMode != ConsoleMode::None) {
            flags += L"," + ConsoleModeRequestFlag(
                                options.consoleMode,
                                options.consoleAttachPid);
        }
        Message request;
        request.command = Command::RunInteractive;
        request.arguments = {token, PrivilegeWireName(privilege), flags,
                             command, directory};
        std::vector<std::uint8_t> frame;
        if (!EncodeMessage(request, &frame, error) ||
            !WriteFrameLocked(frame)) {
            if (error && error->empty()) *error = L"发送交互请求失败";
            CloseHandle(pipe);
            pipe = INVALID_HANDLE_VALUE;
            if (readPipe != INVALID_HANDLE_VALUE) {
                CloseHandle(readPipe);
                readPipe = INVALID_HANDLE_VALUE;
            }
            return false;
        }
        reader = std::thread([self = shared_from_this()] { self->ReadLoop(); });
        return true;
    }

    bool SendInput(const std::vector<std::uint8_t>& bytes) {
        if (bytes.empty() || finished.load()) return true;
        constexpr std::size_t kChunk = 12 * 1024;
        for (std::size_t offset = 0; offset < bytes.size();
             offset += kChunk) {
            const std::size_t count =
                (std::min)(kChunk, bytes.size() - offset);
            std::vector<std::uint8_t> chunk(bytes.begin() + offset,
                                            bytes.begin() + offset + count);
            Message message;
            message.command = Command::SessionInput;
            message.arguments = {Base64Encode(chunk)};
            std::vector<std::uint8_t> frame;
            if (!EncodeMessage(message, &frame) || !WriteFrameLocked(frame)) {
                return false;
            }
        }
        return true;
    }

    bool RedirectToConsole(TextEncoding encoding, std::wstring* error) {
        if (finished.load()) {
            if (error) *error = L"交互会话已经结束";
            return false;
        }
        Message message;
        message.command = Command::SessionRedirect;
        message.arguments = {TextEncodingWireName(encoding)};
        std::vector<std::uint8_t> frame;
        if (!EncodeMessage(message, &frame, error) ||
            !WriteFrameLocked(frame)) {
            if (error && error->empty()) {
                *error = L"发送控制台重定向请求失败";
            }
            return false;
        }
        return true;
    }

    bool TakeRedirectResult(bool* ok, std::wstring* detail) {
        std::lock_guard<std::mutex> lock(redirectMutex);
        if (!redirectResultReady) return false;
        redirectResultReady = false;
        if (ok) *ok = redirectResultOk;
        if (detail) *detail = redirectResultDetail;
        return true;
    }

    void CloseInputFrame() {
        bool expected = false;
        if (!eofSent.compare_exchange_strong(expected, true)) return;
        Message message;
        message.command = Command::SessionEof;
        std::vector<std::uint8_t> frame;
        if (EncodeMessage(message, &frame)) WriteFrameLocked(frame);
    }

    bool Wait(DWORD timeoutMs) {
        std::unique_lock<std::mutex> lock(stateMutex);
        const auto ready = [this] { return finished.load(); };
        if (timeoutMs == INFINITE) {
            stateChanged.wait(lock, ready);
            return true;
        }
        return stateChanged.wait_for(lock, std::chrono::milliseconds(timeoutMs),
                                     ready);
    }

    bool IsActive() const { return !finished.load(); }
    std::uint32_t ProcessId() const { return startedPid.load(); }
    std::uint64_t TaskId() const { return startedTaskId.load(); }

    Reply Result(std::wstring* error) const {
        std::lock_guard<std::mutex> lock(stateMutex);
        if (error) *error = lastError;
        return result;
    }

    void Shutdown() {
        if (!finished.load() && pipe != INVALID_HANDLE_VALUE) {
            Message cancel;
            cancel.command = Command::SessionCancel;
            std::vector<std::uint8_t> frame;
            if (EncodeMessage(cancel, &frame)) WriteFrameLocked(frame);
        }
        if (cancelEvent) SetEvent(cancelEvent);
        if (reader.joinable()) {
            CancelSynchronousIo(reader.native_handle());
            if (readPipe != INVALID_HANDLE_VALUE) {
                CancelIoEx(readPipe, nullptr);
            }
            JoinReader();
        }
        finished.store(true);
        if (pipe != INVALID_HANDLE_VALUE) {
            CloseHandle(pipe);
            pipe = INVALID_HANDLE_VALUE;
        }
        if (readPipe != INVALID_HANDLE_VALUE) {
            CloseHandle(readPipe);
            readPipe = INVALID_HANDLE_VALUE;
        }
        if (cancelEvent) {
            CloseHandle(cancelEvent);
            cancelEvent = nullptr;
        }
        if (writeEvent) {
            CloseHandle(writeEvent);
            writeEvent = nullptr;
        }
    }

private:
    bool WriteFrameLocked(const std::vector<std::uint8_t>& frame) {
        std::lock_guard<std::mutex> lock(writeMutex);
        if (pipe == INVALID_HANDLE_VALUE || !writeEvent) return false;
        OVERLAPPED overlapped{};
        overlapped.hEvent = writeEvent;
        ResetEvent(writeEvent);
        DWORD written = 0;
        const DWORD length = static_cast<DWORD>(frame.size());
        if (!WriteFile(pipe, frame.data(), length, &written, &overlapped)) {
            if (GetLastError() != ERROR_IO_PENDING) return false;
            if (WaitForSingleObject(writeEvent, INFINITE) != WAIT_OBJECT_0) {
                return false;
            }
            if (!GetOverlappedResult(pipe, &overlapped, &written, FALSE)) {
                return false;
            }
        }
        return written == length;
    }

    void Complete(Reply value, std::wstring error) {
        if (finished.exchange(true)) return;
        {
            std::lock_guard<std::mutex> lock(stateMutex);
            result = std::move(value);
            lastError = std::move(error);
        }
        stateChanged.notify_all();
    }

    void ReadLoop() {
        std::vector<std::uint8_t> buffer(kMaxFrameBytes);
        HANDLE readEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!readEvent || !readPipe || !cancelEvent) {
            if (readEvent) CloseHandle(readEvent);
            Complete({}, L"交互读取事件初始化失败");
            return;
        }
        for (;;) {
            OVERLAPPED overlapped{};
            overlapped.hEvent = readEvent;
            ResetEvent(readEvent);
            DWORD read = 0;
            BOOL readOk = ReadFile(readPipe, buffer.data(),
                                   static_cast<DWORD>(buffer.size()), &read,
                                   &overlapped);
            if (!readOk) {
                const DWORD readError = GetLastError();
                if (readError != ERROR_IO_PENDING) {
                    Complete({}, FormatWin32Error(readError));
                    break;
                }
                const HANDLE waits[] = {cancelEvent, readEvent};
                const DWORD wait =
                    WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                if (wait == WAIT_OBJECT_0) {
                    CancelIoEx(readPipe, &overlapped);
                    DWORD ignored = 0;
                    GetOverlappedResult(readPipe, &overlapped, &ignored, TRUE);
                    Complete({}, L"交互会话已取消");
                    break;
                }
                if (wait != WAIT_OBJECT_0 + 1 ||
                    !GetOverlappedResult(readPipe, &overlapped, &read, FALSE)) {
                    Complete({}, FormatWin32Error(GetLastError()));
                    break;
                }
            }
            Message message;
            std::wstring decodeError;
            if (!DecodeMessage(buffer.data(), read, &message, &decodeError)) {
                Complete({}, decodeError);
                break;
            }
            if (message.command == Command::SessionOutput ||
                message.command == Command::SessionError) {
                std::vector<std::uint8_t> bytes;
                if (message.arguments.empty() ||
                    !Base64Decode(message.arguments[0], &bytes)) {
                    Complete({}, L"交互输出帧 Base64 无效");
                    break;
                }
                if (outputHandler) {
                    outputHandler(message.command == Command::SessionError,
                                  bytes);
                }
                continue;
            }
            if (message.command == Command::SessionStarted) {
                if (message.arguments.size() >= 2) {
                    std::uint64_t pid = 0;
                    std::uint64_t task = 0;
                    if (ParseDecimal64(message.arguments[0], &pid) &&
                        ParseDecimal64(message.arguments[1], &task) &&
                        pid > 0 && pid <= 0xFFFFFFFFull) {
                        startedPid.store(static_cast<std::uint32_t>(pid));
                        startedTaskId.store(task);
                    }
                }
                continue;
            }
            if (message.command == Command::SessionRedirect) {
                if (message.arguments.size() >= 2) {
                    std::lock_guard<std::mutex> lock(redirectMutex);
                    redirectResultOk = message.arguments[0] == L"1";
                    redirectResultDetail = message.arguments[1];
                    redirectResultReady = true;
                }
                continue;
            }
            if (message.command == Command::RunInteractive) {
                Reply finalReply;
                std::optional<Command> echoed;
                std::wstring replyError;
                if (!DecodeReply(buffer.data(), read, &finalReply, &echoed,
                                 &replyError)) {
                    Complete({}, replyError);
                } else {
                    Complete(std::move(finalReply), {});
                }
                break;
            }
            Complete({}, L"交互会话收到未知帧");
            break;
        }
        CloseHandle(readEvent);
    }

    void JoinReader() {
        if (reader.joinable() &&
            reader.get_id() != std::this_thread::get_id()) {
            reader.join();
        }
    }

    HANDLE pipe = INVALID_HANDLE_VALUE;
    HANDLE readPipe = INVALID_HANDLE_VALUE;
    HANDLE cancelEvent = nullptr;
    HANDLE writeEvent = nullptr;
    std::mutex writeMutex;
    std::mutex redirectMutex;
    std::thread reader;
    OutputHandler outputHandler;
    mutable std::mutex stateMutex;
    std::condition_variable stateChanged;
    std::atomic<bool> finished{false};
    std::atomic<bool> eofSent{false};
    std::atomic<std::uint32_t> startedPid{0};
    std::atomic<std::uint64_t> startedTaskId{0};
    bool redirectResultReady = false;
    bool redirectResultOk = false;
    std::wstring redirectResultDetail;
    Reply result;
    std::wstring lastError;
};

BrokerInteractiveSession::BrokerInteractiveSession()
    : impl_(std::make_shared<Impl>()) {}

BrokerInteractiveSession::~BrokerInteractiveSession() {
    if (impl_) impl_->Shutdown();
}

bool BrokerInteractiveSession::Start(const std::wstring& commandLine,
                                     PrivilegeLevel privilege,
                                     const RunOptions& options,
                                     OutputHandler outputHandler,
                                     std::wstring* error,
                                     const std::wstring& workingDirectory) {
    return impl_->Start(commandLine, privilege, options,
                        std::move(outputHandler), error, workingDirectory);
}

bool BrokerInteractiveSession::SendInput(
    const std::vector<std::uint8_t>& bytes) {
    return impl_->SendInput(bytes);
}

void BrokerInteractiveSession::CloseInput() {
    impl_->CloseInputFrame();
}

bool BrokerInteractiveSession::RedirectToConsole(TextEncoding encoding,
                                                 std::wstring* error) {
    return impl_->RedirectToConsole(encoding, error);
}

bool BrokerInteractiveSession::TakeRedirectResult(bool* ok,
                                                  std::wstring* detail) {
    return impl_->TakeRedirectResult(ok, detail);
}

bool BrokerInteractiveSession::Wait(unsigned long timeoutMs) {
    return impl_->Wait(static_cast<DWORD>(timeoutMs));
}

bool BrokerInteractiveSession::IsActive() const {
    return impl_->IsActive();
}

std::uint32_t BrokerInteractiveSession::ProcessId() const {
    return impl_->ProcessId();
}

std::uint64_t BrokerInteractiveSession::TaskId() const {
    return impl_->TaskId();
}

Reply BrokerInteractiveSession::Result(std::wstring* error) const {
    return impl_->Result(error);
}

int RunInteractiveCommand(const std::wstring& commandLine,
                          PrivilegeLevel privilege, const RunOptions& options,
                          TextEncoding consoleEncoding) {
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    HANDLE error = GetStdHandle(STD_ERROR_HANDLE);
    if (consoleEncoding != TextEncoding::Raw) {
        UINT codePage = CP_UTF8;
        if (consoleEncoding == TextEncoding::Gbk) codePage = 936;
        else if (consoleEncoding == TextEncoding::Oem) codePage = GetOEMCP();
        else if (consoleEncoding == TextEncoding::Ansi) codePage = GetACP();
        if (codePage != CP_UTF8 || consoleEncoding == TextEncoding::Utf8) {
            SetConsoleCP(codePage);
            SetConsoleOutputCP(codePage);
        }
    }
    auto session = std::make_shared<BrokerInteractiveSession>();
    std::wstring startError;
    if (!session->Start(
            commandLine, privilege, options,
            [output, error](bool errorStream,
                            const std::vector<std::uint8_t>& bytes) {
                HANDLE handle = errorStream ? error : output;
                if (!handle || handle == INVALID_HANDLE_VALUE ||
                    bytes.empty()) {
                    return;
                }
                DWORD written = 0;
                WriteFile(handle, bytes.data(),
                          static_cast<DWORD>(bytes.size()), &written, nullptr);
            },
            &startError)) {
        const std::string text = WideToUtf8(startError + L"\r\n");
        DWORD written = 0;
        WriteFile(error, text.data(), static_cast<DWORD>(text.size()),
                  &written, nullptr);
        return 1;
    }
    std::thread([session, input] {
        std::vector<std::uint8_t> buffer(16 * 1024);
        DWORD read = 0;
        while (session->IsActive() &&
               ReadFile(input, buffer.data(),
                        static_cast<DWORD>(buffer.size()), &read, nullptr) &&
               read > 0) {
            buffer.resize(read);
            if (!session->SendInput(buffer)) break;
            buffer.resize(16 * 1024);
        }
        session->CloseInput();
    }).detach();
    session->Wait();
    std::wstring runError;
    const Reply reply = session->Result(&runError);
    if (!runError.empty()) {
        const std::string text = WideToUtf8(runError + L"\r\n");
        DWORD written = 0;
        WriteFile(error, text.data(), static_cast<DWORD>(text.size()),
                  &written, nullptr);
        return 1;
    }
    if (!reply.ok && !reply.message.empty()) {
        const std::string text = WideToUtf8(reply.message + L"\r\n");
        DWORD written = 0;
        WriteFile(error, text.data(), static_cast<DWORD>(text.size()),
                  &written, nullptr);
    }
    return reply.ok ? 0 : 1;
}

}  // namespace zb
