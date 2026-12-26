#include "src/Audit.h"
#include "src/ActivityModel.h"
#include "src/BrokerClient.h"
#include "src/BrokerService.h"
#include "src/Capabilities.h"
#include "src/Cli.h"
#include "src/Common.h"
#include "src/ConsoleHost.h"
#include "src/McpServer.h"
#include "src/MiniJson.h"
#include "src/Policy.h"
#include "src/Protocol.h"
#include "src/Security.h"
#include "src/SystemInfo.h"
#include "src/SystemOperations.h"
#include "src/TerminalBuffer.h"
#include "src/TerminalEditModel.h"

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_passed = 0;
int g_failed = 0;

#define CHECK(expression)                                                     \
    do {                                                                      \
        if (expression) {                                                     \
            ++g_passed;                                                       \
        } else {                                                              \
            ++g_failed;                                                       \
            std::printf("  [FAIL] %s:%d  %s\n", __FILE__, __LINE__,           \
                        #expression);                                         \
        }                                                                     \
    } while (false)

void TestProtocolRoundTrip() {
    using namespace zb;
    Message input;
    input.command = Command::RunProcess;
    input.arguments = {L"令牌", L"cmd.exe /c echo 路径", L"C:\\工作 目录"};
    std::vector<std::uint8_t> frame;
    std::wstring error;
    CHECK(EncodeMessage(input, &frame, &error));

    Message decoded;
    CHECK(DecodeMessage(frame.data(), frame.size(), &decoded, &error));
    CHECK(decoded.command == Command::RunProcess);
    CHECK(decoded.arguments == input.arguments);

    Reply expected;
    expected.ok = true;
    expected.code = L"STILL_RUNNING";
    expected.message = L"子进程仍在运行\n等待超时";
    expected.pid = 43210;
    expected.exitCode = 0;
    expected.privilege = L"standard";
    expected.captureRequested = true;
    expected.stdoutText = L"hello";
    expected.stderrText = L"warn";
    expected.taskId = 99;
    expected.taskData = L"[{\"id\":99}]";
    std::vector<std::uint8_t> replyFrame;
    CHECK(EncodeReply(Command::RunProcess, expected, &replyFrame, &error));
    Reply actual;
    std::optional<Command> echoed;
    CHECK(DecodeReply(replyFrame.data(), replyFrame.size(), &actual, &echoed,
                      &error));
    CHECK(echoed && *echoed == Command::RunProcess);
    CHECK(actual.ok == expected.ok);
    CHECK(actual.code == expected.code);
    CHECK(actual.message == expected.message);
    CHECK(actual.pid == expected.pid);
    CHECK(actual.exitCode == expected.exitCode);
    CHECK(actual.privilege == expected.privilege);
    CHECK(actual.captureRequested == expected.captureRequested);
    CHECK(actual.stdoutText == expected.stdoutText);
    CHECK(actual.stderrText == expected.stderrText);
    CHECK(actual.taskId == expected.taskId);
    CHECK(actual.taskData == expected.taskData);
}

void TestProtocolRejectsMalformedFrames() {
    using namespace zb;
    Message message;
    message.command = Command::Status;
    message.arguments = {L"token", L"payload"};
    std::vector<std::uint8_t> frame;
    CHECK(EncodeMessage(message, &frame));

    Message output;
    CHECK(!DecodeMessage(nullptr, 0, &output));
    CHECK(!DecodeMessage(frame.data(), kFrameHeaderBytes - 1, &output));
    CHECK(!DecodeMessage(frame.data(), frame.size() - 1, &output));

    auto badMagic = frame;
    badMagic[0] ^= 1;
    CHECK(!DecodeMessage(badMagic.data(), badMagic.size(), &output));
    auto badVersion = frame;
    badVersion[4] = kProtocolVersion + 1;
    CHECK(!DecodeMessage(badVersion.data(), badVersion.size(), &output));
    auto badFlags = frame;
    badFlags[6] = 1;
    CHECK(!DecodeMessage(badFlags.data(), badFlags.size(), &output));
    auto unknownCommand = frame;
    unknownCommand[8] = 99;
    CHECK(!DecodeMessage(unknownCommand.data(), unknownCommand.size(),
                         &output));
    auto oddLength = frame;
    oddLength[12] = 1;
    CHECK(!DecodeMessage(oddLength.data(), oddLength.size(), &output));

    std::vector<std::uint8_t> noTerminator(kFrameHeaderBytes + 4);
    noTerminator[0] = 0x5a;
    noTerminator[1] = 0x42;
    noTerminator[2] = 0x4b;
    noTerminator[3] = 0x31;
    noTerminator[4] = 2;
    noTerminator[8] = 1;
    noTerminator[12] = 4;
    noTerminator[kFrameHeaderBytes] = 'a';
    noTerminator[kFrameHeaderBytes + 2] = 1;
    CHECK(!DecodeMessage(noTerminator.data(), noTerminator.size(), &output));

    std::vector<std::uint8_t> trailing = frame;
    trailing.push_back(0xaa);
    CHECK(!DecodeMessage(trailing.data(), trailing.size(), &output));

    std::vector<std::uint8_t> emptyReply;
    Reply parsed;
    CHECK(!DecodeReply(emptyReply.data(), emptyReply.size(), &parsed));

    Message invalid;
    invalid.command = static_cast<Command>(42);
    CHECK(!EncodeMessage(invalid, &frame));

    Message embedded;
    embedded.arguments = {std::wstring(L"a\0b", 3)};
    CHECK(!EncodeMessage(embedded, &frame));

    Message tooMany;
    tooMany.arguments.resize(kMaxArguments + 1);
    CHECK(!EncodeMessage(tooMany, &frame));

    Message huge;
    huge.arguments = {std::wstring(kMaxPayloadBytes, L'x')};
    CHECK(!EncodeMessage(huge, &frame));

    CHECK(ConstantTimeEquals(L"abc", L"abc"));
    CHECK(!ConstantTimeEquals(L"abc", L"abd"));
    CHECK(!ConstantTimeEquals(L"abc", L"abcd"));
    CHECK(std::wstring(CommandName(Command::Status)) == L"Status");
    CHECK(std::wstring(CommandName(Command::KillProcess)) == L"KillProcess");
    CHECK(std::wstring(CommandName(Command::RunProcess)) == L"RunProcess");
    CHECK(std::wstring(CommandName(Command::SessionRedirect)) ==
          L"SessionRedirect");
    CHECK(std::wstring(CommandName(Command::TerminateTask)) ==
          L"TerminateTask");
    CHECK(std::wstring(CommandName(Command::RunSystemOperation)) ==
          L"RunSystemOperation");
    CHECK(std::wstring(CommandName(Command::ListCapabilities)) ==
          L"ListCapabilities");
    CHECK(std::wstring(CommandName(Command::GetEnvironment)) ==
          L"GetEnvironment");
}

void TestReplyRejectsMalformedFields() {
    using namespace zb;
    auto frameFor = [](std::vector<std::wstring> fields) {
        Message message;
        message.command = Command::Status;
        message.arguments = std::move(fields);
        std::vector<std::uint8_t> frame;
        EncodeMessage(message, &frame);
        return frame;
    };

    Reply reply;
    auto tooFew = frameFor({L"1", L"OK"});
    CHECK(!DecodeReply(tooFew.data(), tooFew.size(), &reply));
    auto badStatus = frameFor({L"yes", L"OK", L"ok", L"", L""});
    CHECK(!DecodeReply(badStatus.data(), badStatus.size(), &reply));
    auto badNumber = frameFor({L"1", L"OK", L"ok", L"12x", L""});
    CHECK(!DecodeReply(badNumber.data(), badNumber.size(), &reply));
    auto overflow =
        frameFor({L"1", L"OK", L"ok", L"4294967296", L""});
    CHECK(!DecodeReply(overflow.data(), overflow.size(), &reply));
}

void TestCommandLineParser() {
    using namespace zb;
    ParsedCommand parsed;
    std::wstring error;

    CHECK(ParseCommandLine({}, &parsed, &error));
    CHECK(parsed.action == Action::Serve);
    CHECK(!parsed.hideServiceConsole);
    CHECK(ParseCommandLine({L"--service", L"--hidden-console"}, &parsed,
                           &error));
    CHECK(parsed.action == Action::Serve && parsed.hideServiceConsole);
    CHECK(ParseCommandLine({L"--client", L"ping"}, &parsed, &error));
    CHECK(parsed.action == Action::Status);
    CHECK(ParseCommandLine({L"--client=status"}, &parsed, &error));
    CHECK(parsed.action == Action::Status);
    CHECK(ParseCommandLine({L"capabilities"}, &parsed, &error));
    CHECK(parsed.action == Action::Capabilities);
    CHECK(ParseCommandLine({L"environment"}, &parsed, &error));
    CHECK(parsed.action == Action::Environment);
    CHECK(ParseCommandLine(
        {L"system", L"process.list", L"--as=standard",
         L"--params={\"limit\":5}"},
        &parsed, &error));
    CHECK(parsed.action == Action::System);
    CHECK(parsed.operationId == L"process.list");
    CHECK(parsed.privilege == PrivilegeLevel::Standard);
    CHECK(parsed.operationParams == L"{\"limit\":5}");
    CHECK(ParseCommandLine(
        {L"system", L"filesystem.stat", L"--privilege", L"guest",
         L"--params-file", L"C:\\tmp\\params.json"},
        &parsed, &error));
    CHECK(parsed.operationId == L"filesystem.stat");
    CHECK(parsed.operationParamsFile == L"C:\\tmp\\params.json");
    CHECK(ParseCommandLine(
        {L"system", L"process.get", L"--as=admin", L"--params-stdin"},
        &parsed, &error));
    CHECK(parsed.operationParamsStdin);
    CHECK(!ParseCommandLine({L"system", L"process.list"}, &parsed, &error));
    CHECK(!ParseCommandLine(
        {L"system", L"process.list", L"--as=admin", L"--params={}",
         L"--params-stdin"},
        &parsed, &error));
    CHECK(ParseCommandLine({L"ensure"}, &parsed, &error));
    CHECK(parsed.action == Action::Ensure);
    CHECK(ParseCommandLine({L"help"}, &parsed, &error));
    CHECK(parsed.action == Action::Help);
    for (const std::wstring alias :
         {L"/help", L"/?", L"-help", L"/h", L"-h", L"--help", L"-?"}) {
        CHECK(ParseCommandLine({alias}, &parsed, &error));
        CHECK(parsed.action == Action::Help);
    }
    CHECK(ParseCommandLine({L"version"}, &parsed, &error));
    CHECK(parsed.action == Action::Version);

    CHECK(ParseCommandLine({L"kill", L"--pid=4294967295"}, &parsed, &error));
    CHECK(parsed.action == Action::Kill && parsed.pid == 4294967295u);
    CHECK(ParseCommandLine({L"kill", L"1234"}, &parsed, &error));
    CHECK(parsed.pid == 1234);
    CHECK(ParseCommandLine({L"kill", L"--pid", L"77"}, &parsed, &error));
    CHECK(parsed.pid == 77);
    CHECK(!ParseCommandLine({L"kill", L"--pid=0"}, &parsed, &error));
    CHECK(!ParseCommandLine({L"kill", L"--pid=-1"}, &parsed, &error));
    CHECK(!ParseCommandLine({L"kill", L"--pid=12x"}, &parsed, &error));
    CHECK(!ParseCommandLine({L"kill", L"--pid=4294967296"}, &parsed, &error));
    CHECK(!ParseCommandLine({L"kill"}, &parsed, &error));

    CHECK(ParseCommandLine(
        {L"terminate-task", L"--id=42", L"--tree",
         L"--reason=用户要求停止"},
        &parsed, &error));
    CHECK(parsed.action == Action::TerminateTask);
    CHECK(parsed.taskId == 42);
    CHECK(parsed.taskTree);
    CHECK(parsed.taskReason == L"用户要求停止");
    CHECK(ParseCommandLine(
        {L"kill-task", L"--task-id", L"99", L"--reason", L"无响应"},
        &parsed, &error));
    CHECK(parsed.taskId == 99);
    CHECK(!ParseCommandLine({L"terminate-task"}, &parsed, &error));
    CHECK(!ParseCommandLine({L"terminate-task", L"--id=0"}, &parsed,
                            &error));
    CHECK(!ParseCommandLine({L"terminate-task", L"--id=abc"}, &parsed,
                            &error));
    CHECK(ParseCommandLine({L"tasks", L"list"}, &parsed, &error));
    CHECK(parsed.action == Action::Tasks &&
          parsed.taskOperation == L"list");
    CHECK(ParseCommandLine(
        {L"tasks", L"status", L"--id=77"}, &parsed, &error));
    CHECK(parsed.taskOperation == L"status" && parsed.taskId == 77);
    CHECK(ParseCommandLine(
        {L"tasks", L"wait", L"--id=77", L"--timeout-ms=2500"},
        &parsed, &error));
    CHECK(parsed.taskOperation == L"wait" &&
          parsed.taskTimeoutMs == 2500);
    CHECK(ParseCommandLine(
        {L"tasks", L"terminate", L"--id=77", L"--tree",
         L"--reason", L"维护"},
        &parsed, &error));
    CHECK(parsed.taskOperation == L"terminate" && parsed.taskTree &&
          parsed.taskReason == L"维护");
    CHECK(ParseCommandLine(
        {L"tasks", L"suspend", L"--id=77"}, &parsed, &error));
    CHECK(parsed.taskOperation == L"suspend");
    CHECK(ParseCommandLine(
        {L"tasks", L"resume", L"--id=77", L"--tree"}, &parsed, &error));
    CHECK(parsed.taskOperation == L"resume" && parsed.taskTree);
    CHECK(!ParseCommandLine({L"tasks"}, &parsed, &error));
    CHECK(!ParseCommandLine({L"tasks", L"wait"}, &parsed, &error));
    CHECK(!ParseCommandLine(
        {L"tasks", L"wait", L"--id=1", L"--timeout-ms=abc"}, &parsed,
        &error));
    CHECK(ParseCommandLine({L"shutdown-instance"}, &parsed, &error));
    CHECK(parsed.action == Action::Shutdown);
    CHECK(ParseCommandLine({L"restart"}, &parsed, &error));
    CHECK(parsed.action == Action::Restart);
    CHECK(ParseCommandLine({L"mcp"}, &parsed, &error));
    CHECK(parsed.action == Action::Mcp);
    CHECK(ParseCommandLine({L"mcp", L"--stdio"}, &parsed, &error));
    CHECK(parsed.action == Action::Mcp);
    CHECK(!ParseCommandLine({L"mcp", L"--http"}, &parsed, &error));
    CHECK(ParseCommandLine({L"--instance=standby", L"mcp", L"--stdio"},
                           &parsed, &error));
    CHECK(parsed.action == Action::Mcp &&
          parsed.instanceId == L"standby");

    CHECK(ParseCommandLine(
        {L"run", L"--", L"cmd.exe /d /c echo hello world"}, &parsed, &error));
    CHECK(parsed.action == Action::Run);
    CHECK(parsed.privilege == PrivilegeLevel::Admin);
    CHECK(parsed.processCommandLine == L"cmd.exe /d /c echo hello world");
    CHECK(ParseCommandLine({L"run", L"cmd.exe", L"/c", L"echo", L"hello"},
                           &parsed, &error));
    CHECK(parsed.processCommandLine == L"cmd.exe /c echo hello");
    CHECK(!ParseCommandLine({L"run", L"--"}, &parsed, &error));
    CHECK(!ParseCommandLine({L"unknown"}, &parsed, &error));
    CHECK(!ParseCommandLine({L"ping", L"extra"}, &parsed, &error));

    CHECK(ParseCommandLine({L"--instance=STANDBY", L"ping"}, &parsed,
                           &error));
    CHECK(parsed.action == Action::Status);
    CHECK(parsed.instanceId == L"standby");
    CHECK(ParseCommandLine({L"ensure", L"--instance", L"Backup-2"}, &parsed,
                           &error));
    CHECK(parsed.action == Action::Ensure);
    CHECK(parsed.instanceId == L"backup-2");
    CHECK(ParseCommandLine(
        {L"--instance=standby", L"run", L"--as=guest", L"--", L"cmd.exe",
         L"--instance=child"},
        &parsed, &error));
    CHECK(parsed.instanceId == L"standby");
    CHECK(parsed.privilege == PrivilegeLevel::Guest);
    CHECK(parsed.processCommandLine == L"cmd.exe --instance=child");
    CHECK(!ParseCommandLine({L"--instance=bad name", L"ping"}, &parsed,
                            &error));
    CHECK(!ParseCommandLine({L"--instance=-bad", L"ping"}, &parsed, &error));
    CHECK(!ParseCommandLine({L"--instance"}, &parsed, &error));

    CHECK(ParseCommandLine(
        {L"run", L"--as=trustedinstaller", L"--", L"cmd.exe", L"/c", L"ver"},
        &parsed, &error));
    CHECK(parsed.privilege == PrivilegeLevel::TrustedInstaller);
    CHECK(parsed.processCommandLine == L"cmd.exe /c ver");
    CHECK(ParseCommandLine(
        {L"run", L"--privilege", L"standard", L"--", L"whoami"}, &parsed,
        &error));
    CHECK(parsed.privilege == PrivilegeLevel::Standard);
    CHECK(ParseCommandLine(
        {L"run", L"--as", L"guest", L"cmd.exe", L"/c", L"whoami"}, &parsed,
        &error));
    CHECK(parsed.privilege == PrivilegeLevel::Guest);
    CHECK(parsed.processCommandLine == L"cmd.exe /c whoami");
    CHECK(ParseCommandLine(
        {L"run", L"--capture", L"--console", L"--as=standard", L"--",
         L"cmd.exe /c echo hello"},
        &parsed, &error));
    CHECK(parsed.captureOutput);
    CHECK(!parsed.visibleWindow);
    CHECK(parsed.consoleMode == ConsoleMode::Create);
    CHECK(parsed.privilege == PrivilegeLevel::Standard);
    CHECK(ParseCommandLine(
        {L"run", L"--console=create", L"--", L"cmd.exe"}, &parsed,
        &error));
    CHECK(parsed.consoleMode == ConsoleMode::Create);
    CHECK(ParseCommandLine(
        {L"run", L"--console=attach:4321", L"--", L"cmd.exe"}, &parsed,
        &error));
    CHECK(parsed.consoleMode == ConsoleMode::Attach);
    CHECK(parsed.consoleAttachPid == 4321);
    CHECK(ParseCommandLine(
        {L"run", L"--console=create+attach", L"--", L"cmd.exe"},
        &parsed, &error));
    CHECK(parsed.consoleMode == ConsoleMode::CreateAndAttach);
    CHECK(!ParseCommandLine(
        {L"run", L"--console=attach:0", L"--", L"cmd.exe"}, &parsed,
        &error));
    CHECK(!ParseCommandLine(
        {L"run", L"--console=unknown", L"--", L"cmd.exe"}, &parsed,
        &error));
    CHECK(ParseCommandLine(
        {L"run", L"--interactive", L"--window=auto", L"--encoding=gbk",
         L"--as=standard", L"--", L"tool.exe"},
        &parsed, &error));
    CHECK(parsed.interactive && parsed.visibleWindow);
    CHECK(parsed.encoding == TextEncoding::Gbk);
    CHECK(ParseCommandLine(
        {L"run", L"--window=hidden", L"--", L"cmd.exe"}, &parsed, &error));
    CHECK(!parsed.visibleWindow);
    CHECK(!ParseCommandLine(
        {L"run", L"--as=system", L"--", L"cmd.exe"}, &parsed, &error));
    CHECK(ParseCommandLine(
        {L"run", L"--as=guest", L"--as=standard", L"cmd.exe"}, &parsed,
        &error));
    CHECK(parsed.privilege == PrivilegeLevel::Standard);

    PrivilegeLevel privilege{};
    CHECK(ParsePrivilege(L"admin", &privilege) &&
          privilege == PrivilegeLevel::Admin);
    CHECK(ParsePrivilege(L"ti", &privilege) &&
          privilege == PrivilegeLevel::TrustedInstaller);
    CHECK(ParsePrivilege(L"normal", &privilege) &&
          privilege == PrivilegeLevel::Standard);
    CHECK(ParsePrivilege(L"untrusted", &privilege) &&
          privilege == PrivilegeLevel::Guest);
    CHECK(!ParsePrivilege(L"system", &privilege));

    SecurityPolicy callerPolicy;
    CHECK(callerPolicy.confirmRun);
    CHECK(callerPolicy.confirmKill);
    CHECK(callerPolicy.confirmTrustedInstaller);
    CHECK(callerPolicy.allowBasicResponsesWhilePaused);
    callerPolicy.callerMode = CallerListMode::Whitelist;
    callerPolicy.callerList = {L"powershell.exe",
                               L"C:\\Windows\\System32\\cmd.exe"};
    CHECK(CallerAllowed(callerPolicy,
                        L"C:\\Windows\\System32\\WindowsPowerShell\\v1.0\\powershell.exe"));
    CHECK(CallerAllowed(callerPolicy, L"C:\\Windows\\System32\\cmd.exe"));
    CHECK(!CallerAllowed(callerPolicy, L"C:\\Tools\\rogue.exe"));
    callerPolicy.callerMode = CallerListMode::Blacklist;
    CHECK(!CallerAllowed(callerPolicy, L"C:\\Windows\\System32\\cmd.exe"));
    CHECK(CallerAllowed(callerPolicy, L"C:\\Tools\\other.exe"));
    CallerListMode mode{};
    CHECK(ParseCallerListMode(L"whitelist", &mode) &&
          mode == CallerListMode::Whitelist);
    CHECK(ParseCallerListMode(L"blacklist", &mode) &&
          mode == CallerListMode::Blacklist);

    std::wstring normalized;
    CHECK(NormalizeInstanceId(L"StandBy_01", &normalized, &error));
    CHECK(normalized == L"standby_01");
    CHECK(SetActiveInstance(L"standby", &error));
    CHECK(!ActiveInstance().IsDefault());
    CHECK(ActiveInstance().pipeName.find(L"standby") != std::wstring::npos);
    CHECK(ActiveInstance().registryKey.find(L"standby") !=
          std::wstring::npos);
    CHECK(ActiveInstance().singletonName.find(L"standby") !=
          std::wstring::npos);
    CHECK(AuditPathForInstance(L"standby").find(L"instances\\standby") !=
          std::wstring::npos);
    CHECK(SetActiveInstance(L"", &error));
    CHECK(ActiveInstance().IsDefault());

    CHECK(QuoteArgument(L"plain") == L"plain");
    CHECK(QuoteArgument(L"a b") == L"\"a b\"");
    CHECK(QuoteArgument(L"") == L"\"\"");
    CHECK(QuoteArgument(L"a\"b") == L"\"a\\\"b\"");
    CHECK(QuoteArgument(L"a\\") == L"a\\");
    CHECK(QuoteArgument(L"a b\\") == L"\"a b\\\\\"");
}

void TestTextUtilities() {
    CHECK(zb::JsonEscape(L"a\"b\\c\n\t\x01") ==
          L"a\\\"b\\\\c\\n\\t\\u0001");
    CHECK(zb::SanitizeOneLine(L"a\tb\r\nc") == L"a b  c");
    CHECK(zb::FileNameOf(L"C:\\alpha\\beta.exe") == L"beta.exe");
    CHECK(zb::FileNameOf(L"plain.exe") == L"plain.exe");
    CHECK(zb::WideToUtf8(L"中文") == std::string("\xE4\xB8\xAD\xE6\x96\x87"));

    const std::vector<std::uint8_t> raw = {0x00, 0x01, 0xFE, 0x7F, 'A'};
    const std::wstring encoded = zb::Base64Encode(raw);
    std::vector<std::uint8_t> decoded;
    CHECK(zb::Base64Decode(encoded, &decoded));
    CHECK(decoded == raw);
    CHECK(!zb::Base64Decode(L"bad!", &decoded));
    zb::TextEncoding encoding{};
    CHECK(zb::ParseTextEncoding(L"utf-8", &encoding) &&
          encoding == zb::TextEncoding::Utf8);
    CHECK(zb::ParseTextEncoding(L"cp936", &encoding) &&
          encoding == zb::TextEncoding::Gbk);
    const std::wstring sample = L"中文ABC";
    for (const zb::TextEncoding testEncoding :
         {zb::TextEncoding::Utf8, zb::TextEncoding::Gbk,
          zb::TextEncoding::Utf16LE}) {
        CHECK(zb::DecodeTextBytes(zb::EncodeText(sample, testEncoding),
                                  testEncoding) == sample);
    }
    {
        const std::wstring unicode = L"中文😀结束";
        for (const zb::TextEncoding decoderEncoding :
             {zb::TextEncoding::Utf8, zb::TextEncoding::Gbk,
              zb::TextEncoding::Utf16LE}) {
            const std::wstring expected =
                decoderEncoding == zb::TextEncoding::Gbk
                    ? L"中文结束"
                    : unicode;
            const std::vector<std::uint8_t> bytes =
                zb::EncodeText(expected, decoderEncoding);
            zb::StreamingTextDecoder decoder(decoderEncoding);
            std::wstring rebuilt;
            for (const std::uint8_t byte : bytes) {
                rebuilt += decoder.Decode(&byte, 1);
            }
            rebuilt += decoder.Flush();
            CHECK(rebuilt == expected);
        }
        zb::StreamingTextDecoder decoder(zb::TextEncoding::Utf8);
        const std::vector<std::uint8_t> first = {0xE4, 0xB8};
        const std::vector<std::uint8_t> second = {0xAD};
        CHECK(decoder.Decode(first).empty());
        CHECK(decoder.Decode(second) == L"中");
        CHECK(decoder.Flush().empty());
    }

    PSECURITY_DESCRIPTOR descriptor = nullptr;
    std::wstring error;
    CHECK(zb::BuildPipeSecurityDescriptor(&descriptor, &error));
    CHECK(descriptor != nullptr);
    if (descriptor) {
        CHECK(IsValidSecurityDescriptor(descriptor) != FALSE);
        LocalFree(descriptor);
    }
}

void TestMiniJson() {
    using namespace zb;
    const std::wstring input = LR"JSON({"a":true,"b":-12.5e2,"c":"line\n\u4e2d\ud83d\ude00","d":[null,false]})JSON";
    json::Value parsed;
    std::wstring error;
    CHECK(json::Parse(input, &parsed, &error));
    CHECK(parsed.IsObject());
    const json::Value* a = parsed.Find(L"a");
    const json::Value* b = parsed.Find(L"b");
    const json::Value* c = parsed.Find(L"c");
    const json::Value* d = parsed.Find(L"d");
    CHECK(a && a->IsBool() && a->boolean);
    CHECK(b && b->IsNumber() && b->scalar == L"-12.5e2");
    CHECK(c && c->IsString() &&
          c->scalar == std::wstring(L"line\n\u4e2d") + L"\U0001F600");
    CHECK(d && d->IsArray() && d->array.size() == 2 &&
          d->array[0].IsNull() && d->array[1].IsBool() &&
          !d->array[1].boolean);
    const std::wstring serialized = json::Stringify(parsed);
    json::Value roundTrip;
    CHECK(json::Parse(serialized, &roundTrip, &error));
    CHECK(json::Stringify(roundTrip) == serialized);

    std::uint64_t number = 0;
    CHECK(json::TryUnsignedInteger(json::Value::MakeNumber(L"18446744073709551615"),
                                   &number));
    CHECK(number == 18446744073709551615ull);
    number = 0;
    CHECK(json::TryUnsignedInteger(json::Value::MakeString(L"42"), &number));
    CHECK(number == 42);
    CHECK(!json::TryUnsignedInteger(json::Value::MakeNumber(L"-1"), &number));
    CHECK(!json::TryUnsignedInteger(json::Value::MakeNumber(L"1.5"), &number));

    json::Value rejected;
    for (const std::wstring invalid :
         {LR"JSON({"a":01})JSON", LR"JSON({"a":1,})JSON",
          LR"JSON({"a":1,"a":2})JSON", LR"JSON([1,])JSON",
          LR"JSON({"a":"\x"})JSON", LR"JSON({"a":1} trailing)JSON",
          LR"JSON({"a":"\ud800"})JSON"}) {
        CHECK(!json::Parse(invalid, &rejected, &error));
    }
}

void TestMcpSession() {
    using namespace zb;
    int calls = 0;
    McpSession session([&](const std::wstring& name,
                           const json::Value& arguments) {
        ++calls;
        McpToolOutcome outcome;
        const json::Value* value = arguments.Find(L"value");
        outcome.text = L"stub:" + name +
                       (value && value->IsString()
                            ? L":" + value->scalar
                            : L"");
        outcome.hasStructured = true;
        outcome.structured = json::Value::MakeObject();
        outcome.structured.Set(
            L"name", json::Value::MakeString(name));
        return outcome;
    });

    auto parseResponse = [](const std::wstring& line,
                            json::Value* value) {
        std::wstring parseError;
        return !line.empty() &&
               json::Parse(line, value, &parseError);
    };

    json::Value response;
    CHECK(parseResponse(
        session.HandleLine(
            LR"JSON({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-11-25","capabilities":{},"clientInfo":{"name":"test","version":"1"}}})JSON"),
        &response));
    const json::Value* result = response.Find(L"result");
    CHECK(result && result->Find(L"protocolVersion") &&
          result->Find(L"protocolVersion")->scalar == L"2025-11-25");
    CHECK(result && result->Find(L"capabilities") &&
          result->Find(L"capabilities")->Find(L"tools"));
    CHECK(result && !result->Find(L"resultType"));

    CHECK(session.HandleLine(
              LR"JSON({"jsonrpc":"2.0","method":"notifications/initialized"})JSON")
              .empty());
    CHECK(parseResponse(
        session.HandleLine(
            LR"JSON({"jsonrpc":"2.0","id":"list-1","method":"tools/list","params":{}})JSON"),
        &response));
    result = response.Find(L"result");
    CHECK(result && result->Find(L"tools") &&
          result->Find(L"tools")->IsArray() &&
          result->Find(L"tools")->array.size() == 12);
    bool sawCapabilitiesTool = false;
    bool sawEnvironmentTool = false;
    bool sawSystemOperationTool = false;
    for (const auto& tool : result->Find(L"tools")->array) {
        const json::Value* name = tool.Find(L"name");
        if (!name) continue;
        sawCapabilitiesTool |= name->scalar == L"zbroker_capabilities";
        sawEnvironmentTool |= name->scalar == L"zbroker_environment";
        sawSystemOperationTool |=
            name->scalar == L"zbroker_system_operation";
    }
    CHECK(sawCapabilitiesTool);
    CHECK(sawEnvironmentTool);
    CHECK(sawSystemOperationTool);
    CHECK(!result->Find(L"resultType"));

    CHECK(parseResponse(
        session.HandleLine(
            LR"JSON({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"zbroker_status","arguments":{"value":"x"}}})JSON"),
        &response));
    result = response.Find(L"result");
    CHECK(calls == 1);
    CHECK(result && result->Find(L"isError") &&
          !result->Find(L"isError")->boolean);
    CHECK(result && result->Find(L"structuredContent") &&
          result->Find(L"structuredContent")->Find(L"name")->scalar ==
              L"zbroker_status");
    CHECK(!result->Find(L"resultType"));

    CHECK(parseResponse(
        session.HandleLine(
            LR"JSON({"jsonrpc":"2.0","id":3,"method":"server/discover","params":{"_meta":{"io.modelcontextprotocol/protocolVersion":"2026-07-28","io.modelcontextprotocol/clientCapabilities":{}}}})JSON"),
        &response));
    result = response.Find(L"result");
    CHECK(result && result->Find(L"resultType") &&
          result->Find(L"resultType")->scalar == L"complete");
    CHECK(result && result->Find(L"supportedVersions") &&
          result->Find(L"supportedVersions")->array.size() == 1 &&
          result->Find(L"supportedVersions")->array[0].scalar ==
              L"2026-07-28");

    CHECK(parseResponse(
        session.HandleLine(
            LR"JSON({"jsonrpc":"2.0","id":4,"method":"tools/list","params":{"_meta":{"io.modelcontextprotocol/protocolVersion":"2026-07-28","io.modelcontextprotocol/clientCapabilities":{}}}})JSON"),
        &response));
    result = response.Find(L"result");
    CHECK(result && result->Find(L"resultType") &&
          result->Find(L"resultType")->scalar == L"complete");
    CHECK(result && result->Find(L"ttlMs") &&
          result->Find(L"cacheScope") &&
          result->Find(L"cacheScope")->scalar == L"public");

    CHECK(parseResponse(
        session.HandleLine(
            LR"JSON({"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"zbroker_status","arguments":{},"_meta":{"io.modelcontextprotocol/protocolVersion":"2026-07-28","io.modelcontextprotocol/clientCapabilities":{}}}})JSON"),
        &response));
    result = response.Find(L"result");
    CHECK(calls == 2);
    CHECK(result && result->Find(L"resultType") &&
          result->Find(L"resultType")->scalar == L"complete");
    CHECK(result && result->Find(L"isError") &&
          !result->Find(L"isError")->boolean);

    CHECK(parseResponse(
        session.HandleLine(
            LR"JSON({"jsonrpc":"2.0","id":6,"method":"server/discover","params":{"_meta":{"io.modelcontextprotocol/protocolVersion":"1900-01-01","io.modelcontextprotocol/clientCapabilities":{}}}})JSON"),
        &response));
    const json::Value* error = response.Find(L"error");
    CHECK(error && error->Find(L"code") &&
          error->Find(L"code")->scalar == L"-32022");

    CHECK(parseResponse(
        session.HandleLine(
            LR"JSON({"jsonrpc":"2.0","id":7,"method":"tools/call","params":{"name":"unknown","arguments":{}}})JSON"),
        &response));
    error = response.Find(L"error");
    CHECK(error && error->Find(L"code") &&
          error->Find(L"code")->scalar == L"-32602");

    CHECK(parseResponse(session.HandleLine(L"{not json"), &response));
    error = response.Find(L"error");
    CHECK(error && error->Find(L"code") &&
          error->Find(L"code")->scalar == L"-32700");
}

