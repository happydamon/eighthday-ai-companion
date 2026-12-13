#ifndef ROUTINE_APP_H
#define ROUTINE_APP_H

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace routine {

constexpr uint8_t kMaskDaily = 0x7F;
constexpr uint8_t kMaskWeekday = 0x3E; /* 周一(bit1)~周五(bit5) */
constexpr uint8_t kMaskWeekend = 0x41; /* 周日(bit0) + 周六(bit6) */
constexpr uint8_t kMaskOnce = 0x80;    /* 单次提醒（触发一次后自动关闭） */

enum class TriggerKind : int {
    kNone = 0,
    kRoutine = 1,    /* 普通日常提醒 */
    kSchoolStep = 2, /* 上学准备流程某一步 */
    kWater = 3,      /* 喝水提醒 */
};

enum class StepState : int {
    kPending = 0,
    kDone = 1,
    kSkipped = 2,
};

struct PresetTemplate {
    const char* name;
    int default_hour;
    int default_minute;
    uint8_t default_mask;
    int default_advance_min;
    const char* gentle_tip;
};

struct RoutineItem {
    uint64_t id = 0;
    std::string name;
    int hour = 8;
    int minute = 0;
    bool enabled = true;
    uint8_t weekday_mask = kMaskDaily;
    int advance_min = 0;         /* 提前提醒分钟（0/5/10/15） */
    int repeat_interval_min = 0; /* 未处理时重复提醒间隔（0=不重复，5/10/15，最多 3 次） */
    /* 运行时状态（不阻塞，跨天自动清空） */
    long long last_fired_key = -1;
    long long done_day_key = -1;
    long long skipped_day_key = -1;
    long long snooze_until_epoch = 0;
};

struct SchoolStep {
    int id = 0;
    std::string name;
    int hour = 7;
    int minute = 0;
    bool enabled = true;
    StepState today_state = StepState::kPending;
    std::string completed_time;
    long long last_fired_key = -1;
    long long snooze_until_epoch = 0;
};

struct SchoolPlan {
    bool enabled = true;
    uint8_t weekday_mask = kMaskWeekday;
    bool auto_pause_weekend = true;
    std::vector<SchoolStep> steps;
};

struct WaterConfig {
    bool enabled = true;
    bool use_fixed_times = false; /* false=按间隔提醒，true=按固定时间点 */
    int interval_min = 60;        /* 30 / 45 / 60 / 90 / 120 */
    int start_hour = 8;
    int start_minute = 0;
    int end_hour = 20;
    int end_minute = 0;
    std::vector<int> fixed_minutes_of_day; /* 可选固定时间点（分钟数，如 9*60+30） */
    /* 当天确认记录（仅记录孩子点击「喝好了」的确认行为，不代表真实饮水量） */
    long long log_day_key = -1;
    std::vector<std::string> confirm_times;
    long long next_fire_epoch = 0;
    long long last_fired_slot = -1;
};

struct QuietHours {
    bool enabled = true;
    int start_hour = 21;
    int start_minute = 30;
    int end_hour = 6;
    int end_minute = 45;
};

struct ActivePrompt {
    TriggerKind kind = TriggerKind::kNone;
    uint64_t target_id = 0;
    std::string title;
    std::string detail;
    bool is_advance = false;
    int remind_count = 0;
    long long next_repeat_epoch = 0;
};

class RoutineApp {
public:
    static RoutineApp& GetInstance();

    void Initialize();

    /* 12 个内置日常提醒模板 */
    static const std::vector<PresetTemplate>& Presets();
    static std::string RepeatText(uint8_t mask);

    /* ---------- 日常提醒 CRUD ---------- */
    std::vector<RoutineItem> ListItems() const;
    uint64_t AddItem(const std::string& name, int hour, int minute, uint8_t mask = kMaskDaily,
                     int advance_min = 0, int repeat_interval_min = 0);
    bool UpdateItem(uint64_t id, const std::string& name, int hour, int minute, uint8_t mask,
                    int advance_min, int repeat_interval_min);
    bool SetItemEnabled(uint64_t id, bool enabled);
    bool RemoveItem(uint64_t id);
    bool FindItemByName(const std::string& name, RoutineItem& out) const;

    /* ---------- 安静时段 ---------- */
    QuietHours GetQuietHours() const;
    void SetQuietHours(const QuietHours& q);
    bool IsInQuietHoursNow() const;

    /* ---------- 上学准备流程（分阶段可编辑） ---------- */
    SchoolPlan GetSchoolPlan() const;
    void SetSchoolEnabled(bool enabled);
    void SetSchoolWeekdays(uint8_t mask, bool auto_pause_weekend);
    bool UpdateSchoolStep(int step_index, const std::string& name, int hour, int minute,
                          bool enabled);
    bool MarkSchoolStep(int step_index, StepState state);
    bool SnoozeSchoolStep(int step_index, int minutes = 5);
    int ActiveSchoolStepIndex() const;
    int SchoolDoneCount() const;
    bool IsSchoolActiveToday() const;

    /* ---------- 喝水提醒 ---------- */
    WaterConfig GetWaterConfig() const;
    void SetWaterConfig(bool enabled, int interval_min, int start_hour, int start_min, int end_hour,
                        int end_min, bool use_fixed_times = false,
                        const std::vector<int>& fixed_times = {});
    /* 仅记录孩子确认“喝好了”的行为次数与时间 */
    int ConfirmWaterDrank();

    /* ---------- 运行调度与当前弹窗响应 ---------- */
    /* 每秒在主心跳调用；内部非阻塞，正确处理时间未同步、跨天、安静时段与防重复 */
    void Tick();

    using PromptHandler = std::function<void(const ActivePrompt& prompt)>;
    void SetPromptHandler(PromptHandler handler);

    bool HasActivePrompt() const;
    ActivePrompt CurrentPrompt() const;
    /* 孩子对当前提醒的 4 种温和操作 */
    void RespondAck();                /* 知道啦 */
    void RespondSnooze(int mins = 5); /* 稍后提醒 */
    void RespondDone();               /* 完成了 / 喝好了 */
    void RespondSkipToday();          /* 今天跳过 */

    /* 首页角标摘要，如 "3/5" 或 "水2次" */
    std::string HomeBadgeText() const;
    unsigned Revision() const;

    static constexpr int kMaxItems = 12;
    static constexpr int kMaxGentleRepeats = 3;

private:
    RoutineApp() = default;
    void InitDefaultSchoolLocked();
    void LoadLocked();
    void SaveLocked();
    void HandleDayRolloverLocked(long long today_day_key);
    bool IsQuietAtLocked(int minute_of_day) const;
    static bool GetLocalTime(struct tm& out, time_t& now_out);
    static long long MakeDayKey(const struct tm& tmv);
    static bool WeekdayMatches(uint8_t mask, int wday);
    static std::string FormatHm(int h, int m);

    mutable std::mutex mutex_;
    bool initialized_ = false;
    uint64_t next_id_ = 1;
    std::vector<RoutineItem> items_;
    SchoolPlan school_;
    WaterConfig water_;
    QuietHours quiet_;
    ActivePrompt active_prompt_;
    long long last_day_key_ = -1;
    time_t last_tick_epoch_ = 0;
    unsigned revision_ = 0;
    PromptHandler prompt_handler_;
};

}  // namespace routine

#endif  // ROUTINE_APP_H
