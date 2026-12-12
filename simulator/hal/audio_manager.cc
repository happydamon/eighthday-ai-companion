#include "audio_manager.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>

#include "sim_log.h"

#ifndef SIM_ASSET_DIR
#define SIM_ASSET_DIR "assets"
#endif

namespace {
constexpr int kOutFreq = 48000;
constexpr int kOutChannels = 2;
/* 音乐流最多预缓冲 400ms：太小易爆音，太大暂停/切歌有延迟。 */
constexpr int kMusicMaxBufferedMs = 400;
}  // namespace

AudioManager& AudioManager::Get() {
    static AudioManager instance;
    return instance;
}

bool AudioManager::Initialize() {
    if (device_ != 0) {
        return true;
    }
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        last_error_ = std::string("SDL_InitSubSystem(AUDIO) 失败: ") + SDL_GetError();
        SimLog::Add(last_error_);
        return false;
    }

    SDL_AudioSpec want{};
    want.freq = kOutFreq;
    want.format = AUDIO_S16SYS;
    want.channels = kOutChannels;
    want.samples = 1024;
    want.callback = &AudioManager::AudioCallback;
    want.userdata = this;

    SDL_AudioSpec have{};
    device_ = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
    if (device_ == 0) {
        // 部分设备只接受 44.1kHz：允许改频率，其余保持 S16 / 立体声
        device_ = SDL_OpenAudioDevice(nullptr, 0, &want, &have,
                                      SDL_AUDIO_ALLOW_FREQUENCY_CHANGE);
        if (device_ == 0) {
            last_error_ = std::string("打开扬声器失败: ") + SDL_GetError();
            SimLog::Add(last_error_);
            return false;
        }
        SimLog::Add("扬声器采样率被系统改为 " + std::to_string(have.freq) + " Hz，已启用转换");
    }

    spec_ = have;
    mix_scratch_.assign(static_cast<std::size_t>(spec_.samples > 0 ? spec_.samples : 1024) *
                            static_cast<std::size_t>(spec_.channels > 0 ? spec_.channels : 2),
                        0);
    SDL_PauseAudioDevice(device_, 0);
    SimLog::Add("扬声器就绪：" + OutputDescription());
    return true;
}

void AudioManager::Shutdown() {
    if (device_ != 0) {
        SDL_LockAudioDevice(device_);
        voices_.clear();
        if (music_stream_ != nullptr) {
            SDL_FreeAudioStream(music_stream_);
            music_stream_ = nullptr;
        }
        SDL_UnlockAudioDevice(device_);
        SDL_CloseAudioDevice(device_);
        device_ = 0;
    }
}

std::string AudioManager::OutputDescription() const {
    if (device_ == 0) {
        return "未初始化";
    }
    char buffer[96];
    std::snprintf(buffer, sizeof(buffer), "%d Hz / %d ch", spec_.freq, spec_.channels);
    return buffer;
}

void AudioManager::AudioCallback(void* userdata, Uint8* stream, int len) {
    auto* self = static_cast<AudioManager*>(userdata);
    std::memset(stream, 0, len);
    const int channels = self->spec_.channels > 0 ? self->spec_.channels : 1;
    const int frames = len / (static_cast<int>(sizeof(int16_t)) * channels);
    self->MixLocked(reinterpret_cast<int16_t*>(stream), frames);
}

void AudioManager::MixLocked(int16_t* out, int frames) {
    if (frames <= 0) {
        return;
    }
    const int channels = spec_.channels > 0 ? spec_.channels : 1;
    const float master = muted_ ? 0.0f : static_cast<float>(volume_) / 100.0f;

    /* 音乐流：SDL_AudioStream 已转换到设备格式，这里只做音量与混音。 */
    if (music_stream_ != nullptr && master > 0.0f) {
        const int frame_bytes = static_cast<int>(sizeof(int16_t)) * channels;
        const int want = std::min(frames * frame_bytes, SDL_AudioStreamAvailable(music_stream_));
        if (want > 0 && static_cast<std::size_t>(want) <=
                            mix_scratch_.size() * sizeof(int16_t)) {
            const int got = SDL_AudioStreamGet(music_stream_,
                                               reinterpret_cast<Uint8*>(mix_scratch_.data()),
                                               want);
            if (got > 0) {
                const int samples = got / static_cast<int>(sizeof(int16_t));
                for (int i = 0; i < samples; ++i) {
                    const int mixed = static_cast<int>(out[i]) +
                                      static_cast<int>(mix_scratch_[static_cast<std::size_t>(i)] *
                                                       master);
                    out[i] = static_cast<int16_t>(std::clamp(mixed, -32768, 32767));
                }
            }
        }
    }

    for (auto it = voices_.begin(); it != voices_.end();) {
        Voice& voice = *it;
        const std::size_t total_frames = voice.pcm.size() / static_cast<std::size_t>(channels);
        const std::size_t played_frames = voice.pos / static_cast<std::size_t>(channels);
        if (played_frames >= total_frames) {
            it = voices_.erase(it);
            continue;
        }
        const std::size_t remaining = total_frames - played_frames;
        const std::size_t n =
            std::min<std::size_t>(remaining, static_cast<std::size_t>(frames));
        const std::size_t samples = n * static_cast<std::size_t>(channels);

        if (master > 0.0f) {
            for (std::size_t i = 0; i < samples; ++i) {
                const int mixed =
                    static_cast<int>(out[i]) + static_cast<int>(voice.pcm[voice.pos + i] * master);
                out[i] = static_cast<int16_t>(std::clamp(mixed, -32768, 32767));
            }
        }
        voice.pos += samples;
        if (voice.pos >= voice.pcm.size()) {
            it = voices_.erase(it);
        } else {
            ++it;
        }
    }
}

