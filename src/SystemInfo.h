#pragma once

#include "MiniJson.h"

#include <cstdint>
#include <string>

namespace zb {

struct SystemSnapshot {
    std::wstring capturedAt;
    std::wstring osName;
    std::wstring osVersion;
    std::wstring installationType;
    std::uint32_t majorVersion = 0;
    std::uint32_t minorVersion = 0;
    std::uint32_t buildNumber = 0;
    std::uint32_t updateBuildRevision = 0;
    std::wstring architecture;
    std::wstring processArchitecture;
    std::uint32_t sessionId = 0;
    bool elevated = false;
    std::wstring integrityLevel;
    std::wstring userSid;
    std::wstring windowsDirectory;
    std::wstring systemDirectory;
    std::wstring systemDrive;
    std::wstring tempDirectory;
    std::uint32_t logicalProcessors = 0;
    std::uint32_t pageSizeBytes = 0;
    std::uint64_t totalPhysicalMemoryBytes = 0;
    std::uint64_t availablePhysicalMemoryBytes = 0;
    std::uint64_t systemDriveFreeBytes = 0;
    std::uint32_t ansiCodePage = 0;
    std::uint32_t oemCodePage = 0;
    std::uint32_t userLocaleId = 0;
    std::uint32_t uiLanguageId = 0;
    std::wstring cmdPath;
    std::wstring windowsPowerShellPath;
    std::wstring powerShellCorePath;
};

SystemSnapshot CaptureSystemSnapshot();
json::Value SystemSnapshotToJson(const SystemSnapshot& snapshot);
std::wstring SystemSnapshotJson();

}  // namespace zb
