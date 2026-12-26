#include "Capabilities.h"

#include "Common.h"
#include "Protocol.h"
#include "SystemOperations.h"

#include <initializer_list>
#include <string>

namespace zb {
namespace {

bool AnyPrivilegeAllowed(const SecurityPolicy& policy) {
    return policy.allowAdmin || policy.allowStandard || policy.allowGuest ||
           policy.allowTrustedInstaller;
}

bool PauseAllows(const std::wstring& rule, bool paused,
                 bool allowBasicResponsesWhilePaused) {
    if (rule == L"always") return true;
    if (!paused) return true;
    if (rule == L"basicEnabled") return allowBasicResponsesWhilePaused;
    return false;
}

json::Value MakeStringArray(std::initializer_list<const wchar_t*> values) {
    json::Value array = json::Value::MakeArray();
    for (const wchar_t* value : values) {
        array.Push(json::Value::MakeString(value));
    }
    return array;
}

json::Value MakeCapability(
    const wchar_t* id, const wchar_t* title, const wchar_t* description,
    const wchar_t* kind, bool readOnly, const wchar_t* allowedWhilePaused,
    std::initializer_list<const wchar_t*> surfaces, bool enabledNow,
    bool policyAllowed = true) {
    json::Value item = json::Value::MakeObject();
    item.Set(L"id", json::Value::MakeString(id));
    item.Set(L"title", json::Value::MakeString(title));
    item.Set(L"description", json::Value::MakeString(description));
    item.Set(L"kind", json::Value::MakeString(kind));
    item.Set(L"readOnly", json::Value::MakeBool(readOnly));
    item.Set(L"surfaces", MakeStringArray(surfaces));
    item.Set(L"allowedWhilePaused",
             json::Value::MakeString(allowedWhilePaused));
    item.Set(L"enabledNow", json::Value::MakeBool(enabledNow));
    item.Set(L"allowedByPolicy", json::Value::MakeBool(policyAllowed));
    return item;
}

}  // namespace

json::Value BuildCapabilitiesCatalog(const SecurityPolicy& policy, bool paused,
                                     bool allowBasicResponsesWhilePaused) {
    json::Value root = json::Value::MakeObject();
    root.Set(L"catalogVersion", json::Value::MakeNumber(L"1"));
    root.Set(L"brokerVersion", json::Value::MakeString(kBrokerVersion));
    root.Set(L"protocolVersion",
             json::Value::MakeNumber(
                 std::to_wstring(kProtocolVersion)));
    root.Set(L"paused", json::Value::MakeBool(paused));
    root.Set(L"allowBasicResponsesWhilePaused",
             json::Value::MakeBool(allowBasicResponsesWhilePaused));

    json::Value capabilities = json::Value::MakeArray();
    capabilities.Push(MakeCapability(
        L"service.status", L"完整服务状态",
        L"返回服务、工作线程、任务、审计、策略、暂停状态、系统环境和能力摘要。",
        L"query", true, L"basicEnabled", {L"cli", L"cpp", L"mcp"},
        PauseAllows(L"basicEnabled", paused, allowBasicResponsesWhilePaused)));
    capabilities.Push(MakeCapability(
        L"service.capabilities", L"能力发现",
        L"返回当前 Broker 的固定能力目录、参数 schema、策略与暂停可用性。",
        L"query", true, L"basicEnabled", {L"cli", L"cpp", L"mcp"},
        PauseAllows(L"basicEnabled", paused, allowBasicResponsesWhilePaused)));
    capabilities.Push(MakeCapability(
        L"service.environment", L"系统环境感知",
        L"返回 Windows 版本、架构、会话、完整性、内存、代码页与 shell 路径。",
        L"query", true, L"basicEnabled", {L"cli", L"cpp", L"mcp"},
        PauseAllows(L"basicEnabled", paused, allowBasicResponsesWhilePaused)));
    capabilities.Push(MakeCapability(
        L"service.pause", L"暂停 / 恢复服务",
        L"仅管理 UI 可暂停或恢复整个服务，可填写并展示暂停原因。",
        L"control", false, L"always", {L"ui"}, true));
    capabilities.Push(MakeCapability(
        L"policy.edit", L"实时安全策略编辑",
        L"仅提升后的管理 UI 可修改当前实例 HKLM 持久策略。",
        L"control", false, L"always", {L"ui"}, true));

    const bool canCreateTask =
        !paused && AnyPrivilegeAllowed(policy);
    json::Value runCapability = MakeCapability(
        L"tasks.run", L"创建执行任务",
        L"通过显式权限层创建 RunProcess 任务；不隐式添加 shell。",
        L"task", false, L"never", {L"cli", L"cpp", L"mcp"}, canCreateTask,
        AnyPrivilegeAllowed(policy));
    json::Value tiers = json::Value::MakeArray();
    auto addTier = [&tiers](const wchar_t* id, bool allowed) {
        json::Value tier = json::Value::MakeObject();
        tier.Set(L"id", json::Value::MakeString(id));
        tier.Set(L"allowedByPolicy", json::Value::MakeBool(allowed));
        tiers.Push(std::move(tier));
    };
    addTier(L"admin", policy.allowAdmin);
    addTier(L"standard", policy.allowStandard);
    addTier(L"guest", policy.allowGuest);
    addTier(L"trustedinstaller", policy.allowTrustedInstaller);
    runCapability.Set(L"privilegeTiers", std::move(tiers));
    runCapability.Set(L"requiresExplicitPrivilege",
                      json::Value::MakeBool(true));
    capabilities.Push(std::move(runCapability));

    capabilities.Push(MakeCapability(
        L"tasks.interactive", L"创建交互式 STDIO / 任务",
        L"创建 RunInteractive 长连接任务并中转原始字节，受 AllowCapture 约束。",
        L"task", false, L"never", {L"cli", L"cpp", L"ui"},
        canCreateTask && policy.allowCapture,
        policy.allowCapture && AnyPrivilegeAllowed(policy)));
    capabilities.Push(MakeCapability(
        L"tasks.list", L"列出任务与请求",
        L"列出活动任务和最近保留的完成任务。", L"query", true,
        L"basicEnabled", {L"cli", L"cpp", L"mcp", L"ui"},
        PauseAllows(L"basicEnabled", paused, allowBasicResponsesWhilePaused)));
    capabilities.Push(MakeCapability(
        L"tasks.status", L"查询任务状态",
        L"按 taskId 查询当前状态或最终结果。", L"query", true,
        L"basicEnabled", {L"cli", L"cpp", L"mcp", L"ui"},
        PauseAllows(L"basicEnabled", paused, allowBasicResponsesWhilePaused)));
    capabilities.Push(MakeCapability(
        L"tasks.wait", L"等待任务完成",
        L"阻塞等待任务完成或超时；暂停服务期间不接受新的等待请求。",
        L"query", true, L"never", {L"cli", L"cpp", L"mcp"},
        !paused));
    capabilities.Push(MakeCapability(
        L"tasks.terminate", L"终止任务",
        L"终止单个任务或进程树，是暂停期间允许的减量操作。",
        L"control", false, L"basicEnabled",
        {L"cli", L"cpp", L"mcp", L"ui"},
        PauseAllows(L"basicEnabled", paused, allowBasicResponsesWhilePaused)));
    capabilities.Push(MakeCapability(
        L"tasks.suspend", L"挂起任务",
        L"使用 NtSuspendProcess 挂起任务，是暂停期间允许的减量操作。",
        L"control", false, L"basicEnabled",
        {L"cli", L"cpp", L"mcp", L"ui"},
        !policy.allowSuspend
            ? false
            : PauseAllows(L"basicEnabled", paused,
                          allowBasicResponsesWhilePaused),
        policy.allowSuspend));
    capabilities.Push(MakeCapability(
        L"tasks.resume", L"恢复任务",
        L"使用 NtResumeProcess 恢复任务；服务暂停期间始终拒绝。",
        L"control", false, L"never",
        {L"cli", L"cpp", L"mcp", L"ui"},
        !paused && policy.allowSuspend, policy.allowSuspend));
    capabilities.Push(MakeCapability(
        L"process.terminate", L"结束进程 PID",
        L"通过 KillProcess 结束单个 PID，是暂停期间允许的减量操作。",
        L"control", false, L"basicEnabled",
        {L"cli", L"cpp", L"mcp"},
        PauseAllows(L"basicEnabled", paused, allowBasicResponsesWhilePaused)));
    capabilities.Push(MakeCapability(
        L"service.shutdown", L"停止当前实例",
        L"停止当前隔离实例的服务进程；不停止其他实例。",
        L"control", false, L"basicEnabled", {L"cli", L"cpp"},
        PauseAllows(L"basicEnabled", paused, allowBasicResponsesWhilePaused)));
    capabilities.Push(MakeCapability(
        L"mcp.stdio", L"内置 MCP STDIO Server",
        L"普通权限的 MCP 宿主适配器，工具调用仍全部经过本 Broker 管道策略。",
        L"integration", true, L"always", {L"cli"}, true));

    const json::Value operations = SystemOperationsMetadataJson();
    for (const auto& operation : operations.array) {
        const auto* id = operation.Find(L"id");
        const auto* title = operation.Find(L"title");
        const auto* description = operation.Find(L"description");
        const auto* risk = operation.Find(L"risk");
        if (!id || !title || !description || !risk) continue;
        const bool readOnly = risk->scalar == L"readOnly";
        const wchar_t* pauseRule = readOnly ? L"basicEnabled" : L"never";
        const bool pauseAllowed =
            PauseAllows(pauseRule, paused, allowBasicResponsesWhilePaused);
        json::Value item = MakeCapability(
            id->scalar.c_str(), title->scalar.c_str(),
            description->scalar.c_str(), L"operation", readOnly, pauseRule,
            {L"cli", L"cpp", L"mcp", L"ui"}, pauseAllowed,
            AnyPrivilegeAllowed(policy));
        item.Set(L"requiresPrivilege", json::Value::MakeBool(true));
        if (const json::Value* parameters = operation.Find(L"parameters")) {
            item.Set(L"parameters", *parameters);
        }
        capabilities.Push(std::move(item));
    }

    root.Set(L"count",
             json::Value::MakeNumber(
                 std::to_wstring(capabilities.array.size())));
    root.Set(L"capabilities", std::move(capabilities));
    return root;
}

}  // namespace zb
