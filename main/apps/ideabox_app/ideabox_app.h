#ifndef IDEABOX_APP_H
#define IDEABOX_APP_H

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace ideabox {

enum class Category : int {
    kCraft = 0,       /* 画画 / 手工 / 积木搭建 */
    kRiddle = 1,      /* 猜谜语 / 脑筋急转弯 */
    kMemory = 2,      /* 记忆力与观察力 */
    kSport = 3,       /* 简单室内运动 */
    kStory = 4,       /* 阅读和故事探索 */
    kNoProp = 5,      /* 无需道具小游戏 */
    kParentChild = 6, /* 亲子互动游戏 */
};

enum class Scene : int {
    kAny = 0,
    kIndoor = 1,
    kOutdoor = 2,
};

enum class Players : int {
    kAny = 0,
    kSolo = 1,
    kParentChild = 2,
};

enum class Style : int {
    kAny = 0,
    kQuiet = 1,   /* 安静 */
    kActive = 2,  /* 运动 */
    kBrain = 3,   /* 动脑 */
    kHandsOn = 4, /* 动手 */
};

enum class Stage : int {
    kRecommend = 0, /* 推荐首页 */
    kChallenge = 1, /* 分步挑战中 */
    kPlay = 2,      /* 小智陪我玩 */
    kCelebrate = 3, /* 挑战完成庆祝 */
};

struct Filter {
    int duration_min = 0; /* 0=不限, 5/10/15/30 */
    Scene scene = Scene::kAny;
    Players players = Players::kAny;
    Style style = Style::kAny;
};

struct Activity {
    int id = 0;
    const char* title = "";
    Category category = Category::kNoProp;
    const char* summary = "";
    int duration_min = 10;
    Scene scene = Scene::kIndoor;
    Players players = Players::kSolo;
    Style style = Style::kQuiet;
    const char* difficulty = "简单";
    const char* materials = "无需材料";
    bool needs_parent = false;
    const char* safety_note = "";
    int step_count = 0;
    const char* steps[5] = {};
    const char* ai_play_guide = "";
    int art_id = 0; /* 对应 ideabox_art::ArtId（离线 3D 绘本插图） */
};

struct CompletionRecord {
    int activity_id = 0;
    std::string title;
    long long day_key = 0;
    std::string time_str;
};

struct Stats {
    int total_completed = 0;
    int today_completed = 0;
    std::vector<CompletionRecord> recent;
};

class IdeaBoxApp {
public:
    static IdeaBoxApp& GetInstance();

    void Initialize();

    /* 获取当前推荐活动（若尚未推荐则自动离线抽一个，无需强制填条件） */
    const Activity& Current();
    const Activity* FindById(int id) const;

    /* 按当前筛选条件抽取下一个活动（尽量避免最近 8 次重复） */
    const Activity& RecommendNext(bool* fell_back_to_all = nullptr);

    /* 更新筛选并立即重新推荐 */
    void SetFilter(const Filter& filter);
    Filter GetFilter() const;
    void ResetFilter();

    /* 阶段与分步挑战进度（0-based，与屏幕和语音 MCP 共享同一份状态） */
    Stage CurrentStage() const;
    void SetStage(Stage stage);
    void EnterPlay();
    void StartChallenge();
    bool InChallenge() const;
    int ChallengeStep() const;
    void NextStep();
    void PrevStep();
    void ExitChallenge();

    /* 标记当前活动完成并持久化，返回温和鼓励语（无排名、无惩罚） */
    std::string MarkCurrentCompleted();
    std::string LastPraise() const;
    Stats GetStats() const;
    /* 依据活动 ID 返回对应的离线 3D 绘本插图索引（0~11） */
    static int ArtIdForActivity(int activity_id);

    /* 活动总数与展示名称辅助 */
    static int LibraryCount();
    static const char* CategoryName(Category cat);
    static const char* SceneName(Scene scene);
    static const char* PlayersName(Players players);
    static const char* StyleName(Style style);

    unsigned Revision() const;

private:
    IdeaBoxApp() = default;
    void LoadLocked();
    void SaveLocked();
    const Activity& PickLocked(bool* fell_back_to_all);
    static long long CurrentDayKey();
    static std::string CurrentTimeHm();

    mutable std::mutex mutex_;
    bool initialized_ = false;
    Filter filter_{};
    int current_id_ = 0;
    Stage stage_ = Stage::kRecommend;
    bool in_challenge_ = false;
    int challenge_step_ = 0;
    std::string last_praise_;
    std::vector<int> recent_ids_;
    uint32_t rng_state_ = 0x13579BDFu;
    int total_completed_ = 0;
    long long today_day_key_ = 0;
    int today_completed_ = 0;
    std::vector<CompletionRecord> recent_completions_;
    unsigned revision_ = 0;
};

}  // namespace ideabox

#endif  // IDEABOX_APP_H
