#include "music_app.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>

#include <esp_log.h>
#include <cJSON.h>
#ifdef ESP_PLATFORM
#include <esp_heap_caps.h>
#endif

#include "mp3_decoder.h"

namespace music {
namespace {

constexpr const char* kTag = "MusicApp";
constexpr int kReadChunkBytes = 4 * 1024;
constexpr size_t kRingBytes = 256 * 1024;
constexpr size_t kPrebufferBytes = 32 * 1024;
constexpr int kMaxFramesPerResolve = 8;
constexpr size_t kMaxPendingBytes = 64 * 1024;

long long SteadyNowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::string UrlEncode(const std::string& text) {
    static const char* kHex = "0123456789ABCDEF";
    std::string out;
    out.reserve(text.size() * 3);
    for (unsigned char ch : text) {
        const bool unreserved = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                                (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.' ||
                                ch == '~';
        if (unreserved) {
            out += static_cast<char>(ch);
        } else {
            out += '%';
            out += kHex[(ch >> 4) & 0x0F];
            out += kHex[ch & 0x0F];
        }
    }
    return out;
}

std::string JsonString(const cJSON* root, const char* key) {
    const cJSON* item = cJSON_GetObjectItem(root, key);
    if (cJSON_IsString(item) && item->valuestring != nullptr) {
        return item->valuestring;
    }
    return std::string();
}

int JsonInt(const cJSON* root, const char* key, int fallback = 0) {
    const cJSON* item = cJSON_GetObjectItem(root, key);
    if (cJSON_IsNumber(item)) {
        return item->valueint;
    }
    return fallback;
}

bool JsonBool(const cJSON* root, const char* key) {
    const cJSON* item = cJSON_GetObjectItem(root, key);
    return cJSON_IsTrue(item);
}

std::string Lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return text;
}

bool Contains(const std::string& text, const std::string& needle) {
    return !needle.empty() && text.find(needle) != std::string::npos;
}

/* 「周杰伦 青花瓷」/「青花瓷 - 周杰伦」-> title + artist */
void SplitQuery(const std::string& query, std::string& title, std::string& artist) {
    title = query;
    artist.clear();
    const size_t dash = query.find(" - ");
    if (dash != std::string::npos && dash > 0 && dash + 3 < query.size()) {
        title = query.substr(0, dash);
        artist = query.substr(dash + 3);
        return;
    }
    const size_t space = query.find_first_of(" \t");
    if (space != std::string::npos && space > 0 && space + 1 < query.size()) {
        artist = query.substr(0, space);
        title = query.substr(space + 1);
    }
}

int MatchScore(const Track& track, const std::string& title, const std::string& artist) {
    const std::string t = Lower(track.title);
    const std::string a = Lower(track.artist);
    const std::string want_t = Lower(title);
    const std::string want_a = Lower(artist);
    int score = 0;
    if (t == want_t) {
        score += 80;
    } else if (Contains(t, want_t)) {
        score += 50;
    } else if (Contains(want_t, t)) {
        score += 20;
    }
    if (!want_a.empty()) {
        if (a == want_a) {
            score += 70;
        } else if (Contains(a, want_a)) {
            score += 45;
        } else if (Contains(want_a, a)) {
            score += 25;
        }
    }
    if (t.find("live") != std::string::npos || t.find("伴奏") != std::string::npos) {
        score -= 8;
    }
    return score;
}

std::string ErrorText(ErrorCode code, const std::string& detail) {
    switch (code) {
        case ErrorCode::kNoNetwork:
            return "网络不可用，请检查连接后再试。";
        case ErrorCode::kServer:
            return "音乐服务暂时不可用：" + detail;
        case ErrorCode::kNotFound:
            return "没有找到这首歌，换个歌名试试。";
        case ErrorCode::kSourceInvalid:
            return "这个音源的播放地址已失效，正在尝试下一首。";
        case ErrorCode::kDecode:
            return "音频数据无法解码，可能是音源返回了错误内容。";
        case ErrorCode::kBackend:
            return "音频输出后端未就绪，请稍后再试。";
        case ErrorCode::kNone:
            break;
    }
    return detail;
}

const char* StatusName(Status status) {
    switch (status) {
        case Status::kIdle:
            return "idle";
        case Status::kSearching:
            return "searching";
        case Status::kBuffering:
            return "buffering";
        case Status::kPlaying:
            return "playing";
        case Status::kPaused:
            return "paused";
        case Status::kError:
            return "error";
    }
    return "unknown";
}

}  // namespace

MusicApp& MusicApp::Get() {
    static MusicApp instance;
    return instance;
}

MusicApp::~MusicApp() {
    Shutdown();
    if (pipe_buf_ != nullptr) {
#ifdef ESP_PLATFORM
        heap_caps_free(pipe_buf_);
#else
        delete[] pipe_buf_;
#endif
        pipe_buf_ = nullptr;
    }
#ifdef ESP_PLATFORM
    if (player_task_stack_ != nullptr) {
        heap_caps_free(player_task_stack_);
        player_task_stack_ = nullptr;
    }
    if (player_task_buffer_ != nullptr) {
        heap_caps_free(player_task_buffer_);
        player_task_buffer_ = nullptr;
    }
#endif
}

void MusicApp::EnsureReady() { Initialize(); }

void MusicApp::Initialize() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (initialized_) {
            return;
        }
        initialized_ = true;
        shutting_down_ = false;
        if (pipe_buf_ == nullptr) {
#ifdef ESP_PLATFORM
            pipe_buf_ = static_cast<uint8_t*>(
                heap_caps_malloc(kRingBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            if (pipe_buf_ == nullptr) {
                pipe_buf_ = static_cast<uint8_t*>(heap_caps_malloc(kRingBytes, MALLOC_CAP_8BIT));
            }
#else
            pipe_buf_ = new uint8_t[kRingBytes];
#endif
        }
    }
    /* 平台后端在锁外注入：实现里会回调 SetBackend/SetApiBase（同样要拿锁）。 */
    InstallPlatformBackend(*this);

#ifdef ESP_PLATFORM
    /* 任务栈与优先级策略：
     * - music_prep（prio 1，16KB PSRAM）：HTTP 搜索/解析；
     * - music_dl  （prio 1，12KB PSRAM）：后台拉流填 64KB PSRAM 环形缓冲；
     * - music_play（prio 2，24KB 优先内部 SRAM，不足再回退 32KB PSRAM）：
     *   minimp3 的 mp3dec_decode_frame 在栈上分配 ~15.6KB mp3dec_scratch_t，放内部 SRAM
     *   避免在 32KB L1 缓存上与 WakeNet/AEC/LVGL 抖动，解码速度提升 5~10 倍；
     *   优先级设为 2（低于 audio_afe=3、opus_codec=4、audio_output=4），确保唤醒词打断
     *   与小智 TTS 始终优先响应！ */
    auto create_psram_task = [](TaskFunction_t fn, const char* name, uint32_t stack_bytes,
                                uint32_t fallback_bytes, UBaseType_t prio, void* arg,
                                TaskHandle_t* handle) -> bool {
        if (xTaskCreateWithCaps(fn, name, stack_bytes, arg, prio, handle,
                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS) {
            return true;
        }
        return xTaskCreate(fn, name, fallback_bytes, arg, prio, handle) == pdPASS;
    };
    auto create_player_task = [this](TaskFunction_t fn, const char* name, UBaseType_t prio,
                                     void* arg, TaskHandle_t* handle) -> bool {
        /* 音乐播放线程不执行 Flash/NVS 写操作，32KB 栈放到 Octal PSRAM 并固定在 Core 1，
         * 永久释放 24KB 内部 SRAM，避免播放 HTTPS 音乐期间内部 SRAM 见底导致无法唤醒小智。 */
        constexpr size_t kPlayerStackBytes = 32 * 1024;
        if (player_task_stack_ == nullptr) {
            player_task_stack_ = static_cast<StackType_t*>(
                heap_caps_malloc(kPlayerStackBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        }
        if (player_task_buffer_ == nullptr) {
            player_task_buffer_ = static_cast<StaticTask_t*>(
                heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        }
        if (player_task_stack_ != nullptr && player_task_buffer_ != nullptr) {
            TaskHandle_t created = xTaskCreateStaticPinnedToCore(
                fn, name, kPlayerStackBytes, arg, prio, player_task_stack_, player_task_buffer_, 1);
            if (created != nullptr) {
                *handle = created;
                ESP_LOGI(kTag, "music_play 已创建（32KB PSRAM 栈，Core 1，prio=%u）",
                         static_cast<unsigned>(prio));
                return true;
            }
        }
        if (xTaskCreatePinnedToCore(fn, name, 24 * 1024, arg, prio, handle, 1) == pdPASS) {
            ESP_LOGW(kTag, "music_play PSRAM 栈不可用，回退 24KB 内部 SRAM 栈");
            return true;
        }
        return false;
    };

    auto prepare_entry = [](void* arg) {
        auto* self = static_cast<MusicApp*>(arg);
        self->PrepareLoop();
        {
            std::lock_guard<std::mutex> lock(self->mutex_);
            self->prepare_task_ = nullptr;
            if (self->active_tasks_ > 0) {
                --self->active_tasks_;
            }
        }
        self->tasks_exit_cv_.notify_all();
        vTaskDelete(nullptr);
    };
    auto download_entry = [](void* arg) {
        auto* self = static_cast<MusicApp*>(arg);
        self->DownloadLoop();
        {
            std::lock_guard<std::mutex> lock(self->mutex_);
            self->download_task_ = nullptr;
            if (self->active_tasks_ > 0) {
                --self->active_tasks_;
            }
        }
        self->tasks_exit_cv_.notify_all();
        vTaskDelete(nullptr);
    };
    auto player_entry = [](void* arg) {
        auto* self = static_cast<MusicApp*>(arg);
        self->PlayerLoop();
        {
            std::lock_guard<std::mutex> lock(self->mutex_);
            self->player_task_ = nullptr;
            if (self->active_tasks_ > 0) {
                --self->active_tasks_;
            }
        }
        self->tasks_exit_cv_.notify_all();
        vTaskDelete(nullptr);
    };

    bool need_prepare = false;
    bool need_download = false;
    bool need_player = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        need_prepare = (prepare_task_ == nullptr);
        need_download = (download_task_ == nullptr);
        need_player = (player_task_ == nullptr);
    }
    if (need_prepare) {
        TaskHandle_t handle = nullptr;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            ++active_tasks_;
        }
        if (create_psram_task(prepare_entry, "music_prep", 16 * 1024, 12 * 1024, 1, this,
                              &handle)) {
            std::lock_guard<std::mutex> lock(mutex_);
            prepare_task_ = handle;
        } else {
            std::lock_guard<std::mutex> lock(mutex_);
            --active_tasks_;
            ESP_LOGE(kTag, "创建 music_prep 任务失败");
        }
    }
    if (need_download) {
        TaskHandle_t handle = nullptr;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            ++active_tasks_;
        }
        if (create_psram_task(download_entry, "music_dl", 12 * 1024, 10 * 1024, 6, this, &handle)) {
            std::lock_guard<std::mutex> lock(mutex_);
            download_task_ = handle;
        } else {
            std::lock_guard<std::mutex> lock(mutex_);
            --active_tasks_;
            ESP_LOGE(kTag, "创建 music_dl 任务失败");
        }
    }
    if (need_player) {
        TaskHandle_t handle = nullptr;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            ++active_tasks_;
        }
        if (create_player_task(player_entry, "music_play", 11, this, &handle)) {
            std::lock_guard<std::mutex> lock(mutex_);
            player_task_ = handle;
        } else {
            std::lock_guard<std::mutex> lock(mutex_);
            --active_tasks_;
            ESP_LOGE(kTag, "创建 music_play 任务失败");
        }
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (prepare_task_ == nullptr || download_task_ == nullptr || player_task_ == nullptr ||
        pipe_buf_ == nullptr) {
        SetErrorLocked(ErrorCode::kBackend, "音乐后台任务初始化失败（内存不足）");
    }
#else
    std::lock_guard<std::mutex> lock(mutex_);
    if (!prepare_thread_.joinable()) {
        prepare_thread_ = std::thread(&MusicApp::PrepareLoop, this);
    }
    if (!download_thread_.joinable()) {
        download_thread_ = std::thread(&MusicApp::DownloadLoop, this);
    }
    if (!player_thread_.joinable()) {
        player_thread_ = std::thread(&MusicApp::PlayerLoop, this);
    }
#endif
    ESP_LOGI(kTag, "音乐模块就绪（模式: %s）",
             api_base_.empty() ? "云端 MCP 直链播放" : api_base_.c_str());
}

void MusicApp::Shutdown() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shutting_down_) {
            return;
        }
        shutting_down_ = true;
        ++gen_;
        paused_ = false;
        ducked_ = false;
    }
    {
        std::lock_guard<std::mutex> plock(pipe_mtx_);
        pipe_shutdown_ = true;
        pipe_aborted_ = true;
    }
    pipe_cv_.notify_all();
    prepare_cv_.notify_all();
    player_cv_.notify_all();
    state_cv_.notify_all();
