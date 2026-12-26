#pragma once

#include "TextCodec.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace zb {

#ifdef ZBROKER_TEST_NAMESPACE
inline constexpr wchar_t kPipeName[] =
    L"\\\\.\\pipe\\ZBroker.UnitTest.v9";
inline constexpr wchar_t kRegistryKey[] = L"Software\\ZBroker.UnitTest";
inline constexpr bool kEnforcePipeIntegrityLabel = false;
#else
inline constexpr wchar_t kPipeName[] = L"\\\\.\\pipe\\ZBroker.Service.v9";
inline constexpr wchar_t kRegistryKey[] = L"Software\\ZBroker";
inline constexpr bool kEnforcePipeIntegrityLabel = true;
#endif
inline constexpr wchar_t kTokenValue[] = L"Token";
inline constexpr std::size_t kTokenBytes = 32;
inline constexpr std::size_t kMaxPayloadBytes = 64u * 1024u;
inline constexpr std::size_t kMaxArguments = 64;
inline constexpr std::uint32_t kProtocolMagic = 0x314B425Au;  // ZBK1
inline constexpr std::uint16_t kProtocolVersion = 9;
inline constexpr std::size_t kFrameHeaderBytes = 16;
inline constexpr std::size_t kMaxFrameBytes = kFrameHeaderBytes + kMaxPayloadBytes;
inline constexpr std::uint32_t kRunTimeoutMs = 120000;

struct InstanceConfig {
    std::wstring id;
    std::wstring pipeName;
    std::wstring registryKey;
    std::wstring singletonName;

    bool IsDefault() const { return id.empty(); }
};

bool NormalizeInstanceId(std::wstring_view input, std::wstring* normalized,
                         std::wstring* error = nullptr);
bool SetActiveInstance(const std::wstring& id,
                       std::wstring* error = nullptr);
const InstanceConfig& ActiveInstance();

enum class Command : std::uint32_t {
    Status = 1,
    KillProcess = 2,
    RunProcess = 3,
    RunInteractive = 4,
    SessionStarted = 5,
    SessionInput = 6,
    SessionOutput = 7,
    SessionError = 8,
    SessionEof = 9,
    SessionCancel = 10,
    SessionRedirect = 11,
    TerminateTask = 12,
    ListTasks = 13,
    GetTaskStatus = 14,
    WaitTask = 15,
    SuspendTask = 16,
    ResumeTask = 17,
    ShutdownService = 18,
    RunSystemOperation = 19,
    ListCapabilities = 20,
    GetEnvironment = 21,
};

const wchar_t* CommandName(Command command);

struct Message {
    Command command = Command::Status;
    std::vector<std::wstring> arguments;
};

struct Reply {
    bool ok = false;
    std::wstring code;
    std::wstring message;
    std::optional<std::uint32_t> pid;
    std::optional<std::uint32_t> exitCode;
    std::wstring privilege;
    bool captureRequested = false;
    std::wstring stdoutText;
    std::wstring stderrText;
    std::optional<std::uint64_t> taskId;
    std::wstring taskData;
};

enum class ConsoleMode {
    None,
    Create,
    Attach,
    CreateAndAttach,
};

struct RunOptions {
    bool capture = false;
    bool visibleWindow = false;
    bool interactive = false;
    ConsoleMode consoleMode = ConsoleMode::None;
    std::uint32_t consoleAttachPid = 0;
    TextEncoding encoding = TextEncoding::Auto;
};

bool EncodeMessage(const Message& message, std::vector<std::uint8_t>* output,
                   std::wstring* error = nullptr);
bool DecodeMessage(const std::uint8_t* data, std::size_t bytes,
                   Message* message, std::wstring* error = nullptr);

bool EncodeReply(Command echoCommand, const Reply& reply,
                 std::vector<std::uint8_t>* output,
                 std::wstring* error = nullptr);
bool DecodeReply(const std::uint8_t* data, std::size_t bytes, Reply* reply,
                 std::optional<Command>* echoCommand = nullptr,
                 std::wstring* error = nullptr);

bool ConstantTimeEquals(const std::wstring& left, const std::wstring& right);

}  // namespace zb
