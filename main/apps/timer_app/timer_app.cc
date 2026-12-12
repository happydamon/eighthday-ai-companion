#include "timer_app.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <utility>

#include <esp_log.h>

#ifdef ESP_PLATFORM
#include "application.h"
#include "assets/lang_config.h"
#endif

namespace {
constexpr const char* kTag = "TimerApp";
constexpr int kDefaultSeconds = 300;
constexpr int64_t kUsPerSecond = 1000LL * 1000LL;
}  // namespace

TimerApp& TimerApp::GetInstance() {
    static TimerApp instance;
    return instance;
}

TimerApp::TimerApp() {
    total_seconds_ = kDefaultSeconds;
    paused_remaining_us_ = static_cast<int64_t>(total_seconds_) * kUsPerSecond;
    task_name_ = "倒计时";

#ifndef ESP_PLATFORM
    /* 模拟器验收：可用环境变量缩短重复提醒间隔，例如 XZS_TIMER_REMINDER_INTERVAL=5 */
    if (const char* interval = std::getenv("XZS_TIMER_REMINDER_INTERVAL");
        interval != nullptr && std::atoi(interval) > 0) {
        reminder_interval_seconds_ = std::atoi(interval);
        ESP_LOGI(kTag, "模拟器提醒间隔调整为 %d 秒", reminder_interval_seconds_);
    }
#endif

    esp_timer_create_args_t warn_args = {};
    warn_args.callback = &TimerApp::OnWarnTimer;
    warn_args.arg = this;
    warn_args.dispatch_method = ESP_TIMER_TASK;
    warn_args.name = "timer_warn";
    ESP_ERROR_CHECK(esp_timer_create(&warn_args, &warn_timer_));

    esp_timer_create_args_t finish_args = {};
    finish_args.callback = &TimerApp::OnFinishTimer;
    finish_args.arg = this;
    finish_args.dispatch_method = ESP_TIMER_TASK;
    finish_args.name = "timer_finish";
    ESP_ERROR_CHECK(esp_timer_create(&finish_args, &finish_timer_));

    /* 重复提醒用独立周期定时器：主倒计时结束后每 60 秒触发一次，直到用户确认关闭或延长。 */
    esp_timer_create_args_t repeat_args = {};
    repeat_args.callback = &TimerApp::OnRepeatTimer;
    repeat_args.arg = this;
    repeat_args.dispatch_method = ESP_TIMER_TASK;
    repeat_args.name = "timer_reminder";
    ESP_ERROR_CHECK(esp_timer_create(&repeat_args, &repeat_timer_));

#ifdef ESP_PLATFORM
    // 默认提示：屏幕弹提醒 + 本地提示音 + 主动唤起小智语音播报。
    finish_handler_ = []() {
        Application::GetInstance().Schedule([]() {
            Application::GetInstance().Alert("时间到", "倒计时已结束", "neutral",
                                             Lang::Sounds::OGG_VIBRATION);
        });
    };
    warning_handler_ = [](const std::string& text, int) {
        Application& app = Application::GetInstance();
        app.Schedule([text, &app]() {
            app.Alert("即将结束", text.c_str(), "neutral", Lang::Sounds::OGG_POPUP);
            // 云端 listen/detect 仅接受唤醒词级别的短文本，触发后由大模型调 self.timer.status
            // 获取详情播报。
            app.PromptVoice("计时器快到了", false);
        });
    };
    reminder_handler_ = [](const std::string& text, int count) {
        Application& app = Application::GetInstance();
        app.Schedule([text, count, &app]() {
            app.Alert("时间到", text.c_str(), "neutral", Lang::Sounds::OGG_VIBRATION);
            app.PromptVoice(count <= 1 ? "计时器到了" : "计时器超时了", true);
        });
    };
#else
    // PC 模拟器：由 main.cpp 注入 AudioManager/SimLog 行为。
    finish_handler_ = []() {};
    warning_handler_ = nullptr;
    reminder_handler_ = nullptr;
#endif
}

TimerApp::~TimerApp() {
    if (warn_timer_ != nullptr) {
        esp_timer_stop(warn_timer_);
        esp_timer_delete(warn_timer_);
        warn_timer_ = nullptr;
    }
    if (finish_timer_ != nullptr) {
        esp_timer_stop(finish_timer_);
        esp_timer_delete(finish_timer_);
        finish_timer_ = nullptr;
    }
    if (repeat_timer_ != nullptr) {
        esp_timer_stop(repeat_timer_);
        esp_timer_delete(repeat_timer_);
        repeat_timer_ = nullptr;
    }
}