#ifdef ESP_PLATFORM
    std::unique_lock<std::mutex> lock(mutex_);
    tasks_exit_cv_.wait_for(lock, std::chrono::seconds(5), [this]() { return active_tasks_ == 0; });
#else
    if (prepare_thread_.joinable() && prepare_thread_.get_id() != std::this_thread::get_id()) {
        prepare_thread_.join();
    }
    if (download_thread_.joinable() && download_thread_.get_id() != std::this_thread::get_id()) {
        download_thread_.join();
    }
    if (player_thread_.joinable() && player_thread_.get_id() != std::this_thread::get_id()) {
        player_thread_.join();
    }
#endif
}

void MusicApp::SetSettleCallback(SettleCallback callback) {
    std::lock_guard<std::mutex> lock(mutex_);
    settle_callback_ = std::move(callback);
}

void MusicApp::RequestSettleNotice(bool search_only) {
    std::lock_guard<std::mutex> lock(mutex_);
    settle_pending_ = true;
    settle_search_only_ = search_only;
}

std::string MusicApp::FormatListLocked(int limit) const {
    if (tracks_.empty()) {
        return "曲目列表为空";
    }
    std::string text = "共 " + std::to_string(tracks_.size()) + " 首：";
    const int count = limit > 0 && static_cast<int>(tracks_.size()) > limit
                          ? limit
                          : static_cast<int>(tracks_.size());
    for (int i = 0; i < count; ++i) {
        const auto& track = tracks_[static_cast<size_t>(i)];
        text += "\n" + std::to_string(i + 1) + ". " + track.title;
        if (!track.artist.empty()) {
            text += " - " + track.artist;
        }
    }
    return text;
}

void MusicApp::EmitSettleNotice(const std::string& text, bool only_if_search_only) {
    SettleCallback cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!settle_pending_) {
            return;
        }
        if (only_if_search_only && !settle_search_only_) {
            return;
        }
        settle_pending_ = false;
        settle_search_only_ = false;
        cb = settle_callback_;
    }
    if (cb && !text.empty()) {
        cb(text);
    }
}

void MusicApp::SetBackend(const Backend& backend) {
    std::lock_guard<std::mutex> lock(mutex_);
    backend_.get_json = backend.get_json;
    backend_.open_stream = backend.open_stream;
    backend_.set_volume = backend.set_volume;
    backend_.get_volume = backend.get_volume;
    backend_.is_voice_busy = backend.is_voice_busy;
    backend_.on_play_requested = backend.on_play_requested;
    if (backend.sink != nullptr) {
        backend_.sink = backend.sink;
    }
}

void MusicApp::SetAudioSink(AudioSink* sink) {
    std::lock_guard<std::mutex> lock(mutex_);
    backend_.sink = sink;
}

void MusicApp::SetApiBase(const std::string& base) {
    std::lock_guard<std::mutex> lock(mutex_);
    api_base_ = base;
    while (!api_base_.empty() && api_base_.back() == '/') {
        api_base_.pop_back();
    }
}

std::string MusicApp::ApiBase() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return api_base_;
}

void MusicApp::SetVolume(int volume) {
    volume = std::max(0, std::min(100, volume));
    std::function<void(int)> setter;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        volume_ = volume;
        setter = backend_.set_volume;
        ++revision_;
    }
    if (setter) {
        setter(volume);
    }
    ESP_LOGI(kTag, "音乐音量设为 %d", volume);
}

void MusicApp::DuckForAlert(int duration_ms) {
    if (duration_ms <= 0) {
        return;
    }
    const long long now = SteadyNowMs();
    std::lock_guard<std::mutex> lock(mutex_);
    if (!ducked_ && status_ != Status::kPlaying && status_ != Status::kBuffering) {
        return;
    }
    ducked_ = true;
    duck_until_ms_ = std::max(duck_until_ms_, now + duration_ms);
    if (status_ == Status::kPlaying || status_ == Status::kBuffering) {
        paused_ = true;
        SetStatusLocked(Status::kPaused);
    }
    {
        std::lock_guard<std::mutex> plock(pipe_mtx_);
        pipe_paused_ = true;
    }
    pipe_cv_.notify_all();
    state_cv_.notify_all();
}

