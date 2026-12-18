/* 固件侧音乐平台后端：HTTP（Board/Network）+ PCM 输出（AudioCodec）。
 *
 * 参考 xiaozhi-esp32-music 的做法：音乐线程直接写 codec 的 I2S 输出，
 * 与 TTS 的音频输出任务分时使用。这里补两点约束：
 *   1. 解码出来的采样率/声道数与 codec 输出格式对齐（线性重采样 + 声道映射），
 *      不再依赖 SetOutputSampleRate（当前 AudioCodec 没有这个接口）；
 *   2. 设备处于"说话/收音"状态时音乐让路（返回背压，不写 I2S），避免互相踩踏。
 */
#include "music_app.h"

#ifdef ESP_PLATFORM

#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include <esp_log.h>
#include <esp_timer.h>

#include "application.h"
#include "audio_codec.h"
#include "board.h"
#include "device_state.h"
#include "http.h"
#include "network_interface.h"
#include "settings.h"

namespace music {
namespace {

constexpr const char* kTag = "MusicEsp";
constexpr int kHttpTimeoutMs = 10000;
constexpr int kStreamTimeoutMs = 15000;
constexpr size_t kMaxJsonBodyBytes = 64 * 1024;

AudioCodec* Codec() {
    auto& board = Board::GetInstance();
    return board.GetAudioCodec();
}

/* 语音点歌后自动退出 Listening 的一次性标记：
 * 小智说完「正在播放」后会进入 Listening，等待音乐开始时自动结束对话回到 Idle，
 * 既避免把音乐灌进云端 ASR，又能立刻起播不干等；播放期间用户再次唤醒则不会误关对话。 */
std::atomic<bool> g_exit_listening_for_music{false};

/* 语音优先：正在收音/说话/播报/升级，或本地提示音/TTS 尚未播完时不给音乐写 I2S。 */
bool DeviceBusy() {
    auto& app = Application::GetInstance();
    const DeviceState state = app.GetDeviceState();
    const bool audio_playing = !app.GetAudioService().IsPlaybackIdle();
    if (state == kDeviceStateListening && !audio_playing &&
        g_exit_listening_for_music.exchange(false)) {
        ESP_LOGI(kTag, "音乐已就绪，自动结束语音聆听并开始播放");
        app.Schedule([]() {
            auto& application = Application::GetInstance();
            if (application.GetDeviceState() == kDeviceStateListening) {
                application.ToggleChatState();
            }
        });
        return true;
    }
    if (state == kDeviceStateIdle) {
        g_exit_listening_for_music.store(false);
    }
    return audio_playing || state == kDeviceStateListening || state == kDeviceStateSpeaking ||
           state == kDeviceStateConnecting || state == kDeviceStateNotifying ||
           state == kDeviceStateUpgrading || state == kDeviceStateActivating;
}

bool EspHttpGet(const std::string& url, std::string& body, std::string& error) {
    auto& board = Board::GetInstance();
    auto network = board.GetNetwork();
    if (network == nullptr) {
        error = "网络未就绪";
        return false;
    }
    auto http = network->CreateHttp(0);
    if (http == nullptr) {
        error = "创建 HTTP 客户端失败";
        return false;
    }
    http->SetTimeout(kHttpTimeoutMs);
    http->SetHeader("Accept", "application/json");
    http->SetHeader("User-Agent", "xiaozhi-music/1.0");
    auto opened = http->Open("GET", url);
    if (!opened) {
        error = opened.error().ToString();
        return false;
    }
    auto status = http->GetStatusCode();
    if (!status) {
        error = "读取 HTTP 状态失败";
        http->Close();
        return false;
    }
    if (*status != 200) {
        error = "音乐服务返回 HTTP " + std::to_string(*status);
        http->Close();
        return false;
    }
    body.clear();
    char buf[1024];
    while (body.size() < kMaxJsonBodyBytes) {
        const size_t want = std::min(sizeof(buf), kMaxJsonBodyBytes - body.size());
        auto n = http->Read(buf, want);
        if (!n) {
            error = "读取音乐服务响应失败";
            http->Close();
            return false;
        }
        if (*n == 0) {
            break;
        }
        body.append(buf, static_cast<size_t>(*n));
    }
    http->Close();
    if (body.empty()) {
        error = "音乐服务响应为空";
        return false;
    }
    return true;
}

class HttpStreamReader : public StreamReader {
public:
    explicit HttpStreamReader(std::unique_ptr<Http> http, bool partial_content = false)
        : http_(std::move(http)),
          body_length_(http_ ? http_->GetBodyLength() : 0),
          partial_content_(partial_content) {}

