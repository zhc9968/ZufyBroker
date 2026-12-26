#pragma once

#include "MiniJson.h"

#include <functional>
#include <string>
#include <string_view>

namespace zb {

struct McpToolOutcome {
    bool isError = false;
    std::wstring text;
    bool hasStructured = false;
    json::Value structured;
};

using McpToolHandler =
    std::function<McpToolOutcome(const std::wstring& name,
                                 const json::Value& arguments)>;

class McpSession {
public:
    explicit McpSession(McpToolHandler handler = {});

    std::wstring HandleLine(std::wstring_view line);

private:
    std::wstring HandleRequest(const json::Value& request);
    std::wstring BuildToolCallResult(const json::Value* id,
                                     const json::Value& params,
                                     bool modern);

    McpToolHandler handler_;
    bool legacyInitialized_ = false;
    std::wstring legacyProtocolVersion_;
};

McpToolOutcome HandleBrokerMcpTool(const std::wstring& name,
                                   const json::Value& arguments);

int RunMcpStdioServer();

}  // namespace zb
