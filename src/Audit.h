#pragma once

#include <windows.h>

#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace zb {

enum class AuditOutcome {
    Info,
    Success,
    Denied,
    Failure,
};

struct AuditEvent {
    std::uint64_t sequence = 0;
    std::uint64_t taskId = 0;
    std::wstring time;
    DWORD clientPid = 0;
    std::wstring clientImage;
    std::wstring callerImage;
    std::wstring command;
    std::wstring privilege;
    std::wstring target;
    AuditOutcome outcome = AuditOutcome::Info;
    std::wstring result;
};

class AuditLog {
public:
    explicit AuditLog(std::wstring path);

    bool Initialize(std::wstring* error = nullptr);
    bool Record(DWORD clientPid, std::wstring clientImage,
                std::wstring command, std::wstring target,
                AuditOutcome outcome, std::wstring result,
                std::wstring privilege = {},
                std::wstring callerImage = {},
                std::uint64_t taskId = 0);

    std::vector<AuditEvent> Snapshot() const;
    std::uint64_t TotalCount() const;
    std::uint64_t SuccessCount() const;
    std::uint64_t FailureCount() const;
    std::uint64_t DeniedCount() const;
    std::wstring LastFileError() const;
    const std::wstring& Path() const { return path_; }

private:
    std::wstring path_;
    mutable std::mutex mutex_;
    std::deque<AuditEvent> events_;
    std::uint64_t sequence_ = 0;
    std::uint64_t total_ = 0;
    std::uint64_t success_ = 0;
    std::uint64_t failure_ = 0;
    std::uint64_t denied_ = 0;
    std::wstring lastFileError_;
};

const wchar_t* OutcomeWireName(AuditOutcome outcome);
std::wstring AuditPathForInstance(std::wstring_view instanceId);

}  // namespace zb
