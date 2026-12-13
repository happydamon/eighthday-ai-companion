#include "routine_app.h"

#include <esp_log.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <sstream>

#ifdef ESP_PLATFORM
#include <esp_err.h>
#include <nvs.h>
#else
#include <filesystem>
#endif

namespace routine {
namespace {

constexpr const char* kTag = "RoutineApp";
constexpr const char* kNvsNamespace = "routine";
constexpr const char* kNvsKeyCfg = "cfg_v1";
constexpr const char* kNvsKeyLog = "log_v1";
/* 有效系统时间下限：2024-01-01 00:00:00 UTC，避免设备刚上电未同步时间前误触发 */
constexpr time_t kMinValidEpoch = 1704067200LL;

std::string SanitizeField(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '|' || c == ';' || c == '\n' || c == '\r' || c == '=') {
            out.push_back(' ');
        } else {
            out.push_back(c);
        }
    }
    if (out.size() > 36) {
        out.resize(36);
    }
    return out;
}

std::vector<std::string> Split(const std::string& s, char delim) {
    std::vector<std::string> parts;
    std::string cur;
    for (char c : s) {
        if (c == delim) {
            parts.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    parts.push_back(cur);
    return parts;
}

#ifndef ESP_PLATFORM
std::string SimStoragePath(const std::string& name) {
    const char* appdata = std::getenv("APPDATA");
    std::string dir =
        (appdata != nullptr && appdata[0] != '\0') ? (std::string(appdata) + "\\xiaozhi-sim") : ".";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir + "\\" + name;
}
#endif

void WriteStringStore(const char* key, const std::string& value) {
#ifdef ESP_PLATFORM
    nvs_handle_t handle = 0;
    if (nvs_open(kNvsNamespace, NVS_READWRITE, &handle) == ESP_OK) {
        esp_err_t err = nvs_set_str(handle, key, value.c_str());
        if (err == ESP_OK) {
            err = nvs_commit(handle);
        }
        nvs_close(handle);
        if (err != ESP_OK) {
            ESP_LOGW(kTag, "NVS write %s failed (%u B): %s", key,
                     static_cast<unsigned>(value.size()), esp_err_to_name(err));
        }
    }
#else
    std::ofstream ofs(SimStoragePath(std::string("routine_") + key + ".dat"), std::ios::trunc);
    if (ofs.is_open()) {
        ofs << value;
    }
#endif
}

std::string ReadStringStore(const char* key) {
    std::string out;
#ifdef ESP_PLATFORM
    nvs_handle_t handle = 0;
    if (nvs_open(kNvsNamespace, NVS_READONLY, &handle) == ESP_OK) {
        size_t len = 0;
        if (nvs_get_str(handle, key, nullptr, &len) == ESP_OK && len > 1 && len <= 1900) {
            out.resize(len);
            if (nvs_get_str(handle, key, out.data(), &len) == ESP_OK) {
                while (!out.empty() && out.back() == '\0') {
                    out.pop_back();
                }
            } else {
                out.clear();
            }
        }
        nvs_close(handle);
    }
#else
    std::ifstream ifs(SimStoragePath(std::string("routine_") + key + ".dat"));
    if (ifs.is_open()) {
        std::ostringstream oss;
        oss << ifs.rdbuf();
        out = oss.str();
    }
#endif
    return out;
}

}  // namespace

RoutineApp& RoutineApp::GetInstance() {
    static RoutineApp instance;
    return instance;
}

const std::vector<PresetTemplate>& RoutineApp::Presets() {
    static const std::vector<PresetTemplate> kPresets = {
        {"起床", 7, 0, kMaskDaily, 0, "早安呀，伸个大懒腰慢慢起床吧"},
        {"刷牙", 7, 10, kMaskDaily, 0, "认真把小牙齿刷得亮晶晶哦"},
        {"洗脸", 7, 15, kMaskDaily, 0, "用温水洗洗脸，精神满满迎接新一天"},
        {"吃早餐", 7, 20, kMaskDaily, 0, "慢慢吃顿营养早餐，有力气学习玩耍"},
        {"准备上学", 7, 40, kMaskWeekday, 5, "看看鞋子和外套，准备开开心心上学去"},
        {"检查书包", 20, 0, kMaskWeekday, 0, "核对一下课本、文具和水杯都装好没"},
        {"喝水", 10, 0, kMaskDaily, 0, "休息一下，喝几口温水润润嗓子吧"},
        {"眼睛休息", 16, 30, kMaskDaily, 0, "看看窗外远处 20 秒，让小眼睛歇一歇"},
        {"运动", 17, 0, kMaskDaily, 0, "起来伸展跳一跳，活动身体更健康"},
        {"整理玩具", 19, 30, kMaskDaily, 5, "送小玩具们回各自的家，明天更好找"},
        {"整理书包", 20, 30, kMaskWeekday, 0, "提前整理好明天要带的书本和作业"},
        {"睡觉", 21, 0, kMaskDaily, 10, "夜深啦，听个轻柔故事准备进入梦乡吧"},
    };
    return kPresets;
}

std::string RoutineApp::RepeatText(uint8_t mask) {
    if (mask == kMaskOnce) {
        return "单次";
    }
    if (mask == 0 || mask == kMaskDaily) {
        return "每天";
    }
    if (mask == kMaskWeekday) {
        return "工作日";
    }
    if (mask == kMaskWeekend) {
        return "周末";
    }
    static const char* kDays[7] = {"日", "一", "二", "三", "四", "五", "六"};
    std::string out = "周";
    for (int i = 1; i <= 7; ++i) {
        const int idx = i % 7;
        if ((mask & (1u << idx)) != 0) {
            out += kDays[idx];
        }
    }
    return out;
}

std::string RoutineApp::FormatHm(int h, int m) {
    char buf[8];
    std::snprintf(buf, sizeof(buf), "%02d:%02d", std::clamp(h, 0, 23), std::clamp(m, 0, 59));
    return buf;
}

bool RoutineApp::GetLocalTime(struct tm& out, time_t& now_out) {
    now_out = time(nullptr);
    if (now_out < kMinValidEpoch) {
        return false;
    }
#ifdef _WIN32
    return localtime_s(&out, &now_out) == 0;
#else
    return localtime_r(&now_out, &out) != nullptr;
#endif
}

long long RoutineApp::MakeDayKey(const struct tm& tmv) {
    return static_cast<long long>(tmv.tm_year + 1900) * 1000LL + tmv.tm_yday;
}

bool RoutineApp::WeekdayMatches(uint8_t mask, int wday) {
    if (mask == 0 || mask == kMaskDaily || mask == kMaskOnce) {
        return true;
    }
    const uint8_t bit = static_cast<uint8_t>(1u << (wday % 7));
    return (mask & bit) != 0;
}

void RoutineApp::InitDefaultSchoolLocked() {
    school_.enabled = true;
    school_.weekday_mask = kMaskWeekday;
    school_.auto_pause_weekend = true;
    school_.steps = {
        {1, "起床", 7, 0, true, StepState::kPending, "", -1, 0},
        {2, "刷牙洗脸", 7, 5, true, StepState::kPending, "", -1, 0},
        {3, "吃早餐", 7, 15, true, StepState::kPending, "", -1, 0},
        {4, "检查书包", 7, 25, true, StepState::kPending, "", -1, 0},
        {5, "准备出门", 7, 40, true, StepState::kPending, "", -1, 0},
    };
}

void RoutineApp::Initialize() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (initialized_) {
        return;
    }
    initialized_ = true;
    InitDefaultSchoolLocked();
    LoadLocked();
    struct tm tmv{};
    time_t now = 0;
    if (GetLocalTime(tmv, now)) {
        HandleDayRolloverLocked(MakeDayKey(tmv));
    }
    ESP_LOGI(kTag, "RoutineApp ready: items=%u school_steps=%u water=%s(%dmin)",
             static_cast<unsigned>(items_.size()), static_cast<unsigned>(school_.steps.size()),
             water_.enabled ? "on" : "off", water_.interval_min);
}