int64_t TimerApp::RemainingUsLocked() const {
    if (!running_) {
        return paused_remaining_us_;
    }
    const int64_t left = deadline_us_ - esp_timer_get_time();
    return left > 0 ? left : 0;
}

void TimerApp::StopRunningTimersLocked() {
    if (warn_timer_ != nullptr) {
        esp_timer_stop(warn_timer_);
    }
    if (finish_timer_ != nullptr) {
        esp_timer_stop(finish_timer_);
    }
}

void TimerApp::ArmTimersLocked() {
    StopRunningTimersLocked();
    int64_t remaining_us = deadline_us_ - esp_timer_get_time();
    if (remaining_us <= 0) {
        remaining_us = 1000;  // 已到期：尽快交给回调处理
    }
    esp_timer_start_once(finish_timer_, static_cast<uint64_t>(remaining_us));

    /* 剩余 10% 预警：总时长 >= 20 秒且尚未预警过时，在剩余 max(5秒, 总时长*10%) 时触发一次。 */
    if (reminder_enabled_ && !warned_ && total_seconds_ >= 20) {
        const int warn_left_s = std::max(5, total_seconds_ / 10);
        const int64_t warn_left_us = static_cast<int64_t>(warn_left_s) * kUsPerSecond;
        if (remaining_us > warn_left_us + 500000LL) {
            const int64_t delay_us = remaining_us - warn_left_us;
            esp_timer_start_once(warn_timer_, static_cast<uint64_t>(delay_us));
        }
    }
}

void TimerApp::CancelReminderLocked() {
    if (repeat_timer_ != nullptr) {
        esp_timer_stop(repeat_timer_);
    }
    reminding_ = false;
    reminder_count_ = 0;
    finish_time_us_ = 0;
}

bool TimerApp::SetDuration(int seconds) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (running_) {
        ESP_LOGW(kTag, "SetDuration(%d) ignored: timer is running", seconds);
        return false;
    }
    const int clamped = std::clamp(seconds, kMinSeconds, kMaxSeconds);
    total_seconds_ = clamped;
    paused_remaining_us_ = static_cast<int64_t>(clamped) * kUsPerSecond;
    finished_ = false;
    warned_ = false;
    active_ = false;
    CancelReminderLocked();
    ++revision_;
    ESP_LOGI(kTag, "Duration set: %d s", total_seconds_);
    return true;
}

void TimerApp::Start(int seconds, const std::string& task_name) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (seconds > 0) {
        total_seconds_ = std::clamp(seconds, kMinSeconds, kMaxSeconds);
    }
    if (!task_name.empty()) {
        task_name_ = task_name;
    } else if (task_name_.empty()) {
        task_name_ = "倒计时";
    }
    CancelReminderLocked();
    running_ = true;
    active_ = true;
    finished_ = false;
    warned_ = false;
    paused_remaining_us_ = static_cast<int64_t>(total_seconds_) * kUsPerSecond;
    deadline_us_ = esp_timer_get_time() + paused_remaining_us_;
    ArmTimersLocked();
    ++revision_;
    ESP_LOGI(kTag, "Started: %d s, task=%s", total_seconds_, task_name_.c_str());
}

bool TimerApp::Pause() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!running_) {
        return false;
    }
    const int64_t left = deadline_us_ - esp_timer_get_time();
    if (left <= 0) {
        return false;  // 已到期，交给到点回调处理
    }
    StopRunningTimersLocked();
    paused_remaining_us_ = left;
    running_ = false;
    ++revision_;
    ESP_LOGI(kTag, "Paused, remaining %lld ms", static_cast<long long>(left / 1000));
    return true;
}

bool TimerApp::Resume() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (running_ || paused_remaining_us_ <= 0 || reminding_) {
        return false;
    }
    running_ = true;
    active_ = true;
    finished_ = false;
    deadline_us_ = esp_timer_get_time() + paused_remaining_us_;
    ArmTimersLocked();
    ++revision_;
    ESP_LOGI(kTag, "Resumed");
    return true;
}

