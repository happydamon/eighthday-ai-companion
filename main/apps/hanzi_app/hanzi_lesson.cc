#include "hanzi_lesson.h"

#include <esp_log.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#ifdef ESP_PLATFORM
#include "settings.h"
#endif

namespace hanzi {
namespace {

constexpr const char* kTag = "HanziLesson";
constexpr const char* kNamespace = "hanzi";

/* 一笔动画基础时长（100% 速度）；适配 212×212 触摸屏手指粗细的友好容差 */
constexpr uint32_t kStrokeBaseMs = 650;
constexpr float kCoverageRadius = 215.0f;
constexpr float kStartRadius = 310.0f;
constexpr float kEndRadius = 340.0f;
constexpr float kMinCoverage = 0.45f;

float PointToPolyline(float px, float py, const std::vector<Point>& poly) {
    if (poly.empty()) {
        return 1e9f;
    }
    if (poly.size() == 1) {
        const float dx = px - poly[0].x;
        const float dy = py - poly[0].y;
        return std::sqrt(dx * dx + dy * dy);
    }
    float best = 1e9f;
    for (size_t i = 1; i < poly.size(); ++i) {
        const float ax = poly[i - 1].x;
        const float ay = poly[i - 1].y;
        const float bx = poly[i].x;
        const float by = poly[i].y;
        const float dx = bx - ax;
        const float dy = by - ay;
        const float len2 = dx * dx + dy * dy;
        float t = len2 <= 1e-6f ? 0.0f : ((px - ax) * dx + (py - ay) * dy) / len2;
        t = std::clamp(t, 0.0f, 1.0f);
        const float qx = ax + t * dx - px;
        const float qy = ay + t * dy - py;
        best = std::min(best, std::sqrt(qx * qx + qy * qy));
    }
    return best;
}

std::string HexKey(char32_t code) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%lX", static_cast<unsigned long>(code));
    return std::string(buf);
}

std::vector<std::string> Split(const std::string& text, char sep) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : text) {
        if (c == sep) {
            if (!cur.empty()) {
                out.push_back(cur);
                cur.clear();
            }
        } else {
            cur.push_back(c);
        }
    }
    if (!cur.empty()) {
        out.push_back(cur);
    }
    return out;
}

}  // namespace

Lesson& Lesson::Get() {
    static Lesson instance;
    return instance;
}

void Lesson::Initialize() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (initialized_) {
        return;
    }
    initialized_ = true;
    ready_ = EnsureOpen();
    dict_ready_ = EnsureDictOpen();
    LoadRecordsLocked();
    /* 不预置任何内置汉字：current_ 保持为 0，由用户通过语音指定要学的字再实时获取。 */
    if (current_ != 0) {
        LoadCurrentLocked();
    }
    ESP_LOGI(kTag, "init: pure realtime online mode (no built-in chars)");
}

bool Lesson::Ready() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return ready_;
}

bool Lesson::DictReady() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return dict_ready_;
}

void Lesson::LoadCurrentLocked() {
    glyph_ = LoadSnapshot(current_);
    info_ = dict_ready_ ? LookupDictSnapshot(current_) : nullptr;
    stroke_index_ = 0;
    progress_ = 0.0f;
    playing_ = false;
    finished_ = false;
    stroke_elapsed_ms_ = 0;
    ink_.clear();
    ink_active_ = false;
    last_score_ = StrokeScore();
    ++revision_;
}

bool Lesson::Select(char32_t code) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!IsCjkHanzi(code)) {
        return false;
    }
    AddToCharList(code);
    current_ = code;
    auto_play_on_ready_ = false;
    LoadCurrentLocked();
    if (glyph_ == nullptr) {
        FetchAsync(code, GetFetchState(code) == FetchState::kFailed);
    }
    if (info_ == nullptr) {
        FetchDictAsync(code, GetDictFetchState(code) == DictFetchState::kFailed);
    }
    return glyph_ != nullptr || GetFetchState(code) == FetchState::kFetching;
}

bool Lesson::SelectText(const std::string& utf8) { return Select(FromUtf8(utf8)); }

