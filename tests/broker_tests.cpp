#include "src/Audit.h"
#include "src/BrokerClient.h"
#include "src/BrokerService.h"
#include "src/Cli.h"
#include "src/Common.h"
#include "src/Policy.h"
#include "src/Protocol.h"
#include "src/Security.h"
#include "src/TerminalBuffer.h"

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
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
}

void TestProtocolRejectsMalformedFrames() {
    using namespace zb;
    Message message;
    message.command = Command::Ping;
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
    CHECK(std::wstring(CommandName(Command::Ping)) == L"Ping");
    CHECK(std::wstring(CommandName(Command::KillProcess)) == L"KillProcess");
    CHECK(std::wstring(CommandName(Command::RunProcess)) == L"RunProcess");
}

void TestReplyRejectsMalformedFields() {
    using namespace zb;
    auto frameFor = [](std::vector<std::wstring> fields) {
        Message message;
        message.command = Command::Ping;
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
    CHECK(parsed.action == Action::Ping);
    CHECK(ParseCommandLine({L"--client=status"}, &parsed, &error));
    CHECK(parsed.action == Action::Ping);
    CHECK(ParseCommandLine({L"ensure"}, &parsed, &error));
    CHECK(parsed.action == Action::Ensure);
    CHECK(ParseCommandLine({L"help"}, &parsed, &error));
    CHECK(parsed.action == Action::Help);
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
    CHECK(parsed.action == Action::Ping);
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
    CHECK(parsed.captureOutput && parsed.visibleWindow);
    CHECK(parsed.privilege == PrivilegeLevel::Standard);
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

    PSECURITY_DESCRIPTOR descriptor = nullptr;
    std::wstring error;
    CHECK(zb::BuildPipeSecurityDescriptor(&descriptor, &error));
    CHECK(descriptor != nullptr);
    if (descriptor) {
        CHECK(IsValidSecurityDescriptor(descriptor) != FALSE);
        LocalFree(descriptor);
    }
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
        CHECK(audit.TotalCount() == 320);
        CHECK(audit.Snapshot().size() == 250);
        const auto snapshot = audit.Snapshot();
        CHECK(snapshot.front().sequence > snapshot.back().sequence);
        CHECK(snapshot.front().clientImage ==
              L"C:\\Program Files\\ZBroker\\ZBroker.exe");
        CHECK(audit.LastFileError().empty());

        std::ifstream stream(logPath, std::ios::binary);
        std::string line;
        std::size_t lines = 0;
        bool sawEscaped = false;
        while (std::getline(stream, line)) {
            ++lines;
            if (line.find("\"command\":\"RunProcess\"") != std::string::npos &&
                line.find("\\nnext") != std::string::npos &&
                line.find("\\t") != std::string::npos) {
                sawEscaped = true;
            }
        }
        CHECK(lines == 320);
        CHECK(sawEscaped);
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
    request.command = Command::Ping;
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
        CHECK(PingBroker(&reply, &error));
        CHECK(reply.ok);
        CHECK(reply.code == L"OK");
        CHECK(reply.pid && *reply.pid == GetCurrentProcessId());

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
        const std::string interactiveText(interactiveOutput.begin(),
                                          interactiveOutput.end());
        CHECK(interactiveText.find("interactive-secret-value") !=
              std::string::npos);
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

        reply = {};
        RunOptions consoleOptions;
        consoleOptions.visibleWindow = true;
        CHECK(RunProcessViaBroker(
            L"cmd.exe /d /c exit 0", PrivilegeLevel::Admin, consoleOptions,
            &reply, &error));
        CHECK(!reply.ok);
        CHECK(reply.code == L"WINDOW_MODE_DENIED");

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
            CHECK(service.TerminateTask(trackedTask, true, &longError));
        }
        longRunner.join();
        CHECK(!longReply.ok);
        CHECK(longReply.code == L"PROCESS_EXIT_NONZERO");
        CHECK(service.ListTasks().empty());

        const auto snapshot = service.Audit().Snapshot();
        bool sawRunAudit = false;
        const std::wstring expectedImage = CanonicalPath(GetModulePath());
        for (const auto& event : snapshot) {
            if (event.command == L"RunProcess" &&
                event.target == L"cmd.exe /d /c exit 0" &&
                event.outcome == AuditOutcome::Success &&
                SameExecutablePath(event.clientImage, expectedImage)) {
                sawRunAudit = true;
                break;
            }
        }
        CHECK(sawRunAudit);
        CHECK(service.Audit().LastFileError().empty());

        HANDLE stalled = CreateFileW(kPipeName, GENERIC_READ | GENERIC_WRITE, 0,
                                     nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(stalled != INVALID_HANDLE_VALUE);
        reply = {};
        const ULONGLONG before = GetTickCount64();
        CHECK(PingBroker(&reply, &error));
        CHECK(reply.ok);
        CHECK(GetTickCount64() - before < 2000);

        service.RequestStop();
        const ULONGLONG stopStarted = GetTickCount64();
        CHECK(service.WaitForStop(3000));
        CHECK(GetTickCount64() - stopStarted < 3000);
        if (stalled != INVALID_HANDLE_VALUE) CloseHandle(stalled);
    }

    RegDeleteTreeW(HKEY_CURRENT_USER, kRegistryKey);
    std::filesystem::remove_all(directory, ec);
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("ZBroker core tests\n");
    TestProtocolRoundTrip();
    TestProtocolRejectsMalformedFrames();
    TestReplyRejectsMalformedFields();
    TestCommandLineParser();
    TestTextUtilities();
    TestTerminalBuffer();
    TestAuditLog();
    TestServiceIntegration();
    std::printf("\n%d passed, %d failed\n", g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
