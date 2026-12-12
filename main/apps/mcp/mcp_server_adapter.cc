#include "mcp_server_adapter.h"

#include <cerrno>
#include <cstdlib>
#include <string>
#include <vector>

#include <esp_log.h>

#include "mcp_server.h"

namespace {
constexpr const char* kTag = "McpAdapter";

PropertyType ToPropertyType(mcp::ParamType type) {
    switch (type) {
        case mcp::ParamType::kInteger:
            return kPropertyTypeInteger;
        case mcp::ParamType::kBoolean:
            return kPropertyTypeBoolean;
        case mcp::ParamType::kString:
        default:
            return kPropertyTypeString;
    }
}

Property MakeProperty(const mcp::Param& param) {
    const PropertyType type = ToPropertyType(param.type);
    Property property = [&]() {
        if (type == kPropertyTypeInteger) {
            const int min_value = param.min_value;
            const int max_value =
                param.max_value > param.min_value ? param.max_value : param.min_value;
            if (param.default_value.empty()) {
                return Property(param.name, type, min_value, max_value);
            }
            int fallback = min_value;
            errno = 0;
            char* end = nullptr;
            const char* text = param.default_value.c_str();
            const long parsed = std::strtol(text, &end, 10);
            if (errno == 0 && end != text && *end == '\0' && parsed >= min_value &&
                parsed <= max_value) {
                fallback = static_cast<int>(parsed);
            }
            return Property(param.name, type, fallback, min_value, max_value);
        }
        if (type == kPropertyTypeBoolean) {
            const bool fallback = param.default_value == "true" || param.default_value == "1";
            return Property(param.name, type, fallback);
        }
        if (param.default_value.empty()) {
            return Property(param.name, type);
        }
        return Property(param.name, type, param.default_value);
    }();
    if (type == kPropertyTypeString && param.max_length > 0) {
        property.SetMaxLength(param.max_length);
    }
    return property;
}

class McpServerRegistry : public mcp::Registry {
public:
    explicit McpServerRegistry(McpServer& server) : server_(server) {}

    void Add(mcp::Tool tool) override {
        std::vector<Property> properties;
        properties.reserve(tool.params.size());
        for (const auto& param : tool.params) {
            properties.push_back(MakeProperty(param));
        }

        auto mcp_tool = std::make_unique<McpTool>(
            tool.name, tool.description, PropertyList(properties),
            [tool](const PropertyList& arguments) -> ToolResult {
                mcp::Args args;
                for (const auto& param : tool.params) {
                    const Property& property = arguments[param.name];
                    switch (param.type) {
                        case mcp::ParamType::kInteger:
                            args.values[param.name] = std::to_string(property.value<int>());
                            break;
                        case mcp::ParamType::kBoolean:
                            args.values[param.name] = property.value<bool>() ? "true" : "false";
                            break;
                        case mcp::ParamType::kString:
                        default:
                            args.values[param.name] = property.value<std::string>();
                            break;
                    }
                }
                const std::string error = mcp::NormalizeArgs(tool.params, args);
                if (!error.empty()) {
                    return std::unexpected(error);
                }
                const mcp::Result result = tool.handler(args);
                if (!result.ok) {
                    return std::unexpected(result.text);
                }
                return result.text;
            });
        mcp_tool->set_run_async(tool.run_async);
        server_.AddTool(std::move(mcp_tool));
        ESP_LOGI(kTag, "registered %s%s", tool.name.c_str(), tool.run_async ? " (async)" : "");
    }

private:
    McpServer& server_;
};

}  // namespace

void RegisterAppMcpTools(McpServer& server) {
    McpServerRegistry registry(server);
    mcp::RegisterAllTools(registry);
}
