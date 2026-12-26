#include "Privilege.h"

#include "Common.h"
#include "Security.h"

#include <sddl.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <winsvc.h>

#include <algorithm>
#include <cstring>
#include <cwctype>
#include <memory>
#include <vector>

namespace zb {
namespace {

constexpr DWORD kHighIntegrityRid = 0x3000;
constexpr DWORD kMediumIntegrityRid = 0x2000;
constexpr DWORD kLowIntegrityRid = 0x1000;
constexpr DWORD kWaitForServiceMs = 15000;
constexpr wchar_t kTrustedInstallerSid[] =
    L"S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464";

struct HandleCloser {
    void operator()(HANDLE handle) const {
        if (handle && handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
    }
};

using UniqueHandle = std::unique_ptr<void, HandleCloser>;

struct ScmCloser {
    void operator()(void* handle) const {
        if (handle) CloseServiceHandle(static_cast<SC_HANDLE>(handle));
    }
};

using UniqueScm = std::unique_ptr<void, ScmCloser>;

bool EqualsIgnoreCase(std::wstring_view left, std::wstring_view right) {
    return left.size() == right.size() &&
           _wcsnicmp(left.data(), right.data(), left.size()) == 0;
}

bool EnablePrivilege(const wchar_t* name, std::wstring* error) {
    HANDLE rawToken = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(),
                          TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &rawToken)) {
        if (error) {
            *error = L"打开当前进程令牌失败：" +
                     FormatWin32Error(GetLastError());
        }
        return false;
    }
    UniqueHandle token(rawToken);
    LUID luid{};
    if (!LookupPrivilegeValueW(nullptr, name, &luid)) {
        if (error) {
            *error = L"查询特权失败：" + FormatWin32Error(GetLastError());
        }
        return false;
    }
    TOKEN_PRIVILEGES privileges{};
    privileges.PrivilegeCount = 1;
    privileges.Privileges[0].Luid = luid;
    privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    SetLastError(ERROR_SUCCESS);
    if (!AdjustTokenPrivileges(token.get(), FALSE, &privileges,
                               sizeof(privileges), nullptr, nullptr)) {
        if (error) {
            *error = L"启用特权失败：" + FormatWin32Error(GetLastError());
        }
        return false;
    }
    if (GetLastError() == ERROR_NOT_ALL_ASSIGNED) {
        if (error) *error = L"当前令牌不包含所需特权";
        return false;
    }
    return true;
}

std::wstring TokenUserSid(HANDLE token) {
    DWORD bytes = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &bytes);
    if (bytes == 0) return {};
    std::vector<unsigned char> buffer(bytes);
    if (!GetTokenInformation(token, TokenUser, buffer.data(), bytes, &bytes)) {
        return {};
    }
    const auto* user = reinterpret_cast<const TOKEN_USER*>(buffer.data());
    LPWSTR sid = nullptr;
    if (!ConvertSidToStringSidW(user->User.Sid, &sid)) return {};
    std::wstring result = sid ? sid : L"";
    if (sid) LocalFree(sid);
    return result;
}

bool IsTokenElevated(HANDLE token) {
    TOKEN_ELEVATION elevation{};
    DWORD bytes = 0;
    return GetTokenInformation(token, TokenElevation, &elevation,
                               sizeof(elevation), &bytes) &&
           elevation.TokenIsElevated != 0;
}

bool TokenContainsSid(HANDLE token, PSID sid) {
    DWORD bytes = 0;
    GetTokenInformation(token, TokenGroups, nullptr, 0, &bytes);
    if (bytes == 0) return false;
    std::vector<unsigned char> buffer(bytes);
    if (!GetTokenInformation(token, TokenGroups, buffer.data(), bytes,
                             &bytes)) {
        return false;
    }
    const auto* groups =
        reinterpret_cast<const TOKEN_GROUPS*>(buffer.data());
    for (DWORD index = 0; index < groups->GroupCount; ++index) {
        if (EqualSid(groups->Groups[index].Sid, sid)) return true;
    }
    return false;
}

