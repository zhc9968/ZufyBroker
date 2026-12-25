#pragma once

#include <cstdint>
#include <string>

namespace ze::broker {

bool BrokerAlive();
bool EnsureBroker(std::wstring* error = nullptr);
bool PingBroker(std::wstring* detail, std::wstring* error = nullptr);

// Destructive action. Callers must explicitly confirm the process with the user.
bool KillProcessViaBroker(std::uint32_t pid, std::wstring* error = nullptr);

// Runs with the broker's elevated token. The broker waits up to 120 seconds.
bool RunProcessViaBroker(const std::wstring& commandLine, std::wstring* message,
                         std::wstring* error = nullptr);

} // namespace ze::broker
