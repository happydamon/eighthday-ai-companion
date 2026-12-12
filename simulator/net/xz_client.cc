#include "xz_client.h"

#include <algorithm>
#include <chrono>
#include <string>
#include <vector>

#include <cJSON.h>

#include "device_identity.h"
#include "http_client.h"
#include "mcp/sim_mcp.h"
#include "sim_log.h"

namespace {

constexpr const char* kOtaUrl = "https://api.tenclass.net/xiaozhi/ota/";
constexpr int kActivationPollSeconds = 5;
constexpr int kMaxActivationPolls = 60;  // 最长等待 5 分钟

std::string BuildSystemInfoJson() {
    const DeviceIdentity& identity = Identity();
    cJSON* root = cJSON_CreateObject();
    if (root == nullptr) {
        return "";
    }

    cJSON_AddNumberToObject(root, "version", 2);
    cJSON_AddStringToObject(root, "language", "zh-CN");
    cJSON_AddNumberToObject(root, "flash_size", 16 * 1024 * 1024);
    cJSON_AddStringToObject(root, "minimum_free_heap_size", "800000");
    cJSON_AddStringToObject(root, "mac_address", identity.mac.c_str());
    cJSON_AddStringToObject(root, "uuid", identity.uuid.c_str());
    cJSON_AddStringToObject(root, "chip_model_name", "esp32s3");

    cJSON* chip = cJSON_AddObjectToObject(root, "chip_info");
    cJSON_AddNumberToObject(chip, "model", 9);
    cJSON_AddNumberToObject(chip, "cores", 2);
    cJSON_AddNumberToObject(chip, "revision", 0);
    cJSON_AddNumberToObject(chip, "features", 20);

    cJSON* application = cJSON_AddObjectToObject(root, "application");
    cJSON_AddStringToObject(application, "name", "xiaozhi-sim");
    cJSON_AddStringToObject(application, "version", identity.app_version.c_str());
    cJSON_AddStringToObject(application, "compile_time", __DATE__ " " __TIME__);
    cJSON_AddStringToObject(application, "idf_version", "v6.1.1");
    cJSON_AddStringToObject(application, "elf_sha256", "");

    cJSON_AddArrayToObject(root, "partition_table");
    cJSON* ota = cJSON_AddObjectToObject(root, "ota");
    cJSON_AddStringToObject(ota, "label", "ota_0");

    cJSON* display = cJSON_AddObjectToObject(root, "display");
    cJSON_AddBoolToObject(display, "monochrome", false);
    cJSON_AddNumberToObject(display, "width", 480);
    cJSON_AddNumberToObject(display, "height", 480);

    cJSON* board = cJSON_AddObjectToObject(root, "board");
    cJSON_AddStringToObject(board, "type", identity.board_type.c_str());
    cJSON_AddStringToObject(board, "name", identity.board_name.c_str());

    cJSON* protocol = cJSON_AddObjectToObject(root, "protocol");
    cJSON* features = cJSON_AddObjectToObject(protocol, "features");
    cJSON_AddBoolToObject(features, "mcp", true);
    cJSON_AddBoolToObject(features, "mcp_20260728", true);
    cJSON_AddBoolToObject(features, "udp_probe", false);
    cJSON_AddBoolToObject(features, "aec", false);
    cJSON_AddBoolToObject(features, "glyph_push", false);

    char* text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (text == nullptr) {
        return "";
    }
    std::string result = text;
    cJSON_free(text);
    return result;
}

std::string JsonString(const cJSON* root, const char* key) {
    const cJSON* item = cJSON_GetObjectItem(root, key);
    if (cJSON_IsString(item) && item->valuestring != nullptr) {
        return item->valuestring;
    }
    return "";
}

/* 服务端未绑定时会在 TTS 里提示「输入验证码：123456」，这里提取出来给用户看。 */
std::string ExtractBindingCode(const std::string& text) {
    const std::string marker = "验证码";
    const auto pos = text.find(marker);
    if (pos == std::string::npos) {
        return "";
    }
    const std::size_t begin = pos + marker.size();
    for (std::size_t i = begin; i < text.size() && i < begin + 24; ++i) {
        if (text[i] >= '0' && text[i] <= '9') {
            std::size_t j = i;
            std::string digits;
            while (j < text.size() && text[j] >= '0' && text[j] <= '9' && digits.size() < 8) {
                digits += text[j];
                ++j;
            }
            if (digits.size() >= 4) {
                return digits;
            }
            i = j;
        }
    }
    return "";
}

}  // namespace