    int Read(uint8_t* buffer, int size) override {
        if (http_ == nullptr) {
            return 0;
        }
        auto result = http_->Read(reinterpret_cast<char*>(buffer), static_cast<size_t>(size));
        if (!result) {
            return -1;
        }
        return *result;
    }

    size_t ContentLength() const override { return body_length_; }
    bool IsPartialContent() const override { return partial_content_; }

    void Close() override {
        if (http_ != nullptr) {
            http_->Close();
            http_.reset();
        }
    }

private:
    std::unique_ptr<Http> http_;
    size_t body_length_ = 0;
    bool partial_content_ = false;
};

std::string ResolveRedirectUrl(const std::string& current_url, const std::string& location) {
    if (location.compare(0, 7, "http://") == 0 || location.compare(0, 8, "https://") == 0) {
        return location;
    }
    const size_t scheme_pos = current_url.find("://");
    if (scheme_pos == std::string::npos) {
        return location;
    }
    const std::string scheme = current_url.substr(0, scheme_pos);
    if (location.compare(0, 2, "//") == 0) {
        return scheme + ":" + location;
    }
    const size_t host_start = scheme_pos + 3;
    const size_t path_pos = current_url.find('/', host_start);
    const std::string origin =
        path_pos == std::string::npos ? current_url : current_url.substr(0, path_pos);
    if (!location.empty() && location.front() == '/') {
        return origin + location;
    }
    return origin + "/" + location;
}

std::unique_ptr<StreamReader> EspOpenStreamRange(const std::string& url, uint64_t range_start,
                                                 std::string& error) {
    auto& board = Board::GetInstance();
    auto network = board.GetNetwork();
    if (network == nullptr) {
        error = "网络未就绪";
        return nullptr;
    }
    /* 拉流期间关闭 Wi-Fi 省电休眠（避免 300ms DTIM 睡眠拖慢缓冲与播放） */
    board.SetPowerSaveLevel(PowerSaveLevel::PERFORMANCE);

    constexpr int kMaxRedirects = 4;
    std::string current_url = url;
    uint64_t active_range = range_start;
    for (int hop = 0; hop <= kMaxRedirects; ++hop) {
        auto http = network->CreateHttp(0);
        if (http == nullptr) {
            error = "创建 HTTP 客户端失败";
            return nullptr;
        }
        ESP_LOGI(kTag, "打开音频流(hop=%d, range=%llu): %s", hop,
                 static_cast<unsigned long long>(active_range), current_url.c_str());
        http->SetTimeout(kStreamTimeoutMs);
        http->SetHeader("Accept", "*/*");
        http->SetHeader("User-Agent",
                        "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36");
        if (active_range > 0) {
            http->SetHeader("Range", "bytes=" + std::to_string(active_range) + "-");
        }
        auto opened = http->Open("GET", current_url);
        if (!opened) {
            error = opened.error().ToString();
            ESP_LOGW(kTag, "音频流连接失败: %s", error.c_str());
            return nullptr;
        }
        auto status = http->GetStatusCode();
        if (!status) {
            error = "读取音频源状态失败";
            ESP_LOGW(kTag, "音频流状态异常: %s", error.c_str());
            http->Close();
            return nullptr;
        }
        if (active_range > 0 &&
            (*status == 400 || *status == 403 || *status == 416 || *status == 501)) {
            /* 部分音源/签名直链不接受 Range 请求头：去掉 Range 重新请求，由下载线程快速跳过续播 */
            ESP_LOGW(kTag, "音频流 Range 请求返回 HTTP %d，回退普通 GET 后跳过续播", *status);
            http->Close();
            active_range = 0;
            continue;
        }
        if (*status == 301 || *status == 302 || *status == 303 || *status == 307 ||
            *status == 308) {
            std::string location = http->GetResponseHeader("Location");
            http->Close();
            if (location.empty() || hop == kMaxRedirects) {
                error = "音频源重定向失败 (HTTP " + std::to_string(*status) + ")";
                ESP_LOGW(kTag, "%s", error.c_str());
                return nullptr;
            }
            current_url = ResolveRedirectUrl(current_url, location);
            ESP_LOGI(kTag, "音频流 HTTP %d 重定向 -> %s", *status, current_url.c_str());
            continue;
        }
        if (*status < 200 || *status >= 300) {
            error = "音频源返回 HTTP " + std::to_string(*status);
            ESP_LOGW(kTag, "音频流状态异常: %s", error.c_str());
            http->Close();
            return nullptr;
        }
        const bool partial = (active_range > 0 && *status == 206);
        ESP_LOGI(kTag, "音频流已连接 HTTP %d (partial=%d)", *status, partial ? 1 : 0);
        return std::make_unique<HttpStreamReader>(std::move(http), partial);
    }
    error = "音频源重定向次数过多";
    return nullptr;
}

std::unique_ptr<StreamReader> EspOpenStream(const std::string& url, std::string& error) {
    return EspOpenStreamRange(url, 0, error);
}

/* 把任意采样率/声道的 PCM 使用 Q16.16 定点整数线性重采样成 codec 的输出格式后写 I2S。
 * 避免在无 FP64 硬件单元的 ESP32-S3 上运行软件双精度浮点拖慢音频输出。 */
class CodecSink : public AudioSink {
public:
    bool Open(int sample_rate, int channels) override {
        auto codec = Codec();
        if (codec == nullptr) {
            return false;
        }
        if (sample_rate <= 0 || channels <= 0) {
            return false;
        }
        in_rate_ = sample_rate;
        in_channels_ = channels;
        out_rate_ = codec->output_sample_rate() > 0 ? codec->output_sample_rate() : sample_rate;
        out_channels_ = codec->output_channels() > 0 ? codec->output_channels() : 1;
        step_q16_ = static_cast<uint32_t>((static_cast<uint64_t>(in_rate_) << 16) /
                                          static_cast<uint32_t>(out_rate_));
        if (step_q16_ == 0) {
            step_q16_ = 1u << 16;
        }
        pos_q16_ = 0;
        last_.assign(static_cast<size_t>(in_channels_), 0);
        hpf_prev_in_.assign(static_cast<size_t>(out_channels_), 0);
        hpf_prev_out_.assign(static_cast<size_t>(out_channels_), 0);
        frame_.clear();
        frame_.reserve(static_cast<size_t>(2048 * out_channels_));
        /* 输出使能与时间戳统一交给 AudioService，避免 15 秒静音定时器误判。 */
        Application::GetInstance().GetAudioService().NoteMusicOutputActivity();
        ESP_LOGI(kTag, "音乐输出 %d Hz/%dch -> codec %d Hz/%dch (Q16 step=%u)", in_rate_,
                 in_channels_, out_rate_, out_channels_, static_cast<unsigned>(step_q16_));
        return true;
    }

