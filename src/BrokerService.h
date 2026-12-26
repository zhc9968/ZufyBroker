#pragma once

#include "Audit.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace zb {

struct ConfirmationRequest {
    std::wstring title;
    std::wstring message;
    std::wstring reasonLabel;
    std::wstring reasonPlaceholder;
};

struct ConfirmationDecision {
    bool confirmed = false;
    std::wstring reason;
};

using ConfirmationHandler =
    std::function<ConfirmationDecision(const ConfirmationRequest& request)>;

struct TaskInfo {
    std::uint64_t id = 0;
    unsigned long pid = 0;
    std::wstring privilege;
    std::wstring command;
    std::wstring workingDirectory;
    std::wstring callerImage;
    std::wstring startedAt;
    bool suspended = false;
    bool uiOrigin = false;
};

struct TaskSnapshot {
    TaskInfo info;
    bool completed = false;
    bool suspended = false;
    bool success = false;
    std::uint32_t exitCode = 0;
    std::wstring finishedAt;
    std::wstring code;
    std::wstring message;
};

struct ServicePauseSnapshot {
    bool paused = false;
    std::wstring reason;
    std::wstring pausedAt;
    std::uint64_t durationSeconds = 0;
};

class BrokerService {
public:
    explicit BrokerService(std::wstring auditPath = {});
    ~BrokerService();

    BrokerService(const BrokerService&) = delete;
    BrokerService& operator=(const BrokerService&) = delete;

    bool Start(std::wstring* error = nullptr);
    void RequestStop();
    bool WaitForStop(unsigned long timeoutMs) const;
    bool IsStopping() const;
    bool IsStopped() const;
    bool PauseService(const std::wstring& reason = {},
                      std::wstring* error = nullptr);
    bool ResumeService(std::wstring* error = nullptr);
    ServicePauseSnapshot PauseState() const;
    bool IsPaused() const;

    AuditLog& Audit();
    const AuditLog& Audit() const;

    void SetConfirmationHandler(ConfirmationHandler handler);
    std::vector<TaskInfo> ListTasks() const;
    std::vector<TaskSnapshot> ListTaskSnapshots() const;
    bool GetTaskSnapshot(std::uint64_t taskId, TaskSnapshot* snapshot,
                         std::wstring* error = nullptr) const;
    bool TerminateTask(std::uint64_t taskId, bool includeTree,
                       std::wstring* error = nullptr,
                       const std::wstring& reason = {});
    bool SuspendTask(std::uint64_t taskId, bool includeTree,
                     std::wstring* error = nullptr);
    bool ResumeTask(std::uint64_t taskId, bool includeTree,
                    std::wstring* error = nullptr);

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace zb