void RoutineApp::HandleDayRolloverLocked(long long today_day_key) {
    if (last_day_key_ == today_day_key) {
        return;
    }
    last_day_key_ = today_day_key;
    for (auto& s : school_.steps) {
        if (water_.log_day_key != today_day_key) {
            s.today_state = StepState::kPending;
            s.completed_time.clear();
        }
        s.snooze_until_epoch = 0;
    }
    if (water_.log_day_key != today_day_key) {
        water_.log_day_key = today_day_key;
        water_.confirm_times.clear();
        water_.next_fire_epoch = 0;
        water_.last_fired_slot = -1;
        SaveLocked();
    }
    ++revision_;
}

bool RoutineApp::IsQuietAtLocked(int minute_of_day) const {
    if (!quiet_.enabled) {
        return false;
    }
    const int start = quiet_.start_hour * 60 + quiet_.start_minute;
    const int end = quiet_.end_hour * 60 + quiet_.end_minute;
    if (start == end) {
        return false;
    }
    if (start < end) {
        return minute_of_day >= start && minute_of_day < end;
    }
    /* 跨午夜，例如 21:30 ~ 次日 06:45 */
    return minute_of_day >= start || minute_of_day < end;
}

std::vector<RoutineItem> RoutineApp::ListItems() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return items_;
}

