#include "SystemInfo.h"

#include "Common.h"

#include <windows.h>
#include <winternl.h>

#include <array>
#include <string>
#include <vector>

namespace zb {
namespace {

std::wstring ReadRegistryString(HKEY root, const wchar_t* subkey,
                                const wchar_t* name) {
    DWORD type = 0;
    DWORD bytes = 0;
    if (RegGetValueW(root, subkey, name, RRF_RT_REG_SZ, &type, nullptr,
                     &bytes) != ERROR_SUCCESS ||
        bytes < sizeof(wchar_t)) {
        return {};
    }
    std::vector<wchar_t> buffer(bytes / sizeof(wchar_t));
    if (RegGetValueW(root, subkey, name, RRF_RT_REG_SZ, &type, buffer.data(),
                     &bytes) != ERROR_SUCCESS) {
        return {};
    }
    return buffer.data();
}

DWORD ReadRegistryDword(HKEY root, const wchar_t* subkey,
                        const wchar_t* name) {
    DWORD value = 0;
    DWORD bytes = sizeof(value);
    if (RegGetValueW(root, subkey, name, RRF_RT_REG_DWORD, nullptr, &value,
                     &bytes) != ERROR_SUCCESS) {
        return 0;
    }
    return value;
}

std::wstring MachineArchitecture(USHORT machine) {
    switch (machine) {
        case IMAGE_FILE_MACHINE_AMD64: return L"x64";
        case IMAGE_FILE_MACHINE_ARM64: return L"arm64";
        case IMAGE_FILE_MACHINE_ARM: return L"arm";
        case IMAGE_FILE_MACHINE_I386: return L"x86";
        case IMAGE_FILE_MACHINE_IA64: return L"ia64";
        default: return L"unknown";
    }
}

std::wstring ArchitectureNames() {
    using IsWow64Process2Fn = BOOL(WINAPI*)(HANDLE, USHORT*, USHORT*);
    HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    const auto query = kernel ? reinterpret_cast<IsWow64Process2Fn>(
                                    GetProcAddress(kernel,
                                                   "IsWow64Process2"))
                              : nullptr;
    USHORT processMachine = IMAGE_FILE_MACHINE_UNKNOWN;
    USHORT nativeMachine = IMAGE_FILE_MACHINE_UNKNOWN;
    if (query &&
        query(GetCurrentProcess(), &processMachine, &nativeMachine)) {
        return MachineArchitecture(
                   nativeMachine == IMAGE_FILE_MACHINE_UNKNOWN
                       ? processMachine
                       : nativeMachine) +
               L"|" +
               MachineArchitecture(
                   processMachine == IMAGE_FILE_MACHINE_UNKNOWN
                       ? nativeMachine
                       : processMachine);
    }
    SYSTEM_INFO info{};
    GetNativeSystemInfo(&info);
    const wchar_t* name = L"unknown";
    switch (info.wProcessorArchitecture) {
        case PROCESSOR_ARCHITECTURE_AMD64: name = L"x64"; break;
        case PROCESSOR_ARCHITECTURE_ARM64: name = L"arm64"; break;
        case PROCESSOR_ARCHITECTURE_ARM: name = L"arm"; break;
        case PROCESSOR_ARCHITECTURE_INTEL: name = L"x86"; break;
        case PROCESSOR_ARCHITECTURE_IA64: name = L"ia64"; break;
        default: break;
    }
    return std::wstring(name) + L"|" + name;
}

std::wstring IntegrityLevelFromToken() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return L"unknown";
    }
    DWORD bytes = 0;
    GetTokenInformation(token, TokenIntegrityLevel, nullptr, 0, &bytes);
    std::vector<unsigned char> buffer(bytes);
    if (bytes == 0 ||
        !GetTokenInformation(token, TokenIntegrityLevel, buffer.data(), bytes,
                             &bytes)) {
        CloseHandle(token);
        return L"unknown";
    }
    CloseHandle(token);
    const auto* label =
        reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(buffer.data());
    const UCHAR count = *GetSidSubAuthorityCount(label->Label.Sid);
    const DWORD rid =
        count == 0
            ? 0
            : *GetSidSubAuthority(label->Label.Sid,
                                  static_cast<DWORD>(count - 1));
    switch (rid) {
        case SECURITY_MANDATORY_UNTRUSTED_RID: return L"untrusted";
        case SECURITY_MANDATORY_LOW_RID: return L"low";
        case SECURITY_MANDATORY_MEDIUM_RID: return L"medium";
        case SECURITY_MANDATORY_MEDIUM_PLUS_RID: return L"mediumPlus";
        case SECURITY_MANDATORY_HIGH_RID: return L"high";
        case SECURITY_MANDATORY_SYSTEM_RID: return L"system";
        case SECURITY_MANDATORY_PROTECTED_PROCESS_RID: return L"protected";
        default: return L"unknown";
    }
}

