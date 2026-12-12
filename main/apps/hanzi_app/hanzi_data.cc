#include "hanzi_data.h"

#include <esp_log.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>

#ifdef ESP_PLATFORM
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "board.h"
#include "network_interface.h"
#endif

namespace hanzi {
namespace {

constexpr const char* kTag = "HanziData";
constexpr size_t kOnlineCacheMax = 16; /* 内存 LRU 上限（PSRAM/堆内约 40~60KB） */
constexpr size_t kFetchQueueMax = 8;
constexpr size_t kMaxCharList = 64;
constexpr uint32_t kBackoffBaseMs = 1000;
constexpr uint32_t kBackoffMaxMs = 15000;
constexpr int kCoord = 1000;

/* 多镜像实时获取，任一成功即返回（均实测支持直连 HTTPS，无需代理） */
constexpr std::array<const char*, 4> kCdnTemplates = {
    "https://cdn.jsdelivr.net/npm/hanzi-writer-data@2.0.1/%s.json",
    "https://fastly.jsdelivr.net/npm/hanzi-writer-data@2.0.1/%s.json",
    "https://gcore.jsdelivr.net/npm/hanzi-writer-data@2.0.1/%s.json",
    "https://unpkg.com/hanzi-writer-data@2.0.1/%s.json",
};

/* 无内置字表：仅记录本次会话用户实时学过的字，不含任何预置字。 */
using Clock = std::chrono::steady_clock;

struct OnlineEntry {
    std::shared_ptr<const Glyph> glyph;
    uint32_t stamp = 0;
};

std::mutex g_list_mutex;
std::vector<char32_t> g_chars;
bool g_initialized = false;

std::mutex g_online_mutex;
std::condition_variable g_fetch_cv;
std::map<char32_t, OnlineEntry> g_online_glyphs;
std::map<char32_t, FetchState> g_online_states;
std::map<char32_t, std::string> g_online_errors;
std::deque<char32_t> g_fetch_queue;
std::unordered_map<char32_t, Clock::time_point> g_fetch_retry_after;
std::unordered_map<char32_t, int> g_fetch_failures;
uint32_t g_online_stamp = 0;
uint32_t g_fetch_generation = 0;
unsigned g_online_revision = 0;
HttpGetter g_http_getter;
std::mutex g_worker_mutex;
std::atomic<bool> g_worker_active{false};

void EnsureListInitializedLocked() { g_initialized = true; }

#ifdef ESP_PLATFORM
bool DefaultHttpGet(const std::string& url, std::string& body, std::string& error) {
    constexpr size_t kMaxHanziBodyBytes = 64 * 1024;
    std::lock_guard<std::mutex> net_lock(HttpGateMutex());
    auto network = Board::GetInstance().GetNetwork();
    if (network == nullptr) {
        error = "网络未就绪";
        return false;
    }
    auto http = network->CreateHttp(0);
    if (http == nullptr) {
        error = "创建 HTTP 客户端失败";
        return false;
    }
    http->SetTimeout(10000);
    http->SetHeader("Accept", "application/json");
    http->SetHeader("User-Agent", "XiaoZhi/2.6");
    auto opened = http->Open("GET", url);
    if (!opened) {
        error = opened.error().ToString();
        return false;
    }
    auto status = http->GetStatusCode();
    if (!status || *status != 200) {
        error = status ? ("HTTP " + std::to_string(*status)) : "读取 HTTP 状态失败";
        http->Close();
        return false;
    }
    body.clear();
    /* 预分配 >1024B，确保响应缓冲区直接落入 PSRAM 而非内部 SRAM */
    body.reserve(4096);
    char buf[1024];
    while (body.size() < kMaxHanziBodyBytes) {
        const size_t want = std::min(sizeof(buf), kMaxHanziBodyBytes - body.size());
        auto n = http->Read(buf, want);
        if (!n) {
            error = "读取字形数据失败";
            http->Close();
            return false;
        }
        if (*n == 0) {
            break;
        }
        body.append(buf, static_cast<size_t>(*n));
    }
    http->Close();
    return !body.empty();
}
#endif

std::string UrlEncode(char32_t code) {
    const std::string utf8 = ToUtf8(code);
    static const char* kHex = "0123456789ABCDEF";
    std::string out;
    out.reserve(utf8.size() * 3);
    for (unsigned char ch : utf8) {
        out += '%';
        out += kHex[(ch >> 4) & 0x0F];
        out += kHex[ch & 0x0F];
    }
    return out;
}

struct PointF {
    float x = 0.0f;
    float y = 0.0f;
};

struct PathToken {
    char cmd = 0;
    float value = 0.0f;
};

std::vector<PathToken> TokenizePath(const std::string& path) {
    std::vector<PathToken> tokens;
    tokens.reserve(path.size() / 4);
    char cmd = 0;
    size_t i = 0;
    while (i < path.size()) {
        const char ch = path[i];
        if (std::strchr("MmLlQqCcZzHhVv", ch) != nullptr) {
            cmd = ch;
            if (cmd == 'Z' || cmd == 'z') {
                tokens.push_back(PathToken{cmd, 0.0f});
            }
            ++i;
            continue;
        }
        if (ch == ' ' || ch == ',' || ch == '\t' || ch == '\r' || ch == '\n') {
            ++i;
            continue;
        }
        char* end = nullptr;
        const float value = std::strtof(path.c_str() + i, &end);
        if (end == path.c_str() + i) {
            ++i;
            continue;
        }
        tokens.push_back(PathToken{cmd, value});
        i = static_cast<size_t>(end - path.c_str());
    }
    return tokens;
}

void PushPoint(std::vector<PointF>& points, float x, float y) {
    if (!points.empty() && std::fabs(points.back().x - x) < 0.5f &&
        std::fabs(points.back().y - y) < 0.5f) {
        return;
    }
    points.push_back(PointF{x, y});
}

std::vector<std::vector<PointF>> ParsePath(const std::string& path) {
    const auto tokens = TokenizePath(path);
    std::vector<std::vector<PointF>> polys;
    std::vector<PointF> cur;
    float x = 0.0f;
    float y = 0.0f;
    float start_x = 0.0f;
    float start_y = 0.0f;
    size_t i = 0;
    while (i < tokens.size()) {
        const char raw = tokens[i].cmd;
        const char cmd = static_cast<char>(std::toupper(static_cast<unsigned char>(raw)));
        const bool rel = raw >= 'a' && raw <= 'z';
        if (cmd == 'Z') {
            if (!cur.empty()) {
                polys.push_back(std::move(cur));
                cur.clear();
            }
            x = start_x;
            y = start_y;
            ++i;
            continue;
        }
        int need = 0;
        if (cmd == 'M' || cmd == 'L') {
            need = 2;
        } else if (cmd == 'Q') {
            need = 4;
        } else if (cmd == 'C') {
            need = 6;
        } else if (cmd == 'H' || cmd == 'V') {
            need = 1;
        } else {
            ++i;
            continue;
        }
        const size_t need_u = static_cast<size_t>(need);
        if (need_u > tokens.size() || i > tokens.size() - need_u) {
            break;
        }
        float values[6] = {};
        for (int k = 0; k < need; ++k) {
            values[k] = tokens[i + static_cast<size_t>(k)].value;
        }
        i += need_u;
        if (cmd == 'M') {
            float px = values[0];
            float py = values[1];
            if (rel) {
                px += x;
                py += y;
            }
            if (!cur.empty()) {
                polys.push_back(std::move(cur));
                cur.clear();
            }
            x = px;
            y = py;
            start_x = x;
            start_y = y;
            PushPoint(cur, x, y);
        } else if (cmd == 'L') {
            float px = values[0];
            float py = values[1];
            if (rel) {
                px += x;
                py += y;
            }
            x = px;
            y = py;
            PushPoint(cur, x, y);
        } else if (cmd == 'H' || cmd == 'V') {
            if (cmd == 'H') {
                x = rel ? x + values[0] : values[0];
            } else {
                y = rel ? y + values[0] : values[0];
            }
            PushPoint(cur, x, y);
        } else if (cmd == 'Q') {
            float x1 = values[0];
            float y1 = values[1];
            float x2 = values[2];
            float y2 = values[3];
            if (rel) {
                x1 += x;
                y1 += y;
                x2 += x;
                y2 += y;
            }
            /* 4 段二次贝塞尔细分：200×200 画布上完全平滑且顶点数少 33%，光栅更快。 */
            for (int step = 1; step <= 4; ++step) {
                const float t = step * 0.25f;
                const float mt = 1.0f - t;
                PushPoint(cur, mt * mt * x + 2.0f * mt * t * x1 + t * t * x2,
                          mt * mt * y + 2.0f * mt * t * y1 + t * t * y2);
            }
            x = x2;
            y = y2;
        } else if (cmd == 'C') {
            float x1 = values[0];
            float y1 = values[1];
            float x2 = values[2];
            float y2 = values[3];
            float x3 = values[4];
            float y3 = values[5];
            if (rel) {
                x1 += x;
                y1 += y;
                x2 += x;
                y2 += y;
                x3 += x;
                y3 += y;
            }
            for (int step = 1; step <= 6; ++step) {
                const float t = step / 6.0f;
                const float mt = 1.0f - t;
                PushPoint(cur,
                          mt * mt * mt * x + 3.0f * mt * mt * t * x1 + 3.0f * mt * t * t * x2 +
                              t * t * t * x3,
                          mt * mt * mt * y + 3.0f * mt * mt * t * y1 + 3.0f * mt * t * t * y2 +
                              t * t * t * y3);
            }
            x = x3;
            y = y3;
        }
    }
    if (!cur.empty()) {
        polys.push_back(std::move(cur));
    }
    return polys;
}

/* 零 DOM 流式 JSON 扫描器：直接解析 strokes 与 medians，不创建任何 cJSON 节点，
 * 避免 20+ 画繁字（如 饕/靡）占用 60~80KB 内部 SRAM 导致 OOM。 */
class StrokeJsonCursor {
public:
    explicit StrokeJsonCursor(const std::string& src)
        : cur_(src.data()), end_(src.data() + src.size()) {}

