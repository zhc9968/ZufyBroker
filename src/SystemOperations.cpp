#include "SystemOperations.h"

#include "Common.h"
#include "Security.h"
#include "SystemInfo.h"

#include <windows.h>
#include <tlhelp32.h>
#include <winsvc.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace zb {
namespace {

constexpr std::size_t kMaxOperationResultCharacters = 20000;
constexpr std::size_t kMaxHelperInputBytes = 64u * 1024u;

struct ScHandle {
    SC_HANDLE value = nullptr;
    ~ScHandle() {
        if (value) CloseServiceHandle(value);
    }
};

bool EqualsIgnoreCase(std::wstring_view left, std::wstring_view right) {
    return left.size() == right.size() &&
           _wcsnicmp(left.data(), right.data(), left.size()) == 0;
}

bool ContainsIgnoreCase(std::wstring_view haystack,
                        std::wstring_view needle) {
    if (needle.empty()) return true;
    if (needle.size() > haystack.size()) return false;
    for (std::size_t offset = 0; offset + needle.size() <= haystack.size();
         ++offset) {
        if (_wcsnicmp(haystack.data() + offset, needle.data(),
                      needle.size()) == 0) {
            return true;
        }
    }
    return false;
}

bool HasOnlyKeys(const json::Value& object,
                 std::initializer_list<const wchar_t*> allowed,
                 std::wstring* unexpected) {
    for (const auto& entry : object.object) {
        bool found = false;
        for (const wchar_t* key : allowed) {
            if (entry.first == key) {
                found = true;
                break;
            }
        }
        if (!found) {
            if (unexpected) *unexpected = entry.first;
            return false;
        }
    }
    return true;
}

bool ReadStringParameter(const json::Value& params, const wchar_t* key,
                         bool required, std::size_t maximum,
                         std::wstring* value, std::wstring* error) {
    value->clear();
    const json::Value* item = params.Find(key);
    if (!item) {
        if (!required) return true;
        if (error) *error = std::wstring(L"缺少参数：") + key;
        return false;
    }
    if (!item->IsString()) {
        if (error) *error = std::wstring(L"参数必须是字符串：") + key;
        return false;
    }
    if (item->scalar.size() > maximum) {
        if (error) *error = std::wstring(L"参数过长：") + key;
        return false;
    }
    if (required && item->scalar.empty()) {
        if (error) *error = std::wstring(L"参数不能为空：") + key;
        return false;
    }
    if (item->scalar.find(L'\0') != std::wstring::npos) {
        if (error) *error = std::wstring(L"参数包含 NUL：") + key;
        return false;
    }
    *value = item->scalar;
    return true;
}

bool ReadOptionalBool(const json::Value& params, const wchar_t* key,
                      bool fallback, bool* value, std::wstring* error) {
    const json::Value* item = params.Find(key);
    if (!item) {
        *value = fallback;
        return true;
    }
    if (!item->IsBool()) {
        if (error) *error = std::wstring(L"参数必须是布尔值：") + key;
        return false;
    }
    *value = item->boolean;
    return true;
}

std::wstring ResolveFullPath(const std::wstring& input) {
    if (input.empty()) return {};
    const DWORD required =
        GetFullPathNameW(input.c_str(), 0, nullptr, nullptr);
    if (required == 0) return input;
    std::vector<wchar_t> buffer(required + 1);
    const DWORD length =
        GetFullPathNameW(input.c_str(), static_cast<DWORD>(buffer.size()),
                         buffer.data(), nullptr);
    if (length == 0 || length >= buffer.size()) return input;
    return std::wstring(buffer.data(), length);
}

bool FileTimeToIso8601(const FILETIME& fileTime, std::wstring* text) {
    SYSTEMTIME systemTime{};
    if (!FileTimeToSystemTime(&fileTime, &systemTime)) return false;
    wchar_t buffer[32]{};
    swprintf_s(buffer, L"%04u-%02u-%02uT%02u:%02u:%02u.%03uZ",
               systemTime.wYear, systemTime.wMonth, systemTime.wDay,
               systemTime.wHour, systemTime.wMinute, systemTime.wSecond,
               systemTime.wMilliseconds);
    *text = buffer;
    return true;
}

json::Value ErrorObject(const std::wstring& code, const std::wstring& message) {
    json::Value object = json::Value::MakeObject();
    object.Set(L"ok", json::Value::MakeBool(false));
    object.Set(L"code", json::Value::MakeString(code));
    object.Set(L"message", json::Value::MakeString(message));
    return object;
}

json::Value SuccessObject(const std::wstring& message, json::Value data) {
    json::Value object = json::Value::MakeObject();
    object.Set(L"ok", json::Value::MakeBool(true));
    object.Set(L"code", json::Value::MakeString(L"OK"));
    object.Set(L"message", json::Value::MakeString(message));
    object.Set(L"data", std::move(data));
    return object;
}

std::wstring StringifyBounded(json::Value data) {
    std::wstring text = json::Stringify(data);
    if (text.size() > kMaxOperationResultCharacters) {
        json::Value limited = json::Value::MakeObject();
        limited.Set(L"truncated", json::Value::MakeBool(true));
        limited.Set(L"reason",
                    json::Value::MakeString(L"operation result exceeded limit"));
        return json::Stringify(limited);
    }
    return text;
}

std::vector<SystemOperationSpec> BuildSpecs() {
    return {
        {L"environment.get", L"获取系统环境",
         L"返回 Windows 版本、架构、完整性级别、会话、内存、代码页与可用 shell 路径。",
         SystemOperationRisk::ReadOnly,
         LR"JSON({"type":"object","properties":{},"additionalProperties":false})JSON"},
        {L"process.list", L"列出进程",
         L"返回有界的进程快照，可按映像名子串过滤；只读。",
         SystemOperationRisk::ReadOnly,
         LR"JSON({"type":"object","properties":{"nameContains":{"type":"string","maxLength":128},"limit":{"type":"integer","minimum":1,"maximum":500,"default":200}},"additionalProperties":false})JSON"},
        {L"process.get", L"查询进程",
         L"按 PID 查询进程是否存在、会话和映像路径；只读。",
         SystemOperationRisk::ReadOnly,
         LR"JSON({"type":"object","properties":{"pid":{"type":"integer","minimum":1,"maximum":4294967295}},"required":["pid"],"additionalProperties":false})JSON"},
        {L"service.query", L"查询 Windows 服务",
         L"通过 SCM 查询服务状态、启动类型与进程 PID；绝不停止或重配服务。",
         SystemOperationRisk::ReadOnly,
         LR"JSON({"type":"object","properties":{"name":{"type":"string","minLength":1,"maxLength":256}},"required":["name"],"additionalProperties":false})JSON"},
        {L"filesystem.stat", L"查询文件元数据",
         L"返回路径是否存在、类型、大小、时间戳与属性；只读。",
         SystemOperationRisk::ReadOnly,
         LR"JSON({"type":"object","properties":{"path":{"type":"string","minLength":1,"maxLength":32767}},"required":["path"],"additionalProperties":false})JSON"},
        {L"filesystem.create_directory", L"创建目录",
         L"创建单个目录，或显式 recursive=true 递归创建；不覆盖已有文件。",
         SystemOperationRisk::Mutating,
         LR"JSON({"type":"object","properties":{"path":{"type":"string","minLength":1,"maxLength":32767},"recursive":{"type":"boolean","default":false}},"required":["path"],"additionalProperties":false})JSON"},
    };
}

bool ExecuteEnvironment(json::Value* data, std::wstring* code,
                        std::wstring* error) {
    if (code) code->clear();
    if (error) error->clear();
    *data = SystemSnapshotToJson(CaptureSystemSnapshot());
    return true;
}

bool ExecuteProcessList(const json::Value& params, json::Value* data,
                        std::wstring* code, std::wstring* error) {
    std::wstring nameContains;
    if (!ReadStringParameter(params, L"nameContains", false, 128,
                             &nameContains, error)) {
        *code = L"INVALID_OPERATION_PARAMETERS";
        return false;
    }
    std::uint64_t limit = 200;
    if (const json::Value* value = params.Find(L"limit")) {
        if (!json::TryUnsignedInteger(*value, &limit) || limit == 0 ||
            limit > 500) {
            if (error) *error = L"limit 必须在 1..500 之间";
            *code = L"INVALID_OPERATION_PARAMETERS";
            return false;
        }
    }

    HANDLE rawSnapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (rawSnapshot == INVALID_HANDLE_VALUE) {
        *code = L"PROCESS_SNAPSHOT_FAILED";
        if (error) *error = L"创建进程快照失败";
        return false;
    }
    struct SnapshotGuard {
        HANDLE handle;
        ~SnapshotGuard() { CloseHandle(handle); }
    } guard{rawSnapshot};

    json::Value processes = json::Value::MakeArray();
    std::size_t matched = 0;
    PROCESSENTRY32W entry{sizeof(entry)};
    if (Process32FirstW(rawSnapshot, &entry)) {
        do {
            const std::wstring name = entry.szExeFile;
            if (!nameContains.empty() &&
                !ContainsIgnoreCase(name, nameContains)) {
                continue;
            }
            ++matched;
            if (processes.array.size() >= limit) continue;
            json::Value item = json::Value::MakeObject();
            item.Set(L"pid", json::Value::MakeNumber(
                                 std::to_wstring(entry.th32ProcessID)));
            item.Set(L"parentPid",
                     json::Value::MakeNumber(
                         std::to_wstring(entry.th32ParentProcessID)));
            item.Set(L"name", json::Value::MakeString(name));
            DWORD session = 0;
            if (ProcessIdToSessionId(entry.th32ProcessID, &session)) {
                item.Set(L"sessionId", json::Value::MakeNumber(
                                           std::to_wstring(session)));
            }
            const std::wstring image = ProcessImagePath(entry.th32ProcessID);
            if (!image.empty()) {
                item.Set(L"imagePath", json::Value::MakeString(image));
            }
            processes.Push(std::move(item));
        } while (Process32NextW(rawSnapshot, &entry));
    }

    json::Value root = json::Value::MakeObject();
    root.Set(L"matched", json::Value::MakeNumber(std::to_wstring(matched)));
    bool truncated = matched > processes.array.size();
    while (json::Stringify(processes).size() + 256 >
               kMaxOperationResultCharacters &&
           !processes.array.empty()) {
        processes.array.pop_back();
        truncated = true;
    }
    root.Set(L"returned",
             json::Value::MakeNumber(
                 std::to_wstring(processes.array.size())));
    root.Set(L"truncated", json::Value::MakeBool(truncated));
    root.Set(L"processes", std::move(processes));
    *data = std::move(root);
    return true;
}

bool ExecuteProcessGet(const json::Value& params, json::Value* data,
                       std::wstring* code, std::wstring* error) {
    std::uint64_t pid = 0;
    const json::Value* value = params.Find(L"pid");
    if (!value || !json::TryUnsignedInteger(*value, &pid) || pid == 0 ||
        pid > 0xFFFFFFFFull) {
        *code = L"INVALID_OPERATION_PARAMETERS";
        if (error) *error = L"pid 必须是 1..4294967295";
        return false;
    }
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                                 static_cast<DWORD>(pid));
    if (!process) {
        const DWORD openError = GetLastError();
        *code = openError == ERROR_INVALID_PARAMETER
                    ? L"PROCESS_NOT_FOUND"
                    : L"PROCESS_OPEN_FAILED";
        if (error) {
            *error = L"打开进程失败：" + FormatWin32Error(openError);
        }
        return false;
    }
    struct ProcessGuard {
        HANDLE handle;
        ~ProcessGuard() { CloseHandle(handle); }
    } guard{process};
    DWORD exitCode = STILL_ACTIVE;
    const bool alive =
        GetExitCodeProcess(process, &exitCode) && exitCode == STILL_ACTIVE;
    DWORD session = 0;
    const bool hasSession =
        ProcessIdToSessionId(static_cast<DWORD>(pid), &session) != FALSE;
    json::Value root = json::Value::MakeObject();
    root.Set(L"pid", json::Value::MakeNumber(std::to_wstring(pid)));
    root.Set(L"alive", json::Value::MakeBool(alive));
    if (hasSession) {
        root.Set(L"sessionId",
                 json::Value::MakeNumber(std::to_wstring(session)));
    }
    const std::wstring image =
        ProcessImagePath(static_cast<DWORD>(pid));
    root.Set(L"imagePath", json::Value::MakeString(image));
    *data = std::move(root);
    return true;
}

