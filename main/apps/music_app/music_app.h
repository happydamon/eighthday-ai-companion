/* 在线音乐业务核心（阶段 5）。
 *
 * 移植自 D:\project\xiaozhi-esp32-music（设备端音乐固件）与
 * D:\project\xiaozhi-mcp-music（MCP 音乐服务）两条链路，改写成与 UI 解耦的
 * 共享业务对象：
 *
 *   搜索：GET {api_base}/api/search?q=...        -> 曲目列表
 *   解析：GET {api_base}/api/play_url?source&id  -> 音频直链
 *   播放：HTTP 流式读取 mp3 -> minimp3 解码 -> AudioSink 输出 PCM
 *
 * 与 hanzi / weather 一样：这里不引用 LVGL，也不引用 Board。
 * 平台能力（音频输出、HTTP）由 InstallPlatformBackend() 注入：
 *   - 固件：main/apps/music_app/music_platform_esp.cc
 *   - 模拟器：simulator/music/sim_music_platform.cc
 *
 * 线程模型：两个常驻工作线程（prepare / player）。所有网络与解码都在工作线程里，
 * 调用方（LVGL 事件、MCP 工具）只改状态并唤醒线程，返回值可以是"已受理"。
 */
#ifndef MUSIC_APP_H
#define MUSIC_APP_H

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#ifdef ESP_PLATFORM
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#else
#include <thread>
#endif

namespace music {

struct Track {
    std::string id;     /* 音源侧歌曲 ID，用于解析直链 */
    std::string source; /* kuwo / netease / mcp / ... */
    std::string title;
    std::string artist;
    std::string album;
    std::string url; /* 云端 MCP 直接下发的音频直链（非空时跳过局域网解析直接播放） */
    int duration_s = 0;
};

enum class Status {
    kIdle,      /* 待命 */
    kSearching, /* 搜索中 */
    kBuffering, /* 解析/缓冲中 */
    kPlaying,
    kPaused,
    kError,
};

/* 可播报文案使用的错误分类；detail 保留在 error() 里便于排查。 */
enum class ErrorCode {
    kNone,
    kNoNetwork,
    kServer,
    kNotFound,
    kSourceInvalid,
    kDecode,
    kBackend,
};

/* 音频输出后端（PCM 为交错 int16）。Write 返回本次真正消费的采样数，
 * 返回 0 表示后端暂时满了（背压），由播放线程稍后重试。 */
class AudioSink {
public:
    virtual ~AudioSink() = default;
    virtual bool Open(int sample_rate, int channels) = 0;
    virtual int Write(const int16_t* pcm, int samples) = 0;
    virtual void Close() = 0;
    virtual const char* Name() const = 0;
};

/* 流式 HTTP 读取：>0 字节数，0 EOF，<0 出错。 */
class StreamReader {
public:
    virtual ~StreamReader() = default;
    virtual int Read(uint8_t* buffer, int size) = 0;
    virtual void Close() = 0;
    virtual size_t ContentLength() const { return 0; }
    virtual bool IsPartialContent() const { return false; }
};

struct Backend {
    /* GET 取 JSON 文本 */
    std::function<bool(const std::string& url, std::string& body, std::string& error)> get_json;
    /* 打开音频流（边下边解码） */
    std::function<std::unique_ptr<StreamReader>(const std::string& url, std::string& error)>
        open_stream;
    /* 可选：支持 HTTP Range 断点续传的音频流打开接口（range_start > 0 时携带 Range 头） */
    std::function<std::unique_ptr<StreamReader>(const std::string& url, uint64_t range_start,
                                                std::string& error)>
        open_stream_range;
    AudioSink* sink = nullptr; /* 非拥有 */
    /* 可选：音乐音量（0..100）。不注入时使用平台全局音量。 */
    std::function<void(int)> set_volume;
    std::function<int()> get_volume;
    /* 可选：设备是否正在语音收音/播报（为 true 时播放线程让路，避免卡顿 TTS）。 */
    std::function<bool()> is_voice_busy;
    /* 可选：显式发起播放/切歌/恢复时调用，若此时处于语音待听（Listening）则自动退出对话进入播放。
     */
    std::function<void()> on_play_requested;
};

class MusicApp {
public:
    static MusicApp& Get();