void TimerApp::Stop() {
    std::lock_guard<std::mutex> lock(mutex_);
    StopRunningTimersLocked();
    CancelReminderLocked();
    running_ = false;
    active_ = false;
    finished_ = false;
    warned_ = false;
    paused_remaining_us_ = static_cast<int64_t>(total_seconds_) * kUsPerSecond;
    ++revision_;
    ESP_LOGI(kTag, "Stopped, reset to %d s", total_seconds_);
}

bool TimerApp::Rename(const std::string& task_name) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (task_name.empty()) {
        return false;
    }
    task_name_ = task_name;
    ++revision_;
    return true;
}

bool TimerApp::Extend(int seconds) {
    if (seconds <= 0) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const int clamped = std::clamp(seconds, kMinSeconds, kMaxSeconds);
    if (reminding_ || finished_) {
        /* 到期后说「延长 X 分钟」：取消提醒，重新开始一段任务并重新启用 10% 预警 */
        CancelReminderLocked();
        finished_ = false;
        warned_ = false;
        active_ = true;
        running_ = true;
        total_seconds_ = clamped;
        paused_remaining_us_ = static_cast<int64_t>(clamped) * kUsPerSecond;
        deadline_us_ = esp_timer_get_time() + paused_remaining_us_;
        ArmTimersLocked();
    } else if (running_) {
        warned_ = false;
        total_seconds_ = std::min(total_seconds_ + clamped, kMaxSeconds);
        deadline_us_ += static_cast<int64_t>(clamped) * kUsPerSecond;
        ArmTimersLocked();
    } else if (active_) {
        warned_ = false;
        total_seconds_ = std::min(total_seconds_ + clamped, kMaxSeconds);
        paused_remaining_us_ += static_cast<int64_t>(clamped) * kUsPerSecond;
    } else {
        warned_ = false;
        total_seconds_ = clamped;
        paused_remaining_us_ = static_cast<int64_t>(clamped) * kUsPerSecond;
    }
    ++revision_;
    ESP_LOGI(kTag, "Extended by %d s", clamped);
    return true;
}

void TimerApp::AcknowledgeReminder() {
    std::lock_guard<std::mutex> lock(mutex_);
    StopRunningTimersLocked();
    CancelReminderLocked();
    running_ = false;
    active_ = false;
    finished_ = false;
    warned_ = false;
    paused_remaining_us_ = static_cast<int64_t>(total_seconds_) * kUsPerSecond;
    ++revision_;
    ESP_LOGI(kTag, "Reminder acknowledged, all future reminders cancelled");
}

void TimerApp::SetReminderEnabled(bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    reminder_enabled_ = enabled;
    ++revision_;
}

TimerApp::Snapshot TimerApp::Get() const {
    std::lock_guard<std::mutex> lock(mutex_);
    const int64_t remaining_us = RemainingUsLocked();
    Snapshot snapshot;
    snapshot.total_seconds = total_seconds_;
    snapshot.remaining_seconds = static_cast<int>((remaining_us + kUsPerSecond - 1) / kUsPerSecond);
    if (snapshot.remaining_seconds > total_seconds_) {
        snapshot.remaining_seconds = total_seconds_;
    }
    if (reminding_ && finish_time_us_ > 0) {
        const int64_t overdue_us = esp_timer_get_time() - finish_time_us_;
        snapshot.overdue_seconds = overdue_us > 0 ? static_cast<int>(overdue_us / kUsPerSecond) : 0;
    }
    snapshot.running = running_;
    snapshot.warned = warned_;
    snapshot.finished = finished_;
    snapshot.reminding = reminding_;
    snapshot.reminder_count = reminder_count_;
    snapshot.active = active_;
    snapshot.task_name = task_name_;
    return snapshot;
}

std::string TimerApp::Format(int seconds) {
    if (seconds < 0) {
        seconds = 0;
    }
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "%02d:%02d", seconds / 60, seconds % 60);
    return std::string(buffer);
}

std::string TimerApp::FormatSpokenDuration(int seconds) {
    if (seconds <= 0) {
        return "0秒";
    }
    const int hours = seconds / 3600;
    const int minutes = (seconds % 3600) / 60;
    const int secs = seconds % 60;
    std::string out;
    if (hours > 0) {
        out += std::to_string(hours) + "小时";
    }
    if (minutes > 0) {
        out += std::to_string(minutes) + "分钟";
    }
    if (secs > 0) {
        out += std::to_string(secs) + "秒";
    }
    return out;
}