std::wstring ServiceStateName(DWORD state) {
    switch (state) {
        case SERVICE_STOPPED: return L"stopped";
        case SERVICE_START_PENDING: return L"startPending";
        case SERVICE_STOP_PENDING: return L"stopPending";
        case SERVICE_RUNNING: return L"running";
        case SERVICE_CONTINUE_PENDING: return L"continuePending";
        case SERVICE_PAUSE_PENDING: return L"pausePending";
        case SERVICE_PAUSED: return L"paused";
        default: return L"unknown";
    }
}

std::wstring ServiceStartTypeName(DWORD startType) {
    switch (startType) {
        case SERVICE_BOOT_START: return L"boot";
        case SERVICE_SYSTEM_START: return L"system";
        case SERVICE_AUTO_START: return L"automatic";
        case SERVICE_DEMAND_START: return L"manual";
        case SERVICE_DISABLED: return L"disabled";
        default: return L"unknown";
    }
}

bool ExecuteServiceQuery(const json::Value& params, json::Value* data,
                         std::wstring* code, std::wstring* error) {
    std::wstring name;
    if (!ReadStringParameter(params, L"name", true, 256, &name, error)) {
        *code = L"INVALID_OPERATION_PARAMETERS";
        return false;
    }
    ScHandle scm{OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT)};
    if (!scm.value) {
        *code = L"SCM_OPEN_FAILED";
        if (error) *error = L"连接服务控制管理器失败";
        return false;
    }
    ScHandle service{OpenServiceW(
        scm.value, name.c_str(), SERVICE_QUERY_STATUS | SERVICE_QUERY_CONFIG)};
    if (!service.value) {
        const DWORD openError = GetLastError();
        *code = openError == ERROR_SERVICE_DOES_NOT_EXIST
                    ? L"SERVICE_NOT_FOUND"
                    : L"SERVICE_OPEN_FAILED";
        if (error) {
            *error = L"打开服务失败：" + FormatWin32Error(openError);
        }
        return false;
    }
    SERVICE_STATUS_PROCESS status{};
    DWORD needed = 0;
    if (!QueryServiceStatusEx(service.value, SC_STATUS_PROCESS_INFO,
                              reinterpret_cast<LPBYTE>(&status),
                              sizeof(status), &needed)) {
        *code = L"SERVICE_QUERY_FAILED";
        if (error) *error = L"查询服务状态失败";
        return false;
    }
    DWORD configBytes = 0;
    QueryServiceConfigW(service.value, nullptr, 0, &configBytes);
    std::vector<unsigned char> configBuffer(configBytes);
    QUERY_SERVICE_CONFIGW* config = nullptr;
    if (configBytes != 0 &&
        QueryServiceConfigW(
            service.value,
            reinterpret_cast<LPQUERY_SERVICE_CONFIGW>(configBuffer.data()),
            static_cast<DWORD>(configBuffer.size()), &configBytes)) {
        config = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(
            configBuffer.data());
    }
    json::Value root = json::Value::MakeObject();
    root.Set(L"name", json::Value::MakeString(name));
    root.Set(L"state", json::Value::MakeString(ServiceStateName(
                           status.dwCurrentState)));
    root.Set(L"processId", json::Value::MakeNumber(
                               std::to_wstring(status.dwProcessId)));
    root.Set(L"acceptsStop", json::Value::MakeBool(
                                 (status.dwControlsAccepted &
                                  SERVICE_ACCEPT_STOP) != 0));
    if (config) {
        root.Set(L"displayName",
                 json::Value::MakeString(
                     config->lpDisplayName ? config->lpDisplayName : L""));
        root.Set(L"startType", json::Value::MakeString(
                                   ServiceStartTypeName(config->dwStartType)));
        root.Set(L"serviceType",
                 json::Value::MakeNumber(
                     std::to_wstring(config->dwServiceType)));
    }
    *data = std::move(root);
    return true;
}