XzClient& XzClient::Get() {
    static XzClient instance;
    return instance;
}

XzClient::~XzClient() {
    stop_.store(true);
    cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

void XzClient::Initialize() {
    IdentityInitialize();
    if (!Identity().websocket_url.empty()) {
        SimLog::SetActivation("已激活（本地缓存凭证）");
    } else {
        SimLog::SetActivation("未激活");
    }
    SimLog::SetCloud("未连接");
    SimLog::Add("OTA 地址: " + std::string(kOtaUrl));
}

void XzClient::WaitInterruptible(int ms) {
    std::unique_lock<std::mutex> lock(mutex_);
    cv_.wait_for(lock, std::chrono::milliseconds(ms), [this] { return stop_.load(); });
}

void XzClient::Connect() {
    if (connecting_.load()) {
        SimLog::Add("已在连接中，忽略重复请求");
        return;
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    stop_.store(false);
    worker_ = std::thread(&XzClient::Run, this);
}

void XzClient::Disconnect() {
    stop_.store(true);
    cv_.notify_all();
    websocket_.Close("用户断开");
    SimLog::Add("已请求断开云端连接");
}

void XzClient::Run() {
    connecting_.store(true);
    SimLog::SetCloud("激活/连接中");

    std::string websocket_url;
    std::string token;
    std::string code;
    std::string error;

    for (int attempt = 0; attempt < kMaxActivationPolls && !stop_.load(); ++attempt) {
        websocket_url.clear();
        token.clear();
        code.clear();
        error.clear();

        if (!PostOta(websocket_url, token, code, error)) {
            SimLog::Add("激活请求失败：" + error);
            SimLog::SetCloud("未连接：" + error);
            WaitInterruptible(3000);
            continue;
        }
        if (!websocket_url.empty()) {
            break;
        }
        if (!code.empty()) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                activation_code_ = code;
            }
            SimLog::SetActivation("待激活，激活码 " + code);
            SimLog::SetCloud("未连接：等待激活");
            SimLog::Add("请在 xiaozhi.me 添加设备并输入激活码 " + code);
            WaitInterruptible(kActivationPollSeconds * 1000);
            continue;
        }

        SimLog::Add("OTA 响应中没有 websocket 配置，也没有激活码，稍后重试");
        SimLog::SetCloud("未连接：响应异常");
        WaitInterruptible(kActivationPollSeconds * 1000);
    }

    if (stop_.load()) {
        connecting_.store(false);
        SimLog::SetCloud("未连接");
        return;
    }
    if (websocket_url.empty()) {
        connecting_.store(false);
        SimLog::SetCloud("未连接：激活超时");
        SimLog::Add("激活等待超时，请重新点击「连接云端」");
        return;
    }

    IdentitySaveWebSocket(websocket_url, token);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        activation_code_ = code;
    }
    if (!code.empty()) {
        SimLog::SetActivation("未绑定，验证码 " + code);
        SimLog::Add("服务端要求绑定设备：在 xiaozhi.me 输入验证码 " + code);
    } else {
        SimLog::SetActivation("已激活");
    }
    SimLog::Add("获取到 WebSocket 地址：" + websocket_url);

    const DeviceIdentity& identity = Identity();
    websocket_.SetCallbacks(
        [this](const std::string& text) { HandleText(text); },
        [this](const std::uint8_t* data, std::size_t size) { HandleBinary(data, size); },
        [this](const std::string& reason) {
            connected_.store(false);
            SimLog::Add("连接关闭：" + reason);
            SimLog::SetCloud("未连接");
        });

    std::vector<std::pair<std::string, std::string>> headers = {
        {"Authorization", "Bearer " + token},
        {"Protocol-Version", "1"},
        {"Device-Id", identity.mac},
        {"Client-Id", identity.uuid},
        {"User-Agent", "xiaozhi-sim/" + identity.app_version},
    };

    std::string ws_error;
    if (!websocket_.Connect(websocket_url, headers, ws_error)) {
        connecting_.store(false);
        SimLog::Add("WebSocket 连接失败：" + ws_error);
        SimLog::SetCloud("未连接：" + ws_error);
        return;
    }

    connected_.store(true);
    connecting_.store(false);
    SimLog::SetCloud("已连接");
    SimLog::Add("WebSocket 已连接，发送 hello");
    SendHello();

    while (!stop_.load() && websocket_.IsOpen()) {
        WaitInterruptible(300);
    }

    websocket_.Close("退出");
    connected_.store(false);
    connecting_.store(false);
    if (SimLog::Cloud() != "未连接") {
        SimLog::SetCloud("未连接");
    }
}

