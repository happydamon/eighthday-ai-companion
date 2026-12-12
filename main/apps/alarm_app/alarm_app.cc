#include "alarm_app.h"

#include <algorithm>
#include <cstdio>
#include <ctime>

#include <esp_log.h>

#ifdef ESP_PLATFORM
#include "settings.h"
#endif

namespace {
constexpr const char* kTag = "AlarmApp";
constexpr const char* kNamespace = "alarm";

bool IsValidTime(int hour, int minute) {
    return hour >= AlarmApp::kMinHour && hour <= AlarmApp::kMaxHour && minute >= 0 && minute <= 59;
}

std::string Trim(const std::string& text) {
    const auto begin = text.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) {
        return std::string();
    }
    const auto end = text.find_last_not_of(" \t\r\n");
    return text.substr(begin, end - begin + 1);
}
}  // namespace

AlarmApp& AlarmApp::GetInstance() {
    static AlarmApp instance;
    return instance;
}

void AlarmApp::Initialize() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (loaded_) {
        return;
    }
    LoadLocked();
    loaded_ = true;
    ESP_LOGI(kTag, "loaded %u alarm(s)", static_cast<unsigned>(alarms_.size()));
}

std::vector<AlarmApp::Alarm> AlarmApp::List() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return alarms_;
}

int AlarmApp::Count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return static_cast<int>(alarms_.size());
}

int AlarmApp::Add(int hour, int minute, const std::string& label, std::uint8_t weekday_mask) {
    if (!IsValidTime(hour, minute)) {
        return -1;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (static_cast<int>(alarms_.size()) >= kMaxAlarms) {
        return -1;
    }
    Alarm alarm;
    alarm.hour = hour;
    alarm.minute = minute;
    alarm.enabled = true;
    alarm.label = Trim(label);
    if (alarm.label.empty()) {
        alarm.label = "闹钟";
    }
    alarm.weekday_mask = (weekday_mask == 0x80) ? 0x80 : (weekday_mask & 0x7F);
    alarm.id = next_id_++;
    const std::uint64_t new_id = alarm.id;
    alarms_.push_back(alarm);
    std::sort(alarms_.begin(), alarms_.end(), [](const Alarm& a, const Alarm& b) {
        return a.hour * 60 + a.minute < b.hour * 60 + b.minute;
    });
    ++revision_;
    SaveLocked();
    for (std::size_t i = 0; i < alarms_.size(); ++i) {
        if (alarms_[i].id == new_id) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

bool AlarmApp::Remove(int index) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (index < 0 || index >= static_cast<int>(alarms_.size())) {
        return false;
    }
    alarms_.erase(alarms_.begin() + index);
    ++revision_;
    SaveLocked();
    return true;
}

bool AlarmApp::SetEnabled(int index, bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (index < 0 || index >= static_cast<int>(alarms_.size())) {
        return false;
    }
    alarms_[index].enabled = enabled;
    if (enabled) {
        // 重新开启后允许在同一分钟内再次判定（否则刚打开就可能被去重挡住）
        alarms_[index].fired_key = -1;
    }
    ++revision_;
    SaveLocked();
    return true;
}

bool AlarmApp::Update(int index, int hour, int minute, const std::string& label,
                      std::uint8_t weekday_mask) {
    if (!IsValidTime(hour, minute)) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (index < 0 || index >= static_cast<int>(alarms_.size())) {
        return false;
    }
    Alarm& alarm = alarms_[index];
    alarm.hour = hour;
    alarm.minute = minute;
    const std::string trimmed = Trim(label);
    if (!trimmed.empty()) {
        alarm.label = trimmed;
    }
    alarm.weekday_mask = (weekday_mask == 0x80) ? 0x80 : (weekday_mask & 0x7F);
    alarm.fired_key = -1;
    std::sort(alarms_.begin(), alarms_.end(), [](const Alarm& a, const Alarm& b) {
        return a.hour * 60 + a.minute < b.hour * 60 + b.minute;
    });
    ++revision_;
    SaveLocked();
    return true;
}

int AlarmApp::IndexOf(std::uint64_t id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (std::size_t i = 0; i < alarms_.size(); ++i) {
        if (alarms_[i].id == id) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

bool AlarmApp::RemoveById(std::uint64_t id) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto it = alarms_.begin(); it != alarms_.end(); ++it) {
        if (it->id != id) {
            continue;
        }
        alarms_.erase(it);
        ++revision_;
        SaveLocked();
        return true;
    }
    return false;
}

bool AlarmApp::SetEnabledById(std::uint64_t id, bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& alarm : alarms_) {
        if (alarm.id != id) {
            continue;
        }
        alarm.enabled = enabled;
        if (enabled) {
            alarm.fired_key = -1;
        }
        ++revision_;
        SaveLocked();
        return true;
    }
    return false;
}

bool AlarmApp::UpdateById(std::uint64_t id, int hour, int minute, const std::string& label,
                          std::uint8_t weekday_mask) {
    if (!IsValidTime(hour, minute)) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& alarm : alarms_) {
        if (alarm.id != id) {
            continue;
        }
        alarm.hour = hour;
        alarm.minute = minute;
        const std::string trimmed = Trim(label);
        if (!trimmed.empty()) {
            alarm.label = trimmed;
        }
        alarm.weekday_mask = (weekday_mask == 0x80) ? 0x80 : (weekday_mask & 0x7F);
        alarm.fired_key = -1;
        std::sort(alarms_.begin(), alarms_.end(), [](const Alarm& a, const Alarm& b) {
            return a.hour * 60 + a.minute < b.hour * 60 + b.minute;
        });
        ++revision_;
        SaveLocked();
        return true;
    }
    return false;
}

