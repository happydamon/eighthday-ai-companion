/**
 * 极简 HTTP 客户端（WinHTTP），用于设备激活/OTA/天气/在线音乐。
 */
#ifndef SIM_HTTP_CLIENT_H
#define SIM_HTTP_CLIENT_H

#include <memory>
#include <string>
#include <utility>
#include <vector>

struct HttpResult {
    int status = 0;
    std::string body;
    std::string error;

    bool ok() const { return error.empty() && status >= 200 && status < 300; }
};

HttpResult HttpPostJson(const std::string& url, const std::string& body,
                        const std::vector<std::pair<std::string, std::string>>& headers);

/* 简单 GET（天气等只读接口用） */
HttpResult HttpGet(const std::string& url,
                   const std::vector<std::pair<std::string, std::string>>& headers);

/* 流式 GET：不一次性读完整包，由调用方分块拉取（在线音乐用）。
 * Read 返回 >0 字节数、0 表示结束、<0 表示出错。 */
class HttpStreamReader {
public:
    virtual ~HttpStreamReader() = default;
    virtual int Read(char* buffer, size_t size) = 0;
    virtual int Status() const = 0;
};

std::unique_ptr<HttpStreamReader> HttpOpenStream(
    const std::string& url, const std::vector<std::pair<std::string, std::string>>& headers,
    std::string& error);

#endif  // SIM_HTTP_CLIENT_H