    void SkipWs() {
        while (cur_ < end_ && (*cur_ == ' ' || *cur_ == '\t' || *cur_ == '\r' || *cur_ == '\n')) {
            ++cur_;
        }
    }

    bool Consume(char ch) {
        SkipWs();
        if (cur_ < end_ && *cur_ == ch) {
            ++cur_;
            return true;
        }
        return false;
    }

    char Peek() {
        SkipWs();
        return cur_ < end_ ? *cur_ : '\0';
    }

    bool ReadString(std::string& out) {
        SkipWs();
        if (cur_ >= end_ || *cur_ != '"') {
            return false;
        }
        ++cur_;
        out.clear();
        while (cur_ < end_) {
            const char c = *cur_++;
            if (c == '"') {
                return true;
            }
            if (c == '\\' && cur_ < end_) {
                const char esc = *cur_++;
                switch (esc) {
                    case '"':
                    case '\\':
                    case '/':
                        out.push_back(esc);
                        break;
                    case 'n':
                        out.push_back('\n');
                        break;
                    case 'r':
                        out.push_back('\r');
                        break;
                    case 't':
                        out.push_back('\t');
                        break;
                    default:
                        out.push_back(esc);
                        break;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

    bool ReadNumber(float& out) {
        SkipWs();
        if (cur_ >= end_) {
            return false;
        }
        char* stop = nullptr;
        out = std::strtof(cur_, &stop);
        if (stop == cur_) {
            return false;
        }
        cur_ = stop;
        return true;
    }

    bool SkipValue(int depth = 0) {
        if (depth > 24) {
            return false;
        }
        const char c = Peek();
        if (c == '\0') {
            return false;
        }
        if (c == '"') {
            std::string dummy;
            return ReadString(dummy);
        }
        if (c == '{') {
            ++cur_;
            if (Consume('}')) {
                return true;
            }
            std::string key;
            while (cur_ < end_) {
                if (!ReadString(key) || !Consume(':') || !SkipValue(depth + 1)) {
                    return false;
                }
                if (Consume('}')) {
                    return true;
                }
                if (!Consume(',')) {
                    return false;
                }
            }
            return false;
        }
        if (c == '[') {
            ++cur_;
            if (Consume(']')) {
                return true;
            }
            while (cur_ < end_) {
                if (!SkipValue(depth + 1)) {
                    return false;
                }
                if (Consume(']')) {
                    return true;
                }
                if (!Consume(',')) {
                    return false;
                }
            }
            return false;
        }
        while (cur_ < end_ && *cur_ != ',' && *cur_ != ']' && *cur_ != '}' && *cur_ != ' ' &&
               *cur_ != '\t' && *cur_ != '\r' && *cur_ != '\n') {
            ++cur_;
        }
        return true;
    }

private:
    const char* cur_;
    const char* end_;
};

bool ParseOnlineGlyph(const std::string& body, char32_t code, Glyph& out) {
    StrokeJsonCursor cur(body);
    if (!cur.Consume('{')) {
        return false;
    }

    std::vector<std::vector<PointF>> outlines;
    std::vector<std::vector<PointF>> meds;
    std::string key;
    std::string path_str;
    path_str.reserve(1200);

    if (!cur.Consume('}')) {
        for (;;) {
            if (!cur.ReadString(key) || !cur.Consume(':')) {
                return false;
            }
            if (key == "strokes") {
                if (!cur.Consume('[')) {
                    return false;
                }
                if (!cur.Consume(']')) {
                    for (;;) {
                        if (!cur.ReadString(path_str)) {
                            return false;
                        }
                        const auto polys = ParsePath(path_str);
                        if (polys.empty()) {
                            return false;
                        }
                        size_t best = 0;
                        for (size_t p = 1; p < polys.size(); ++p) {
                            if (polys[p].size() > polys[best].size()) {
                                best = p;
                            }
                        }
                        std::vector<PointF> outline;
                        outline.reserve(polys[best].size());
                        for (const auto& point : polys[best]) {
                            outline.push_back(PointF{point.x, 900.0f - point.y});
                        }
                        outlines.push_back(std::move(outline));
                        if (cur.Consume(']')) {
                            break;
                        }
                        if (!cur.Consume(',')) {
                            return false;
                        }
                    }
                }
            } else if (key == "medians") {
                if (!cur.Consume('[')) {
                    return false;
                }
                if (!cur.Consume(']')) {
                    for (;;) {
                        if (!cur.Consume('[')) {
                            return false;
                        }
                        std::vector<PointF> med;
                        if (!cur.Consume(']')) {
                            for (;;) {
                                if (!cur.Consume('[')) {
                                    return false;
                                }
                                float px = 0.0f;
                                float py = 0.0f;
                                if (!cur.ReadNumber(px) || !cur.Consume(',') ||
                                    !cur.ReadNumber(py)) {
                                    return false;
                                }
                                /* 兼容可能存在的多余元素 */
                                while (!cur.Consume(']')) {
                                    if (!cur.Consume(',') || !cur.SkipValue()) {
                                        return false;
                                    }
                                }
                                med.push_back(PointF{px, 900.0f - py});
                                if (cur.Consume(']')) {
                                    break;
                                }
                                if (!cur.Consume(',')) {
                                    return false;
                                }
                            }
                        }
                        if (med.empty()) {
                            return false;
                        }
                        meds.push_back(std::move(med));
                        if (cur.Consume(']')) {
                            break;
                        }
                        if (!cur.Consume(',')) {
                            return false;
                        }
                    }
                }
            } else {
                if (!cur.SkipValue()) {
                    return false;
                }
            }
            if (cur.Consume('}')) {
                break;
            }
            if (!cur.Consume(',')) {
                return false;
            }
        }
    }

    if (outlines.empty() || outlines.size() != meds.size()) {
        return false;
    }
    const int count = static_cast<int>(outlines.size());

    float min_x = 1e9f;
    float max_x = -1e9f;
    float min_y = 1e9f;
    float max_y = -1e9f;
    auto track = [&](const std::vector<PointF>& points) {
        for (const auto& point : points) {
            min_x = std::min(min_x, point.x);
            max_x = std::max(max_x, point.x);
            min_y = std::min(min_y, point.y);
            max_y = std::max(max_y, point.y);
        }
    };
    for (const auto& points : outlines) {
        track(points);
    }
    for (const auto& points : meds) {
        track(points);
    }
    const float width = std::max(max_x - min_x, 1e-3f);
    const float height = std::max(max_y - min_y, 1e-3f);
    const float scale = (static_cast<float>(kCoord) * 0.90f) / std::max(width, height);
    const float off_x = (static_cast<float>(kCoord) - width * scale) * 0.5f;
    const float off_y = (static_cast<float>(kCoord) - height * scale) * 0.5f;
    auto convert = [&](const std::vector<PointF>& points) {
        std::vector<Point> result;
        result.reserve(points.size());
        for (const auto& point : points) {
            float dx = (point.x - min_x) * scale + off_x;
            float dy = (point.y - min_y) * scale + off_y;
            if (!std::isfinite(dx)) {
                dx = 0.0f;
            }
            if (!std::isfinite(dy)) {
                dy = 0.0f;
            }
            dx = std::clamp(dx, 0.0f, static_cast<float>(kCoord));
            dy = std::clamp(dy, 0.0f, static_cast<float>(kCoord));
            result.push_back(Point{static_cast<int16_t>(std::lround(dx)),
                                   static_cast<int16_t>(std::lround(dy))});
        }
        return result;
    };

    out = Glyph();
    out.code = code;
    out.strokes.reserve(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i) {
        Stroke stroke;
        stroke.median = convert(meds[static_cast<size_t>(i)]);
        stroke.outline = convert(outlines[static_cast<size_t>(i)]);
        out.strokes.push_back(std::move(stroke));
    }
    return out.valid();
}

uint32_t BackoffMs(int failures) {
    const int shift = std::clamp(failures - 1, 0, 4);
    return std::min(kBackoffMaxMs, kBackoffBaseMs << shift);
}

void FetchNow(char32_t code, uint32_t generation) {
    HttpGetter getter;
    {
        std::lock_guard<std::mutex> lock(g_online_mutex);
        getter = g_http_getter;
    }
#ifdef ESP_PLATFORM
    if (!getter) {
        getter = DefaultHttpGet;
    }
#endif

    std::string body;
    std::string last_error;
    bool ok = false;
    if (!getter) {
        last_error = "未配置网络接口";
        ESP_LOGW(kTag, "在线字形不可用：未配置 HTTP 实现 U+%04X", static_cast<unsigned>(code));
    } else {
        const std::string encoded = UrlEncode(code);
        for (const char* tmpl : kCdnTemplates) {
            {
                std::lock_guard<std::mutex> lock(g_online_mutex);
                if (generation != g_fetch_generation) {
                    return;
                }
            }
            char url[192];
            std::snprintf(url, sizeof(url), tmpl, encoded.c_str());
            std::string error;
            body.clear();
            if (getter(url, body, error) && !body.empty()) {
                ok = true;
                break;
            }
            last_error = error;
            ESP_LOGW(kTag, "字形源失败 U+%04X (%s): %s", static_cast<unsigned>(code), url,
                     error.c_str());
        }
    }

    auto parsed_glyph = std::make_shared<Glyph>();
    const bool parsed = ok && ParseOnlineGlyph(body, code, *parsed_glyph);
    if (ok && !parsed) {
        last_error = "字形数据格式异常";
    }

    bool ready = false;
    {
        std::lock_guard<std::mutex> lock(g_online_mutex);
        if (generation != g_fetch_generation) {
            ESP_LOGW(kTag, "在线字形结果已过期，丢弃 U+%04X", static_cast<unsigned>(code));
            return;
        }
        if (parsed) {
            if (g_online_glyphs.find(code) == g_online_glyphs.end() &&
                g_online_glyphs.size() >= kOnlineCacheMax) {
                auto victim = g_online_glyphs.begin();
                for (auto it = g_online_glyphs.begin(); it != g_online_glyphs.end(); ++it) {
                    if (it->second.stamp < victim->second.stamp) {
                        victim = it;
                    }
                }
                g_online_states.erase(victim->first);
                g_online_glyphs.erase(victim);
            }
            OnlineEntry entry;
            entry.glyph = std::move(parsed_glyph);
            entry.stamp = ++g_online_stamp;
            g_online_glyphs[code] = std::move(entry);
            g_online_states[code] = FetchState::kReady;
            g_online_errors.erase(code);
            g_fetch_failures.erase(code);
            g_fetch_retry_after.erase(code);
            ++g_online_revision;
            ready = true;
        } else {
            g_online_states[code] = FetchState::kFailed;
            g_online_errors[code] = last_error.empty() ? "网络获取失败" : last_error;
            const int failures = ++g_fetch_failures[code];
            g_fetch_retry_after[code] =
                Clock::now() + std::chrono::milliseconds(BackoffMs(failures));
            ++g_online_revision;
        }
    }
    if (ready) {
        ESP_LOGI(kTag, "实时字形就绪 U+%04X (%s)", static_cast<unsigned>(code),
                 ToUtf8(code).c_str());
    }
}

void FetchWorker() {
    for (;;) {
        char32_t code = 0;
        uint32_t generation = 0;
        {
            std::unique_lock<std::mutex> lock(g_online_mutex);
            g_fetch_cv.wait(lock, []() { return !g_fetch_queue.empty(); });
            /* 始终优先取队头（最新请求插在队头），用户连按切字时立刻拉当前字！ */
            code = g_fetch_queue.front();
            g_fetch_queue.pop_front();
            generation = g_fetch_generation;
        }
        FetchNow(code, generation);
    }
}

#ifdef ESP_PLATFORM
void FetchTask(void*) { FetchWorker(); }
#endif

bool EnsureFetchWorker() {
    std::lock_guard<std::mutex> lock(g_worker_mutex);
    if (g_worker_active.load()) {
        return true;
    }
#ifdef ESP_PLATFORM
    bool created = xTaskCreateWithCaps(FetchTask, "hanzi_fetch", 10240, nullptr, 2, nullptr,
                                       MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
    if (!created) {
        created = xTaskCreate(FetchTask, "hanzi_fetch", 8192, nullptr, 2, nullptr) == pdPASS;
    }
    if (!created) {
        ESP_LOGE(kTag, "无法创建在线字形后台任务");
        return false;
    }
#else
    std::thread(FetchWorker).detach();
#endif
    g_worker_active.store(true);
    return true;
}

}  // namespace

bool EnsureOpen() {
    std::lock_guard<std::mutex> lock(g_list_mutex);
    EnsureListInitializedLocked();
    return true;
}

bool IsOpen() {
    std::lock_guard<std::mutex> lock(g_list_mutex);
    EnsureListInitializedLocked();
    return true;
}

const std::vector<char32_t>& CharList() {
    std::lock_guard<std::mutex> lock(g_list_mutex);
    EnsureListInitializedLocked();
    return g_chars;
}

std::vector<char32_t> CharListSnapshot() {
    std::lock_guard<std::mutex> lock(g_list_mutex);
    EnsureListInitializedLocked();
    return g_chars;
}

void AddToCharList(char32_t code) {
    if (!IsCjkHanzi(code)) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_list_mutex);
    EnsureListInitializedLocked();
    if (std::find(g_chars.begin(), g_chars.end(), code) != g_chars.end()) {
        return;
    }
    if (g_chars.size() >= kMaxCharList) {
        g_chars.pop_back();
    }
    /* 把用户新请求的字插在列表最前面，便于回看与切字 */
    g_chars.insert(g_chars.begin(), code);
}

size_t PackSize() {
    std::lock_guard<std::mutex> lock(g_online_mutex);
    return g_online_glyphs.size();
}

std::shared_ptr<const Glyph> LoadSnapshot(char32_t code) {
    std::lock_guard<std::mutex> lock(g_online_mutex);
    const auto it = g_online_glyphs.find(code);
    if (it != g_online_glyphs.end() && it->second.glyph != nullptr && it->second.glyph->valid()) {
        it->second.stamp = ++g_online_stamp;
        return it->second.glyph;
    }
    return nullptr;
}

const Glyph* Load(char32_t code) {
    static thread_local std::shared_ptr<const Glyph> snapshot;
    snapshot = LoadSnapshot(code);
    return snapshot.get();
}

void SetHttpGetter(HttpGetter getter) {
    std::lock_guard<std::mutex> lock(g_online_mutex);
    g_http_getter = std::move(getter);
}

std::mutex& HttpGateMutex() {
    static std::mutex mutex;
    return mutex;
}

FetchState GetFetchState(char32_t code) {
    std::lock_guard<std::mutex> lock(g_online_mutex);
    const auto git = g_online_glyphs.find(code);
    if (git != g_online_glyphs.end() && git->second.glyph != nullptr &&
        git->second.glyph->valid()) {
        return FetchState::kReady;
    }
    const auto it = g_online_states.find(code);
    return it == g_online_states.end() ? FetchState::kNone : it->second;
}

std::string GetLastFetchError(char32_t code) {
    std::lock_guard<std::mutex> lock(g_online_mutex);
    const auto it = g_online_errors.find(code);
    return it == g_online_errors.end() ? std::string() : it->second;
}

unsigned OnlineRevision() {
    std::lock_guard<std::mutex> lock(g_online_mutex);
    return g_online_revision;
}

void FetchAsync(char32_t code, bool force_retry) {
    if (!IsCjkHanzi(code)) {
        return;
    }
    uint32_t generation = 0;
    {
        std::lock_guard<std::mutex> lock(g_online_mutex);
        if (!force_retry && g_online_glyphs.count(code) != 0) {
            return;
        }
        const auto state_it = g_online_states.find(code);
        if (state_it != g_online_states.end() && state_it->second == FetchState::kFetching) {
            /* 已在队列中则提到队头，保证当前正在看的字最先下载 */
            auto qit = std::find(g_fetch_queue.begin(), g_fetch_queue.end(), code);
            if (qit != g_fetch_queue.end() && qit != g_fetch_queue.begin()) {
                g_fetch_queue.erase(qit);
                g_fetch_queue.push_front(code);
            }
            return;
        }
        if (!force_retry && state_it != g_online_states.end() &&
            state_it->second == FetchState::kFailed) {
            const auto retry_it = g_fetch_retry_after.find(code);
            if (retry_it != g_fetch_retry_after.end() && Clock::now() < retry_it->second) {
                return;
            }
        }
        if (force_retry) {
            g_online_glyphs.erase(code);
            g_fetch_failures.erase(code);
            g_fetch_retry_after.erase(code);
            g_online_errors.erase(code);
        }
        auto qit = std::find(g_fetch_queue.begin(), g_fetch_queue.end(), code);
        if (qit != g_fetch_queue.end()) {
            g_fetch_queue.erase(qit);
        }
        while (g_fetch_queue.size() >= kFetchQueueMax) {
            const char32_t dropped = g_fetch_queue.back();
            g_fetch_queue.pop_back();
            if (g_online_states[dropped] == FetchState::kFetching) {
                g_online_states[dropped] = FetchState::kNone;
            }
        }
        g_fetch_queue.push_front(code);
        g_online_states[code] = FetchState::kFetching;
        generation = g_fetch_generation;
        ++g_online_revision;
    }
    if (!EnsureFetchWorker()) {
        std::lock_guard<std::mutex> lock(g_online_mutex);
        if (generation != g_fetch_generation) {
            return;
        }
        auto qit = std::find(g_fetch_queue.begin(), g_fetch_queue.end(), code);
        if (qit != g_fetch_queue.end()) {
            g_fetch_queue.erase(qit);
        }
        g_online_states[code] = FetchState::kFailed;
        g_online_errors[code] = "后台任务启动失败";
        ++g_online_revision;
        return;
    }
    g_fetch_cv.notify_one();
}

void ClearOnlineCache() {
    std::lock_guard<std::mutex> lock(g_online_mutex);
    ++g_fetch_generation;
    g_fetch_queue.clear();
    g_online_glyphs.clear();
    g_online_states.clear();
    g_online_errors.clear();
    g_fetch_retry_after.clear();
    g_fetch_failures.clear();
    ++g_online_revision;
}

bool IsCjkHanzi(char32_t code) {
    return (code >= 0x4E00 && code <= 0x9FFF) || (code >= 0x3400 && code <= 0x4DBF) ||
           (code >= 0xF900 && code <= 0xFAFF) || (code >= 0x20000 && code <= 0x2A6DF);
}

std::string ToUtf8(char32_t code) {
    std::string out;
    if (code < 0x80) {
        out.push_back(static_cast<char>(code));
    } else if (code < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (code >> 6)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    } else if (code < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (code >> 12)));
        out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (code >> 18)));
        out.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    }
    return out;
}

char32_t FromUtf8(const std::string& text) {
    if (text.empty()) {
        return 0;
    }
    auto is_cont = [](unsigned char b) { return (b & 0xC0) == 0x80; };
    /* 跳过前导空白与标点；支持「“永”」「永字」以及「风靡的靡」「饕餮的饕」等短语提取目标字。 */
    size_t i = 0;
    char32_t first_hanzi = 0;
    char32_t first_non_ascii = 0;
    bool seen_de_after_hanzi = false;
    while (i < text.size()) {
        const unsigned char c0 = static_cast<unsigned char>(text[i]);
        char32_t cp = 0;
        size_t len = 1;
        if (c0 < 0x80) {
            cp = c0;
            len = 1;
        } else if ((c0 & 0xE0) == 0xC0 && i + 1 < text.size() &&
                   is_cont(static_cast<unsigned char>(text[i + 1]))) {
            cp = static_cast<char32_t>(((c0 & 0x1F) << 6) |
                                       (static_cast<unsigned char>(text[i + 1]) & 0x3F));
            len = 2;
        } else if ((c0 & 0xF0) == 0xE0 && i + 2 < text.size() &&
                   is_cont(static_cast<unsigned char>(text[i + 1])) &&
                   is_cont(static_cast<unsigned char>(text[i + 2]))) {
            cp = static_cast<char32_t>(((c0 & 0x0F) << 12) |
                                       ((static_cast<unsigned char>(text[i + 1]) & 0x3F) << 6) |
                                       (static_cast<unsigned char>(text[i + 2]) & 0x3F));
            len = 3;
        } else if ((c0 & 0xF8) == 0xF0 && i + 3 < text.size() &&
                   is_cont(static_cast<unsigned char>(text[i + 1])) &&
                   is_cont(static_cast<unsigned char>(text[i + 2])) &&
                   is_cont(static_cast<unsigned char>(text[i + 3]))) {
            cp = static_cast<char32_t>(((c0 & 0x07) << 18) |
                                       ((static_cast<unsigned char>(text[i + 1]) & 0x3F) << 12) |
                                       ((static_cast<unsigned char>(text[i + 2]) & 0x3F) << 6) |
                                       (static_cast<unsigned char>(text[i + 3]) & 0x3F));
            len = 4;
        }
        i += len;
        if (IsCjkHanzi(cp)) {
            if (seen_de_after_hanzi && cp != 0x5B57 /* 字 */) {
                return cp;
            }
            if (first_hanzi == 0) {
                first_hanzi = cp;
            } else if (cp == 0x7684 /* 的 */) {
                seen_de_after_hanzi = true;
            }
        }
        if (first_non_ascii == 0 && cp >= 0x80) {
            first_non_ascii = cp;
        }
    }
    return first_hanzi != 0 ? first_hanzi : first_non_ascii;
}

}  // namespace hanzi