bool Lesson::RefreshOnline() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (current_ == 0) {
        return false;
    }
    bool updated = false;
    if (glyph_ == nullptr) {
        const FetchState state = GetFetchState(current_);
        if (state == FetchState::kReady) {
            glyph_ = LoadSnapshot(current_);
            if (glyph_ != nullptr) {
                stroke_index_ = 0;
                progress_ = mode_ == Mode::kOrder ? 0.0f : 1.0f;
                finished_ = false;
                stroke_elapsed_ms_ = 0;
                if (auto_play_on_ready_ && mode_ == Mode::kOrder) {
                    auto_play_on_ready_ = false;
                    playing_ = true;
                }
                updated = true;
            }
        } else if (state == FetchState::kFailed) {
            updated = true;
        }
    }
    if (info_ == nullptr) {
        const DictFetchState dstate = GetDictFetchState(current_);
        if (dstate == DictFetchState::kReady) {
            info_ = LookupDictSnapshot(current_);
            if (info_ != nullptr) {
                updated = true;
            }
        } else if (dstate == DictFetchState::kFailed) {
            updated = true;
        }
    }
    if (updated) {
        ++revision_;
    }
    return glyph_ != nullptr || info_ != nullptr;
}

bool Lesson::RetryFetch() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!IsCjkHanzi(current_)) {
        return false;
    }
    glyph_.reset();
    info_.reset();
    auto_play_on_ready_ = (mode_ == Mode::kOrder);
    FetchAsync(current_, true);
    FetchDictAsync(current_, true);
    ++revision_;
    return true;
}

void Lesson::EnsureCurrentFetched() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!IsCjkHanzi(current_)) {
        return;
    }
    bool touched = false;
    if (glyph_ == nullptr) {
        if (GetFetchState(current_) == FetchState::kReady) {
            glyph_ = LoadSnapshot(current_);
        } else {
            auto_play_on_ready_ = (mode_ == Mode::kOrder);
            FetchAsync(current_, GetFetchState(current_) == FetchState::kFailed);
        }
        touched = true;
    }
    if (info_ == nullptr) {
        if (GetDictFetchState(current_) == DictFetchState::kReady) {
            info_ = LookupDictSnapshot(current_);
        } else {
            FetchDictAsync(current_, GetDictFetchState(current_) == DictFetchState::kFailed);
        }
        touched = true;
    }
    if (touched) {
        ++revision_;
    }
}

void Lesson::RequestAutoPlay() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (glyph_ != nullptr) {
        stroke_index_ = 0;
        progress_ = 0.0f;
        stroke_elapsed_ms_ = 0;
        playing_ = true;
        finished_ = false;
        auto_play_on_ready_ = false;
        ++revision_;
    } else {
        auto_play_on_ready_ = true;
        ++revision_;
    }
}

int Lesson::CharCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return static_cast<int>(CharListSnapshot().size());
}

int Lesson::CurrentIndex() const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto list = CharListSnapshot();
    for (size_t i = 0; i < list.size(); ++i) {
        if (list[i] == current_) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

bool Lesson::SelectNext(int delta) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto list = CharListSnapshot();
    if (list.empty()) {
        return false;
    }
    const int count = static_cast<int>(list.size());
    int index = 0;
    for (int i = 0; i < count; ++i) {
        if (list[i] == current_) {
            index = i;
            break;
        }
    }
    int next = static_cast<int>((static_cast<int64_t>(index) + delta) % count);
    if (next < 0) {
        next += count;
    }
    current_ = list[static_cast<size_t>(next)];
    auto_play_on_ready_ = (mode_ == Mode::kOrder);
    LoadCurrentLocked();
    if (glyph_ == nullptr) {
        FetchAsync(current_, GetFetchState(current_) == FetchState::kFailed);
    } else if (mode_ == Mode::kOrder) {
        stroke_index_ = 0;
        progress_ = 0.0f;
        stroke_elapsed_ms_ = 0;
        playing_ = true;
        finished_ = false;
        auto_play_on_ready_ = false;
        ++revision_;
    }
    return true;
}

char32_t Lesson::Current() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return current_;
}

std::shared_ptr<const Glyph> Lesson::GlyphSnapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return glyph_;
}

std::shared_ptr<const Info> Lesson::DictInfoSnapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return info_;
}

ViewSnapshot Lesson::View() const {
    std::lock_guard<std::mutex> lock(mutex_);
    ViewSnapshot out;
    out.current = current_;
    out.glyph = glyph_;
    out.info = info_;
    out.pinyin = info_ != nullptr ? info_->pinyin : std::string();
    out.mode = mode_;
    out.stroke_index = stroke_index_;
    out.stroke_count = StrokeCountLocked();
    out.progress = progress_;
    out.ink = ink_;
    out.revision = revision_;
    return out;
}

