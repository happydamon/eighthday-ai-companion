/**
 * 小智官方服务客户端（PC 实现，复用固件的协议语义）：
 *   1) OTA 接口激活/获取 websocket 配置（真实请求，不伪造成功）；
 *   2) WebSocket 连接（wss，Authorization: Bearer <token>）；
 *   3) 文本对话：listen/detect + text -> stt / tts(sentence_start) / llm。
 *
 * 音频（Opus）阶段 3 再接；本阶段收到二进制帧只做计数与日志，不假装播放。
 * 所有状态与对话内容都写入 SimLog，供界面显示。
 */
#ifndef SIM_XZ_CLIENT_H
#define SIM_XZ_CLIENT_H

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "ws_client.h"

class XzClient {
public:
    static XzClient& Get();

    void Initialize();

    // 后台线程：OTA 激活（必要时等待用户输入激活码）-> WebSocket 连接。
    void Connect();
    void Disconnect();

    bool SendText(const std::string& text);
    /* 把本地 MCP 工具的 JSON-RPC 响应按 "mcp" 消息回给服务端 */
    bool SendMcpMessage(const std::string& payload);
    bool IsConnected() const { return connected_.load(); }
    bool IsConnecting() const { return connecting_.load(); }

    using ChatTextCallback = std::function<void(const char* role, const std::string& text)>;
    int RegisterChatTextCallback(ChatTextCallback callback);
    void UnregisterChatTextCallback(int id);

    std::string ActivationCode() const;
    std::string SessionId() const;

private:
    XzClient() = default;
    ~XzClient();

    void Run();
    void SendHello();
    bool PostOta(std::string& websocket_url, std::string& token, std::string& code,
                 std::string& error);
    void HandleText(const std::string& payload);
    void NotifyChatText(const char* role, const std::string& text);
    void HandleBinary(const std::uint8_t* data, std::size_t size);
    void WaitInterruptible(int ms);

    WebSocketClient websocket_;
    std::thread worker_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> connecting_{false};
    std::atomic<bool> connected_{false};

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::string activation_code_;
    std::string session_id_;

    std::atomic<int> audio_frames_{0};
    std::atomic<int> audio_bytes_{0};

    std::mutex chat_text_mutex_;
    std::vector<std::pair<int, ChatTextCallback>> chat_text_callbacks_;
    int next_chat_text_callback_id_ = 1;
};

#endif  // SIM_XZ_CLIENT_H