void MusicApp::EndDuck() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (ducked_) {
        ducked_ = false;
        duck_until_ms_ = 0;
        if (!voice_suspended_ && status_ == Status::kPaused) {
            paused_ = false;
            SetStatusLocked(Status::kPlaying);
            {
                std::lock_guard<std::mutex> plock(pipe_mtx_);
                pipe_paused_ = false;
            }
            pipe_cv_.notify_all();
        }
        state_cv_.notify_all();
    }
}

void MusicApp::SaveResumeAndCloseStreamLocked(bool for_voice) {
    const std::string url =
        !active_url_.empty()
            ? active_url_
            : ((current_index_ >= 0 && static_cast<size_t>(current_index_) < tracks_.size())
                   ? tracks_[static_cast<size_t>(current_index_)].url
                   : std::string());
    voice_resume_index_ = active_index_ >= 0 ? active_index_ : current_index_;
    voice_resume_url_ = url;
    voice_resume_direct_url_ = active_direct_url_;
    voice_resume_offset_ = stream_byte_offset_;
    voice_resume_position_ms_ = position_ms_;
    voice_resume_duration_ms_ = duration_ms_;
    voice_resume_pending_ = for_voice && !voice_resume_url_.empty();
    voice_suspended_ = for_voice;
    ducked_ = false;
    duck_until_ms_ = 0;
    paused_ = true;
    // 立刻关闭当前音乐 HTTP/TLS 连接，释放 LWIP socket、ssl_receive 线程与 Wi-Fi RX 缓冲，
    // 避免暂停或语音挂起中的 TCP 流占满 Wi-Fi 缓冲、拖慢学写字/界面或造成小智语音卡顿。
    ++gen_;
    has_request_ = false;
    stop_requested_ = true;
    request_.url.clear();
    SetStatusLocked(Status::kPaused);
    {
        std::lock_guard<std::mutex> plock(pipe_mtx_);
        pipe_aborted_ = true;
        pipe_paused_ = false;
        pipe_skip_bytes_ = 0;
    }
    pipe_cv_.notify_all();
    player_cv_.notify_all();
    state_cv_.notify_all();
}

void MusicApp::SuspendForVoice() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (status_ == Status::kPlaying || status_ == Status::kBuffering ||
        (status_ == Status::kPaused && ducked_)) {
        SaveResumeAndCloseStreamLocked(true);
        ESP_LOGI(kTag,
                 "语音交互开始：已释放音乐连接并记录断点（offset=%llu, pos=%dms，结束后自动续播）",
                 static_cast<unsigned long long>(voice_resume_offset_), voice_resume_position_ms_);
    }
}

void MusicApp::ResumeAfterVoice() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!voice_resume_pending_) {
        voice_suspended_ = false;
        return;
    }
    voice_resume_pending_ = false;
    voice_suspended_ = false;
    ducked_ = false;
    duck_until_ms_ = 0;
    if (status_ == Status::kPaused && !voice_resume_url_.empty()) {
        const int idx = voice_resume_index_ >= 0 ? voice_resume_index_ : current_index_;
        const std::string url = voice_resume_url_;
        const bool direct = voice_resume_direct_url_;
        const uint64_t offset = voice_resume_offset_;
        const int pos_ms = voice_resume_position_ms_;
        const int dur_ms = voice_resume_duration_ms_;
        current_index_ = idx;
        position_ms_ = pos_ms;
        if (dur_ms > 0) {
            duration_ms_ = dur_ms;
        }
        ESP_LOGI(kTag, "语音交互结束：按断点自动恢复音乐（offset=%llu, pos=%dms）",
                 static_cast<unsigned long long>(offset), pos_ms);
        SubmitPlayLocked(idx, url, direct, offset, pos_ms, dur_ms);
    }
}

bool MusicApp::HasVoiceResumePending() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return voice_resume_pending_;
}

int MusicApp::Volume() const {
    std::function<int()> getter;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (volume_ >= 0) {
            return volume_;
        }
        getter = backend_.get_volume;
    }
    return getter ? std::max(0, std::min(100, getter())) : 100;
}

/* ---------------- 状态读取 ---------------- */

std::vector<Track> MusicApp::tracks() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return tracks_;
}

std::string MusicApp::last_query() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_query_;
}

std::string MusicApp::last_artist() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_artist_;
}

bool MusicApp::NeedConfirm() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return need_confirm_;
}

std::vector<Track> MusicApp::candidates() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return candidates_;
}

bool MusicApp::ConfirmCandidate(int index) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!need_confirm_ || index < 0 || static_cast<size_t>(index) >= candidates_.size()) {
            return false;
        }
        tracks_ = candidates_;
        current_index_ = -1;
        need_confirm_ = false;
        candidates_.clear();
        failed_indices_.clear();
        ++revision_;
    }
    return PlayIndex(index);
}

void MusicApp::CancelConfirm() {
    std::lock_guard<std::mutex> lock(mutex_);
    need_confirm_ = false;
    candidates_.clear();
    ++revision_;
}

ErrorCode MusicApp::error_code() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return error_code_;
}

Status MusicApp::status() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return status_;
}

std::string MusicApp::error() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return error_;
}

Track MusicApp::current() const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (current_index_ < 0 || static_cast<size_t>(current_index_) >= tracks_.size()) {
        return Track();
    }
    return tracks_[static_cast<size_t>(current_index_)];
}

int MusicApp::current_index() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return current_index_;
}

int MusicApp::position_ms() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return position_ms_;
}

int MusicApp::duration_ms() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return duration_ms_;
}

int MusicApp::Revision() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return revision_;
}

std::string MusicApp::status_text() const {
    std::lock_guard<std::mutex> lock(mutex_);
    const Track* track = nullptr;
    if (current_index_ >= 0 && static_cast<size_t>(current_index_) < tracks_.size()) {
        track = &tracks_[static_cast<size_t>(current_index_)];
    }
    if (need_confirm_) {
        return "找到 " + std::to_string(candidates_.size()) +
               " 首同名的歌，请说第几首，或点一首确认。";
    }
    switch (status_) {
        case Status::kIdle:
            return "还没有在播放";
        case Status::kSearching:
            return "正在搜索…";
        case Status::kBuffering:
            return track != nullptr ? ("正在缓冲：" + track->title) : "正在缓冲…";
        case Status::kPlaying:
            return track != nullptr ? ("正在播放：" + track->title) : "正在播放";
        case Status::kPaused:
            return track != nullptr ? ("已暂停：" + track->title) : "已暂停";
        case Status::kError:
            return error_.empty() ? "播放出错" : error_;
    }
    return StatusName(status_);
}

std::string MusicApp::FormatTime(int ms) {
    if (ms < 0) {
        ms = 0;
    }
    const int total_s = ms / 1000;
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "%02d:%02d", total_s / 60, total_s % 60);
    return buffer;
}

/* ---------------- 命令 ---------------- */

void MusicApp::SearchAsync(const std::string& query, const std::string& artist) {
    EnsureReady();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (query.empty()) {
            return;
        }
        ++search_gen_;
        ++resolve_gen_;
        pending_search_gen_ = search_gen_;
        pending_query_ = query;
        pending_artist_ = artist;
        pending_search_ = true;
        pending_autoplay_ = false;
        last_query_ = query;
        last_artist_ = artist;
        need_confirm_ = false;
        candidates_.clear();
        failed_indices_.clear();
        error_code_ = ErrorCode::kNone;
        error_.clear();
        CancelPlaybackLocked();
        SetStatusLocked(Status::kSearching);
    }
    prepare_cv_.notify_all();
}

void MusicApp::SearchAndPlayAsync(const std::string& query, const std::string& artist) {
    EnsureReady();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (query.empty()) {
            return;
        }
        ++search_gen_;
        ++resolve_gen_;
        pending_search_gen_ = search_gen_;
        pending_query_ = query;
        pending_artist_ = artist;
        pending_search_ = true;
        pending_autoplay_ = true;
        last_query_ = query;
        last_artist_ = artist;
        need_confirm_ = false;
        candidates_.clear();
        failed_indices_.clear();
        error_code_ = ErrorCode::kNone;
        error_.clear();
        CancelPlaybackLocked();
        SetStatusLocked(Status::kSearching);
    }
    prepare_cv_.notify_all();
}