void AlarmApp::Tick() {
    time_t now = time(nullptr);
    struct tm tmv{};
#ifdef _WIN32
    if (localtime_s(&tmv, &now) != 0) {
        return;
    }
#else
    if (localtime_r(&now, &tmv) == nullptr) {
        return;
    }
#endif

    const int minute_of_day = tmv.tm_hour * 60 + tmv.tm_min;
    const long long day_key = static_cast<long long>(tmv.tm_year) * 400LL + tmv.tm_yday;
    const long long key = day_key * 1440LL + minute_of_day;

    std::vector<Alarm> due;
    FireHandler handler;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!loaded_) {
            LoadLocked();
            loaded_ = true;
        }
        for (auto& alarm : alarms_) {
            if (!alarm.enabled) {
                continue;
            }
            if (alarm.hour * 60 + alarm.minute != minute_of_day) {
                continue;
            }
            const bool is_once = (alarm.weekday_mask == 0x80);
            if (alarm.weekday_mask != 0 && !is_once) {
                const std::uint8_t bit = static_cast<std::uint8_t>(1u << (tmv.tm_wday % 7));
                if ((alarm.weekday_mask & bit) == 0) {
                    continue;
                }
            }
            if (alarm.fired_key == key) {
                continue;
            }
            alarm.fired_key = key;
            due.push_back(alarm);
            if (is_once) {
                alarm.enabled = false;
                SaveLocked();
            }
        }
        if (snooze_fire_epoch_ > 0 && static_cast<long long>(now) >= snooze_fire_epoch_) {
            snooze_fire_epoch_ = 0;
            due.push_back(snooze_alarm_);
        }
        if (!due.empty()) {
            ringing_ = true;
            ringing_alarm_ = due.back();
            ring_remind_count_ = 1;
            next_remind_epoch_ = static_cast<long long>(now) + kRemindIntervalSeconds;
            ++revision_;
        } else if (ringing_ && next_remind_epoch_ > 0 &&
                   static_cast<long long>(now) >= next_remind_epoch_) {
            if (ring_remind_count_ < kMaxRemindCount) {
                ++ring_remind_count_;
                next_remind_epoch_ = static_cast<long long>(now) + kRemindIntervalSeconds;
                due.push_back(ringing_alarm_);
            } else {
                ringing_ = false;
                ring_remind_count_ = 0;
                next_remind_epoch_ = 0;
                ++revision_;
                ESP_LOGI(kTag, "alarm auto-dismissed after %d reminders", kMaxRemindCount);
            }
        }
        handler = fire_handler_;
    }

    for (const auto& alarm : due) {
        ESP_LOGI(kTag, "alarm fired: %s", Format(alarm).c_str());
        if (handler) {
            handler(alarm);
        }
    }
}

bool AlarmApp::IsRinging() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return ringing_;
}

AlarmApp::Alarm AlarmApp::RingingAlarm() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return ringing_alarm_;
}

int AlarmApp::RingingRemindCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return ringing_ ? ring_remind_count_ : 0;
}

void AlarmApp::DismissRinging() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!ringing_ && snooze_fire_epoch_ == 0) {
        return;
    }
    ringing_ = false;
    ring_remind_count_ = 0;
    next_remind_epoch_ = 0;
    snooze_fire_epoch_ = 0;
    ++revision_;
}