bool ExecuteFileStat(const json::Value& params, json::Value* data,
                     std::wstring* code, std::wstring* error) {
    std::wstring input;
    if (!ReadStringParameter(params, L"path", true, 32767, &input, error)) {
        *code = L"INVALID_OPERATION_PARAMETERS";
        return false;
    }
    const std::wstring fullPath = ResolveFullPath(input);
    WIN32_FILE_ATTRIBUTE_DATA attributes{};
    const bool exists =
        GetFileAttributesExW(fullPath.c_str(), GetFileExInfoStandard,
                             &attributes) != FALSE;
    json::Value root = json::Value::MakeObject();
    root.Set(L"path", json::Value::MakeString(fullPath));
    root.Set(L"exists", json::Value::MakeBool(exists));
    if (!exists) {
        const DWORD statError = GetLastError();
        if (statError != ERROR_FILE_NOT_FOUND &&
            statError != ERROR_PATH_NOT_FOUND) {
            *code = L"FILE_STAT_FAILED";
            if (error) {
                *error = L"读取文件元数据失败：" +
                         FormatWin32Error(statError);
            }
            return false;
        }
        *data = std::move(root);
        return true;
    }
    const DWORD attr = attributes.dwFileAttributes;
    std::wstring type = L"other";
    if ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0) type = L"directory";
    else if ((attr & FILE_ATTRIBUTE_DEVICE) == 0) type = L"file";
    root.Set(L"type", json::Value::MakeString(type));
    root.Set(L"sizeBytes", json::Value::MakeNumber(std::to_wstring(
                               (static_cast<std::uint64_t>(
                                    attributes.nFileSizeHigh)
                                << 32) |
                               attributes.nFileSizeLow)));
    root.Set(L"readOnly",
             json::Value::MakeBool((attr & FILE_ATTRIBUTE_READONLY) != 0));
    root.Set(L"hidden",
             json::Value::MakeBool((attr & FILE_ATTRIBUTE_HIDDEN) != 0));
    root.Set(L"system",
             json::Value::MakeBool((attr & FILE_ATTRIBUTE_SYSTEM) != 0));
    root.Set(L"archive",
             json::Value::MakeBool((attr & FILE_ATTRIBUTE_ARCHIVE) != 0));
    root.Set(L"reparsePoint",
             json::Value::MakeBool((attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0));

    json::Value attributesJson = json::Value::MakeArray();
    if ((attr & FILE_ATTRIBUTE_READONLY) != 0) {
        attributesJson.Push(json::Value::MakeString(L"readOnly"));
    }
    if ((attr & FILE_ATTRIBUTE_HIDDEN) != 0) {
        attributesJson.Push(json::Value::MakeString(L"hidden"));
    }
    if ((attr & FILE_ATTRIBUTE_SYSTEM) != 0) {
        attributesJson.Push(json::Value::MakeString(L"system"));
    }
    if ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        attributesJson.Push(json::Value::MakeString(L"directory"));
    }
    if ((attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        attributesJson.Push(json::Value::MakeString(L"reparsePoint"));
    }
    root.Set(L"attributes", std::move(attributesJson));
    std::wstring created;
    std::wstring accessed;
    std::wstring written;
    if (FileTimeToIso8601(attributes.ftCreationTime, &created)) {
        root.Set(L"createdAt", json::Value::MakeString(created));
    }
    if (FileTimeToIso8601(attributes.ftLastAccessTime, &accessed)) {
        root.Set(L"accessedAt", json::Value::MakeString(accessed));
    }
    if (FileTimeToIso8601(attributes.ftLastWriteTime, &written)) {
        root.Set(L"modifiedAt", json::Value::MakeString(written));
    }
    *data = std::move(root);
    return true;
}