    int Write(const int16_t* pcm, int samples) override {
        auto codec = Codec();
        auto& audio_service = Application::GetInstance().GetAudioService();
        if (codec == nullptr || pcm == nullptr || samples <= 0) {
            return 0;
        }
        const int frames = samples / in_channels_;
        if (frames <= 0) {
            return samples;
        }
        if (DeviceBusy()) {
            /* 语音优先：假装"缓冲已满"，播放线程休眠让出 CPU */
            if (!busy_logged_) {
                ESP_LOGI(kTag, "设备正在语音交互，音乐暂缓输出");
                busy_logged_ = true;
            }
            return 0;
        }
        busy_logged_ = false;
        /* 每次写之前重新确认输出使能，并刷新 AudioService 的输出时间戳。 */
        if (!codec->output_enabled()) {
            audio_service.NoteMusicOutputActivity();
        }

        frame_.clear();
        const uint32_t limit_q16 = static_cast<uint32_t>(frames) << 16;
        uint32_t pos = pos_q16_;

        if (out_channels_ == 1 && in_channels_ == 2) {
            /* 最常见路径：44.1k/48k 立体声 MP3 -> 24k 单声道 codec（纯整数快速路径）。
             * 1) 保留 -5dB 余量（*9>>4）对齐小智 TTS 响度，防止微型 3.3V 功放/扬声器削波失真；
             * 2) 140Hz 一阶高通滤波（alpha≈247/256）滤除微型扬声器无法还原的次低频，
             *    大幅减少腔体共振与非线性谐波，让硬件 AEC 精准抵消音乐、轻松「你好小智」打断。 */
            int32_t prev_x = hpf_prev_in_[0];
            int32_t prev_y = hpf_prev_out_[0];
            while (pos < limit_q16) {
                const int i0 = static_cast<int>(pos >> 16);
                const int32_t frac = static_cast<int32_t>(pos & 0xFFFFu);
                const int32_t a =
                    (static_cast<int32_t>(pcm[i0 * 2]) + static_cast<int32_t>(pcm[i0 * 2 + 1])) >>
                    1;
                const int32_t b = (i0 + 1 < frames)
                                      ? ((static_cast<int32_t>(pcm[(i0 + 1) * 2]) +
                                          static_cast<int32_t>(pcm[(i0 + 1) * 2 + 1])) >>
                                         1)
                                      : a;
                const int32_t raw = ((a + (((b - a) * frac) >> 16)) * 9) >> 4;
                const int32_t y = raw - prev_x + ((prev_y * 247) >> 8);
                prev_x = raw;
                prev_y = std::clamp<int32_t>(y, -32768, 32767);
                frame_.push_back(static_cast<int16_t>(prev_y));
                pos += step_q16_;
            }
            hpf_prev_in_[0] = prev_x;
            hpf_prev_out_[0] = prev_y;
        } else {
            auto sample_at = [&](int frame, int channel) -> int32_t {
                if (channel >= in_channels_) {
                    return 0;
                }
                if (frame < 0) {
                    frame = 0;
                }
                if (frame >= frames) {
                    return last_[static_cast<size_t>(channel)];
                }
                return pcm[frame * in_channels_ + channel];
            };

            while (pos < limit_q16) {
                const int i0 = static_cast<int>(pos >> 16);
                const int32_t frac = static_cast<int32_t>(pos & 0xFFFFu);
                for (int ch = 0; ch < out_channels_; ++ch) {
                    int32_t value = 0;
                    if (out_channels_ >= in_channels_) {
                        const int32_t a = sample_at(i0, ch);
                        const int32_t b = sample_at(i0 + 1, ch);
                        value = a + (((b - a) * frac) >> 16);
                    } else {
                        int32_t sum = 0;
                        for (int c = 0; c < in_channels_; ++c) {
                            const int32_t a = sample_at(i0, c);
                            const int32_t b = sample_at(i0 + 1, c);
                            sum += a + (((b - a) * frac) >> 16);
                        }
                        value = sum / in_channels_;
                    }
                    const int32_t raw = (value * 9) >> 4;
                    const size_t ch_idx = static_cast<size_t>(ch);
                    const int32_t y =
                        raw - hpf_prev_in_[ch_idx] + ((hpf_prev_out_[ch_idx] * 247) >> 8);
                    hpf_prev_in_[ch_idx] = raw;
                    hpf_prev_out_[ch_idx] = std::clamp<int32_t>(y, -32768, 32767);
                    frame_.push_back(static_cast<int16_t>(hpf_prev_out_[ch_idx]));
                }
                pos += step_q16_;
            }
        }
        pos_q16_ = (pos >= limit_q16) ? (pos - limit_q16) : 0;
        for (int ch = 0; ch < in_channels_; ++ch) {
            last_[static_cast<size_t>(ch)] = pcm[(frames - 1) * in_channels_ + ch];
        }

        if (!frame_.empty()) {
            /* 收口到 AudioService：与提示音/TTS 共用 I2S 输出锁并刷新时间戳。 */
            audio_service.WriteMusicPcm(frame_);
        }
        return samples;
    }

