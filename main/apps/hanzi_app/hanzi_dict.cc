#include "hanzi_dict.h"

#include <esp_log.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>

#include "hanzi_data.h"

#ifdef ESP_PLATFORM
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "board.h"
#include "network_interface.h"
#endif

namespace hanzi {
namespace {

constexpr const char* kTag = "HanziDict";
constexpr size_t kDictCacheMax = 16;
constexpr size_t kDictQueueMax = 8;
constexpr uint32_t kDictBackoffBaseMs = 1000;
constexpr uint32_t kDictBackoffMaxMs = 15000;
constexpr const char* kBaiduHanyuUrl =
    "https://hanyu.baidu.com/hanyu/ajax/search_list?wd=%s&from=poem";

using Clock = std::chrono::steady_clock;

struct DictEntry {
    std::shared_ptr<const Info> info;
    uint32_t stamp = 0;
};

std::mutex g_dict_mutex;
std::condition_variable g_dict_cv;
std::map<char32_t, DictEntry> g_dict_cache;
std::map<char32_t, DictFetchState> g_dict_states;
std::map<char32_t, std::string> g_dict_errors;
std::deque<char32_t> g_dict_queue;
std::unordered_map<char32_t, Clock::time_point> g_dict_retry_after;
std::unordered_map<char32_t, int> g_dict_failures;
uint32_t g_dict_stamp = 0;
uint32_t g_dict_generation = 0;
unsigned g_dict_revision = 0;
DictHttpGetter g_dict_http_getter;
std::mutex g_dict_worker_mutex;
std::atomic<bool> g_dict_worker_active{false};

std::string UrlEncodeHanzi(char32_t code) {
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

/* 去除百度汉语字段里的简单 HTML 标签（如 <span>、</span>）并折叠多余空白。 */
std::string CleanText(const char* raw) {
    if (raw == nullptr) {
        return "";
    }
    std::string out;
    out.reserve(std::strlen(raw));
    bool in_tag = false;
    for (const char* p = raw; *p != '\0'; ++p) {
        if (*p == '<') {
            in_tag = true;
            continue;
        }
        if (*p == '>') {
            in_tag = false;
            continue;
        }
        if (!in_tag) {
            if (*p == '\r' || *p == '\n' || *p == '\t') {
                if (!out.empty() && out.back() != ' ') {
                    out.push_back(' ');
                }
            } else {
                out.push_back(*p);
            }
        }
    }
    while (!out.empty() && out.front() == ' ') {
        out.erase(out.begin());
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out;
}

/* 零 DOM 流式 JSON 扫描器：直接原地扫描百度汉语 20~80KB 响应体，不构建 cJSON 树，
 * 避免在 ESP32-S3（SPIRAM_MALLOC_ALWAYSINTERNAL=1024）上耗尽 87KB 内部 SRAM。 */
class DictJsonCursor {
public:
    explicit DictJsonCursor(const std::string& src)
        : cur_(src.data()), end_(src.data() + src.size()) {}

    void SkipWs() {
        while (cur_ < end_ && (*cur_ == ' ' || *cur_ == '\t' || *cur_ == '\r' || *cur_ == '\n')) {
            ++cur_;
        }
    }

    char Peek() {
        SkipWs();
        return cur_ < end_ ? *cur_ : '\0';
    }

    bool Consume(char ch) {
        SkipWs();
        if (cur_ < end_ && *cur_ == ch) {
            ++cur_;
            return true;
        }
        return false;
    }

    static int HexVal(char c) {
        if (c >= '0' && c <= '9') {
            return c - '0';
        }
        if (c >= 'a' && c <= 'f') {
            return c - 'a' + 10;
        }
        if (c >= 'A' && c <= 'F') {
            return c - 'A' + 10;
        }
        return -1;
    }

    bool ReadHex4(uint32_t& out) {
        if (end_ - cur_ < 4) {
            return false;
        }
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            const int h = HexVal(cur_[i]);
            if (h < 0) {
                return false;
            }
            v = (v << 4) | static_cast<uint32_t>(h);
        }
        cur_ += 4;
        out = v;
        return true;
    }

    static void AppendUtf8(std::string& out, uint32_t cp) {
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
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
                    case 'b':
                        out.push_back('\b');
                        break;
                    case 'f':
                        out.push_back('\f');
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
                    case 'u': {
                        uint32_t u1 = 0;
                        if (!ReadHex4(u1)) {
                            return false;
                        }
                        if (u1 >= 0xD800 && u1 <= 0xDBFF && end_ - cur_ >= 6 && cur_[0] == '\\' &&
                            cur_[1] == 'u') {
                            cur_ += 2;
                            uint32_t u2 = 0;
                            if (!ReadHex4(u2)) {
                                return false;
                            }
                            if (u2 >= 0xDC00 && u2 <= 0xDFFF) {
                                u1 = 0x10000 + (((u1 - 0xD800) << 10) | (u2 - 0xDC00));
                            }
                        }
                        AppendUtf8(out, u1);
                        break;
                    }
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

    bool SkipString() {
        SkipWs();
        if (cur_ >= end_ || *cur_ != '"') {
            return false;
        }
        ++cur_;
        while (cur_ < end_) {
            const char c = *cur_++;
            if (c == '"') {
                return true;
            }
            if (c == '\\' && cur_ < end_) {
                ++cur_;
            }
        }
        return false;
    }

    bool ReadInt(int& out) {
        SkipWs();
        if (cur_ >= end_) {
            return false;
        }
        if (*cur_ == '"') {
            std::string s;
            if (!ReadString(s)) {
                return false;
            }
            out = std::atoi(s.c_str());
            return true;
        }
        char* stop = nullptr;
        const long v = std::strtol(cur_, &stop, 10);
        if (stop == cur_) {
            return false;
        }
        cur_ = stop;
        out = static_cast<int>(v);
        return true;
    }

    bool SkipValue(int depth = 0) {
        if (depth > 32) {
            return false;
        }
        const char c = Peek();
        if (c == '\0') {
            return false;
        }
        if (c == '"') {
            return SkipString();
        }
        if (c == '{') {
            ++cur_;
            if (Consume('}')) {
                return true;
            }
            while (cur_ < end_) {
                if (!SkipString() || !Consume(':') || !SkipValue(depth + 1)) {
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

    /* 读取字符串或字符串数组的第 1 项，其余元素跳过。 */
    bool ReadFirstString(std::string& out) {
        out.clear();
        const char c = Peek();
        if (c == '"') {
            std::string raw;
            if (!ReadString(raw)) {
                return false;
            }
            out = CleanText(raw.c_str());
            return true;
        }
        if (c == '[') {
            ++cur_;
            if (Consume(']')) {
                return true;
            }
            bool got = false;
            for (;;) {
                if (!got && Peek() == '"') {
                    std::string raw;
                    if (!ReadString(raw)) {
                        return false;
                    }
                    out = CleanText(raw.c_str());
                    got = true;
                } else if (!SkipValue()) {
                    return false;
                }
                if (Consume(']')) {
                    return true;
                }
                if (!Consume(',')) {
                    return false;
                }
            }
        }
        return SkipValue();
    }

    /* 读取整数或整数/数字字符串数组的第 1 项。 */
    bool ReadFirstInt(int& out) {
        out = 0;
        const char c = Peek();
        if (c == '[') {
            ++cur_;
            if (Consume(']')) {
                return true;
            }
            bool got = false;
            for (;;) {
                if (!got) {
                    const char ic = Peek();
                    if (ic == '"' || ic == '-' || (ic >= '0' && ic <= '9')) {
                        if (!ReadInt(out)) {
                            return false;
                        }
                        got = true;
                    } else if (!SkipValue()) {
                        return false;
                    }
                } else if (!SkipValue()) {
                    return false;
                }
                if (Consume(']')) {
                    return true;
                }
                if (!Consume(',')) {
                    return false;
                }
            }
        }
        if (c == '"' || c == '-' || (c >= '0' && c <= '9')) {
            return ReadInt(out);
        }
        return SkipValue();
    }

private:
    const char* cur_;
    const char* end_;
};

void AppendUnique(std::vector<std::string>& vec, const std::string& val, size_t limit) {
    if (val.empty() || vec.size() >= limit) {
        return;
    }
    if (std::find(vec.begin(), vec.end(), val) == vec.end()) {
        vec.push_back(val);
    }
}

void AppendUniqueWord(std::vector<Word>& vec, const std::string& w, const std::string& note,
                      size_t limit) {
    if (w.empty() || vec.size() >= limit) {
        return;
    }
    for (const auto& existing : vec) {
        if (existing.word == w) {
            return;
        }
    }
    Word item;
    item.word = w;
    item.note = note;
    vec.push_back(std::move(item));
}

bool ParseAddMeanArray(DictJsonCursor& cur, Info& out) {
    if (!cur.Consume('[')) {
        return cur.SkipValue();
    }
    if (cur.Consume(']')) {
        return true;
    }
    struct MeanGroup {
        std::string pinyin;
        std::vector<std::string> defs;
        std::vector<std::string> new_defs;
    };
    std::vector<MeanGroup> groups;
    std::string key;
    std::string tmp;

    for (;;) {
        if (cur.Peek() != '{') {
            if (!cur.SkipValue()) {
                return false;
            }
        } else {
            cur.Consume('{');
            MeanGroup g;
            if (!cur.Consume('}')) {
                for (;;) {
                    if (!cur.ReadString(key) || !cur.Consume(':')) {
                        return false;
                    }
                    if (key == "pinyin") {
                        if (!cur.ReadFirstString(g.pinyin)) {
                            return false;
                        }
                    } else if (key == "definition" || key == "new_definition") {
                        auto& dst = (key == "definition") ? g.defs : g.new_defs;
                        if (cur.Consume('[')) {
                            if (!cur.Consume(']')) {
                                for (;;) {
                                    if (cur.Peek() == '"' && dst.size() < 6) {
                                        if (!cur.ReadString(tmp)) {
                                            return false;
                                        }
                                        const std::string clean = CleanText(tmp.c_str());
                                        if (!clean.empty()) {
                                            dst.push_back(clean);
                                        }
                                    } else if (!cur.SkipValue()) {
                                        return false;
                                    }
                                    if (cur.Consume(']')) {
                                        break;
                                    }
                                    if (!cur.Consume(',')) {
                                        return false;
                                    }
                                }
                            }
                        } else if (!cur.SkipValue()) {
                            return false;
                        }
                    } else if (key == "zuci") {
                        if (cur.Consume('[')) {
                            if (!cur.Consume(']')) {
                                for (;;) {
                                    if (cur.Peek() == '[') {
                                        cur.Consume('[');
                                        if (!cur.Consume(']')) {
                                            for (;;) {
                                                if (cur.Peek() == '"' && out.words.size() < 8) {
                                                    if (!cur.ReadString(tmp)) {
                                                        return false;
                                                    }
                                                    AppendUniqueWord(out.words,
                                                                     CleanText(tmp.c_str()), "", 8);
                                                } else if (!cur.SkipValue()) {
                                                    return false;
                                                }
                                                if (cur.Consume(']')) {
                                                    break;
                                                }
                                                if (!cur.Consume(',')) {
                                                    return false;
                                                }
                                            }
                                        }
                                    } else if (cur.Peek() == '"' && out.words.size() < 8) {
                                        if (!cur.ReadString(tmp)) {
                                            return false;
                                        }
                                        AppendUniqueWord(out.words, CleanText(tmp.c_str()), "", 8);
                                    } else if (!cur.SkipValue()) {
                                        return false;
                                    }
                                    if (cur.Consume(']')) {
                                        break;
                                    }
                                    if (!cur.Consume(',')) {
                                        return false;
                                    }
                                }
                            }
                        } else if (!cur.SkipValue()) {
                            return false;
                        }
                    } else if (!cur.SkipValue()) {
                        return false;
                    }
                    if (cur.Consume('}')) {
                        break;
                    }
                    if (!cur.Consume(',')) {
                        return false;
                    }
                }
            }
            groups.push_back(std::move(g));
        }
        if (cur.Consume(']')) {
            break;
        }
        if (!cur.Consume(',')) {
            return false;
        }
    }

    const bool multi = groups.size() > 1;
    for (const auto& g : groups) {
        const auto& src = !g.defs.empty() ? g.defs : g.new_defs;
        for (const auto& d : src) {
            if (out.definitions.size() >= 6) {
                break;
            }
            std::string line = (multi && !g.pinyin.empty()) ? ("[" + g.pinyin + "] " + d) : d;
            AppendUnique(out.definitions, line, 6);
        }
    }
    return true;
}

bool ParseDetailDefinitionArray(DictJsonCursor& cur, std::vector<std::string>& fallback_defs) {
    if (!cur.Consume('[')) {
        return cur.SkipValue();
    }
    if (cur.Consume(']')) {
        return true;
    }
    std::string key;
    std::string sub_key;
    std::string li_key;
    std::string def;
    for (;;) {
        if (cur.Peek() != '{') {
            if (!cur.SkipValue()) {
                return false;
            }
        } else {
            cur.Consume('{');
            if (!cur.Consume('}')) {
                for (;;) {
                    if (!cur.ReadString(key) || !cur.Consume(':')) {
                        return false;
                    }
                    if (key == "definitions" && cur.Consume('[')) {
                        if (!cur.Consume(']')) {
                            for (;;) {
                                if (cur.Peek() != '{') {
                                    if (!cur.SkipValue()) {
                                        return false;
                                    }
                                } else {
                                    cur.Consume('{');
                                    if (!cur.Consume('}')) {
                                        for (;;) {
                                            if (!cur.ReadString(sub_key) || !cur.Consume(':')) {
                                                return false;
                                            }
                                            if (sub_key == "list" && cur.Consume('[')) {
                                                if (!cur.Consume(']')) {
                                                    for (;;) {
                                                        if (cur.Peek() != '{') {
                                                            if (!cur.SkipValue()) {
                                                                return false;
                                                            }
                                                        } else {
                                                            cur.Consume('{');
                                                            if (!cur.Consume('}')) {
                                                                for (;;) {
                                                                    if (!cur.ReadString(li_key) ||
                                                                        !cur.Consume(':')) {
                                                                        return false;
                                                                    }
                                                                    if (li_key == "definition" &&
                                                                        fallback_defs.size() < 5) {
                                                                        if (!cur.ReadFirstString(
                                                                                def)) {
                                                                            return false;
                                                                        }
                                                                        AppendUnique(fallback_defs,
                                                                                     def, 5);
                                                                    } else if (!cur.SkipValue()) {
                                                                        return false;
                                                                    }
                                                                    if (cur.Consume('}')) {
                                                                        break;
                                                                    }
                                                                    if (!cur.Consume(',')) {
                                                                        return false;
                                                                    }
                                                                }
                                                            }
                                                        }
                                                        if (cur.Consume(']')) {
                                                            break;
                                                        }
                                                        if (!cur.Consume(',')) {
                                                            return false;
                                                        }
                                                    }
                                                }
                                            } else if (!cur.SkipValue()) {
                                                return false;
                                            }
                                            if (cur.Consume('}')) {
                                                break;
                                            }
                                            if (!cur.Consume(',')) {
                                                return false;
                                            }
                                        }
                                    }
                                }
                                if (cur.Consume(']')) {
                                    break;
                                }
                                if (!cur.Consume(',')) {
                                    return false;
                                }
                            }
                        }
                    } else if (!cur.SkipValue()) {
                        return false;
                    }
                    if (cur.Consume('}')) {
                        break;
                    }
                    if (!cur.Consume(',')) {
                        return false;
                    }
                }
            }
        }
        if (cur.Consume(']')) {
            break;
        }
        if (!cur.Consume(',')) {
            return false;
        }
    }
    return true;
}

bool ParseZuciArrayObject(DictJsonCursor& cur, Info& out) {
    if (!cur.Consume('{')) {
        return cur.SkipValue();
    }
    if (cur.Consume('}')) {
        return true;
    }
    std::string key;
    std::string wkey;
    std::string mkey;
    for (;;) {
        if (!cur.ReadString(key) || !cur.Consume(':')) {
            return false;
        }
        if (key == "ret_array" && cur.Consume('[')) {
            if (!cur.Consume(']')) {
                for (;;) {
                    if (cur.Peek() != '{' || out.words.size() >= 8) {
                        if (!cur.SkipValue()) {
                            return false;
                        }
                    } else {
                        cur.Consume('{');
                        std::string wname;
                        std::string note;
                        if (!cur.Consume('}')) {
                            for (;;) {
                                if (!cur.ReadString(wkey) || !cur.Consume(':')) {
                                    return false;
                                }
                                if (wkey == "name") {
                                    if (!cur.ReadFirstString(wname)) {
                                        return false;
                                    }
                                } else if (wkey == "mean_list" && cur.Consume('[')) {
                                    if (!cur.Consume(']')) {
                                        bool got_first = false;
                                        for (;;) {
                                            if (!got_first && cur.Peek() == '{') {
                                                cur.Consume('{');
                                                if (!cur.Consume('}')) {
                                                    for (;;) {
                                                        if (!cur.ReadString(mkey) ||
                                                            !cur.Consume(':')) {
                                                            return false;
                                                        }
                                                        if (mkey == "definition") {
                                                            if (!cur.ReadFirstString(note)) {
                                                                return false;
                                                            }
                                                            if (note.size() > 72) {
                                                                note.clear();
                                                            }
                                                        } else if (!cur.SkipValue()) {
                                                            return false;
                                                        }
                                                        if (cur.Consume('}')) {
                                                            break;
                                                        }
                                                        if (!cur.Consume(',')) {
                                                            return false;
                                                        }
                                                    }
                                                }
                                                got_first = true;
                                            } else if (!cur.SkipValue()) {
                                                return false;
                                            }
                                            if (cur.Consume(']')) {
                                                break;
                                            }
                                            if (!cur.Consume(',')) {
                                                return false;
                                            }
                                        }
                                    }
                                } else if (!cur.SkipValue()) {
                                    return false;
                                }
                                if (cur.Consume('}')) {
                                    break;
                                }
                                if (!cur.Consume(',')) {
                                    return false;
                                }
                            }
                        }
                        AppendUniqueWord(out.words, wname, note, 8);
                    }
                    if (cur.Consume(']')) {
                        break;
                    }
                    if (!cur.Consume(',')) {
                        return false;
                    }
                }
            }
        } else if (!cur.SkipValue()) {
            return false;
        }
        if (cur.Consume('}')) {
            break;
        }
        if (!cur.Consume(',')) {
            return false;
        }
    }
    return true;
}

bool ParseBaiduItem(DictJsonCursor& cur, const std::string& target_ch, Info& out,
                    std::string& item_name) {
    if (!cur.Consume('{')) {
        return cur.SkipValue();
    }
    out = Info();
    out.character = target_ch;
    out.source = "百度汉语";
    item_name.clear();
    std::vector<std::string> fallback_defs;
    std::string key;
    std::string tmp;

    if (!cur.Consume('}')) {
        for (;;) {
            if (!cur.ReadString(key) || !cur.Consume(':')) {
                return false;
            }
            if (key == "name") {
                if (!cur.ReadFirstString(item_name)) {
                    return false;
                }
            } else if (key == "pinyin") {
                if (cur.Consume('[')) {
                    if (!cur.Consume(']')) {
                        int count = 0;
                        for (;;) {
                            if (cur.Peek() == '"' && count < 4) {
                                if (!cur.ReadString(tmp)) {
                                    return false;
                                }
                                const std::string py = CleanText(tmp.c_str());
                                if (!py.empty()) {
                                    if (!out.pinyin.empty()) {
                                        out.pinyin += " / ";
                                    }
                                    out.pinyin += py;
                                    ++count;
                                }
                            } else if (!cur.SkipValue()) {
                                return false;
                            }
                            if (cur.Consume(']')) {
                                break;
                            }
                            if (!cur.Consume(',')) {
                                return false;
                            }
                        }
                    }
                } else if (!cur.ReadFirstString(out.pinyin)) {
                    return false;
                }
            } else if (key == "radicals") {
                if (!cur.ReadFirstString(out.radical)) {
                    return false;
                }
            } else if (key == "struct_type") {
                if (!cur.ReadFirstString(out.structure)) {
                    return false;
                }
            } else if (key == "stroke_count") {
                if (!cur.ReadFirstInt(out.stroke_count)) {
                    return false;
                }
            } else if (key == "write_skills") {
                if (!cur.ReadFirstString(tmp)) {
                    return false;
                }
                if (!tmp.empty()) {
                    out.tips.push_back(tmp);
                }
            } else if (key == "add_mean") {
                if (!ParseAddMeanArray(cur, out)) {
                    return false;
                }
            } else if (key == "detail_definition") {
                if (!ParseDetailDefinitionArray(cur, fallback_defs)) {
                    return false;
                }
            } else if (key == "zuci_array") {
                if (!ParseZuciArrayObject(cur, out)) {
                    return false;
                }
            } else if (key == "liju") {
                if (cur.Consume('[')) {
                    if (!cur.Consume(']')) {
                        for (;;) {
                            if (cur.Peek() == '"' && out.sentences.size() < 3) {
                                if (!cur.ReadString(tmp)) {
                                    return false;
                                }
                                const std::string clean = CleanText(tmp.c_str());
                                if (!clean.empty() && clean.size() <= 130) {
                                    AppendUnique(out.sentences, clean, 3);
                                }
                            } else if (!cur.SkipValue()) {
                                return false;
                            }
                            if (cur.Consume(']')) {
                                break;
                            }
                            if (!cur.Consume(',')) {
                                return false;
                            }
                        }
                    }
                } else if (!cur.SkipValue()) {
                    return false;
                }
            } else if (!cur.SkipValue()) {
                return false;
            }
            if (cur.Consume('}')) {
                break;
            }
            if (!cur.Consume(',')) {
                return false;
            }
        }
    }
    if (out.definitions.empty() && !fallback_defs.empty()) {
        out.definitions = std::move(fallback_defs);
    }
    return true;
}

bool ParseBaiduHanyu(const std::string& body, char32_t code, Info& out) {
    DictJsonCursor cur(body);
    if (!cur.Consume('{')) {
        return false;
    }
    const std::string target_ch = ToUtf8(code);
    bool have_first = false;
    Info first_info;
    std::string key;

    if (!cur.Consume('}')) {
        for (;;) {
            if (!cur.ReadString(key) || !cur.Consume(':')) {
                return false;
            }
            if (key == "ret_array") {
                if (!cur.Consume('[')) {
                    return false;
                }
                if (!cur.Consume(']')) {
                    for (;;) {
                        Info cand;
                        std::string item_name;
                        if (!ParseBaiduItem(cur, target_ch, cand, item_name)) {
                            return false;
                        }
                        if (item_name == target_ch &&
                            (!cand.pinyin.empty() || !cand.definitions.empty() ||
                             !cand.radical.empty())) {
                            out = std::move(cand);
                            return true;
                        }
                        if (!have_first) {
                            first_info = std::move(cand);
                            have_first = true;
                        }
                        if (cur.Consume(']')) {
                            break;
                        }
                        if (!cur.Consume(',')) {
                            return false;
                        }
                    }
                }
                break;
            }
            if (!cur.SkipValue()) {
                return false;
            }
            if (cur.Consume('}')) {
                break;
            }
            if (!cur.Consume(',')) {
                return false;
            }
        }
    }
    if (!have_first) {
        return false;
    }
    out = std::move(first_info);
    return !out.pinyin.empty() || !out.definitions.empty() || !out.radical.empty();
}

#ifdef ESP_PLATFORM
bool DefaultDictHttpGet(const std::string& url, std::string& body, std::string& error) {
    constexpr size_t kMaxDictBodyBytes = 128 * 1024;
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
    http->SetHeader("User-Agent", "Mozilla/5.0");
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
    /* 预分配 >1024B，确保大字典响应体直接落入 PSRAM 而非内部 SRAM */
    body.reserve(8192);
    char buf[1024];
    while (body.size() < kMaxDictBodyBytes) {
        const size_t want = std::min(sizeof(buf), kMaxDictBodyBytes - body.size());
        auto n = http->Read(buf, want);
        if (!n) {
            error = "读取字典数据失败";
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

uint32_t DictBackoffMs(int failures) {
    const int shift = std::clamp(failures - 1, 0, 4);
    return std::min(kDictBackoffMaxMs, kDictBackoffBaseMs << shift);
}

void FetchDictNow(char32_t code, uint32_t generation) {
    DictHttpGetter getter;
    {
        std::lock_guard<std::mutex> lock(g_dict_mutex);
        getter = g_dict_http_getter;
    }
#ifdef ESP_PLATFORM
    if (!getter) {
        getter = DefaultDictHttpGet;
    }
#endif

    std::string body;
    std::string error;
    bool ok = false;
    if (!getter) {
        error = "未配置字典网络接口";
    } else {
        char url[192];
        std::snprintf(url, sizeof(url), kBaiduHanyuUrl, UrlEncodeHanzi(code).c_str());
        ok = getter(url, body, error) && !body.empty();
        if (!ok) {
            ESP_LOGW(kTag, "在线字典获取失败 U+%04X: %s", static_cast<unsigned>(code),
                     error.c_str());
        }
    }

    auto parsed_info = std::make_shared<Info>();
    const bool parsed = ok && ParseBaiduHanyu(body, code, *parsed_info);
    if (ok && !parsed) {
        error = "字典返回解析失败";
    }

    bool ready = false;
    {
        std::lock_guard<std::mutex> lock(g_dict_mutex);
        if (generation != g_dict_generation) {
            return;
        }
        if (parsed) {
            if (g_dict_cache.find(code) == g_dict_cache.end() &&
                g_dict_cache.size() >= kDictCacheMax) {
                auto victim = g_dict_cache.begin();
                for (auto it = g_dict_cache.begin(); it != g_dict_cache.end(); ++it) {
                    if (it->second.stamp < victim->second.stamp) {
                        victim = it;
                    }
                }
                g_dict_states.erase(victim->first);
                g_dict_cache.erase(victim);
            }
            g_dict_cache[code] = DictEntry{std::move(parsed_info), ++g_dict_stamp};
            g_dict_states[code] = DictFetchState::kReady;
            g_dict_errors.erase(code);
            g_dict_failures.erase(code);
            g_dict_retry_after.erase(code);
            ++g_dict_revision;
            ready = true;
        } else {
            g_dict_states[code] = DictFetchState::kFailed;
            g_dict_errors[code] = error.empty() ? "字典获取失败" : error;
            const int failures = ++g_dict_failures[code];
            g_dict_retry_after[code] =
                Clock::now() + std::chrono::milliseconds(DictBackoffMs(failures));
            ++g_dict_revision;
        }
    }
    if (ready) {
        ESP_LOGI(kTag, "实时字典就绪 U+%04X (%s)", static_cast<unsigned>(code),
                 ToUtf8(code).c_str());
    }
}

void DictFetchWorker() {
    for (;;) {
        char32_t code = 0;
        uint32_t generation = 0;
        {
            std::unique_lock<std::mutex> lock(g_dict_mutex);
            g_dict_cv.wait(lock, []() { return !g_dict_queue.empty(); });
            code = g_dict_queue.front();
            g_dict_queue.pop_front();
            generation = g_dict_generation;
        }
        FetchDictNow(code, generation);
    }
}

#ifdef ESP_PLATFORM
void DictFetchTask(void*) { DictFetchWorker(); }
#endif

bool EnsureDictWorker() {
    std::lock_guard<std::mutex> lock(g_dict_worker_mutex);
    if (g_dict_worker_active.load()) {
        return true;
    }
#ifdef ESP_PLATFORM
    bool created = xTaskCreateWithCaps(DictFetchTask, "hanzi_dict", 10240, nullptr, 2, nullptr,
                                       MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
    if (!created) {
        created = xTaskCreate(DictFetchTask, "hanzi_dict", 8192, nullptr, 2, nullptr) == pdPASS;
    }
    if (!created) {
        ESP_LOGE(kTag, "无法创建在线字典后台任务");
        return false;
    }
#else
    std::thread(DictFetchWorker).detach();
#endif
    g_dict_worker_active.store(true);
    return true;
}

}  // namespace

bool EnsureDictOpen() { return true; }

bool HasDict(char32_t code) {
    std::lock_guard<std::mutex> lock(g_dict_mutex);
    return g_dict_cache.count(code) != 0;
}

void SetDictHttpGetter(DictHttpGetter getter) {
    std::lock_guard<std::mutex> lock(g_dict_mutex);
    g_dict_http_getter = std::move(getter);
}

void FetchDictAsync(char32_t code, bool force_retry) {
    if (!IsCjkHanzi(code)) {
        return;
    }
    uint32_t generation = 0;
    {
        std::lock_guard<std::mutex> lock(g_dict_mutex);
        if (!force_retry && g_dict_cache.count(code) != 0) {
            return;
        }
        const auto st = g_dict_states.find(code);
        if (st != g_dict_states.end() && st->second == DictFetchState::kFetching) {
            auto qit = std::find(g_dict_queue.begin(), g_dict_queue.end(), code);
            if (qit != g_dict_queue.end() && qit != g_dict_queue.begin()) {
                g_dict_queue.erase(qit);
                g_dict_queue.push_front(code);
            }
            return;
        }
        if (!force_retry && st != g_dict_states.end() && st->second == DictFetchState::kFailed) {
            const auto retry_it = g_dict_retry_after.find(code);
            if (retry_it != g_dict_retry_after.end() && Clock::now() < retry_it->second) {
                return;
            }
        }
        if (force_retry) {
            g_dict_cache.erase(code);
            g_dict_failures.erase(code);
            g_dict_retry_after.erase(code);
            g_dict_errors.erase(code);
        }
        auto qit = std::find(g_dict_queue.begin(), g_dict_queue.end(), code);
        if (qit != g_dict_queue.end()) {
            g_dict_queue.erase(qit);
        }
        while (g_dict_queue.size() >= kDictQueueMax) {
            const char32_t dropped = g_dict_queue.back();
            g_dict_queue.pop_back();
            if (g_dict_states[dropped] == DictFetchState::kFetching) {
                g_dict_states[dropped] = DictFetchState::kNone;
            }
        }
        g_dict_queue.push_front(code);
        g_dict_states[code] = DictFetchState::kFetching;
        generation = g_dict_generation;
        ++g_dict_revision;
    }
    if (!EnsureDictWorker()) {
        std::lock_guard<std::mutex> lock(g_dict_mutex);
        if (generation != g_dict_generation) {
            return;
        }
        g_dict_states[code] = DictFetchState::kFailed;
        g_dict_errors[code] = "字典后台任务启动失败";
        ++g_dict_revision;
        return;
    }
    g_dict_cv.notify_one();
}

DictFetchState GetDictFetchState(char32_t code) {
    std::lock_guard<std::mutex> lock(g_dict_mutex);
    const auto cit = g_dict_cache.find(code);
    if (cit != g_dict_cache.end() && cit->second.info != nullptr) {
        return DictFetchState::kReady;
    }
    const auto it = g_dict_states.find(code);
    return it == g_dict_states.end() ? DictFetchState::kNone : it->second;
}

std::string GetLastDictError(char32_t code) {
    std::lock_guard<std::mutex> lock(g_dict_mutex);
    const auto it = g_dict_errors.find(code);
    return it == g_dict_errors.end() ? std::string() : it->second;
}

unsigned DictRevision() {
    std::lock_guard<std::mutex> lock(g_dict_mutex);
    return g_dict_revision;
}

void ClearDynamicDict() {
    std::lock_guard<std::mutex> lock(g_dict_mutex);
    ++g_dict_generation;
    g_dict_queue.clear();
    g_dict_cache.clear();
    g_dict_states.clear();
    g_dict_errors.clear();
    g_dict_retry_after.clear();
    g_dict_failures.clear();
    ++g_dict_revision;
}

std::shared_ptr<const Info> LookupDictSnapshot(char32_t code) {
    std::lock_guard<std::mutex> lock(g_dict_mutex);
    auto it = g_dict_cache.find(code);
    if (it == g_dict_cache.end() || it->second.info == nullptr) {
        return nullptr;
    }
    it->second.stamp = ++g_dict_stamp;
    return it->second.info;
}

const Info* LookupDict(char32_t code) {
    static thread_local std::shared_ptr<const Info> snapshot;
    snapshot = LookupDictSnapshot(code);
    return snapshot.get();
}

std::string DictSummary(const Info& info) {
    std::string out = info.character;
    if (!info.pinyin.empty()) {
        out += "，读作 " + info.pinyin;
    }
    if (!info.radical.empty()) {
        out += "，部首是" + info.radical;
    }
    if (info.stroke_count > 0) {
        out += "，共 " + std::to_string(info.stroke_count) + " 画";
    }
    if (!info.structure.empty()) {
        out += "，" + info.structure;
    }
    out += "。";
    if (!info.definitions.empty()) {
        out += "释义：" + info.definitions[0];
        if (info.definitions.size() > 1) {
            out += "；" + info.definitions[1];
        }
    }
    return out;
}

std::string WordsSummary(const Info& info) {
    if (info.words.empty()) {
        return "";
    }
    std::string out = "常用组词：";
    for (size_t i = 0; i < info.words.size() && i < 6; ++i) {
        if (i > 0) {
            out += "、";
        }
        out += info.words[i].word;
    }
    out += "。";
    return out;
}

std::string SentencesSummary(const Info& info) {
    if (info.sentences.empty()) {
        return "";
    }
    std::string out = "例句：";
    for (size_t i = 0; i < info.sentences.size() && i < 2; ++i) {
        if (i > 0) {
            out += "；";
        }
        out += info.sentences[i];
    }
    return out;
}

}  // namespace hanzi