DWORD TokenIntegrityRid(HANDLE token) {
    DWORD bytes = 0;
    GetTokenInformation(token, TokenIntegrityLevel, nullptr, 0, &bytes);
    if (bytes == 0) return 0;
    std::vector<unsigned char> buffer(bytes);
    if (!GetTokenInformation(token, TokenIntegrityLevel, buffer.data(), bytes,
                             &bytes)) {
        return 0;
    }
    const auto* label =
        reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(buffer.data());
    const UCHAR count = *GetSidSubAuthorityCount(label->Label.Sid);
    return count == 0 ? 0
                      : *GetSidSubAuthority(label->Label.Sid, count - 1);
}

HANDLE DuplicateAsPrimary(HANDLE token, std::wstring* error) {
    HANDLE primary = nullptr;
    if (!DuplicateTokenEx(token, MAXIMUM_ALLOWED, nullptr,
                          SecurityImpersonation, TokenPrimary, &primary)) {
        if (error) {
            *error = L"复制主令牌失败：" + FormatWin32Error(GetLastError());
        }
        return nullptr;
    }
    return primary;
}

bool FindProcessByNameAndSession(const wchar_t* name, DWORD sessionId,
                                 DWORD* pid) {
    HANDLE rawSnapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (rawSnapshot == INVALID_HANDLE_VALUE) return false;
    UniqueHandle snapshot(rawSnapshot);
    PROCESSENTRY32W entry{sizeof(entry)};
    if (!Process32FirstW(snapshot.get(), &entry)) return false;
    do {
        if (_wcsicmp(entry.szExeFile, name) != 0) continue;
        DWORD candidateSession = 0;
        if (ProcessIdToSessionId(entry.th32ProcessID, &candidateSession) &&
            candidateSession == sessionId) {
            *pid = entry.th32ProcessID;
            return true;
        }
    } while (Process32NextW(snapshot.get(), &entry));
    return false;
}

bool FindExplorerTokenForCurrentUser(HANDLE* primary, std::wstring* error) {
    DWORD currentSession = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &currentSession);

    HANDLE rawCurrent = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(),
                          TOKEN_QUERY | TOKEN_DUPLICATE |
                              TOKEN_ASSIGN_PRIMARY,
                          &rawCurrent)) {
        if (error) {
            *error = L"打开当前用户令牌失败：" +
                     FormatWin32Error(GetLastError());
        }
        return false;
    }
    UniqueHandle current(rawCurrent);
    const std::wstring expectedSid = TokenUserSid(current.get());

    HANDLE rawSnapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (rawSnapshot == INVALID_HANDLE_VALUE) return false;
    UniqueHandle snapshot(rawSnapshot);
    PROCESSENTRY32W entry{sizeof(entry)};
    if (!Process32FirstW(snapshot.get(), &entry)) return false;
    do {
        if (_wcsicmp(entry.szExeFile, L"explorer.exe") != 0) continue;
        DWORD session = 0;
        if (!ProcessIdToSessionId(entry.th32ProcessID, &session) ||
            session != currentSession) {
            continue;
        }
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                                     entry.th32ProcessID);
        if (!process) continue;
        HANDLE explorerToken = nullptr;
        const bool opened =
            OpenProcessToken(process, TOKEN_QUERY | TOKEN_DUPLICATE,
                             &explorerToken) != FALSE;
        CloseHandle(process);
        if (!opened) continue;
        const bool sameUser = TokenUserSid(explorerToken) == expectedSid;
        if (sameUser && !IsTokenElevated(explorerToken)) {
            *primary = DuplicateAsPrimary(explorerToken, error);
            CloseHandle(explorerToken);
            return *primary != nullptr;
        }
        CloseHandle(explorerToken);
    } while (Process32NextW(snapshot.get(), &entry));
    if (error) *error = L"未找到当前用户的标准桌面令牌";
    return false;
}

