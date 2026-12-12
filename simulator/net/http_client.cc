#include "http_client.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <winhttp.h>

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

std::string LastErrorText(const char* stage) {
    return std::string(stage) + " 失败: WinHTTP 错误 " + std::to_string(GetLastError());
}

struct HandleCloser {
    HINTERNET handle = nullptr;
    ~HandleCloser() {
        if (handle != nullptr) {
            WinHttpCloseHandle(handle);
        }
    }
};

}  // namespace

namespace {

HttpResult DoRequest(const wchar_t* method, const std::string& url, const std::string& body,
                     const std::vector<std::pair<std::string, std::string>>& headers) {
    HttpResult result;
    const std::wstring wide_url = ToWide(url);
    if (wide_url.empty()) {
        result.error = "URL 为空或不是合法 UTF-8";
        return result;
    }

    URL_COMPONENTS components{};
    components.dwStructSize = sizeof(components);
    wchar_t host[256] = {0};
    wchar_t path[2048] = {0};
    wchar_t extra[2048] = {0};
    components.lpszHostName = host;
    components.dwHostNameLength = 256;
    components.lpszUrlPath = path;
    components.dwUrlPathLength = 2048;
    components.lpszExtraInfo = extra;
    components.dwExtraInfoLength = 2048;
    if (!WinHttpCrackUrl(wide_url.c_str(), 0, 0, &components)) {
        result.error = LastErrorText("解析 URL");
        return result;
    }

    std::wstring target = path;
    if (extra[0] != L'\0') {
        target += extra;
    }

    HandleCloser session;
    session.handle = WinHttpOpen(L"xiaozhi-sim/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                 WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (session.handle == nullptr) {
        result.error = LastErrorText("WinHttpOpen");
        return result;
    }
    WinHttpSetTimeouts(session.handle, 5000, 5000, 10000, 20000);

    HandleCloser connect;
    connect.handle = WinHttpConnect(session.handle, host, components.nPort, 0);
    if (connect.handle == nullptr) {
        result.error = LastErrorText("WinHttpConnect");
        return result;
    }

    const DWORD flags = (components.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HandleCloser request;
    request.handle = WinHttpOpenRequest(connect.handle, method, target.c_str(), nullptr,
                                        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (request.handle == nullptr) {
        result.error = LastErrorText("WinHttpOpenRequest");
        return result;
    }

    std::wstring header_block;
    for (const auto& header : headers) {
        header_block += ToWide(header.first) + L": " + ToWide(header.second) + L"\r\n";
    }
    if (!header_block.empty()) {
        WinHttpAddRequestHeaders(request.handle, header_block.c_str(),
                                 static_cast<DWORD>(header_block.size()),
                                 WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }

    if (!WinHttpSendRequest(request.handle, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            const_cast<char*>(body.data()), static_cast<DWORD>(body.size()),
                            static_cast<DWORD>(body.size()), 0)) {
        result.error = LastErrorText("WinHttpSendRequest");
        return result;
    }
    if (!WinHttpReceiveResponse(request.handle, nullptr)) {
        result.error = LastErrorText("WinHttpReceiveResponse");
        return result;
    }

    DWORD status = 0;
    DWORD status_size = sizeof(status);
    WinHttpQueryHeaders(request.handle,
                        WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size, WINHTTP_NO_HEADER_INDEX);
    result.status = static_cast<int>(status);

    DWORD available = 0;
    while (WinHttpQueryDataAvailable(request.handle, &available) && available > 0) {
        std::string chunk(available, '\0');
        DWORD read = 0;
        if (!WinHttpReadData(request.handle, chunk.data(), available, &read)) {
            break;
        }
        chunk.resize(read);
        result.body += chunk;
    }
    return result;
}

}  // namespace

HttpResult HttpPostJson(const std::string& url, const std::string& body,
                        const std::vector<std::pair<std::string, std::string>>& headers) {
    return DoRequest(L"POST", url, body, headers);
}

HttpResult HttpGet(const std::string& url,
                   const std::vector<std::pair<std::string, std::string>>& headers) {
    return DoRequest(L"GET", url, std::string(), headers);
}

namespace {

/* 持有一条尚未读完的 HTTP 响应连接。 */
class WinHttpStreamReader : public HttpStreamReader {
public:
    WinHttpStreamReader(HINTERNET session, HINTERNET connect, HINTERNET request, int status)
        : session_(session), connect_(connect), request_(request), status_(status) {}

    ~WinHttpStreamReader() override {
        if (request_ != nullptr) {
            WinHttpCloseHandle(request_);
        }
        if (connect_ != nullptr) {
            WinHttpCloseHandle(connect_);
        }
        if (session_ != nullptr) {
            WinHttpCloseHandle(session_);
        }
    }

    int Read(char* buffer, size_t size) override {
        if (request_ == nullptr || buffer == nullptr || size == 0) {
            return 0;
        }
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request_, &available)) {
            return -1;
        }
        if (available == 0) {
            return 0;
        }
        const DWORD want = static_cast<DWORD>(available < size ? available : size);
        DWORD read = 0;
        if (!WinHttpReadData(request_, buffer, want, &read)) {
            return -1;
        }
        return static_cast<int>(read);
    }

    int Status() const override { return status_; }

private:
    HINTERNET session_ = nullptr;
    HINTERNET connect_ = nullptr;
    HINTERNET request_ = nullptr;
    int status_ = 0;
};

}  // namespace

std::unique_ptr<HttpStreamReader> HttpOpenStream(
    const std::string& url, const std::vector<std::pair<std::string, std::string>>& headers,
    std::string& error) {
    const std::wstring wide_url = ToWide(url);
    if (wide_url.empty()) {
        error = "URL 为空或不是合法 UTF-8";
        return nullptr;
    }

    URL_COMPONENTS components{};
    components.dwStructSize = sizeof(components);
    wchar_t host[256] = {0};
    wchar_t path[2048] = {0};
    wchar_t extra[2048] = {0};
    components.lpszHostName = host;
    components.dwHostNameLength = 256;
    components.lpszUrlPath = path;
    components.dwUrlPathLength = 2048;
    components.lpszExtraInfo = extra;
    components.dwExtraInfoLength = 2048;
    if (!WinHttpCrackUrl(wide_url.c_str(), 0, 0, &components)) {
        error = LastErrorText("解析 URL");
        return nullptr;
    }

    std::wstring target = path;
    if (extra[0] != L'\0') {
        target += extra;
    }

    HINTERNET session = WinHttpOpen(L"xiaozhi-sim/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (session == nullptr) {
        error = LastErrorText("WinHttpOpen");
        return nullptr;
    }
    /* 音乐直链常 302 到 CDN，允许跟随重定向 */
    DWORD redirect_policy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(session, WINHTTP_OPTION_REDIRECT_POLICY, &redirect_policy,
                     sizeof(redirect_policy));
    WinHttpSetTimeouts(session, 5000, 5000, 10000, 15000);

    HINTERNET connect = WinHttpConnect(session, host, components.nPort, 0);
    if (connect == nullptr) {
        error = LastErrorText("WinHttpConnect");
        WinHttpCloseHandle(session);
        return nullptr;
    }

    const DWORD flags = (components.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET request = WinHttpOpenRequest(connect, L"GET", target.c_str(), nullptr,
                                           WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (request == nullptr) {
        error = LastErrorText("WinHttpOpenRequest");
        WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        return nullptr;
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

    if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0) ||
        !WinHttpReceiveResponse(request, nullptr)) {
        error = LastErrorText("请求音频流");
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        return nullptr;
    }

    DWORD status = 0;
    DWORD status_size = sizeof(status);
    WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
                        WINHTTP_NO_HEADER_INDEX);
    if (status < 200 || status >= 300) {
        error = "音频源返回 HTTP " + std::to_string(status);
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        return nullptr;
    }

    return std::make_unique<WinHttpStreamReader>(session, connect, request,
                                                 static_cast<int>(status));
}
