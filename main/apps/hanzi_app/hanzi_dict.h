/* 汉字实时在线字典（无内置字典、绝不虚构）。
 *
 * 直接在线请求百度汉语字典接口（hanyu.baidu.com/hanyu/ajax/search_list）获取
 * 真实拼音、部首、总笔画、结构、书写技巧、现代汉语释义、常用组词与例句，
 * 采用独立后台单任务队列 + 16 字内存 LRU 缓存（不写 NVS Flash）。
 */
#ifndef HANZI_DICT_H
#define HANZI_DICT_H

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace hanzi {

struct Word {
    std::string word;
    std::string pinyin;
    std::string note;
};

struct Info {
    std::string character;
    std::string pinyin;
    std::string tone;
    std::string radical;
    std::string structure;
    int stroke_count = 0;
    std::vector<std::string> definitions;
    std::vector<Word> words;
    std::vector<std::string> sentences;
    std::vector<std::string> tips;
    std::vector<std::string> idioms;
    std::vector<std::string> similar;
    std::string source;
};

enum class DictFetchState { kNone, kFetching, kReady, kFailed };

using DictHttpGetter =
    std::function<bool(const std::string& url, std::string& body, std::string& error)>;

bool EnsureDictOpen();
bool HasDict(char32_t code);

void SetDictHttpGetter(DictHttpGetter getter);
void FetchDictAsync(char32_t code, bool force_retry = false);
DictFetchState GetDictFetchState(char32_t code);
std::string GetLastDictError(char32_t code);
unsigned DictRevision();
void ClearDynamicDict();

std::shared_ptr<const Info> LookupDictSnapshot(char32_t code);
const Info* LookupDict(char32_t code);

/* 便于语音播报/UI 的摘要。 */
std::string DictSummary(const Info& info);
std::string WordsSummary(const Info& info);
std::string SentencesSummary(const Info& info);

}  // namespace hanzi

#endif  // HANZI_DICT_H
