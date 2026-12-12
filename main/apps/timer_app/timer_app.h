#ifndef TIMER_APP_H
#define TIMER_APP_H

#include <esp_timer.h>

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

// 智能倒计时业务核心（与 UI 解耦）。
//
// 设计要点：
//   - 计时跑在 esp_timer 上（PC 模拟器用 compat/esp_timer），页面切走/隐藏都不影响；
//   - 支持任务名称与到期后的"每分钟重复提醒"，重复提醒由独立 esp_timer 驱动，
//     用户说「不玩了」/ 屏幕点「取消提醒」后 AcknowledgeReminder() 会终止全部后续提醒；
//   - 触摸页面与 MCP 语音工具都只调用本类，两路控制共用同一份状态；
//   - 内部加互斥锁，可从 LVGL 任务、主任务、esp_timer 任务调用；
//   - 到点/提醒回调在 esp_timer 任务中执行，实现里不要直接操作 LVGL。
class TimerApp {
public:
    struct Snapshot {
        int total_seconds = 0;      // 设定时长
        int remaining_seconds = 0;  // 剩余秒数（向上取整）
        int overdue_seconds = 0;    // 超时秒数（到期提醒中有效）
        bool running = false;
        bool warned = false;     // 已触发剩余 10% 预警
        bool finished = false;   // 已归零且尚未被重新开始/复位/确认
        bool reminding = false;  // 处于"每分钟重复提醒"状态
        int reminder_count = 0;  // 已提醒次数（含首次）
        bool active = false;     // 是否有正在进行的任务（用于区分空闲与默认 5 分钟）
        std::string task_name;   // 任务名称，如「玩植物大战僵尸」
    };

    static TimerApp& GetInstance();

    // 设置时长（秒）。运行中调用无效（返回 false）。
    bool SetDuration(int seconds);
    // 立即开始倒计时。seconds > 0 时同时重置设定时长；seconds <= 0 时沿用当前时长。
    // task_name 非空时同时设置任务名称（语音创建用）。
    void Start(int seconds = 0, const std::string& task_name = std::string());
    bool Pause();
    bool Resume();
    // 停止并复位到设定时长；同时取消重复提醒。
    void Stop();

    // 任务名称（语音「我想玩半小时植物大战僵尸」时由大模型解析后传入）。
    bool Rename(const std::string& task_name);
    // 延长时间：运行中延长剩余时间；暂停中延长暂存量；到期提醒中则取消提醒并重新开始。
    bool Extend(int seconds);
    // 确认提醒：「不玩了 / 知道了，不用提醒了 / 取消提醒」——终止全部后续提醒。
    void AcknowledgeReminder();
    // 是否启用到期语音提醒（remind=false 时只保留屏幕提醒）。
    void SetReminderEnabled(bool enabled);

    Snapshot Get() const;

    // "MM:SS"
    static std::string Format(int seconds);
    // 中文口语时长，如 "30秒"、"1分钟"、"1分30秒"
    static std::string FormatSpokenDuration(int seconds);
    // 根据任务名与次数生成提醒文案（首次 / 每分钟超时不同）。
    std::string ReminderText(int count) const;

    using FinishHandler = std::function<void()>;
    // 到点回调（在 esp_timer 任务中执行，实现里不要直接操作 LVGL）。
    void SetFinishHandler(FinishHandler handler);

    // 剩余 10% 预警回调（text 为提醒文案，remaining_seconds 为剩余秒数）。
    using WarningHandler = std::function<void(const std::string& text, int remaining_seconds)>;
    void SetWarningHandler(WarningHandler handler);

    // 需要语音提醒时调用（text 已按任务名生成，count 从 1 开始：1=刚结束，>=2=超时每分钟）。
    using ReminderHandler = std::function<void(const std::string& text, int count)>;
    void SetReminderHandler(ReminderHandler handler);

    // 每次状态变化 +1，UI 可据此刷新。
    unsigned Revision() const;

    static constexpr int kMinSeconds = 1;
    static constexpr int kMaxSeconds = 24 * 60 * 60;
    static constexpr int kReminderIntervalSeconds = 60;

    // 模拟器测试用：XZS_TIMER_REMINDER_INTERVAL 可缩短重复提醒间隔（秒）。
    void SetReminderIntervalForTest(int seconds);

private:
    TimerApp();
    ~TimerApp();
    TimerApp(const TimerApp&) = delete;
    TimerApp& operator=(const TimerApp&) = delete;

    static void OnWarnTimer(void* arg);
    static void OnFinishTimer(void* arg);
    static void OnRepeatTimer(void* arg);
    void HandleWarn();
    void HandleFinish();
    void HandleRepeat();
    int64_t RemainingUsLocked() const;
    void ArmTimersLocked();
    void StopRunningTimersLocked();
    void CancelReminderLocked();
    std::string ReminderTextLocked(int count) const;

    mutable std::mutex mutex_;
    esp_timer_handle_t warn_timer_ = nullptr;
    esp_timer_handle_t finish_timer_ = nullptr;
    esp_timer_handle_t repeat_timer_ = nullptr;
    int total_seconds_ = 300;
    int64_t paused_remaining_us_ = 300LL * 1000 * 1000;
    int64_t deadline_us_ = 0;
    int64_t finish_time_us_ = 0;
    bool running_ = false;
    bool finished_ = false;
    bool reminding_ = false;
    bool warned_ = false;
    bool active_ = false;
    bool reminder_enabled_ = true;
    int reminder_interval_seconds_ = kReminderIntervalSeconds;
    int reminder_count_ = 0;
    std::string task_name_;
    unsigned revision_ = 0;
    FinishHandler finish_handler_;
    WarningHandler warning_handler_;
    ReminderHandler reminder_handler_;
};

#endif  // TIMER_APP_H