    void Close() override {
        frame_.clear();
        last_.clear();
        auto& app = Application::GetInstance();
        if (app.GetDeviceState() == kDeviceStateIdle) {
            Board::GetInstance().SetPowerSaveLevel(PowerSaveLevel::LOW_POWER);
            /* 音乐结束后在主循环复核一次唤醒词状态，确保空闲待命下随时可唤醒。 */
            app.Schedule([]() {
                auto& application = Application::GetInstance();
                if (application.GetDeviceState() == kDeviceStateIdle &&
                    application.GetAudioService().IsAfeWakeWord() &&
                    !application.GetAudioService().IsWakeWordRunning()) {
                    ESP_LOGW(kTag, "音乐结束后唤醒未开启，自动恢复唤醒词检测");
                    application.GetAudioService().EnableWakeWordDetection(true);
                }
            });
        }
    }

    const char* Name() const override { return "codec-i2s"; }

private:
    int in_rate_ = 0;
    int in_channels_ = 0;
    int out_rate_ = 0;
    int out_channels_ = 0;
    uint32_t step_q16_ = 1u << 16;
    uint32_t pos_q16_ = 0;
    std::vector<int16_t> last_;
    std::vector<int32_t> hpf_prev_in_;
    std::vector<int32_t> hpf_prev_out_;
    std::vector<int16_t> frame_;
    bool busy_logged_ = false;
};

std::string ApiBaseFromSettings() {
    /* 纯云端 MCP 直链模式：不再写死任何局域网固定 IP，并自动清理旧版遗留的 192.168.0.77:8123。 */
    constexpr const char* kLegacyHardcodedBase = "http://192.168.0.77:8123";
    Settings settings("music", true);
    std::string base = settings.GetString("api_base", "");
    const bool valid_scheme =
        base.compare(0, 7, "http://") == 0 || base.compare(0, 8, "https://") == 0;
    if (base.empty() || !valid_scheme || base == kLegacyHardcodedBase) {
        if (!base.empty()) {
            settings.EraseKey("api_base");
        }
        return "";
    }
    return base;
}

void PersistApiBaseImpl(const std::string& url) {
    Settings settings("music", true);
    if (url.empty()) {
        settings.EraseKey("api_base");
    } else {
        settings.SetString("api_base", url);
    }
}

}  // namespace

void PersistApiBase(const std::string& url) { PersistApiBaseImpl(url); }

void InstallPlatformBackend(MusicApp& app) {
    static CodecSink sink;
    Backend backend;
    backend.get_json = EspHttpGet;
    backend.open_stream = EspOpenStream;
    backend.open_stream_range = EspOpenStreamRange;
    backend.sink = &sink;
    backend.set_volume = [](int volume) {
        auto codec = Codec();
        if (codec != nullptr) {
            codec->SetOutputVolume(std::max(0, std::min(100, volume)));
        }
    };
    backend.get_volume = []() {
        auto codec = Codec();
        return codec != nullptr ? codec->output_volume() : 0;
    };
    backend.is_voice_busy = DeviceBusy;
    backend.on_play_requested = []() { g_exit_listening_for_music.store(true); };
    app.SetBackend(backend);

    /* 语音交互（唤醒/对话/计时器或闹钟播报）期间立即关闭音乐连接释放 Wi-Fi 缓冲，
     * 完整释放 CPU、Wi-Fi 和 I2S；若小智回答完进入静默 Listening 超过 4 秒无人继续追问，
     * 自动退出聆听回到 Idle 并按断点续播音乐。
     * 一旦检测到用户开口继续说话，立刻停止该定时器，绝不因时长上限截断用户长句。 */
    static bool s_state_listener_registered = false;
    static esp_timer_handle_t s_resume_listen_timer = nullptr;
    static std::atomic<int> s_silent_listen_ticks{0};
    static std::atomic<int> s_voice_listen_ticks{0};
    if (!s_state_listener_registered) {
        s_state_listener_registered = true;
        esp_timer_create_args_t timer_args = {
            .callback =
                [](void*) {
                    Application::GetInstance().Schedule([]() {
                        auto& application = Application::GetInstance();
                        auto& music_app = MusicApp::Get();
                        if (application.GetDeviceState() != kDeviceStateListening ||
                            !music_app.HasVoiceResumePending()) {
                            if (s_resume_listen_timer != nullptr) {
                                esp_timer_stop(s_resume_listen_timer);
                            }
                            s_silent_listen_ticks.store(0);
                            s_voice_listen_ticks.store(0);
                            return;
                        }
                        if (!application.GetAudioService().IsPlaybackIdle()) {
                            s_silent_listen_ticks.store(0);
                            return;
                        }
                        if (application.GetAudioService().IsVoiceDetected()) {
                            s_silent_listen_ticks.store(0);
                            const int voice_ticks = s_voice_listen_ticks.fetch_add(1) + 1;
                            if (voice_ticks >= 2) {
                                // 检测到用户已开口追问/讲述（>=1秒），停止自动退出定时器，
                                // 交由正常语音对话自然结束，避免截断长句。
                                if (s_resume_listen_timer != nullptr) {
                                    esp_timer_stop(s_resume_listen_timer);
                                }
                                s_voice_listen_ticks.store(0);
                                ESP_LOGI(
                                    kTag,
                                    "检测到用户正在说话，取消自动退出聆听，等待本轮对话自然结束");
                            }
                            return;
                        }
                        const int silent = s_silent_listen_ticks.fetch_add(1) + 1;
                        if (silent >= 8) {
                            if (s_resume_listen_timer != nullptr) {
                                esp_timer_stop(s_resume_listen_timer);
                            }
                            s_silent_listen_ticks.store(0);
                            s_voice_listen_ticks.store(0);
                            ESP_LOGI(kTag, "小智回复结束且连续静默 %d.%ds，自动结束聆听并续播音乐",
                                     silent / 2, (silent % 2) * 5);
                            application.ToggleChatState();
                        }
                    });
                },
            .arg = nullptr,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "music_resume_listen",
            .skip_unhandled_events = true,
        };
        esp_timer_create(&timer_args, &s_resume_listen_timer);

        Application::GetInstance().RegisterStateChangeCallback([](DeviceState previous_state,
                                                                  DeviceState new_state) {
            auto& music_app = MusicApp::Get();
            if (s_resume_listen_timer != nullptr && new_state != kDeviceStateListening) {
                esp_timer_stop(s_resume_listen_timer);
                s_silent_listen_ticks.store(0);
                s_voice_listen_ticks.store(0);
            }
            if (new_state == kDeviceStateWifiConfiguring || new_state == kDeviceStateUpgrading ||
                new_state == kDeviceStateActivating || new_state == kDeviceStateFatalError) {
                const auto st = music_app.status();
                if (st == Status::kPlaying || st == Status::kBuffering || st == Status::kPaused) {
                    ESP_LOGI(kTag, "设备进入系统态(%d)，停止音乐播放", static_cast<int>(new_state));
                    music_app.Stop();
                }
                return;
            }
            if (previous_state == kDeviceStateIdle &&
                (new_state == kDeviceStateConnecting || new_state == kDeviceStateListening ||
                 new_state == kDeviceStateSpeaking || new_state == kDeviceStateNotifying)) {
                music_app.SuspendForVoice();
            } else if (previous_state == kDeviceStateSpeaking &&
                       new_state == kDeviceStateListening && music_app.HasVoiceResumePending()) {
                // 小智已回复完毕并切入待听：每 500ms 检查一次，若连续静默 4 秒无追问则自动退出
                // 聆听并续播；一旦检测到用户持续开口说话（>=1秒），立即取消定时器绝不截断长句。
                s_silent_listen_ticks.store(0);
                s_voice_listen_ticks.store(0);
                if (s_resume_listen_timer != nullptr) {
                    esp_timer_stop(s_resume_listen_timer);
                    esp_timer_start_periodic(s_resume_listen_timer, 500000);
                }
            } else if (new_state == kDeviceStateIdle && (previous_state == kDeviceStateConnecting ||
                                                         previous_state == kDeviceStateListening ||
                                                         previous_state == kDeviceStateSpeaking ||
                                                         previous_state == kDeviceStateNotifying)) {
                music_app.ResumeAfterVoice();
            }
        });
    }

    const std::string base = ApiBaseFromSettings();
    if (!base.empty()) {
        app.SetApiBase(base);
        ESP_LOGI(kTag, "使用自定义音乐接口地址: %s", base.c_str());
    } else {
        app.SetApiBase("");
        ESP_LOGI(kTag, "云端 MCP 直链播放模式（无局域网固定 IP）");
    }
}

}  // namespace music

#endif  // ESP_PLATFORM