bool ExecuteCreateDirectory(const json::Value& params, json::Value* data,
                            std::wstring* code, std::wstring* error) {
    std::wstring input;
    bool recursive = false;
    if (!ReadStringParameter(params, L"path", true, 32767, &input, error) ||
        !ReadOptionalBool(params, L"recursive", false, &recursive, error)) {
        *code = L"INVALID_OPERATION_PARAMETERS";
        return false;
    }
    const std::wstring fullPath = ResolveFullPath(input);
    const DWORD attributes = GetFileAttributesW(fullPath.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES) {
        if ((attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            *code = L"PATH_IS_FILE";
            if (error) *error = L"目标路径已经是文件";
            return false;
        }
        json::Value root = json::Value::MakeObject();
        root.Set(L"path", json::Value::MakeString(fullPath));
        root.Set(L"created", json::Value::MakeBool(false));
        root.Set(L"existed", json::Value::MakeBool(true));
        *data = std::move(root);
        return true;
    }
    if (recursive) {
        std::error_code ec;
        const bool created =
            std::filesystem::create_directories(
                std::filesystem::path(fullPath), ec);
        if (ec) {
            *code = L"DIRECTORY_CREATE_FAILED";
            if (error) *error = L"递归创建目录失败：" + Utf8ToWide(ec.message());
            return false;
        }
        json::Value root = json::Value::MakeObject();
        root.Set(L"path", json::Value::MakeString(fullPath));
        root.Set(L"created", json::Value::MakeBool(created));
        root.Set(L"existed", json::Value::MakeBool(!created));
        *data = std::move(root);
        return true;
    }
    if (!CreateDirectoryW(fullPath.c_str(), nullptr)) {
        const DWORD createError = GetLastError();
        *code = createError == ERROR_PATH_NOT_FOUND
                    ? L"PARENT_NOT_FOUND"
                    : L"DIRECTORY_CREATE_FAILED";
        if (error) {
            *error = L"创建目录失败：" + FormatWin32Error(createError);
        }
        return false;
    }
    json::Value root = json::Value::MakeObject();
    root.Set(L"path", json::Value::MakeString(fullPath));
    root.Set(L"created", json::Value::MakeBool(true));
    root.Set(L"existed", json::Value::MakeBool(false));
    *data = std::move(root);
    return true;
}

bool ExecuteOperation(const std::wstring& id, const json::Value& params,
                      json::Value* data, std::wstring* code,
                      std::wstring* error) {
    if (id == L"environment.get") {
        return ExecuteEnvironment(data, code, error);
    }
    if (id == L"process.list") {
        return ExecuteProcessList(params, data, code, error);
    }
    if (id == L"process.get") {
        return ExecuteProcessGet(params, data, code, error);
    }
    if (id == L"service.query") {
        return ExecuteServiceQuery(params, data, code, error);
    }
    if (id == L"filesystem.stat") {
        return ExecuteFileStat(params, data, code, error);
    }
    if (id == L"filesystem.create_directory") {
        return ExecuteCreateDirectory(params, data, code, error);
    }
    *code = L"UNKNOWN_OPERATION";
    if (error) *error = L"未知结构化操作：" + id;
    return false;
}

bool ReadAllStdin(std::string* output) {
    output->clear();
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    if (!input || input == INVALID_HANDLE_VALUE) return true;
    char buffer[8192];
    for (;;) {
        DWORD read = 0;
        if (!ReadFile(input, buffer, sizeof(buffer), &read, nullptr)) {
            return GetLastError() == ERROR_BROKEN_PIPE;
        }
        if (read == 0) return true;
        if (output->size() + read > kMaxHelperInputBytes) return false;
        output->append(buffer, read);
    }
}

bool Utf8ToWideStrict(const std::string& bytes, std::wstring* output) {
    output->clear();
    if (bytes.empty()) return true;
    const int chars = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(),
        static_cast<int>(bytes.size()), nullptr, 0);
    if (chars <= 0) return false;
    output->resize(static_cast<std::size_t>(chars));
    return MultiByteToWideChar(
               CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(),
               static_cast<int>(bytes.size()), output->data(), chars) == chars;
}