uint64_t RoutineApp::AddItem(const std::string& name, int hour, int minute, uint8_t mask,
                             int advance_min, int repeat_interval_min) {
    const std::string clean = SanitizeField(name);
    if (clean.empty() || hour < 0 || hour > 23 || minute < 0 || minute > 59) {
        return 0;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (static_cast<int>(items_.size()) >= kMaxItems) {
        return 0;
    }
    RoutineItem item;
    item.id = next_id_++;
    item.name = clean;
    item.hour = hour;
    item.minute = minute;
    item.enabled = true;
    item.weekday_mask = (mask == 0) ? kMaskDaily : mask;
    item.advance_min = std::clamp(advance_min, 0, 30);
    item.repeat_interval_min = std::clamp(repeat_interval_min, 0, 30);
    items_.push_back(item);
    std::sort(items_.begin(), items_.end(), [](const RoutineItem& a, const RoutineItem& b) {
        return a.hour * 60 + a.minute < b.hour * 60 + b.minute;
    });
    SaveLocked();
    ++revision_;
    return item.id;
}

bool RoutineApp::UpdateItem(uint64_t id, const std::string& name, int hour, int minute,
                            uint8_t mask, int advance_min, int repeat_interval_min) {
    const std::string clean = SanitizeField(name);
    if (clean.empty() || hour < 0 || hour > 23 || minute < 0 || minute > 59) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& item : items_) {
        if (item.id == id) {
            item.name = clean;
            item.hour = hour;
            item.minute = minute;
            item.weekday_mask = (mask == 0) ? kMaskDaily : mask;
            item.advance_min = std::clamp(advance_min, 0, 30);
            item.repeat_interval_min = std::clamp(repeat_interval_min, 0, 30);
            item.last_fired_key = -1;
            item.snooze_until_epoch = 0;
            std::sort(items_.begin(), items_.end(), [](const RoutineItem& a, const RoutineItem& b) {
                return a.hour * 60 + a.minute < b.hour * 60 + b.minute;
            });
            SaveLocked();
            ++revision_;
            return true;
        }
    }
    return false;
}

bool RoutineApp::SetItemEnabled(uint64_t id, bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& item : items_) {
        if (item.id == id) {
            item.enabled = enabled;
            item.snooze_until_epoch = 0;
            if (!enabled && active_prompt_.kind == TriggerKind::kRoutine &&
                active_prompt_.target_id == id) {
                active_prompt_ = ActivePrompt{};
            }
            SaveLocked();
            ++revision_;
            return true;
        }
    }
    return false;
}

bool RoutineApp::RemoveItem(uint64_t id) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = std::find_if(items_.begin(), items_.end(),
                                 [id](const RoutineItem& item) { return item.id == id; });
    if (it == items_.end()) {
        return false;
    }
    items_.erase(it);
    if (active_prompt_.kind == TriggerKind::kRoutine && active_prompt_.target_id == id) {
        active_prompt_ = ActivePrompt{};
    }
    SaveLocked();
    ++revision_;
    return true;
}

bool RoutineApp::FindItemByName(const std::string& name, RoutineItem& out) const {
    if (name.empty()) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& item : items_) {
        if (item.name == name) {
            out = item;
            return true;
        }
    }
    for (const auto& item : items_) {
        if (item.name.find(name) != std::string::npos ||
            name.find(item.name) != std::string::npos) {
            out = item;
            return true;
        }
    }
    return false;
}

QuietHours RoutineApp::GetQuietHours() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return quiet_;
}

void RoutineApp::SetQuietHours(const QuietHours& q) {
    std::lock_guard<std::mutex> lock(mutex_);
    quiet_.enabled = q.enabled;
    quiet_.start_hour = std::clamp(q.start_hour, 0, 23);
    quiet_.start_minute = std::clamp(q.start_minute, 0, 59);
    quiet_.end_hour = std::clamp(q.end_hour, 0, 23);
    quiet_.end_minute = std::clamp(q.end_minute, 0, 59);
    SaveLocked();
    ++revision_;
}

bool RoutineApp::IsInQuietHoursNow() const {
    std::lock_guard<std::mutex> lock(mutex_);
    struct tm tmv{};
    time_t now = 0;
    if (!GetLocalTime(tmv, now)) {
        return false;
    }
    return IsQuietAtLocked(tmv.tm_hour * 60 + tmv.tm_min);
}

SchoolPlan RoutineApp::GetSchoolPlan() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return school_;
}

void RoutineApp::SetSchoolEnabled(bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    school_.enabled = enabled;
    SaveLocked();
    ++revision_;
}

void RoutineApp::SetSchoolWeekdays(uint8_t mask, bool auto_pause_weekend) {
    std::lock_guard<std::mutex> lock(mutex_);
    school_.weekday_mask = (mask == 0) ? kMaskWeekday : mask;
    school_.auto_pause_weekend = auto_pause_weekend;
    SaveLocked();
    ++revision_;
}

bool RoutineApp::UpdateSchoolStep(int step_index, const std::string& name, int hour, int minute,
                                  bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (step_index < 0 || step_index >= static_cast<int>(school_.steps.size())) {
        return false;
    }
    auto& step = school_.steps[step_index];
    if (!name.empty()) {
        step.name = SanitizeField(name);
    }
    step.hour = std::clamp(hour, 0, 23);
    step.minute = std::clamp(minute, 0, 59);
    step.enabled = enabled;
    step.last_fired_key = -1;
    step.snooze_until_epoch = 0;
    SaveLocked();
    ++revision_;
    return true;
}

bool RoutineApp::MarkSchoolStep(int step_index, StepState state) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (step_index < 0 || step_index >= static_cast<int>(school_.steps.size())) {
        return false;
    }
    auto& step = school_.steps[step_index];
    step.today_state = state;
    step.snooze_until_epoch = 0;
    if (state == StepState::kDone) {
        struct tm tmv{};
        time_t now = 0;
        if (GetLocalTime(tmv, now)) {
            step.completed_time = FormatHm(tmv.tm_hour, tmv.tm_min);
        }
    } else if (state == StepState::kPending) {
        step.completed_time.clear();
    }
    if (active_prompt_.kind == TriggerKind::kSchoolStep &&
        active_prompt_.target_id == static_cast<uint64_t>(step.id)) {
        active_prompt_ = ActivePrompt{};
    }
    SaveLocked();
    ++revision_;
    return true;
}

