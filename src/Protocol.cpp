#include "Protocol.h"

#include <algorithm>
#include <cwctype>
#include <limits>

namespace zb {
namespace {

void PutU16(std::uint8_t* destination, std::uint16_t value) {
    destination[0] = static_cast<std::uint8_t>(value);
    destination[1] = static_cast<std::uint8_t>(value >> 8);
}

void PutU32(std::uint8_t* destination, std::uint32_t value) {
    destination[0] = static_cast<std::uint8_t>(value);
    destination[1] = static_cast<std::uint8_t>(value >> 8);
    destination[2] = static_cast<std::uint8_t>(value >> 16);
    destination[3] = static_cast<std::uint8_t>(value >> 24);
}

std::uint16_t GetU16(const std::uint8_t* source) {
    return static_cast<std::uint16_t>(source[0]) |
           static_cast<std::uint16_t>(source[1] << 8);
}

std::uint32_t GetU32(const std::uint8_t* source) {
    return static_cast<std::uint32_t>(source[0]) |
           (static_cast<std::uint32_t>(source[1]) << 8) |
           (static_cast<std::uint32_t>(source[2]) << 16) |
           (static_cast<std::uint32_t>(source[3]) << 24);
}

bool IsKnownCommand(std::uint32_t value) {
    return value >= static_cast<std::uint32_t>(Command::Status) &&
           value <= static_cast<std::uint32_t>(Command::GetEnvironment);
}

bool EncodeFields(std::uint32_t command,
                  const std::vector<std::wstring>& arguments,
                  std::vector<std::uint8_t>* output, std::wstring* error) {
    if (!output) return false;
    output->clear();
    if (arguments.size() > kMaxArguments) {
        if (error) *error = L"参数数量超过协议上限";
        return false;
    }

    std::size_t characters = 0;
    for (const auto& argument : arguments) {
        if (argument.find(L'\0') != std::wstring::npos) {
            if (error) *error = L"参数包含嵌入的 NUL 字符";
            return false;
        }
        if (argument.size() >
            (std::numeric_limits<std::size_t>::max)() - characters - 1) {
            if (error) *error = L"请求过大";
            return false;
        }
        characters += argument.size() + 1;
    }
    if (characters > kMaxPayloadBytes / sizeof(wchar_t)) {
        if (error) *error = L"请求超过 64 KiB 限制";
        return false;
    }

    const std::size_t payloadBytes = characters * sizeof(wchar_t);
    output->resize(kFrameHeaderBytes + payloadBytes);
    PutU32(output->data(), kProtocolMagic);
    PutU16(output->data() + 4, kProtocolVersion);
    PutU16(output->data() + 6, 0);
    PutU32(output->data() + 8, command);
    PutU32(output->data() + 12, static_cast<std::uint32_t>(payloadBytes));

    std::uint8_t* destination = output->data() + kFrameHeaderBytes;
    for (const auto& argument : arguments) {
        for (const wchar_t character : argument) {
            const auto value = static_cast<std::uint16_t>(character);
            PutU16(destination, value);
            destination += 2;
        }
        PutU16(destination, 0);
        destination += 2;
    }
    return true;
}

InstanceConfig BuildInstanceConfig(const std::wstring& id) {
    InstanceConfig config;
    config.id = id;
#ifdef ZBROKER_TEST_NAMESPACE
    const std::wstring basePipe = L"ZBroker.UnitTest";
    const std::wstring baseRegistry = L"Software\\ZBroker.UnitTest";
    const std::wstring baseSingleton = L"ZBroker.UnitTest.Singleton";
#else
    const std::wstring basePipe = L"ZBroker.Service";
    const std::wstring baseRegistry = L"Software\\ZBroker";
    const std::wstring baseSingleton = L"ZBroker.Service.Singleton";
#endif
    const std::wstring suffix = id.empty() ? L"v9" : id + L".v9";
    config.pipeName = L"\\\\.\\pipe\\" + basePipe + L"." + suffix;
    config.registryKey = id.empty()
                             ? baseRegistry
                             : baseRegistry + L"\\Instances\\" + id;
    config.singletonName =
        L"Local\\" + baseSingleton + L"." + suffix;
    return config;
}

InstanceConfig g_activeInstance = BuildInstanceConfig(L"");

}  // namespace

bool NormalizeInstanceId(std::wstring_view input, std::wstring* normalized,
                         std::wstring* error) {
    if (!normalized) return false;
    if (input.empty()) {
        normalized->clear();
        return true;
    }
    if (input.size() > 32) {
        if (error) *error = L"实例名不能超过 32 个字符";
        return false;
    }
    std::wstring result;
    result.reserve(input.size());
    for (std::size_t index = 0; index < input.size(); ++index) {
        wchar_t ch = input[index];
        if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch - L'A' + L'a');
        const bool alphaNumeric =
            (ch >= L'a' && ch <= L'z') || (ch >= L'0' && ch <= L'9');
        const bool separator = ch == L'-' || ch == L'_';
        if (!alphaNumeric && !(separator && index > 0)) {
            if (error) {
                *error =
                    L"实例名只允许字母、数字、连字符和下划线，且首字符必须是字母或数字";
            }
            return false;
        }
        result.push_back(ch);
    }
    *normalized = std::move(result);
    return true;
}

