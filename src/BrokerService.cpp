#include "BrokerService.h"

#include "Capabilities.h"
#include "Cli.h"
#include "Common.h"
#include "ConsoleHost.h"
#include "MiniJson.h"
#include "Policy.h"
#include "Privilege.h"
#include "Protocol.h"
#include "Security.h"
#include "SystemInfo.h"
#include "SystemOperations.h"

#include <windows.h>
#include <sddl.h>
#include <shlobj.h>
#include <tlhelp32.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <condition_variable>
#include <deque>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <thread>
#include <unordered_map>
#include <vector>

namespace zb {
namespace {

constexpr std::size_t kWorkerCount = 8;
constexpr DWORD kHandshakeTimeoutMs = 5000;
constexpr DWORD kResponseTimeoutMs = 5000;
constexpr DWORD kKillWaitMs = 5000;
constexpr DWORD kSystemOperationTimeoutMs = 30000;
constexpr std::size_t kMaxOperationParameters = 16000;
constexpr std::size_t kMaxOperationResult = 24000;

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

DWORD ParentProcessId(DWORD pid) {
    HANDLE rawSnapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (rawSnapshot == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W entry{sizeof(entry)};
    DWORD parent = 0;
    if (Process32FirstW(rawSnapshot, &entry)) {
        do {
            if (entry.th32ProcessID == pid) {
                parent = entry.th32ParentProcessID;
                break;
            }
        } while (Process32NextW(rawSnapshot, &entry));
    }
    CloseHandle(rawSnapshot);
    return parent;
}

std::wstring CallerImageFor(DWORD clientPid) {
    if (clientPid == GetCurrentProcessId()) return L"ZBroker 窗口（本进程）";
    const DWORD parent = ParentProcessId(clientPid);
    std::wstring image = ProcessImagePath(parent);
    if (image.empty()) {
        image = parent ? L"PID " + std::to_wstring(parent)
                       : L"未知调用者";
    }
    return image;
}

std::wstring CaptureBaseDirectory() {
    wchar_t programData[MAX_PATH]{};
    const DWORD length = GetEnvironmentVariableW(
        L"ProgramData", programData, static_cast<DWORD>(std::size(programData)));
    if (length == 0 || length >= std::size(programData)) return {};
    std::filesystem::path path(programData);
    path /= L"ZBroker";
    path /= L"captures";
    if (!ActiveInstance().IsDefault()) path /= ActiveInstance().id;
    return path.wstring();
}

bool BuildCaptureSecurityDescriptor(PSECURITY_DESCRIPTOR* descriptor) {
    // Unique, short-lived capture files must be writable by Low-integrity
    // guest children and by the servicing identity, then are deleted by the
    // broker. The parent directory remains protected by ProgramData ACLs.
    static constexpr wchar_t sddl[] =
        L"D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FA;;;BU)(A;;FA;;;WD)"
        L"S:(ML;;NW;;;LW)";
    return descriptor &&
           ConvertStringSecurityDescriptorToSecurityDescriptorW(
               sddl, SDDL_REVISION_1, descriptor, nullptr) != FALSE;
}

struct CaptureFiles {
    bool active = false;
    std::wstring directory;
    std::wstring stdoutPath;
    std::wstring stderrPath;
};

bool CreateLowIntegrityFile(const std::wstring& path) {
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!BuildCaptureSecurityDescriptor(&descriptor)) return false;
    SECURITY_ATTRIBUTES attributes{sizeof(attributes)};
    attributes.lpSecurityDescriptor = descriptor;
    HANDLE file = CreateFileW(
        path.c_str(), GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &attributes,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_TEMPORARY | FILE_ATTRIBUTE_NOT_CONTENT_INDEXED,
        nullptr);
    LocalFree(descriptor);
    if (file == INVALID_HANDLE_VALUE) return false;
    CloseHandle(file);
    return true;
}

bool CreateCaptureFiles(CaptureFiles* files, std::wstring* error) {
    if (!files) return false;
    *files = {};
    const std::wstring base = CaptureBaseDirectory();
    if (base.empty()) {
        if (error) *error = L"无法确定输出捕获目录";
        return false;
    }
    static std::atomic<unsigned long long> sequence{0};
    const std::wstring name =
        L"run-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
        std::to_wstring(GetTickCount64()) + L"-" +
        std::to_wstring(++sequence);
    std::filesystem::path directory =
        std::filesystem::path(base) / name;
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    if (ec) {
        if (error) {
            *error = L"创建输出捕获目录失败：" +
                     FormatWin32Error(static_cast<DWORD>(ec.value()));
        }
        return false;
    }
    files->directory = directory.wstring();
    files->stdoutPath = (directory / L"stdout.bin").wstring();
    files->stderrPath = (directory / L"stderr.bin").wstring();
    if (!CreateLowIntegrityFile(files->stdoutPath) ||
        !CreateLowIntegrityFile(files->stderrPath)) {
        if (error) {
            *error = L"创建低完整性捕获文件失败：" +
                     FormatWin32Error(GetLastError());
        }
        DeleteFileW(files->stdoutPath.c_str());
        DeleteFileW(files->stderrPath.c_str());
        RemoveDirectoryW(files->directory.c_str());
        *files = {};
        return false;
    }
    files->active = true;
    return true;
}

std::wstring DecodeCapturedBytes(const std::vector<unsigned char>& bytes) {
    if (bytes.empty()) return {};
    const char* data = reinterpret_cast<const char*>(bytes.data());
    const int size = static_cast<int>(
        std::min<std::size_t>(bytes.size(),
                              static_cast<std::size_t>(INT_MAX)));
    auto convert = [&](UINT codePage, DWORD flags,
                       std::wstring* output) -> bool {
        const int chars = MultiByteToWideChar(codePage, flags, data, size,
                                              nullptr, 0);
        if (chars <= 0) return false;
        output->resize(static_cast<std::size_t>(chars));
        return MultiByteToWideChar(codePage, flags, data, size,
                                   output->data(), chars) > 0;
    };
    std::wstring text;
    std::size_t offset = 0;
    UINT firstCodePage = CP_UTF8;
    DWORD firstFlags = MB_ERR_INVALID_CHARS;
    if (bytes.size() >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB &&
        bytes[2] == 0xBF) {
        offset = 3;
    } else if (bytes.size() >= 2 && bytes[0] == 0xFF && bytes[1] == 0xFE) {
        offset = 2;
        firstCodePage = 1200;  // UTF-16LE handled below.
    }
    if (firstCodePage == 1200) {
        const std::size_t units = (bytes.size() - offset) / 2;
        text.resize(units);
        memcpy(text.data(), bytes.data() + offset, units * 2);
        return text;
    }
    if (offset != 0) {
        const int chars = MultiByteToWideChar(
            CP_UTF8, MB_ERR_INVALID_CHARS,
            reinterpret_cast<const char*>(bytes.data() + offset),
            static_cast<int>(bytes.size() - offset), nullptr, 0);
        if (chars > 0) {
            text.resize(static_cast<std::size_t>(chars));
            MultiByteToWideChar(
                CP_UTF8, MB_ERR_INVALID_CHARS,
                reinterpret_cast<const char*>(bytes.data() + offset),
                static_cast<int>(bytes.size() - offset), text.data(), chars);
            return text;
        }
    }
    if (!convert(firstCodePage, firstFlags, &text) &&
        !convert(CP_OEMCP, 0, &text) &&
        !convert(CP_ACP, 0, &text)) {
        return {};
    }
    return text;
}

std::wstring ReadCapturedFile(const std::wstring& path,
                              std::size_t maxCharacters,
                              TextEncoding encoding) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE |
                                  FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size)) {
        CloseHandle(file);
        return {};
    }
    const std::size_t byteLimit = 96 * 1024;
    const std::size_t toRead = static_cast<std::size_t>(
        std::min<LONGLONG>(size.QuadPart, byteLimit));
    std::vector<unsigned char> bytes(toRead);
    DWORD read = 0;
    const bool ok = toRead == 0 ||
                    ReadFile(file, bytes.data(), static_cast<DWORD>(toRead),
                             &read, nullptr) != FALSE;
    CloseHandle(file);
    if (!ok) return {};
    bytes.resize(read);
    std::wstring text = encoding == TextEncoding::Auto
                            ? DecodeCapturedBytes(bytes)
                            : DecodeTextBytes(bytes, encoding);
    if (text.size() > maxCharacters ||
        size.QuadPart > static_cast<LONGLONG>(read)) {
        if (text.size() > maxCharacters) text.resize(maxCharacters);
        text += L"\n…[输出已截断]";
    }
    return text;
}

void FinishCapture(CaptureFiles* files, Reply* reply,
                   TextEncoding encoding = TextEncoding::Auto) {
    if (!files || !files->active || !reply) return;
    reply->captureRequested = true;
    reply->stdoutText = ReadCapturedFile(files->stdoutPath, 8000, encoding);
    reply->stderrText = ReadCapturedFile(files->stderrPath, 8000, encoding);
    DeleteFileW(files->stdoutPath.c_str());
    DeleteFileW(files->stderrPath.c_str());
    RemoveDirectoryW(files->directory.c_str());
    *files = {};
}

void DiscardCapture(CaptureFiles* files) {
    if (!files || !files->active) return;
    DeleteFileW(files->stdoutPath.c_str());
    DeleteFileW(files->stderrPath.c_str());
    RemoveDirectoryW(files->directory.c_str());
    *files = {};
}

void ReadPipeBounded(HANDLE pipe, std::string* output, std::size_t limit) {
    output->clear();
    if (!pipe || pipe == INVALID_HANDLE_VALUE) return;
    char buffer[8192];
    for (;;) {
        DWORD read = 0;
        if (!ReadFile(pipe, buffer, sizeof(buffer), &read, nullptr) ||
            read == 0) {
            break;
        }
        if (output->size() < limit) {
            const std::size_t remaining = limit - output->size();
            output->append(buffer,
                           (std::min)(remaining,
                                      static_cast<std::size_t>(read)));
        }
    }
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
        startedAt_ = CurrentTimeText();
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

    bool PauseService(const std::wstring& reason, std::wstring* error) {
        if (!started_) {
            if (error) *error = L"服务尚未启动";
            return false;
        }
        std::wstring normalized = SanitizeOneLine(reason);
        if (normalized.size() > 300) normalized.resize(300);
        const std::wstring auditedReason =
            normalized.empty() ? std::wstring(L"未填写") : normalized;
        {
            std::lock_guard<std::mutex> lock(pauseMutex_);
            if (paused_.load()) {
                if (error) *error = L"服务已经处于暂停状态";
                return false;
            }
            pauseReason_ = std::move(normalized);
            pausedAt_ = CurrentTimeText();
            pausedTick_ = GetTickCount64();
            paused_.store(true);
        }
        const std::wstring detail =
            L"服务已由用户暂停｜原因：" + auditedReason;
        audit_.Record(GetCurrentProcessId(), serverImage_, L"ServicePause",
                      L"paused", AuditOutcome::Info, detail, L"",
                      L"ZBroker 窗口（本进程）");
        return true;
    }

    bool ResumeService(std::wstring* error) {
        if (!started_) {
            if (error) *error = L"服务尚未启动";
            return false;
        }
        std::wstring previousReason;
        {
            std::lock_guard<std::mutex> lock(pauseMutex_);
            if (!paused_.load()) {
                if (error) *error = L"服务当前没有暂停";
                return false;
            }
            previousReason = pauseReason_;
            pauseReason_.clear();
            pausedAt_.clear();
            pausedTick_ = 0;
            paused_.store(false);
        }
        audit_.Record(GetCurrentProcessId(), serverImage_, L"ServiceResume",
                      L"running", AuditOutcome::Info,
                      L"服务已恢复｜原暂停原因：" +
                          (previousReason.empty() ? std::wstring(L"未填写")
                                                  : previousReason),
                      L"", L"ZBroker 窗口（本进程）");
        return true;
    }

    ServicePauseSnapshot PauseState() const {
        ServicePauseSnapshot snapshot;
        std::lock_guard<std::mutex> lock(pauseMutex_);
        snapshot.paused = paused_.load();
        snapshot.reason = pauseReason_;
        snapshot.pausedAt = pausedAt_;
        if (snapshot.paused && pausedTick_ != 0) {
            snapshot.durationSeconds =
                (GetTickCount64() - pausedTick_) / 1000;
        }
        return snapshot;
    }

    bool IsPaused() const { return paused_.load(); }

    AuditLog& Audit() { return audit_; }
    const AuditLog& Audit() const { return audit_; }

    void SetConfirmationHandler(ConfirmationHandler handler) {
        std::lock_guard<std::mutex> lock(confirmationMutex_);
        confirmationHandler_ = std::move(handler);
    }

    std::vector<TaskInfo> ListTasks() const {
        std::lock_guard<std::mutex> lock(tasksMutex_);
        std::vector<TaskInfo> result;
        result.reserve(tasks_.size());
        for (const auto& [id, task] : tasks_) {
            TaskInfo info = task->info;
            info.suspended = task->suspended;
            result.push_back(std::move(info));
        }
        std::sort(result.begin(), result.end(),
                  [](const TaskInfo& left, const TaskInfo& right) {
                      return left.id < right.id;
                  });
        return result;
    }

    std::vector<TaskSnapshot> ListTaskSnapshots() const {
        std::lock_guard<std::mutex> lock(tasksMutex_);
        std::vector<TaskSnapshot> result;
        result.reserve(tasks_.size() + completedTasks_.size());
        for (const auto& [id, task] : tasks_) {
            TaskSnapshot snapshot;
            snapshot.info = task->info;
            snapshot.info.suspended = task->suspended;
            snapshot.suspended = task->suspended;
            snapshot.completed = false;
            result.push_back(std::move(snapshot));
        }
        std::sort(result.begin(), result.end(),
                  [](const TaskSnapshot& left, const TaskSnapshot& right) {
                      return left.info.id < right.info.id;
                  });
        for (auto iterator = completedOrder_.rbegin();
             iterator != completedOrder_.rend(); ++iterator) {
            const auto found = completedTasks_.find(*iterator);
            if (found != completedTasks_.end()) {
                result.push_back(found->second);
            }
        }
        return result;
    }

    bool GetTaskSnapshot(std::uint64_t taskId, TaskSnapshot* snapshot,
                         std::wstring* error) const {
        if (!snapshot) return false;
        std::lock_guard<std::mutex> lock(tasksMutex_);
        const auto completed = completedTasks_.find(taskId);
        if (completed != completedTasks_.end()) {
            *snapshot = completed->second;
            return true;
        }
        const auto active = tasks_.find(taskId);
        if (active == tasks_.end()) {
            if (error) *error = L"任务不存在或已经退出";
            return false;
        }
        snapshot->info = active->second->info;
        snapshot->info.suspended = active->second->suspended;
        snapshot->suspended = active->second->suspended;
        snapshot->completed = false;
        return true;
    }

    bool WaitTask(std::uint64_t taskId, std::uint64_t timeoutMs,
                  TaskSnapshot* snapshot, bool* timedOut,
                  std::wstring* error) const {
        if (!snapshot) return false;
        if (timedOut) *timedOut = false;
        const auto start = (std::chrono::steady_clock::now)();
        std::unique_lock<std::mutex> lock(tasksMutex_);
        for (;;) {
            const auto completed = completedTasks_.find(taskId);
            if (completed != completedTasks_.end()) {
                *snapshot = completed->second;
                return true;
            }
            if (tasks_.find(taskId) == tasks_.end()) {
                if (error) *error = L"任务不存在或已经退出";
                return false;
            }
            if (IsStopping()) {
                if (error) *error = L"服务正在停止";
                return false;
            }
            auto waitFor = std::chrono::milliseconds(100);
            if (timeoutMs != 0) {
                const auto elapsed =
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        (std::chrono::steady_clock::now)() - start);
                if (elapsed.count() >=
                    static_cast<long long>((std::min)(
                        timeoutMs,
                        static_cast<std::uint64_t>(
                            (std::numeric_limits<long long>::max)())))) {
                    if (timedOut) *timedOut = true;
                    if (error) *error = L"等待任务完成超时";
                    return false;
                }
                const auto remaining = std::chrono::milliseconds(
                    static_cast<long long>((std::min)(
                        timeoutMs - static_cast<std::uint64_t>(elapsed.count()),
                        static_cast<std::uint64_t>(100))));
                waitFor = remaining;
            }
            tasksChanged_.wait_for(lock, waitFor);
        }
    }

    bool TerminateTask(std::uint64_t taskId, bool includeTree,
                       std::wstring* error,
                       const std::wstring& reason = {},
                       DWORD actorPid = 0,
                       std::wstring actorImage = {},
                       std::wstring callerImage = {}) {
        auto task = FindTask(taskId, error);
        if (!task) return false;
        if (actorPid == 0) actorPid = GetCurrentProcessId();
        if (actorImage.empty()) actorImage = serverImage_;
        if (callerImage.empty()) {
            callerImage = L"ZBroker 窗口（本进程）";
        }
        std::vector<DWORD> pids = includeTree
                                      ? CollectProcessTree(task->info.pid)
                                      : std::vector<DWORD>{task->info.pid};
        bool ok = true;
        DWORD lastError = ERROR_SUCCESS;
        for (DWORD pid : pids) {
            HANDLE process = pid == task->info.pid
                                 ? task->process
                                 : OpenProcess(PROCESS_TERMINATE, FALSE, pid);
            if (!process) {
                ok = false;
                lastError = GetLastError();
                continue;
            }
            if (!TerminateProcess(process, 1)) {
                ok = false;
                lastError = GetLastError();
            }
            if (pid != task->info.pid) CloseHandle(process);
        }
        const std::wstring reasonText =
            reason.empty() ? L"未填写"
                           : SanitizeOneLine(reason).substr(0, 300);
        const std::wstring detail =
            ok ? (includeTree ? L"已终止任务树" : L"已终止任务")
               : L"部分进程终止失败：" + FormatWin32Error(lastError);
        const std::wstring auditedDetail =
            detail + L"｜终止原因：" + reasonText;
        audit_.Record(actorPid, std::move(actorImage), L"TaskTerminate",
                      TaskTarget(*task),
                      ok ? AuditOutcome::Success
                         : AuditOutcome::Failure,
                      auditedDetail, L"", std::move(callerImage), taskId);
        if (!ok && error) *error = auditedDetail;
        return ok;
    }

    bool SuspendTask(std::uint64_t taskId, bool includeTree,
                     std::wstring* error) {
        return ChangeTaskSuspend(taskId, includeTree, true, error);
    }

    bool ResumeTask(std::uint64_t taskId, bool includeTree,
                    std::wstring* error) {
        return ChangeTaskSuspend(taskId, includeTree, false, error);
    }