bool MusicApp::PlayUrl(const std::string& raw_url, const std::string& title,
                       const std::string& artist, int duration_s) {
    EnsureReady();
    std::string url = raw_url;
    while (!url.empty() && (url.front() == ' ' || url.front() == '\t' || url.front() == '\r' ||
                            url.front() == '\n')) {
        url.erase(url.begin());
    }
    while (!url.empty() &&
           (url.back() == ' ' || url.back() == '\t' || url.back() == '\r' || url.back() == '\n')) {
        url.pop_back();
    }
    const bool valid_scheme =
        url.compare(0, 7, "http://") == 0 || url.compare(0, 8, "https://") == 0;
    if (!valid_scheme) {
        return false;
    }

    constexpr size_t kMaxPlaylistTracks = 20;
    std::lock_guard<std::mutex> lock(mutex_);
    CancelPlaybackLocked();
    ++search_gen_;
    ++resolve_gen_;
    pending_search_ = false;
    pending_resolve_ = false;
    need_confirm_ = false;
    candidates_.clear();
    failed_indices_.clear();

    const std::string display_title = title.empty() ? "在线音乐" : title;
    const int safe_dur = duration_s > 0 ? duration_s : 0;

    int target_index = -1;
    for (size_t i = 0; i < tracks_.size(); ++i) {
        if (tracks_[i].url == url ||
            (!title.empty() && tracks_[i].title == display_title && tracks_[i].artist == artist)) {
            tracks_[i].url = url;
            tracks_[i].id = url;
            tracks_[i].source = "mcp";
            tracks_[i].title = display_title;
            if (!artist.empty()) {
                tracks_[i].artist = artist;
            }
            if (safe_dur > 0) {
                tracks_[i].duration_s = safe_dur;
            }
            target_index = static_cast<int>(i);
            break;
        }
    }
    if (target_index < 0) {
        if (tracks_.size() >= kMaxPlaylistTracks) {
            tracks_.erase(tracks_.begin());
        }
        Track track;
        track.id = url;
        track.source = "mcp";
        track.title = display_title;
        track.artist = artist;
        track.url = url;
        track.duration_s = safe_dur;
        tracks_.push_back(std::move(track));
        target_index = static_cast<int>(tracks_.size()) - 1;
    }

    current_index_ = target_index;
    duration_ms_ = tracks_[static_cast<size_t>(target_index)].duration_s * 1000;
    position_ms_ = 0;
    error_code_ = ErrorCode::kNone;
    error_.clear();
    ESP_LOGI(kTag, "直链播放: %s - %s", display_title.c_str(), artist.c_str());
    SubmitPlayLocked(target_index, url, true);
    return true;
}

bool MusicApp::PlayIndex(int index) {
    EnsureReady();
    std::lock_guard<std::mutex> lock(mutex_);
    if (index < 0 || static_cast<size_t>(index) >= tracks_.size()) {
        return false;
    }
    // 切歌先取消旧播放：递增 gen_ 并置 stop_requested_，
    // 否则新直链解析完成前旧音频仍会继续写 I2S。
    CancelPlaybackLocked();
    need_confirm_ = false;
    candidates_.clear();
    position_ms_ = 0;
    error_code_ = ErrorCode::kNone;
    error_.clear();

    const Track& track = tracks_[static_cast<size_t>(index)];
    if (!track.url.empty()) {
        /* 曲目已带云端 MCP 下发的直链，直接进入播放，无需局域网解析接口 */
        current_index_ = index;
        duration_ms_ = track.duration_s * 1000;
        SubmitPlayLocked(index, track.url, true);
        return true;
    }

    pending_index_ = index;
    pending_resolve_ = true;
    pending_resolve_gen_ = ++resolve_gen_;
    SetStatusLocked(Status::kBuffering);
    prepare_cv_.notify_all();
    return true;
}

void MusicApp::Next() {
    int index = -1;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        index = current_index_ + 1;
        if (index < 0 || static_cast<size_t>(index) >= tracks_.size()) {
            return;
        }
    }
    PlayIndex(index);
}

void MusicApp::Previous() {
    int index = -1;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        index = current_index_ - 1;
        if (index < 0 || static_cast<size_t>(index) >= tracks_.size()) {
            return;
        }
    }
    PlayIndex(index);
}

void MusicApp::Pause() {
    std::lock_guard<std::mutex> lock(mutex_);
    // 即便当前正处于语音挂起或提醒避让导致的 kPaused，用户显式要求暂停也必须清掉自动恢复标记。
    if (status_ == Status::kPaused && (ducked_ || voice_suspended_ || voice_resume_pending_)) {
        if (stream_active_) {
            SaveResumeAndCloseStreamLocked(false);
        } else {
            ducked_ = false;
            voice_suspended_ = false;
            voice_resume_pending_ = false;
            duck_until_ms_ = 0;
            paused_ = true;
            state_cv_.notify_all();
        }
        return;
    }
    if (status_ != Status::kPlaying && status_ != Status::kBuffering) {
        return;
    }
    SaveResumeAndCloseStreamLocked(false);
    ESP_LOGI(kTag, "音乐已暂停并释放连接（offset=%llu, pos=%dms，点播放将从断点续播）",
             static_cast<unsigned long long>(voice_resume_offset_), voice_resume_position_ms_);
}

void MusicApp::Resume() {
    std::function<void()> on_play_requested;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (status_ != Status::kPaused) {
            return;
        }
        paused_ = false;
        ducked_ = false;
        voice_suspended_ = false;
        voice_resume_pending_ = false;
        duck_until_ms_ = 0;
        on_play_requested = backend_.on_play_requested;
        if (!stream_active_ && !voice_resume_url_.empty()) {
            const int idx = voice_resume_index_ >= 0 ? voice_resume_index_ : current_index_;
            const std::string url = voice_resume_url_;
            const bool direct = voice_resume_direct_url_;
            const uint64_t offset = voice_resume_offset_;
            const int pos_ms = voice_resume_position_ms_;
            const int dur_ms = voice_resume_duration_ms_;
            current_index_ = idx;
            position_ms_ = pos_ms;
            if (dur_ms > 0) {
                duration_ms_ = dur_ms;
            }
            SubmitPlayLocked(idx, url, direct, offset, pos_ms, dur_ms);
        } else {
            SetStatusLocked(Status::kPlaying);
            {
                std::lock_guard<std::mutex> plock(pipe_mtx_);
                pipe_paused_ = false;
            }
            pipe_cv_.notify_all();
            state_cv_.notify_all();
        }
    }
    if (on_play_requested) {
        on_play_requested();
    }
}

void MusicApp::Toggle() {
    EnsureReady();
    int index = -1;
    bool replay_search = false;
    std::string query;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (status_ == Status::kPlaying || status_ == Status::kBuffering) {
            SaveResumeAndCloseStreamLocked(false);
            ESP_LOGI(kTag, "音乐已暂停并释放连接（offset=%llu, pos=%dms）",
                     static_cast<unsigned long long>(voice_resume_offset_),
                     voice_resume_position_ms_);
            return;
        }
        if (status_ == Status::kPaused) {
            paused_ = false;
            ducked_ = false;
            voice_suspended_ = false;
            voice_resume_pending_ = false;
            duck_until_ms_ = 0;
            if (!stream_active_ && !voice_resume_url_.empty()) {
                const int idx = voice_resume_index_ >= 0 ? voice_resume_index_ : current_index_;
                const std::string url = voice_resume_url_;
                const bool direct = voice_resume_direct_url_;
                const uint64_t offset = voice_resume_offset_;
                const int pos_ms = voice_resume_position_ms_;
                const int dur_ms = voice_resume_duration_ms_;
                current_index_ = idx;
                position_ms_ = pos_ms;
                if (dur_ms > 0) {
                    duration_ms_ = dur_ms;
                }
                SubmitPlayLocked(idx, url, direct, offset, pos_ms, dur_ms);
                return;
            }
            SetStatusLocked(Status::kPlaying);
            {
                std::lock_guard<std::mutex> plock(pipe_mtx_);
                pipe_paused_ = false;
            }
            pipe_cv_.notify_all();
            state_cv_.notify_all();
            return;
        }
        /* 空闲/出错时按播放键：有曲目就播（当前或第一首），否则重搜上一次关键词 */
        if (!tracks_.empty()) {
            index = current_index_ >= 0 ? current_index_ : 0;
        } else if (!last_query_.empty()) {
            query = last_query_;
            replay_search = true;
        }
    }
    if (index >= 0) {
        PlayIndex(index);
    } else if (replay_search) {
        SearchAndPlayAsync(query);
    }
}

void MusicApp::Stop() {
    std::lock_guard<std::mutex> lock(mutex_);
    CancelPlaybackLocked();
}

/* ---------------- 内部状态 ---------------- */