    void Initialize(); /* 幂等；第一次调用时 InstallPlatformBackend */
    void Shutdown();

    /* 平台注入（模拟器）。固件由 InstallPlatformBackend 自动注入。 */
    void SetBackend(const Backend& backend);
    void SetAudioSink(AudioSink* sink);

    /* 音乐服务地址，例如 http://127.0.0.1:8123（默认值见实现） */
    void SetApiBase(const std::string& base);
    std::string ApiBase() const;

    /* ---- 搜索 ---- */
    void SearchAsync(const std::string& query, const std::string& artist = std::string());
    void SearchAndPlayAsync(const std::string& query, const std::string& artist = std::string());
    std::vector<Track> tracks() const;
    std::string last_query() const;
    std::string last_artist() const;

    /* ---- 音量 ---- */
    void SetVolume(int volume);
    int Volume() const;

    /* 提醒/TTS 前临时让出音频：暂停正在播放的音乐，duration_ms 后恢复。
     * 若期间用户手动切歌/停止，则不会恢复，避免打断显式操作。 */
    void DuckForAlert(int duration_ms);
    /* 提醒被用户确认后立即结束避让（只在确实是提醒暂停时恢复） */
    void EndDuck();
    /* 语音交互（唤醒/播报/收音/计时器语音提醒）期间立即关闭音乐 HTTP 连接释放 Wi-Fi 缓冲，
     * 记录精确字节偏移；交互结束回到 Idle 时通过 HTTP Range 自动从原进度续播。 */
    void SuspendForVoice();
    void ResumeAfterVoice();
    bool HasVoiceResumePending() const;

    /* ---- 同名候选确认 ---- */
    bool NeedConfirm() const;
    std::vector<Track> candidates() const;
    bool ConfirmCandidate(int index);
    void CancelConfirm();

    /* ---- 播放控制（全部非阻塞） ---- */
    bool PlayUrl(const std::string& url, const std::string& title = std::string(),
                 const std::string& artist = std::string(), int duration_s = 0);
    bool PlayIndex(int index);
    void Toggle();
    void Pause();
    void Resume();
    void Stop();
    void Next();
    void Previous();

    /* ---- 状态（UI 轮询 / MCP 返回） ---- */
    Status status() const;
    ErrorCode error_code() const;
    std::string error() const;
    std::string status_text() const; /* 一句话状态，可直接念给用户 */
    Track current() const;
    int current_index() const;
    int position_ms() const;
    int duration_ms() const;
    int Revision() const;

    static std::string FormatTime(int ms); /* 03:34 */

    /* UI/MCP 共用：保证 initialise 与平台后端就绪（幂等，线程安全） */
    void EnsureReady();

    /* MCP 异步结果通知：当一次搜索/点歌到达终态（开始播放/需要确认/仅搜索完成/出错）时
     * 由工作线程回调，避免 MCP 额外创建野线程轮询。 */
    using SettleCallback = std::function<void(const std::string& text)>;
    void SetSettleCallback(SettleCallback callback);
    void RequestSettleNotice(bool search_only);

private:
    MusicApp() = default;
    ~MusicApp();
    MusicApp(const MusicApp&) = delete;
    MusicApp& operator=(const MusicApp&) = delete;

    struct Request {
        std::string url;
        uint64_t gen = 0;
        int index = -1;
        bool direct_url = false;
        uint64_t start_offset = 0;
        int start_position_ms = 0;
        int saved_duration_ms = 0;
    };

    void PrepareLoop();  /* 搜索 / 解析直链 */
    void DownloadLoop(); /* 后台流式下载 -> 64KB 环形缓冲 */
    void PlayerLoop();   /* 环形缓冲 -> MP3 解码 + I2S 输出 */

    bool FetchSearch(const std::string& query, const std::string& artist, std::vector<Track>& out,
                     ErrorCode& code, std::string& error);
    bool ResolveUrl(const Track& track, std::string& url, ErrorCode& code, std::string& error);
    void PlayStream(const Request& request);

