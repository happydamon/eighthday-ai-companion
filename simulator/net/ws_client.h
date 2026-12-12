/**
 * WinHTTP WebSocket 客户端（wss 支持）。
 *
 * 只有网络线程与发送锁，不接触 LVGL；回调里只允许投递事件。
 */
#ifndef SIM_WS_CLIENT_H
#define SIM_WS_CLIENT_H

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <winhttp.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

class WebSocketClient {
public:
    using TextCallback = std::function<void(const std::string&)>;
    using BinaryCallback = std::function<void(const uint8_t*, std::size_t)>;
    using CloseCallback = std::function<void(const std::string&)>;

    WebSocketClient() = default;
    ~WebSocketClient();

    WebSocketClient(const WebSocketClient&) = delete;
    WebSocketClient& operator=(const WebSocketClient&) = delete;

    void SetCallbacks(TextCallback text, BinaryCallback binary, CloseCallback close);

    bool Connect(const std::string& url,
                 const std::vector<std::pair<std::string, std::string>>& headers,
                 std::string& error);
    bool SendText(const std::string& payload);
    void Close(const std::string& reason);

    bool IsOpen() const { return open_.load(); }

private:
    void ReceiveLoop();
    void Cleanup();

    HINTERNET session_ = nullptr;
    HINTERNET connect_ = nullptr;
    HINTERNET websocket_ = nullptr;
    std::thread thread_;
    std::atomic<bool> open_{false};
    std::atomic<bool> closing_{false};
    std::mutex send_mutex_;

    TextCallback on_text_;
    BinaryCallback on_binary_;
    CloseCallback on_close_;
};

#endif  // SIM_WS_CLIENT_H
