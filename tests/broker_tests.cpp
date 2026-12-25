#include <windows.h>

#include <cstdio>
#include <string>
#include <vector>

#include "src/BrokerProtocol.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(expr)                                                              \
    do {                                                                         \
        if (expr) { ++g_pass; }                                                  \
        else std::printf("  [FAIL] %s:%d  %s\n", __FILE__, __LINE__, #expr);      \
    } while (0)

int main() {
    using namespace ze::broker;

    const std::vector<std::wstring> input = {
        L"token-123", L"payload", L"路径 with spaces"
    };
    const auto frame = Encode(Command::Ping, input);
    Command decodedCommand{};
    std::vector<std::wstring> decoded;
    CHECK(Decode(frame.data(), frame.size(), &decodedCommand, &decoded));
    CHECK(decodedCommand == Command::Ping);
    CHECK(decoded == input);

    CHECK(!Decode(nullptr, 0, &decodedCommand, &decoded));
    CHECK(!Decode(frame.data(), 7, &decodedCommand, &decoded));

    std::vector<char> malformed = frame;
    malformed[4] = static_cast<char>(0xFF);
    CHECK(!Decode(malformed.data(), malformed.size(), &decodedCommand, &decoded));

    CHECK(ConstantTimeEquals(L"abc", L"abc"));
    CHECK(!ConstantTimeEquals(L"abc", L"abd"));
    CHECK(!ConstantTimeEquals(L"abc", L"abcd"));
    CHECK(std::wstring(CommandName(Command::Ping)) == L"Ping");
    CHECK(std::wstring(CommandName(Command::KillProcess)) == L"KillProcess");
    CHECK(std::wstring(CommandName(Command::RunProcess)) == L"RunProcess");

    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