bool WriteAllStdout(const std::string& bytes) {
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!output || output == INVALID_HANDLE_VALUE) return false;
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        DWORD written = 0;
        const DWORD chunk = static_cast<DWORD>(
            (std::min<std::size_t>)(bytes.size() - offset, 64u * 1024u));
        if (!WriteFile(output, bytes.data() + offset, chunk, &written,
                       nullptr) ||
            written == 0) {
            return false;
        }
        offset += written;
    }
    return true;
}

}  // namespace

const std::vector<SystemOperationSpec>& ListSystemOperations() {
    static const std::vector<SystemOperationSpec> specs = BuildSpecs();
    return specs;
}

const SystemOperationSpec* FindSystemOperation(std::wstring_view id) {
    for (const auto& spec : ListSystemOperations()) {
        if (spec.id == id) return &spec;
    }
    return nullptr;
}

json::Value SystemOperationsMetadataJson() {
    json::Value array = json::Value::MakeArray();
    for (const auto& spec : ListSystemOperations()) {
        json::Value item = json::Value::MakeObject();
        item.Set(L"id", json::Value::MakeString(spec.id));
        item.Set(L"title", json::Value::MakeString(spec.title));
        item.Set(L"description",
                 json::Value::MakeString(spec.description));
        item.Set(L"risk",
                 json::Value::MakeString(
                     spec.risk == SystemOperationRisk::ReadOnly
                         ? L"readOnly"
                         : L"mutating"));
        json::Value schema;
        std::wstring parseError;
        if (json::Parse(spec.parametersSchema, &schema, &parseError)) {
            item.Set(L"parameters", std::move(schema));
        }
        array.Push(std::move(item));
    }
    return array;
}