const Glyph* Lesson::GlyphData() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return glyph_.get();
}

const Info* Lesson::DictInfo() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return info_.get();
}

Mode Lesson::mode() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return mode_;
}

void Lesson::SetMode(Mode mode) {
    std::lock_guard<std::mutex> lock(mutex_);
    mode_ = mode;
    playing_ = false;
    stroke_elapsed_ms_ = 0;
    ink_.clear();
    ink_active_ = false;
    if (mode == Mode::kOrder) {
        stroke_index_ = 0;
        progress_ = 0.0f;
        finished_ = false;
    } else if (mode == Mode::kDict) {
        stroke_index_ = glyph_ != nullptr ? static_cast<int>(glyph_->strokes.size()) : 0;
        progress_ = 1.0f;
    } else {
        stroke_index_ = 0;
        progress_ = 1.0f;
        finished_ = false;
    }
    ++revision_;
}

void Lesson::PlayAll() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (glyph_ == nullptr) {
        auto_play_on_ready_ = true;
        if (IsCjkHanzi(current_) && GetFetchState(current_) != FetchState::kFetching) {
            FetchAsync(current_, true);
        }
        ++revision_;
        return;
    }
    auto_play_on_ready_ = false;
    stroke_index_ = 0;
    progress_ = 0.0f;
    stroke_elapsed_ms_ = 0;
    playing_ = true;
    finished_ = false;
    ++revision_;
}

void Lesson::Pause() {
    std::lock_guard<std::mutex> lock(mutex_);
    playing_ = false;
    ++revision_;
}

void Lesson::Resume() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stroke_index_ >= StrokeCountLocked()) {
        return;
    }
    playing_ = true;
    finished_ = false;
    ++revision_;
}

void Lesson::Replay() { PlayAll(); }

void Lesson::NextStroke() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (glyph_ == nullptr) {
        return;
    }
    const int count = static_cast<int>(glyph_->strokes.size());
    playing_ = false;
    if (stroke_index_ + 1 >= count) {
        stroke_index_ = count;
        progress_ = 1.0f;
        finished_ = true;
    } else {
        ++stroke_index_;
        progress_ = 1.0f; /* 逐笔浏览时直接显示整笔 */
        finished_ = false;
    }
    stroke_elapsed_ms_ = 0;
    ++revision_;
}

void Lesson::PrevStroke() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (glyph_ == nullptr) {
        return;
    }
    playing_ = false;
    finished_ = false;
    stroke_index_ = std::max(0, stroke_index_ - 1);
    progress_ = 1.0f;
    stroke_elapsed_ms_ = 0;
    ++revision_;
}

void Lesson::PlaySingle(int index) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (glyph_ == nullptr) {
        return;
    }
    const int count = static_cast<int>(glyph_->strokes.size());
    if (index < 0 || index >= count) {
        return;
    }
    stroke_index_ = index;
    progress_ = 0.0f;
    stroke_elapsed_ms_ = 0;
    playing_ = true;
    finished_ = false;
    ++revision_;
}

void Lesson::SetSpeedPercent(int percent) {
    std::lock_guard<std::mutex> lock(mutex_);
    speed_percent_ = std::clamp(percent, 25, 300);
    ++revision_;
}

int Lesson::SpeedPercent() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return speed_percent_;
}

bool Lesson::Playing() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return playing_;
}

bool Lesson::Finished() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return finished_;
}

int Lesson::StrokeIndex() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return stroke_index_;
}

int Lesson::StrokeCountLocked() const {
    return glyph_ != nullptr ? static_cast<int>(glyph_->strokes.size()) : 0;
}

int Lesson::StrokeCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return StrokeCountLocked();
}

float Lesson::StrokeProgress() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return progress_;
}

void Lesson::Tick(uint32_t elapsed_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!playing_ || glyph_ == nullptr) {
        return;
    }
    const int count = static_cast<int>(glyph_->strokes.size());
    stroke_elapsed_ms_ += elapsed_ms;
    const uint32_t duration =
        std::max<uint32_t>(120, static_cast<uint32_t>(kStrokeBaseMs * 100 / speed_percent_));
    float p = static_cast<float>(stroke_elapsed_ms_) / duration;
    while (p >= 1.0f) {
        stroke_elapsed_ms_ = static_cast<uint32_t>((p - 1.0f) * duration);
        ++stroke_index_;
        if (stroke_index_ >= count) {
            stroke_index_ = count;
            progress_ = 1.0f;
            playing_ = false;
            finished_ = true;
            ++revision_;
            return;
        }
        p = static_cast<float>(stroke_elapsed_ms_) / duration;
    }
    progress_ = p;
    ++revision_;
}