void MusicApp::SetStatusLocked(Status status) {
    status_ = status;
    ++revision_;
    state_cv_.notify_all();
}

void MusicApp::SetErrorLocked(ErrorCode code, const std::string& message) {
    error_code_ = code;
    error_ = ErrorText(code, message);
    status_ = Status::kError;
    position_ms_ = 0;
    paused_ = false;
    ++revision_;
    state_cv_.notify_all();
    ESP_LOGW(kTag, "音乐错误: %s", message.c_str());
}

void MusicApp::SubmitPlayLocked(int index, const std::string& url, bool direct_url,
                                uint64_t start_offset, int start_position_ms,
                                int saved_duration_ms) {
    ++gen_;
    request_.url = url;
    request_.gen = gen_;
    request_.index = index;
    request_.direct_url = direct_url;
    request_.start_offset = start_offset;
    request_.start_position_ms = start_position_ms;
    request_.saved_duration_ms = saved_duration_ms;
    active_index_ = index;
    active_url_ = url;
    active_direct_url_ = direct_url;
    stream_byte_offset_ = start_offset;
    has_request_ = true;
    stop_requested_ = false;
    paused_ = false;
    ducked_ = false;
    voice_suspended_ = false;
    voice_resume_pending_ = false;
    duck_until_ms_ = 0;
    {
        std::lock_guard<std::mutex> plock(pipe_mtx_);
        pipe_paused_ = false;
    }
    pipe_cv_.notify_all();
    SetStatusLocked(Status::kBuffering);
    player_cv_.notify_all();
}

void MusicApp::CancelPlaybackLocked() {
    ++gen_;
    has_request_ = false;
    stop_requested_ = true;
    paused_ = false;
    // 显式取消/切歌时结束避让与语音挂起，避免旧会话在新曲目上误恢复。
    ducked_ = false;
    voice_suspended_ = false;
    voice_resume_pending_ = false;
    voice_resume_url_.clear();
    voice_resume_offset_ = 0;
    voice_resume_position_ms_ = 0;
    voice_resume_duration_ms_ = 0;
    active_url_.clear();
    active_index_ = -1;
    stream_byte_offset_ = 0;
    duck_until_ms_ = 0;
    request_.url.clear();
    position_ms_ = 0;
    SetStatusLocked(Status::kIdle);
    player_cv_.notify_all();
    {
        std::lock_guard<std::mutex> plock(pipe_mtx_);
        pipe_aborted_ = true;
        pipe_paused_ = false;
        pipe_skip_bytes_ = 0;
    }
    pipe_cv_.notify_all();
}

int MusicApp::NextUntriedIndexLocked(int from_index) const {
    if (tracks_.empty()) {
        return -1;
    }
    const int count = static_cast<int>(tracks_.size());
    for (int offset = 1; offset <= count; ++offset) {
        const int index = (from_index + offset) % count;
        if (std::find(failed_indices_.begin(), failed_indices_.end(), index) ==
            failed_indices_.end()) {
            return index;
        }
    }
    return -1;
}

/* ---------------- prepare 线程：搜索 + 解析直链 ---------------- */

void MusicApp::PrepareLoop() {
    for (;;) {
        std::string query;
        std::string artist;
        int index = -1;
        bool autoplay = false;
        uint64_t search_gen = 0;
        uint64_t resolve_gen = 0;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            prepare_cv_.wait(
                lock, [this] { return shutting_down_ || pending_search_ || pending_resolve_; });
            if (shutting_down_) {
                return;
            }
            if (pending_search_) {
                query = pending_query_;
                artist = pending_artist_;
                autoplay = pending_autoplay_;
                search_gen = pending_search_gen_;
                pending_search_ = false;
                pending_autoplay_ = false;
                pending_query_.clear();
                pending_artist_.clear();
            } else if (pending_resolve_) {
                index = pending_index_;
                resolve_gen = pending_resolve_gen_;
                pending_resolve_ = false;
                pending_index_ = -1;
            }
        }

        if (!query.empty()) {
            std::vector<Track> found;
            ErrorCode code = ErrorCode::kNone;
            std::string error;
            if (!FetchSearch(query, artist, found, code, error)) {
                std::string notice;
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    if (search_gen != search_gen_) {
                        continue;
                    }
                    SetErrorLocked(code, error);
                    notice = "ERROR:" + error_;
                }
                EmitSettleNotice(notice);
                continue;
            }
            {
                std::string notice;
                bool empty = false;
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    if (search_gen != search_gen_) {
                        continue;
                    }
                    tracks_ = found;
                    last_query_ = query;
                    last_artist_ = artist;
                    current_index_ = -1;
                    failed_indices_.clear();
                    if (found.empty()) {
                        SetErrorLocked(ErrorCode::kNotFound, "没有找到「" + query + "」");
                        notice = "ERROR:" + error_;
                        empty = true;
                    } else {
                        ++revision_;
                    }
                }
                if (empty) {
                    EmitSettleNotice(notice);
                    continue;
                }
            }
            if (!autoplay) {
                std::string notice;
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    if (status_ == Status::kSearching) {
                        SetStatusLocked(Status::kIdle);
                    }
                    notice = FormatListLocked(5);
                }
                EmitSettleNotice(notice, true);
                continue;
            }
            {
                /* 搜索成功后直接播放第一首，不再要求用户二次选择；
                 * 其余匹配结果仍保留在下方列表供随时点选切换。 */
                std::lock_guard<std::mutex> lock(mutex_);
                need_confirm_ = false;
                candidates_.clear();
                pending_index_ = 0;
                pending_resolve_ = true;
                pending_resolve_gen_ = ++resolve_gen_;
                SetStatusLocked(Status::kBuffering);
            }
            prepare_cv_.notify_all();
            continue;
        }

        if (index >= 0) {
            Track track;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (resolve_gen != resolve_gen_ || static_cast<size_t>(index) >= tracks_.size()) {
                    continue;
                }
                track = tracks_[static_cast<size_t>(index)];
            }
            std::string url;
            ErrorCode code = ErrorCode::kNone;
            std::string error;
            if (!ResolveUrl(track, url, code, error)) {
                std::string err_notice;
                bool retrying = false;
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    if (resolve_gen != resolve_gen_) {
                        continue;
                    }
                    if (std::find(failed_indices_.begin(), failed_indices_.end(), index) ==
                        failed_indices_.end()) {
                        failed_indices_.push_back(index);
                    }
                    const int next = NextUntriedIndexLocked(index);
                    if (next >= 0) {
                        pending_index_ = next;
                        pending_resolve_gen_ = ++resolve_gen_;
                        pending_resolve_ = true;
                        SetStatusLocked(Status::kBuffering);
                        retrying = true;
                    } else {
                        SetErrorLocked(code, error);
                        err_notice = "ERROR:" + error_;
                    }
                }
                if (retrying) {
                    prepare_cv_.notify_all();
                } else {
                    EmitSettleNotice(err_notice);
                }
                continue;
            }
            std::lock_guard<std::mutex> lock(mutex_);
            if (resolve_gen != resolve_gen_) {
                continue;
            }
            current_index_ = index;
            duration_ms_ = track.duration_s * 1000;
            position_ms_ = 0;
            error_code_ = ErrorCode::kNone;
            error_.clear();
            SubmitPlayLocked(index, url);
        }
    }
}

/* ---------------- download 线程：独立拉流填入 64KB 环形缓冲 ---------------- */