bool SetActiveInstance(const std::wstring& id, std::wstring* error) {
    std::wstring normalized;
    if (!NormalizeInstanceId(id, &normalized, error)) return false;
    g_activeInstance = BuildInstanceConfig(normalized);
    return true;
}

const InstanceConfig& ActiveInstance() {
    return g_activeInstance;
}

const wchar_t* CommandName(Command command) {
    switch (command) {
        case Command::Status: return L"Status";
        case Command::KillProcess: return L"KillProcess";
        case Command::RunProcess: return L"RunProcess";
        case Command::RunInteractive: return L"RunInteractive";
        case Command::SessionStarted: return L"SessionStarted";
        case Command::SessionInput: return L"SessionInput";
        case Command::SessionOutput: return L"SessionOutput";
        case Command::SessionError: return L"SessionError";
        case Command::SessionEof: return L"SessionEof";
        case Command::SessionCancel: return L"SessionCancel";
        case Command::SessionRedirect: return L"SessionRedirect";
        case Command::TerminateTask: return L"TerminateTask";
        case Command::ListTasks: return L"ListTasks";
        case Command::GetTaskStatus: return L"GetTaskStatus";
        case Command::WaitTask: return L"WaitTask";
        case Command::SuspendTask: return L"SuspendTask";
        case Command::ResumeTask: return L"ResumeTask";
        case Command::ShutdownService: return L"ShutdownService";
        case Command::RunSystemOperation: return L"RunSystemOperation";
        case Command::ListCapabilities: return L"ListCapabilities";
        case Command::GetEnvironment: return L"GetEnvironment";
        default: return L"Unknown";
    }
}

bool EncodeMessage(const Message& message, std::vector<std::uint8_t>* output,
                   std::wstring* error) {
    if (!IsKnownCommand(static_cast<std::uint32_t>(message.command))) {
        if (error) *error = L"未知命令";
        return false;
    }
    return EncodeFields(static_cast<std::uint32_t>(message.command),
                        message.arguments, output, error);
}

bool DecodeMessage(const std::uint8_t* data, std::size_t bytes, Message* message,
                   std::wstring* error) {
    if (!data || !message || bytes < kFrameHeaderBytes) {
        if (error) *error = L"请求帧不完整";
        return false;
    }
    if (GetU32(data) != kProtocolMagic) {
        if (error) *error = L"协议标识不匹配";
        return false;
    }
    if (GetU16(data + 4) != kProtocolVersion) {
        if (error) *error = L"协议版本不兼容";
        return false;
    }
    if (GetU16(data + 6) != 0) {
        if (error) *error = L"请求帧包含未知标志";
        return false;
    }

    const std::uint32_t rawCommand = GetU32(data + 8);
    if (!IsKnownCommand(rawCommand)) {
        if (error) *error = L"命令不在固定白名单中";
        return false;
    }
    const std::uint32_t payloadBytes = GetU32(data + 12);
    if (payloadBytes > kMaxPayloadBytes || (payloadBytes % 2) != 0 ||
        bytes != kFrameHeaderBytes + static_cast<std::size_t>(payloadBytes)) {
        if (error) *error = L"请求长度无效";
        return false;
    }
    if (payloadBytes != 0 &&
        (data[bytes - 2] != 0 || data[bytes - 1] != 0)) {
        if (error) *error = L"字符串参数未正确终止";
        return false;
    }

    message->command = static_cast<Command>(rawCommand);
    message->arguments.clear();
    std::wstring current;
    const std::uint8_t* cursor = data + kFrameHeaderBytes;
    const std::size_t characterCount = payloadBytes / 2;
    for (std::size_t index = 0; index < characterCount; ++index) {
        const wchar_t value = static_cast<wchar_t>(GetU16(cursor));
        cursor += 2;
        if (value == L'\0') {
            message->arguments.push_back(std::move(current));
            current.clear();
            if (message->arguments.size() > kMaxArguments) {
                if (error) *error = L"参数数量超过协议上限";
                message->arguments.clear();
                return false;
            }
        } else {
            current.push_back(value);
        }
    }
    if (!current.empty()) {
        if (error) *error = L"字符串参数未正确终止";
        message->arguments.clear();
        return false;
    }
    return true;
}