bool RoutineApp::SnoozeSchoolStep(int step_index, int minutes) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (step_index < 0 || step_index >= static_cast<int>(school_.steps.size())) {
        return false;
    }
    const int mins = std::clamp(minutes, 1, 30);
    auto& step = school_.steps[step_index];
    step.snooze_until_epoch = static_cast<long long>(time(nullptr)) + mins * 60LL;
    if (active_prompt_.kind == TriggerKind::kSchoolStep &&
        active_prompt_.target_id == static_cast<uint64_t>(step.id)) {
        active_prompt_ = ActivePrompt{};
    }
    ++revision_;
    return true;
}

int RoutineApp::ActiveSchoolStepIndex() const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (size_t i = 0; i < school_.steps.size(); ++i) {
        if (school_.steps[i].enabled && school_.steps[i].today_state == StepState::kPending) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

int RoutineApp::SchoolDoneCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    int done = 0;
    for (const auto& s : school_.steps) {
        if (s.enabled && s.today_state == StepState::kDone) {
            ++done;
        }
    }
    return done;
}

bool RoutineApp::IsSchoolActiveToday() const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!school_.enabled) {
        return false;
    }
    struct tm tmv{};
    time_t now = 0;
    if (!GetLocalTime(tmv, now)) {
        return true;
    }
    const bool is_weekend = (tmv.tm_wday == 0 || tmv.tm_wday == 6);
    if (school_.auto_pause_weekend && is_weekend) {
        return false;
    }
    return WeekdayMatches(school_.weekday_mask, tmv.tm_wday);
}

WaterConfig RoutineApp::GetWaterConfig() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return water_;
}

void RoutineApp::SetWaterConfig(bool enabled, int interval_min, int start_hour, int start_min,
                                int end_hour, int end_min, bool use_fixed_times,
                                const std::vector<int>& fixed_times) {
    std::lock_guard<std::mutex> lock(mutex_);
    water_.enabled = enabled;
    water_.interval_min = std::clamp(interval_min, 15, 240);
    water_.start_hour = std::clamp(start_hour, 0, 23);
    water_.start_minute = std::clamp(start_min, 0, 59);
    water_.end_hour = std::clamp(end_hour, 0, 23);
    water_.end_minute = std::clamp(end_min, 0, 59);
    water_.use_fixed_times = use_fixed_times;
    if (!fixed_times.empty()) {
        water_.fixed_minutes_of_day = fixed_times;
        if (water_.fixed_minutes_of_day.size() > 8) {
            water_.fixed_minutes_of_day.resize(8);
        }
    }
    water_.next_fire_epoch = 0;
    water_.last_fired_slot = -1;
    SaveLocked();
    ++revision_;
}

int RoutineApp::ConfirmWaterDrank() {
    std::lock_guard<std::mutex> lock(mutex_);
    struct tm tmv{};
    time_t now = 0;
    std::string hm = "--:--";
    if (GetLocalTime(tmv, now)) {
        const long long day_key = MakeDayKey(tmv);
        if (water_.log_day_key != day_key) {
            water_.log_day_key = day_key;
            water_.confirm_times.clear();
        }
        hm = FormatHm(tmv.tm_hour, tmv.tm_min);
        water_.next_fire_epoch =
            static_cast<long long>(now) + static_cast<long long>(water_.interval_min) * 60LL;
    }
    if (water_.confirm_times.size() < 24) {
        water_.confirm_times.push_back(hm);
    }
    if (active_prompt_.kind == TriggerKind::kWater) {
        active_prompt_ = ActivePrompt{};
    }
    SaveLocked();
    ++revision_;
    return static_cast<int>(water_.confirm_times.size());
}

void RoutineApp::SetPromptHandler(PromptHandler handler) {
    std::lock_guard<std::mutex> lock(mutex_);
    prompt_handler_ = std::move(handler);
}

bool RoutineApp::HasActivePrompt() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return active_prompt_.kind != TriggerKind::kNone;
}

ActivePrompt RoutineApp::CurrentPrompt() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return active_prompt_;
}

void RoutineApp::RespondAck() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (active_prompt_.kind == TriggerKind::kNone) {
        return;
    }
    active_prompt_ = ActivePrompt{};
    ++revision_;
}

void RoutineApp::RespondSnooze(int mins) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (active_prompt_.kind == TriggerKind::kNone) {
        return;
    }
    const int delay = std::clamp(mins, 1, 30);
    const long long target_epoch = static_cast<long long>(time(nullptr)) + delay * 60LL;
    if (active_prompt_.kind == TriggerKind::kRoutine) {
        for (auto& item : items_) {
            if (item.id == active_prompt_.target_id) {
                item.snooze_until_epoch = target_epoch;
                break;
            }
        }
    } else if (active_prompt_.kind == TriggerKind::kSchoolStep) {
        for (auto& step : school_.steps) {
            if (static_cast<uint64_t>(step.id) == active_prompt_.target_id) {
                step.snooze_until_epoch = target_epoch;
                break;
            }
        }
    } else if (active_prompt_.kind == TriggerKind::kWater) {
        water_.next_fire_epoch = target_epoch;
    }
    active_prompt_ = ActivePrompt{};
    ++revision_;
}