void MusicApp::DownloadLoop() {
    std::vector<uint8_t> tmp(static_cast<size_t>(kReadChunkBytes));
    for (;;) {
        std::shared_ptr<StreamReader> reader;
        uint64_t skip_remaining = 0;
        uint64_t skip_total = 0;
        long long skip_start_ms = 0;
        {
            std::unique_lock<std::mutex> lock(pipe_mtx_);
            pipe_cv_.wait(lock, [this] {
                return pipe_shutdown_ || (pipe_reader_ != nullptr && !pipe_aborted_);
            });
            if (pipe_shutdown_) {
                return;
            }
            reader = pipe_reader_;
            skip_remaining = pipe_skip_bytes_;
            skip_total = pipe_skip_bytes_;
            pipe_skip_bytes_ = 0;
            pipe_busy_ = true;
        }
        if (skip_total > 0) {
            skip_start_ms = SteadyNowMs();
        }

        bool eof = false;
        bool err = false;
        for (;;) {
            {
                std::unique_lock<std::mutex> lock(pipe_mtx_);
                pipe_cv_.wait(lock, [this, skip_remaining] {
                    if (pipe_shutdown_ || pipe_aborted_) {
                        return true;
                    }
                    if (pipe_paused_) {
                        return false;
                    }
                    return skip_remaining > 0 ||
                           (kRingBytes - pipe_count_) >= static_cast<size_t>(kReadChunkBytes);
                });
                if (pipe_shutdown_ || pipe_aborted_) {
                    break;
                }
            }

            const int n = reader->Read(tmp.data(), kReadChunkBytes);
            if (n < 0) {
                err = true;
                break;
            }
            if (n == 0) {
                eof = true;
                break;
            }

            size_t offset = 0;
            size_t bytes = static_cast<size_t>(n);
            if (skip_remaining > 0) {
                const size_t drop = static_cast<size_t>(std::min<uint64_t>(skip_remaining, bytes));
                skip_remaining -= drop;
                offset = drop;
                bytes -= drop;
                if (skip_remaining == 0) {
                    ESP_LOGI(kTag, "HTTP 200 快速跳过 %llu 字节完成（耗时 %lldms）",
                             static_cast<unsigned long long>(skip_total),
                             SteadyNowMs() - skip_start_ms);
                }
                if (bytes == 0) {
                    continue;
                }
            }

            std::lock_guard<std::mutex> lock(pipe_mtx_);
            if (pipe_shutdown_ || pipe_aborted_ || pipe_buf_ == nullptr) {
                break;
            }
            const size_t first = std::min<size_t>(bytes, kRingBytes - pipe_tail_);
            std::memcpy(pipe_buf_ + pipe_tail_, tmp.data() + offset, first);
            if (bytes > first) {
                std::memcpy(pipe_buf_, tmp.data() + offset + first, bytes - first);
            }
            pipe_tail_ = (pipe_tail_ + bytes) % kRingBytes;
            pipe_count_ += bytes;
            pipe_cv_.notify_all();
        }

        reader->Close();
        {
            std::lock_guard<std::mutex> lock(pipe_mtx_);
            if (eof) {
                pipe_eof_ = true;
            }
            if (err) {
                pipe_error_ = true;
            }
            pipe_reader_.reset();
            pipe_busy_ = false;
        }
        pipe_cv_.notify_all();
    }
}

/* ---------------- player 线程：64KB 缓冲消费 + 解码 + 输出 ---------------- */

void MusicApp::PlayerLoop() {
    for (;;) {
        Request request;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            player_cv_.wait(lock, [this] { return shutting_down_ || has_request_; });
            if (shutting_down_) {
                return;
            }
            request = request_;
            has_request_ = false;
        }
        if (request.url.empty()) {
            continue;
        }
        PlayStream(request);
    }
}