void TestTerminalBuffer() {
    zb::TerminalBuffer terminal;
    terminal.Feed(L"10%\r20%\r100%\n");
    CHECK(terminal.Text() == L"100%\n");
    terminal.Reset();
    terminal.Feed(L"\x1b[31mred\x1b[0m normal\n");
    CHECK(terminal.Text() == L"red normal\n");
    terminal.Reset();
    terminal.Feed(L"\x1b]0;window title\x07ok");
    CHECK(terminal.Text() == L"ok");
    terminal.Reset();
    terminal.Feed(L"abc\b\bX\n\tZ");
    CHECK(terminal.Text() == L"aXc\n        Z");
    terminal.Reset();
    terminal.Feed(L"progress\x1b[2Kdone");
    CHECK(terminal.Text() == L"done");

    terminal.Reset();
    terminal.Feed(L"C:\\work>");
    terminal.Feed(L"dir\r\nnext");
    CHECK(terminal.Text() == L"C:\\work>dir\nnext");

    terminal.Reset();
    terminal.Feed(L"base");
    terminal.BeginTextViewUpdate();
    terminal.Feed(L"+tail\n");
    const auto appendUpdate = terminal.EndTextViewUpdate();
    CHECK(appendUpdate.valid && !appendUpdate.reset);
    CHECK(appendUpdate.removedPrefix == 0);
    terminal.BeginTextViewUpdate();
    terminal.Feed(L"X\bY");
    const auto overwriteUpdate = terminal.EndTextViewUpdate();
    CHECK(!overwriteUpdate.valid);

    // Column limits are enforced incrementally; Trim() must not need an
    // O(history) rescan to keep a single oversized line in check.
    terminal.Reset();
    terminal.BeginTextViewUpdate();
    terminal.Feed(std::wstring(50000, L'x'));
    const auto cappedUpdate = terminal.EndTextViewUpdate();
    CHECK(cappedUpdate.valid && !cappedUpdate.reset);
    CHECK(terminal.Text().size() == 32768);
    terminal.Reset();
    terminal.Feed(L"\x1b[1G\x1b[50000Cz");
    CHECK(terminal.Text().size() == 32768);

    terminal.Reset();
    std::wstring longScrollback;
    for (int line = 0; line < 110000; ++line) {
        longScrollback += L"line-" + std::to_wstring(line) + L"\n";
    }
    terminal.BeginTextViewUpdate();
    terminal.Feed(longScrollback);
    const auto trimmedUpdate = terminal.EndTextViewUpdate();
    CHECK(trimmedUpdate.valid && !trimmedUpdate.reset);
    CHECK(trimmedUpdate.removedPrefix > 0);
    const std::wstring retained = terminal.Text();
    CHECK(retained.find(L"line-10000\n") == std::wstring::npos);
    CHECK(retained.find(L"line-10001\n") != std::wstring::npos);
    CHECK(retained.find(L"line-109999\n") != std::wstring::npos);
}

