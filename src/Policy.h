#pragma once

#include <string>
#include <vector>

namespace zb {

enum class CallerListMode {
    Off,
    Whitelist,
    Blacklist,
};

struct SecurityPolicy {
    bool allowAdmin = true;
    bool allowTrustedInstaller = true;
    bool allowStandard = true;
    bool allowGuest = true;

    bool confirmRun = true;
    bool confirmTrustedInstaller = true;
    bool confirmKill = true;

    bool allowCapture = true;
    bool allowWindow = false;
    bool allowConsole = false;
    bool allowSuspend = true;
    bool allowBasicResponsesWhilePaused = true;

    CallerListMode callerMode = CallerListMode::Off;
    std::vector<std::wstring> callerList;
};

const wchar_t* CallerListModeWireName(CallerListMode mode);
bool ParseCallerListMode(std::wstring_view text, CallerListMode* mode);

bool LoadPolicy(SecurityPolicy* policy, std::wstring* error = nullptr);
bool SavePolicy(const SecurityPolicy& policy, std::wstring* error = nullptr);
bool CallerAllowed(const SecurityPolicy& policy,
                   const std::wstring& callerImage);

}  // namespace zb