void Lesson::BeginInk(int16_t x, int16_t y) {
    std::lock_guard<std::mutex> lock(mutex_);
    ink_.emplace_back();
    ink_.back().push_back(Point{x, y});
    ink_active_ = true;
    ++revision_;
}

void Lesson::AddInk(int16_t x, int16_t y) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!ink_active_ || ink_.empty()) {
        return;
    }
    auto& line = ink_.back();
    if (!line.empty()) {
        const int dx = x - line.back().x;
        const int dy = y - line.back().y;
        if (dx * dx + dy * dy < 16) {
            return; /* 2px 内不记录，降低点数 */
        }
    }
    line.push_back(Point{x, y});
    ++revision_;
}

StrokeScore Lesson::EvaluateLocked(const std::vector<Point>& user) {
    StrokeScore result;
    if (glyph_ == nullptr || glyph_->strokes.empty()) {
        result.reason = "还没有这个字的笔顺数据";
        return result;
    }
    if (user.size() < 2) {
        result.reason = "这一笔太短了，再写一次吧";
        return result;
    }
    /* 先把用户轨迹和每一笔比对，判断是否「顺序不对」 */
    int best_index = -1;
    int best_score = -1;
    for (size_t i = 0; i < glyph_->strokes.size(); ++i) {
        const StrokeScore s = ScoreStroke(user, glyph_->strokes[i].median);
        if (s.score > best_score) {
            best_score = s.score;
            best_index = static_cast<int>(i);
        }
    }
    const int target = std::min(stroke_index_, static_cast<int>(glyph_->strokes.size()) - 1);
    const StrokeScore mine = ScoreStroke(user, glyph_->strokes[static_cast<size_t>(target)].median);
    result = mine;
    if (!result.pass && best_index != target && best_score >= 72 && best_score > mine.score + 22) {
        result.pass = false;
        result.order_ok = false;
        char buf[64];
        std::snprintf(buf, sizeof(buf), "笔顺不对哦，先跟着高亮写第 %d 笔", target + 1);
        result.reason = buf;
        return result;
    }
    if (result.pass) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "写得真棒！得分 %d", result.score);
        result.reason = buf;
    }
    return result;
}

StrokeScore Lesson::EndInk() {
    std::lock_guard<std::mutex> lock(mutex_);
    ink_active_ = false;
    if (ink_.empty()) {
        return last_score_;
    }
    /* 自由写字模式：完全保留用户落笔，不做强制擦除或阻断。 */
    if (mode_ == Mode::kWrite) {
        StrokeScore free_res;
        free_res.pass = true;
        free_res.score = 100;
        free_res.reason = "已写 " + std::to_string(ink_.size()) + " 笔";
        last_score_ = free_res;
        ++revision_;
        return free_res;
    }
    StrokeScore score = EvaluateLocked(ink_.back());
    last_score_ = score;
    ESP_LOGI(kTag, "stroke %d/%d score=%d pass=%d (%s)", stroke_index_ + 1, StrokeCountLocked(),
             score.score, score.pass ? 1 : 0, score.reason.c_str());
    if (score.pass && glyph_ != nullptr) {
        /* 描红通过：清除临时蓝墨，将本笔吸附为干净的楷书墨迹并平滑推进下一笔。 */
        ink_.clear();
        const int count = static_cast<int>(glyph_->strokes.size());
        if (stroke_index_ + 1 < count) {
            ++stroke_index_;
            progress_ = 1.0f;
        } else {
            stroke_index_ = count;
            progress_ = 1.0f;
            finished_ = true;
            last_score_.reason = "太棒了！全部描红完成";
            learned_.insert(current_);
            practice_count_[current_] += 1;
            SaveRecordLocked(current_);
        }
    } else {
        /* 描红未通过：自动清除刚才这一笔的蓝墨，方便立即干净重试。 */
        ink_.pop_back();
    }
    ++revision_;
    return last_score_;
}