bool SetTokenIntegrity(HANDLE token, DWORD integrityRid,
                       std::wstring* error) {
    const std::wstring sidText =
        L"S-1-16-" + std::to_wstring(integrityRid);
    PSID sid = nullptr;
    if (!ConvertStringSidToSidW(sidText.c_str(), &sid)) {
        if (error) {
            *error = L"创建完整性 SID 失败：" +
                     FormatWin32Error(GetLastError());
        }
        return false;
    }
    struct SidGuard {
        PSID value;
        ~SidGuard() { if (value) LocalFree(value); }
    } sidGuard{sid};

    const DWORD sidBytes = GetLengthSid(sid);
    std::vector<unsigned char> buffer(sizeof(TOKEN_MANDATORY_LABEL) +
                                      sidBytes);
    auto* label =
        reinterpret_cast<TOKEN_MANDATORY_LABEL*>(buffer.data());
    label->Label.Attributes = SE_GROUP_INTEGRITY;
    label->Label.Sid =
        reinterpret_cast<PSID>(buffer.data() + sizeof(TOKEN_MANDATORY_LABEL));
    memcpy(label->Label.Sid, sid, sidBytes);
    if (!SetTokenInformation(token, TokenIntegrityLevel, buffer.data(),
                             static_cast<DWORD>(buffer.size()))) {
        if (error) {
            *error = L"设置令牌完整性失败：" +
                     FormatWin32Error(GetLastError());
        }
        return false;
    }
    return true;
}

HANDLE CreateRestrictedPrimary(HANDLE baseToken, DWORD flags,
                               DWORD targetIntegrityRid,
                               std::wstring* error) {
    HANDLE rawRestricted = nullptr;
    if (!CreateRestrictedToken(baseToken, flags, 0, nullptr, 0, nullptr, 0,
                               nullptr, &rawRestricted)) {
        if (error) {
            *error = L"创建受限主令牌失败：" +
                     FormatWin32Error(GetLastError());
        }
        return nullptr;
    }
    UniqueHandle restricted(rawRestricted);
    HANDLE primary = DuplicateAsPrimary(restricted.get(), error);
    if (!primary) return nullptr;
    if (TokenIntegrityRid(primary) > targetIntegrityRid &&
        !SetTokenIntegrity(primary, targetIntegrityRid, error)) {
        CloseHandle(primary);
        return nullptr;
    }
    return primary;
}

HANDLE AcquireStandardToken(std::wstring* error) {
    HANDLE rawCurrent = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(),
                          TOKEN_QUERY | TOKEN_DUPLICATE |
                              TOKEN_ASSIGN_PRIMARY,
                          &rawCurrent)) {
        if (error) {
            *error = L"打开当前进程令牌失败：" +
                     FormatWin32Error(GetLastError());
        }
        return nullptr;
    }
    UniqueHandle current(rawCurrent);

    if (!IsTokenElevated(current.get())) {
        return DuplicateAsPrimary(current.get(), error);
    }

    TOKEN_LINKED_TOKEN linked{};
    DWORD bytes = 0;
    if (GetTokenInformation(current.get(), TokenLinkedToken, &linked,
                            sizeof(linked), &bytes) &&
        linked.LinkedToken) {
        UniqueHandle linkedGuard(linked.LinkedToken);
        if (!IsTokenElevated(linked.LinkedToken) &&
            TokenIntegrityRid(linked.LinkedToken) < kHighIntegrityRid) {
            // Without SeTcbPrivilege Windows commonly hands back the linked
            // token at identification level; fall through to Explorer when it
            // cannot be converted to a usable primary token.
            if (HANDLE linkedPrimary =
                    DuplicateAsPrimary(linked.LinkedToken, nullptr)) {
                return linkedPrimary;
            }
        }
    }

    HANDLE explorerPrimary = nullptr;
    std::wstring explorerError;
    if (FindExplorerTokenForCurrentUser(&explorerPrimary, &explorerError)) {
        return explorerPrimary;
    }

    HANDLE restrictedPrimary = CreateRestrictedPrimary(
        current.get(), DISABLE_MAX_PRIVILEGE | LUA_TOKEN,
        kMediumIntegrityRid, error);
    if (restrictedPrimary) {
        return restrictedPrimary;
    }
    return nullptr;
}

