#ifndef ALARM_APP_H
#define ALARM_APP_H

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

// 闹钟业务核心（与 UI 解耦）。
//
// 设计要点：
//   - 触摸页面与 MCP 语音工具都只调用本类，两路控制共用同一份状态；
//   - 到点判定用系统本地时间（时间来源是 OTA 下发的服务器时间 settimeofday）；
//   - 到点回调在调用 Tick() 的线程里执行，实现里不要直接操作 LVGL；
//   - 内部加互斥锁，可从 LVGL 任务、主任务、MCP 回调线程调用；
//   - ESP 端持久化到 NVS；PC 模拟器只保存在内存（不假装持久化）。
class AlarmApp {
public:
    struct Alarm {
        // 稳定标识：列表按时间排序后下标会变，UI/MCP 必须用 id 指代具体闹钟。
        std::uint64_t id = 0;
        int hour = 7;
        int minute = 0;
        bool enabled = true;
        std::string label;
        // bit0=周日 ... bit6=周六；0 表示每天都响
        std::uint8_t weekday_mask = 0;
        // 运行时去重标记（不持久化）：记录已触发过的「日期+分钟」
        long long fired_key = -1;
    };

    static AlarmApp& GetInstance();

    // 读取持久化数据（幂等）。APP 启动时调用一次即可，未调用时首次访问也会自动加载。
    void Initialize();

    std::vector<Alarm> List() const;
    int Count() const;

    // 返回新闹钟的索引；失败返回 -1。
    int Add(int hour, int minute, const std::string& label, std::uint8_t weekday_mask = 0);
    bool Remove(int index);
    bool SetEnabled(int index, bool enabled);
    bool Update(int index, int hour, int minute, const std::string& label,
                std::uint8_t weekday_mask = 0);

    // 按稳定 id 操作。列表重排（例如 MCP 插入更早的闹钟）后仍指向同一项。
    int IndexOf(std::uint64_t id) const;
    bool RemoveById(std::uint64_t id);
    bool SetEnabledById(std::uint64_t id, bool enabled);
    bool UpdateById(std::uint64_t id, int hour, int minute, const std::string& label,
                    std::uint8_t weekday_mask = 0);

    // 每秒调用一次；命中则触发 fire_handler_。
    void Tick();

    using FireHandler = std::function<void(const Alarm& alarm)>;
    // 到点回调（可能在任意调用 Tick() 的线程中执行）。
    void SetFireHandler(FireHandler handler);

    // "07:00" / "07:00 起床" / "07:00 工作日"
    static std::string Format(const Alarm& alarm);
    static std::string RepeatText(std::uint8_t weekday_mask);

    // 下一个要响的闹钟距当前的分钟数；没有则返回 -1。
    int MinutesToNext() const;

    // 响铃状态（供桌面全局提醒弹层显示与用户确认/贪睡）
    bool IsRinging() const;
    Alarm RingingAlarm() const;
    int RingingRemindCount() const;
    void DismissRinging();
    void SnoozeRinging(int minutes = 5);

    // 每次列表变化 +1，UI 用它判断是否需要重绘。
    unsigned Revision() const;

    static constexpr int kMaxAlarms = 8;
    static constexpr int kMinHour = 0;
    static constexpr int kMaxHour = 23;
    static constexpr int kRemindIntervalSeconds = 60;
    static constexpr int kMaxRemindCount = 5;

private:
    AlarmApp() = default;
    ~AlarmApp() = default;
    AlarmApp(const AlarmApp&) = delete;
    AlarmApp& operator=(const AlarmApp&) = delete;

    void LoadLocked();
    void SaveLocked();

    mutable std::mutex mutex_;
    std::vector<Alarm> alarms_;
    std::uint64_t next_id_ = 1;
    bool loaded_ = false;
    bool ringing_ = false;
    Alarm ringing_alarm_{};
    int ring_remind_count_ = 0;
    long long next_remind_epoch_ = 0;
    long long snooze_fire_epoch_ = 0;
    Alarm snooze_alarm_{};
    unsigned revision_ = 0;
    FireHandler fire_handler_;
};

#endif  // ALARM_APP_H