void Lesson::ClearInk() {
    std::lock_guard<std::mutex> lock(mutex_);
    ink_.clear();
    ink_active_ = false;
    stroke_index_ = 0;
    progress_ = mode_ == Mode::kOrder ? 0.0f : 1.0f;
    finished_ = false;
    playing_ = false;
    last_score_ = StrokeScore();
    ++revision_;
}

std::vector<std::vector<Point>> Lesson::Ink() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return ink_;
}

StrokeScore Lesson::last_score() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_score_;
}

bool Lesson::IsFavorite() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return favorites_.count(current_) > 0;
}

void Lesson::ToggleFavorite() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (favorites_.count(current_) > 0) {
        favorites_.erase(current_);
    } else {
        favorites_.insert(current_);
    }
    SaveRecordLocked(current_);
    ++revision_;
}

bool Lesson::IsLearned() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return learned_.count(current_) > 0;
}

int Lesson::PracticeCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = practice_count_.find(current_);
    return it == practice_count_.end() ? 0 : it->second;
}

std::string Lesson::StatusText() const {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::string ch = ToUtf8(current_);
    if (!ready_ && GetFetchState(current_) != FetchState::kReady) {
        return "汉字数据未加载";
    }
    if (glyph_ == nullptr) {
        const FetchState state = GetFetchState(current_);
        if (state == FetchState::kFetching) {
            return ch + " · 正在在线获取笔顺…";
        }
        if (state == FetchState::kFailed) {
            return ch + " · 在线获取失败，暂缺笔顺";
        }
    }
    std::string out = ch;
    if (info_ != nullptr && !info_->pinyin.empty()) {
        out += " " + info_->pinyin;
    }
    if (info_ != nullptr && info_->stroke_count > 0) {
        out += " · " + std::to_string(info_->stroke_count) + " 画";
    } else if (glyph_ != nullptr) {
        out += " · " + std::to_string(glyph_->strokes.size()) + " 画";
    }
    if (mode_ == Mode::kDict) {
        out += " · 字典";
    } else if (mode_ == Mode::kTrace) {
        out += " · 描红";
    } else if (mode_ == Mode::kWrite) {
        out += " · 书写";
    } else {
        out += playing_ ? " · 演示中" : " · 笔顺";
    }
    return out;
}

std::string Lesson::StrokeText() const {
    std::lock_guard<std::mutex> lock(mutex_);
    const int count = glyph_ != nullptr ? static_cast<int>(glyph_->strokes.size()) : 0;
    if (count == 0) {
        const FetchState state = GetFetchState(current_);
        if (state == FetchState::kFetching) {
            return "正在在线获取笔顺…";
        }
        if (state == FetchState::kFailed) {
            return "在线获取失败，暂缺笔顺";
        }
        return "没有笔画数据";
    }
    const int current = std::min(stroke_index_ + 1, count);
    char buf[48];
    std::snprintf(buf, sizeof(buf), "第 %d 笔，共 %d 笔", current, count);
    return buf;
}

std::string Lesson::TeachText() const {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::string ch = ToUtf8(current_);
    std::string out = "已在屏幕实时加载并播放「" + ch + "」字的笔顺动画。";
    const int strokes = glyph_ != nullptr ? static_cast<int>(glyph_->strokes.size()) : 0;
    if (info_ != nullptr) {
        out += "真实字典数据：" + DictSummary(*info_);
        const std::string words = WordsSummary(*info_);
        if (!words.empty()) {
            out += words;
        }
        if (!info_->tips.empty()) {
            out += "书写要点：" + info_->tips[0];
        }
    } else if (strokes > 0) {
        out += "实时笔顺共 " + std::to_string(strokes) + " 画。";
    }
    out +=
        "请根据上述真实数据用亲切简短的语气带孩子学写这个字，提示可以看屏幕笔顺或切到「描红」「写字"
        "」练习。";
    return out;
}

std::string Lesson::MeaningText() const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (info_ == nullptr) {
        return "这个字的字典数据还没有整理好。";
    }
    return DictSummary(*info_);
}

std::string Lesson::WordsText() const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (info_ == nullptr) {
        return "这个字暂时没有组词数据。";
    }
    return WordsSummary(*info_);
}

std::string Lesson::SentenceText() const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (info_ == nullptr) {
        return "这个字暂时没有例句。";
    }
    return SentencesSummary(*info_);
}

int Lesson::Revision() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return revision_;
}