bool ValidateSystemOperation(const std::wstring& id,
                             const std::wstring& parametersJson,
                             json::Value* parameters, std::wstring* errorCode,
                             std::wstring* error) {
    const SystemOperationSpec* spec = FindSystemOperation(id);
    if (!spec) {
        if (errorCode) *errorCode = L"UNKNOWN_OPERATION";
        if (error) *error = L"未知结构化操作：" + id;
        return false;
    }
    json::Value parsed;
    std::wstring parseError;
    if (!json::Parse(parametersJson.empty() ? L"{}" : parametersJson,
                     &parsed, &parseError) ||
        !parsed.IsObject()) {
        if (errorCode) *errorCode = L"INVALID_OPERATION_PARAMETERS";
        if (error) {
            *error = L"参数必须是 JSON 对象" +
                     (parseError.empty() ? std::wstring()
                                         : L"：" + parseError);
        }
        return false;
    }
    if (id == L"environment.get") {
        if (!parsed.object.empty()) {
            if (errorCode) *errorCode = L"INVALID_OPERATION_PARAMETERS";
            if (error) *error = L"environment.get 不接受参数";
            return false;
        }
    } else if (id == L"process.list") {
        std::wstring unexpected;
        if (!HasOnlyKeys(parsed, {L"nameContains", L"limit"}, &unexpected)) {
            if (errorCode) *errorCode = L"INVALID_OPERATION_PARAMETERS";
            if (error) *error = L"未知参数：" + unexpected;
            return false;
        }
        std::wstring name;
        if (!ReadStringParameter(parsed, L"nameContains", false, 128, &name,
                                 error)) {
            if (errorCode) *errorCode = L"INVALID_OPERATION_PARAMETERS";
            return false;
        }
        if (const json::Value* value = parsed.Find(L"limit")) {
            std::uint64_t limit = 0;
            if (!json::TryUnsignedInteger(*value, &limit) || limit == 0 ||
                limit > 500) {
                if (errorCode) *errorCode = L"INVALID_OPERATION_PARAMETERS";
                if (error) *error = L"limit 必须在 1..500 之间";
                return false;
            }
        }
    } else if (id == L"process.get") {
        std::wstring unexpected;
        if (!HasOnlyKeys(parsed, {L"pid"}, &unexpected)) {
            if (errorCode) *errorCode = L"INVALID_OPERATION_PARAMETERS";
            if (error) *error = L"未知参数：" + unexpected;
            return false;
        }
        std::uint64_t pid = 0;
        const json::Value* value = parsed.Find(L"pid");
        if (!value || !json::TryUnsignedInteger(*value, &pid) || pid == 0 ||
            pid > 0xFFFFFFFFull) {
            if (errorCode) *errorCode = L"INVALID_OPERATION_PARAMETERS";
            if (error) *error = L"pid 必须是 1..4294967295";
            return false;
        }
    } else if (id == L"service.query") {
        std::wstring unexpected;
        if (!HasOnlyKeys(parsed, {L"name"}, &unexpected)) {
            if (errorCode) *errorCode = L"INVALID_OPERATION_PARAMETERS";
            if (error) *error = L"未知参数：" + unexpected;
            return false;
        }
        std::wstring name;
        if (!ReadStringParameter(parsed, L"name", true, 256, &name, error)) {
            if (errorCode) *errorCode = L"INVALID_OPERATION_PARAMETERS";
            return false;
        }
    } else if (id == L"filesystem.stat") {
        std::wstring unexpected;
        if (!HasOnlyKeys(parsed, {L"path"}, &unexpected)) {
            if (errorCode) *errorCode = L"INVALID_OPERATION_PARAMETERS";
            if (error) *error = L"未知参数：" + unexpected;
            return false;
        }
        std::wstring path;
        if (!ReadStringParameter(parsed, L"path", true, 32767, &path,
                                 error)) {
            if (errorCode) *errorCode = L"INVALID_OPERATION_PARAMETERS";
            return false;
        }
    } else if (id == L"filesystem.create_directory") {
        std::wstring unexpected;
        if (!HasOnlyKeys(parsed, {L"path", L"recursive"}, &unexpected)) {
            if (errorCode) *errorCode = L"INVALID_OPERATION_PARAMETERS";
            if (error) *error = L"未知参数：" + unexpected;
            return false;
        }
        std::wstring path;
        bool recursive = false;
        if (!ReadStringParameter(parsed, L"path", true, 32767, &path,
                                 error) ||
            !ReadOptionalBool(parsed, L"recursive", false, &recursive,
                              error)) {
            if (errorCode) *errorCode = L"INVALID_OPERATION_PARAMETERS";
            return false;
        }
    }
    if (parameters) *parameters = std::move(parsed);
    return true;
}