HANDLE AcquireGuestToken(std::wstring* error) {
    HANDLE standard = AcquireStandardToken(error);
    if (!standard) return nullptr;
    UniqueHandle standardGuard(standard);
    // DISABLE_MAX_PRIVILEGE intentionally retains SeChangeNotifyPrivilege
    // (directory traversal) and the token remains a real TokenPrimary. This
    // avoids the DLL initialization failure caused by SAFER's near-empty
    // UNTRUSTED/CONSTRAINED tokens.
    return CreateRestrictedPrimary(standard, DISABLE_MAX_PRIVILEGE,
                                   kLowIntegrityRid, error);
}

bool WaitForServiceState(SC_HANDLE service, DWORD runningState,
                         SERVICE_STATUS_PROCESS* status, DWORD timeoutMs) {
    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    for (;;) {
        DWORD needed = 0;
        if (!QueryServiceStatusEx(
                service, SC_STATUS_PROCESS_INFO,
                reinterpret_cast<LPBYTE>(status), sizeof(*status), &needed)) {
            return false;
        }
        if (status->dwCurrentState == runningState) return true;
        if (GetTickCount64() >= deadline) return false;
        Sleep(50);
    }
}

bool AcquireTrustedInstallerToken(HANDLE* primary, std::wstring* error) {
    if (!EnablePrivilege(SE_DEBUG_NAME, error) ||
        !EnablePrivilege(SE_IMPERSONATE_NAME, error)) {
        return false;
    }

    DWORD currentSession = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &currentSession);
    DWORD winlogonPid = 0;
    if (!FindProcessByNameAndSession(L"winlogon.exe", currentSession,
                                     &winlogonPid)) {
        if (error) *error = L"未找到当前会话的 winlogon.exe";
        return false;
    }
    HANDLE winlogon = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                                  winlogonPid);
    if (!winlogon) {
        if (error) {
            *error = L"无法打开 winlogon.exe：" +
                     FormatWin32Error(GetLastError());
        }
        return false;
    }
    UniqueHandle winlogonGuard(winlogon);
    HANDLE rawSystemToken = nullptr;
    if (!OpenProcessToken(winlogon, TOKEN_QUERY | TOKEN_DUPLICATE,
                          &rawSystemToken)) {
        if (error) {
            *error = L"无法打开 SYSTEM 进程令牌：" +
                     FormatWin32Error(GetLastError());
        }
        return false;
    }
    UniqueHandle systemToken(rawSystemToken);
    HANDLE rawImpersonation = nullptr;
    if (!DuplicateTokenEx(systemToken.get(), MAXIMUM_ALLOWED, nullptr,
                          SecurityImpersonation, TokenImpersonation,
                          &rawImpersonation)) {
        if (error) {
            *error = L"无法复制 SYSTEM 模拟令牌：" +
                     FormatWin32Error(GetLastError());
        }
        return false;
    }
    UniqueHandle impersonation(rawImpersonation);
    if (!ImpersonateLoggedOnUser(impersonation.get())) {
        if (error) {
            *error = L"无法模拟 SYSTEM：" +
                     FormatWin32Error(GetLastError());
        }
        return false;
    }

    struct RevertGuard {
        ~RevertGuard() { RevertToSelf(); }
    } revertGuard;

    SC_HANDLE rawScm =
        OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!rawScm) {
        if (error) {
            *error = L"无法连接服务控制管理器：" +
                     FormatWin32Error(GetLastError());
        }
        return false;
    }
    UniqueScm scm(rawScm);
    SC_HANDLE rawService = OpenServiceW(
        rawScm, L"TrustedInstaller",
        SERVICE_QUERY_STATUS | SERVICE_START);
    if (!rawService) {
        if (error) {
            *error = L"无法打开 TrustedInstaller 服务：" +
                     FormatWin32Error(GetLastError());
        }
        return false;
    }
    UniqueScm service(rawService);

    SERVICE_STATUS_PROCESS status{};
    DWORD needed = 0;
    if (!QueryServiceStatusEx(rawService, SC_STATUS_PROCESS_INFO,
                              reinterpret_cast<LPBYTE>(&status),
                              sizeof(status), &needed)) {
        if (error) {
            *error = L"查询 TrustedInstaller 服务失败：" +
                     FormatWin32Error(GetLastError());
        }
        return false;
    }

    if (status.dwCurrentState == SERVICE_STOPPED) {
        if (!StartServiceW(rawService, 0, nullptr)) {
            const DWORD code = GetLastError();
            if (code != ERROR_SERVICE_ALREADY_RUNNING) {
                if (error) {
                    *error =
                        code == ERROR_SERVICE_DISABLED
                            ? L"TrustedInstaller 服务已被系统禁用；ZBroker 不会修改服务配置"
                            : L"按需启动 TrustedInstaller 服务失败：" +
                                  FormatWin32Error(code);
                }
                return false;
            }
        }
    } else if (status.dwCurrentState == SERVICE_STOP_PENDING) {
        SERVICE_STATUS_PROCESS stopped{};
        if (!WaitForServiceState(rawService, SERVICE_STOPPED, &stopped,
                                 kWaitForServiceMs)) {
            if (error) *error = L"等待 TrustedInstaller 停止超时";
            return false;
        }
        if (!StartServiceW(rawService, 0, nullptr)) {
            if (error) {
                *error = L"启动 TrustedInstaller 服务失败：" +
                         FormatWin32Error(GetLastError());
            }
            return false;
        }
    }

    if (!WaitForServiceState(rawService, SERVICE_RUNNING, &status,
                             kWaitForServiceMs) ||
        status.dwProcessId == 0) {
        if (error) *error = L"等待 TrustedInstaller 服务运行超时";
        return false;
    }

    HANDLE tiProcess =
        OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                    status.dwProcessId);
    if (!tiProcess) {
        if (error) {
            *error = L"无法打开 TrustedInstaller.exe：" +
                     FormatWin32Error(GetLastError());
        }
        return false;
    }
    UniqueHandle processGuard(tiProcess);
    HANDLE rawTiToken = nullptr;
    if (!OpenProcessToken(tiProcess, TOKEN_QUERY | TOKEN_DUPLICATE |
                                         TOKEN_ASSIGN_PRIMARY,
                          &rawTiToken)) {
        if (error) {
            *error = L"无法打开 TrustedInstaller 令牌：" +
                     FormatWin32Error(GetLastError());
        }
        return false;
    }
    UniqueHandle tiToken(rawTiToken);
    PSID trustedInstallerSid = nullptr;
    if (!ConvertStringSidToSidW(kTrustedInstallerSid,
                                &trustedInstallerSid)) {
        if (error) {
            *error = L"无法创建 TrustedInstaller SID：" +
                     FormatWin32Error(GetLastError());
        }
        return false;
    }
    const bool hasTrustedInstaller =
        TokenContainsSid(tiToken.get(), trustedInstallerSid);
    LocalFree(trustedInstallerSid);
    const std::wstring tokenUser = TokenUserSid(tiToken.get());
    const std::wstring serviceImage = ProcessImagePath(status.dwProcessId);
    const bool expectedServiceImage =
        _wcsicmp(FileNameOf(serviceImage).c_str(), L"TrustedInstaller.exe") ==
        0;
    // The service token is a SYSTEM-primary token carrying the servicing
    // identity (with the TrustedInstaller service SID either in its groups or
    // as the token user). Validate the SCM PID's image as a second anchor;
    // never accept an arbitrary SYSTEM process.
    const bool expectedIdentity =
        hasTrustedInstaller || _wcsicmp(tokenUser.c_str(), L"S-1-5-18") == 0 ||
        _wcsicmp(tokenUser.c_str(), kTrustedInstallerSid) == 0;
    if (!expectedServiceImage || !expectedIdentity) {
        if (error) {
            *error = L"TrustedInstaller 服务令牌身份校验失败（用户 " +
                     tokenUser + L"，镜像 " + serviceImage + L"）";
        }
        return false;
    }

    *primary = DuplicateAsPrimary(tiToken.get(), error);
    if (!*primary) return false;

    // Never stop or reconfigure Windows Modules Installer. It may be actively
    // servicing Windows Update; starting it on demand is enough to duplicate
    // the service token, and its own lifetime policy remains untouched.
    return true;
}