void TestTerminalSelectionRemap() {
    using zb::RemapTerminalSelectionAfterAppend;

    // Empty input: a caret at the bottom follows appended output.
    auto mapped = RemapTerminalSelectionAfterAppend(10, 15, 0, 10, 10, 10);
    CHECK(!mapped.hasSelection);
    CHECK(mapped.cursor == 15);
    CHECK(mapped.anchor == 15);

    // Existing input follows the transcript; historical caret stays put.
    mapped = RemapTerminalSelectionAfterAppend(10, 15, 4, 12, 12, 12);
    CHECK(mapped.cursor == 17);
    mapped = RemapTerminalSelectionAfterAppend(10, 15, 4, 6, 6, 6);
    CHECK(mapped.cursor == 6);

    // A history-only selection ending at the old transcript boundary must not
    // grow to include newly appended output.
    mapped = RemapTerminalSelectionAfterAppend(10, 15, 4, 10, 3, 10);
    CHECK(mapped.hasSelection);
    CHECK(mapped.cursor == 10);
    CHECK(mapped.anchor == 3);

    // A selection that starts at the input boundary follows the input as the
    // transcript grows between the historical text and editable draft.
    mapped = RemapTerminalSelectionAfterAppend(10, 15, 4, 14, 10, 14);
    CHECK(mapped.hasSelection);
    CHECK(mapped.cursor == 19);
    CHECK(mapped.anchor == 15);

    // A selection spanning history into the input keeps its history anchor
    // and moves its input endpoint by the appended length.
    mapped = RemapTerminalSelectionAfterAppend(10, 15, 4, 8, 8, 13);
    CHECK(mapped.cursor == 8);
    CHECK(mapped.anchor == 18);
    CHECK(mapped.hasSelection);
}

