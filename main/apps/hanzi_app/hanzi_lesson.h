/* 汉字学习业务核心（阶段 4）：页面与 MCP 工具共用同一套状态。
 *
 * 职责：当前汉字、四种模式（笔顺/描红/书写/字典）、笔顺动画推进、
 * 触摸轨迹采集与几何评分、收藏/学习记录。
 * 不引用 LVGL：绘制由 hanzi_canvas 完成，UI 只负责把事件转进来。
 */
#ifndef HANZI_LESSON_H
#define HANZI_LESSON_H

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "hanzi_data.h"
#include "hanzi_dict.h"

namespace hanzi {

enum class Mode : int {
    kOrder = 0, /* 笔顺演示 */
    kTrace = 1, /* 描红 */
    kWrite = 2, /* 独立书写 */
    kDict = 3,  /* 字典 */
};

struct StrokeScore {
    int score = 0; /* 0..100 */
    bool pass = false;
    bool order_ok = true;
    std::string reason; /* 给 UI/语音的简短反馈 */
};

/* 一次性视图快照：UI/MCP 取一次即可拿到互相一致的状态。
 * glyph/info 为深拷贝快照，ClearOnlineCache 或缓存槽轮换都不会使其悬空。 */
struct ViewSnapshot {
    char32_t current = 0;
    std::shared_ptr<const Glyph> glyph;
    std::shared_ptr<const Info> info;
    std::string pinyin;
    Mode mode = Mode::kOrder;
    int stroke_index = 0;
    int stroke_count = 0;
    float progress = 0.0f;
    std::vector<std::vector<Point>> ink;
    int revision = 0;
};

class Lesson {
public:
    static Lesson& Get();

    void Initialize();
    bool Ready() const; /* 笔顺数据是否可用 */
    bool DictReady() const;

    /* 选字（全部实时在线获取，无内置字库） */
    bool Select(char32_t code);
    bool SelectText(const std::string& utf8);
    /* 在线字形异步完成后由 UI 心跳调用，重新加载当前字并在待播放时自动开始演示 */
    bool RefreshOnline();
    /* 手动强制重新拉取当前字（笔顺 + 字典，绕过失败退避） */
    bool RetryFetch();
    /* 进入学写字页时按需触发当前字实时拉取 */
    void EnsureCurrentFetched();
    /* 标记字形就绪后自动播放笔顺 */
    void RequestAutoPlay();
    bool SelectNext(int delta); /* 按本次已学历史切换 */
    char32_t Current() const;
    int CurrentIndex() const;
    int CharCount() const;
    /* 新增：深拷贝快照，可跨线程持有。 */
    std::shared_ptr<const Glyph> GlyphSnapshot() const;
    std::shared_ptr<const Info> DictInfoSnapshot() const;
    ViewSnapshot View() const;
    /* 兼容旧签名：指向 Lesson 自己持有的快照，直到下一次 Lesson 状态变更。
     * 新代码应优先用 GlyphSnapshot()/DictInfoSnapshot()/View()。 */
    const Glyph* GlyphData() const;
    const Info* DictInfo() const;

    /* 模式 */
    Mode mode() const;
    void SetMode(Mode mode);

    /* 笔顺动画 */
    void PlayAll();
    void Pause();
    void Resume();
    void Replay();
    void NextStroke();
    void PrevStroke();
    void PlaySingle(int index);
    void SetSpeedPercent(int percent);
    int SpeedPercent() const;
    bool Playing() const;
    bool Finished() const;
    int StrokeIndex() const; /* 当前笔（0 起）；播完等于总笔数 */
    int StrokeCount() const;
    float StrokeProgress() const;   /* 当前笔 0..1 */
    void Tick(uint32_t elapsed_ms); /* UI 定时器驱动 */

    /* 练习（坐标均为数据坐标 0..1000） */
    void BeginInk(int16_t x, int16_t y);
    void AddInk(int16_t x, int16_t y);
    StrokeScore EndInk(); /* 一笔写完：评分 + 推进 */
    void ClearInk();
    /* 旧接口返回内部引用，改加锁拷贝；签名从 const& 变为值。 */
    std::vector<std::vector<Point>> Ink() const;
    StrokeScore last_score() const;

    /* 学习记录 */
    bool IsFavorite() const;
    void ToggleFavorite();
    bool IsLearned() const;
    int PracticeCount() const;

    /* 展示/播报文本 */
    std::string StatusText() const;
    std::string StrokeText() const; /* 「第 2 笔，共 5 笔」 */
    std::string TeachText() const;  /* 语音：介绍这个字 */
    std::string MeaningText() const;
    std::string WordsText() const;
    std::string SentenceText() const;

    int Revision() const;

private:
    Lesson() = default;
    Lesson(const Lesson&) = delete;
    Lesson& operator=(const Lesson&) = delete;

    void LoadCurrentLocked();
    void SaveRecordLocked(char32_t code);
    void LoadRecordsLocked();
    void TouchLocked() { ++revision_; }
    int StrokeCountLocked() const;
    StrokeScore EvaluateLocked(const std::vector<Point>& user);

    mutable std::mutex mutex_;
    bool initialized_ = false;
    bool ready_ = false;
    bool dict_ready_ = false;

    char32_t current_ = 0;
    std::shared_ptr<const Glyph> glyph_;
    std::shared_ptr<const Info> info_;

    Mode mode_ = Mode::kOrder;
    bool playing_ = false;
    bool auto_play_on_ready_ = false;
    bool finished_ = false;
    int stroke_index_ = 0;
    float progress_ = 0.0f;
    int speed_percent_ = 100;
    uint32_t stroke_elapsed_ms_ = 0;

    std::vector<std::vector<Point>> ink_;
    bool ink_active_ = false;
    StrokeScore last_score_;

    std::unordered_set<char32_t> favorites_;
    std::unordered_set<char32_t> learned_;
    std::unordered_map<char32_t, int> practice_count_;

    int revision_ = 0;
};

/* 单笔几何评分（导出以便 MCP 自检时单独复用） */
StrokeScore ScoreStroke(const std::vector<Point>& user, const std::vector<Point>& median);

}  // namespace hanzi

#endif  // HANZI_LESSON_H