bool ExecuteLocalSystemOperation(const std::wstring& id,
                                 const std::wstring& parametersJson,
                                 std::wstring* resultJson,
                                 std::wstring* errorCode,
                                 std::wstring* error) {
    if (errorCode) errorCode->clear();
    if (error) error->clear();
    json::Value parameters;
    if (!ValidateSystemOperation(id, parametersJson, &parameters, errorCode,
                                 error)) {
        return false;
    }
    json::Value data;
    std::wstring code;
    std::wstring detail;
    if (!ExecuteOperation(id, parameters, &data, &code, &detail)) {
        if (errorCode) *errorCode = code.empty() ? L"OPERATION_FAILED" : code;
        if (error) *error = detail.empty() ? L"结构化操作失败" : detail;
        return false;
    }
    if (resultJson) *resultJson = StringifyBounded(std::move(data));
    return true;
}

int RunSystemOperationHelper(const std::wstring& operationId) {
    std::string input;
    if (!ReadAllStdin(&input)) {
        const std::wstring text = json::Stringify(
            ErrorObject(L"INVALID_OPERATION_PARAMETERS",
                        L"读取结构化操作参数失败或超过 64 KiB"));
        WriteAllStdout(WideToUtf8(text + L"\n"));
        return 2;
    }
    std::wstring parametersJson;
    if (!Utf8ToWideStrict(input.empty() ? std::string("{}") : input,
                          &parametersJson)) {
        const std::wstring text = json::Stringify(
            ErrorObject(L"INVALID_OPERATION_PARAMETERS",
                        L"结构化操作参数不是有效 UTF-8"));
        WriteAllStdout(WideToUtf8(text + L"\n"));
        return 2;
    }
    std::wstring resultJson;
    std::wstring code;
    std::wstring error;
    if (!ExecuteLocalSystemOperation(operationId, parametersJson, &resultJson,
                                     &code, &error)) {
        const std::wstring text = json::Stringify(
            ErrorObject(code.empty() ? L"OPERATION_FAILED" : code, error));
        WriteAllStdout(WideToUtf8(text + L"\n"));
        return 1;
    }
    json::Value data;
    std::wstring parseError;
    if (!json::Parse(resultJson, &data, &parseError)) {
        const std::wstring text = json::Stringify(
            ErrorObject(L"OPERATION_OUTPUT_INVALID",
                        L"结构化操作输出不是有效 JSON"));
        WriteAllStdout(WideToUtf8(text + L"\n"));
        return 1;
    }
    const SystemOperationSpec* spec = FindSystemOperation(operationId);
    const std::wstring message =
        spec ? spec->title + L"完成" : L"结构化操作完成";
    const std::wstring text =
        json::Stringify(SuccessObject(message, std::move(data)));
    return WriteAllStdout(WideToUtf8(text + L"\n")) ? 0 : 1;
}

}  // namespace zb
