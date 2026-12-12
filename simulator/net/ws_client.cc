#include "ws_client.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {

std::wstring ToWide(const std::string& utf8) {
    if (utf8.empty()) {
        return std::wstring();
    }
    const int size = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, nullptr, 0);
    if (size <= 0) {
        return std::wstring();
    }
    std::wstring wide(static_cast<std::size_t>(size - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, wide.data(), size);
    return wide;
}

std::string WsErrorText(const char* stage) {
    return std::string(stage) + " 失败: WinHTTP 错误 " + std::to_string(GetLastError());
}

void CloseHandleIfValid(HINTERNET& handle) {
    if (handle != nullptr) {
        WinHttpCloseHandle(handle);
        handle = nullptr;
    }
}

}  // namespace

WebSocketClient::~WebSocketClient() { Close("析构"); }

void WebSocketClient::SetCallbacks(TextCallback text, BinaryCallback binary, CloseCallback close) {
    on_text_ = std::move(text);
    on_binary_ = std::move(binary);
    on_close_ = std::move(close);
}

bool WebSocketClient::Connect(const std::string& url,
                              const std::vector<std::pair<std::string, std::string>>& headers,
                              std::string& error) {
    std::wstring wide_url = ToWide(url);
    if (wide_url.empty()) {
        error = "WebSocket URL 为空";
        return false;
    }
    // WinHTTP 只认识 http/https：ws:// -> http://，wss:// -> https://
    if (wide_url.rfind(L"wss://", 0) == 0) {
        wide_url = L"https://" + wide_url.substr(6);
    } else if (wide_url.rfind(L"ws://", 0) == 0) {
        wide_url = L"http://" + wide_url.substr(5);
    }

    URL_COMPONENTS components{};
    components.dwStructSize = sizeof(components);
    wchar_t host[256] = {0};
    wchar_t path[4096] = {0};
    wchar_t extra[2048] = {0};
    components.lpszHostName = host;
    components.dwHostNameLength = 256;
    components.lpszUrlPath = path;
    components.dwUrlPathLength = 4096;
    components.lpszExtraInfo = extra;
    components.dwExtraInfoLength = 2048;
    if (!WinHttpCrackUrl(wide_url.c_str(), 0, 0, &components)) {
        error = WsErrorText("解析 WebSocket URL");
        return false;
    }
    std::wstring target = path;
    if (extra[0] != L'\0') {
        target += extra;
    }
    const bool secure = (components.nScheme == INTERNET_SCHEME_HTTPS);

    session_ = WinHttpOpen(L"xiaozhi-sim/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                           WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (session_ == nullptr) {
        error = WsErrorText("WinHttpOpen");
        return false;
    }
    WinHttpSetTimeouts(session_, 5000, 5000, 10000, 30000);

    connect_ = WinHttpConnect(session_, host, components.nPort, 0);
    if (connect_ == nullptr) {
        error = WsErrorText("WinHttpConnect");
        Cleanup();
        return false;
    }

    HINTERNET request = WinHttpOpenRequest(connect_, L"GET", target.c_str(), nullptr,
                                           WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                           secure ? WINHTTP_FLAG_SECURE : 0);
    if (request == nullptr) {
        error = WsErrorText("WinHttpOpenRequest");
        Cleanup();
        return false;
    }

    std::wstring header_block;
    for (const auto& header : headers) {
        header_block += ToWide(header.first) + L": " + ToWide(header.second) + L"\r\n";
    }
    if (!header_block.empty()) {
        WinHttpAddRequestHeaders(request, header_block.c_str(),
                                 static_cast<DWORD>(header_block.size()),
                                 WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }

    if (!WinHttpSetOption(request, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0)) {
        error = WsErrorText("启用 WebSocket 升级");
        CloseHandleIfValid(request);
        Cleanup();
        return false;
    }

    if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0)) {
        error = WsErrorText("WinHttpSendRequest");
        CloseHandleIfValid(request);
        Cleanup();
        return false;
    }
    if (!WinHttpReceiveResponse(request, nullptr)) {
        error = WsErrorText("WinHttpReceiveResponse");
        CloseHandleIfValid(request);
        Cleanup();
        return false;
    }

    DWORD status = 0;
    DWORD status_size = sizeof(status);
    WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
                        WINHTTP_NO_HEADER_INDEX);
    if (status != 101) {
        error = "WebSocket 握手被拒绝，HTTP 状态 " + std::to_string(status);
        CloseHandleIfValid(request);
        Cleanup();
        return false;
    }

    websocket_ = WinHttpWebSocketCompleteUpgrade(request, 0);
    CloseHandleIfValid(request);
    if (websocket_ == nullptr) {
        error = WsErrorText("WinHttpWebSocketCompleteUpgrade");
        Cleanup();
        return false;
    }

    open_.store(true);
    closing_.store(false);
    thread_ = std::thread(&WebSocketClient::ReceiveLoop, this);
    return true;
}

void WebSocketClient::ReceiveLoop() {
    std::vector<std::uint8_t> buffer(64 * 1024);
    std::string pending_text;

    while (open_.load()) {
        DWORD bytes_read = 0;
        WINHTTP_WEB_SOCKET_BUFFER_TYPE type = WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE;
        const DWORD rc = WinHttpWebSocketReceive(websocket_, buffer.data(),
                                                 static_cast<DWORD>(buffer.size()), &bytes_read,
                                                 &type);
        if (rc != ERROR_SUCCESS) {
            break;
        }
        if (bytes_read > 0) {
            if (type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE ||
                type == WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE) {
                pending_text.append(reinterpret_cast<const char*>(buffer.data()), bytes_read);
                if (type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE) {
                    if (on_text_) {
                        on_text_(pending_text);
                    }
                    pending_text.clear();
                }
            } else if (type == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE ||
                       type == WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE) {
                if (on_binary_) {
                    on_binary_(buffer.data(), bytes_read);
                }
            }
        }
        if (type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) {
            break;
        }
    }

    open_.store(false);
    if (on_close_) {
        on_close_(closing_.load() ? "已主动断开" : "服务端关闭或网络中断");
    }
}

bool WebSocketClient::SendText(const std::string& payload) {
    std::lock_guard<std::mutex> lock(send_mutex_);
    if (!open_.load() || websocket_ == nullptr) {
        return false;
    }
    const DWORD rc = WinHttpWebSocketSend(
        websocket_, WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
        const_cast<char*>(payload.data()), static_cast<DWORD>(payload.size()));
    return rc == ERROR_SUCCESS;
}

void WebSocketClient::Close(const std::string& reason) {
    closing_.store(true);
    open_.store(false);
    if (websocket_ != nullptr) {
        WinHttpWebSocketClose(websocket_, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, nullptr, 0);
    }
    if (thread_.joinable() && thread_.get_id() != std::this_thread::get_id()) {
        thread_.join();
    }
    Cleanup();
    (void)reason;
}

void WebSocketClient::Cleanup() {
    CloseHandleIfValid(websocket_);
    CloseHandleIfValid(connect_);
    CloseHandleIfValid(session_);
}