bool IsExistingFile(const std::wstring& path) {
    if (path.empty()) return false;
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

std::wstring AbsolutePath(const std::wstring& input,
                          const std::wstring& workingDirectory) {
    if (input.empty()) return {};
    std::wstring candidate = input;
    const bool absolute =
        (candidate.size() >= 2 && candidate[1] == L':') ||
        (candidate.size() >= 2 && candidate[0] == L'\\' &&
         candidate[1] == L'\\') ||
        (!candidate.empty() && candidate[0] == L'\\');
    if (!absolute && !workingDirectory.empty()) {
        candidate = workingDirectory;
        if (!candidate.empty() && candidate.back() != L'\\' &&
            candidate.back() != L'/') {
            candidate.push_back(L'\\');
        }
        candidate += input;
    }
    const DWORD required =
        GetFullPathNameW(candidate.c_str(), 0, nullptr, nullptr);
    if (required == 0) return {};
    std::vector<wchar_t> buffer(required + 1);
    const DWORD length = GetFullPathNameW(
        candidate.c_str(), static_cast<DWORD>(buffer.size()),
        buffer.data(), nullptr);
    if (length == 0 || length >= buffer.size()) return {};
    return std::wstring(buffer.data(), length);
}

std::wstring ResolvePathCandidate(const std::wstring& input,
                                  const std::wstring& workingDirectory) {
    const std::wstring full = AbsolutePath(input, workingDirectory);
    if (full.empty()) return {};
    const std::wstring extension = FileNameOf(full);
    const bool hasExtension =
        extension.find(L'.') != std::wstring::npos;
    if (!hasExtension && IsExistingFile(full + L".exe")) {
        return full + L".exe";
    }
    if (IsExistingFile(full)) return full;
    if (hasExtension && IsExistingFile(full + L".exe")) {
        return full + L".exe";
    }
    return {};
}

std::wstring ResolveBareExecutable(const std::wstring& token) {
    const bool hasExtension =
        FileNameOf(token).find(L'.') != std::wstring::npos;
    std::vector<wchar_t> buffer(32768);
    DWORD length = SearchPathW(
        nullptr, token.c_str(), hasExtension ? nullptr : L".exe",
        static_cast<DWORD>(buffer.size()), buffer.data(), nullptr);
    if (length > 0 && length < buffer.size()) {
        return std::wstring(buffer.data(), length);
    }
    return {};
}

bool ContainsPathSeparator(const std::wstring& value) {
    return value.find_first_of(L"\\/:") != std::wstring::npos;
}

void AddUniqueCandidate(std::vector<std::wstring>* candidates,
                        const std::wstring& candidate) {
    if (candidate.empty()) return;
    for (const auto& existing : *candidates) {
        if (_wcsicmp(existing.c_str(), candidate.c_str()) == 0) return;
    }
    candidates->push_back(candidate);
}

bool LaunchWithToken(HANDLE token, DWORD logonFlags,
                     const std::wstring& applicationName,
                     const std::wstring& commandLine,
                     const std::wstring& workingDirectory, bool setDesktop,
                     DWORD creationFlags, PROCESS_INFORMATION* process,
                     std::wstring* error, const ProcessStdio* stdio) {
    if (!EnablePrivilege(SE_IMPERSONATE_NAME, error)) return false;
    std::vector<wchar_t> mutableLine(commandLine.begin(), commandLine.end());
    mutableLine.push_back(L'\0');
    STARTUPINFOW startup{sizeof(startup)};
    if (setDesktop) startup.lpDesktop = const_cast<LPWSTR>(L"Winsta0\\Default");
    if (stdio) {
        startup.dwFlags |= STARTF_USESTDHANDLES;
        startup.hStdInput = stdio->input;
        startup.hStdOutput = stdio->output;
        startup.hStdError = stdio->error;
    }
    PROCESS_INFORMATION created{};
    if (!CreateProcessWithTokenW(
            token, logonFlags, applicationName.c_str(), mutableLine.data(),
            creationFlags | CREATE_UNICODE_ENVIRONMENT, nullptr,
            workingDirectory.c_str(), &startup, &created)) {
        if (error) {
            *error = L"以目标令牌创建进程失败：" +
                     FormatWin32Error(GetLastError());
        }
        return false;
    }
    *process = created;
    return true;
}

}  // namespace

