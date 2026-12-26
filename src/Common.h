#pragma once

#include <windows.h>

#include <cstdint>
#include <string>
#include <string_view>

namespace zb {

inline constexpr wchar_t kBrokerVersion[] = L"2.8.0";

std::wstring FormatWin32Error(DWORD error);
std::wstring GetModulePath();
std::wstring FileNameOf(std::wstring_view path);
std::wstring CurrentTimeText();
std::string WideToUtf8(const std::wstring& text);
std::wstring Utf8ToWide(const std::string& bytes);
std::wstring JsonEscape(std::wstring_view text);
std::wstring SanitizeOneLine(std::wstring text);
bool IsElevated();
std::wstring GetCurrentUserSid();

}  // namespace zb
