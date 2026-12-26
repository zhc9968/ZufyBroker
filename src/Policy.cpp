#include "Policy.h"

#include "Common.h"
#include "Protocol.h"
#include "Security.h"

#include <windows.h>

#include <cwctype>

namespace zb {
namespace {

constexpr wchar_t kPolicySubKey[] = L"Policy";

std::wstring PolicyRegistryPath() {
    return ActiveInstance().registryKey + L"\\" + kPolicySubKey;
}

HKEY PolicyRootKey() {
#ifdef ZBROKER_TEST_NAMESPACE
    return HKEY_CURRENT_USER;
#else
    return HKEY_LOCAL_MACHINE;
#endif
}

bool ReadBool(HKEY key, const wchar_t* name, bool defaultValue) {
    DWORD value = 0;
    DWORD bytes = sizeof(value);
    if (RegGetValueW(key, nullptr, name, RRF_RT_REG_DWORD, nullptr, &value,
                     &bytes) != ERROR_SUCCESS) {
        return defaultValue;
    }
    return value != 0;
}

DWORD ReadMode(HKEY key) {
    DWORD value = 0;
    DWORD bytes = sizeof(value);
    if (RegGetValueW(key, nullptr, L"CallerMode", RRF_RT_REG_DWORD, nullptr,
                     &value, &bytes) != ERROR_SUCCESS) {
        return 0;
    }
    return value <= 2 ? value : 0;
}

std::vector<std::wstring> ReadMultiString(HKEY key, const wchar_t* name) {
    DWORD type = 0;
    DWORD bytes = 0;
    if (RegGetValueW(key, nullptr, name, RRF_RT_REG_MULTI_SZ, &type, nullptr,
                     &bytes) != ERROR_SUCCESS ||
        bytes < sizeof(wchar_t)) {
        return {};
    }
    std::vector<wchar_t> buffer(bytes / sizeof(wchar_t));
    if (RegGetValueW(key, nullptr, name, RRF_RT_REG_MULTI_SZ, &type,
                     buffer.data(), &bytes) != ERROR_SUCCESS) {
        return {};
    }
    std::vector<std::wstring> values;
    const wchar_t* cursor = buffer.data();
    const wchar_t* end = buffer.data() + buffer.size();
    while (cursor < end && *cursor) {
        std::wstring value(cursor);
        if (!value.empty()) values.push_back(std::move(value));
        cursor += wcslen(cursor) + 1;
    }
    return values;
}

bool WriteDword(HKEY key, const wchar_t* name, DWORD value,
                std::wstring* error) {
    const LSTATUS status =
        RegSetValueExW(key, name, 0, REG_DWORD,
                       reinterpret_cast<const BYTE*>(&value), sizeof(value));
    if (status != ERROR_SUCCESS) {
        if (error) {
            *error = std::wstring(L"写入策略值失败：") + name + L" " +
                     FormatWin32Error(status);
        }
        return false;
    }
    return true;
}

std::wstring TrimCopy(std::wstring_view value) {
    std::size_t begin = 0;
    std::size_t end = value.size();
    while (begin < end && iswspace(value[begin])) ++begin;
    while (end > begin && iswspace(value[end - 1])) --end;
    return std::wstring(value.substr(begin, end - begin));
}

}  // namespace

const wchar_t* CallerListModeWireName(CallerListMode mode) {
    switch (mode) {
        case CallerListMode::Off: return L"off";
        case CallerListMode::Whitelist: return L"whitelist";
        case CallerListMode::Blacklist: return L"blacklist";
        default: return L"off";
    }
}

bool ParseCallerListMode(std::wstring_view text, CallerListMode* mode) {
    if (!mode) return false;
    if (_wcsicmp(std::wstring(text).c_str(), L"off") == 0) {
        *mode = CallerListMode::Off;
        return true;
    }
    if (_wcsicmp(std::wstring(text).c_str(), L"whitelist") == 0) {
        *mode = CallerListMode::Whitelist;
        return true;
    }
    if (_wcsicmp(std::wstring(text).c_str(), L"blacklist") == 0) {
        *mode = CallerListMode::Blacklist;
        return true;
    }
    return false;
}

bool LoadPolicy(SecurityPolicy* policy, std::wstring* error) {
    if (!policy) return false;
    SecurityPolicy loaded;
    HKEY rawKey = nullptr;
    const LSTATUS open =
        RegOpenKeyExW(PolicyRootKey(), PolicyRegistryPath().c_str(), 0,
                      KEY_QUERY_VALUE, &rawKey);
    if (open == ERROR_FILE_NOT_FOUND) {
        *policy = std::move(loaded);
        return true;
    }
    if (open != ERROR_SUCCESS) {
        if (error) {
            *error = L"打开持久策略失败：" + FormatWin32Error(open);
        }
        return false;
    }
    HKEY key = rawKey;
    loaded.allowAdmin = ReadBool(key, L"AllowAdmin", true);
    loaded.allowTrustedInstaller =
        ReadBool(key, L"AllowTrustedInstaller", true);
    loaded.allowStandard = ReadBool(key, L"AllowStandard", true);
    loaded.allowGuest = ReadBool(key, L"AllowGuest", true);
    loaded.confirmRun = ReadBool(key, L"ConfirmRun", true);
    loaded.confirmTrustedInstaller =
        ReadBool(key, L"ConfirmTrustedInstaller", true);
    loaded.confirmKill = ReadBool(key, L"ConfirmKill", true);
    loaded.allowCapture = ReadBool(key, L"AllowCapture", true);
    loaded.allowWindow = ReadBool(key, L"AllowWindow", false);
    // Older 2.4.x builds stored the single natural-window switch under both
    // names. Preserve that opt-in while keeping the two capabilities separate.
    loaded.allowConsole = ReadBool(key, L"AllowConsole", loaded.allowWindow);
    loaded.allowSuspend = ReadBool(key, L"AllowSuspend", true);
    loaded.allowBasicResponsesWhilePaused =
        ReadBool(key, L"AllowBasicResponsesWhilePaused", true);
    loaded.callerMode =
        static_cast<CallerListMode>(ReadMode(key));
    loaded.callerList = ReadMultiString(key, L"CallerList");
    RegCloseKey(key);
    *policy = std::move(loaded);
    return true;
}

bool SavePolicy(const SecurityPolicy& policy, std::wstring* error) {
    HKEY rawKey = nullptr;
    const LSTATUS created =
        RegCreateKeyExW(PolicyRootKey(), PolicyRegistryPath().c_str(), 0,
                        nullptr, REG_OPTION_NON_VOLATILE, KEY_SET_VALUE,
                        nullptr, &rawKey, nullptr);
    if (created != ERROR_SUCCESS) {
        if (error) {
            *error = L"打开持久策略写入失败：" + FormatWin32Error(created);
        }
        return false;
    }
    HKEY key = rawKey;
    bool ok = true;
    ok = WriteDword(key, L"AllowAdmin", policy.allowAdmin, error) && ok;
    ok = WriteDword(key, L"AllowTrustedInstaller",
                    policy.allowTrustedInstaller, error) &&
         ok;
    ok = WriteDword(key, L"AllowStandard", policy.allowStandard, error) && ok;
    ok = WriteDword(key, L"AllowGuest", policy.allowGuest, error) && ok;
    ok = WriteDword(key, L"ConfirmRun", policy.confirmRun, error) && ok;
    ok = WriteDword(key, L"ConfirmTrustedInstaller",
                    policy.confirmTrustedInstaller, error) &&
         ok;
    ok = WriteDword(key, L"ConfirmKill", policy.confirmKill, error) && ok;
    ok = WriteDword(key, L"AllowCapture", policy.allowCapture, error) && ok;
    ok = WriteDword(key, L"AllowWindow", policy.allowWindow, error) && ok;
    ok = WriteDword(key, L"AllowConsole", policy.allowConsole, error) && ok;
    ok = WriteDword(key, L"AllowSuspend", policy.allowSuspend, error) && ok;
    ok = WriteDword(key, L"AllowBasicResponsesWhilePaused",
                    policy.allowBasicResponsesWhilePaused, error) &&
         ok;
    ok = WriteDword(key, L"CallerMode",
                    static_cast<DWORD>(policy.callerMode), error) &&
         ok;

    std::vector<wchar_t> multi;
    for (const auto& entry : policy.callerList) {
        const std::wstring trimmed = TrimCopy(entry);
        if (trimmed.empty()) continue;
        multi.insert(multi.end(), trimmed.begin(), trimmed.end());
        multi.push_back(L'\0');
    }
    if (multi.empty()) multi.push_back(L'\0');
    multi.push_back(L'\0');
    const DWORD bytes = static_cast<DWORD>(multi.size() * sizeof(wchar_t));
    const LSTATUS writeList =
        RegSetValueExW(key, L"CallerList", 0, REG_MULTI_SZ,
                       reinterpret_cast<const BYTE*>(multi.data()), bytes);
    if (writeList != ERROR_SUCCESS) {
        if (error) {
            *error = L"写入调用者名单失败：" +
                     FormatWin32Error(writeList);
        }
        ok = false;
    }
    RegCloseKey(key);
    return ok;
}

bool CallerAllowed(const SecurityPolicy& policy,
                   const std::wstring& callerImage) {
    if (policy.callerMode == CallerListMode::Off) return true;
    const std::wstring callerName = FileNameOf(callerImage);
    bool matched = false;
    for (const auto& rawEntry : policy.callerList) {
        const std::wstring entry = TrimCopy(rawEntry);
        if (entry.empty()) continue;
        if (entry.find_first_of(L"\\/") != std::wstring::npos) {
            if (!callerImage.empty() &&
                _wcsicmp(CanonicalPath(callerImage).c_str(),
                          CanonicalPath(entry).c_str()) == 0) {
                matched = true;
            }
        } else if (!callerName.empty() &&
                   _wcsicmp(callerName.c_str(), entry.c_str()) == 0) {
            matched = true;
        }
        if (matched) break;
    }
    return policy.callerMode == CallerListMode::Whitelist ? matched
                                                           : !matched;
}

}  // namespace zb