void TestConsoleHost() {
    using namespace zb;
    ConsoleMode mode = ConsoleMode::None;
    std::uint32_t attachPid = 0;
    std::wstring error;
    CHECK(ParseConsoleMode(L"create", &mode, &attachPid, &error));
    CHECK(mode == ConsoleMode::Create && attachPid == 0);
    CHECK(ParseConsoleMode(L"attach:1234", &mode, &attachPid, &error));
    CHECK(mode == ConsoleMode::Attach && attachPid == 1234);
    CHECK(ParseConsoleMode(L"create+attach", &mode, &attachPid, &error));
    CHECK(mode == ConsoleMode::CreateAndAttach);
    CHECK(!ParseConsoleMode(L"attach:0", &mode, &attachPid, &error));
    CHECK(ConsoleModeRequestFlag(ConsoleMode::Attach, 77) ==
          L"console=attach:77");

    wchar_t directory[MAX_PATH]{};
    const DWORD directoryLength =
        GetCurrentDirectoryW(MAX_PATH, directory);
    CHECK(directoryLength > 0 && directoryLength < MAX_PATH);
    if (directoryLength == 0 || directoryLength >= MAX_PATH) return;
    wchar_t tempRoot[MAX_PATH]{};
    const DWORD tempLength = GetTempPathW(MAX_PATH, tempRoot);
    CHECK(tempLength > 0 && tempLength < MAX_PATH);
    if (tempLength == 0 || tempLength >= MAX_PATH) return;
    const std::wstring probePrefix =
        std::wstring(tempRoot, tempLength) + L"zbroker_console_probe_" +
        std::to_wstring(GetCurrentProcessId()) + L"_" +
        std::to_wstring(GetTickCount64()) + L"_";

    auto verifyMode = [&](PrivilegeLevel privilege, ConsoleMode testMode,
                          std::uint32_t pid, const wchar_t* label) {
        const std::filesystem::path probePath =
            probePrefix + label + L".txt";
        const std::wstring probeCommand =
            QuoteArgument(GetModulePath()) + L" --console-probe " +
            QuoteArgument(probePath.wstring());
        PROCESS_INFORMATION process{};
        std::wstring launchError;
        const bool launched = LaunchProcessInConsole(
            privilege, probeCommand, directory, testMode, pid,
            &process, &launchError);
        if (!launched) {
            const std::string labelBytes = WideToUtf8(label);
            const std::string errorBytes = WideToUtf8(launchError);
            std::printf("  console %s launch error: %s\n",
                        labelBytes.c_str(), errorBytes.c_str());
        }
        CHECK(launched);
        if (!launched) return;
        const DWORD wait = WaitForSingleObject(process.hProcess, 15000);
        DWORD exitCode = 0xFFFFFFFFu;
        if (wait == WAIT_OBJECT_0) {
            GetExitCodeProcess(process.hProcess, &exitCode);
        }
        if (wait != WAIT_OBJECT_0 || exitCode != 0) {
            std::printf(
                "  console %s wait=%lu exit=%lu pid=%lu\n",
                WideToUtf8(label).c_str(),
                static_cast<unsigned long>(wait),
                static_cast<unsigned long>(exitCode),
                static_cast<unsigned long>(process.dwProcessId));
        }
        CHECK(wait == WAIT_OBJECT_0);
        CHECK(exitCode == 0);
        std::wstring probe;
        std::ifstream probeFile(probePath, std::ios::binary);
        if (probeFile) {
            probeFile.seekg(0, std::ios::end);
            const std::streamoff size = probeFile.tellg();
            probeFile.seekg(0, std::ios::beg);
            if (size > 0 &&
                static_cast<std::size_t>(size) % sizeof(wchar_t) == 0) {
                probe.resize(static_cast<std::size_t>(size) /
                             sizeof(wchar_t));
                probeFile.read(reinterpret_cast<char*>(probe.data()), size);
            }
        }
        CHECK(probe.find(L"stdinConsole=1") != std::wstring::npos);
        CHECK(probe.find(L"stdoutConsole=1") != std::wstring::npos);
        CHECK(probe.find(L"stderrConsole=1") != std::wstring::npos);
        if (testMode == ConsoleMode::Create ||
            testMode == ConsoleMode::CreateAndAttach) {
            CHECK(probe.find(L"window=1") != std::wstring::npos);
        }
        if (testMode == ConsoleMode::CreateAndAttach) {
            CHECK(probe.find(L"title=ZBroker Console") !=
                  std::wstring::npos);
        }
        if (process.hThread) CloseHandle(process.hThread);
        if (process.hProcess) CloseHandle(process.hProcess);
        std::error_code ignored;
        std::filesystem::remove(probePath, ignored);
    };

    verifyMode(PrivilegeLevel::Admin, ConsoleMode::Create, 0, L"admin-create");
    verifyMode(PrivilegeLevel::Admin, ConsoleMode::Attach,
               GetCurrentProcessId(), L"admin-attach");
    verifyMode(PrivilegeLevel::Admin, ConsoleMode::CreateAndAttach, 0,
               L"admin-create-attach");
    wchar_t ciValue[16]{};
    const DWORD ciLength = GetEnvironmentVariableW(
        L"CI", ciValue, static_cast<DWORD>(std::size(ciValue)));
    const bool continuousIntegration =
        ciLength > 0 && ciLength < std::size(ciValue) &&
        _wcsicmp(ciValue, L"true") == 0;
    if (IsElevated() && !continuousIntegration) {
        verifyMode(PrivilegeLevel::Standard, ConsoleMode::CreateAndAttach, 0,
                   L"standard-create-attach");
        verifyMode(PrivilegeLevel::Guest, ConsoleMode::CreateAndAttach, 0,
                   L"guest-create-attach");
    }
}

void TestApplicationResolution() {
    using namespace zb;
    std::wstring application;
    std::wstring error;
    CHECK(ResolveCommandApplication(L"cmd.exe /d /c echo hi", L"",
                                    &application, &error));
    CHECK(_wcsicmp(FileNameOf(application).c_str(), L"cmd.exe") == 0);

    wchar_t tempRoot[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tempRoot);
    const std::filesystem::path directory =
        std::filesystem::path(tempRoot) /
        (L"zbroker_app_" + std::to_wstring(GetCurrentProcessId()) + L"_" +
         std::to_wstring(GetTickCount64()));
    const std::filesystem::path spaced = directory / L"Program Files";
    std::error_code ec;
    std::filesystem::create_directories(spaced, ec);
    CHECK(!ec);
    const std::filesystem::path applicationPath = spaced / L"demo.exe";
    {
        std::ofstream marker(applicationPath, std::ios::binary);
        marker << "MZ";
    }
    CHECK(ResolveCommandApplication(
        L"\"" + applicationPath.wstring() + L"\" /arg", directory.wstring(),
        &application, &error));
    CHECK(_wcsicmp(application.c_str(), applicationPath.wstring().c_str()) ==
          0);
    CHECK(ResolveCommandApplication(
        applicationPath.wstring() + L" /arg", directory.wstring(),
        &application, &error));
    CHECK(_wcsicmp(application.c_str(), applicationPath.wstring().c_str()) ==
          0);
    CHECK(!ResolveCommandApplication(
        L"\"" + spaced.wstring() + L"\\missing.exe\" /arg",
        directory.wstring(), &application, &error));

    const std::filesystem::path shorter = directory / L"Program.exe";
    {
        std::ofstream marker(shorter, std::ios::binary);
        marker << "MZ";
    }
    CHECK(!ResolveCommandApplication(
        applicationPath.wstring() + L" /arg", directory.wstring(),
        &application, &error));
    CHECK(error.find(L"歧义") != std::wstring::npos);
    std::filesystem::remove_all(directory, ec);
}

void TestSystemFeatures() {
    using namespace zb;

    const SystemSnapshot snapshot = CaptureSystemSnapshot();
    CHECK(snapshot.majorVersion >= 10);
    CHECK(snapshot.buildNumber != 0);
    CHECK(!snapshot.architecture.empty());
    CHECK(!snapshot.integrityLevel.empty());
    CHECK(!snapshot.windowsDirectory.empty());
    CHECK(snapshot.logicalProcessors > 0);
    CHECK(snapshot.pageSizeBytes > 0);
    CHECK(snapshot.ansiCodePage != 0);
    const std::wstring environmentJson = SystemSnapshotJson();
    json::Value environmentParsed;
    std::wstring parseError;
    CHECK(json::Parse(environmentJson, &environmentParsed, &parseError));
    CHECK(environmentParsed.Find(L"os") &&
          environmentParsed.Find(L"hardware") &&
          environmentParsed.Find(L"tools"));

    CHECK(ListSystemOperations().size() >= 6);
    CHECK(FindSystemOperation(L"process.list") != nullptr);
    CHECK(FindSystemOperation(L"filesystem.create_directory") != nullptr);
    CHECK(FindSystemOperation(L"unknown.operation") == nullptr);

    std::wstring resultJson;
    std::wstring operationCode;
    std::wstring operationError;
    CHECK(ExecuteLocalSystemOperation(L"environment.get", L"{}",
                                      &resultJson, &operationCode,
                                      &operationError));
    json::Value operationResult;
    CHECK(json::Parse(resultJson, &operationResult, &parseError));
    CHECK(operationResult.Find(L"os") != nullptr);

    CHECK(ExecuteLocalSystemOperation(
        L"process.list", L"{\"limit\":3}", &resultJson, &operationCode,
        &operationError));
    CHECK(json::Parse(resultJson, &operationResult, &parseError));
    const json::Value* returned = operationResult.Find(L"returned");
    std::uint64_t returnedCount = 0;
    CHECK(returned && json::TryUnsignedInteger(*returned, &returnedCount));
    CHECK(returnedCount >= 1 && returnedCount <= 3);

    const std::wstring selfPid =
        std::to_wstring(GetCurrentProcessId());
    CHECK(ExecuteLocalSystemOperation(
        L"process.get", L"{\"pid\":" + selfPid + L"}", &resultJson,
        &operationCode, &operationError));
    CHECK(json::Parse(resultJson, &operationResult, &parseError));
    const json::Value* alive = operationResult.Find(L"alive");
    CHECK(alive && alive->IsBool() && alive->boolean);

    CHECK(!ExecuteLocalSystemOperation(
        L"process.get", L"{\"pid\":0}", &resultJson, &operationCode,
        &operationError));
    CHECK(operationCode == L"INVALID_OPERATION_PARAMETERS");
    CHECK(!ExecuteLocalSystemOperation(
        L"environment.get", L"{\"extra\":1}", &resultJson,
        &operationCode, &operationError));
    CHECK(operationCode == L"INVALID_OPERATION_PARAMETERS");

    wchar_t tempRoot[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tempRoot);
    const std::filesystem::path testDirectory =
        std::filesystem::path(tempRoot) /
        (L"zbroker_op_" + std::to_wstring(GetCurrentProcessId()) + L"_" +
         std::to_wstring(GetTickCount64()));
    const std::filesystem::path childDirectory = testDirectory / L"child";
    std::wstring escapedPath = childDirectory.wstring();
    for (std::size_t index = 0; index < escapedPath.size(); ++index) {
        if (escapedPath[index] == L'\\') {
            escapedPath.insert(index, L"\\");
            ++index;
        }
    }
    CHECK(ExecuteLocalSystemOperation(
        L"filesystem.create_directory",
        L"{\"path\":\"" + escapedPath + L"\",\"recursive\":true}",
        &resultJson, &operationCode, &operationError));
    CHECK(std::filesystem::is_directory(childDirectory));
    std::wstring statParameters = L"{\"path\":\"" + escapedPath + L"\"}";
    CHECK(ExecuteLocalSystemOperation(
        L"filesystem.stat", statParameters, &resultJson, &operationCode,
        &operationError));
    CHECK(json::Parse(resultJson, &operationResult, &parseError));
    const json::Value* type = operationResult.Find(L"type");
    CHECK(type && type->IsString() && type->scalar == L"directory");
    std::error_code cleanupError;
    std::filesystem::remove_all(testDirectory, cleanupError);

    CHECK(ExecuteLocalSystemOperation(
        L"service.query", L"{\"name\":\"Dnscache\"}", &resultJson,
        &operationCode, &operationError) ||
          operationCode == L"SERVICE_OPEN_FAILED");

    SecurityPolicy policy;
    json::Value capabilities =
        BuildCapabilitiesCatalog(policy, false, true);
    auto findCapability = [&capabilities](
                              const wchar_t* id) -> const json::Value* {
        const json::Value* list = capabilities.Find(L"capabilities");
        if (!list || !list->IsArray()) return nullptr;
        for (const auto& item : list->array) {
            const json::Value* name = item.Find(L"id");
            if (name && name->scalar == id) return &item;
        }
        return nullptr;
    };
    const json::Value* statusCapability =
        findCapability(L"service.status");
    const json::Value* runCapability = findCapability(L"tasks.run");
    CHECK(statusCapability && statusCapability->Find(L"enabledNow") &&
          statusCapability->Find(L"enabledNow")->boolean);
    CHECK(runCapability && runCapability->Find(L"enabledNow") &&
          runCapability->Find(L"enabledNow")->boolean);

    capabilities = BuildCapabilitiesCatalog(policy, true, true);
    statusCapability = findCapability(L"service.status");
    runCapability = findCapability(L"tasks.run");
    const json::Value* terminateCapability =
        findCapability(L"tasks.terminate");
    const json::Value* createDirectoryCapability =
        findCapability(L"filesystem.create_directory");
    const json::Value* statCapability =
        findCapability(L"filesystem.stat");
    CHECK(statusCapability && statusCapability->Find(L"enabledNow") &&
          statusCapability->Find(L"enabledNow")->boolean);
    CHECK(runCapability && runCapability->Find(L"enabledNow") &&
          !runCapability->Find(L"enabledNow")->boolean);
    CHECK(terminateCapability &&
          terminateCapability->Find(L"enabledNow") &&
          terminateCapability->Find(L"enabledNow")->boolean);
    CHECK(createDirectoryCapability &&
          createDirectoryCapability->Find(L"enabledNow") &&
          !createDirectoryCapability->Find(L"enabledNow")->boolean);
    CHECK(statCapability && statCapability->Find(L"enabledNow") &&
          statCapability->Find(L"enabledNow")->boolean);

    capabilities = BuildCapabilitiesCatalog(policy, true, false);
    statusCapability = findCapability(L"service.status");
    CHECK(statusCapability && statusCapability->Find(L"enabledNow") &&
          !statusCapability->Find(L"enabledNow")->boolean);
}