void Lesson::LoadRecordsLocked() {
#ifdef ESP_PLATFORM
    Settings settings(kNamespace, false);
    for (const auto& hex : Split(settings.GetString("fav", ""), ',')) {
        favorites_.insert(static_cast<char32_t>(std::strtoul(hex.c_str(), nullptr, 16)));
    }
    for (const auto& hex : Split(settings.GetString("learned", ""), ',')) {
        learned_.insert(static_cast<char32_t>(std::strtoul(hex.c_str(), nullptr, 16)));
    }
    for (const auto& item : Split(settings.GetString("practice", ""), ',')) {
        const auto pos = item.find(':');
        if (pos == std::string::npos) {
            continue;
        }
        const auto code =
            static_cast<char32_t>(std::strtoul(item.substr(0, pos).c_str(), nullptr, 16));
        practice_count_[code] = std::atoi(item.substr(pos + 1).c_str());
    }
#endif
}

void Lesson::SaveRecordLocked(char32_t code) {
    (void)code;
#ifdef ESP_PLATFORM
    Settings settings(kNamespace, true);
    std::string fav;
    for (char32_t c : favorites_) {
        if (!fav.empty())
            fav.push_back(',');
        fav += HexKey(c);
    }
    settings.SetString("fav", fav);
    std::string learned;
    for (char32_t c : learned_) {
        if (!learned.empty())
            learned.push_back(',');
        learned += HexKey(c);
    }
    settings.SetString("learned", learned);
    std::string practice;
    for (const auto& item : practice_count_) {
        if (!practice.empty())
            practice.push_back(',');
        practice += HexKey(item.first) + ":" + std::to_string(item.second);
    }
    settings.SetString("practice", practice);
#endif
}

StrokeScore ScoreStroke(const std::vector<Point>& user, const std::vector<Point>& median) {
    StrokeScore result;
    if (user.size() < 2 || median.size() < 2) {
        result.reason = "这一笔太短了，再写一次吧";
        return result;
    }
    /* 覆盖率：目标中心线采样点被用户轨迹覆盖的比例 */
    int covered = 0;
    for (const auto& p : median) {
        if (PointToPolyline(static_cast<float>(p.x), static_cast<float>(p.y), user) <=
            kCoverageRadius) {
            ++covered;
        }
    }
    const float coverage = static_cast<float>(covered) / static_cast<float>(median.size());
    const float start_dist = PointToPolyline(static_cast<float>(user.front().x),
                                             static_cast<float>(user.front().y), median);
    const float end_dist = PointToPolyline(static_cast<float>(user.back().x),
                                           static_cast<float>(user.back().y), median);

    const float ux = static_cast<float>(user.back().x - user.front().x);
    const float uy = static_cast<float>(user.back().y - user.front().y);
    const float tx = static_cast<float>(median.back().x - median.front().x);
    const float ty = static_cast<float>(median.back().y - median.front().y);
    const float ulen = std::sqrt(ux * ux + uy * uy);
    const float tlen = std::sqrt(tx * tx + ty * ty);
    float dir_cos = 0.0f;
    if (ulen > 1e-3f && tlen > 1e-3f) {
        dir_cos = (ux * tx + uy * ty) / (ulen * tlen);
    }
    const float start_score = std::clamp(1.0f - start_dist / kStartRadius, 0.0f, 1.0f);
    const float end_score = std::clamp(1.0f - end_dist / kEndRadius, 0.0f, 1.0f);
    const float dir_score = std::clamp((dir_cos + 0.35f) / 1.35f, 0.0f, 1.0f);

    result.score = static_cast<int>(
        std::round(55.0f * coverage + 20.0f * start_score + 15.0f * end_score + 10.0f * dir_score));
    /* 短笔画（如点「丶」或短横）手指易产生方向角抖动，适当放宽方向判断。 */
    const bool short_stroke = tlen < 190.0f;
    result.pass = coverage >= (short_stroke ? 0.40f : kMinCoverage) && start_score > 0.08f &&
                  (short_stroke || dir_cos > -0.25f);

    if (!result.pass) {
        if (start_dist > kStartRadius) {
            result.reason = "从红点附近起笔试试";
        } else if (!short_stroke && dir_cos <= -0.25f) {
            result.reason = "方向写反啦，顺着笔画再写";
        } else if (coverage < kMinCoverage) {
            result.reason = "再写完整一点哦";
        } else {
            result.reason = "差一点点，再描一次";
        }
    } else {
        result.reason = "这一笔写得不错";
    }
    return result;
}

}  // namespace hanzi
