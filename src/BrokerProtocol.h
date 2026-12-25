#pragma once
// ============================================================================
// broker/BrokerProtocol.h - authenticated local broker frames.
//
// This is intentionally an allowlisted command channel, not a shell.
// ============================================================================

#include <windows.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace ze::broker {

inline constexpr wchar_t kPipeName[] = L"\\\\.\\pipe\\ZBroker.Service";
inline constexpr wchar_t kRegistryKey[] = L"Software\\ZBroker";
inline constexpr wchar_t kTokenValue[] = L"Token";
inline constexpr std::size_t kTokenBytes = 32;
inline constexpr std::size_t kMaxPayloadBytes = 64u * 1024u;

enum class Command : std::uint32_t {
    Ping = 1,
    KillProcess = 2,
    RunProcess = 3,
};

inline const wchar_t* CommandName(Command command) {
    switch (command) {
    case Command::Ping: return L"Ping";
    case Command::KillProcess: return L"KillProcess";
    case Command::RunProcess: return L"RunProcess";
    default: return L"Unknown";
    }
}

inline std::vector<char> Encode(Command command,
                                const std::vector<std::wstring>& args) {
    std::wstring joined;
    for (const auto& arg : args) {
        joined += arg;
        joined.push_back(L'\0');
    }
    const std::size_t payloadBytes = joined.size() * sizeof(wchar_t);
    std::vector<char> frame(sizeof(std::uint32_t) * 2 + payloadBytes);
    auto* header = reinterpret_cast<std::uint32_t*>(frame.data());
    header[0] = static_cast<std::uint32_t>(command);
    header[1] = static_cast<std::uint32_t>(payloadBytes);
    if (payloadBytes) {
        std::memcpy(frame.data() + sizeof(std::uint32_t) * 2,
                    joined.data(), payloadBytes);
    }
    return frame;
}

inline bool Decode(const char* data, std::size_t size, Command* command,
                   std::vector<std::wstring>* args) {
    if (!data || !command || !args || size < sizeof(std::uint32_t) * 2)
        return false;
    const auto* header = reinterpret_cast<const std::uint32_t*>(data);
    const std::uint32_t type = header[0];
    const std::uint32_t bytes = header[1];
    if (bytes > kMaxPayloadBytes ||
        size < sizeof(std::uint32_t) * 2 + bytes ||
        (bytes % sizeof(wchar_t)) != 0) {
        return false;
    }

    *command = static_cast<Command>(type);
    args->clear();
    const auto* text = reinterpret_cast<const wchar_t*>(
        data + sizeof(std::uint32_t) * 2);
    const std::size_t count = bytes / sizeof(wchar_t);
    std::wstring current;
    for (std::size_t i = 0; i < count; ++i) {
        if (text[i] == L'\0') {
            args->push_back(current);
            current.clear();
        } else {
            current.push_back(text[i]);
        }
    }
    return true;
}

inline bool ConstantTimeEquals(const std::wstring& a, const std::wstring& b) {
    if (a.size() != b.size()) return false;
    unsigned diff = 0;
    for (std::size_t i = 0; i < a.size(); ++i)
        diff |= static_cast<unsigned>(a[i] ^ b[i]);
    return diff == 0;
}

} // namespace ze::broker