void XzClient::SendHello() {
    cJSON* hello = cJSON_CreateObject();
    if (hello == nullptr) {
        return;
    }
    cJSON_AddStringToObject(hello, "type", "hello");
    cJSON_AddNumberToObject(hello, "version", 1);
    cJSON_AddStringToObject(hello, "transport", "websocket");

    cJSON* audio = cJSON_AddObjectToObject(hello, "audio_params");
    cJSON_AddStringToObject(audio, "format", "opus");
    cJSON_AddNumberToObject(audio, "sample_rate", 16000);
    cJSON_AddNumberToObject(audio, "channels", 1);
    cJSON_AddNumberToObject(audio, "frame_duration", 60);

    cJSON* features = cJSON_AddObjectToObject(hello, "features");
    cJSON_AddBoolToObject(features, "mcp", true);

    char* text = cJSON_PrintUnformatted(hello);
    cJSON_Delete(hello);
    if (text == nullptr) {
        return;
    }
    const bool ok = websocket_.SendText(text);
    cJSON_free(text);
    if (!ok) {
        SimLog::Add("发送 hello 失败");
    }
}

bool XzClient::PostOta(std::string& websocket_url, std::string& token, std::string& code,
                       std::string& error) {
    const std::string body = BuildSystemInfoJson();
    if (body.empty()) {
        error = "构造系统信息 JSON 失败";
        return false;
    }
    const DeviceIdentity& identity = Identity();
    std::vector<std::pair<std::string, std::string>> headers = {
        {"Activation-Version", "1"},
        {"Device-Id", identity.mac},
        {"Client-Id", identity.uuid},
        {"User-Agent", "xiaozhi-sim/" + identity.app_version},
        {"Accept-Language", "zh-CN"},
        {"Content-Type", "application/json"},
    };

    SimLog::Add("请求 OTA 激活接口...");
    const HttpResult result = HttpPostJson(kOtaUrl, body, headers);
    if (!result.error.empty()) {
        error = result.error;
        return false;
    }
    if (result.status != 200) {
        error = "HTTP " + std::to_string(result.status);
        if (!result.body.empty() && result.body.size() < 300) {
            error += " " + result.body;
        }
        return false;
    }

    cJSON* root = cJSON_Parse(result.body.c_str());
    if (root == nullptr) {
        error = "OTA 响应不是合法 JSON";
        return false;
    }

    bool parsed = false;
    std::string keys;
    for (const cJSON* item = root->child; item != nullptr; item = item->next) {
        if (item->string != nullptr) {
            keys += item->string;
            keys += " ";
        }
    }
    SimLog::Add("OTA 响应字段: " + keys);

    const cJSON* activation = cJSON_GetObjectItem(root, "activation");
    if (cJSON_IsObject(activation)) {
        code = JsonString(activation, "code");
        const std::string message = JsonString(activation, "message");
        if (!code.empty()) {
            if (!message.empty()) {
                SimLog::Add("激活提示：" + message);
            }
            parsed = true;
        }
    }

    const cJSON* websocket = cJSON_GetObjectItem(root, "websocket");
    if (cJSON_IsObject(websocket)) {
        websocket_url = JsonString(websocket, "url");
        token = JsonString(websocket, "token");
        if (!websocket_url.empty()) {
            parsed = true;
        }
    }
    if (!parsed) {
        error = "OTA 响应缺少 websocket/activation 字段";
    }
    cJSON_Delete(root);
    return parsed;
}