bool ResolveCommandApplication(const std::wstring& commandLine,
                               const std::wstring& workingDirectory,
                               std::wstring* applicationName,
                               std::wstring* error) {
    if (!applicationName) return false;
    applicationName->clear();
    std::size_t begin = 0;
    while (begin < commandLine.size() &&
           (commandLine[begin] == L' ' || commandLine[begin] == L'\t')) {
        ++begin;
    }
    if (begin >= commandLine.size()) {
        if (error) *error = L"命令行为空，无法确定可执行文件";
        return false;
    }
    const std::wstring trimmed = commandLine.substr(begin);
    const bool quoted = trimmed.front() == L'"';

    int argumentCount = 0;
    LPWSTR* parsed =
        CommandLineToArgvW(trimmed.c_str(), &argumentCount);
    std::wstring token;
    if (parsed && argumentCount > 0) {
        token = parsed[0];
    }
    if (parsed) LocalFree(parsed);
    if (token.empty()) {
        if (error) *error = L"无法从命令行解析可执行文件";
        return false;
    }

    std::wstring resolved;
    if (!ContainsPathSeparator(token)) {
        resolved = ResolveBareExecutable(token);
    } else {
        resolved = ResolvePathCandidate(token, workingDirectory);
    }
    if (!resolved.empty() &&
        (quoted || !ContainsPathSeparator(token))) {
        *applicationName = std::move(resolved);
        return true;
    }
    if (quoted) {
        if (error) {
            *error = L"带引号的可执行文件不存在：" + token;
        }
        return false;
    }

    std::vector<std::wstring> candidates;
    AddUniqueCandidate(&candidates, resolved);
    for (std::size_t index = 0; index < trimmed.size(); ++index) {
        if (trimmed[index] != L' ' && trimmed[index] != L'\t') continue;
        if (index == 0) continue;
        const std::wstring prefix = trimmed.substr(0, index);
        if (prefix.find(L'"') != std::wstring::npos) break;
        AddUniqueCandidate(
            &candidates,
            ResolvePathCandidate(prefix, workingDirectory));
    }
    if (candidates.size() == 1) {
        *applicationName = std::move(candidates.front());
        return true;
    }
    if (candidates.size() > 1) {
        if (error) {
            *error =
                L"命令行中的可执行文件路径存在歧义；请为带空格的路径加双引号";
        }
        return false;
    }
    if (error) {
        *error = L"无法确定或找不到可执行文件：" + token;
    }
    return false;
}