std::wstring ExistingFile(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES ||
        (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return {};
    }
    return path;
}

std::wstring JoinPath(const std::wstring& root, const wchar_t* suffix) {
    if (root.empty()) return {};
    if (root.back() == L'\\' || root.back() == L'/') {
        return root + suffix;
    }
    return root + L"\\" + suffix;
}

}  // namespace

SystemSnapshot CaptureSystemSnapshot() {
    SystemSnapshot snapshot;
    snapshot.capturedAt = CurrentTimeText();

    using RtlGetVersionFn = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    const auto rtlGetVersion = ntdll
                                   ? reinterpret_cast<RtlGetVersionFn>(
                                         GetProcAddress(ntdll,
                                                        "RtlGetVersion"))
                                   : nullptr;
    RTL_OSVERSIONINFOW version{};
    version.dwOSVersionInfoSize = sizeof(version);
    if (rtlGetVersion && rtlGetVersion(&version) >= 0) {
        snapshot.majorVersion = version.dwMajorVersion;
        snapshot.minorVersion = version.dwMinorVersion;
        snapshot.buildNumber = version.dwBuildNumber;
    }
    constexpr wchar_t kVersionKey[] =
        L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
    snapshot.updateBuildRevision =
        ReadRegistryDword(HKEY_LOCAL_MACHINE, kVersionKey, L"UBR");
    snapshot.installationType =
        ReadRegistryString(HKEY_LOCAL_MACHINE, kVersionKey,
                           L"InstallationType");
    const bool server =
        _wcsicmp(snapshot.installationType.c_str(), L"Server") == 0 ||
        _wcsicmp(snapshot.installationType.c_str(), L"Server Core") == 0;
    if (server) {
        snapshot.osName = L"Windows Server";
    } else if (snapshot.buildNumber >= 22000) {
        snapshot.osName = L"Windows 11";
    } else {
        snapshot.osName = L"Windows 10";
    }
    snapshot.osVersion =
        std::to_wstring(snapshot.majorVersion) + L"." +
        std::to_wstring(snapshot.minorVersion) + L"." +
        std::to_wstring(snapshot.buildNumber);

    const std::wstring architectures = ArchitectureNames();
    const std::size_t separator = architectures.find(L'|');
    if (separator == std::wstring::npos) {
        snapshot.architecture = architectures;
        snapshot.processArchitecture = architectures;
    } else {
        snapshot.architecture = architectures.substr(0, separator);
        snapshot.processArchitecture = architectures.substr(separator + 1);
    }

    DWORD session = 0;
    if (ProcessIdToSessionId(GetCurrentProcessId(), &session)) {
        snapshot.sessionId = session;
    }
    snapshot.elevated = IsElevated();
    snapshot.integrityLevel = IntegrityLevelFromToken();
    snapshot.userSid = GetCurrentUserSid();

    std::array<wchar_t, 32768> buffer{};
    UINT length = GetWindowsDirectoryW(buffer.data(),
                                       static_cast<UINT>(buffer.size()));
    if (length > 0 && length < buffer.size()) {
        snapshot.windowsDirectory.assign(buffer.data(), length);
    }
    length = GetSystemDirectoryW(buffer.data(),
                                 static_cast<UINT>(buffer.size()));
    if (length > 0 && length < buffer.size()) {
        snapshot.systemDirectory.assign(buffer.data(), length);
    }
    length = GetTempPathW(static_cast<DWORD>(buffer.size()), buffer.data());
    if (length > 0 && length < buffer.size()) {
        snapshot.tempDirectory.assign(buffer.data(), length);
        while (!snapshot.tempDirectory.empty() &&
               (snapshot.tempDirectory.back() == L'\\' ||
                snapshot.tempDirectory.back() == L'/')) {
            snapshot.tempDirectory.pop_back();
        }
    }
    length = GetEnvironmentVariableW(L"SystemDrive", buffer.data(),
                                     static_cast<DWORD>(buffer.size()));
    if (length > 0 && length < buffer.size()) {
        snapshot.systemDrive.assign(buffer.data(), length);
    } else if (snapshot.windowsDirectory.size() >= 2 &&
               snapshot.windowsDirectory[1] == L':') {
        snapshot.systemDrive = snapshot.windowsDirectory.substr(0, 2);
    }

    SYSTEM_INFO systemInfo{};
    GetNativeSystemInfo(&systemInfo);
    snapshot.logicalProcessors = systemInfo.dwNumberOfProcessors;
    snapshot.pageSizeBytes = systemInfo.dwPageSize;
    MEMORYSTATUSEX memory{sizeof(memory)};
    if (GlobalMemoryStatusEx(&memory)) {
        snapshot.totalPhysicalMemoryBytes = memory.ullTotalPhys;
        snapshot.availablePhysicalMemoryBytes = memory.ullAvailPhys;
    }
    if (!snapshot.systemDrive.empty()) {
        const std::wstring root = snapshot.systemDrive + L"\\";
        ULARGE_INTEGER available{};
        if (GetDiskFreeSpaceExW(root.c_str(), &available, nullptr, nullptr)) {
            snapshot.systemDriveFreeBytes = available.QuadPart;
        }
    }

    snapshot.ansiCodePage = GetACP();
    snapshot.oemCodePage = GetOEMCP();
    snapshot.userLocaleId = GetUserDefaultLCID();
    snapshot.uiLanguageId = GetUserDefaultUILanguage();

    snapshot.cmdPath = ExistingFile(JoinPath(
        snapshot.systemDirectory, L"cmd.exe"));
    snapshot.windowsPowerShellPath = ExistingFile(JoinPath(
        snapshot.systemDirectory,
        L"WindowsPowerShell\\v1.0\\powershell.exe"));
    std::array<wchar_t, 32768> programFiles{};
    length = GetEnvironmentVariableW(L"ProgramFiles", programFiles.data(),
                                     static_cast<DWORD>(programFiles.size()));
    if (length > 0 && length < programFiles.size()) {
        snapshot.powerShellCorePath = ExistingFile(
            JoinPath(std::wstring(programFiles.data(), length),
                     L"PowerShell\\7\\pwsh.exe"));
    }
    return snapshot;
}