void RoutineApp::RespondDone() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (active_prompt_.kind == TriggerKind::kNone) {
        return;
    }
    struct tm tmv{};
    time_t now = 0;
    const bool has_time = GetLocalTime(tmv, now);
    const long long day_key = has_time ? MakeDayKey(tmv) : last_day_key_;

    if (active_prompt_.kind == TriggerKind::kRoutine) {
        for (auto& item : items_) {
            if (item.id == active_prompt_.target_id) {
                item.done_day_key = day_key;
                item.snooze_until_epoch = 0;
                break;
            }
        }
    } else if (active_prompt_.kind == TriggerKind::kSchoolStep) {
        for (auto& step : school_.steps) {
            if (static_cast<uint64_t>(step.id) == active_prompt_.target_id) {
                step.today_state = StepState::kDone;
                step.completed_time = has_time ? FormatHm(tmv.tm_hour, tmv.tm_min) : "--:--";
                step.snooze_until_epoch = 0;
                break;
            }
        }
    } else if (active_prompt_.kind == TriggerKind::kWater) {
        if (has_time) {
            if (water_.log_day_key != day_key) {
                water_.log_day_key = day_key;
                water_.confirm_times.clear();
            }
            if (water_.confirm_times.size() < 24) {
                water_.confirm_times.push_back(FormatHm(tmv.tm_hour, tmv.tm_min));
            }
            water_.next_fire_epoch =
                static_cast<long long>(now) + static_cast<long long>(water_.interval_min) * 60LL;
        }
    }
    active_prompt_ = ActivePrompt{};
    SaveLocked();
    ++revision_;
}

void RoutineApp::RespondSkipToday() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (active_prompt_.kind == TriggerKind::kNone) {
        return;
    }
    struct tm tmv{};
    time_t now = 0;
    const long long day_key = GetLocalTime(tmv, now) ? MakeDayKey(tmv) : last_day_key_;

    if (active_prompt_.kind == TriggerKind::kRoutine) {
        for (auto& item : items_) {
            if (item.id == active_prompt_.target_id) {
                item.skipped_day_key = day_key;
                item.snooze_until_epoch = 0;
                break;
            }
        }
    } else if (active_prompt_.kind == TriggerKind::kSchoolStep) {
        for (auto& step : school_.steps) {
            if (static_cast<uint64_t>(step.id) == active_prompt_.target_id) {
                step.today_state = StepState::kSkipped;
                step.snooze_until_epoch = 0;
                break;
            }
        }
    } else if (active_prompt_.kind == TriggerKind::kWater) {
        /* 跳过本次，按下一轮间隔继续 */
        water_.next_fire_epoch = static_cast<long long>(time(nullptr)) +
                                 static_cast<long long>(water_.interval_min) * 60LL;
    }
    active_prompt_ = ActivePrompt{};
    SaveLocked();
    ++revision_;
}