const wchar_t* PrivilegeWireName(PrivilegeLevel level) {
    switch (level) {
        case PrivilegeLevel::Admin: return L"admin";
        case PrivilegeLevel::TrustedInstaller: return L"trustedinstaller";
        case PrivilegeLevel::Standard: return L"standard";
        case PrivilegeLevel::Guest: return L"guest";
        default: return L"admin";
    }
}

const wchar_t* PrivilegeDisplayName(PrivilegeLevel level) {
    switch (level) {
        case PrivilegeLevel::Admin: return L"管理员";
        case PrivilegeLevel::TrustedInstaller: return L"TrustedInstaller";
        case PrivilegeLevel::Standard: return L"标准用户";
        case PrivilegeLevel::Guest: return L"访客（受限）";
        default: return L"管理员";
    }
}

const wchar_t* PrivilegeDescription(PrivilegeLevel level) {
    switch (level) {
        case PrivilegeLevel::Admin:
            return L"当前提升后的管理员令牌；兼容旧的默认 run 行为";
        case PrivilegeLevel::TrustedInstaller:
            return L"第二层组件权限；仅用于需要 TrustedInstaller 所有权的系统操作";
        case PrivilegeLevel::Standard:
            return L"当前用户的非提升标准令牌；不继承管理员组";
        case PrivilegeLevel::Guest:
            return L"受限且低完整性的访客令牌；用于未知或不可信命令";
        default:
            return L"";
    }
}