void TestActivityModel() {
    using namespace zb;

    auto makeTask = [](std::uint64_t id, DWORD pid, const wchar_t* command,
                       const wchar_t* startedAt) {
        TaskSnapshot task;
        task.info.id = id;
        task.info.pid = pid;
        task.info.privilege = L"admin";
        task.info.command = command;
        task.info.workingDirectory = L"C:\\work";
        task.info.callerImage = L"C:\\Tools\\agent.exe";
        task.info.startedAt = startedAt;
        return task;
    };
    TaskSnapshot running =
        makeTask(11, 1100, L"ping.exe example.com",
                 L"2026-12-26 10:00:00.000");
    running.info.uiOrigin = true;
    TaskSnapshot suspended =
        makeTask(12, 1200, L"notepad.exe", L"2026-12-26 10:01:00.000");
    suspended.suspended = true;
    suspended.info.suspended = true;
    TaskSnapshot succeeded =
        makeTask(13, 1300, L"cmd.exe /c exit 0",
                 L"2026-12-26 10:02:00.000");
    succeeded.completed = true;
    succeeded.success = true;
    succeeded.exitCode = 0;
    succeeded.finishedAt = L"2026-12-26 10:02:01.000";
    succeeded.code = L"OK";
    succeeded.message = L"执行成功";
    TaskSnapshot failed =
        makeTask(14, 1400, L"cmd.exe /c exit 5",
                 L"2026-12-26 10:03:00.000");
    failed.completed = true;
    failed.success = false;
    failed.exitCode = 5;
    failed.finishedAt = L"2026-12-26 10:03:01.000";
    failed.code = L"PROCESS_EXIT_NONZERO";
    failed.message = L"进程退出码 5";

    auto makeAudit = [](std::uint64_t sequence, std::uint64_t taskId,
                        const wchar_t* command, const wchar_t* target,
                        AuditOutcome outcome, const wchar_t* result,
                        const wchar_t* time) {
        AuditEvent event;
        event.sequence = sequence;
        event.taskId = taskId;
        event.time = time;
        event.clientPid = 9000;
        event.clientImage = L"C:\\Program Files\\ZBroker\\ZBroker.exe";
        event.callerImage = L"C:\\Tools\\agent.exe";
        event.command = command;
        event.privilege = L"admin";
        event.target = target;
        event.outcome = outcome;
        event.result = result;
        return event;
    };
    const std::vector<AuditEvent> audits = {
        makeAudit(10, 11, L"RunProcess", L"ping.exe example.com",
                  AuditOutcome::Info, L"交互任务已启动",
                  L"2026-12-26 10:02:00.000"),
        makeAudit(9, 11, L"RunInteractive", L"ping.exe example.com",
                  AuditOutcome::Success, L"任务 #11 退出码 0",
                  L"2026-12-26 10:04:00.000"),
        makeAudit(8, 0, L"Status", L"", AuditOutcome::Success, L"成功",
                  L"2026-12-26 10:04:01.000"),
        makeAudit(7, 0, L"RunProcess", L"notepad.exe",
                  AuditOutcome::Denied, L"用户拒绝 RunProcess｜原因：测试",
                  L"2026-12-26 10:04:02.000"),
        makeAudit(6, 0, L"RunProcess", L"bad.exe",
                  AuditOutcome::Failure, L"创建进程失败",
                  L"2026-12-26 10:04:03.000"),
        makeAudit(5, 777, L"RunInteractive", L"expired-task.exe",
                  AuditOutcome::Denied, L"策略拒绝",
                  L"2026-12-26 10:04:04.000"),
        makeAudit(4, 777, L"TaskTerminate", L"#777",
                  AuditOutcome::Failure, L"任务快照已过期",
                  L"2026-12-26 10:04:05.000"),
    };

    const std::vector<TaskActivityRow> rows = MergeTaskActivityRows(
        {running, suspended, succeeded, failed}, audits);
    CHECK(rows.size() == 8);
    auto findTask = [&rows](std::uint64_t id) -> const TaskActivityRow* {
        for (const auto& row : rows) {
            if (row.hasTask && row.task.info.id == id) return &row;
        }
        return nullptr;
    };
    auto findRequest = [&rows](std::uint64_t sequence) -> const TaskActivityRow* {
        for (const auto& row : rows) {
            const AuditEvent* primary = ActivityPrimaryAudit(row);
            if (!row.hasTask && primary &&
                primary->sequence == sequence) {
                return &row;
            }
        }
        return nullptr;
    };
    const TaskActivityRow* task11 = findTask(11);
    CHECK(task11 != nullptr);
    CHECK(task11 && task11->audits.size() == 2);
    CHECK(task11 && ActivityPrimaryAudit(*task11) &&
          ActivityPrimaryAudit(*task11)->sequence == 10);
    CHECK(task11 && ActivityCellText(*task11, 1) == L"任务 #11");
    CHECK(task11 && ActivityCellText(*task11, 2) == L"运行中");
    CHECK(task11 && ActivityMatchesFilter(*task11, 1, L""));
    CHECK(task11 && ActivityMatchesFilter(*task11, 2, L"ping admin"));
    CHECK(task11 && !ActivityMatchesFilter(*task11, 3, L""));
    if (task11) {
        for (int column = 0; column < 8; ++column) {
            CHECK(!ActivityCellTooltipText(*task11, column).empty());
        }
    }
    CHECK(task11 &&
          ActivityDetailText(*task11).find(L"关联审计记录：2 条") !=
              std::wstring::npos);
    CHECK(task11 &&
          ActivityDetailText(*task11).find(L"关联记录 #9") !=
              std::wstring::npos);
    CHECK(findTask(999) == nullptr);
    CHECK(findTask(777) == nullptr);

    const TaskActivityRow* task12 = findTask(12);
    CHECK(task12 && ActivityMatchesFilter(*task12, 3, L""));
    CHECK(task12 && !ActivityMatchesFilter(*task12, 2, L""));
    const TaskActivityRow* task13 = findTask(13);
    CHECK(task13 && ActivityMatchesFilter(*task13, 4, L""));
    const TaskActivityRow* task14 = findTask(14);
    CHECK(task14 && ActivityMatchesFilter(*task14, 5, L""));

    const TaskActivityRow* ping = findRequest(8);
    CHECK(ping && ActivityMatchesFilter(*ping, 7, L""));
    CHECK(ping && ActivityMatchesFilter(*ping, 4, L""));
    const TaskActivityRow* denied = findRequest(7);
    CHECK(denied && ActivityMatchesFilter(*denied, 6, L"notepad 测试"));
    CHECK(denied && ActivityCellText(*denied, 1) == L"请求 #7");
    if (denied) {
        for (int column = 0; column < 8; ++column) {
            CHECK(!ActivityCellTooltipText(*denied, column).empty());
        }
    }
    const TaskActivityRow* failure = findRequest(6);
    CHECK(failure && ActivityMatchesFilter(*failure, 5, L""));

    const TaskActivityRow* orphan = findRequest(5);
    CHECK(orphan && orphan->audits.size() == 2);
    CHECK(orphan && ActivityPrimaryAudit(*orphan) &&
          ActivityPrimaryAudit(*orphan)->taskId == 777);
    CHECK(orphan && ActivityMatchesFilter(*orphan, 6, L"777 拒绝"));
    CHECK(ActivityTableCopyText(rows).find(
              L"时间\t对象\t状态\t权限\t命令 / 目标") !=
          std::wstring::npos);
    CHECK(ActivityTableCopyText(rows).find(L"任务 #11") !=
          std::wstring::npos);
}

void TestAuditLog() {
    using namespace zb;
    wchar_t tempRoot[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tempRoot);
    const std::filesystem::path directory =
        std::filesystem::path(tempRoot) /
        (L"zbroker_unit_" + std::to_wstring(GetCurrentProcessId()) + L"_" +
         std::to_wstring(GetTickCount64()));
    const std::filesystem::path logPath = directory / L"audit.log";
    {
        AuditLog audit(logPath.wstring());
        std::wstring error;
        CHECK(audit.Initialize(&error));
        CHECK(audit.TotalCount() == 0);

        std::atomic<int> workersDone{0};
        std::vector<std::thread> workers;
        for (int thread = 0; thread < 8; ++thread) {
            workers.emplace_back([&, thread]() {
                for (int index = 0; index < 40; ++index) {
                    audit.Record(
                        static_cast<DWORD>(1000 + thread),
                        L"C:\\Program Files\\ZBroker\\ZBroker.exe",
                        L"RunProcess",
                        L"cmd.exe /c echo \"line\"\nnext",
                        index % 3 == 0 ? AuditOutcome::Failure
                                       : AuditOutcome::Success,
                        L"结果\t含控制字符");
                }
                ++workersDone;
            });
        }
        for (auto& worker : workers) worker.join();
        CHECK(workersDone == 8);
        audit.Record(7777, L"C:\\Tools\\caller.exe", L"RunInteractive",
                     L"linked-task.exe", AuditOutcome::Success, L"完成",
                     L"standard", L"C:\\Tools\\agent.exe", 4242);
        CHECK(audit.TotalCount() == 321);
        CHECK(audit.Snapshot().size() == 250);
        const auto snapshot = audit.Snapshot();
        CHECK(snapshot.front().sequence > snapshot.back().sequence);
        CHECK(snapshot.front().taskId == 4242);
        CHECK(snapshot.front().clientImage ==
              L"C:\\Tools\\caller.exe");
        CHECK(audit.LastFileError().empty());

        std::ifstream stream(logPath, std::ios::binary);
        std::string line;
        std::size_t lines = 0;
        bool sawEscaped = false;
        bool sawTaskId = false;
        while (std::getline(stream, line)) {
            ++lines;
            if (line.find("\"command\":\"RunProcess\"") != std::string::npos &&
                line.find("\\nnext") != std::string::npos &&
                line.find("\\t") != std::string::npos) {
                sawEscaped = true;
            }
            if (line.find("\"taskId\":4242") != std::string::npos) {
                sawTaskId = true;
            }
        }
        CHECK(lines == 321);
        CHECK(sawEscaped);
        CHECK(sawTaskId);
    }
    std::error_code ignored;
    std::filesystem::remove_all(directory, ignored);
}

bool RawReplyWithToken(const std::wstring& token, zb::Reply* reply,
                       std::wstring* error) {
    using namespace zb;
    HANDLE pipe = CreateFileW(kPipeName, GENERIC_READ | GENERIC_WRITE, 0,
                              nullptr, OPEN_EXISTING, 0, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) return false;
    DWORD mode = PIPE_READMODE_MESSAGE;
    if (!SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr)) {
        CloseHandle(pipe);
        return false;
    }
    Message request;
    request.command = Command::Status;
    request.arguments = {token};
    std::vector<std::uint8_t> frame;
    if (!EncodeMessage(request, &frame, error)) {
        CloseHandle(pipe);
        return false;
    }
    DWORD written = 0;
    if (!WriteFile(pipe, frame.data(), static_cast<DWORD>(frame.size()),
                   &written, nullptr)) {
        CloseHandle(pipe);
        return false;
    }
    std::vector<std::uint8_t> response(kMaxFrameBytes);
    DWORD received = 0;
    const bool read =
        ReadFile(pipe, response.data(), static_cast<DWORD>(response.size()),
                 &received, nullptr) != FALSE;
    CloseHandle(pipe);
    return read && DecodeReply(response.data(), received, reply, nullptr, error);
}

