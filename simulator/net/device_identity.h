/**
 * 模拟器设备身份（真实持久化，不伪造激活结果）。
 *
 * Device-Id 需要 MAC 形式，Client-Id 需要 UUID；PC 上没有 ESP32 eFuse，
 * 因此首次运行生成一份本地虚拟设备身份（本地管理位 MAC + 随机 UUID），
 * 之后固定复用，保存在 %APPDATA%\xiaozhi-sim\device.json。
 *
 * 激活仍然必须走官方 OTA 接口并输入真机/虚拟设备激活码，不绕过认证。
 */
#ifndef SIM_DEVICE_IDENTITY_H
#define SIM_DEVICE_IDENTITY_H

#include <string>

struct DeviceIdentity {
    std::string mac;          // "02:xx:xx:xx:xx:xx" -> HTTP Header Device-Id
    std::string uuid;         // UUID v4           -> HTTP Header Client-Id
    std::string board_type = "esp32-s3-touch-amoled-2.16";
    std::string board_name = "Waveshare ESP32-S3-Touch-AMOLED-2.16";
    std::string app_version = "2.6.0";
    std::string websocket_url;
    std::string websocket_token;
};

// 载入或生成身份；失败返回 false 并写日志。
bool IdentityInitialize();
const DeviceIdentity& Identity();

// 激活成功后缓存 websocket 配置，避免每次重新激活。
void IdentitySaveWebSocket(const std::string& url, const std::string& token);

std::string IdentityFilePath();

#endif  // SIM_DEVICE_IDENTITY_H