void RoutineApp::Tick() {
    struct tm tmv{};
    time_t now = 0;
    if (!GetLocalTime(tmv, now)) {
        return; /* 时间尚未通过 NTP/OTA 校准，安全跳过 */
    }

    const int minute_of_day = tmv.tm_hour * 60 + tmv.tm_min;
    const long long day_key = MakeDayKey(tmv);
    const long long slot_key = day_key * 1440LL + minute_of_day;

    ActivePrompt to_fire;
    PromptHandler handler;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_) {
            initialized_ = true;
            InitDefaultSchoolLocked();
            LoadLocked();
        }

        /* 检测到大幅时间校准跳变（>5 分钟）时重置基于 epoch 的临时调度，避免补发旧提醒 */
        if (last_tick_epoch_ > 0 &&
            std::llabs(static_cast<long long>(now - last_tick_epoch_)) > 300) {
            ESP_LOGI(kTag, "clock sync jump detected (%lld s), realigning schedule",
                     static_cast<long long>(now - last_tick_epoch_));
            water_.next_fire_epoch = 0;
            for (auto& it : items_) {
                it.snooze_until_epoch = 0;
            }
            for (auto& st : school_.steps) {
                st.snooze_until_epoch = 0;
            }
        }
        last_tick_epoch_ = now;
        HandleDayRolloverLocked(day_key);

        const bool in_quiet = IsQuietAtLocked(minute_of_day);

        /* 1. 温和重复提醒（仅当当前弹窗仍存在且未超上限且不在安静时段） */
        if (active_prompt_.kind != TriggerKind::kNone && active_prompt_.next_repeat_epoch > 0 &&
            static_cast<long long>(now) >= active_prompt_.next_repeat_epoch) {
            if (!in_quiet && active_prompt_.remind_count < kMaxGentleRepeats) {
                ++active_prompt_.remind_count;
                /* 维持原重复间隔 */
                int rep_min = 5;
                if (active_prompt_.kind == TriggerKind::kRoutine) {
                    for (const auto& item : items_) {
                        if (item.id == active_prompt_.target_id && item.repeat_interval_min > 0) {
                            rep_min = item.repeat_interval_min;
                        }
                    }
                }
                active_prompt_.next_repeat_epoch =
                    static_cast<long long>(now) + static_cast<long long>(rep_min) * 60LL;
                to_fire = active_prompt_;
                ++revision_;
            } else {
                active_prompt_.next_repeat_epoch = 0;
            }
        }

        /* 2. 检查普通日常提醒（含提前提醒与稍后提醒） */
        if (to_fire.kind == TriggerKind::kNone && !in_quiet) {
            for (auto& item : items_) {
                if (!item.enabled || item.done_day_key == day_key ||
                    item.skipped_day_key == day_key) {
                    continue;
                }
                bool hit = false;
                bool is_advance = false;
                if (item.snooze_until_epoch > 0 &&
                    static_cast<long long>(now) >= item.snooze_until_epoch) {
                    item.snooze_until_epoch = 0;
                    hit = true;
                } else if (WeekdayMatches(item.weekday_mask, tmv.tm_wday)) {
                    const int target_min = item.hour * 60 + item.minute;
                    const int adv_min = (target_min - item.advance_min + 1440) % 1440;
                    const long long main_key = slot_key * 2LL;
                    const long long adv_key = slot_key * 2LL + 1LL;
                    if (item.advance_min > 0 && minute_of_day == adv_min &&
                        item.last_fired_key != adv_key) {
                        item.last_fired_key = adv_key;
                        hit = true;
                        is_advance = true;
                    } else if (minute_of_day == target_min && item.last_fired_key != main_key) {
                        item.last_fired_key = main_key;
                        hit = true;
                        if (item.weekday_mask == kMaskOnce) {
                            item.enabled = false;
                            SaveLocked();
                        }
                    }
                }
                if (hit) {
                    ActivePrompt p;
                    p.kind = TriggerKind::kRoutine;
                    p.target_id = item.id;
                    p.is_advance = is_advance;
                    p.title = is_advance ? ("马上要「" + item.name + "」啦")
                                         : ("该「" + item.name + "」啦");
                    p.detail = is_advance ? (FormatHm(item.hour, item.minute) + " · 提前 " +
                                             std::to_string(item.advance_min) + " 分钟提醒")
                                          : (FormatHm(item.hour, item.minute) + " · 温柔日常提醒");
                    p.remind_count = 1;
                    if (!is_advance && item.repeat_interval_min > 0) {
                        p.next_repeat_epoch =
                            static_cast<long long>(now) +
                            static_cast<long long>(item.repeat_interval_min) * 60LL;
                    }
                    active_prompt_ = p;
                    to_fire = p;
                    ++revision_;
                    break;
                }
            }
        }

        /* 3. 检查上学准备流程（分阶段推进，周末可自动暂停） */
        if (to_fire.kind == TriggerKind::kNone && !in_quiet && school_.enabled) {
            const bool is_weekend = (tmv.tm_wday == 0 || tmv.tm_wday == 6);
            const bool school_today = !(school_.auto_pause_weekend && is_weekend) &&
                                      WeekdayMatches(school_.weekday_mask, tmv.tm_wday);
            if (school_today) {
                for (size_t i = 0; i < school_.steps.size(); ++i) {
                    auto& step = school_.steps[i];
                    if (!step.enabled || step.today_state != StepState::kPending) {
                        continue;
                    }
                    bool hit = false;
                    if (step.snooze_until_epoch > 0 &&
                        static_cast<long long>(now) >= step.snooze_until_epoch) {
                        step.snooze_until_epoch = 0;
                        hit = true;
                    } else if (step.hour * 60 + step.minute == minute_of_day &&
                               step.last_fired_key != slot_key) {
                        step.last_fired_key = slot_key;
                        hit = true;
                    }
                    if (hit) {
                        ActivePrompt p;
                        p.kind = TriggerKind::kSchoolStep;
                        p.target_id = static_cast<uint64_t>(step.id);
                        p.title = "上学准备：" + step.name;
                        p.detail = "第 " + std::to_string(i + 1) + "/" +
                                   std::to_string(school_.steps.size()) + " 步 · " +
                                   FormatHm(step.hour, step.minute);
                        p.remind_count = 1;
                        active_prompt_ = p;
                        to_fire = p;
                        ++revision_;
                        break;
                    }
                }
            }
        }

        /* 4. 检查喝水提醒（生效时段内且避开安静时段） */
        if (to_fire.kind == TriggerKind::kNone && !in_quiet && water_.enabled) {
            const int w_start = water_.start_hour * 60 + water_.start_minute;
            const int w_end = water_.end_hour * 60 + water_.end_minute;
            const bool in_window = (w_start <= w_end)
                                       ? (minute_of_day >= w_start && minute_of_day <= w_end)
                                       : (minute_of_day >= w_start || minute_of_day <= w_end);
            if (in_window) {
                bool water_hit = false;
                if (water_.use_fixed_times && !water_.fixed_minutes_of_day.empty()) {
                    for (int fm : water_.fixed_minutes_of_day) {
                        if (fm == minute_of_day && water_.last_fired_slot != slot_key) {
                            water_.last_fired_slot = slot_key;
                            water_hit = true;
                            break;
                        }
                    }
                } else {
                    if (water_.next_fire_epoch <= 0) {
                        water_.next_fire_epoch = static_cast<long long>(now) +
                                                 static_cast<long long>(water_.interval_min) * 60LL;
                    } else if (static_cast<long long>(now) >= water_.next_fire_epoch) {
                        water_.next_fire_epoch = static_cast<long long>(now) +
                                                 static_cast<long long>(water_.interval_min) * 60LL;
                        water_hit = true;
                    }
                }
                if (water_hit) {
                    ActivePrompt p;
                    p.kind = TriggerKind::kWater;
                    p.target_id = 0;
                    p.title = "喝口水休息一下吧";
                    p.detail = "今日已确认喝水 " + std::to_string(water_.confirm_times.size()) +
                               " 次 · 点「喝好了」记录";
                    p.remind_count = 1;
                    active_prompt_ = p;
                    to_fire = p;
                    ++revision_;
                }
            }
        }

        handler = prompt_handler_;
    }

    if (to_fire.kind != TriggerKind::kNone) {
        ESP_LOGI(kTag, "routine prompt fired: kind=%d title=%s", static_cast<int>(to_fire.kind),
                 to_fire.title.c_str());
        if (handler) {
            handler(to_fire);
        }
    }
}

