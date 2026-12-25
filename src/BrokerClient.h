#pragma once

#include "Privilege.h"
#include "Protocol.h"

#include <string>
#include <vector>

namespace zb {

bool InvokeBroker(Command command, const std::vector<std::wstring>& arguments,
                  Reply* reply, std::wstring* error = nullptr);
bool PingBroker(Reply* reply, std::wstring* error = nullptr);
bool EnsureBroker(Reply* reply, std::wstring* error = nullptr);
bool KillProcessViaBroker(std::uint32_t pid, Reply* reply,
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

}  // namespace zb
