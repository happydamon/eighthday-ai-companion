/* 汉字笔顺实时在线数据层（无内置字库）。
 *
 * 全部汉字笔顺均按需实时从 hanzi-writer-data CDN（派生自 Make Me a Hanzi，
 * ARPHIC PUBLIC LICENSE）获取，支持多镜像自动回退与内存 LRU 缓存，不占用
 * Flash 内置字库也不写 NVS（避免 Flash 擦写阻塞与分区膨胀）。
 */
#ifndef HANZI_DATA_H
#define HANZI_DATA_H

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace hanzi {

struct Point {
    int16_t x = 0;
    int16_t y = 0;
};

struct Stroke {
    std::vector<Point> median;  /* 中心线：用于笔顺动画与书写评分 */
    std::vector<Point> outline; /* 轮廓：用于填色显示真实字形 */
};

struct Glyph {
    char32_t code = 0;
    std::vector<Stroke> strokes;
    bool valid() const { return !strokes.empty(); }
};

/* 初始化实时数据层（幂等，不再加载任何内置字库）。 */
bool EnsureOpen();
bool IsOpen();

/* 浏览字表（仅轻量码点列表：推荐入门字 + 本次会话学过的字，不含内置笔画数据）。 */
const std::vector<char32_t>& CharList();
std::vector<char32_t> CharListSnapshot();
void AddToCharList(char32_t code);

/* 从内存 LRU 缓存读取已实时获取的字形快照（可安全跨线程持有）。 */
std::shared_ptr<const Glyph> LoadSnapshot(char32_t code);
const Glyph* Load(char32_t code);

/* UTF-8 工具 */
std::string ToUtf8(char32_t code);
char32_t FromUtf8(const std::string& text);
bool IsCjkHanzi(char32_t code);

/* 缓存统计信息（当前已缓存的实时字数） */
size_t PackSize();

/* 实时在线获取与内存 LRU 缓存。
 * FetchAsync 非阻塞，采用最新请求优先队列，完成后 OnlineRevision() 递增。 */
enum class FetchState { kNone, kFetching, kReady, kFailed };

using HttpGetter =
    std::function<bool(const std::string& url, std::string& body, std::string& error)>;

void SetHttpGetter(HttpGetter getter);
/* 笔顺与字典共用单路 HTTPS 互斥锁，避免并发双 TLS 握手耗尽内部 SRAM 或抢占 AFE。 */
std::mutex& HttpGateMutex();
void FetchAsync(char32_t code, bool force_retry = false);
FetchState GetFetchState(char32_t code);
std::string GetLastFetchError(char32_t code);
unsigned OnlineRevision();
void ClearOnlineCache();

}  // namespace hanzi

#endif  // HANZI_DATA_H