void AlarmApp::SnoozeRinging(int minutes) {
    if (minutes <= 0) {
        minutes = 5;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (!ringing_) {
        return;
    }
    ringing_ = false;
    ring_remind_count_ = 0;
    next_remind_epoch_ = 0;
    snooze_alarm_ = ringing_alarm_;
    snooze_fire_epoch_ =
        static_cast<long long>(time(nullptr)) + static_cast<long long>(minutes) * 60LL;
    ++revision_;
    ESP_LOGI(kTag, "alarm snoozed for %d min: %s", minutes, Format(snooze_alarm_).c_str());
}

void AlarmApp::SetFireHandler(FireHandler handler) {
    std::lock_guard<std::mutex> lock(mutex_);
    fire_handler_ = std::move(handler);
}

std::string AlarmApp::RepeatText(std::uint8_t weekday_mask) {
    if (weekday_mask == 0x80) {
        return "单次";
    }
    if (weekday_mask == 0) {
        return "每天";
    }
    if (weekday_mask == 0x7F) {
        return "每天";
    }
    if (weekday_mask == 0x3E) {  // 周一..周五
        return "工作日";
    }
    if (weekday_mask == 0x41) {  // 周日 + 周六
        return "周末";
    }
    static const char* kNames[7] = {"周日", "周一", "周二", "周三", "周四", "周五", "周六"};
    std::string text;
    for (int i = 0; i < 7; ++i) {
        if ((weekday_mask & (1u << i)) == 0) {
            continue;
        }
        if (!text.empty()) {
            text += "、";
        }
        text += kNames[i];
    }
    return text;
}

std::string AlarmApp::Format(const Alarm& alarm) {
    char buffer[8];
    std::snprintf(buffer, sizeof(buffer), "%02d:%02d", alarm.hour, alarm.minute);
    std::string text = buffer;
    if (!alarm.label.empty()) {
        text += " " + alarm.label;
    }
    if (alarm.weekday_mask != 0) {
        text += " " + RepeatText(alarm.weekday_mask);
    }
    return text;
}

unsigned AlarmApp::Revision() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return revision_;
}

int AlarmApp::MinutesToNext() const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (alarms_.empty()) {
        return -1;
    }
    time_t now = time(nullptr);
    struct tm tmv{};
#ifdef _WIN32
    if (localtime_s(&tmv, &now) != 0) {
        return -1;
    }
#else
    if (localtime_r(&now, &tmv) == nullptr) {
        return -1;
    }
#endif
    const int minute_of_day = tmv.tm_hour * 60 + tmv.tm_min;
    const int today_wday = tmv.tm_wday % 7;
    int best = -1;
    for (const auto& alarm : alarms_) {
        if (!alarm.enabled) {
            continue;
        }
        const int target_min = alarm.hour * 60 + alarm.minute;
        for (int day_offset = 0; day_offset <= 7; ++day_offset) {
            const int wday = (today_wday + day_offset) % 7;
            if (alarm.weekday_mask != 0 && alarm.weekday_mask != 0x80 &&
                (alarm.weekday_mask & static_cast<std::uint8_t>(1u << wday)) == 0) {
                continue;
            }
            const int diff = day_offset * 24 * 60 + target_min - minute_of_day;
            if (diff <= 0) {
                continue;
            }
            if (best < 0 || diff < best) {
                best = diff;
            }
            break;
        }
    }
    return best;
}

void AlarmApp::LoadLocked() {
    alarms_.clear();
#ifdef ESP_PLATFORM
    Settings settings(kNamespace, false);
    const int count = std::clamp<int>(settings.GetInt("count", 0), 0, kMaxAlarms);
    for (int i = 0; i < count; ++i) {
        Alarm alarm;
        alarm.hour = std::clamp<int>(settings.GetInt("h" + std::to_string(i), 7), 0, 23);
        alarm.minute = std::clamp<int>(settings.GetInt("m" + std::to_string(i), 0), 0, 59);
        alarm.enabled = settings.GetBool("en" + std::to_string(i), true);
        alarm.label = settings.GetString("lb" + std::to_string(i), "闹钟");
        alarm.weekday_mask = static_cast<std::uint8_t>(
            std::clamp<int>(settings.GetInt("rp" + std::to_string(i), 0), 0, 0xFF));
        alarm.id = next_id_++;
        alarms_.push_back(alarm);
    }
#else
    // PC 模拟器：不做持久化，避免写用户目录；重启后闹钟列表为空是真实行为。
#endif
}

void AlarmApp::SaveLocked() {
#ifdef ESP_PLATFORM
    Settings settings(kNamespace, true);
    settings.SetInt("count", static_cast<int32_t>(alarms_.size()));
    for (std::size_t i = 0; i < alarms_.size(); ++i) {
        const std::string suffix = std::to_string(i);
        settings.SetInt("h" + suffix, alarms_[i].hour);
        settings.SetInt("m" + suffix, alarms_[i].minute);
        settings.SetBool("en" + suffix, alarms_[i].enabled);
        settings.SetString("lb" + suffix, alarms_[i].label);
        settings.SetInt("rp" + suffix, alarms_[i].weekday_mask);
    }
    for (int i = static_cast<int>(alarms_.size()); i < kMaxAlarms; ++i) {
        const std::string suffix = std::to_string(i);
        settings.EraseKey("h" + suffix);
        settings.EraseKey("m" + suffix);
        settings.EraseKey("en" + suffix);
        settings.EraseKey("lb" + suffix);
        settings.EraseKey("rp" + suffix);
    }
#else
    (void)0;
#endif
}
