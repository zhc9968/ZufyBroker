#pragma once

#include <windows.h>

#include <string>

namespace zb {

std::wstring LoadToken();
bool GenerateAndStoreToken(std::wstring* token, std::wstring* error = nullptr);
bool BuildPipeSecurityDescriptor(PSECURITY_DESCRIPTOR* descriptor,
                                 std::wstring* error = nullptr,
                                 bool enforceLowIntegrity = true);
std::wstring ProcessImagePath(DWORD pid);
std::wstring CanonicalPath(std::wstring path);
bool SameExecutablePath(const std::wstring& left, const std::wstring& right);

}  // namespace zb
