#include "mcp/sim_mcp.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <utility>

#include <cJSON.h>
#include <lvgl.h>

#include "sim_log.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#endif

namespace sim {
namespace {

constexpr const char* kTag = "SimMcp";

std::string JsonString(const cJSON* root, const char* key) {
    const cJSON* item = cJSON_GetObjectItem(root, key);
    if (cJSON_IsString(item) && item->valuestring != nullptr) {
        return item->valuestring;
    }
    return std::string();
}

/* 把 JSON 参数摊平成 mcp::Args（数值/布尔转文本） */
void Flatten(const cJSON* arguments, mcp::Args& args) {
    if (!cJSON_IsObject(arguments)) {
        return;
    }
    for (const cJSON* item = arguments->child; item != nullptr; item = item->next) {
        if (item->string == nullptr) {
            continue;
        }
        if (cJSON_IsString(item)) {
            args.values[item->string] = item->valuestring != nullptr ? item->valuestring : "";
        } else if (cJSON_IsNumber(item)) {
            char buffer[32];
            std::snprintf(buffer, sizeof(buffer), "%d", item->valueint);
            args.values[item->string] = buffer;
        } else if (cJSON_IsBool(item)) {
            args.values[item->string] = cJSON_IsTrue(item) ? "true" : "false";
        }
    }
}

std::string EscapeJson(const std::string& text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (char ch : text) {
        switch (ch) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                out += ch;
                break;
        }
    }
    return out;
}

void TimerDrain(lv_timer_t*) { McpHub::Get().Drain(); }

}  // namespace

class McpHub::RegistryImpl : public mcp::Registry {
public:
    explicit RegistryImpl(std::vector<mcp::Tool>& tools) : tools_(tools) {}
    void Add(mcp::Tool tool) override { tools_.push_back(std::move(tool)); }

private:
    std::vector<mcp::Tool>& tools_;
};

McpHub& McpHub::Get() {
    static McpHub hub;
    return hub;
}

void McpHub::Initialize() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (initialized_) {
            return;
        }
        initialized_ = true;
    }
    RegistryImpl registry(tools_);
    mcp::RegisterAllTools(registry);
    SimLog::Add("MCP 工具已注册：" + std::to_string(tools_.size()) + " 个（与固件同一份定义）");

    lv_timer_create(TimerDrain, 50, nullptr);

    const char* script = std::getenv("XZS_MCP_SCRIPT");
    if (script != nullptr && script[0] != '\0') {
        /* 分离线程：模拟器快照退出时主线程能正常结束，不会被 join 卡住 */
        std::thread(&McpHub::RunScript, this, std::string(script)).detach();
    }
    const char* port = std::getenv("XZS_MCP_PORT");
    if (port != nullptr && port[0] != '\0') {
        StartTcpServer(std::atoi(port));
    }
}

std::vector<mcp::Tool> McpHub::Tools() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return tools_;
}

void McpHub::Submit(const std::string& name, const std::string& arguments_json) {
    std::lock_guard<std::mutex> lock(mutex_);
    queue_.push_back(FireAndForget{name, arguments_json});
}

std::string McpHub::CallNow(const std::string& name, const std::string& arguments_json) {
    mcp::Tool tool;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        bool found = false;
        for (const auto& candidate : tools_) {
            if (candidate.name == name) {
                tool = candidate;
                found = true;
                break;
            }
        }
        if (!found) {
            return "ERROR: 未注册的工具 " + name;
        }
    }

    mcp::Args args;
    cJSON* arguments = cJSON_Parse(arguments_json.c_str());
    if (arguments != nullptr) {
        Flatten(arguments, args);
        cJSON_Delete(arguments);
    }
    const std::string error = mcp::NormalizeArgs(tool.params, args);
    if (!error.empty()) {
        return "ERROR: " + error;
    }
    const mcp::Result result = tool.handler(args);
    SimLog::Add(std::string("MCP ") + name + (result.ok ? " -> " : " !! ") + result.text);
    return result.ok ? result.text : ("ERROR: " + result.text);
}