std::string TimerApp::ReminderTextLocked(int count) const {
    const std::string task = task_name_.empty() ? "倒计时" : task_name_;
    if (count <= 1) {
        return "计时器「" + task + "」已经结束了！请问需要关闭计时器，还是延长时间？";
    }
    const int overdue_min = std::max(1, count - 1);
    return "计时器「" + task + "」已经超时 " + std::to_string(overdue_min) +
           " 分钟了，请问要关闭计时器还是延长时间？";
}

std::string TimerApp::ReminderText(int count) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return ReminderTextLocked(count);
}

void TimerApp::SetFinishHandler(FinishHandler handler) {
    std::lock_guard<std::mutex> lock(mutex_);
    finish_handler_ = std::move(handler);
}

void TimerApp::SetWarningHandler(WarningHandler handler) {
    std::lock_guard<std::mutex> lock(mutex_);
    warning_handler_ = std::move(handler);
}

void TimerApp::SetReminderHandler(ReminderHandler handler) {
    std::lock_guard<std::mutex> lock(mutex_);
    reminder_handler_ = std::move(handler);
}

unsigned TimerApp::Revision() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return revision_;
}

void TimerApp::SetReminderIntervalForTest(int seconds) {
    if (seconds < 1) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    reminder_interval_seconds_ = seconds;
}

void TimerApp::OnWarnTimer(void* arg) {
    if (arg != nullptr) {
        static_cast<TimerApp*>(arg)->HandleWarn();
    }
}

void TimerApp::OnFinishTimer(void* arg) {
    if (arg != nullptr) {
        static_cast<TimerApp*>(arg)->HandleFinish();
    }
}

void TimerApp::OnRepeatTimer(void* arg) {
    if (arg != nullptr) {
        static_cast<TimerApp*>(arg)->HandleRepeat();
    }
}

void TimerApp::HandleWarn() {
    WarningHandler warn_handler;
    std::string text;
    int left_s = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!running_ || warned_ || !reminder_enabled_) {
            return;
        }
        warned_ = true;
        const int64_t left_us = RemainingUsLocked();
        left_s = static_cast<int>((left_us + kUsPerSecond - 1) / kUsPerSecond);
        if (left_s <= 0) {
            return;
        }
        warn_handler = warning_handler_;
        const std::string task = task_name_.empty() ? "倒计时" : task_name_;
        text = "计时器「" + task + "」快结束了，还剩 " + FormatSpokenDuration(left_s) +
               "，请做好准备。";
        ++revision_;
    }
    ESP_LOGI(kTag, "10%% warning triggered: %s", text.c_str());
    if (warn_handler) {
        warn_handler(text, left_s);
    }
}

void TimerApp::HandleFinish() {
    FinishHandler finish;
    ReminderHandler reminder;
    std::string text;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!running_) {
            return;  // 已被 Pause/Stop 取消
        }
        StopRunningTimersLocked();
        running_ = false;
        finished_ = true;
        warned_ = true;
        active_ = true;
        paused_remaining_us_ = 0;
        finish_time_us_ = esp_timer_get_time();
        /* remind=false 只置「已结束」，既不进入提醒态也不启动周期提醒。 */
        reminding_ = reminder_enabled_;
        reminder_count_ = reminder_enabled_ ? 1 : 0;
        finish = finish_handler_;
        if (reminder_enabled_) {
            reminder = reminder_handler_;
            if (reminder) {
                text = ReminderTextLocked(1);
            }
            esp_timer_start_periodic(
                repeat_timer_, static_cast<uint64_t>(reminder_interval_seconds_) * kUsPerSecond);
        }
        ++revision_;
    }
    ESP_LOGI(kTag, "Countdown finished (reminder=%s)", reminder ? "yes" : "no");
    /* 启用语音重复提醒时仅触发首次 reminder(text, 1)，避免与 finish() 同时叠放两次提示音与两次
     * TTS。 未启用重复提醒（remind=false）或未注册 reminder_handler_ 时才走 finish()。 */
    if (reminder) {
        reminder(text, 1);
    } else if (finish) {
        finish();
    }
}

void TimerApp::HandleRepeat() {
    ReminderHandler reminder;
    std::string text;
    int count = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!reminding_) {
            esp_timer_stop(repeat_timer_);
            return;
        }
        count = ++reminder_count_;
        if (reminder_enabled_) {
            reminder = reminder_handler_;
            if (reminder) {
                text = ReminderTextLocked(count);
            }
        }
        ++revision_;
    }
    if (reminder) {
        reminder(text, count);
    }
}