bool RawRunWithToken(const std::wstring& token,
                     const std::wstring& privilege,
                     const std::wstring& command,
                     const std::wstring& workingDirectory, zb::Reply* reply,
                     std::wstring* error) {
    using namespace zb;
    HANDLE pipe = CreateFileW(kPipeName, GENERIC_READ | GENERIC_WRITE, 0,
                              nullptr, OPEN_EXISTING, 0, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) {
        if (error) *error = FormatWin32Error(GetLastError());
        return false;
    }
    DWORD mode = PIPE_READMODE_MESSAGE;
    if (!SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr)) {
        if (error) *error = FormatWin32Error(GetLastError());
        CloseHandle(pipe);
        return false;
    }
    Message request;
    request.command = Command::RunProcess;
    request.arguments = {token, privilege, L"", command, workingDirectory};
    std::vector<std::uint8_t> frame;
    if (!EncodeMessage(request, &frame, error)) {
        CloseHandle(pipe);
        return false;
    }
    DWORD written = 0;
    if (!WriteFile(pipe, frame.data(), static_cast<DWORD>(frame.size()),
                   &written, nullptr)) {
        if (error) *error = FormatWin32Error(GetLastError());
        CloseHandle(pipe);
        return false;
    }
    std::vector<std::uint8_t> response(kMaxFrameBytes);
    DWORD received = 0;
    const bool read =
        ReadFile(pipe, response.data(), static_cast<DWORD>(response.size()),
                 &received, nullptr) != FALSE;
    const DWORD readError = read ? ERROR_SUCCESS : GetLastError();
    CloseHandle(pipe);
    if (!read) {
        if (error) *error = FormatWin32Error(readError);
        return false;
    }
    return DecodeReply(response.data(), received, reply, nullptr, error);
}