bool AudioManager::ResolvePath(const std::string& path, std::string& out) const {
    if (path.empty()) {
        return false;
    }
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path candidate(path);
    if (candidate.is_absolute()) {
        if (fs::exists(candidate, ec)) {
            out = candidate.string();
            return true;
        }
        return false;
    }
    const std::string dirs[] = {"", "assets/", "../assets/", "../../assets/",
                                std::string(SIM_ASSET_DIR) + "/"};
    for (const auto& dir : dirs) {
        const fs::path full = fs::path(dir) / candidate;
        if (fs::exists(full, ec)) {
            out = full.string();
            return true;
        }
    }
    return false;
}

bool AudioManager::DecodeWav(const std::string& path, std::vector<int16_t>& out) {
    SDL_AudioSpec wav{};
    Uint8* buffer = nullptr;
    Uint32 length = 0;
    if (SDL_LoadWAV(path.c_str(), &wav, &buffer, &length) == nullptr) {
        last_error_ = std::string("加载 WAV 失败: ") + path + " (" + SDL_GetError() + ")";
        return false;
    }

    SDL_AudioCVT cvt{};
    if (SDL_BuildAudioCVT(&cvt, wav.format, wav.channels, wav.freq, spec_.format, spec_.channels,
                          spec_.freq) < 0) {
        last_error_ = std::string("构建 WAV 转换器失败: ") + SDL_GetError();
        SDL_FreeWAV(buffer);
        return false;
    }

    out.clear();
    if (!cvt.needed && wav.format == AUDIO_S16SYS) {
        const std::size_t samples = length / sizeof(int16_t);
        out.assign(reinterpret_cast<int16_t*>(buffer), reinterpret_cast<int16_t*>(buffer) + samples);
    } else {
        cvt.len = static_cast<int>(length);
        cvt.buf = static_cast<Uint8*>(SDL_malloc(static_cast<std::size_t>(length) * cvt.len_mult));
        if (cvt.buf == nullptr) {
            last_error_ = "WAV 转换缓冲区分配失败";
            SDL_FreeWAV(buffer);
            return false;
        }
        std::memcpy(cvt.buf, buffer, length);
        if (SDL_ConvertAudio(&cvt) != 0) {
            last_error_ = std::string("WAV 转换失败: ") + SDL_GetError();
            SDL_free(cvt.buf);
            SDL_FreeWAV(buffer);
            return false;
        }
        const std::size_t samples = static_cast<std::size_t>(cvt.len_cvt) / sizeof(int16_t);
        out.assign(reinterpret_cast<int16_t*>(cvt.buf), reinterpret_cast<int16_t*>(cvt.buf) + samples);
        SDL_free(cvt.buf);
    }
    SDL_FreeWAV(buffer);

    if (out.empty()) {
        last_error_ = "WAV 解码结果为空: " + path;
        return false;
    }
    return true;
}

bool AudioManager::PlaySound(const std::string& path) {
    if (device_ == 0 && !Initialize()) {
        return false;
    }
    std::string resolved;
    if (!ResolvePath(path, resolved)) {
        last_error_ = "找不到音频文件: " + path;
        SimLog::Add(last_error_);
        return false;
    }
    std::vector<int16_t> pcm;
    if (!DecodeWav(resolved, pcm)) {
        SimLog::Add(last_error_);
        return false;
    }

    SDL_LockAudioDevice(device_);
    voices_.push_back(Voice{std::move(pcm), 0});
    SDL_UnlockAudioDevice(device_);
    SimLog::Add("播放提示音: " + resolved);
    return true;
}

void AudioManager::SetVolume(int percent) {
    const int clamped = std::clamp(percent, 0, 100);
    if (device_ != 0) {
        SDL_LockAudioDevice(device_);
    }
    volume_ = clamped;
    if (device_ != 0) {
        SDL_UnlockAudioDevice(device_);
    }
}

int AudioManager::Volume() const {
    if (device_ != 0) {
        SDL_LockAudioDevice(device_);
    }
    const int value = volume_;
    if (device_ != 0) {
        SDL_UnlockAudioDevice(device_);
    }
    return value;
}