bool ParsePrivilege(std::wstring_view text, PrivilegeLevel* level) {
    if (!level) return false;
    if (EqualsIgnoreCase(text, L"admin") ||
        EqualsIgnoreCase(text, L"administrator") ||
        EqualsIgnoreCase(text, L"elevated")) {
        *level = PrivilegeLevel::Admin;
        return true;
    }
    if (EqualsIgnoreCase(text, L"trustedinstaller") ||
        EqualsIgnoreCase(text, L"trusted-installer") ||
        EqualsIgnoreCase(text, L"ti")) {
        *level = PrivilegeLevel::TrustedInstaller;
        return true;
    }
    if (EqualsIgnoreCase(text, L"standard") ||
        EqualsIgnoreCase(text, L"normal") ||
        EqualsIgnoreCase(text, L"user")) {
        *level = PrivilegeLevel::Standard;
        return true;
    }
    if (EqualsIgnoreCase(text, L"guest") ||
        EqualsIgnoreCase(text, L"restricted") ||
        EqualsIgnoreCase(text, L"untrusted")) {
        *level = PrivilegeLevel::Guest;
        return true;
    }
    return false;
}

bool LaunchProcessWithPrivilege(PrivilegeLevel level,
                                const std::wstring& commandLine,
                                const std::wstring& workingDirectory,
                                PROCESS_INFORMATION* process,
                                std::wstring* error, bool visibleWindow,
                                const ProcessStdio* stdio,
                                DWORD extraCreationFlags) {
    if (!process) return false;
    *process = {};
    std::wstring applicationName;
    if (!ResolveCommandApplication(commandLine, workingDirectory,
                                   &applicationName, error)) {
        return false;
    }
    // Natural launch class: inherit the OS decision. Console-subsystem apps
    // normally get a visible console (like Win+R); GUI apps decide their own
    // window; background apps stay background. Hidden mode only suppresses a
    // console via CREATE_NO_WINDOW.
    const bool explicitConsole =
        (extraCreationFlags &
         (CREATE_NEW_CONSOLE | DETACHED_PROCESS)) != 0;
    const DWORD creationFlags =
        (visibleWindow || explicitConsole ? 0u : CREATE_NO_WINDOW) |
        extraCreationFlags;

    if (level == PrivilegeLevel::Admin) {
        std::vector<wchar_t> mutableLine(commandLine.begin(),
                                         commandLine.end());
        mutableLine.push_back(L'\0');
        STARTUPINFOW startup{sizeof(startup)};
        if (stdio) {
            startup.dwFlags |= STARTF_USESTDHANDLES;
            startup.hStdInput = stdio->input;
            startup.hStdOutput = stdio->output;
            startup.hStdError = stdio->error;
        }
        if (!CreateProcessW(
                applicationName.c_str(), mutableLine.data(), nullptr,
                nullptr,
                stdio != nullptr,
                creationFlags | CREATE_UNICODE_ENVIRONMENT, nullptr,
                workingDirectory.c_str(), &startup, process)) {
            if (error) {
                *error = L"创建管理员进程失败：" +
                         FormatWin32Error(GetLastError());
            }
            return false;
        }
        return true;
    }

    HANDLE rawToken = nullptr;
    DWORD logonFlags = 0;
    bool setDesktop = false;
    if (level == PrivilegeLevel::Standard) {
        rawToken = AcquireStandardToken(error);
        logonFlags = 0;
        setDesktop = visibleWindow;
    } else if (level == PrivilegeLevel::Guest) {
        rawToken = AcquireGuestToken(error);
        logonFlags = 0;
        setDesktop = visibleWindow;
    } else {
        if (!AcquireTrustedInstallerToken(&rawToken, error)) return false;
        logonFlags = LOGON_WITH_PROFILE;
        setDesktop = visibleWindow;
    }
    if (!rawToken) return false;
    UniqueHandle token(rawToken);
    return LaunchWithToken(token.get(), logonFlags, applicationName,
                           commandLine, workingDirectory, setDesktop,
                           creationFlags, process, error, stdio);
}

}  // namespace zb