void TestServiceIntegration() {
    using namespace zb;
    wchar_t tempRoot[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tempRoot);
    const std::filesystem::path directory =
        std::filesystem::path(tempRoot) /
        (L"zbroker_service_" + std::to_wstring(GetCurrentProcessId()) + L"_" +
         std::to_wstring(GetTickCount64()));
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    CHECK(!ec);
    const std::filesystem::path auditPath = directory / L"audit.log";
    RegDeleteTreeW(HKEY_CURRENT_USER, kRegistryKey);

    {
        BrokerService service(auditPath.wstring());
        std::wstring error;
        CHECK(service.Start(&error));
        if (!error.empty()) {
            std::printf("  service start error: %ls\n", error.c_str());
        }

        Reply reply;
        CHECK(StatusViaBroker(&reply, &error));
        CHECK(reply.ok);
        CHECK(reply.code == L"OK");
        CHECK(reply.pid && *reply.pid == GetCurrentProcessId());
        json::Value statusData;
        CHECK(json::Parse(reply.taskData, &statusData, &error));
        const json::Value* serviceData = statusData.Find(L"service");
        const json::Value* environmentData =
            statusData.Find(L"environment");
        CHECK(serviceData && serviceData->Find(L"paused") &&
              !serviceData->Find(L"paused")->boolean);
        CHECK(serviceData && serviceData->Find(L"workers") &&
              serviceData->Find(L"version") &&
              serviceData->Find(L"version")->scalar ==
                  kBrokerVersion);
        CHECK(environmentData && environmentData->Find(L"os") &&
              environmentData->Find(L"hardware"));
        CHECK(statusData.Find(L"tasks") && statusData.Find(L"audit") &&
              statusData.Find(L"policy") &&
              statusData.Find(L"capabilities"));

        Reply capabilitiesReply;
        std::wstring capabilitiesError;
        CHECK(ListCapabilitiesViaBroker(&capabilitiesReply,
                                        &capabilitiesError));
        CHECK(capabilitiesReply.ok);
        json::Value capabilitiesData;
        CHECK(json::Parse(capabilitiesReply.taskData, &capabilitiesData,
                          &error));
        CHECK(capabilitiesData.Find(L"capabilities") &&
              capabilitiesData.Find(L"capabilities")->array.size() >= 15);

        Reply environmentReply;
        std::wstring environmentError;
        CHECK(GetEnvironmentViaBroker(&environmentReply,
                                      &environmentError));
        CHECK(environmentReply.ok);
        json::Value environmentOnly;
        CHECK(json::Parse(environmentReply.taskData, &environmentOnly,
                          &error));
        CHECK(environmentOnly.Find(L"os") &&
              environmentOnly.Find(L"process"));

        Reply operationReply;
        std::wstring operationTransportError;
        CHECK(RunSystemOperationViaBroker(
            L"process.get", PrivilegeLevel::Admin,
            L"{\"pid\":" + std::to_wstring(GetCurrentProcessId()) + L"}",
            &operationReply, &operationTransportError));
        CHECK(operationReply.ok);
        CHECK(operationReply.code == L"OK");
        CHECK(operationReply.privilege == L"admin");
        json::Value operationData;
        CHECK(json::Parse(operationReply.taskData, &operationData, &error));
        CHECK(operationData.Find(L"alive") &&
              operationData.Find(L"alive")->boolean);
        {
            const json::Value noArguments = json::Value::MakeObject();
            const McpToolOutcome capabilityOutcome =
                HandleBrokerMcpTool(L"zbroker_capabilities", noArguments);
            CHECK(!capabilityOutcome.isError);
            const json::Value* structuredData =
                capabilityOutcome.structured.Find(L"data");
            CHECK(structuredData &&
                  structuredData->Find(L"capabilities"));

            json::Value operationArguments = json::Value::MakeObject();
            operationArguments.Set(
                L"operation", json::Value::MakeString(L"process.get"));
            operationArguments.Set(
                L"privilege", json::Value::MakeString(L"admin"));
            json::Value parameters = json::Value::MakeObject();
            parameters.Set(
                L"pid", json::Value::MakeNumber(
                            std::to_wstring(GetCurrentProcessId())));
            operationArguments.Set(L"parameters", std::move(parameters));
            const McpToolOutcome operationOutcome = HandleBrokerMcpTool(
                L"zbroker_system_operation", operationArguments);
            CHECK(!operationOutcome.isError);
            const json::Value* mcpOperationData =
                operationOutcome.structured.Find(L"data");
            CHECK(mcpOperationData &&
                  mcpOperationData->Find(L"alive"));
        }

        Reply rejected;
        CHECK(RawReplyWithToken(
            L"0000000000000000000000000000000000000000000000000000000000000000",
            &rejected, &error));
        CHECK(!rejected.ok);
        CHECK(rejected.code == L"AUTH_FAILED");

        reply = {};
        CHECK(RunProcessViaBroker(L"cmd.exe /d /c exit 0", &reply, &error));
        CHECK(reply.ok);
        CHECK(reply.code == L"OK");
        CHECK(reply.privilege == L"admin");
        CHECK(reply.pid && *reply.pid != 0);
        CHECK(reply.exitCode && *reply.exitCode == 0);
        if (reply.taskId) {
            Reply statusReply;
            std::wstring statusError;
            CHECK(GetTaskStatusViaBroker(*reply.taskId, &statusReply,
                                         &statusError));
            CHECK(statusReply.ok);
            CHECK(statusReply.taskId &&
                  *statusReply.taskId == *reply.taskId);
            CHECK(statusReply.exitCode && *statusReply.exitCode == 0);
            Reply waitedReply;
            std::wstring waitedError;
            CHECK(WaitTaskViaBroker(*reply.taskId, 2000, &waitedReply,
                                    &waitedError));
            CHECK(waitedReply.ok && waitedReply.code == L"OK");
            Reply listReply;
            std::wstring listError;
            CHECK(ListTasksViaBroker(&listReply, &listError));
            CHECK(listReply.ok);
            CHECK(listReply.taskData.find(
                      L"\"id\":" + std::to_wstring(*reply.taskId)) !=
                  std::wstring::npos);
        }

        reply = {};
        CHECK(RunProcessViaBroker(L"cmd.exe /d /c exit 7", &reply, &error));
        CHECK(!reply.ok);
        CHECK(reply.code == L"PROCESS_EXIT_NONZERO");
        CHECK(reply.exitCode && *reply.exitCode == 7);

        const std::filesystem::path outputPath = directory / L"run-output.txt";
        const std::wstring outputCommand =
            L"cmd.exe /d /c echo broker-ok>\"" + outputPath.wstring() + L"\"";
        reply = {};
        CHECK(RunProcessViaBroker(outputCommand, &reply, &error));
        CHECK(reply.ok);
        std::ifstream output(outputPath, std::ios::binary);
        std::string outputText;
        std::getline(output, outputText);
        CHECK(outputText.find("broker-ok") != std::string::npos);

        reply = {};
        RunOptions captureOptions;
        captureOptions.capture = true;
        CHECK(RunProcessViaBroker(
            L"echo capture-out& echo capture-err 1>&2", PrivilegeLevel::Admin,
            captureOptions, &reply, &error));
        CHECK(reply.ok);
        CHECK(reply.captureRequested);
        if (reply.stdoutText.find(L"capture-out") == std::wstring::npos ||
            reply.stderrText.find(L"capture-err") == std::wstring::npos) {
            std::printf("  captured stdout=[%ls] stderr=[%ls]\n",
                        reply.stdoutText.c_str(), reply.stderrText.c_str());
        }
        CHECK(reply.stdoutText.find(L"capture-out") != std::wstring::npos);
        CHECK(reply.stderrText.find(L"capture-err") != std::wstring::npos);

        std::mutex interactiveMutex;
        std::vector<std::uint8_t> interactiveOutput;
        BrokerInteractiveSession interactive;
        RunOptions interactiveOptions;
        interactiveOptions.interactive = true;
        interactiveOptions.encoding = TextEncoding::Utf8;
        CHECK(interactive.Start(
            L"findstr.exe \"^\"", PrivilegeLevel::Admin, interactiveOptions,
            [&](bool stderrStream, const std::vector<std::uint8_t>& bytes) {
                if (stderrStream) return;
                std::lock_guard<std::mutex> lock(interactiveMutex);
                interactiveOutput.insert(interactiveOutput.end(), bytes.begin(),
                                         bytes.end());
            }));
        const std::string secretInput = "interactive-secret-value\r\n";
        CHECK(interactive.SendInput(std::vector<std::uint8_t>(
            secretInput.begin(), secretInput.end())));
        interactive.CloseInput();
        CHECK(interactive.Wait(5000));
        std::wstring interactiveError;
        const Reply interactiveReply = interactive.Result(&interactiveError);
        CHECK(interactiveError.empty());
        CHECK(interactiveReply.ok);
        CHECK(interactive.TaskId() != 0);
        CHECK(interactive.ProcessId() != 0);
        const std::string interactiveText(interactiveOutput.begin(),
                                          interactiveOutput.end());
        CHECK(interactiveText.find("interactive-secret-value") !=
              std::string::npos);
        {
            std::mutex childMutex;
            std::vector<std::uint8_t> childOutputBytes;
            BrokerInteractiveSession childSession;
            const std::wstring childCommand =
                L"cmd.exe /d /c \"\"" + GetModulePath() +
                L"\" --stdio-child\"";
            CHECK(childSession.Start(
                childCommand, PrivilegeLevel::Admin, interactiveOptions,
                [&](bool stderrStream,
                    const std::vector<std::uint8_t>& bytes) {
                    if (stderrStream) return;
                    std::lock_guard<std::mutex> lock(childMutex);
                    childOutputBytes.insert(childOutputBytes.end(),
                                            bytes.begin(), bytes.end());
                }));
            for (int attempt = 0;
                 attempt < 100 && childSession.TaskId() == 0; ++attempt) {
                Sleep(10);
            }
            const std::string childInput = "child-input\r\n";
            CHECK(childSession.SendInput(std::vector<std::uint8_t>(
                childInput.begin(), childInput.end())));
            childSession.CloseInput();
            CHECK(childSession.Wait(5000));
            std::wstring childError;
            const Reply childReply =
                childSession.Result(&childError);
            CHECK(childError.empty());
            CHECK(childReply.ok);
            CHECK(childReply.taskId && *childReply.taskId != 0);
            const std::uint64_t childTaskId = *childReply.taskId;
            std::string childText;
            {
                std::lock_guard<std::mutex> lock(childMutex);
                childText.assign(childOutputBytes.begin(),
                                 childOutputBytes.end());
            }
            CHECK(childText.find("child-start") != std::string::npos);
            CHECK(childText.find("child-got:child-input") !=
                  std::string::npos);
            CHECK(childText.find("child-end") != std::string::npos);
            bool sawChildExitAudit = false;
            for (const auto& event : service.Audit().Snapshot()) {
                if (event.command == L"RunInteractive" &&
                    event.target.find(L"--stdio-child") !=
                        std::wstring::npos &&
                    event.outcome == AuditOutcome::Success &&
                    event.taskId == childTaskId) {
                    sawChildExitAudit = true;
                    break;
                }
            }
            CHECK(sawChildExitAudit);
        }
        {
            BrokerInteractiveSession redirectDenied;
            CHECK(redirectDenied.Start(
                L"findstr.exe \"^\"", PrivilegeLevel::Admin,
                interactiveOptions,
                [](bool, const std::vector<std::uint8_t>&) {}));
            for (int attempt = 0;
                 attempt < 100 && redirectDenied.TaskId() == 0; ++attempt) {
                Sleep(10);
            }
            CHECK(redirectDenied.TaskId() != 0);
            std::wstring redirectError;
            CHECK(redirectDenied.RedirectToConsole(TextEncoding::Utf8,
                                                   &redirectError));
            bool gotRedirectResult = false;
            bool redirectOk = true;
            std::wstring redirectDetail;
            for (int attempt = 0; attempt < 200; ++attempt) {
                if (redirectDenied.TakeRedirectResult(&redirectOk,
                                                      &redirectDetail)) {
                    gotRedirectResult = true;
                    break;
                }
                Sleep(10);
            }
            CHECK(gotRedirectResult);
            CHECK(!redirectOk);
            CHECK(redirectDetail.find(L"AllowConsole") !=
                  std::wstring::npos);
            const std::string afterDenied = "after-redirect-denied\r\n";
            CHECK(redirectDenied.SendInput(std::vector<std::uint8_t>(
                afterDenied.begin(), afterDenied.end())));
            redirectDenied.CloseInput();
            CHECK(redirectDenied.Wait(5000));
            std::wstring afterError;
            CHECK(redirectDenied.Result(&afterError).ok);
            CHECK(afterError.empty());
        }
        const ULONGLONG cancelStarted = GetTickCount64();
        {
            BrokerInteractiveSession cancelled;
            RunOptions cancelOptions;
            cancelOptions.interactive = true;
            CHECK(cancelled.Start(
                L"cmd.exe /d /c ping -n 30 127.0.0.1 >nul",
                PrivilegeLevel::Admin, cancelOptions,
                [](bool, const std::vector<std::uint8_t>&) {}));
            Sleep(100);
        }
        CHECK(GetTickCount64() - cancelStarted < 4000);
        {
            std::ifstream auditFile(auditPath, std::ios::binary);
            const std::string auditText(
                (std::istreambuf_iterator<char>(auditFile)),
                std::istreambuf_iterator<char>());
            CHECK(auditText.find("interactive-secret-value") ==
                  std::string::npos);
        }

        {
            const std::wstring token = LoadToken();
            CHECK(!token.empty());
            std::atomic<bool> confirmationSeen{false};
            service.SetConfirmationHandler(
                [&](const ConfirmationRequest& request) {
                    if (request.message.find(L"cmd.exe /d /c exit 0") !=
                        std::wstring::npos) {
                        confirmationSeen.store(true);
                    }
                    ConfirmationDecision decision;
                    decision.confirmed = false;
                    decision.reason = L"测试拒绝原因";
                    return decision;
                });
            const std::filesystem::path replyPath =
                directory / L"denial-reply.bin";
            const std::wstring childLine =
                QuoteArgument(GetModulePath()) + L" --raw-run " +
                QuoteArgument(token) + L" " +
                QuoteArgument(PrivilegeWireName(
                    PrivilegeLevel::TrustedInstaller)) +
                L" " + QuoteArgument(directory.wstring()) + L" " +
                QuoteArgument(L"cmd.exe /d /c exit 0") + L" " +
                QuoteArgument(replyPath.wstring());
            std::vector<wchar_t> mutableChild(childLine.begin(),
                                               childLine.end());
            mutableChild.push_back(L'\0');
            STARTUPINFOW rawStartup{sizeof(rawStartup)};
            PROCESS_INFORMATION rawChild{};
            const BOOL rawCreated = CreateProcessW(
                nullptr, mutableChild.data(), nullptr, nullptr, FALSE,
                CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, nullptr,
                directory.c_str(), &rawStartup, &rawChild);
            CHECK(rawCreated != FALSE);
            if (rawCreated) {
                const DWORD rawWait =
                    WaitForSingleObject(rawChild.hProcess, 10000);
                DWORD rawExit = 0xFFFFFFFFu;
                if (rawWait == WAIT_OBJECT_0) {
                    GetExitCodeProcess(rawChild.hProcess, &rawExit);
                }
                CHECK(rawWait == WAIT_OBJECT_0);
                CHECK(rawExit == 0);
                CloseHandle(rawChild.hThread);
                CloseHandle(rawChild.hProcess);
            }
            CHECK(confirmationSeen.load());
            std::wstring replyText;
            std::ifstream replyFile(replyPath, std::ios::binary);
            if (replyFile) {
                replyFile.seekg(0, std::ios::end);
                const std::streamoff size = replyFile.tellg();
                replyFile.seekg(0, std::ios::beg);
                if (size > 0 &&
                    static_cast<std::size_t>(size) % sizeof(wchar_t) == 0) {
                    replyText.resize(
                        static_cast<std::size_t>(size) / sizeof(wchar_t));
                    replyFile.read(reinterpret_cast<char*>(replyText.data()),
                                   size);
                }
            }
            CHECK(replyText.find(L"USER_DENIED") != std::wstring::npos);
            CHECK(replyText.find(L"测试拒绝原因") != std::wstring::npos);

            bool sawDeniedAuditWithReason = false;
            for (const auto& event : service.Audit().Snapshot()) {
                if (event.command == L"RunProcess" &&
                    event.outcome == AuditOutcome::Denied &&
                    event.result.find(L"测试拒绝原因") !=
                        std::wstring::npos) {
                    sawDeniedAuditWithReason = true;
                    break;
                }
            }
            CHECK(sawDeniedAuditWithReason);
            service.SetConfirmationHandler(
                [](const ConfirmationRequest&) {
                    ConfirmationDecision decision;
                    decision.confirmed = true;
                    return decision;
                });
        }

        reply = {};
        RunOptions consoleOptions;
        consoleOptions.visibleWindow = true;
        CHECK(RunProcessViaBroker(
            L"cmd.exe /d /c exit 0", PrivilegeLevel::Admin, consoleOptions,
            &reply, &error));
        CHECK(!reply.ok);
        CHECK(reply.code == L"WINDOW_MODE_DENIED");

        reply = {};
        RunOptions deniedConsole;
        deniedConsole.consoleMode = ConsoleMode::Create;
        CHECK(RunProcessViaBroker(
            L"cmd.exe /d /c exit 0", PrivilegeLevel::Admin, deniedConsole,
            &reply, &error));
        CHECK(!reply.ok);
        CHECK(reply.code == L"CONSOLE_MODE_DENIED");

        reply = {};
        RunOptions captureConsoleConflict;
        captureConsoleConflict.capture = true;
        captureConsoleConflict.consoleMode = ConsoleMode::CreateAndAttach;
        CHECK(RunProcessViaBroker(
            L"cmd.exe /d /c exit 0", PrivilegeLevel::Admin,
            captureConsoleConflict, &reply, &error));
        CHECK(!reply.ok);
        CHECK(reply.code == L"CONSOLE_MODE_CONFLICT");

        reply = {};
        RunOptions windowConsoleConflict;
        windowConsoleConflict.visibleWindow = true;
        windowConsoleConflict.consoleMode = ConsoleMode::Attach;
        windowConsoleConflict.consoleAttachPid = GetCurrentProcessId();
        CHECK(RunProcessViaBroker(
            L"cmd.exe /d /c exit 0", PrivilegeLevel::Admin,
            windowConsoleConflict, &reply, &error));
        CHECK(!reply.ok);
        CHECK(reply.code == L"CONSOLE_MODE_CONFLICT");

        {
            BrokerInteractiveSession conflict;
            RunOptions conflictOptions;
            conflictOptions.interactive = true;
            conflictOptions.visibleWindow = true;
            CHECK(conflict.Start(
                L"cmd.exe /d /c exit 0", PrivilegeLevel::Admin,
                conflictOptions,
                [](bool, const std::vector<std::uint8_t>&) {}));
            CHECK(conflict.Wait(5000));
            std::wstring conflictError;
            const Reply conflictReply = conflict.Result(&conflictError);
            CHECK(conflictError.empty());
            CHECK(!conflictReply.ok);
            CHECK(conflictReply.code == L"CONSOLE_MODE_CONFLICT");
        }

        STARTUPINFOW startup{sizeof(startup)};
        PROCESS_INFORMATION child{};
        std::vector<wchar_t> victimLine;
        const std::wstring victimCommand =
            L"cmd.exe /d /c ping -n 30 127.0.0.1 >nul";
        victimLine.assign(victimCommand.begin(), victimCommand.end());
        victimLine.push_back(L'\0');
        CHECK(CreateProcessW(nullptr, victimLine.data(), nullptr, nullptr,
                             FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                             &startup, &child));
        if (child.hProcess) {
            reply = {};
            CHECK(KillProcessViaBroker(child.dwProcessId, &reply, &error));
            CHECK(reply.ok);
            CHECK(reply.pid && *reply.pid == child.dwProcessId);
            CHECK(WaitForSingleObject(child.hProcess, 5000) == WAIT_OBJECT_0);
            CloseHandle(child.hThread);
            CloseHandle(child.hProcess);
        }

        Reply longReply;
        std::wstring longError;
        std::thread longRunner([&] {
            RunProcessViaBroker(
                L"cmd.exe /d /c ping -n 29 127.0.0.1 >nul",
                PrivilegeLevel::Admin, &longReply, &longError);
        });
        std::uint64_t trackedTask = 0;
        for (int attempt = 0; attempt < 100; ++attempt) {
            const auto tasks = service.ListTasks();
            for (auto iterator = tasks.rbegin(); iterator != tasks.rend();
                 ++iterator) {
                if (iterator->command.find(L"ping -n 29") !=
                    std::wstring::npos) {
                    trackedTask = iterator->id;
                    break;
                }
            }
            if (trackedTask != 0) break;
            Sleep(20);
        }
        CHECK(trackedTask != 0);
        if (trackedTask != 0) {
            CHECK(service.SuspendTask(trackedTask, true, &longError));
            const auto suspendedTasks = service.ListTasks();
            bool sawSuspended = false;
            for (const auto& item : suspendedTasks) {
                if (item.id == trackedTask) sawSuspended = item.suspended;
            }
            CHECK(sawSuspended);
            CHECK(service.ResumeTask(trackedTask, true, &longError));
            Reply terminateReply;
            std::wstring terminateError;
            CHECK(TerminateTaskViaBroker(
                trackedTask, true, &terminateReply, &terminateError,
                L"测试终止原因"));
            CHECK(terminateReply.ok);
            CHECK(terminateReply.code == L"OK");
            CHECK(terminateReply.taskId &&
                  *terminateReply.taskId == trackedTask);
            CHECK(terminateReply.message.find(L"测试终止原因") !=
                  std::wstring::npos);
            Reply waitedReply;
            std::wstring waitedError;
            CHECK(WaitTaskViaBroker(trackedTask, 5000, &waitedReply,
                                    &waitedError));
            CHECK(waitedReply.taskId &&
                  *waitedReply.taskId == trackedTask);
            CHECK(!waitedReply.ok);
            CHECK(waitedReply.code == L"PROCESS_EXIT_NONZERO");
            CHECK(waitedReply.exitCode && *waitedReply.exitCode == 1);
        }
        longRunner.join();
        CHECK(!longReply.ok);
        CHECK(longReply.code == L"PROCESS_EXIT_NONZERO");
        CHECK(service.ListTasks().empty());
        {
            Reply missingReply;
            std::wstring missingError;
            CHECK(TerminateTaskViaBroker(
                std::numeric_limits<std::uint64_t>::max() - 1, false,
                &missingReply, &missingError));
            CHECK(!missingReply.ok);
            CHECK(missingReply.code == L"TASK_NOT_FOUND");
            Reply missingStatus;
            std::wstring missingStatusError;
            CHECK(GetTaskStatusViaBroker(
                std::numeric_limits<std::uint64_t>::max() - 1,
                &missingStatus, &missingStatusError));
            CHECK(missingStatus.code == L"TASK_NOT_FOUND");
            Reply missingWait;
            std::wstring missingWaitError;
            CHECK(WaitTaskViaBroker(
                std::numeric_limits<std::uint64_t>::max() - 1, 100,
                &missingWait, &missingWaitError));
            CHECK(missingWait.code == L"TASK_NOT_FOUND");
        }

        {
            BrokerInteractiveSession pausedTask;
            RunOptions pauseTaskOptions;
            pauseTaskOptions.interactive = true;
            CHECK(pausedTask.Start(
                L"cmd.exe /d /c ping -n 30 127.0.0.1 >nul",
                PrivilegeLevel::Admin, pauseTaskOptions,
                [](bool, const std::vector<std::uint8_t>&) {}));
            for (int attempt = 0;
                 attempt < 100 && pausedTask.TaskId() == 0; ++attempt) {
                Sleep(10);
            }
            const std::uint64_t pausedTaskId = pausedTask.TaskId();
            CHECK(pausedTaskId != 0);
            std::wstring pauseError;
            CHECK(service.PauseService(L"集成测试暂停", &pauseError));
            CHECK(service.IsPaused());
            CHECK(service.PauseState().paused);
            CHECK(service.PauseState().reason == L"集成测试暂停");

            Reply pausedStatus;
            std::wstring pausedStatusError;
            CHECK(StatusViaBroker(&pausedStatus, &pausedStatusError));
            CHECK(pausedStatus.ok);
            json::Value pausedStatusData;
            CHECK(json::Parse(pausedStatus.taskData, &pausedStatusData,
                              &error));
            const json::Value* pausedService =
                pausedStatusData.Find(L"service");
            CHECK(pausedService && pausedService->Find(L"paused") &&
                  pausedService->Find(L"paused")->boolean);
            CHECK(pausedService && pausedService->Find(L"pauseReason") &&
                  pausedService->Find(L"pauseReason")->scalar ==
                      L"集成测试暂停");

            Reply deniedRun;
            std::wstring deniedRunError;
            CHECK(RunProcessViaBroker(L"cmd.exe /d /c exit 0",
                                      PrivilegeLevel::Admin, &deniedRun,
                                      &deniedRunError));
            CHECK(!deniedRun.ok);
            CHECK(deniedRun.code == L"SERVICE_PAUSED");
            CHECK(deniedRun.message.find(L"集成测试暂停") !=
                  std::wstring::npos);

            Reply deniedWait;
            std::wstring deniedWaitError;
            CHECK(WaitTaskViaBroker(pausedTaskId, 100, &deniedWait,
                                    &deniedWaitError));
            CHECK(!deniedWait.ok);
            CHECK(deniedWait.code == L"SERVICE_PAUSED");

            Reply allowedList;
            std::wstring allowedListError;
            CHECK(ListTasksViaBroker(&allowedList, &allowedListError));
            CHECK(allowedList.ok);

            Reply readOnlyOperation;
            std::wstring readOnlyOperationError;
            CHECK(RunSystemOperationViaBroker(
                L"process.get", PrivilegeLevel::Admin,
                L"{\"pid\":" +
                    std::to_wstring(GetCurrentProcessId()) + L"}",
                &readOnlyOperation, &readOnlyOperationError));
            CHECK(readOnlyOperation.ok);

            Reply deniedOperation;
            std::wstring deniedOperationError;
            const std::wstring deniedDirectory =
                (directory / L"paused-create").wstring();
            CHECK(RunSystemOperationViaBroker(
                L"filesystem.create_directory", PrivilegeLevel::Admin,
                L"{\"path\":\"" + JsonEscape(deniedDirectory) + L"\"}",
                &deniedOperation, &deniedOperationError));
            CHECK(!deniedOperation.ok);
            CHECK(deniedOperation.code == L"SERVICE_PAUSED");
            CHECK(!std::filesystem::exists(directory / L"paused-create"));

            Reply suspendReply;
            std::wstring suspendError;
            CHECK(SuspendTaskViaBroker(pausedTaskId, false, &suspendReply,
                                       &suspendError));
            CHECK(suspendReply.ok);
            Reply resumeReply;
            std::wstring resumeError;
            CHECK(ResumeTaskViaBroker(pausedTaskId, false, &resumeReply,
                                      &resumeError));
            CHECK(!resumeReply.ok);
            CHECK(resumeReply.code == L"SERVICE_PAUSED");
            std::wstring directResumeError;
            CHECK(!service.ResumeTask(pausedTaskId, false,
                                      &directResumeError));
            CHECK(directResumeError.find(L"暂停") != std::wstring::npos);

            Reply pausedTerminate;
            std::wstring pausedTerminateError;
            CHECK(TerminateTaskViaBroker(
                pausedTaskId, true, &pausedTerminate,
                &pausedTerminateError, L"暂停期间减少任务"));
            CHECK(pausedTerminate.ok);
            CHECK(pausedTask.Wait(5000));

            SecurityPolicy pausePolicy;
            std::wstring policyError;
            CHECK(LoadPolicy(&pausePolicy, &policyError));
            pausePolicy.allowBasicResponsesWhilePaused = false;
            CHECK(SavePolicy(pausePolicy, &policyError));
            Reply silentReply;
            std::wstring silentError;
            CHECK(!StatusViaBroker(&silentReply, &silentError));
            CHECK(!silentError.empty());
            pausePolicy.allowBasicResponsesWhilePaused = true;
            CHECK(SavePolicy(pausePolicy, &policyError));
            Reply restoredBasic;
            std::wstring restoredBasicError;
            CHECK(StatusViaBroker(&restoredBasic, &restoredBasicError));
            CHECK(restoredBasic.ok);

            std::wstring resumeServiceError;
            CHECK(service.ResumeService(&resumeServiceError));
            CHECK(!service.IsPaused());
            Reply runningAgain;
            std::wstring runningAgainError;
            CHECK(StatusViaBroker(&runningAgain, &runningAgainError));
            CHECK(runningAgain.ok);
            CHECK(json::Parse(runningAgain.taskData, &pausedStatusData,
                              &error));
            pausedService = pausedStatusData.Find(L"service");
            CHECK(pausedService && pausedService->Find(L"paused") &&
                  !pausedService->Find(L"paused")->boolean);
        }

        const auto snapshot = service.Audit().Snapshot();
        bool sawRunAudit = false;
        bool sawLinkedRunAudit = false;
        bool sawTerminateReason = false;
        const std::wstring expectedImage = CanonicalPath(GetModulePath());
        for (const auto& event : snapshot) {
            if (event.command == L"RunProcess" &&
                event.target == L"cmd.exe /d /c exit 0" &&
                event.outcome == AuditOutcome::Success &&
                SameExecutablePath(event.clientImage, expectedImage)) {
                sawRunAudit = true;
                if (event.taskId != 0) sawLinkedRunAudit = true;
            }
            if (event.command == L"TaskTerminate" &&
                event.taskId != 0 &&
                event.result.find(L"终止原因：测试终止原因") !=
                    std::wstring::npos) {
                sawTerminateReason = true;
            }
        }
        CHECK(sawRunAudit);
        CHECK(sawLinkedRunAudit);
        CHECK(sawTerminateReason);
        CHECK(service.Audit().LastFileError().empty());

        HANDLE stalled = CreateFileW(kPipeName, GENERIC_READ | GENERIC_WRITE, 0,
                                     nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(stalled != INVALID_HANDLE_VALUE);
        reply = {};
        const ULONGLONG before = GetTickCount64();
        CHECK(StatusViaBroker(&reply, &error));
        CHECK(reply.ok);
        CHECK(GetTickCount64() - before < 2000);

        Reply shutdownReply;
        std::wstring shutdownError;
        CHECK(ShutdownServiceViaBroker(&shutdownReply, &shutdownError));
        CHECK(shutdownReply.ok && shutdownReply.code == L"OK");
        const ULONGLONG stopStarted = GetTickCount64();
        CHECK(service.WaitForStop(3000));
        CHECK(GetTickCount64() - stopStarted < 3000);
        if (stalled != INVALID_HANDLE_VALUE) CloseHandle(stalled);
    }

    RegDeleteTreeW(HKEY_CURRENT_USER, kRegistryKey);
    std::filesystem::remove_all(directory, ec);
}

bool ParseDecimalArgument(const wchar_t* text, std::uint32_t* value) {
    if (!text || !*text || !value) return false;
    std::uint64_t parsed = 0;
    for (const wchar_t* cursor = text; *cursor; ++cursor) {
        if (*cursor < L'0' || *cursor > L'9') return false;
        parsed = parsed * 10 + static_cast<unsigned>(*cursor - L'0');
        if (parsed > 0xFFFFFFFFull) return false;
    }
    *value = static_cast<std::uint32_t>(parsed);
    return true;
}

int RunRawInvocation(int argc, wchar_t** argv) {
    using namespace zb;
    if (argc != 7) return 2;
    Reply reply;
    std::wstring error;
    const bool invoked =
        RawRunWithToken(argv[2], argv[3], argv[5], argv[4], &reply, &error);
    std::wstring output;
    if (invoked) {
        output = reply.code + L"\n" + reply.message;
    } else {
        output = L"CLIENT_ERROR\n" + error;
    }
    std::ofstream file(argv[6], std::ios::binary | std::ios::trunc);
    if (!file) return 3;
    file.write(reinterpret_cast<const char*>(output.data()),
               static_cast<std::streamsize>(output.size() *
                                            sizeof(wchar_t)));
    return file ? 0 : 3;
}

int RunStdioChildProbe() {
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!input || input == INVALID_HANDLE_VALUE || !output ||
        output == INVALID_HANDLE_VALUE) {
        return 2;
    }
    const std::string start = "child-start\r\n";
    DWORD written = 0;
    WriteFile(output, start.data(), static_cast<DWORD>(start.size()),
              &written, nullptr);
    Sleep(100);
    std::string line;
    char ch = 0;
    for (;;) {
        DWORD read = 0;
        if (!ReadFile(input, &ch, 1, &read, nullptr) || read == 0) break;
        if (ch == '\n') break;
        if (ch != '\r') line.push_back(ch);
    }
    Sleep(100);
    const std::string middle = "child-got:" + line + "\r\n";
    WriteFile(output, middle.data(), static_cast<DWORD>(middle.size()),
              &written, nullptr);
    Sleep(100);
    const std::string end = "child-end\r\n";
    WriteFile(output, end.data(), static_cast<DWORD>(end.size()), &written,
              nullptr);
    return 0;
}