    /* 内部状态操作（调用方需持锁） */
    void SetStatusLocked(Status status);
    void SetErrorLocked(ErrorCode code, const std::string& message);
    void SubmitPlayLocked(int index, const std::string& url, bool direct_url = false,
                          uint64_t start_offset = 0, int start_position_ms = 0,
                          int saved_duration_ms = 0);
    int NextUntriedIndexLocked(int from_index) const;
    void SaveResumeAndCloseStreamLocked(bool for_voice);
    void CancelPlaybackLocked();
    void EmitSettleNotice(const std::string& text, bool only_if_search_only = false);
    std::string FormatListLocked(int limit) const;
    void NotifyAll();

    mutable std::mutex mutex_;
    std::condition_variable prepare_cv_;
    std::condition_variable player_cv_;
    std::condition_variable state_cv_;

    bool initialized_ = false;
    bool shutting_down_ = false;
    Backend backend_;
    std::string api_base_;

    std::vector<Track> tracks_;
    std::string last_query_;
    std::string last_artist_;
    std::vector<Track> candidates_;
    bool need_confirm_ = false;
    std::vector<int> failed_indices_;
    int current_index_ = -1;
    int position_ms_ = 0;
    int duration_ms_ = 0;
    int volume_ = -1; /* -1 表示使用平台全局音量 */
    Status status_ = Status::kIdle;
    ErrorCode error_code_ = ErrorCode::kNone;
    std::string error_;
    int revision_ = 0;

    /* prepare 线程的输入 */
    bool pending_search_ = false;
    bool pending_autoplay_ = false;
    std::string pending_query_;
    std::string pending_artist_;
    uint64_t pending_search_gen_ = 0;
    bool pending_resolve_ = false;
    int pending_index_ = -1;
    uint64_t pending_resolve_gen_ = 0;

    /* player 线程的输入 */
    bool has_request_ = false;
    Request request_;
    uint64_t gen_ = 0;
    uint64_t search_gen_ = 0;
    uint64_t resolve_gen_ = 0;
    bool paused_ = false;
    bool ducked_ = false;
    bool voice_suspended_ = false;
    bool stream_active_ = false;
    bool voice_resume_pending_ = false;
    int active_index_ = -1;
    std::string active_url_;
    bool active_direct_url_ = false;
    uint64_t stream_byte_offset_ = 0;
    int voice_resume_index_ = -1;
    std::string voice_resume_url_;
    bool voice_resume_direct_url_ = false;
    uint64_t voice_resume_offset_ = 0;
    int voice_resume_position_ms_ = 0;
    int voice_resume_duration_ms_ = 0;
    long long duck_until_ms_ = 0;
    bool stop_requested_ = false;

    SettleCallback settle_callback_;
    bool settle_pending_ = false;
    bool settle_search_only_ = false;

    /* 下载-解码解耦 64KB 环形缓冲（ESP32 放 PSRAM，避免网络抖动造成 I2S 欠载卡顿） */
    std::mutex pipe_mtx_;
    std::condition_variable pipe_cv_;
    uint8_t* pipe_buf_ = nullptr;
    size_t pipe_head_ = 0;
    size_t pipe_tail_ = 0;
    size_t pipe_count_ = 0;
    uint64_t pipe_skip_bytes_ = 0;
    std::shared_ptr<StreamReader> pipe_reader_;
    bool pipe_eof_ = false;
    bool pipe_error_ = false;
    bool pipe_aborted_ = false;
    bool pipe_paused_ = false;
    bool pipe_busy_ = false;
    bool pipe_shutdown_ = false;

#ifdef ESP_PLATFORM
    TaskHandle_t prepare_task_ = nullptr;
    TaskHandle_t download_task_ = nullptr;
    TaskHandle_t player_task_ = nullptr;
    StackType_t* player_task_stack_ = nullptr;
    StaticTask_t* player_task_buffer_ = nullptr;
    std::condition_variable tasks_exit_cv_;
    int active_tasks_ = 0;
#else
    std::thread prepare_thread_;
    std::thread download_thread_;
    std::thread player_thread_;
#endif
};

/* 由平台实现：注册 AudioSink 与 HTTP 能力。 */
void InstallPlatformBackend(MusicApp& app);

/* 由平台实现：持久化音乐服务地址（固件写 NVS，PC 不持久化）。 */
void PersistApiBase(const std::string& url);

}  // namespace music

#endif  // MUSIC_APP_H
