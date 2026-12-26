#pragma once

#include "Privilege.h"
#include "Protocol.h"

#include <string>
#include <functional>
#include <memory>
#include <vector>

namespace zb {

bool InvokeBroker(Command command, const std::vector<std::wstring>& arguments,
                  Reply* reply, std::wstring* error = nullptr);
bool StatusViaBroker(Reply* reply, std::wstring* error = nullptr);
bool PingBroker(Reply* reply, std::wstring* error = nullptr);
bool ListCapabilitiesViaBroker(Reply* reply,
                               std::wstring* error = nullptr);
bool GetEnvironmentViaBroker(Reply* reply,
                             std::wstring* error = nullptr);
bool RunSystemOperationViaBroker(const std::wstring& operationId,
                                 PrivilegeLevel privilege,
                                 const std::wstring& parametersJson,
                                 Reply* reply,
                                 std::wstring* error = nullptr);
bool EnsureBroker(Reply* reply, std::wstring* error = nullptr);
bool KillProcessViaBroker(std::uint32_t pid, Reply* reply,
                          std::wstring* error = nullptr);
bool TerminateTaskViaBroker(std::uint64_t taskId, bool includeTree,
                            Reply* reply, std::wstring* error = nullptr,
                            const std::wstring& reason = {});
bool ListTasksViaBroker(Reply* reply, std::wstring* error = nullptr);
bool GetTaskStatusViaBroker(std::uint64_t taskId, Reply* reply,
                            std::wstring* error = nullptr);
bool WaitTaskViaBroker(std::uint64_t taskId, std::uint64_t timeoutMs,
                       Reply* reply, std::wstring* error = nullptr);
bool SuspendTaskViaBroker(std::uint64_t taskId, bool includeTree,
                          Reply* reply, std::wstring* error = nullptr);
bool ResumeTaskViaBroker(std::uint64_t taskId, bool includeTree,
                         Reply* reply, std::wstring* error = nullptr);
bool ShutdownServiceViaBroker(Reply* reply,
                              std::wstring* error = nullptr);
bool RunProcessViaBroker(const std::wstring& commandLine, Reply* reply,
                         std::wstring* error = nullptr);
bool RunProcessViaBroker(const std::wstring& commandLine,
                         PrivilegeLevel privilege, Reply* reply,
                         std::wstring* error = nullptr,
                         const std::wstring& workingDirectory = {});
bool RunProcessViaBroker(const std::wstring& commandLine,
                         PrivilegeLevel privilege, const RunOptions& options,
                         Reply* reply, std::wstring* error = nullptr,
                         const std::wstring& workingDirectory = {});

class BrokerInteractiveSession {
public:
    using OutputHandler =
        std::function<void(bool stderrStream,
                           const std::vector<std::uint8_t>& bytes)>;

    BrokerInteractiveSession();
    ~BrokerInteractiveSession();
    BrokerInteractiveSession(const BrokerInteractiveSession&) = delete;
    BrokerInteractiveSession& operator=(const BrokerInteractiveSession&) =
        delete;

    bool Start(const std::wstring& commandLine, PrivilegeLevel privilege,
               const RunOptions& options, OutputHandler outputHandler,
               std::wstring* error = nullptr,
               const std::wstring& workingDirectory = {});
    bool SendInput(const std::vector<std::uint8_t>& bytes);
    void CloseInput();
    bool RedirectToConsole(TextEncoding encoding,
                           std::wstring* error = nullptr);
    bool TakeRedirectResult(bool* ok, std::wstring* detail);
    bool Wait(unsigned long timeoutMs = 0xFFFFFFFFul);
    bool IsActive() const;
    std::uint32_t ProcessId() const;
    std::uint64_t TaskId() const;
    Reply Result(std::wstring* error = nullptr) const;

private:
    class Impl;
    std::shared_ptr<Impl> impl_;
};

int RunInteractiveCommand(const std::wstring& commandLine,
                          PrivilegeLevel privilege, const RunOptions& options,
                          TextEncoding consoleEncoding);

}  // namespace zb