int RunHelperInvocation(int argc, wchar_t** argv) {
    using namespace zb;
    if (argc != 8) return 2;
    std::uint32_t attachPid = 0;
    std::uint32_t servicePid = 0;
    if (!ParseDecimalArgument(argv[3], &attachPid) ||
        !ParseDecimalArgument(argv[4], &servicePid)) {
        return 2;
    }
    return RunConsoleHelper(argv[2], attachPid, servicePid, argv[5], argv[6],
                            argv[7]);
}

int RunConsoleProbe(int argc, wchar_t** argv) {
    if (argc != 3) return 2;
    DWORD inputMode = 0;
    DWORD outputMode = 0;
    DWORD errorMode = 0;
    const bool inputConsole =
        GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &inputMode) != FALSE;
    const bool outputConsole =
        GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &outputMode) != FALSE;
    const bool errorConsole =
        GetConsoleMode(GetStdHandle(STD_ERROR_HANDLE), &errorMode) != FALSE;
    const bool hasWindow = GetConsoleWindow() != nullptr;
    wchar_t title[256]{};
    const DWORD titleLength =
        GetConsoleTitleW(title, static_cast<DWORD>(std::size(title)));
    const std::wstring consoleTitle(title, titleLength);
    const std::wstring result =
        L"pid=" + std::to_wstring(GetCurrentProcessId()) +
        L"\nwindow=" + (hasWindow ? L"1" : L"0") +
        L"\ntitle=" + consoleTitle +
        L"\nstdinConsole=" + (inputConsole ? L"1" : L"0") +
        L"\nstdoutConsole=" + (outputConsole ? L"1" : L"0") +
        L"\nstderrConsole=" + (errorConsole ? L"1" : L"0") + L"\n";
    std::ofstream file(argv[2], std::ios::binary | std::ios::trunc);
    if (!file) return 3;
    file.write(reinterpret_cast<const char*>(result.data()),
               static_cast<std::streamsize>(result.size() *
                                            sizeof(wchar_t)));
    return file ? 0 : 3;
}

int RunRelayInvocation(int argc, wchar_t** argv) {
    using namespace zb;
    if (argc != 5) return 2;
    std::uint32_t consoleHostPid = 0;
    if (!ParseDecimalArgument(argv[2], &consoleHostPid)) {
        return 2;
    }
    return RunConsoleRelay(consoleHostPid, argv[3], argv[4]);
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc >= 2 && std::wstring(argv[1]) == L"--raw-run") {
        return RunRawInvocation(argc, argv);
    }
    if (argc >= 2 && std::wstring(argv[1]) == L"--stdio-child") {
        return RunStdioChildProbe();
    }
    if (argc >= 2 && std::wstring(argv[1]) == L"--console-helper") {
        return RunHelperInvocation(argc, argv);
    }
    if (argc >= 2 && std::wstring(argv[1]) == L"--console-probe") {
        return RunConsoleProbe(argc, argv);
    }
    if (argc >= 2 && std::wstring(argv[1]) == L"--console-relay") {
        return RunRelayInvocation(argc, argv);
    }
    if (argc >= 2 && std::wstring(argv[1]) == L"--console-bridge") {
        return argc == 3 ? zb::RunConsoleBridge(argv[2]) : 2;
    }
    if (argc >= 2 && std::wstring(argv[1]) == L"--system-op") {
        return argc == 3 ? zb::RunSystemOperationHelper(argv[2]) : 2;
    }
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("ZBroker core tests\n");
    TestProtocolRoundTrip();
    TestProtocolRejectsMalformedFrames();
    TestReplyRejectsMalformedFields();
    TestCommandLineParser();
    TestTextUtilities();
    TestMiniJson();
    TestMcpSession();
    TestTerminalBuffer();
    TestTerminalSelectionRemap();
    TestConsoleHost();
    TestApplicationResolution();
    TestSystemFeatures();
    TestActivityModel();
    TestAuditLog();
    TestServiceIntegration();
    std::printf("\n%d passed, %d failed\n", g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