void MusicApp::PlayStream(const Request& request) {
    struct ActiveGuard {
        MusicApp* self;
        ActiveGuard(MusicApp* s) : self(s) {
            std::lock_guard<std::mutex> lock(self->mutex_);
            self->stream_active_ = true;
        }
        ~ActiveGuard() {
            std::lock_guard<std::mutex> lock(self->mutex_);
            self->stream_active_ = false;
        }
    } active_guard(this);

    Backend backend;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        backend.get_json = backend_.get_json;
        backend.open_stream = backend_.open_stream;
        backend.open_stream_range = backend_.open_stream_range;
        backend.sink = backend_.sink;
        backend.is_voice_busy = backend_.is_voice_busy;
        backend.on_play_requested = backend_.on_play_requested;
    }
    auto FailOrNext = [this, &request](ErrorCode code, const std::string& detail) {
        std::string err_notice;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (shutting_down_ || gen_ != request.gen) {
                return;
            }
            if (request.index >= 0 && std::find(failed_indices_.begin(), failed_indices_.end(),
                                                request.index) == failed_indices_.end()) {
                failed_indices_.push_back(request.index);
            }
            if (request.direct_url) {
                /* 云端 MCP 直链播放失败时不盲跳历史列表里的其他歌曲，直接反馈错误便于大模型换源重试
                 */
                SetErrorLocked(code, detail);
                err_notice = "ERROR:" + error_;
            } else {
                const int next = NextUntriedIndexLocked(request.index);
                if (next >= 0) {
                    pending_index_ = next;
                    pending_resolve_gen_ = ++resolve_gen_;
                    pending_resolve_ = true;
                    SetStatusLocked(Status::kBuffering);
                    prepare_cv_.notify_all();
                    return;
                }
                SetErrorLocked(code, detail);
                err_notice = "ERROR:" + error_;
            }
        }
        EmitSettleNotice(err_notice);
    };

    if (!backend.open_stream || backend.sink == nullptr || pipe_buf_ == nullptr) {
        FailOrNext(ErrorCode::kBackend, "音频后端未就绪");
        return;
    }

    bool cancelled = false;
    /* 等待暂停、提醒避让或小智语音播报/收音结束：
     * 语音期间零 CPU 占用，彻底避免小智说「正在缓冲」等 TTS 声音卡顿。 */
    auto WaitIfPausedOrVoiceBusy = [this, &request, &backend, &cancelled]() -> bool {
        for (;;) {
            {
                std::unique_lock<std::mutex> lock(mutex_);
                if (shutting_down_ || gen_ != request.gen || stop_requested_) {
                    cancelled = true;
                    return false;
                }
                if (paused_) {
                    if (ducked_ && !voice_suspended_) {
                        const long long now = SteadyNowMs();
                        if (now >= duck_until_ms_) {
                            ducked_ = false;
                            duck_until_ms_ = 0;
                            paused_ = false;
                            {
                                std::lock_guard<std::mutex> plock(pipe_mtx_);
                                pipe_paused_ = false;
                            }
                            pipe_cv_.notify_all();
                            SetStatusLocked(Status::kPlaying);
                        } else {
                            const long long wait_ms =
                                std::min<long long>(duck_until_ms_ - now, 250);
                            state_cv_.wait_for(lock, std::chrono::milliseconds(wait_ms));
                            continue;
                        }
                    } else {
                        state_cv_.wait(lock, [this, &request] {
                            return shutting_down_ || gen_ != request.gen || stop_requested_ ||
                                   !paused_ || (ducked_ && !voice_suspended_);
                        });
                        continue;
                    }
                }
            }
            if (backend.is_voice_busy && backend.is_voice_busy()) {
                std::unique_lock<std::mutex> lock(mutex_);
                state_cv_.wait_for(lock, std::chrono::milliseconds(50), [this, &request] {
                    return shutting_down_ || gen_ != request.gen || stop_requested_;
                });
                continue;
            }
            return true;
        }
    };

    /* 新曲目开始播放时通知平台：若小智说完提示语停留在 Listening，允许自动结束对话立刻起播 */
    if (backend.on_play_requested) {
        backend.on_play_requested();
    }

    /* 先等小智 TTS 说完再拉流：避免局域网 TCP 突发包塞满 ESP32-S3 仅有的 6 个 Wi-Fi RX 缓冲，
     * 导致小智说话本身卡顿。TTS 一结束立即拉流并预缓冲。 */
    if (!WaitIfPausedOrVoiceBusy()) {
        return;
    }

    std::string error;
    std::unique_ptr<StreamReader> reader;
    if (request.start_offset > 0 && backend.open_stream_range) {
        reader = backend.open_stream_range(request.url, request.start_offset, error);
    } else {
        reader = backend.open_stream(request.url, error);
    }
    if (!reader) {
        FailOrNext(ErrorCode::kSourceInvalid,
                   "打开音频流失败：" + (error.empty() ? std::string("未知原因") : error));
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shutting_down_ || gen_ != request.gen || stop_requested_) {
            reader->Close();
            return;
        }
    }

    const size_t stream_content_length = reader->ContentLength();
    const bool want_resume =
        (request.start_offset > 0 && (reader->IsPartialContent() || stream_content_length == 0 ||
                                      request.start_offset < stream_content_length));
    const bool resumed_partial = (want_resume && reader->IsPartialContent());
    const uint64_t skip_bytes = (want_resume && !resumed_partial) ? request.start_offset : 0;
    const uint64_t base_byte_offset = want_resume ? request.start_offset : 0;
    const int base_position_ms = want_resume ? request.start_position_ms : 0;
    if (want_resume && request.saved_duration_ms > 0) {
        std::lock_guard<std::mutex> lock(mutex_);
        duration_ms_ = request.saved_duration_ms;
    }
    if (skip_bytes > 0) {
        ESP_LOGI(kTag, "音源返回 HTTP 200（不支持 Range），快速跳过前 %llu 字节从 %dms 续播",
                 static_cast<unsigned long long>(skip_bytes), base_position_ms);
    }

    Mp3Decoder decoder;
    if (!decoder.Open()) {
        reader->Close();
        FailOrNext(ErrorCode::kDecode, "MP3 解码器初始化失败");
        return;
    }

    /* 把音频流交给后台 music_dl 线程持续填充 64KB 环形缓冲 */
    {
        std::unique_lock<std::mutex> plock(pipe_mtx_);
        if (pipe_busy_) {
            pipe_aborted_ = true;
            pipe_cv_.notify_all();
            pipe_cv_.wait(plock, [this] { return !pipe_busy_ || pipe_shutdown_; });
        }
        pipe_head_ = 0;
        pipe_tail_ = 0;
        pipe_count_ = 0;
        pipe_skip_bytes_ = skip_bytes;
        pipe_eof_ = false;
        pipe_error_ = false;
        pipe_aborted_ = false;
        pipe_reader_ = std::shared_ptr<StreamReader>(reader.release());
    }
    pipe_cv_.notify_all();

    /* 预缓冲 16KB（约 1 秒 MP3）再启动解码与 I2S 输出，彻底消除起步与网络抖动卡顿 */
    {
        std::unique_lock<std::mutex> plock(pipe_mtx_);
        pipe_cv_.wait(plock, [this] {
            return pipe_shutdown_ || pipe_aborted_ || pipe_eof_ || pipe_error_ ||
                   pipe_count_ >= kPrebufferBytes;
        });
    }

    std::vector<uint8_t> chunk(static_cast<size_t>(kReadChunkBytes));
    std::vector<uint8_t> pending;
    pending.reserve(static_cast<size_t>(kReadChunkBytes) * 4);
    size_t pending_pos = 0;
    std::vector<int16_t> pcm(static_cast<size_t>(Mp3Decoder::kMaxSamplesPerFrame) * 2);

    bool sink_open = false;
    int sink_rate = 0;
    int sink_channels = 0;
    bool id3_checked = want_resume;
    size_t id3_skip_remaining = 0;
    size_t id3_total_bytes = 0;
    uint64_t decoded_samples_total = 0;
    uint64_t audio_bytes_consumed = 0;
    uint64_t stream_bytes_consumed = 0;
    uint32_t decoded_frames_total = 0;
    bool eof = false;
    bool read_failed = false;
    bool announced_playing = false;
    uint32_t perf_frames = 0;
    long long perf_dec_ms = 0;
    long long perf_write_ms = 0;
    /* minimp3 流式解码每次需要前瞻至少 2~3 帧（最大单帧约 1440B）才能稳定校验帧同步；
     * 若在非 EOF 时把 <4KB 的尾数据喂给 mp3dec_decode_frame，minimp3 会判定无下一帧同步并
     * 丢弃 1~2 帧同时清空 MDCT 状态，导致歌曲丢失 30%~45% 帧而播放变快、提前结束！ */
    constexpr size_t kMinDecodeBytes = 4096;

    for (;;) {
        if (!WaitIfPausedOrVoiceBusy()) {
            break;
        }

        /* 从 64KB 环形缓冲取数据（纯内存拷贝，不阻塞网络） */
        size_t got = 0;
        {
            std::unique_lock<std::mutex> plock(pipe_mtx_);
            pipe_cv_.wait(plock, [this] {
                return pipe_shutdown_ || pipe_aborted_ || pipe_count_ > 0 || pipe_eof_ ||
                       pipe_error_;
            });
            if (pipe_shutdown_ || pipe_aborted_) {
                cancelled = true;
                break;
            }
            if (pipe_count_ > 0) {
                got = std::min<size_t>(pipe_count_, chunk.size());
                const size_t first = std::min<size_t>(got, kRingBytes - pipe_head_);
                std::memcpy(chunk.data(), pipe_buf_ + pipe_head_, first);
                if (got > first) {
                    std::memcpy(chunk.data() + first, pipe_buf_, got - first);
                }
                pipe_head_ = (pipe_head_ + got) % kRingBytes;
                pipe_count_ -= got;
                pipe_cv_.notify_all();
            } else if (pipe_eof_) {
                eof = true;
            } else if (pipe_error_) {
                read_failed = true;
                break;
            }
        }

        if (got > 0) {
            if (pending_pos > 0 && (pending_pos >= static_cast<size_t>(kReadChunkBytes) ||
                                    pending_pos == pending.size())) {
                pending.erase(pending.begin(), pending.begin() + static_cast<long>(pending_pos));
                pending_pos = 0;
            }
            pending.insert(pending.end(), chunk.begin(), chunk.begin() + static_cast<long>(got));
            if (pending.size() - pending_pos > kMaxPendingBytes) {
                FailOrNext(ErrorCode::kDecode, "音频数据无法解码（可能不是 MP3 流）");
                cancelled = true;
                break;
            }
        } else if (!eof) {
            continue;
        }

        /* 跳过文件开头 ID3v2 元数据/封面图，防止 minimp3 在图片字节里误同步出错误采样率。 */
        if (!id3_checked && (pending.size() - pending_pos) >= 10) {
            id3_checked = true;
            const uint8_t* p = pending.data() + pending_pos;
            if (p[0] == 'I' && p[1] == 'D' && p[2] == '3' && p[3] < 0xFF && p[4] < 0xFF &&
                (p[6] & 0x80) == 0 && (p[7] & 0x80) == 0 && (p[8] & 0x80) == 0 &&
                (p[9] & 0x80) == 0) {
                const size_t tag_size =
                    (static_cast<size_t>(p[6]) << 21) | (static_cast<size_t>(p[7]) << 14) |
                    (static_cast<size_t>(p[8]) << 7) | static_cast<size_t>(p[9]);
                const size_t footer = (p[5] & 0x10) ? 10 : 0;
                id3_skip_remaining = 10 + tag_size + footer;
                id3_total_bytes = id3_skip_remaining;
                ESP_LOGI(kTag, "跳过 ID3v2 头 %u 字节", static_cast<unsigned>(id3_skip_remaining));
            }
        }
        if (id3_skip_remaining > 0) {
            const size_t avail = pending.size() - pending_pos;
            const size_t skip = std::min(avail, id3_skip_remaining);
            pending_pos += skip;
            id3_skip_remaining -= skip;
            if (id3_skip_remaining > 0) {
                if (eof) {
                    break;
                }
                continue;
            }
        }

        bool frame_failed = false;
        while (pending.size() - pending_pos >= (eof ? 4 : kMinDecodeBytes)) {
            if (!WaitIfPausedOrVoiceBusy()) {
                break;
            }
            size_t consumed = 0;
            const long long t_dec0 = SteadyNowMs();
            const int samples =
                decoder.Decode(pending.data() + pending_pos, pending.size() - pending_pos,
                               pcm.data(), Mp3Decoder::kMaxSamplesPerFrame, consumed);
            perf_dec_ms += (SteadyNowMs() - t_dec0);
            if (consumed > 0) {
                pending_pos += consumed;
                stream_bytes_consumed += consumed;
            }
            if (samples <= 0) {
                if (consumed == 0) {
                    break; /* 需要更多数据 */
                }
                continue; /* 跳过的坏帧/ID3 */
            }

            if (!sink_open || decoder.sample_rate() != sink_rate ||
                decoder.channels() != sink_channels) {
                if (!backend.sink->Open(decoder.sample_rate(), decoder.channels())) {
                    FailOrNext(ErrorCode::kBackend,
                               std::string("音频输出打开失败（") + backend.sink->Name() + "）");
                    frame_failed = true;
                    cancelled = true;
                    break;
                }
                sink_open = true;
                sink_rate = decoder.sample_rate();
                sink_channels = decoder.channels();
            }

            audio_bytes_consumed += consumed;
            decoded_samples_total += static_cast<uint64_t>(samples);
            ++decoded_frames_total;

            const int channels = decoder.channels();
            const int total = samples * channels;
            int offset = 0;
            const long long t_wr0 = SteadyNowMs();
            while (offset < total) {
                if (!WaitIfPausedOrVoiceBusy()) {
                    break;
                }
                const int wrote = backend.sink->Write(pcm.data() + offset, total - offset);
                if (wrote <= 0) {
                    std::unique_lock<std::mutex> lock(mutex_);
                    state_cv_.wait_for(lock, std::chrono::milliseconds(30), [this, &request] {
                        return shutting_down_ || gen_ != request.gen || stop_requested_;
                    });
                    continue;
                }
                offset += wrote;
            }
            perf_write_ms += (SteadyNowMs() - t_wr0);
            if (++perf_frames >= 120) {
                size_t ring_now = 0;
                {
                    std::lock_guard<std::mutex> plock(pipe_mtx_);
                    ring_now = pipe_count_;
                }
#ifdef ESP_PLATFORM
                ESP_LOGI(
                    kTag, "播放统计(120帧): dec=%lldms write=%lldms ring=%uKB sram=%uKB",
                    perf_dec_ms, perf_write_ms, static_cast<unsigned>(ring_now / 1024),
                    static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
#endif
                perf_frames = 0;
                perf_dec_ms = 0;
                perf_write_ms = 0;
            }
            if (cancelled || frame_failed) {
                break;
            }

            std::string playing_notice;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                stream_byte_offset_ = base_byte_offset + id3_total_bytes + stream_bytes_consumed;
                if (decoder.sample_rate() > 0) {
                    const int decoded_ms =
                        static_cast<int>((decoded_samples_total * 1000ULL) /
                                         static_cast<uint64_t>(decoder.sample_rate()));
                    position_ms_ = base_position_ms + decoded_ms;
                }
                if (duration_ms_ <= 0 && current_index_ >= 0 &&
                    static_cast<size_t>(current_index_) < tracks_.size() &&
                    tracks_[static_cast<size_t>(current_index_)].duration_s > 0) {
                    duration_ms_ = tracks_[static_cast<size_t>(current_index_)].duration_s * 1000;
                }
                const size_t audio_content_len =
                    (!want_resume && stream_content_length > id3_total_bytes)
                        ? (stream_content_length - id3_total_bytes)
                        : 0;
                if (audio_content_len > 0 &&
                    (duration_ms_ <= 0 ||
                     (decoded_frames_total == 40 && current_index_ >= 0 &&
                      static_cast<size_t>(current_index_) < tracks_.size() &&
                      tracks_[static_cast<size_t>(current_index_)].duration_s <= 0))) {
                    uint64_t est_ms = 0;
                    if (decoded_frames_total >= 20 && audio_bytes_consumed > 0 &&
                        position_ms_ > 0) {
                        /* 用累计平均码率估算总时长，兼容 VBR MP3 */
                        est_ms = (static_cast<uint64_t>(audio_content_len) *
                                  static_cast<uint64_t>(position_ms_)) /
                                 audio_bytes_consumed;
                    } else if (decoder.bitrate_kbps() > 0) {
                        est_ms = (static_cast<uint64_t>(audio_content_len) * 8ULL) /
                                 static_cast<uint64_t>(decoder.bitrate_kbps());
                    }
                    if (est_ms >= 5000ULL && est_ms <= 7200000ULL) {
                        duration_ms_ = static_cast<int>(est_ms);
                    }
                }
                ++revision_;
                if (!announced_playing && status_ == Status::kBuffering) {
                    status_ = Status::kPlaying;
                    announced_playing = true;
                    if (current_index_ >= 0 &&
                        static_cast<size_t>(current_index_) < tracks_.size()) {
                        playing_notice =
                            "正在播放：" + tracks_[static_cast<size_t>(current_index_)].title;
                    } else {
                        playing_notice = "正在播放";
                    }
                }
            }
            if (!playing_notice.empty()) {
                EmitSettleNotice(playing_notice);
            }
        }
        if (cancelled || eof) {
            break;
        }
    }

    /* 停止后台拉流并等待关闭连接 */
    {
        std::unique_lock<std::mutex> plock(pipe_mtx_);
        pipe_aborted_ = true;
        pipe_cv_.notify_all();
        pipe_cv_.wait(plock, [this] { return !pipe_busy_ || pipe_shutdown_; });
    }
    if (sink_open) {
        backend.sink->Close();
    }

    if (cancelled) {
        return;
    }

    /* 正常播完：自动续播下一首 */
    if (eof) {
        int next_index = -1;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (gen_ != request.gen) {
                return;
            }
            position_ms_ = duration_ms_;
            const int candidate = current_index_ + 1;
            if (candidate >= 0 && static_cast<size_t>(candidate) < tracks_.size()) {
                next_index = candidate;
            } else {
                SetStatusLocked(Status::kIdle);
            }
        }
        if (next_index >= 0) {
            PlayIndex(next_index);
        }
    } else if (read_failed) {
        /* 读取异常结束：换下一候选，全部失败才报错 */
        FailOrNext(ErrorCode::kSourceInvalid, "音频流中断");
    }
}

