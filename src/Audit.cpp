#include "Audit.h"

#include "Common.h"

#include <shlobj.h>

#include <filesystem>
#include <fstream>

namespace zb {
namespace {

constexpr std::size_t kRetainedEvents = 250;

std::filesystem::path AuditDirectory() {
    PWSTR localAppData = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DEFAULT,
                                    nullptr, &localAppData)) ||
        !localAppData) {
        return {};
    }
    std::filesystem::path path(localAppData);
    CoTaskMemFree(localAppData);
    path /= L"ZBroker";
    return path;
}

std::wstring AuditFilePath() {
    auto path = AuditDirectory();
    if (path.empty()) return {};
    path /= L"broker-audit.log";
    return path.wstring();
}

std::wstring EventJson(const AuditEvent& event) {
    std::wstring json = L"{\"seq\":";
    json += std::to_wstring(event.sequence);
    if (event.taskId != 0) {
        json += L",\"taskId\":";
        json += std::to_wstring(event.taskId);
    }
    json += L",\"time\":\"";
    json += JsonEscape(event.time);
    json += L"\",\"pid\":";
    json += std::to_wstring(event.clientPid);
    json += L",\"image\":\"";
    json += JsonEscape(event.clientImage);
    json += L"\",\"callerImage\":\"";
    json += JsonEscape(event.callerImage);
    json += L"\",\"command\":\"";
    json += JsonEscape(event.command);
    json += L"\",\"privilege\":\"";
    json += JsonEscape(event.privilege);
    json += L"\",\"target\":\"";
    json += JsonEscape(event.target);
    json += L"\",\"outcome\":\"";
    json += OutcomeWireName(event.outcome);
    json += L"\",\"result\":\"";
    json += JsonEscape(event.result);
    json += L"\"}\r\n";
    return json;
}

}  // namespace

const wchar_t* OutcomeWireName(AuditOutcome outcome) {
    switch (outcome) {
        case AuditOutcome::Info: return L"info";
        case AuditOutcome::Success: return L"ok";
        case AuditOutcome::Denied: return L"denied";
        case AuditOutcome::Failure: return L"failure";
        default: return L"unknown";
    }
}

std::wstring AuditPathForInstance(std::wstring_view instanceId) {
    if (instanceId.empty()) return AuditFilePath();
    auto path = AuditDirectory();
    if (path.empty()) return {};
    path /= L"instances";
    path /= std::wstring(instanceId);
    path /= L"broker-audit.log";
    return path.wstring();
}

AuditLog::AuditLog(std::wstring path)
    : path_(path.empty() ? AuditFilePath() : std::move(path)) {}

bool AuditLog::Initialize(std::wstring* error) {
    if (path_.empty()) {
        if (error) *error = L"无法确定审计日志目录";
        return false;
    }
    const std::filesystem::path path(path_);
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
        const std::wstring message =
            L"无法创建审计目录：" + FormatWin32Error(static_cast<DWORD>(ec.value()));
        {
            std::lock_guard<std::mutex> lock(mutex_);
            lastFileError_ = message;
        }
        if (error) *error = message;
        return false;
    }

    std::ofstream log(path, std::ios::binary | std::ios::app);
    if (!log) {
        const std::wstring message = L"无法打开审计日志：" + path_;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            lastFileError_ = message;
        }
        if (error) *error = message;
        return false;
    }
    return true;
}

bool AuditLog::Record(DWORD clientPid, std::wstring clientImage,
                      std::wstring command, std::wstring target,
                      AuditOutcome outcome, std::wstring result,
                      std::wstring privilege, std::wstring callerImage,
                      std::uint64_t taskId) {
    AuditEvent event;
    std::lock_guard<std::mutex> lock(mutex_);
    event.sequence = ++sequence_;
    event.taskId = taskId;
    event.time = CurrentTimeText();
    event.clientPid = clientPid;
    event.clientImage = std::move(clientImage);
    event.callerImage = std::move(callerImage);
    event.command = std::move(command);
    event.privilege = std::move(privilege);
    event.target = std::move(target);
    event.outcome = outcome;
    event.result = std::move(result);
    events_.push_back(event);
    if (events_.size() > kRetainedEvents) events_.pop_front();
    ++total_;
    switch (outcome) {
        case AuditOutcome::Success: ++success_; break;
        case AuditOutcome::Failure: ++failure_; break;
        case AuditOutcome::Denied: ++denied_; break;
        default: break;
    }

    if (path_.empty()) return false;
    const std::wstring text = EventJson(event);
    const std::string bytes = WideToUtf8(text);
    std::ofstream log(std::filesystem::path(path_),
                      std::ios::binary | std::ios::app);
    if (!bytes.empty()) {
        log.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        log.flush();
    }
    if (!log) {
        lastFileError_ = L"写入审计日志失败：" + path_;
        return false;
    }
    lastFileError_.clear();
    return true;
}

std::vector<AuditEvent> AuditLog::Snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<AuditEvent> result;
    result.reserve(events_.size());
    for (auto iterator = events_.rbegin(); iterator != events_.rend(); ++iterator) {
        result.push_back(*iterator);
    }
    return result;
}

std::uint64_t AuditLog::TotalCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return total_;
}

std::uint64_t AuditLog::SuccessCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return success_;
}

std::uint64_t AuditLog::FailureCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return failure_;
}

std::uint64_t AuditLog::DeniedCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return denied_;
}

std::wstring AuditLog::LastFileError() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return lastFileError_;
}

}  // namespace zb