std::string RoutineApp::HomeBadgeText() const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (active_prompt_.kind != TriggerKind::kNone) {
        return "待确认";
    }
    int total = 0;
    int done = 0;
    for (const auto& s : school_.steps) {
        if (s.enabled) {
            ++total;
            if (s.today_state == StepState::kDone) {
                ++done;
            }
        }
    }
    if (school_.enabled && total > 0 && done > 0) {
        return std::to_string(done) + "/" + std::to_string(total);
    }
    if (!water_.confirm_times.empty()) {
        return "水" + std::to_string(water_.confirm_times.size()) + "次";
    }
    int enabled_items = 0;
    for (const auto& it : items_) {
        if (it.enabled) {
            ++enabled_items;
        }
    }
    return enabled_items > 0 ? (std::to_string(enabled_items) + "项") : "";
}

unsigned RoutineApp::Revision() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return revision_;
}

void RoutineApp::SaveLocked() {
    /* 紧凑文本序列化，控制在 ~400~700 字节内，极省 16KB NVS 空间 */
    std::ostringstream cfg;
    cfg << "Q=" << (quiet_.enabled ? 1 : 0) << ',' << quiet_.start_hour << ','
        << quiet_.start_minute << ',' << quiet_.end_hour << ',' << quiet_.end_minute << '\n';
    cfg << "W=" << (water_.enabled ? 1 : 0) << ',' << (water_.use_fixed_times ? 1 : 0) << ','
        << water_.interval_min << ',' << water_.start_hour << ',' << water_.start_minute << ','
        << water_.end_hour << ',' << water_.end_minute;
    for (int fm : water_.fixed_minutes_of_day) {
        cfg << ',' << fm;
    }
    cfg << '\n';
    cfg << "S=" << (school_.enabled ? 1 : 0) << ',' << static_cast<int>(school_.weekday_mask) << ','
        << (school_.auto_pause_weekend ? 1 : 0) << '\n';
    for (const auto& st : school_.steps) {
        cfg << "P=" << st.id << '|' << SanitizeField(st.name) << '|' << st.hour << '|' << st.minute
            << '|' << (st.enabled ? 1 : 0) << '\n';
    }
    for (const auto& it : items_) {
        cfg << "I=" << it.id << '|' << SanitizeField(it.name) << '|' << it.hour << '|' << it.minute
            << '|' << (it.enabled ? 1 : 0) << '|' << static_cast<int>(it.weekday_mask) << '|'
            << it.advance_min << '|' << it.repeat_interval_min << '\n';
    }
    WriteStringStore(kNvsKeyCfg, cfg.str());

    std::ostringstream log;
    log << "D=" << water_.log_day_key << '\n';
    log << "WT=";
    for (size_t i = 0; i < water_.confirm_times.size(); ++i) {
        if (i > 0) {
            log << ',';
        }
        log << water_.confirm_times[i];
    }
    log << '\n';
    log << "SP=";
    for (size_t i = 0; i < school_.steps.size(); ++i) {
        if (i > 0) {
            log << ',';
        }
        log << static_cast<int>(school_.steps[i].today_state) << '@'
            << school_.steps[i].completed_time;
    }
    log << '\n';
    WriteStringStore(kNvsKeyLog, log.str());
}