/* ---------------- HTTP 接口 ---------------- */

bool MusicApp::FetchSearch(const std::string& query, const std::string& artist,
                           std::vector<Track>& out, ErrorCode& code, std::string& error) {
    Backend backend;
    std::string base;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        backend.get_json = backend_.get_json;
        base = api_base_;
    }
    out.clear();
    code = ErrorCode::kServer;
    if (!backend.get_json) {
        code = ErrorCode::kNoNetwork;
        error = "没有可用的网络客户端";
        return false;
    }
    if (base.empty()) {
        error = "未配置音乐服务地址（语音说「设置音乐服务器」）";
        return false;
    }

    std::string title = query;
    std::string want_artist = artist;
    if (want_artist.empty()) {
        SplitQuery(query, title, want_artist);
    }
    std::string url = base + "/api/search?q=" + UrlEncode(query) +
                      "&limit=" + std::to_string(kMaxFramesPerResolve);
    if (!want_artist.empty()) {
        url += "&artist=" + UrlEncode(want_artist);
    }
    std::string body;
    if (!backend.get_json(url, body, error)) {
        const std::string lowered = Lower(error);
        if (error.find("网络") != std::string::npos ||
            lowered.find("timeout") != std::string::npos ||
            lowered.find("timed out") != std::string::npos) {
            code = ErrorCode::kNoNetwork;
        }
        return false;
    }
    cJSON* root = cJSON_Parse(body.c_str());
    if (root == nullptr) {
        error = "音乐服务返回了非 JSON 内容";
        return false;
    }
    bool ok = false;
    const cJSON* tracks = cJSON_GetObjectItem(root, "tracks");
    if (JsonBool(root, "ok") && cJSON_IsArray(tracks)) {
        ok = true;
        const cJSON* item = nullptr;
        cJSON_ArrayForEach (item, tracks) {
            Track track;
            track.id = JsonString(item, "id");
            track.source = JsonString(item, "source");
            track.title = JsonString(item, "title");
            track.artist = JsonString(item, "artist");
            track.album = JsonString(item, "album");
            track.duration_s = JsonInt(item, "duration_s");
            if (track.id.empty() || track.title.empty()) {
                continue;
            }
            out.push_back(track);
            if (out.size() >= static_cast<size_t>(kMaxFramesPerResolve)) {
                break;
            }
        }
    } else {
        error = JsonString(root, "error");
        if (error.empty()) {
            error = "音乐服务返回失败";
        }
    }
    cJSON_Delete(root);
    if (ok && out.empty()) {
        code = ErrorCode::kNotFound;
        error = "没有搜索到「" + query + "」";
        return false;
    }
    if (ok) {
        std::stable_sort(out.begin(), out.end(), [&](const Track& a, const Track& b) {
            return MatchScore(a, title, want_artist) > MatchScore(b, title, want_artist);
        });
    }
    return ok;
}

bool MusicApp::ResolveUrl(const Track& track, std::string& url, ErrorCode& code,
                          std::string& error) {
    Backend backend;
    std::string base;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        backend.get_json = backend_.get_json;
        base = api_base_;
    }
    code = ErrorCode::kSourceInvalid;
    if (!backend.get_json) {
        code = ErrorCode::kNoNetwork;
        error = "没有可用的网络客户端";
        return false;
    }
    if (base.empty()) {
        error = "未配置音乐服务地址";
        return false;
    }

    const std::string request_url =
        base + "/api/play_url?source=" + UrlEncode(track.source) + "&id=" + UrlEncode(track.id) +
        "&title=" + UrlEncode(track.title) + "&artist=" + UrlEncode(track.artist);
    std::string body;
    if (!backend.get_json(request_url, body, error)) {
        const std::string lowered = Lower(error);
        if (error.find("网络") != std::string::npos ||
            lowered.find("timeout") != std::string::npos ||
            lowered.find("timed out") != std::string::npos) {
            code = ErrorCode::kNoNetwork;
        }
        return false;
    }
    cJSON* root = cJSON_Parse(body.c_str());
    if (root == nullptr) {
        error = "音乐服务返回了非 JSON 内容";
        return false;
    }
    bool ok = false;
    if (JsonBool(root, "ok")) {
        url = JsonString(root, "url");
        ok = !url.empty();
        if (!ok) {
            error = "音乐服务没有返回播放地址";
        }
    } else {
        error = JsonString(root, "error");
        if (error.empty()) {
            error = "解析播放地址失败";
        }
    }
    cJSON_Delete(root);
    return ok;
}

}  // namespace music
