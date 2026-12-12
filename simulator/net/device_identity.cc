#include "device_identity.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <string>

#include <cJSON.h>

#include "sim_log.h"

namespace {

DeviceIdentity g_identity;
bool g_initialized = false;

std::string RandomHex(std::size_t bytes) {
    static std::mt19937_64 rng{std::random_device{}()};
    std::uniform_int_distribution<int> dist(0, 255);
    std::string out;
    char buffer[4];
    for (std::size_t i = 0; i < bytes; ++i) {
        std::snprintf(buffer, sizeof(buffer), "%02x", dist(rng));
        out += buffer;
    }
    return out;
}

std::string MakeUuid() {
    const std::string hex = RandomHex(16);
    // 8-4-4-4-12，版本 4 变体 10xx
    std::string uuid = hex.substr(0, 8) + "-" + hex.substr(8, 4) + "-4" + hex.substr(13, 3) + "-" +
                       hex.substr(16, 4) + "-" + hex.substr(20, 12);
    return uuid;
}

std::string MakeMac() {
    const std::string tail = RandomHex(5);
    std::string mac = "02:";
    for (int i = 0; i < 5; ++i) {
        if (i > 0) {
            mac += ":";
        }
        mac += tail.substr(static_cast<std::size_t>(i) * 2, 2);
    }
    return mac;
}

std::filesystem::path StoragePath() {
    const char* appdata = std::getenv("APPDATA");
    std::filesystem::path dir;
    if (appdata != nullptr && appdata[0] != '\0') {
        dir = std::filesystem::path(appdata) / "xiaozhi-sim";
    } else {
        dir = std::filesystem::current_path();
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir / "device.json";
}

bool LoadFromFile(const std::filesystem::path& path) {
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        return false;
    }
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return false;
    }
    std::stringstream buffer;
    buffer << input.rdbuf();
    const std::string text = buffer.str();
    if (text.empty()) {
        return false;
    }
    cJSON* root = cJSON_Parse(text.c_str());
    if (root == nullptr) {
        return false;
    }
    auto read = [root](const char* key) -> std::string {
        const cJSON* item = cJSON_GetObjectItem(root, key);
        return (cJSON_IsString(item) && item->valuestring != nullptr) ? item->valuestring : "";
    };
    g_identity.mac = read("mac");
    g_identity.uuid = read("uuid");
    g_identity.websocket_url = read("websocket_url");
    g_identity.websocket_token = read("websocket_token");
    cJSON_Delete(root);
    return !g_identity.mac.empty() && !g_identity.uuid.empty();
}

bool SaveToFile(const std::filesystem::path& path) {
    cJSON* root = cJSON_CreateObject();
    if (root == nullptr) {
        return false;
    }
    cJSON_AddStringToObject(root, "mac", g_identity.mac.c_str());
    cJSON_AddStringToObject(root, "uuid", g_identity.uuid.c_str());
    cJSON_AddStringToObject(root, "websocket_url", g_identity.websocket_url.c_str());
    cJSON_AddStringToObject(root, "websocket_token", g_identity.websocket_token.c_str());
    cJSON_AddStringToObject(root, "board_type", g_identity.board_type.c_str());
    cJSON_AddStringToObject(root, "app_version", g_identity.app_version.c_str());
    char* text = cJSON_Print(root);
    cJSON_Delete(root);
    if (text == nullptr) {
        return false;
    }
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (output) {
        output << text;
    }
    cJSON_free(text);
    return static_cast<bool>(output);
}

}  // namespace

bool IdentityInitialize() {
    if (g_initialized) {
        return true;
    }
    const auto path = StoragePath();
    const bool loaded = LoadFromFile(path);
    if (!loaded) {
        g_identity.mac = MakeMac();
        g_identity.uuid = MakeUuid();
        g_identity.websocket_url.clear();
        g_identity.websocket_token.clear();
        SaveToFile(path);
        SimLog::Add("已生成本地虚拟设备身份（首次运行）");
    } else {
        SimLog::Add("载入本地设备身份（已激活配置：" +
                    std::string(g_identity.websocket_url.empty() ? "无" : "有") + "）");
    }
    SimLog::Add("Device-Id: " + g_identity.mac + "  Client-Id: " + g_identity.uuid);
    SimLog::Add("身份文件: " + path.string());
    g_initialized = true;
    return true;
}

const DeviceIdentity& Identity() { return g_identity; }

void IdentitySaveWebSocket(const std::string& url, const std::string& token) {
    g_identity.websocket_url = url;
    g_identity.websocket_token = token;
    SaveToFile(StoragePath());
}

std::string IdentityFilePath() { return StoragePath().string(); }