bool EncodeReply(Command echoCommand, const Reply& reply,
                 std::vector<std::uint8_t>* output, std::wstring* error) {
    std::vector<std::wstring> fields;
    fields.reserve(11);
    fields.push_back(reply.ok ? L"1" : L"0");
    fields.push_back(reply.code);
    fields.push_back(reply.message);
    fields.push_back(reply.pid ? std::to_wstring(*reply.pid) : L"");
    fields.push_back(reply.exitCode ? std::to_wstring(*reply.exitCode) : L"");
    fields.push_back(reply.privilege);
    fields.push_back(reply.captureRequested ? L"1" : L"0");
    fields.push_back(reply.stdoutText);
    fields.push_back(reply.stderrText);
    fields.push_back(reply.taskId ? std::to_wstring(*reply.taskId) : L"");
    fields.push_back(reply.taskData);
    return EncodeFields(static_cast<std::uint32_t>(echoCommand), fields, output,
                        error);
}

bool DecodeReply(const std::uint8_t* data, std::size_t bytes, Reply* reply,
                 std::optional<Command>* echoCommand, std::wstring* error) {
    Message decoded;
    if (!DecodeMessage(data, bytes, &decoded, error) || !reply) return false;
    if ((decoded.arguments.size() != 5 && decoded.arguments.size() != 6 &&
         decoded.arguments.size() != 9 && decoded.arguments.size() != 10 &&
         decoded.arguments.size() != 11) ||
        decoded.arguments[0].size() != 1 ||
        (decoded.arguments[0][0] != L'0' && decoded.arguments[0][0] != L'1')) {
        if (error) *error = L"服务端响应字段无效";
        return false;
    }

    auto parseOptional = [](const std::wstring& text,
                            std::optional<std::uint32_t>* value) {
        value->reset();
        if (text.empty()) return true;
        std::uint64_t number = 0;
        for (const wchar_t ch : text) {
            if (ch < L'0' || ch > L'9') return false;
            number = number * 10 + static_cast<unsigned>(ch - L'0');
            if (number > (std::numeric_limits<std::uint32_t>::max)()) return false;
        }
        *value = static_cast<std::uint32_t>(number);
        return true;
    };

    Reply parsed;
    parsed.ok = decoded.arguments[0][0] == L'1';
    parsed.code = decoded.arguments[1];
    parsed.message = decoded.arguments[2];
    if (!parseOptional(decoded.arguments[3], &parsed.pid) ||
        !parseOptional(decoded.arguments[4], &parsed.exitCode)) {
        if (error) *error = L"服务端响应数字字段无效";
        return false;
    }
    if (decoded.arguments.size() == 5) {
        *reply = std::move(parsed);
        if (echoCommand) *echoCommand = decoded.command;
        return true;
    }
    parsed.privilege = decoded.arguments[5];
    if (decoded.arguments.size() >= 9) {
        if (decoded.arguments[6] != L"0" &&
            decoded.arguments[6] != L"1") {
            if (error) *error = L"服务端响应捕获标志无效";
            return false;
        }
        parsed.captureRequested = decoded.arguments[6] == L"1";
        parsed.stdoutText = decoded.arguments[7];
        parsed.stderrText = decoded.arguments[8];
    }
    if (decoded.arguments.size() >= 10) {
        std::uint64_t id = 0;
        for (const wchar_t ch : decoded.arguments[9]) {
            if (ch < L'0' || ch > L'9') {
                if (error) *error = L"服务端响应任务 ID 无效";
                return false;
            }
            const std::uint64_t digit =
                static_cast<std::uint64_t>(ch - L'0');
            if (id > (std::numeric_limits<std::uint64_t>::max)() / 10 ||
                (id ==
                     (std::numeric_limits<std::uint64_t>::max)() / 10 &&
                 digit >
                     (std::numeric_limits<std::uint64_t>::max)() % 10)) {
                if (error) *error = L"服务端响应任务 ID 溢出";
                return false;
            }
            id = id * 10 + digit;
        }
        if (!decoded.arguments[9].empty()) parsed.taskId = id;
    }
    if (decoded.arguments.size() == 11) {
        parsed.taskData = decoded.arguments[10];
    }
    *reply = std::move(parsed);
    if (echoCommand) *echoCommand = decoded.command;
    return true;
}

bool ConstantTimeEquals(const std::wstring& left, const std::wstring& right) {
    if (left.size() != right.size()) return false;
    unsigned difference = 0;
    for (std::size_t index = 0; index < left.size(); ++index) {
        difference |= static_cast<unsigned>(left[index] ^ right[index]);
    }
    return difference == 0;
}

}  // namespace zb
