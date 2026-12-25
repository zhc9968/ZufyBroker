// 本文件**不使用 PCH、不包含任何 ZufyUI 头**（见 AGENTS.md §2）。
#include "platform/ShellActions.h"

#include "platform/PathUtil.h"

#include <shellapi.h>
#include <shlobj.h>

#include <cstdio>
#include <cwchar>

namespace ze::platform {

bool OpenPath(const std::wstring& path) {
    if (path.empty()) return false;

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"open";
    sei.lpFile = StripExtendedPath(path).c_str();
    sei.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&sei) != FALSE;
}

bool OpenWith(const std::wstring& path) {
    SHELLEXECUTEINFOW sei{ sizeof(sei) };
    sei.fMask = SEE_MASK_INVOKEIDLIST;
    sei.lpVerb = L"openas";
    sei.lpFile = path.c_str();
    sei.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&sei) != FALSE;
}

bool ShowProperties(const std::wstring& path) {
    if (path.empty()) return false;

    std::wstring plain = StripExtendedPath(path);
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_INVOKEIDLIST;
    sei.lpVerb = L"properties";
    sei.lpFile = plain.c_str();
    sei.nShow = SW_SHOW;
    return ShellExecuteExW(&sei) != FALSE;
}

HICON GetShellIconForPath(const std::wstring& path, bool large) {
    SHFILEINFOW sfi{};
    const UINT flags = SHGFI_ICON | (large ? SHGFI_LARGEICON : SHGFI_SMALLICON);
    if (SHGetFileInfoW(path.c_str(), 0, &sfi, sizeof(sfi), flags) == 0) return nullptr;
    return sfi.hIcon;
}
HICON LoadAppIcon(int cx, int cy) {
    HICON icon = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr),
                                               MAKEINTRESOURCEW(101), IMAGE_ICON, cx, cy, 0));
    if (icon) return icon;
    return LoadIconW(nullptr, IDI_APPLICATION);
}
bool RelaunchElevated() {
    wchar_t exe[MAX_PATH]{};
    if (GetModuleFileNameW(nullptr, exe, MAX_PATH) == 0) return false;

    // 把原始命令行参数一起带过去（否则 --selftest / 初始路径会丢）
    std::wstring params;
    int argc = 0;
    if (LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
        for (int i = 1; i < argc; ++i) {
            if (!params.empty()) params.push_back(L' ');
            params.push_back(L'"');
            params += argv[i];
            params.push_back(L'"');
        }
        LocalFree(argv);
    }

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.lpVerb = L"runas";
    sei.lpFile = exe;
    sei.lpParameters = params.empty() ? nullptr : params.c_str();
    sei.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&sei) != FALSE;
}

std::vector<DriveInfo> LogicalDrives() {
    std::vector<DriveInfo> out;

    wchar_t buf[512]{};
    const DWORD n = GetLogicalDriveStringsW(ARRAYSIZE(buf) - 1, buf);
    if (n == 0) return out;

    for (const wchar_t* p = buf; *p != L'\0'; p += wcslen(p) + 1) {
        std::wstring root(p);
        const UINT type = GetDriveTypeW(root.c_str());

        // 跳过光驱/未插入介质的驱动器（P0 只列确定可用的）
        if (type == DRIVE_NO_ROOT_DIR || type == DRIVE_CDROM || type == DRIVE_UNKNOWN)
            continue;

        DriveInfo d;
        d.root = root;
        d.type = type;

        wchar_t label[MAX_PATH]{};
        wchar_t fsName[MAX_PATH]{};
        if (GetVolumeInformationW(root.c_str(), label, MAX_PATH,
                                  nullptr, nullptr, nullptr, fsName, MAX_PATH)) {
            d.label = label;
            d.fsType = fsName;
        }

        // 容量（"此电脑"页面的进度条要用）
        ULARGE_INTEGER freeToCaller{}, total{}, freeTotal{};
        if (GetDiskFreeSpaceExW(root.c_str(), &freeToCaller, &total, &freeTotal)) {
            d.totalBytes = total.QuadPart;
            d.freeBytes = freeTotal.QuadPart;
            d.ready = true;
        }

        // 去掉尾部反斜杠，取 "C:" 形式
        std::wstring letter = root;
        while (!letter.empty() && (letter.back() == L'\\' || letter.back() == L'/'))
            letter.pop_back();

        std::wstring kind;
        switch (type) {
        case DRIVE_FIXED:      kind = L"本地磁盘"; break;
        case DRIVE_REMOVABLE:  kind = L"可移动磁盘"; break;
        case DRIVE_REMOTE:     kind = L"网络驱动器"; break;
        case DRIVE_RAMDISK:    kind = L"内存盘"; break;
        default:               kind = L"驱动器"; break;
        }

        std::wstring display = kind + L" (" + letter + L")";
        if (!d.label.empty()) display = d.label + L" (" + letter + L")";
        d.display = display;

        out.push_back(std::move(d));
    }
    return out;
}

} // namespace ze::platform
