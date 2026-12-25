#include "Security.h"

#include "Common.h"
#include "Protocol.h"

#include <bcrypt.h>
#include <sddl.h>

#include <vector>

#pragma comment(lib, "bcrypt.lib")

namespace zb {
namespace {

bool IsTokenHex(const std::wstring& token) {
    if (token.size() != kTokenBytes * 2) return false;
    for (const wchar_t ch : token) {
        const bool digit = ch >= L'0' && ch <= L'9';
        const bool lower = ch >= L'a' && ch <= L'f';
        const bool upper = ch >= L'A' && ch <= L'F';
        if (!digit && !lower && !upper) return false;
    }
    return true;
}

}  // namespace

std::wstring LoadToken() {
    DWORD type = 0;
    DWORD bytes = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, ActiveInstance().registryKey.c_str(),
                     kTokenValue,
                     RRF_RT_REG_SZ, &type, nullptr, &bytes) != ERROR_SUCCESS ||
        bytes < sizeof(wchar_t) || bytes > 4096) {
        return {};
    }
    std::wstring token(bytes / sizeof(wchar_t), L'\0');
    if (RegGetValueW(HKEY_CURRENT_USER, ActiveInstance().registryKey.c_str(),
                     kTokenValue,
                     RRF_RT_REG_SZ, &type, token.data(), &bytes) !=
        ERROR_SUCCESS) {
        return {};
    }
    while (!token.empty() && token.back() == L'\0') token.pop_back();
    return IsTokenHex(token) ? token : std::wstring();
}

bool GenerateAndStoreToken(std::wstring* token, std::wstring* error) {
    if (!token) return false;
    unsigned char bytes[kTokenBytes]{};
    const NTSTATUS status =
        BCryptGenRandom(nullptr, bytes, sizeof(bytes),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (status < 0) {
        if (error) *error = L"系统随机数生成失败";
        return false;
    }

    static constexpr wchar_t kHex[] = L"0123456789abcdef";
    std::wstring value;
    value.reserve(kTokenBytes * 2);
    for (const unsigned char byte : bytes) {
        value.push_back(kHex[byte >> 4]);
        value.push_back(kHex[byte & 0x0f]);
    }

    HKEY key = nullptr;
    LSTATUS result = RegCreateKeyExW(
        HKEY_CURRENT_USER, ActiveInstance().registryKey.c_str(), 0, nullptr,
        REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, nullptr, &key, nullptr);
    if (result != ERROR_SUCCESS) {
        if (error) *error = L"无法创建令牌注册表项：" + FormatWin32Error(result);
        return false;
    }
    const DWORD byteCount =
        static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t));
    result = RegSetValueExW(key, kTokenValue, 0, REG_SZ,
                            reinterpret_cast<const BYTE*>(value.c_str()),
                            byteCount);
    RegCloseKey(key);
    if (result != ERROR_SUCCESS) {
        if (error) *error = L"无法保存共享令牌：" + FormatWin32Error(result);
        return false;
    }
    *token = std::move(value);
    return true;
}

bool BuildPipeSecurityDescriptor(PSECURITY_DESCRIPTOR* descriptor,
                                 std::wstring* error,
                                 bool enforceLowIntegrity) {
    if (!descriptor) return false;
    *descriptor = nullptr;
    const std::wstring sid = GetCurrentUserSid();
    if (sid.empty()) {
        if (error) *error = L"无法读取当前用户 SID";
        return false;
    }

    std::wstring sddl =
        L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;" + sid +
        L")";
    if (enforceLowIntegrity) sddl += L"S:(ML;;NW;;;LW)";
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            sddl.c_str(), SDDL_REVISION_1, descriptor, nullptr)) {
        if (error) {
            *error = L"无法创建管道安全描述符：" +
                     FormatWin32Error(GetLastError());
        }
        return false;
    }
    return true;
}

std::wstring ProcessImagePath(DWORD pid) {
    if (pid == 0) return {};
    HANDLE process =
        OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return {};

    std::vector<wchar_t> buffer(512);
    std::wstring result;
    for (;;) {
        DWORD length = static_cast<DWORD>(buffer.size());
        if (QueryFullProcessImageNameW(process, 0, buffer.data(), &length)) {
            result.assign(buffer.data(), length);
            break;
        }
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER ||
            buffer.size() >= 32768) {
            break;
        }
        buffer.resize(buffer.size() * 2);
    }
    CloseHandle(process);
    return result;
}

std::wstring CanonicalPath(std::wstring path) {
    if (path.empty()) return {};
    if (path.rfind(L"\\\\?\\", 0) == 0) path.erase(0, 4);
    std::vector<wchar_t> buffer(512);
    for (;;) {
        const DWORD length =
            GetLongPathNameW(path.c_str(), buffer.data(),
                             static_cast<DWORD>(buffer.size()));
        if (length == 0) return path;
        if (length < buffer.size()) return std::wstring(buffer.data(), length);
        buffer.resize(length + 1);
    }
}

bool SameExecutablePath(const std::wstring& left, const std::wstring& right) {
    const std::wstring normalizedLeft = CanonicalPath(left);
    const std::wstring normalizedRight = CanonicalPath(right);
    return !normalizedLeft.empty() && !normalizedRight.empty() &&
           _wcsicmp(normalizedLeft.c_str(), normalizedRight.c_str()) == 0;
}

}  // namespace zb