private:
    struct ManagedTask {
        explicit ManagedTask(HANDLE processHandle) : process(processHandle) {}
        ~ManagedTask() {
            if (process) CloseHandle(process);
        }
        TaskInfo info;
        HANDLE process = nullptr;
        bool suspended = false;
    };

    static std::wstring TaskTarget(const ManagedTask& task) {
        return L"#" + std::to_wstring(task.info.id) + L" PID " +
               std::to_wstring(task.info.pid);
    }

    std::shared_ptr<ManagedTask> FindTask(std::uint64_t taskId,
                                          std::wstring* error) const {
        std::lock_guard<std::mutex> lock(tasksMutex_);
        const auto found = tasks_.find(taskId);
        if (found == tasks_.end()) {
            if (error) *error = L"任务不存在或已经退出";
            return {};
        }
        return found->second;
    }

    std::uint64_t RegisterTask(HANDLE process, const TaskInfo& info) {
        HANDLE duplicate = nullptr;
        if (!DuplicateHandle(GetCurrentProcess(), process, GetCurrentProcess(),
                             &duplicate, SYNCHRONIZE |
                                              PROCESS_TERMINATE |
                                              PROCESS_SUSPEND_RESUME |
                                              PROCESS_QUERY_LIMITED_INFORMATION,
                             FALSE, 0)) {
            return 0;
        }
        auto task = std::make_shared<ManagedTask>(duplicate);
        task->info = info;
        task->info.id = nextTaskId_.fetch_add(1);
        {
            std::lock_guard<std::mutex> lock(tasksMutex_);
            tasks_[task->info.id] = task;
        }
        return task->info.id;
    }

    void UnregisterTask(std::uint64_t taskId) {
        std::lock_guard<std::mutex> lock(tasksMutex_);
        tasks_.erase(taskId);
    }

    void CompleteTask(std::uint64_t taskId, std::uint32_t exitCode,
                      bool success, std::wstring code,
                      std::wstring message) {
        {
            std::lock_guard<std::mutex> lock(tasksMutex_);
            const auto active = tasks_.find(taskId);
            if (active == tasks_.end()) return;
            TaskSnapshot snapshot;
            snapshot.info = active->second->info;
            snapshot.suspended = active->second->suspended;
            snapshot.completed = true;
            snapshot.success = success;
            snapshot.exitCode = exitCode;
            snapshot.finishedAt = CurrentTimeText();
            snapshot.code = std::move(code);
            snapshot.message = std::move(message);
            tasks_.erase(active);
            completedTasks_[taskId] = std::move(snapshot);
            completedOrder_.push_back(taskId);
            while (completedOrder_.size() > 500) {
                completedTasks_.erase(completedOrder_.front());
                completedOrder_.pop_front();
            }
        }
        tasksChanged_.notify_all();
    }

    std::vector<DWORD> CollectProcessTree(DWORD rootPid) const {
        std::unordered_map<DWORD, std::vector<DWORD>> children;
        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snapshot != INVALID_HANDLE_VALUE) {
            PROCESSENTRY32W entry{sizeof(entry)};
            if (Process32FirstW(snapshot, &entry)) {
                do {
                    children[entry.th32ParentProcessID].push_back(
                        entry.th32ProcessID);
                } while (Process32NextW(snapshot, &entry));
            }
            CloseHandle(snapshot);
        }
        std::vector<DWORD> result;
        std::vector<DWORD> pending{rootPid};
        while (!pending.empty()) {
            const DWORD pid = pending.back();
            pending.pop_back();
            if (std::find(result.begin(), result.end(), pid) != result.end()) {
                continue;
            }
            result.push_back(pid);
            const auto found = children.find(pid);
            if (found != children.end()) {
                pending.insert(pending.end(), found->second.begin(),
                               found->second.end());
            }
        }
        return result;
    }

    bool ChangeTaskSuspend(std::uint64_t taskId, bool includeTree,
                           bool suspend, std::wstring* error) {
        SecurityPolicy policy;
        std::wstring policyError;
        if (!LoadPolicy(&policy, &policyError)) {
            if (error) *error = policyError;
            return false;
        }
        if (!policy.allowSuspend) {
            if (error) *error = L"持久策略禁止挂起/恢复任务";
            return false;
        }
        auto task = FindTask(taskId, error);
        if (!task) return false;
        if (!suspend && IsPaused()) {
            const ServicePauseSnapshot pause = PauseState();
            const std::wstring detail =
                L"服务已由用户暂停，禁止恢复任务｜原因：" +
                (pause.reason.empty() ? std::wstring(L"未填写")
                                      : pause.reason);
            audit_.Record(GetCurrentProcessId(), serverImage_, L"TaskResume",
                          TaskTarget(*task), AuditOutcome::Denied, detail,
                          L"", L"ZBroker 窗口（本进程）", task->info.id);
            if (error) *error = detail;
            return false;
        }

        using NtProcessFn = LONG(NTAPI*)(HANDLE);
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        auto ntProcess = reinterpret_cast<NtProcessFn>(
            ntdll ? GetProcAddress(
                        ntdll, suspend ? "NtSuspendProcess"
                                       : "NtResumeProcess")
                  : nullptr);
        if (!ntProcess) {
            if (error) *error = L"当前系统未导出 NtSuspend/NtResumeProcess";
            return false;
        }

        const std::vector<DWORD> pids =
            includeTree ? CollectProcessTree(task->info.pid)
                        : std::vector<DWORD>{task->info.pid};
        bool ok = true;
        LONG lastStatus = 0;
        for (DWORD pid : pids) {
            HANDLE process =
                pid == task->info.pid
                    ? task->process
                    : OpenProcess(PROCESS_SUSPEND_RESUME, FALSE, pid);
            if (!process) {
                ok = false;
                lastStatus = static_cast<LONG>(GetLastError());
                continue;
            }
            const LONG status = ntProcess(process);
            if (status < 0) {
                ok = false;
                lastStatus = status;
            }
            if (pid != task->info.pid) CloseHandle(process);
        }
        {
            std::lock_guard<std::mutex> lock(tasksMutex_);
            if (ok || suspend) task->suspended = suspend;
        }
        const wchar_t* name = suspend ? L"TaskSuspend" : L"TaskResume";
        const std::wstring detail =
            ok ? (suspend ? (includeTree ? L"已挂起任务树" : L"已挂起任务")
                          : (includeTree ? L"已恢复任务树" : L"已恢复任务"))
               : L"NT 进程操作部分失败，NTSTATUS=0x" +
                     ToHex32(static_cast<DWORD>(lastStatus));
        audit_.Record(GetCurrentProcessId(), serverImage_, name,
                      TaskTarget(*task),
                      ok ? AuditOutcome::Success : AuditOutcome::Failure,
                      detail, L"", L"ZBroker 窗口（本进程）",
                      task->info.id);
        if (!ok && error) *error = detail;
        return ok;
    }

    static std::wstring ToHex32(DWORD value) {
        wchar_t buffer[16]{};
        swprintf_s(buffer, L"%08X", value);
        return buffer;
    }

    ConfirmationDecision RequestConfirmation(const std::wstring& title,
                                             const std::wstring& message,
                                             const std::wstring& reasonLabel = {},
                                             const std::wstring& reasonPlaceholder = {}) {
        ConfirmationHandler handler;
        {
            std::lock_guard<std::mutex> lock(confirmationMutex_);
            handler = confirmationHandler_;
        }
        if (!handler) return {};
        ConfirmationRequest request;
        request.title = title;
        request.message = message;
        request.reasonLabel = reasonLabel;
        request.reasonPlaceholder = reasonPlaceholder;
        ConfirmationDecision decision = handler(request);
        decision.reason = SanitizeOneLine(std::move(decision.reason));
        if (decision.reason.size() > 300) decision.reason.resize(300);
        return decision;
    }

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

                busyWorkers_.fetch_add(1);
                HandleConnection(pipe, event);
                busyWorkers_.fetch_sub(1);
                DisconnectNamedPipe(pipe);
            }
            CloseHandle(event);
        }
        CloseHandle(pipe);
        if (activeWorkers_.fetch_sub(1) == 1) SetEvent(stoppedEvent_);
    }

    static bool CommandAllowedWhilePaused(const Message& message) {
        switch (message.command) {
            case Command::Status:
            case Command::ListCapabilities:
            case Command::GetEnvironment:
            case Command::ListTasks:
            case Command::GetTaskStatus:
            case Command::TerminateTask:
            case Command::SuspendTask:
            case Command::KillProcess:
            case Command::ShutdownService:
                return true;
            case Command::RunSystemOperation: {
                if (message.arguments.size() < 2) return false;
                const SystemOperationSpec* operation =
                    FindSystemOperation(message.arguments[1]);
                return operation &&
                       operation->risk == SystemOperationRisk::ReadOnly;
            }
            default:
                return false;
        }
    }

    void HandleConnection(HANDLE pipe, HANDLE event) {
        DWORD clientPid = 0;
        GetNamedPipeClientProcessId(pipe, &clientPid);
        std::wstring clientImage =
            CanonicalPath(ProcessImagePath(clientPid));
        const std::wstring auditImage =
            clientImage.empty() ? L"PID " + std::to_wstring(clientPid)
                                : clientImage;

        if (IsPaused()) {
            SecurityPolicy pausePolicy;
            std::wstring pausePolicyError;
            if (!LoadPolicy(&pausePolicy, &pausePolicyError) ||
                !pausePolicy.allowBasicResponsesWhilePaused) {
                audit_.Record(
                    clientPid, auditImage, L"ServicePaused", L"",
                    AuditOutcome::Denied,
                    L"服务已暂停且基础响应已关闭；连接静默断开");
                return;
            }
        }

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
            SendReply(pipe, event, Command::Status,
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
            SendReply(pipe, event, Command::Status,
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

        SecurityPolicy policy;
        std::wstring policyError;
        if (!LoadPolicy(&policy, &policyError)) {
            audit_.Record(clientPid, auditImage, CommandName(command), L"",
                          AuditOutcome::Denied,
                          L"安全策略加载失败：" + policyError);
            SendReply(pipe, event, command,
                      ErrorReply(L"POLICY_ERROR", policyError));
            return;
        }
        const bool uiOrigin = clientPid == GetCurrentProcessId();
        if (IsPaused()) {
            const ServicePauseSnapshot pause = PauseState();
            if (!policy.allowBasicResponsesWhilePaused) {
                audit_.Record(
                    clientPid, auditImage, CommandName(command), L"",
                    AuditOutcome::Denied,
                    L"服务已暂停且基础响应已关闭；请求未响应");
                return;
            }
            if (!CommandAllowedWhilePaused(message)) {
                const std::wstring detail =
                    L"服务已由用户暂停，禁止执行 " +
                    std::wstring(CommandName(command)) + L"｜原因：" +
                    (pause.reason.empty() ? std::wstring(L"未填写")
                                          : pause.reason);
                audit_.Record(clientPid, auditImage, CommandName(command),
                              L"", AuditOutcome::Denied, detail, L"",
                              CallerImageFor(clientPid));
                Reply pausedReply =
                    ErrorReply(L"SERVICE_PAUSED", detail);
                SendReply(pipe, event, command, pausedReply);
                return;
            }
        }
        const std::wstring callerImage = CallerImageFor(clientPid);
        if (!uiOrigin && !CallerAllowed(policy, callerImage)) {
            const std::wstring detail =
                L"调用者策略拒绝：" + callerImage;
            audit_.Record(clientPid, auditImage, CommandName(command), L"",
                          AuditOutcome::Denied, detail, L"", callerImage);
            SendReply(pipe, event, command,
                      ErrorReply(L"CALLER_DENIED", detail));
            return;
        }

        Reply reply;
        bool stopAfterReply = false;
        switch (command) {
            case Command::Status:
                reply = HandleStatus(clientPid, auditImage, policy,
                                     message.arguments);
                break;
            case Command::ListCapabilities:
                reply = HandleListCapabilities(clientPid, auditImage, policy,
                                               message.arguments);
                break;
            case Command::GetEnvironment:
                reply = HandleGetEnvironment(clientPid, auditImage,
                                             message.arguments);
                break;
            case Command::RunSystemOperation:
                reply = HandleSystemOperation(
                    clientPid, auditImage, policy, callerImage, uiOrigin,
                    message.arguments);
                break;
            case Command::KillProcess:
                reply = HandleKill(clientPid, auditImage, policy,
                                   callerImage, uiOrigin, message.arguments);
                break;
            case Command::TerminateTask:
                reply = HandleTerminateTask(clientPid, auditImage, policy,
                                            callerImage, uiOrigin,
                                            message.arguments);
                break;
            case Command::ListTasks:
                reply = HandleListTasks(message.arguments);
                break;
            case Command::GetTaskStatus:
                reply = HandleGetTaskStatus(message.arguments);
                break;
            case Command::WaitTask:
                reply = HandleWaitTask(message.arguments);
                break;
            case Command::SuspendTask:
                reply = HandleTaskSuspendResume(
                    clientPid, auditImage, callerImage, message.arguments,
                    true);
                break;
            case Command::ResumeTask:
                reply = HandleTaskSuspendResume(
                    clientPid, auditImage, callerImage, message.arguments,
                    false);
                break;
            case Command::ShutdownService:
                reply = HandleShutdownService(
                    clientPid, auditImage, policy, callerImage,
                    message.arguments);
                stopAfterReply = reply.ok;
                break;
            case Command::RunProcess:
                reply = HandleRun(clientPid, auditImage, policy, callerImage,
                                  uiOrigin, message.arguments);
                break;
            case Command::RunInteractive:
                HandleInteractive(pipe, event, clientPid, auditImage, policy,
                                  callerImage, uiOrigin, message.arguments);
                return;
            default:
                reply = ErrorReply(L"UNKNOWN_COMMAND", L"未知命令");
                audit_.Record(clientPid, auditImage, CommandName(command), L"",
                              AuditOutcome::Denied, L"拒绝：未知命令");
                break;
        }
        SendReply(pipe, event, command, reply);
        if (stopAfterReply) RequestStop();
    }

    void HandleInteractive(HANDLE pipe, HANDLE event, DWORD clientPid,
                           const std::wstring& clientImage,
                           const SecurityPolicy& policy,
                           const std::wstring& callerImage, bool uiOrigin,
                           const std::vector<std::wstring>& arguments) {
        std::mutex writeMutex;
        std::atomic<bool> finalSent{false};
        auto sendFinal = [&](const Reply& reply) {
            bool expected = false;
            if (!finalSent.compare_exchange_strong(expected, true)) return;
            std::vector<std::uint8_t> frame;
            if (!EncodeReply(Command::RunInteractive, reply, &frame)) return;
            std::lock_guard<std::mutex> lock(writeMutex);
            if (IsStopping()) WriteFrameBestEffort(pipe, event, frame);
            else WriteFrame(pipe, event, stopEvent_, frame);
        };
        auto reject = [&](const std::wstring& code,
                          const std::wstring& detail,
                          const std::wstring& privilege,
                          const std::wstring& target = {}) {
            audit_.Record(clientPid, clientImage, L"RunInteractive", target,
                          AuditOutcome::Denied, detail, privilege,
                          callerImage);
            Reply reply = ErrorReply(code, detail);
            reply.privilege = privilege;
            sendFinal(reply);
        };
        auto sendRedirectResult = [&](bool ok,
                                      const std::wstring& detail) {
            Message message;
            message.command = Command::SessionRedirect;
            message.arguments = {ok ? L"1" : L"0",
                                 SanitizeOneLine(detail)};
            std::vector<std::uint8_t> frame;
            if (!EncodeMessage(message, &frame)) return;
            std::lock_guard<std::mutex> lock(writeMutex);
            if (!IsStopping()) {
                WriteFrame(pipe, event, stopEvent_, frame);
            }
        };

        if (arguments.size() != 5) {
            reject(L"INVALID_ARGUMENTS", L"交互运行参数数量无效", L"");
            return;
        }
        PrivilegeLevel privilege{};
        if (!ParsePrivilege(arguments[1], &privilege)) {
            reject(L"INVALID_PRIVILEGE",
                   L"未知权限级别：" + arguments[1], L"");
            return;
        }
        const std::wstring privilegeName = PrivilegeWireName(privilege);
        RunOptions options;
        options.interactive = true;
        std::wstringstream flags(arguments[2]);
        std::wstring flag;
        while (std::getline(flags, flag, L',')) {
            if (flag == L"interactive") {
                continue;
            } else if (flag == L"window") {
                options.visibleWindow = true;
            } else if (flag == L"console") {
                options.consoleMode = ConsoleMode::Create;
            } else if (flag.rfind(L"console=", 0) == 0) {
                std::wstring consoleError;
                if (!ParseConsoleMode(flag.substr(8), &options.consoleMode,
                                      &options.consoleAttachPid,
                                      &consoleError)) {
                    reject(L"INVALID_RUN_OPTION", consoleError,
                           privilegeName, arguments[3]);
                    return;
                }
            } else if (flag.rfind(L"encoding=", 0) == 0) {
                if (!ParseTextEncoding(flag.substr(9), &options.encoding)) {
                    reject(L"INVALID_ENCODING",
                           L"未知编码：" + flag.substr(9), privilegeName,
                           arguments[3]);
                    return;
                }
            } else if (!flag.empty()) {
                reject(L"INVALID_RUN_OPTION", L"未知会话标志：" + flag,
                       privilegeName, arguments[3]);
                return;
            }
        }
        if (options.visibleWindow ||
            options.consoleMode != ConsoleMode::None) {
            reject(L"CONSOLE_MODE_CONFLICT",
                   L"交互 STDIO 使用匿名管道，不能同时绑定真实控制台；"
                   L"请去掉窗口/控制台参数，或改用非交互控制台模式",
                   privilegeName, arguments[3]);
            return;
        }
        const std::wstring& commandLine = arguments[3];
        const std::wstring& workingDirectory = arguments[4];
        const bool tierAllowed =
            privilege == PrivilegeLevel::Admin
                ? policy.allowAdmin
                : privilege == PrivilegeLevel::TrustedInstaller
                      ? policy.allowTrustedInstaller
                      : privilege == PrivilegeLevel::Standard
                            ? policy.allowStandard
                            : policy.allowGuest;
        if (!tierAllowed) {
            reject(L"PRIVILEGE_DENIED",
                   L"持久策略禁止权限层：" + privilegeName, privilegeName,
                   commandLine);
            return;
        }
        if (!policy.allowCapture) {
            reject(L"CAPTURE_DENIED",
                   L"持久策略禁止交互式输出中转（AllowCapture）",
                   privilegeName, commandLine);
            return;
        }
        if (options.visibleWindow && !policy.allowWindow) {
            reject(L"WINDOW_MODE_DENIED",
                   L"持久策略禁止自然窗口启动类（AllowWindow）",
                   privilegeName, commandLine);
            return;
        }
        if (commandLine.empty() || commandLine.size() >= 32767) {
            reject(L"INVALID_COMMAND", L"命令行无效", privilegeName,
                   commandLine);
            return;
        }
        const DWORD directoryAttributes =
            GetFileAttributesW(workingDirectory.c_str());
        if (workingDirectory.empty() ||
            directoryAttributes == INVALID_FILE_ATTRIBUTES ||
            (directoryAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            reject(L"INVALID_WORKING_DIRECTORY", L"工作目录不可用",
                   privilegeName, commandLine);
            return;
        }
        const bool needsConfirmation =
            policy.confirmRun ||
            (privilege == PrivilegeLevel::TrustedInstaller &&
             policy.confirmTrustedInstaller);
        if (!uiOrigin && needsConfirmation) {
            const std::wstring prompt =
                L"调用者：" + callerImage + L"\n执行权限：" +
                PrivilegeDisplayName(privilege) + L"\n工作目录：" +
                workingDirectory + L"\n交互模式：实时转发 stdin/stdout/stderr\n\n命令：\n" +
                commandLine + L"\n\n确认允许执行吗？";
            const ConfirmationDecision decision =
                RequestConfirmation(L"ZBroker 交互命令确认", prompt);
            if (!decision.confirmed) {
                const std::wstring detail =
                    L"用户拒绝执行交互命令｜原因：" +
                    (decision.reason.empty() ? L"未填写"
                                             : decision.reason);
                reject(L"USER_DENIED", detail,
                       privilegeName, commandLine);
                return;
            }
        }

        SECURITY_ATTRIBUTES inherit{sizeof(inherit)};
        inherit.bInheritHandle = TRUE;
        HANDLE childInputRead = nullptr, childInputWrite = nullptr;
        HANDLE childOutputRead = nullptr, childOutputWrite = nullptr;
        HANDLE childErrorRead = nullptr, childErrorWrite = nullptr;
        auto closePair = [](HANDLE* first, HANDLE* second) {
            if (*first && *first != INVALID_HANDLE_VALUE) {
                CloseHandle(*first);
                *first = nullptr;
            }
            if (*second && *second != INVALID_HANDLE_VALUE) {
                CloseHandle(*second);
                *second = nullptr;
            }
        };
        if (IsPaused()) {
            const ServicePauseSnapshot pause = PauseState();
            const std::wstring detail =
                L"服务已由用户暂停，禁止创建交互任务｜原因：" +
                (pause.reason.empty() ? std::wstring(L"未填写")
                                      : pause.reason);
            reject(L"SERVICE_PAUSED", detail, privilegeName, commandLine);
            return;
        }
        if (!CreatePipe(&childInputRead, &childInputWrite, &inherit, 0) ||
            !CreatePipe(&childOutputRead, &childOutputWrite, &inherit, 0) ||
            !CreatePipe(&childErrorRead, &childErrorWrite, &inherit, 0)) {
            const std::wstring detail =
                L"创建交互管道失败：" + FormatWin32Error(GetLastError());
            closePair(&childInputRead, &childInputWrite);
            closePair(&childOutputRead, &childOutputWrite);
            closePair(&childErrorRead, &childErrorWrite);
            reject(L"PIPE_FAILED", detail, privilegeName, commandLine);
            return;
        }
        SetHandleInformation(childInputWrite, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(childOutputRead, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(childErrorRead, HANDLE_FLAG_INHERIT, 0);

        ProcessStdio stdio{childInputRead, childOutputWrite, childErrorWrite};
        PROCESS_INFORMATION process{};
        std::wstring launchError;
        if (!LaunchProcessWithPrivilege(
                privilege, commandLine, workingDirectory, &process,
                &launchError, options.visibleWindow, &stdio)) {
            closePair(&childInputRead, &childInputWrite);
            closePair(&childOutputRead, &childOutputWrite);
            closePair(&childErrorRead, &childErrorWrite);
            const std::wstring detail =
                std::wstring(PrivilegeDisplayName(privilege)) +
                L" 权限启动失败：" + launchError;
            audit_.Record(clientPid, clientImage, L"RunInteractive",
                          commandLine, AuditOutcome::Failure, detail,
                          privilegeName, callerImage);
            Reply reply = ErrorReply(L"CREATE_PROCESS_FAILED", detail);
            reply.privilege = privilegeName;
            sendFinal(reply);
            return;
        }
        if (process.hThread) CloseHandle(process.hThread);
        CloseHandle(childInputRead);
        childInputRead = nullptr;
        CloseHandle(childOutputWrite);
        childOutputWrite = nullptr;
        CloseHandle(childErrorWrite);
        childErrorWrite = nullptr;

        TaskInfo taskInfo;
        taskInfo.pid = process.dwProcessId;
        taskInfo.privilege = privilegeName;
        taskInfo.command = commandLine;
        taskInfo.workingDirectory = workingDirectory;
        taskInfo.callerImage = callerImage;
        taskInfo.startedAt = CurrentTimeText();
        taskInfo.uiOrigin = uiOrigin;
        const std::uint64_t taskId =
            RegisterTask(process.hProcess, taskInfo);
        if (taskId == 0) {
            TerminateProcess(process.hProcess, 1);
            CloseHandle(process.hProcess);
            closePair(&childInputWrite, &childOutputRead);
            closePair(&childErrorRead, &childErrorWrite);
            reject(L"TASK_REGISTRATION_FAILED", L"无法登记交互任务",
                   privilegeName, commandLine);
            return;
        }

        std::mutex childInputMutex;
        std::mutex bridgeMutex;
        HANDLE bridgeInputWrite = nullptr;
        PROCESS_INFORMATION bridgeProcess{};
        HANDLE bridgeOutputRead = nullptr;
        std::thread bridgeInputThread;
        std::atomic<bool> redirected{false};
        std::atomic<bool> redirectAccepted{false};

        auto startConsoleBridge =
            [&](TextEncoding bridgeEncoding, PROCESS_INFORMATION* outProcess,
                HANDLE* toBridgeWrite, HANDLE* fromBridgeRead,
                std::wstring* bridgeError) -> bool {
            *outProcess = {};
            *toBridgeWrite = nullptr;
            *fromBridgeRead = nullptr;
            SECURITY_ATTRIBUTES bridgeInherit{sizeof(bridgeInherit)};
            bridgeInherit.bInheritHandle = TRUE;
            HANDLE helperInputRead = nullptr;
            HANDLE helperInputWrite = nullptr;
            HANDLE helperOutputRead = nullptr;
            HANDLE helperOutputWrite = nullptr;
            auto closeBridgeHandles = [&] {
                if (helperInputRead) CloseHandle(helperInputRead);
                if (helperInputWrite) CloseHandle(helperInputWrite);
                if (helperOutputRead) CloseHandle(helperOutputRead);
                if (helperOutputWrite) CloseHandle(helperOutputWrite);
                helperInputRead = helperInputWrite = nullptr;
                helperOutputRead = helperOutputWrite = nullptr;
            };
            if (!CreatePipe(&helperInputRead, &helperInputWrite,
                            &bridgeInherit, 0) ||
                !CreatePipe(&helperOutputRead, &helperOutputWrite,
                            &bridgeInherit, 0) ||
                !SetHandleInformation(helperInputWrite,
                                      HANDLE_FLAG_INHERIT, 0) ||
                !SetHandleInformation(helperOutputRead,
                                      HANDLE_FLAG_INHERIT, 0)) {
                const DWORD code = GetLastError();
                closeBridgeHandles();
                if (bridgeError) {
                    *bridgeError = L"创建控制台桥接管道失败：" +
                                   FormatWin32Error(code);
                }
                return false;
            }
            const std::wstring self = GetModulePath();
            const std::wstring helperLine =
                QuoteArgument(self) + L" --console-bridge " +
                QuoteArgument(
                    TextEncodingWireName(bridgeEncoding));
            ProcessStdio bridgeStdio{helperInputRead, helperOutputWrite,
                                     helperOutputWrite};
            std::wstring launchError;
            if (!LaunchProcessWithPrivilege(
                    PrivilegeLevel::Admin, helperLine, workingDirectory,
                    outProcess, &launchError, true, &bridgeStdio,
                    DETACHED_PROCESS)) {
                closeBridgeHandles();
                if (bridgeError) {
                    *bridgeError = L"启动控制台桥接 helper 失败：" +
                                   launchError;
                }
                return false;
            }
            CloseHandle(helperInputRead);
            helperInputRead = nullptr;
            CloseHandle(helperOutputWrite);
            helperOutputWrite = nullptr;
            if (outProcess->hThread) {
                CloseHandle(outProcess->hThread);
                outProcess->hThread = nullptr;
            }

            ConsoleBridgeFrame readyFrame{};
            std::vector<std::uint8_t> readyPayload;
            const bool ready =
                ReadConsoleBridgeFrame(helperOutputRead, &readyFrame,
                                       &readyPayload) &&
                readyFrame == ConsoleBridgeFrame::Ready;
            if (!ready) {
                std::wstring detail =
                    L"控制台桥接 helper 未进入就绪状态";
                if (readyFrame == ConsoleBridgeFrame::Failure &&
                    readyPayload.size() >= sizeof(wchar_t)) {
                    detail.clear();
                    const std::size_t units =
                        readyPayload.size() / sizeof(wchar_t);
                    detail.resize(units);
                    memcpy(detail.data(), readyPayload.data(),
                           units * sizeof(wchar_t));
                }
                TerminateProcess(outProcess->hProcess, 1);
                WaitForSingleObject(outProcess->hProcess, 1000);
                CloseHandle(outProcess->hProcess);
                CloseHandle(helperInputWrite);
                CloseHandle(helperOutputRead);
                *outProcess = {};
                if (bridgeError) *bridgeError = detail;
                return false;
            }
            *toBridgeWrite = helperInputWrite;
            *fromBridgeRead = helperOutputRead;
            return true;
        };

        auto sendStream = [&](Command command, HANDLE readHandle) {
            std::vector<std::uint8_t> bytes(8192);
            DWORD read = 0;
            while (ReadFile(readHandle, bytes.data(),
                            static_cast<DWORD>(bytes.size()), &read, nullptr) &&
                   read > 0) {
                if (redirected.load()) {
                    std::lock_guard<std::mutex> bridgeLock(bridgeMutex);
                    if (!bridgeInputWrite) break;
                    const ConsoleBridgeFrame frame =
                        command == Command::SessionOutput
                            ? ConsoleBridgeFrame::Output
                            : ConsoleBridgeFrame::Error;
                    if (!WriteConsoleBridgeFrame(
                            bridgeInputWrite, frame, bytes.data(), read)) {
                        break;
                    }
                    continue;
                }
                Message message;
                message.command = command;
                message.arguments = {Base64Encode(bytes.data(), read)};
                std::vector<std::uint8_t> frame;
                if (!EncodeMessage(message, &frame)) continue;
                std::lock_guard<std::mutex> lock(writeMutex);
                if (IsStopping()) break;
                if (WriteFrame(pipe, event, stopEvent_, frame) !=
                    IoOutcome::Ok) {
                    break;
                }
            }
        };
        std::thread stdoutThread(sendStream, Command::SessionOutput,
                                 childOutputRead);
        std::thread stderrThread(sendStream, Command::SessionError,
                                 childErrorRead);

        std::atomic<bool> sessionDone{false};
        HANDLE inputEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        std::thread inputThread([&] {
            bool stdinOpen = true;
            while (!sessionDone.load() && !IsStopping() && inputEvent) {
                DWORD available = 0;
                if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &available,
                                   nullptr)) {
                    break;
                }
                if (available == 0) {
                    Sleep(5);
                    continue;
                }
                std::vector<std::uint8_t> frame;
                if (ReadFrame(pipe, inputEvent, stopEvent_, &frame) !=
                    IoOutcome::Ok) {
                    break;
                }
                Message message;
                if (!DecodeMessage(frame.data(), frame.size(), &message)) break;
                if (message.command == Command::SessionInput) {
                    std::vector<std::uint8_t> bytes;
                    if (message.arguments.empty() ||
                        !Base64Decode(message.arguments[0], &bytes)) {
                        break;
                    }
                    std::lock_guard<std::mutex> inputLock(childInputMutex);
                    if (!childInputWrite) break;
                    std::size_t offset = 0;
                    bool writeOk = true;
                    while (offset < bytes.size()) {
                        DWORD written = 0;
                        const DWORD chunk = static_cast<DWORD>(std::min<
                            std::size_t>(bytes.size() - offset, 8192));
                        if (!WriteFile(childInputWrite, bytes.data() + offset,
                                       chunk, &written, nullptr) ||
                            written == 0) {
                            writeOk = false;
                            break;
                        }
                        offset += written;
                    }
                    if (!writeOk) break;
                } else if (message.command == Command::SessionEof) {
                    std::lock_guard<std::mutex> inputLock(childInputMutex);
                    if (stdinOpen) {
                        CloseHandle(childInputWrite);
                        childInputWrite = nullptr;
                        stdinOpen = false;
                    }
                } else if (message.command == Command::SessionCancel) {
                    TerminateTask(taskId, true, nullptr);
                    break;
                } else if (message.command ==
                           Command::SessionRedirect) {
                    SecurityPolicy redirectPolicy;
                    std::wstring policyError;
                    if (!LoadPolicy(&redirectPolicy, &policyError)) {
                        sendRedirectResult(
                            false,
                            L"读取持久策略失败：" + policyError);
                        continue;
                    }
                    if (!redirectPolicy.allowConsole) {
                        sendRedirectResult(
                            false,
                            L"持久策略 AllowConsole=0，禁止把运行中任务"
                            L"重定向到真实控制台");
                        continue;
                    }
                    TextEncoding bridgeEncoding = options.encoding;
                    if (!message.arguments.empty()) {
                        TextEncoding requested = TextEncoding::Auto;
                        if (ParseTextEncoding(message.arguments[0],
                                              &requested)) {
                            bridgeEncoding = requested;
                        }
                    }
                    PROCESS_INFORMATION startedBridge{};
                    HANDLE startedInputWrite = nullptr;
                    HANDLE startedOutputRead = nullptr;
                    std::wstring bridgeError;
                    if (!startConsoleBridge(
                            bridgeEncoding, &startedBridge,
                            &startedInputWrite, &startedOutputRead,
                            &bridgeError)) {
                        sendRedirectResult(false, bridgeError);
                        continue;
                    }
                    {
                        std::lock_guard<std::mutex> bridgeLock(
                            bridgeMutex);
                        bridgeProcess = startedBridge;
                        bridgeInputWrite = startedInputWrite;
                        bridgeOutputRead = startedOutputRead;
                        redirected.store(true);
                    }
                    bridgeInputThread = std::thread([&] {
                        for (;;) {
                            ConsoleBridgeFrame frame{};
                            std::vector<std::uint8_t> payload;
                            if (!ReadConsoleBridgeFrame(
                                    bridgeOutputRead, &frame, &payload)) {
                                break;
                            }
                            if (frame != ConsoleBridgeFrame::Input ||
                                payload.empty()) {
                                continue;
                            }
                            std::lock_guard<std::mutex> inputLock(
                                childInputMutex);
                            if (!childInputWrite) break;
                            std::size_t offset = 0;
                            while (offset < payload.size()) {
                                DWORD written = 0;
                                const DWORD chunk = static_cast<DWORD>(
                                    (std::min)(
                                        payload.size() - offset,
                                        static_cast<std::size_t>(8192)));
                                if (!WriteFile(
                                        childInputWrite,
                                        payload.data() + offset, chunk,
                                        &written, nullptr) ||
                                    written == 0) {
                                    return;
                                }
                                offset += written;
                            }
                        }
                    });
                    const std::wstring detail =
                        L"PID " +
                        std::to_wstring(process.dwProcessId) +
                        L" 的 STDIO 已重定向到新控制台";
                    sendRedirectResult(true, detail);
                    Reply redirectedReply;
                    redirectedReply.ok = true;
                    redirectedReply.code = L"REDIRECTED";
                    redirectedReply.message = detail;
                    redirectedReply.pid = process.dwProcessId;
                    redirectedReply.taskId = taskId;
                    redirectedReply.privilege = privilegeName;
                    sendFinal(redirectedReply);
                    audit_.Record(
                        clientPid, clientImage, L"SessionRedirect",
                        commandLine, AuditOutcome::Success, detail,
                        privilegeName, callerImage, taskId);
                    redirectAccepted.store(true);
                    break;
                }
            }
            if (!redirectAccepted.load()) {
                std::lock_guard<std::mutex> inputLock(childInputMutex);
                if (stdinOpen && childInputWrite) {
                    CloseHandle(childInputWrite);
                    childInputWrite = nullptr;
                }
            }
            if (!sessionDone.load() && !IsStopping() &&
                !redirectAccepted.load()) {
                TerminateTask(taskId, true, nullptr);
            }
        });

        Message started;
        started.command = Command::SessionStarted;
        started.arguments = {std::to_wstring(process.dwProcessId),
                             std::to_wstring(taskId), privilegeName};
        std::vector<std::uint8_t> startedFrame;
        if (EncodeMessage(started, &startedFrame)) {
            std::lock_guard<std::mutex> lock(writeMutex);
            WriteFrame(pipe, event, stopEvent_, startedFrame);
        }

        const HANDLE waits[] = {process.hProcess, stopEvent_};
        const DWORD wait =
            WaitForMultipleObjects(2, waits, FALSE, INFINITE);
        sessionDone.store(true);
        if (wait == WAIT_OBJECT_0 + 1) {
            TerminateTask(taskId, true, nullptr);
            WaitForSingleObject(process.hProcess, 5000);
        } else {
            // If the root shell exits while descendants still hold inherited
            // STDIO handles, reader threads would never reach EOF. The
            // interactive session owns its whole tree, so close it out.
            for (const DWORD pid : CollectProcessTree(process.dwProcessId)) {
                if (pid == process.dwProcessId) continue;
                HANDLE child = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
                if (child) {
                    TerminateProcess(child, 1);
                    CloseHandle(child);
                }
            }
        }
        if (inputThread.joinable()) {
            if (inputEvent) CancelSynchronousIo(inputThread.native_handle());
            inputThread.join();
        }
        if (stdoutThread.joinable()) stdoutThread.join();
        if (stderrThread.joinable()) stderrThread.join();
        if (redirected.load()) {
            {
                std::lock_guard<std::mutex> bridgeLock(bridgeMutex);
                if (bridgeInputWrite) {
                    WriteConsoleBridgeFrame(
                        bridgeInputWrite,
                        ConsoleBridgeFrame::Shutdown, nullptr, 0);
                    CloseHandle(bridgeInputWrite);
                    bridgeInputWrite = nullptr;
                }
            }
            if (bridgeProcess.hProcess) {
                if (WaitForSingleObject(bridgeProcess.hProcess, 3000) !=
                    WAIT_OBJECT_0) {
                    TerminateProcess(bridgeProcess.hProcess, 1);
                    WaitForSingleObject(bridgeProcess.hProcess, 1000);
                }
                CloseHandle(bridgeProcess.hProcess);
                bridgeProcess.hProcess = nullptr;
            }
            if (bridgeInputThread.joinable()) bridgeInputThread.join();
            if (bridgeOutputRead) {
                CloseHandle(bridgeOutputRead);
                bridgeOutputRead = nullptr;
            }
        }
        {
            std::lock_guard<std::mutex> inputLock(childInputMutex);
            if (childInputWrite) {
                CloseHandle(childInputWrite);
                childInputWrite = nullptr;
            }
        }
        DWORD exitCode = static_cast<DWORD>(-1);
        GetExitCodeProcess(process.hProcess, &exitCode);
        CloseHandle(process.hProcess);
        closePair(&childOutputRead, &childErrorRead);
        if (inputEvent) CloseHandle(inputEvent);

        Reply finalReply;
        finalReply.pid = process.dwProcessId;
        finalReply.taskId = taskId;
        finalReply.exitCode = exitCode;
        finalReply.privilege = privilegeName;
        const AuditOutcome outcome =
            exitCode == 0 ? AuditOutcome::Success : AuditOutcome::Failure;
        finalReply.ok = exitCode == 0;
        finalReply.code =
            exitCode == 0 ? L"OK" : L"PROCESS_EXIT_NONZERO";
        finalReply.message =
            exitCode == 0 ? L"交互任务执行成功"
                          : L"交互任务退出码 " + std::to_wstring(exitCode);
        CompleteTask(taskId, exitCode, finalReply.ok, finalReply.code,
                     finalReply.message);
        audit_.Record(clientPid, clientImage, L"RunInteractive", commandLine,
                      outcome,
                      L"任务 #" + std::to_wstring(taskId) +
                          L" 退出码 " + std::to_wstring(exitCode),
                      privilegeName, callerImage, taskId);
        sendFinal(finalReply);
    }

    json::Value BuildStatusJson(const SecurityPolicy& policy) const {
        const ServicePauseSnapshot pause = PauseState();
        const ULONGLONG uptimeSeconds =
            (GetTickCount64() - startedTick_) / 1000;

        json::Value root = json::Value::MakeObject();
        json::Value service = json::Value::MakeObject();
        service.Set(L"name", json::Value::MakeString(L"ZBroker"));
        service.Set(L"version", json::Value::MakeString(kBrokerVersion));
        service.Set(
            L"protocolVersion",
            json::Value::MakeNumber(std::to_wstring(kProtocolVersion)));
        service.Set(L"instance",
                    json::Value::MakeString(
                        ActiveInstance().IsDefault() ? L"default"
                                                     : ActiveInstance().id));
        service.Set(L"pid", json::Value::MakeNumber(
                                std::to_wstring(GetCurrentProcessId())));
        service.Set(L"image", json::Value::MakeString(serverImage_));
        service.Set(L"startedAt", json::Value::MakeString(startedAt_));
        service.Set(L"uptimeSeconds",
                    json::Value::MakeNumber(std::to_wstring(uptimeSeconds)));
        service.Set(L"stopping", json::Value::MakeBool(IsStopping()));
        service.Set(L"paused", json::Value::MakeBool(pause.paused));
        service.Set(L"pauseReason", json::Value::MakeString(pause.reason));
        service.Set(L"pausedAt", json::Value::MakeString(pause.pausedAt));
        service.Set(
            L"pauseDurationSeconds",
            json::Value::MakeNumber(
                std::to_wstring(pause.durationSeconds)));
        json::Value workers = json::Value::MakeObject();
        workers.Set(L"total",
                    json::Value::MakeNumber(std::to_wstring(kWorkerCount)));
        workers.Set(
            L"ready",
            json::Value::MakeNumber(
                std::to_wstring(activeWorkers_.load())));
        workers.Set(
            L"busy",
            json::Value::MakeNumber(
                std::to_wstring(busyWorkers_.load())));
        service.Set(L"workers", std::move(workers));
        root.Set(L"service", std::move(service));

        const std::vector<TaskSnapshot> tasks = ListTaskSnapshots();
        std::size_t active = 0;
        std::size_t running = 0;
        std::size_t suspended = 0;
        std::size_t completed = 0;
        for (const auto& task : tasks) {
            if (task.completed) {
                ++completed;
            } else {
                ++active;
                if (task.suspended) ++suspended;
                else ++running;
            }
        }
        json::Value taskCounts = json::Value::MakeObject();
        taskCounts.Set(L"active", json::Value::MakeNumber(
                                      std::to_wstring(active)));
        taskCounts.Set(L"running", json::Value::MakeNumber(
                                       std::to_wstring(running)));
        taskCounts.Set(L"suspended", json::Value::MakeNumber(
                                         std::to_wstring(suspended)));
        taskCounts.Set(L"completedRetained",
                       json::Value::MakeNumber(
                           std::to_wstring(completed)));
        root.Set(L"tasks", std::move(taskCounts));

        json::Value audit = json::Value::MakeObject();
        audit.Set(L"total",
                  json::Value::MakeNumber(
                      std::to_wstring(audit_.TotalCount())));
        audit.Set(L"success",
                  json::Value::MakeNumber(
                      std::to_wstring(audit_.SuccessCount())));
        audit.Set(L"denied",
                  json::Value::MakeNumber(
                      std::to_wstring(audit_.DeniedCount())));
        audit.Set(L"failure",
                  json::Value::MakeNumber(
                      std::to_wstring(audit_.FailureCount())));
        audit.Set(
            L"retained",
            json::Value::MakeNumber(
                std::to_wstring(audit_.Snapshot().size())));
        audit.Set(L"lastFileError",
                  json::Value::MakeString(audit_.LastFileError()));
        root.Set(L"audit", std::move(audit));

        json::Value policyJson = json::Value::MakeObject();
        policyJson.Set(L"allowAdmin",
                       json::Value::MakeBool(policy.allowAdmin));
        policyJson.Set(L"allowTrustedInstaller",
                       json::Value::MakeBool(
                           policy.allowTrustedInstaller));
        policyJson.Set(L"allowStandard",
                       json::Value::MakeBool(policy.allowStandard));
        policyJson.Set(L"allowGuest",
                       json::Value::MakeBool(policy.allowGuest));
        policyJson.Set(L"confirmRun",
                       json::Value::MakeBool(policy.confirmRun));
        policyJson.Set(
            L"confirmTrustedInstaller",
            json::Value::MakeBool(policy.confirmTrustedInstaller));
        policyJson.Set(L"confirmKill",
                       json::Value::MakeBool(policy.confirmKill));
        policyJson.Set(L"allowCapture",
                       json::Value::MakeBool(policy.allowCapture));
        policyJson.Set(L"allowWindow",
                       json::Value::MakeBool(policy.allowWindow));
        policyJson.Set(L"allowConsole",
                       json::Value::MakeBool(policy.allowConsole));
        policyJson.Set(L"allowSuspend",
                       json::Value::MakeBool(policy.allowSuspend));
        policyJson.Set(
            L"allowBasicResponsesWhilePaused",
            json::Value::MakeBool(
                policy.allowBasicResponsesWhilePaused));
        policyJson.Set(
            L"callerMode",
            json::Value::MakeString(
                CallerListModeWireName(policy.callerMode)));
        policyJson.Set(
            L"callerCount",
            json::Value::MakeNumber(
                std::to_wstring(policy.callerList.size())));
        root.Set(L"policy", std::move(policyJson));

        root.Set(L"environment",
                 SystemSnapshotToJson(CaptureSystemSnapshot()));

        const json::Value capabilities = BuildCapabilitiesCatalog(
            policy, pause.paused, policy.allowBasicResponsesWhilePaused);
        json::Value capabilitySummary = json::Value::MakeObject();
        capabilitySummary.Set(
            L"catalogVersion",
            json::Value::MakeNumber(L"1"));
        const json::Value* count = capabilities.Find(L"count");
        capabilitySummary.Set(
            L"count", count ? *count : json::Value::MakeNumber(L"0"));
        capabilitySummary.Set(
            L"command", json::Value::MakeString(L"capabilities"));
        root.Set(L"capabilities", std::move(capabilitySummary));
        return root;
    }

    Reply HandleStatus(DWORD clientPid, const std::wstring& clientImage,
                       const SecurityPolicy& policy,
                       const std::vector<std::wstring>& arguments) {
        if (arguments.size() != 1) {
            audit_.Record(clientPid, clientImage, L"Status", L"",
                          AuditOutcome::Denied, L"Status 参数数量无效");
            return ErrorReply(L"INVALID_ARGUMENTS",
                              L"Status 不接受额外参数");
        }
        const ServicePauseSnapshot pause = PauseState();
        const ULONGLONG seconds = (GetTickCount64() - startedTick_) / 1000;
        Reply reply;
        reply.ok = true;
        reply.code = L"OK";
        reply.pid = GetCurrentProcessId();
        reply.taskData = json::Stringify(BuildStatusJson(policy));
        reply.message =
            pause.paused
                ? L"服务已由用户暂停｜原因：" +
                      (pause.reason.empty() ? std::wstring(L"未填写")
                                            : pause.reason)
                : L"管理员服务运行中 · PID " +
                      std::to_wstring(GetCurrentProcessId()) +
                      L" · 已运行 " + std::to_wstring(seconds) + L" 秒";
        audit_.Record(clientPid, clientImage, L"Status", L"",
                      AuditOutcome::Success,
                      pause.paused ? L"成功（服务暂停）" : L"成功");
        return reply;
    }

    Reply HandleListCapabilities(
        DWORD clientPid, const std::wstring& clientImage,
        const SecurityPolicy& policy,
        const std::vector<std::wstring>& arguments) {
        if (arguments.size() != 1) {
            audit_.Record(clientPid, clientImage, L"ListCapabilities", L"",
                          AuditOutcome::Denied,
                          L"ListCapabilities 参数数量无效");
            return ErrorReply(L"INVALID_ARGUMENTS",
                              L"ListCapabilities 不接受额外参数");
        }
        const ServicePauseSnapshot pause = PauseState();
        const json::Value catalog = BuildCapabilitiesCatalog(
            policy, pause.paused, policy.allowBasicResponsesWhilePaused);
        Reply reply;
        reply.ok = true;
        reply.code = L"OK";
        reply.message = L"能力目录已返回";
        reply.taskData = json::Stringify(catalog);
        audit_.Record(clientPid, clientImage, L"ListCapabilities", L"",
                      AuditOutcome::Success, L"成功");
        return reply;
    }

    Reply HandleGetEnvironment(
        DWORD clientPid, const std::wstring& clientImage,
        const std::vector<std::wstring>& arguments) {
        if (arguments.size() != 1) {
            audit_.Record(clientPid, clientImage, L"GetEnvironment", L"",
                          AuditOutcome::Denied,
                          L"GetEnvironment 参数数量无效");
            return ErrorReply(L"INVALID_ARGUMENTS",
                              L"GetEnvironment 不接受额外参数");
        }
        Reply reply;
        reply.ok = true;
        reply.code = L"OK";
        reply.message = L"系统环境快照已返回";
        reply.taskData = SystemSnapshotJson();
        audit_.Record(clientPid, clientImage, L"GetEnvironment", L"",
                      AuditOutcome::Success, L"成功");
        return reply;
    }

    Reply HandleSystemOperation(
        DWORD clientPid, const std::wstring& clientImage,
        const SecurityPolicy& policy, const std::wstring& callerImage,
        bool uiOrigin, const std::vector<std::wstring>& arguments) {
        auto denied = [&](const std::wstring& code,
                          const std::wstring& detail,
                          const std::wstring& privilege,
                          const std::wstring& target) {
            audit_.Record(clientPid, clientImage, L"Operation", target,
                          AuditOutcome::Denied, detail, privilege,
                          callerImage);
            Reply reply = ErrorReply(code, detail);
            if (!privilege.empty()) reply.privilege = privilege;
            return reply;
        };
        if (arguments.size() != 5) {
            return denied(L"INVALID_ARGUMENTS",
                          L"RunSystemOperation 需要操作 ID、权限层、参数与工作目录",
                          L"", L"invalid-arguments");
        }
        const std::wstring& operationId = arguments[1];
        PrivilegeLevel privilege{};
        if (!ParsePrivilege(arguments[2], &privilege)) {
            return denied(L"INVALID_PRIVILEGE",
                          L"未知权限层：" + arguments[2], L"",
                          operationId);
        }
        const std::wstring privilegeName = PrivilegeWireName(privilege);
        const bool tierAllowed =
            privilege == PrivilegeLevel::Admin
                ? policy.allowAdmin
                : privilege == PrivilegeLevel::TrustedInstaller
                      ? policy.allowTrustedInstaller
                      : privilege == PrivilegeLevel::Standard
                            ? policy.allowStandard
                            : policy.allowGuest;
        if (!tierAllowed) {
            return denied(L"PRIVILEGE_DENIED",
                          L"持久策略禁止权限层：" + privilegeName,
                          privilegeName, operationId);
        }
        const SystemOperationSpec* spec = FindSystemOperation(operationId);
        if (!spec) {
            return denied(L"UNKNOWN_OPERATION",
                          L"未知结构化操作：" + operationId,
                          privilegeName, operationId);
        }
        if (arguments[3].size() > kMaxOperationParameters) {
            return denied(L"INVALID_OPERATION_PARAMETERS",
                          L"结构化操作参数超过大小限制",
                          privilegeName, operationId);
        }
        json::Value parameters;
        std::wstring parameterCode;
        std::wstring parameterError;
        if (!ValidateSystemOperation(operationId, arguments[3], &parameters,
                                     &parameterCode, &parameterError)) {
            return denied(parameterCode.empty()
                              ? L"INVALID_OPERATION_PARAMETERS"
                              : parameterCode,
                          parameterError, privilegeName, operationId);
        }
        const std::wstring& workingDirectory = arguments[4];
        const DWORD directoryAttributes =
            GetFileAttributesW(workingDirectory.c_str());
        if (workingDirectory.empty() ||
            directoryAttributes == INVALID_FILE_ATTRIBUTES ||
            (directoryAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            return denied(L"INVALID_WORKING_DIRECTORY",
                          L"结构化操作工作目录不可用", privilegeName,
                          operationId);
        }

        if (spec->risk == SystemOperationRisk::Mutating && !uiOrigin) {
            const bool needsConfirmation =
                policy.confirmRun ||
                (privilege == PrivilegeLevel::TrustedInstaller &&
                 policy.confirmTrustedInstaller);
            if (needsConfirmation) {
                const std::wstring parameterPreview =
                    SanitizeOneLine(arguments[3]).substr(0, 1000);
                const std::wstring prompt =
                    L"调用者：" + callerImage + L"\n权限：" +
                    privilegeName + L"\n操作：" + spec->title + L" (" +
                    operationId + L")\n工作目录：" + workingDirectory +
                    L"\n参数：" + parameterPreview +
                    L"\n\n确认允许执行该结构化系统操作吗？";
                const ConfirmationDecision decision = RequestConfirmation(
                    L"ZBroker 结构化操作确认", prompt,
                    L"拒绝原因（可填写，会写入回复和审计）",
                    L"例如：目标不明、参数不对、来源不可信");
                if (!decision.confirmed) {
                    const std::wstring detail =
                        L"用户拒绝结构化操作｜原因：" +
                        (decision.reason.empty()
                             ? std::wstring(L"未填写")
                             : decision.reason);
                    return denied(L"USER_DENIED", detail, privilegeName,
                                  operationId);
                }
            }
        }

        SECURITY_ATTRIBUTES inherit{sizeof(inherit)};
        inherit.bInheritHandle = TRUE;
        HANDLE childStdinRead = nullptr;
        HANDLE parentStdinWrite = nullptr;
        HANDLE parentStdoutRead = nullptr;
        HANDLE childStdoutWrite = nullptr;
        HANDLE parentStderrRead = nullptr;
        HANDLE childStderrWrite = nullptr;
        auto closeHandles = [&] {
            if (childStdinRead) CloseHandle(childStdinRead);
            if (parentStdinWrite) CloseHandle(parentStdinWrite);
            if (parentStdoutRead) CloseHandle(parentStdoutRead);
            if (childStdoutWrite) CloseHandle(childStdoutWrite);
            if (parentStderrRead) CloseHandle(parentStderrRead);
            if (childStderrWrite) CloseHandle(childStderrWrite);
            childStdinRead = parentStdinWrite = nullptr;
            parentStdoutRead = childStdoutWrite = nullptr;
            parentStderrRead = childStderrWrite = nullptr;
        };
        if (!CreatePipe(&childStdinRead, &parentStdinWrite, &inherit, 0) ||
            !CreatePipe(&parentStdoutRead, &childStdoutWrite, &inherit, 0) ||
            !CreatePipe(&parentStderrRead, &childStderrWrite, &inherit, 0) ||
            !SetHandleInformation(parentStdinWrite, HANDLE_FLAG_INHERIT, 0) ||
            !SetHandleInformation(parentStdoutRead, HANDLE_FLAG_INHERIT, 0) ||
            !SetHandleInformation(parentStderrRead, HANDLE_FLAG_INHERIT, 0)) {
            const DWORD pipeError = GetLastError();
            closeHandles();
            return denied(L"OPERATION_PIPE_FAILED",
                          L"创建结构化操作管道失败：" +
                              FormatWin32Error(pipeError),
                          privilegeName, operationId);
        }

        if (spec->risk == SystemOperationRisk::Mutating && IsPaused()) {
            const ServicePauseSnapshot pause = PauseState();
            const std::wstring detail =
                L"服务已由用户暂停，禁止执行变更型结构化操作｜原因：" +
                (pause.reason.empty() ? std::wstring(L"未填写")
                                      : pause.reason);
            closeHandles();
            return denied(L"SERVICE_PAUSED", detail, privilegeName,
                          operationId);
        }

        const std::wstring self = GetModulePath();
        const std::wstring helperLine =
            QuoteArgument(self) + L" --system-op " +
            QuoteArgument(operationId);
        ProcessStdio stdio{childStdinRead, childStdoutWrite,
                           childStderrWrite};
        PROCESS_INFORMATION process{};
        std::wstring launchError;
        if (!LaunchProcessWithPrivilege(privilege, helperLine,
                                        workingDirectory, &process,
                                        &launchError, false, &stdio)) {
            closeHandles();
            const std::wstring detail =
                L"启动结构化操作 helper 失败：" + launchError;
            audit_.Record(clientPid, clientImage, L"Operation", operationId,
                          AuditOutcome::Failure, detail, privilegeName,
                          callerImage);
            Reply failed = ErrorReply(L"OPERATION_LAUNCH_FAILED", detail);
            failed.privilege = privilegeName;
            return failed;
        }
        if (process.hThread) CloseHandle(process.hThread);
        CloseHandle(childStdinRead);
        childStdinRead = nullptr;
        CloseHandle(childStdoutWrite);
        childStdoutWrite = nullptr;
        CloseHandle(childStderrWrite);
        childStderrWrite = nullptr;

        std::string stdoutBytes;
        std::string stderrBytes;
        std::thread stdoutReader(ReadPipeBounded, parentStdoutRead,
                                 &stdoutBytes, 64u * 1024u);
        std::thread stderrReader(ReadPipeBounded, parentStderrRead,
                                 &stderrBytes, 64u * 1024u);
        const std::string parameterBytes = WideToUtf8(arguments[3]);
        std::size_t offset = 0;
        bool writeOk = true;
        while (offset < parameterBytes.size()) {
            DWORD written = 0;
            const DWORD chunk = static_cast<DWORD>(
                (std::min<std::size_t>)(parameterBytes.size() - offset,
                                        8192));
            if (!WriteFile(parentStdinWrite,
                           parameterBytes.data() + offset, chunk, &written,
                           nullptr) ||
                written == 0) {
                writeOk = false;
                break;
            }
            offset += written;
        }
        CloseHandle(parentStdinWrite);
        parentStdinWrite = nullptr;

        DWORD wait = WAIT_FAILED;
        if (writeOk) {
            const HANDLE waits[] = {process.hProcess, stopEvent_};
            wait = WaitForMultipleObjects(
                2, waits, FALSE, kSystemOperationTimeoutMs);
        }
        bool timedOut = false;
        const bool stopping = wait == WAIT_OBJECT_0 + 1;
        if (wait == WAIT_TIMEOUT || stopping) {
            timedOut = wait == WAIT_TIMEOUT;
            TerminateProcess(process.hProcess, 1);
            WaitForSingleObject(process.hProcess, 2000);
        }
        DWORD exitCode = 1;
        if (wait != WAIT_TIMEOUT && !stopping) {
            GetExitCodeProcess(process.hProcess, &exitCode);
        }
        CloseHandle(process.hProcess);
        stdoutReader.join();
        stderrReader.join();
        CloseHandle(parentStdoutRead);
        parentStdoutRead = nullptr;
        CloseHandle(parentStderrRead);
        parentStderrRead = nullptr;

        if (!writeOk) {
            const std::wstring detail =
                L"向结构化操作 helper 写入参数失败";
            audit_.Record(clientPid, clientImage, L"Operation", operationId,
                          AuditOutcome::Failure, detail, privilegeName,
                          callerImage);
            Reply failed = ErrorReply(L"OPERATION_PARAMETER_WRITE_FAILED",
                                      detail);
            failed.privilege = privilegeName;
            return failed;
        }
        if (timedOut) {
            const std::wstring detail = L"结构化操作执行超时";
            audit_.Record(clientPid, clientImage, L"Operation", operationId,
                          AuditOutcome::Failure, detail, privilegeName,
                          callerImage);
            Reply failed = ErrorReply(L"OPERATION_TIMEOUT", detail);
            failed.privilege = privilegeName;
            return failed;
        }
        if (stopping) {
            const std::wstring detail =
                L"服务正在停止，结构化操作 helper 已终止";
            audit_.Record(clientPid, clientImage, L"Operation", operationId,
                          AuditOutcome::Failure, detail, privilegeName,
                          callerImage);
            Reply failed = ErrorReply(L"SERVICE_STOPPING", detail);
            failed.privilege = privilegeName;
            return failed;
        }

        const std::wstring output = Utf8ToWide(stdoutBytes);
        json::Value envelope;
        std::wstring parseError;
        const bool parsedEnvelope =
            json::Parse(output, &envelope, &parseError) &&
            envelope.IsObject();
        const json::Value* envelopeOk =
            parsedEnvelope ? envelope.Find(L"ok") : nullptr;
        const bool helperOk =
            exitCode == 0 && envelopeOk && envelopeOk->IsBool() &&
            envelopeOk->boolean;
        if (helperOk) {
            const json::Value* data = envelope.Find(L"data");
            std::wstring dataText =
                data ? json::Stringify(*data) : std::wstring(L"{}");
            if (dataText.size() > kMaxOperationResult) {
                const std::wstring detail =
                    L"结构化操作结果超过响应大小限制";
                audit_.Record(clientPid, clientImage, L"Operation",
                              operationId, AuditOutcome::Failure, detail,
                              privilegeName, callerImage);
                Reply failed =
                    ErrorReply(L"OPERATION_RESULT_TOO_LARGE", detail);
                failed.privilege = privilegeName;
                return failed;
            }
            Reply reply;
            reply.ok = true;
            reply.code = L"OK";
            reply.privilege = privilegeName;
            reply.taskData = std::move(dataText);
            const json::Value* message = envelope.Find(L"message");
            reply.message =
                message && message->IsString() && !message->scalar.empty()
                    ? message->scalar
                    : spec->title + L"完成";
            audit_.Record(clientPid, clientImage, L"Operation", operationId,
                          AuditOutcome::Success, reply.message,
                          privilegeName, callerImage);
            return reply;
        }

        std::wstring failureCode = L"OPERATION_FAILED";
        std::wstring failureMessage;
        if (parsedEnvelope) {
            const json::Value* codeValue = envelope.Find(L"code");
            const json::Value* messageValue = envelope.Find(L"message");
            if (codeValue && codeValue->IsString() &&
                !codeValue->scalar.empty()) {
                failureCode = codeValue->scalar;
            }
            if (messageValue && messageValue->IsString()) {
                failureMessage = messageValue->scalar;
            }
        }
        if (failureMessage.empty()) {
            failureMessage = Utf8ToWide(stderrBytes);
        }
        if (failureMessage.empty()) {
            failureMessage =
                L"结构化操作 helper 退出码 " +
                std::to_wstring(exitCode);
        }
        audit_.Record(clientPid, clientImage, L"Operation", operationId,
                      AuditOutcome::Failure, failureMessage, privilegeName,
                      callerImage);
        Reply failed = ErrorReply(failureCode, failureMessage);
        failed.privilege = privilegeName;
        return failed;
    }

    Reply HandleKill(DWORD clientPid, const std::wstring& clientImage,
                     const SecurityPolicy& policy,
                     const std::wstring& callerImage, bool uiOrigin,
                     const std::vector<std::wstring>& arguments) {
        std::uint32_t pidValue = 0;
        if (arguments.size() != 2 || !ParsePid(arguments[1], &pidValue)) {
            audit_.Record(clientPid, clientImage, L"KillProcess", L"",
                          AuditOutcome::Denied, L"PID 参数无效", L"",
                          callerImage);
            return ErrorReply(L"INVALID_ARGUMENTS", L"PID 参数无效");
        }

        const DWORD targetPid = static_cast<DWORD>(pidValue);
        std::wstring target = ProcessImagePath(targetPid);
        if (target.empty()) target = L"PID " + std::to_wstring(targetPid);
        if (targetPid == 0 || targetPid == 4 ||
            targetPid == GetCurrentProcessId()) {
            audit_.Record(clientPid, clientImage, L"KillProcess", target,
                          AuditOutcome::Denied, L"拒绝：受保护 PID", L"",
                          callerImage);
            return ErrorReply(L"PROTECTED_PID", L"拒绝结束受保护进程");
        }

        if (!uiOrigin && policy.confirmKill) {
            const std::wstring prompt =
                L"调用者：" + callerImage + L"\n目标 PID：" +
                std::to_wstring(targetPid) + L"\n目标镜像：" + target +
                L"\n\n确认允许结束该进程吗？";
            const ConfirmationDecision decision =
                RequestConfirmation(L"ZBroker 危险命令确认", prompt);
            if (!decision.confirmed) {
                const std::wstring detail =
                    L"用户拒绝 KillProcess｜原因：" +
                    (decision.reason.empty() ? L"未填写"
                                             : decision.reason);
                audit_.Record(clientPid, clientImage, L"KillProcess", target,
                              AuditOutcome::Denied, detail,
                              L"", callerImage);
                return ErrorReply(L"USER_DENIED", detail);
            }
        }

        HANDLE process =
            OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, targetPid);
        if (!process) {
            const DWORD code = GetLastError();
            const std::wstring detail = L"无法打开进程：" +
                                        FormatWin32Error(code);
            audit_.Record(clientPid, clientImage, L"KillProcess", target,
                          AuditOutcome::Failure, detail, L"", callerImage);
            return ErrorReply(L"OPEN_PROCESS_FAILED", detail);
        }

        Reply reply;
        if (!TerminateProcess(process, 1)) {
            const DWORD code = GetLastError();
            CloseHandle(process);
            const std::wstring detail =
                L"结束进程失败：" + FormatWin32Error(code);
            audit_.Record(clientPid, clientImage, L"KillProcess", target,
                          AuditOutcome::Failure, detail, L"", callerImage);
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
                      AuditOutcome::Success, reply.message, L"", callerImage);
        return reply;
    }

    static bool ParseTaskIdText(const std::wstring& text,
                                std::uint64_t* taskId) {
        if (!taskId || text.empty() || text.size() > 20) return false;
        std::uint64_t value = 0;
        for (const wchar_t ch : text) {
            if (ch < L'0' || ch > L'9') return false;
            const std::uint64_t digit =
                static_cast<std::uint64_t>(ch - L'0');
            if (value >
                ((std::numeric_limits<std::uint64_t>::max)() - digit) /
                    10) {
                return false;
            }
            value = value * 10 + digit;
        }
        if (value == 0) return false;
        *taskId = value;
        return true;
    }

    static std::wstring TaskSnapshotJson(const TaskSnapshot& snapshot) {
        const TaskInfo& info = snapshot.info;
        std::wstring json = L"{\"id\":" + std::to_wstring(info.id) +
                            L",\"pid\":" + std::to_wstring(info.pid) +
                            L",\"state\":\"";
        json += snapshot.completed
                    ? L"completed"
                    : (snapshot.suspended ? L"suspended" : L"running");
        json += L"\",\"privilege\":\"" + JsonEscape(info.privilege) +
                L"\",\"command\":\"" +
                JsonEscape(info.command.substr(0, 512)) +
                L"\",\"workingDirectory\":\"" +
                JsonEscape(info.workingDirectory.substr(0, 512)) +
                L"\",\"callerImage\":\"" +
                JsonEscape(info.callerImage.substr(0, 512)) +
                L"\",\"startedAt\":\"" + JsonEscape(info.startedAt) +
                L"\",\"finishedAt\":\"" +
                JsonEscape(snapshot.finishedAt) + L"\",\"success\":" +
                (snapshot.success ? L"true" : L"false") +
                L",\"exitCode\":" +
                std::to_wstring(snapshot.exitCode) + L",\"code\":\"" +
                JsonEscape(snapshot.code) + L"\",\"message\":\"" +
                JsonEscape(snapshot.message.substr(0, 512)) + L"\"}";
        return json;
    }

    static Reply TaskSnapshotReply(const TaskSnapshot& snapshot) {
        Reply reply;
        reply.taskId = snapshot.info.id;
        reply.pid = snapshot.info.pid;
        reply.privilege = snapshot.info.privilege;
        if (!snapshot.completed) {
            reply.ok = true;
            reply.code = snapshot.suspended ? L"TASK_SUSPENDED"
                                            : L"TASK_RUNNING";
            reply.message =
                snapshot.suspended ? L"任务已挂起" : L"任务仍在运行";
            return reply;
        }
        reply.ok = snapshot.success;
        reply.exitCode = snapshot.exitCode;
        reply.code = snapshot.code.empty()
                         ? (snapshot.success ? L"OK" : L"FAILED")
                         : snapshot.code;
        reply.message = snapshot.message.empty()
                            ? (snapshot.success ? L"任务已完成"
                                                : L"任务失败")
                            : snapshot.message;
        return reply;
    }

    Reply HandleListTasks(const std::vector<std::wstring>& arguments) {
        if (arguments.size() != 1) {
            return ErrorReply(L"INVALID_ARGUMENTS",
                              L"ListTasks 不接受额外参数");
        }
        const auto snapshots = ListTaskSnapshots();
        std::size_t active = 0;
        std::size_t completed = 0;
        for (const auto& snapshot : snapshots) {
            if (snapshot.completed) ++completed;
            else ++active;
        }
        std::wstring data = L"[";
        bool first = true;
        for (const auto& snapshot : snapshots) {
            const std::wstring item = TaskSnapshotJson(snapshot);
            if (data.size() + item.size() + 2 > 56 * 1024) break;
            if (!first) data += L',';
            data += item;
            first = false;
        }
        data += L"]";
        Reply reply;
        reply.ok = true;
        reply.code = L"OK";
        reply.message =
            L"active=" + std::to_wstring(active) +
            L" completed=" + std::to_wstring(completed);
        reply.taskData = std::move(data);
        return reply;
    }

    Reply HandleGetTaskStatus(
        const std::vector<std::wstring>& arguments) {
        if (arguments.size() != 2) {
            return ErrorReply(L"INVALID_ARGUMENTS",
                              L"GetTaskStatus 需要任务 ID");
        }
        std::uint64_t taskId = 0;
        if (!ParseTaskIdText(arguments[1], &taskId)) {
            return ErrorReply(L"INVALID_TASK_ID", L"任务 ID 无效");
        }
        TaskSnapshot snapshot;
        std::wstring error;
        if (!GetTaskSnapshot(taskId, &snapshot, &error)) {
            return ErrorReply(L"TASK_NOT_FOUND", error);
        }
        return TaskSnapshotReply(snapshot);
    }

    Reply HandleWaitTask(const std::vector<std::wstring>& arguments) {
        if (arguments.size() != 3) {
            return ErrorReply(L"INVALID_ARGUMENTS",
                              L"WaitTask 需要任务 ID 与超时");
        }
        std::uint64_t taskId = 0;
        std::uint64_t timeoutMs = 0;
        if (!ParseTaskIdText(arguments[1], &taskId)) {
            return ErrorReply(L"INVALID_TASK_ID", L"任务 ID 无效");
        }
        if (arguments[2] != L"0" &&
            !ParseTaskIdText(arguments[2], &timeoutMs)) {
            return ErrorReply(L"INVALID_TIMEOUT", L"等待超时无效");
        }
        TaskSnapshot snapshot;
        std::wstring error;
        bool timedOut = false;
        if (!WaitTask(taskId, timeoutMs, &snapshot, &timedOut, &error)) {
            const std::wstring code =
                timedOut ? L"TASK_WAIT_TIMEOUT"
                         : (error == L"任务不存在或已经退出"
                                ? L"TASK_NOT_FOUND"
                                : L"TASK_WAIT_FAILED");
            Reply reply = ErrorReply(code, error);
            reply.taskId = taskId;
            return reply;
        }
        return TaskSnapshotReply(snapshot);
    }

    Reply HandleTaskSuspendResume(
        DWORD clientPid, const std::wstring& clientImage,
        const std::wstring& callerImage,
        const std::vector<std::wstring>& arguments, bool suspend) {
        if (arguments.size() != 3) {
            return ErrorReply(L"INVALID_ARGUMENTS",
                              suspend ? L"SuspendTask 参数无效"
                                      : L"ResumeTask 参数无效");
        }
        std::uint64_t taskId = 0;
        if (!ParseTaskIdText(arguments[1], &taskId)) {
            return ErrorReply(L"INVALID_TASK_ID", L"任务 ID 无效");
        }
        if (!arguments[2].empty() && arguments[2] != L"tree" &&
            arguments[2] != L"1") {
            return ErrorReply(L"INVALID_ARGUMENTS", L"无效任务树标志");
        }
        const bool includeTree = !arguments[2].empty();
        std::wstring error;
        const bool ok =
            suspend ? SuspendTask(taskId, includeTree, &error)
                    : ResumeTask(taskId, includeTree, &error);
        const std::wstring command =
            suspend ? L"SuspendTask" : L"ResumeTask";
        audit_.Record(clientPid, clientImage, command,
                      L"#" + std::to_wstring(taskId),
                      ok ? AuditOutcome::Success : AuditOutcome::Failure,
                      ok ? (suspend ? L"任务已挂起" : L"任务已恢复")
                         : error,
                      L"", callerImage, taskId);
        Reply reply;
        reply.ok = ok;
        reply.taskId = taskId;
        reply.code = ok ? L"OK"
                        : (error.find(L"不存在") != std::wstring::npos
                               ? L"TASK_NOT_FOUND"
                               : L"TASK_CONTROL_FAILED");
        reply.message =
            ok ? (suspend ? L"任务已挂起" : L"任务已恢复") : error;
        TaskSnapshot snapshot;
        if (GetTaskSnapshot(taskId, &snapshot, nullptr)) {
            reply.pid = snapshot.info.pid;
            reply.privilege = snapshot.info.privilege;
        }
        return reply;
    }

    Reply HandleShutdownService(
        DWORD clientPid, const std::wstring& clientImage,
        const SecurityPolicy& policy, const std::wstring& callerImage,
        const std::vector<std::wstring>& arguments) {
        if (arguments.size() != 1) {
            return ErrorReply(L"INVALID_ARGUMENTS",
                              L"ShutdownService 不接受额外参数");
        }
        std::wstring reason;
        if (policy.confirmKill) {
            const ConfirmationDecision decision = RequestConfirmation(
                L"停止 ZBroker 实例确认",
                L"调用者：" + callerImage + L"\n实例：" +
                    (ActiveInstance().id.empty() ? L"default"
                                                 : ActiveInstance().id) +
                    L"\n\n确认停止当前 ZBroker 服务吗？",
                L"停止原因（可填写，会写入审计）",
                L"例如：升级、重启、维护");
            if (!decision.confirmed) {
                const std::wstring detail =
                    L"用户拒绝停止服务｜原因：" +
                    (decision.reason.empty() ? L"未填写"
                                             : decision.reason);
                audit_.Record(clientPid, clientImage, L"ServiceStop", L"",
                              AuditOutcome::Denied, detail, L"",
                              callerImage);
                return ErrorReply(L"USER_DENIED", detail);
            }
            reason = decision.reason;
        }
        const std::wstring detail =
            reason.empty() ? L"服务停止请求" : L"服务停止｜原因：" + reason;
        audit_.Record(clientPid, clientImage, L"ServiceStop",
                      ActiveInstance().id, AuditOutcome::Success, detail,
                      L"", callerImage);
        Reply reply;
        reply.ok = true;
        reply.code = L"OK";
        reply.message = L"管理员服务正在停止";
        return reply;
    }

    Reply HandleTerminateTask(DWORD clientPid,
                              const std::wstring& clientImage,
                              const SecurityPolicy& policy,
                              const std::wstring& callerImage,
                              bool uiOrigin,
                              const std::vector<std::wstring>& arguments) {
        if (arguments.size() != 4) {
            const std::wstring detail =
                L"TerminateTask 需要任务 ID、树标志与原因";
            audit_.Record(clientPid, clientImage, L"TerminateTask", L"",
                          AuditOutcome::Denied, detail, L"", callerImage);
            return ErrorReply(L"INVALID_ARGUMENTS", detail);
        }
        std::uint64_t taskId = 0;
        const std::wstring& idText = arguments[1];
        if (idText.empty() || idText.size() > 20) {
            return ErrorReply(L"INVALID_TASK_ID", L"任务 ID 无效");
        }
        for (const wchar_t ch : idText) {
            if (ch < L'0' || ch > L'9') {
                return ErrorReply(L"INVALID_TASK_ID", L"任务 ID 无效");
            }
            const std::uint64_t digit =
                static_cast<std::uint64_t>(ch - L'0');
            if (taskId >
                ((std::numeric_limits<std::uint64_t>::max)() - digit) /
                    10) {
                return ErrorReply(L"INVALID_TASK_ID", L"任务 ID 溢出");
            }
            taskId = taskId * 10 + digit;
        }
        if (taskId == 0) {
            return ErrorReply(L"INVALID_TASK_ID", L"任务 ID 必须大于 0");
        }
        const std::wstring& treeFlag = arguments[2];
        if (!treeFlag.empty() && treeFlag != L"tree" && treeFlag != L"1") {
            return ErrorReply(L"INVALID_ARGUMENTS", L"无效任务树标志");
        }
        const bool includeTree = !treeFlag.empty();
        std::wstring reason = SanitizeOneLine(arguments[3]);
        if (reason.size() > 300) reason.resize(300);

        std::optional<TaskInfo> targetTask;
        for (const auto& task : ListTasks()) {
            if (task.id == taskId) {
                targetTask = task;
                break;
            }
        }
        if (!targetTask) {
            const std::wstring detail =
                L"任务 #" + std::to_wstring(taskId) +
                L" 不存在或已经退出";
            audit_.Record(clientPid, clientImage, L"TaskTerminate",
                          L"#" + std::to_wstring(taskId),
                          AuditOutcome::Denied, detail, L"", callerImage,
                          taskId);
            return ErrorReply(L"TASK_NOT_FOUND", detail);
        }
        if (!uiOrigin && policy.confirmKill) {
            const std::wstring prompt =
                L"调用者：" + callerImage + L"\n任务：#" +
                std::to_wstring(taskId) + L" · PID " +
                std::to_wstring(targetTask->pid) + L"\n命令：" +
                targetTask->command +
                (includeTree ? L"\n范围：任务及子进程树"
                             : L"\n范围：仅任务主进程") +
                L"\n\n确认终止该任务吗？";
            const ConfirmationDecision decision = RequestConfirmation(
                L"ZBroker 终止任务确认", prompt,
                L"终止原因（可填写，会写入回复与审计）",
                L"例如：用户要求停止、任务无响应、需要重新运行");
            if (!decision.confirmed) {
                const std::wstring detail =
                    L"用户拒绝终止任务｜原因：" +
                    (decision.reason.empty() ? L"未填写"
                                             : decision.reason);
                audit_.Record(clientPid, clientImage, L"TaskTerminate",
                              TaskTargetText(*targetTask),
                              AuditOutcome::Denied, detail, L"",
                              callerImage, taskId);
                return ErrorReply(L"USER_DENIED", detail);
            }
            if (!decision.reason.empty()) reason = decision.reason;
        }

        std::wstring error;
        const bool ok = TerminateTask(taskId, includeTree, &error, reason,
                                      clientPid, clientImage, callerImage);
        Reply reply;
        reply.pid = targetTask->pid;
        reply.taskId = taskId;
        if (!ok) {
            reply.ok = false;
            reply.code = L"TERMINATE_FAILED";
            reply.message = error;
            return reply;
        }
        reply.ok = true;
        reply.code = L"OK";
        reply.message =
            (includeTree ? L"已终止任务树 #" : L"已终止任务 #") +
            std::to_wstring(taskId) + L"｜终止原因：" +
            (reason.empty() ? L"未填写" : reason);
        return reply;
    }

    static std::wstring TaskTargetText(const TaskInfo& task) {
        return L"#" + std::to_wstring(task.id) + L" PID " +
               std::to_wstring(task.pid);
    }

    Reply HandleRun(DWORD clientPid, const std::wstring& clientImage,
                    const SecurityPolicy& policy,
                    const std::wstring& callerImage, bool uiOrigin,
                    const std::vector<std::wstring>& arguments) {
        if (arguments.size() != 5) {
            audit_.Record(clientPid, clientImage, L"RunProcess", L"",
                          AuditOutcome::Denied, L"RunProcess 参数数量无效",
                          L"", callerImage);
            return ErrorReply(
                L"INVALID_ARGUMENTS",
                L"RunProcess 需要权限级别、标志、命令与工作目录");
        }
        PrivilegeLevel privilege{};
        if (!ParsePrivilege(arguments[1], &privilege)) {
            audit_.Record(clientPid, clientImage, L"RunProcess", L"",
                          AuditOutcome::Denied,
                          L"未知权限级别：" + arguments[1], L"", callerImage);
            return ErrorReply(L"INVALID_PRIVILEGE",
                              L"未知权限级别：" + arguments[1]);
        }
        const std::wstring privilegeName = PrivilegeWireName(privilege);

        RunOptions options;
        if (!arguments[2].empty()) {
            std::wstringstream flags(arguments[2]);
            std::wstring flag;
            while (std::getline(flags, flag, L',')) {
                if (flag == L"capture") {
                    options.capture = true;
                } else if (flag == L"window") {
                    options.visibleWindow = true;
                } else if (flag == L"console") {
                    options.consoleMode = ConsoleMode::Create;
                    options.consoleAttachPid = 0;
                } else if (flag.rfind(L"console=", 0) == 0) {
                    std::wstring consoleError;
                    if (!ParseConsoleMode(flag.substr(8),
                                          &options.consoleMode,
                                          &options.consoleAttachPid,
                                          &consoleError)) {
                        audit_.Record(clientPid, clientImage, L"RunProcess",
                                      arguments[3], AuditOutcome::Denied,
                                      consoleError, privilegeName,
                                      callerImage);
                        return ErrorReply(L"INVALID_RUN_OPTION",
                                          consoleError);
                    }
                } else if (flag.rfind(L"encoding=", 0) == 0) {
                    if (!ParseTextEncoding(flag.substr(9),
                                           &options.encoding)) {
                        const std::wstring detail =
                            L"未知输出编码：" + flag.substr(9);
                        audit_.Record(clientPid, clientImage, L"RunProcess",
                                      arguments[3], AuditOutcome::Denied,
                                      detail, privilegeName, callerImage);
                        return ErrorReply(L"INVALID_ENCODING", detail);
                    }
                } else if (!flag.empty()) {
                    const std::wstring detail = L"未知运行标志：" + flag;
                    audit_.Record(clientPid, clientImage, L"RunProcess",
                                  arguments[3], AuditOutcome::Denied, detail,
                                  privilegeName, callerImage);
                    return ErrorReply(L"INVALID_RUN_OPTION", detail);
                }
            }
        }

        const bool tierAllowed =
            privilege == PrivilegeLevel::Admin
                ? policy.allowAdmin
                : privilege == PrivilegeLevel::TrustedInstaller
                      ? policy.allowTrustedInstaller
                      : privilege == PrivilegeLevel::Standard
                            ? policy.allowStandard
                            : policy.allowGuest;
        const std::wstring& commandLine = arguments[3];
        const std::wstring& workingDirectory = arguments[4];
        const auto rejectConflict = [&](const std::wstring& detail) {
            audit_.Record(clientPid, clientImage, L"RunProcess", commandLine,
                          AuditOutcome::Denied, detail, privilegeName,
                          callerImage);
            Reply conflict = ErrorReply(L"CONSOLE_MODE_CONFLICT", detail);
            conflict.privilege = privilegeName;
            return conflict;
        };
        if (!tierAllowed) {
            const std::wstring detail =
                L"持久策略禁止权限层：" + privilegeName;
            audit_.Record(clientPid, clientImage, L"RunProcess", commandLine,
                          AuditOutcome::Denied, detail, privilegeName,
                          callerImage);
            return ErrorReply(L"PRIVILEGE_DENIED", detail);
        }
        if (options.capture && options.consoleMode != ConsoleMode::None) {
            return rejectConflict(
                L"输出捕获与真实控制台互斥；请二选一");
        }
        if (options.visibleWindow &&
            options.consoleMode != ConsoleMode::None) {
            return rejectConflict(
                L"自然窗口模式与真实控制台分配/重定向互斥；"
                L"请只选择一种启动方式");
        }
        if (options.capture && !policy.allowCapture) {
            const std::wstring detail = L"持久策略禁止输出捕获";
            audit_.Record(clientPid, clientImage, L"RunProcess", commandLine,
                          AuditOutcome::Denied, detail, privilegeName,
                          callerImage);
            return ErrorReply(L"CAPTURE_DENIED", detail);
        }
        if (options.visibleWindow && !policy.allowWindow) {
            const std::wstring detail =
                L"持久策略禁止自然窗口启动类；需在设置页启用 AllowWindow";
            audit_.Record(clientPid, clientImage, L"RunProcess", commandLine,
                          AuditOutcome::Denied, detail, privilegeName,
                          callerImage);
            return ErrorReply(L"WINDOW_MODE_DENIED", detail);
        }
        if (options.consoleMode != ConsoleMode::None &&
            !policy.allowConsole) {
            const std::wstring detail =
                L"持久策略禁止真实控制台分配/重定向（AllowConsole）";
            audit_.Record(clientPid, clientImage, L"RunProcess", commandLine,
                          AuditOutcome::Denied, detail, privilegeName,
                          callerImage);
            Reply denied = ErrorReply(L"CONSOLE_MODE_DENIED", detail);
            denied.privilege = privilegeName;
            return denied;
        }
        if (commandLine.empty() || commandLine.size() >= 32767) {
            audit_.Record(clientPid, clientImage, L"RunProcess", commandLine,
                          AuditOutcome::Denied,
                          L"命令行为空或超过 Windows 上限", privilegeName,
                          callerImage);
            return ErrorReply(
                L"INVALID_COMMAND",
                L"命令行为空或超过 Windows 32767 字符上限");
        }
        const DWORD attributes = GetFileAttributesW(workingDirectory.c_str());
        if (workingDirectory.empty() ||
            attributes == INVALID_FILE_ATTRIBUTES ||
            (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            audit_.Record(clientPid, clientImage, L"RunProcess", commandLine,
                          AuditOutcome::Denied, L"工作目录不存在或不可用",
                          privilegeName, callerImage);
            return ErrorReply(L"INVALID_WORKING_DIRECTORY",
                              L"当前工作目录在管理员服务中不可用");
        }

        const bool needsConfirmation =
            policy.confirmRun ||
            (privilege == PrivilegeLevel::TrustedInstaller &&
             policy.confirmTrustedInstaller);
        if (!uiOrigin && needsConfirmation) {
            std::wstring consoleDescription = L"hidden";
            if (options.consoleMode == ConsoleMode::Create) {
                consoleDescription = L"create（新分配真实控制台）";
            } else if (options.consoleMode == ConsoleMode::Attach) {
                consoleDescription =
                    L"attach（标准输入输出重定向到控制台 PID " +
                    std::to_wstring(options.consoleAttachPid) + L"）";
            } else if (options.consoleMode ==
                       ConsoleMode::CreateAndAttach) {
                consoleDescription =
                    L"create-attach（新分配真实控制台并重定向标准输入输出）";
            } else if (options.visibleWindow) {
                consoleDescription = L"auto（自然启动类）";
            }
            const std::wstring prompt =
                L"调用者：" + callerImage + L"\n执行权限：" +
                PrivilegeDisplayName(privilege) + L"\n工作目录：" +
                workingDirectory + L"\n输出捕获：" +
                (options.capture ? L"是（经 cmd.exe）" : L"否") +
                L"\n控制台/启动类：" + consoleDescription +
                L"\n\n命令：\n" + commandLine +
                L"\n\n确认允许执行吗？";
            const ConfirmationDecision decision =
                RequestConfirmation(L"ZBroker 命令执行确认", prompt);
            if (!decision.confirmed) {
                const std::wstring detail =
                    L"用户拒绝 RunProcess｜原因：" +
                    (decision.reason.empty() ? L"未填写"
                                             : decision.reason);
                audit_.Record(clientPid, clientImage, L"RunProcess",
                              commandLine, AuditOutcome::Denied,
                              detail, privilegeName,
                              callerImage);
                Reply denied =
                    ErrorReply(L"USER_DENIED", detail);
                denied.privilege = privilegeName;
                return denied;
            }
        }

        if (IsPaused()) {
            const ServicePauseSnapshot pause = PauseState();
            const std::wstring detail =
                L"服务已由用户暂停，禁止创建任务｜原因：" +
                (pause.reason.empty() ? std::wstring(L"未填写")
                                      : pause.reason);
            audit_.Record(clientPid, clientImage, L"RunProcess", commandLine,
                          AuditOutcome::Denied, detail, privilegeName,
                          callerImage);
            Reply denied = ErrorReply(L"SERVICE_PAUSED", detail);
            denied.privilege = privilegeName;
            denied.captureRequested = options.capture;
            return denied;
        }

        CaptureFiles capture;
        std::wstring launchCommand = commandLine;
        if (options.capture) {
            std::wstring captureError;
            if (!CreateCaptureFiles(&capture, &captureError)) {
                audit_.Record(clientPid, clientImage, L"RunProcess",
                              commandLine, AuditOutcome::Failure,
                              captureError, privilegeName, callerImage);
                Reply failed = ErrorReply(L"CAPTURE_FAILED", captureError);
                failed.privilege = privilegeName;
                failed.captureRequested = true;
                return failed;
            }
            launchCommand = L"cmd.exe /d /s /c \"(" + commandLine +
                            L") > \"" + capture.stdoutPath + L"\" 2> \"" +
                            capture.stderrPath + L"\"\"";
            if (launchCommand.size() >= 32767) {
                DiscardCapture(&capture);
                const std::wstring detail =
                    L"启用输出捕获后的命令行超过 Windows 上限";
                audit_.Record(clientPid, clientImage, L"RunProcess",
                              commandLine, AuditOutcome::Denied, detail,
                              privilegeName, callerImage);
                return ErrorReply(L"INVALID_COMMAND", detail);
            }
        }

        PROCESS_INFORMATION process{};
        std::wstring launchError;
        const bool launched =
            options.consoleMode != ConsoleMode::None
                ? LaunchProcessInConsole(
                      privilege, launchCommand, workingDirectory,
                      options.consoleMode, options.consoleAttachPid,
                      &process, &launchError)
                : LaunchProcessWithPrivilege(
                      privilege, launchCommand, workingDirectory, &process,
                      &launchError, options.visibleWindow);
        if (!launched) {
            DiscardCapture(&capture);
            const std::wstring detail =
                std::wstring(PrivilegeDisplayName(privilege)) +
                L" 权限启动失败：" + launchError;
            audit_.Record(clientPid, clientImage, L"RunProcess", commandLine,
                          AuditOutcome::Failure, detail, privilegeName,
                          callerImage);
            Reply failed = ErrorReply(L"CREATE_PROCESS_FAILED", detail);
            failed.privilege = privilegeName;
            failed.captureRequested = options.capture;
            return failed;
        }
        if (process.hThread) CloseHandle(process.hThread);
        TaskInfo taskInfo;
        taskInfo.pid = process.dwProcessId;
        taskInfo.privilege = privilegeName;
        taskInfo.command = commandLine;
        taskInfo.workingDirectory = workingDirectory;
        taskInfo.callerImage = callerImage;
        taskInfo.startedAt = CurrentTimeText();
        taskInfo.uiOrigin = uiOrigin;
        const std::uint64_t taskId =
            RegisterTask(process.hProcess, taskInfo);
        if (taskId == 0) {
            TerminateProcess(process.hProcess, 1);
            CloseHandle(process.hProcess);
            DiscardCapture(&capture);
            const std::wstring detail = L"无法登记任务进程";
            audit_.Record(clientPid, clientImage, L"RunProcess", commandLine,
                          AuditOutcome::Failure, detail, privilegeName,
                          callerImage);
            Reply failed = ErrorReply(L"TASK_REGISTRATION_FAILED", detail);
            failed.privilege = privilegeName;
            failed.captureRequested = options.capture;
            return failed;
        }

        const HANDLE waits[] = {process.hProcess, stopEvent_};
        const DWORD wait =
            WaitForMultipleObjects(2, waits, FALSE, kRunTimeoutMs);
        if (wait == WAIT_OBJECT_0 + 1) {
            CloseHandle(process.hProcess);
            const std::wstring detail =
                L"服务正在停止；子进程 PID " +
                std::to_wstring(process.dwProcessId) + L" 继续运行";
            audit_.Record(clientPid, clientImage, L"RunProcess", commandLine,
                          AuditOutcome::Failure, detail, privilegeName,
                          callerImage, taskId);
            Reply reply = ErrorReply(L"SERVICE_STOPPING", detail);
            reply.pid = process.dwProcessId;
            reply.taskId = taskId;
            reply.privilege = privilegeName;
            FinishCapture(&capture, &reply, options.encoding);
            return reply;
        }
        if (wait == WAIT_TIMEOUT) {
            CloseHandle(process.hProcess);
            const std::wstring detail =
                L"已启动，120 秒内未退出；子进程 PID " +
                std::to_wstring(process.dwProcessId) + L" 仍在运行";
            audit_.Record(clientPid, clientImage, L"RunProcess", commandLine,
                          AuditOutcome::Info, detail, privilegeName,
                          callerImage, taskId);
            Reply reply;
            reply.ok = true;
            reply.code = L"STILL_RUNNING";
            reply.message = L"子进程已启动，120 秒内未退出";
            reply.pid = process.dwProcessId;
            reply.taskId = taskId;
            reply.privilege = privilegeName;
            FinishCapture(&capture, &reply, options.encoding);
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
                          AuditOutcome::Failure, detail, privilegeName,
                          callerImage, taskId);
            Reply reply = ErrorReply(L"WAIT_FAILED", detail);
            reply.taskId = taskId;
            reply.privilege = privilegeName;
            FinishCapture(&capture, &reply, options.encoding);
            CompleteTask(taskId, exitCode, false, L"WAIT_FAILED", detail);
            return reply;
        }

        Reply reply;
        reply.pid = process.dwProcessId;
        reply.taskId = taskId;
        reply.exitCode = exitCode;
        reply.privilege = privilegeName;
        if (exitCode == 0) {
            reply.ok = true;
            reply.code = L"OK";
            reply.message = L"执行成功";
            audit_.Record(clientPid, clientImage, L"RunProcess", commandLine,
                          AuditOutcome::Success, L"退出码 0", privilegeName,
                          callerImage, taskId);
        } else {
            reply.ok = false;
            reply.code = L"PROCESS_EXIT_NONZERO";
            reply.message = L"进程退出码 " + std::to_wstring(exitCode);
            audit_.Record(clientPid, clientImage, L"RunProcess", commandLine,
                          AuditOutcome::Failure,
                          L"退出码 " + std::to_wstring(exitCode),
                          privilegeName, callerImage, taskId);
        }
        FinishCapture(&capture, &reply, options.encoding);
        CompleteTask(taskId, exitCode, reply.ok, reply.code,
                     reply.message);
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
    std::atomic<int> busyWorkers_{0};
    mutable std::mutex tasksMutex_;
    mutable std::unordered_map<std::uint64_t, std::shared_ptr<ManagedTask>>
        tasks_;
    mutable std::condition_variable tasksChanged_;
    mutable std::unordered_map<std::uint64_t, TaskSnapshot> completedTasks_;
    mutable std::deque<std::uint64_t> completedOrder_;
    std::atomic<std::uint64_t> nextTaskId_{1};
    std::mutex confirmationMutex_;
    ConfirmationHandler confirmationHandler_;
    ULONGLONG startedTick_ = 0;
    std::wstring startedAt_;
    mutable std::mutex pauseMutex_;
    std::atomic<bool> paused_{false};
    std::wstring pauseReason_;
    std::wstring pausedAt_;
    ULONGLONG pausedTick_ = 0;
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

bool BrokerService::PauseService(const std::wstring& reason,
                                 std::wstring* error) {
    return impl_->PauseService(reason, error);
}

bool BrokerService::ResumeService(std::wstring* error) {
    return impl_->ResumeService(error);
}

ServicePauseSnapshot BrokerService::PauseState() const {
    return impl_->PauseState();
}

bool BrokerService::IsPaused() const {
    return impl_->IsPaused();
}

AuditLog& BrokerService::Audit() {
    return impl_->Audit();
}

const AuditLog& BrokerService::Audit() const {
    return impl_->Audit();
}

void BrokerService::SetConfirmationHandler(ConfirmationHandler handler) {
    impl_->SetConfirmationHandler(std::move(handler));
}

std::vector<TaskInfo> BrokerService::ListTasks() const {
    return impl_->ListTasks();
}

std::vector<TaskSnapshot> BrokerService::ListTaskSnapshots() const {
    return impl_->ListTaskSnapshots();
}

bool BrokerService::GetTaskSnapshot(std::uint64_t taskId,
                                    TaskSnapshot* snapshot,
                                    std::wstring* error) const {
    return impl_->GetTaskSnapshot(taskId, snapshot, error);
}

bool BrokerService::TerminateTask(std::uint64_t taskId, bool includeTree,
                                  std::wstring* error,
                                  const std::wstring& reason) {
    return impl_->TerminateTask(taskId, includeTree, error, reason);
}

bool BrokerService::SuspendTask(std::uint64_t taskId, bool includeTree,
                                std::wstring* error) {
    return impl_->SuspendTask(taskId, includeTree, error);
}

bool BrokerService::ResumeTask(std::uint64_t taskId, bool includeTree,
                               std::wstring* error) {
    return impl_->ResumeTask(taskId, includeTree, error);
}

}  // namespace zb