std::string McpHub::HandleJsonRpc(const std::string& request) {
    cJSON* root = cJSON_Parse(request.c_str());
    if (root == nullptr) {
        return "{\"jsonrpc\":\"2.0\",\"error\":{\"code\":-32700,\"message\":\"parse error\"}}";
    }
    const std::string method = JsonString(root, "method");
    const cJSON* id_item = cJSON_GetObjectItem(root, "id");
    std::string id = "null";
    if (cJSON_IsNumber(id_item)) {
        id = std::to_string(id_item->valueint);
    } else if (cJSON_IsString(id_item) && id_item->valuestring != nullptr) {
        id = "\"" + EscapeJson(id_item->valuestring) + "\"";
    }

    std::string result_json;
    if (method == "initialize") {
        result_json =
            "{\"protocolVersion\":\"2024-11-05\",\"capabilities\":{\"tools\":{}},"
            "\"serverInfo\":{\"name\":\"xiaozhi-sim-mcp\",\"version\":\"1.0\"}}";
    } else if (method == "tools/list") {
        std::string items;
        for (const auto& tool : Tools()) {
            if (!items.empty()) {
                items += ",";
            }
            std::string properties;
            std::string required;
            for (const auto& param : tool.params) {
                if (!properties.empty()) {
                    properties += ",";
                }
                const char* type = param.type == mcp::ParamType::kInteger
                                       ? "integer"
                                       : (param.type == mcp::ParamType::kBoolean ? "boolean"
                                                                                 : "string");
                properties += "\"" + param.name + "\":{\"type\":\"" + type + "\"";
                if (param.type == mcp::ParamType::kString && param.max_length > 0) {
                    properties += ",\"maxLength\":" + std::to_string(param.max_length);
                }
                if (param.type == mcp::ParamType::kInteger) {
                    properties += ",\"minimum\":" + std::to_string(param.min_value) +
                                  ",\"maximum\":" + std::to_string(param.max_value);
                }
                if (!param.default_value.empty()) {
                    properties += ",\"default\":\"" + EscapeJson(param.default_value) + "\"";
                }
                properties += "}";
                if (param.required) {
                    if (!required.empty()) {
                        required += ",";
                    }
                    required += "\"" + param.name + "\"";
                }
            }
            items += "{\"name\":\"" + tool.name + "\",\"description\":\"" +
                     EscapeJson(tool.description) +
                     "\",\"inputSchema\":{\"type\":\"object\",\"properties\":{" + properties +
                     "},\"required\":[" + required + "]}}";
        }
        result_json = "{\"tools\":[" + items + "]}";
    } else if (method == "tools/call") {
        const cJSON* params = cJSON_GetObjectItem(root, "params");
        const std::string name = JsonString(params, "name");
        const cJSON* arguments = cJSON_GetObjectItem(params, "arguments");
        char* arguments_text = cJSON_PrintUnformatted(arguments != nullptr ? arguments : nullptr);
        const std::string arguments_json = arguments_text != nullptr ? arguments_text : "{}";
        if (arguments_text != nullptr) {
            cJSON_free(arguments_text);
        }
        const std::string text = CallNow(name, arguments_json);
        const bool is_error = text.rfind("ERROR: ", 0) == 0;
        result_json = std::string("{\"content\":[{\"type\":\"text\",\"text\":\"") +
                      EscapeJson(text) + "\"}],\"isError\":" + (is_error ? "true" : "false") + "}";
    } else {
        cJSON_Delete(root);
        return "{\"jsonrpc\":\"2.0\",\"id\":" + id +
               ",\"error\":{\"code\":-32601,\"message\":\"method not found\"}}";
    }
    cJSON_Delete(root);
    return "{\"jsonrpc\":\"2.0\",\"id\":" + id + ",\"result\":" + result_json + "}";
}

std::string McpHub::HandleJsonRpcAsync(const std::string& request) {
    auto promise = std::make_shared<std::promise<std::string>>();
    auto future = promise->get_future();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        sync_queue_.push_back(SyncRequest{request, promise});
    }
    if (future.wait_for(std::chrono::seconds(15)) != std::future_status::ready) {
        return "{\"jsonrpc\":\"2.0\",\"error\":{\"code\":-32000,\"message\":\"timeout\"}}";
    }
    return future.get();
}