void RoutineApp::LoadLocked() {
    const std::string cfg = ReadStringStore(kNvsKeyCfg);
    if (!cfg.empty()) {
        std::vector<SchoolStep> loaded_steps;
        items_.clear();
        next_id_ = 1;
        std::istringstream iss(cfg);
        std::string line;
        while (std::getline(iss, line)) {
            if (line.size() < 3 || line[1] != '=') {
                continue;
            }
            const char tag = line[0];
            const std::string body = line.substr(2);
            if (tag == 'Q') {
                auto p = Split(body, ',');
                if (p.size() >= 5) {
                    quiet_.enabled = std::atoi(p[0].c_str()) != 0;
                    quiet_.start_hour = std::clamp(std::atoi(p[1].c_str()), 0, 23);
                    quiet_.start_minute = std::clamp(std::atoi(p[2].c_str()), 0, 59);
                    quiet_.end_hour = std::clamp(std::atoi(p[3].c_str()), 0, 23);
                    quiet_.end_minute = std::clamp(std::atoi(p[4].c_str()), 0, 59);
                }
            } else if (tag == 'W') {
                auto p = Split(body, ',');
                if (p.size() >= 7) {
                    water_.enabled = std::atoi(p[0].c_str()) != 0;
                    water_.use_fixed_times = std::atoi(p[1].c_str()) != 0;
                    water_.interval_min = std::clamp(std::atoi(p[2].c_str()), 15, 240);
                    water_.start_hour = std::clamp(std::atoi(p[3].c_str()), 0, 23);
                    water_.start_minute = std::clamp(std::atoi(p[4].c_str()), 0, 59);
                    water_.end_hour = std::clamp(std::atoi(p[5].c_str()), 0, 23);
                    water_.end_minute = std::clamp(std::atoi(p[6].c_str()), 0, 59);
                    water_.fixed_minutes_of_day.clear();
                    for (size_t i = 7; i < p.size() && water_.fixed_minutes_of_day.size() < 8;
                         ++i) {
                        if (!p[i].empty()) {
                            water_.fixed_minutes_of_day.push_back(
                                std::clamp(std::atoi(p[i].c_str()), 0, 1439));
                        }
                    }
                }
            } else if (tag == 'S') {
                auto p = Split(body, ',');
                if (p.size() >= 3) {
                    school_.enabled = std::atoi(p[0].c_str()) != 0;
                    school_.weekday_mask = static_cast<uint8_t>(std::atoi(p[1].c_str()) & 0xFF);
                    school_.auto_pause_weekend = std::atoi(p[2].c_str()) != 0;
                }
            } else if (tag == 'P') {
                auto p = Split(body, '|');
                if (p.size() >= 5 && loaded_steps.size() < 8) {
                    SchoolStep st;
                    st.id = std::atoi(p[0].c_str());
                    st.name = p[1];
                    st.hour = std::clamp(std::atoi(p[2].c_str()), 0, 23);
                    st.minute = std::clamp(std::atoi(p[3].c_str()), 0, 59);
                    st.enabled = std::atoi(p[4].c_str()) != 0;
                    loaded_steps.push_back(std::move(st));
                }
            } else if (tag == 'I') {
                auto p = Split(body, '|');
                if (p.size() >= 8 && static_cast<int>(items_.size()) < kMaxItems) {
                    RoutineItem it;
                    it.id = static_cast<uint64_t>(std::strtoull(p[0].c_str(), nullptr, 10));
                    it.name = p[1];
                    it.hour = std::clamp(std::atoi(p[2].c_str()), 0, 23);
                    it.minute = std::clamp(std::atoi(p[3].c_str()), 0, 59);
                    it.enabled = std::atoi(p[4].c_str()) != 0;
                    it.weekday_mask = static_cast<uint8_t>(std::atoi(p[5].c_str()) & 0xFF);
                    it.advance_min = std::clamp(std::atoi(p[6].c_str()), 0, 30);
                    it.repeat_interval_min = std::clamp(std::atoi(p[7].c_str()), 0, 30);
                    if (it.id >= next_id_) {
                        next_id_ = it.id + 1;
                    }
                    items_.push_back(std::move(it));
                }
            }
        }
        if (!loaded_steps.empty()) {
            school_.steps = std::move(loaded_steps);
        }
    }

    const std::string log = ReadStringStore(kNvsKeyLog);
    if (!log.empty()) {
        std::istringstream iss(log);
        std::string line;
        while (std::getline(iss, line)) {
            if (line.rfind("D=", 0) == 0) {
                water_.log_day_key = std::strtoll(line.substr(2).c_str(), nullptr, 10);
            } else if (line.rfind("WT=", 0) == 0) {
                water_.confirm_times.clear();
                for (const auto& t : Split(line.substr(3), ',')) {
                    if (!t.empty() && water_.confirm_times.size() < 24) {
                        water_.confirm_times.push_back(t);
                    }
                }
            } else if (line.rfind("SP=", 0) == 0) {
                auto parts = Split(line.substr(3), ',');
                for (size_t i = 0; i < parts.size() && i < school_.steps.size(); ++i) {
                    const auto at = parts[i].find('@');
                    if (at == std::string::npos) {
                        continue;
                    }
                    const int st = std::atoi(parts[i].substr(0, at).c_str());
                    if (st >= 0 && st <= 2) {
                        school_.steps[i].today_state = static_cast<StepState>(st);
                        school_.steps[i].completed_time = parts[i].substr(at + 1);
                    }
                }
            }
        }
    }
}

}  // namespace routine