void AudioManager::SetMuted(bool muted) {
    if (device_ != 0) {
        SDL_LockAudioDevice(device_);
    }
    muted_ = muted;
    if (device_ != 0) {
        SDL_UnlockAudioDevice(device_);
    }
}

bool AudioManager::Muted() const {
    if (device_ != 0) {
        SDL_LockAudioDevice(device_);
    }
    const bool value = muted_;
    if (device_ != 0) {
        SDL_UnlockAudioDevice(device_);
    }
    return value;
}

void AudioManager::SetPaused(bool paused) {
    if (device_ == 0) {
        return;
    }
    SDL_PauseAudioDevice(device_, paused ? 1 : 0);
    paused_ = paused;
}

bool AudioManager::Paused() const { return paused_; }

void AudioManager::StopAll() {
    if (device_ != 0) {
        SDL_LockAudioDevice(device_);
    }
    voices_.clear();
    if (device_ != 0) {
        SDL_UnlockAudioDevice(device_);
    }
}

int AudioManager::ActiveVoices() const {
    if (device_ != 0) {
        SDL_LockAudioDevice(device_);
    }
    const int count = static_cast<int>(voices_.size());
    if (device_ != 0) {
        SDL_UnlockAudioDevice(device_);
    }
    return count;
}

/* ---------------- 音乐流 ---------------- */

bool AudioManager::OpenMusicStream(int sample_rate, int channels) {
    if (device_ == 0 && !Initialize()) {
        return false;
    }
    if (sample_rate <= 0 || channels <= 0) {
        last_error_ = "音乐流参数非法";
        return false;
    }
    SDL_LockAudioDevice(device_);
    if (music_stream_ != nullptr) {
        SDL_FreeAudioStream(music_stream_);
        music_stream_ = nullptr;
    }
    music_stream_ = SDL_NewAudioStream(AUDIO_S16SYS, static_cast<Uint8>(channels), sample_rate,
                                       spec_.format, static_cast<Uint8>(spec_.channels),
                                       spec_.freq);
    const bool ok = music_stream_ != nullptr;
    music_in_rate_ = sample_rate;
    music_in_channels_ = channels;
    SDL_UnlockAudioDevice(device_);

    if (!ok) {
        last_error_ = std::string("创建音乐流失败: ") + SDL_GetError();
        SimLog::Add(last_error_);
        return false;
    }
    char buffer[128];
    std::snprintf(buffer, sizeof(buffer), "音乐流已打开：%d Hz/%dch -> %s", sample_rate, channels,
                  OutputDescription().c_str());
    SimLog::Add(buffer);
    return true;
}

int AudioManager::PushMusicPcm(const int16_t* pcm, int samples) {
    if (device_ == 0 || music_stream_ == nullptr || pcm == nullptr || samples <= 0) {
        return 0;
    }
    int consumed = 0;
    SDL_LockAudioDevice(device_);
    const int channels = music_in_channels_ > 0 ? music_in_channels_ : 1;
    const int rate = music_in_rate_ > 0 ? music_in_rate_ : kOutFreq;
    const int buffered_frames = SDL_AudioStreamAvailable(music_stream_) /
                                (static_cast<int>(sizeof(int16_t)) *
                                 (spec_.channels > 0 ? spec_.channels : 1));
    const int buffered_ms = buffered_frames * 1000 / (spec_.freq > 0 ? spec_.freq : kOutFreq);
    if (buffered_ms < kMusicMaxBufferedMs) {
        if (SDL_AudioStreamPut(music_stream_, pcm,
                               samples * static_cast<int>(sizeof(int16_t))) == 0) {
            consumed = samples;
        }
    }
    SDL_UnlockAudioDevice(device_);
    (void)channels;
    (void)rate;
    return consumed;
}

void AudioManager::CloseMusicStream() {
    if (device_ == 0) {
        return;
    }
    SDL_LockAudioDevice(device_);
    if (music_stream_ != nullptr) {
        SDL_FreeAudioStream(music_stream_);
        music_stream_ = nullptr;
        SimLog::Add("音乐流已关闭");
    }
    SDL_UnlockAudioDevice(device_);
}

int AudioManager::MusicBufferedMs() const {
    if (device_ == 0 || music_stream_ == nullptr) {
        return 0;
    }
    SDL_LockAudioDevice(device_);
    const int frame_bytes = static_cast<int>(sizeof(int16_t)) *
                            (spec_.channels > 0 ? spec_.channels : 1);
    const int frames = SDL_AudioStreamAvailable(music_stream_) / frame_bytes;
    SDL_UnlockAudioDevice(device_);
    return frames * 1000 / (spec_.freq > 0 ? spec_.freq : kOutFreq);
}

bool AudioManager::MusicStreamOpen() const { return music_stream_ != nullptr; }