void McpHub::Drain() {
    std::deque<FireAndForget> calls;
    std::deque<SyncRequest> syncs;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        calls.swap(queue_);
        syncs.swap(sync_queue_);
    }
    for (const auto& call : calls) {
        CallNow(call.name, call.arguments_json);
    }
    for (auto& sync : syncs) {
        if (sync.promise) {
            sync.promise->set_value(HandleJsonRpc(sync.request));
        }
    }
}

void McpHub::RunScript(const std::string& path) {
    std::ifstream file(path);
    if (!file.is_open()) {
        SimLog::Add("MCP 脚本打不开：" + path);
        return;
    }
    std::stringstream buffer;
    buffer << file.rdbuf();
    cJSON* root = cJSON_Parse(buffer.str().c_str());
    if (!cJSON_IsArray(root)) {
        SimLog::Add("MCP 脚本格式应为数组：" + path);
        cJSON_Delete(root);
        return;
    }
    for (const cJSON* item = root->child; item != nullptr; item = item->next) {
        const cJSON* delay = cJSON_GetObjectItem(item, "delay_ms");
        if (cJSON_IsNumber(delay) && delay->valueint > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(delay->valueint));
        }
        const std::string name = JsonString(item, "name");
        const cJSON* arguments = cJSON_GetObjectItem(item, "arguments");
        char* text = cJSON_PrintUnformatted(arguments != nullptr ? arguments : nullptr);
        const std::string arguments_json = text != nullptr ? text : "{}";
        if (text != nullptr) {
            cJSON_free(text);
        }
        if (!name.empty()) {
            Submit(name, arguments_json);
        }
    }
    cJSON_Delete(root);
}

void McpHub::StartTcpServer(int port) {
    /* 同上：detach 避免退出时 join 阻塞 */
    std::thread(&McpHub::TcpLoop, this, port).detach();
}

void McpHub::TcpLoop(int port) {
#ifdef _WIN32
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
        SimLog::Add("MCP TCP: WSAStartup 失败");
        return;
    }
    SOCKET server = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (server == INVALID_SOCKET) {
        SimLog::Add("MCP TCP: socket 失败");
        WSACleanup();
        return;
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(static_cast<u_short>(port));
    if (bind(server, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR ||
        listen(server, 4) == SOCKET_ERROR) {
        SimLog::Add("MCP TCP: 监听端口 " + std::to_string(port) + " 失败");
        closesocket(server);
        WSACleanup();
        return;
    }
    SimLog::Add("MCP TCP 已监听 127.0.0.1:" + std::to_string(port));

    while (true) {
        SOCKET client = accept(server, nullptr, nullptr);
        if (client == INVALID_SOCKET) {
            break;
        }
        std::string pending_line;
        char chunk[4096];
        while (true) {
            const int received = recv(client, chunk, sizeof(chunk), 0);
            if (received <= 0) {
                break;
            }
            pending_line.append(chunk, static_cast<size_t>(received));
            size_t newline = pending_line.find('\n');
            while (newline != std::string::npos) {
                const std::string line = pending_line.substr(0, newline);
                pending_line.erase(0, newline + 1);
                if (!line.empty()) {
                    auto promise = std::make_shared<std::promise<std::string>>();
                    auto future = promise->get_future();
                    {
                        std::lock_guard<std::mutex> lock(mutex_);
                        sync_queue_.push_back(SyncRequest{line, promise});
                    }
                    if (future.wait_for(std::chrono::seconds(20)) ==
                        std::future_status::ready) {
                        const std::string response = future.get() + "\n";
                        send(client, response.c_str(), static_cast<int>(response.size()), 0);
                    } else {
                        const std::string timeout =
                            "{\"jsonrpc\":\"2.0\",\"error\":{\"code\":-32000,"
                            "\"message\":\"timeout\"}}\n";
                        send(client, timeout.c_str(), static_cast<int>(timeout.size()), 0);
                    }
                }
                newline = pending_line.find('\n');
            }
        }
        closesocket(client);
    }
    closesocket(server);
    WSACleanup();
#else
    (void)port;
    SimLog::Add("MCP TCP 仅在 Windows 模拟器上支持");
#endif
}

}  // namespace sim