json::Value SystemSnapshotToJson(const SystemSnapshot& snapshot) {
    json::Value root = json::Value::MakeObject();
    root.Set(L"capturedAt", json::Value::MakeString(snapshot.capturedAt));

    json::Value os = json::Value::MakeObject();
    os.Set(L"name", json::Value::MakeString(snapshot.osName));
    os.Set(L"version", json::Value::MakeString(snapshot.osVersion));
    os.Set(L"installationType",
           json::Value::MakeString(snapshot.installationType));
    os.Set(L"majorVersion",
           json::Value::MakeNumber(std::to_wstring(snapshot.majorVersion)));
    os.Set(L"minorVersion",
           json::Value::MakeNumber(std::to_wstring(snapshot.minorVersion)));
    os.Set(L"build", json::Value::MakeNumber(
                         std::to_wstring(snapshot.buildNumber)));
    os.Set(L"updateBuildRevision",
           json::Value::MakeNumber(
               std::to_wstring(snapshot.updateBuildRevision)));
    os.Set(L"architecture",
           json::Value::MakeString(snapshot.architecture));
    os.Set(L"processArchitecture",
           json::Value::MakeString(snapshot.processArchitecture));
    root.Set(L"os", std::move(os));

    json::Value process = json::Value::MakeObject();
    process.Set(L"sessionId", json::Value::MakeNumber(
                                  std::to_wstring(snapshot.sessionId)));
    process.Set(L"elevated",
                json::Value::MakeBool(snapshot.elevated));
    process.Set(L"integrityLevel",
                json::Value::MakeString(snapshot.integrityLevel));
    process.Set(L"userSid", json::Value::MakeString(snapshot.userSid));
    root.Set(L"process", std::move(process));

    json::Value paths = json::Value::MakeObject();
    paths.Set(L"windowsDirectory",
              json::Value::MakeString(snapshot.windowsDirectory));
    paths.Set(L"systemDirectory",
              json::Value::MakeString(snapshot.systemDirectory));
    paths.Set(L"systemDrive",
              json::Value::MakeString(snapshot.systemDrive));
    paths.Set(L"tempDirectory",
              json::Value::MakeString(snapshot.tempDirectory));
    root.Set(L"paths", std::move(paths));

    json::Value hardware = json::Value::MakeObject();
    hardware.Set(
        L"logicalProcessors",
        json::Value::MakeNumber(std::to_wstring(snapshot.logicalProcessors)));
    hardware.Set(
        L"pageSizeBytes",
        json::Value::MakeNumber(std::to_wstring(snapshot.pageSizeBytes)));
    hardware.Set(
        L"totalPhysicalMemoryBytes",
        json::Value::MakeNumber(
            std::to_wstring(snapshot.totalPhysicalMemoryBytes)));
    hardware.Set(
        L"availablePhysicalMemoryBytes",
        json::Value::MakeNumber(
            std::to_wstring(snapshot.availablePhysicalMemoryBytes)));
    hardware.Set(
        L"systemDriveFreeBytes",
        json::Value::MakeNumber(
            std::to_wstring(snapshot.systemDriveFreeBytes)));
    root.Set(L"hardware", std::move(hardware));

    json::Value locale = json::Value::MakeObject();
    locale.Set(L"ansiCodePage",
               json::Value::MakeNumber(
                   std::to_wstring(snapshot.ansiCodePage)));
    locale.Set(L"oemCodePage",
               json::Value::MakeNumber(std::to_wstring(snapshot.oemCodePage)));
    locale.Set(L"userLocaleId",
               json::Value::MakeNumber(std::to_wstring(snapshot.userLocaleId)));
    locale.Set(
        L"uiLanguageId",
        json::Value::MakeNumber(std::to_wstring(snapshot.uiLanguageId)));
    root.Set(L"locale", std::move(locale));

    json::Value tools = json::Value::MakeObject();
    tools.Set(L"cmd", json::Value::MakeString(snapshot.cmdPath));
    tools.Set(L"windowsPowerShell",
              json::Value::MakeString(snapshot.windowsPowerShellPath));
    tools.Set(L"powerShellCore",
              json::Value::MakeString(snapshot.powerShellCorePath));
    root.Set(L"tools", std::move(tools));
    return root;
}

std::wstring SystemSnapshotJson() {
    return json::Stringify(SystemSnapshotToJson(CaptureSystemSnapshot()));
}

}  // namespace zb