int XzClient::RegisterChatTextCallback(ChatTextCallback callback) {
    std::lock_guard<std::mutex> lock(chat_text_mutex_);
    const int id = next_chat_text_callback_id_++;
    chat_text_callbacks_.emplace_back(id, std::move(callback));
    return id;
}

void XzClient::UnregisterChatTextCallback(int id) {
    std::lock_guard<std::mutex> lock(chat_text_mutex_);
    chat_text_callbacks_.erase(
        std::remove_if(chat_text_callbacks_.begin(), chat_text_callbacks_.end(),
                       [id](const auto& item) { return item.first == id; }),
        chat_text_callbacks_.end());
}

void XzClient::NotifyChatText(const char* role, const std::string& text) {
    if (role == nullptr || text.empty()) {
        return;
    }
    std::vector<ChatTextCallback> callbacks;
    {
        std::lock_guard<std::mutex> lock(chat_text_mutex_);
        callbacks.reserve(chat_text_callbacks_.size());
        for (auto& item : chat_text_callbacks_) {
            callbacks.push_back(item.second);
        }
    }
    for (auto& callback : callbacks) {
        callback(role, text);
    }
}

void XzClient::HandleText(const std::string& payload) {
    cJSON* root = cJSON_Parse(payload.c_str());
    if (root == nullptr) {
        SimLog::Add("服务端消息 JSON 解析失败");
        return;
    }
    const std::string type = JsonString(root, "type");

    if (type == "hello") {
        const std::string session = JsonString(root, "session_id");
        {
            std::lock_guard<std::mutex> lock(mutex_);
            session_id_ = session;
        }
        const cJSON* audio = cJSON_GetObjectItem(root, "audio_params");
        std::string audio_desc = "opus";
        if (cJSON_IsObject(audio)) {
            const cJSON* format = cJSON_GetObjectItem(audio, "format");
            const cJSON* rate = cJSON_GetObjectItem(audio, "sample_rate");
            if (cJSON_IsString(format)) {
                audio_desc = format->valuestring;
            }
            if (cJSON_IsNumber(rate)) {
                audio_desc += " " + std::to_string(rate->valueint) + " Hz";
            }
        }
        SimLog::Add("会话已建立 session=" + session + "，服务端音频 " + audio_desc);
        SimLog::SetCloud("已连接（会话就绪）");
    } else if (type == "stt") {
        const std::string text = JsonString(root, "text");
        if (!text.empty()) {
            SimLog::Add(">> " + text);
            NotifyChatText("user", text);
        }
    } else if (type == "tts") {
        const std::string state = JsonString(root, "state");
        if (state == "start") {
            audio_frames_.store(0);
            audio_bytes_.store(0);
            SimLog::Add("AI 开始回复（音频待阶段 3 解码）");
        } else if (state == "sentence_start") {
            const std::string text = JsonString(root, "text");
            if (!text.empty()) {
                SimLog::Add("AI: " + text);
                NotifyChatText("assistant", text);
                const std::string binding = ExtractBindingCode(text);
                if (!binding.empty()) {
                    {
                        std::lock_guard<std::mutex> lock(mutex_);
                        activation_code_ = binding;
                    }
                    SimLog::SetActivation("未绑定，验证码 " + binding);
                }
            }
        } else if (state == "stop") {
            SimLog::Add("AI 回复结束");
        }
    } else if (type == "llm") {
        const std::string text = JsonString(root, "text");
        const std::string emotion = JsonString(root, "emotion");
        if (!text.empty()) {
            SimLog::Add("LLM: " + text + (emotion.empty() ? "" : " [" + emotion + "]"));
        }
    } else if (type == "alert") {
        SimLog::Add("服务端提示：" + JsonString(root, "message"));
    } else if (type == "mcp") {
        const cJSON* payload_item = cJSON_GetObjectItem(root, "payload");
        if (cJSON_IsObject(payload_item)) {
            char* request_text = cJSON_PrintUnformatted(payload_item);
            const std::string request = request_text != nullptr ? request_text : "{}";
            if (request_text != nullptr) {
                cJSON_free(request_text);
            }
            SimLog::Add("收到服务端 MCP 请求，交给本地工具层执行");
            const std::string response = sim::McpHub::Get().HandleJsonRpcAsync(request);
            SendMcpMessage(response);
        } else {
            SimLog::Add("收到 MCP 请求但没有 payload 对象");
        }
    } else {
        SimLog::Add("收到消息类型：" + type);
    }

    cJSON_Delete(root);
}

void XzClient::HandleBinary(const std::uint8_t* data, std::size_t size) {
    const int frames = audio_frames_.fetch_add(1) + 1;
    audio_bytes_.fetch_add(static_cast<int>(size));
    if (frames % 20 == 1) {
        SimLog::Add("收到 AI 音频帧 " + std::to_string(frames) + " 个，共 " +
                    std::to_string(audio_bytes_.load()) + " 字节（Opus，阶段 3 解码）");
    }
    (void)data;
}

bool XzClient::SendText(const std::string& text) {
    if (!connected_.load()) {
        SimLog::Add("发送失败：尚未连接云端");
        return false;
    }
    std::string session;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        session = session_id_;
    }
    cJSON* root = cJSON_CreateObject();
    if (root == nullptr) {
        return false;
    }
    cJSON_AddStringToObject(root, "session_id", session.c_str());
    cJSON_AddStringToObject(root, "type", "listen");
    cJSON_AddStringToObject(root, "state", "detect");
    cJSON_AddStringToObject(root, "text", text.c_str());
    char* payload = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (payload == nullptr) {
        return false;
    }
    const bool ok = websocket_.SendText(payload);
    cJSON_free(payload);
    if (ok) {
        SimLog::Add("发送文本：" + text);
    } else {
        SimLog::Add("发送文本失败（连接已断开）");
    }
    return ok;
}

bool XzClient::SendMcpMessage(const std::string& payload) {
    if (!connected_.load()) {
        SimLog::Add("MCP 响应发送失败：尚未连接云端");
        return false;
    }
    std::string session;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        session = session_id_;
    }
    cJSON* root = cJSON_CreateObject();
    if (root == nullptr) {
        return false;
    }
    cJSON_AddStringToObject(root, "session_id", session.c_str());
    cJSON_AddStringToObject(root, "type", "mcp");
    cJSON* response = cJSON_Parse(payload.c_str());
    if (response != nullptr) {
        cJSON_AddItemToObject(root, "payload", response);
    } else {
        cJSON_AddStringToObject(root, "payload", payload.c_str());
    }
    char* text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (text == nullptr) {
        return false;
    }
    const bool ok = websocket_.SendText(text);
    cJSON_free(text);
    SimLog::Add(ok ? "MCP 响应已回传服务端" : "MCP 响应回传失败（连接已断开）");
    return ok;
}

std::string XzClient::ActivationCode() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return activation_code_;
}

std::string XzClient::SessionId() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return session_id_;
}
