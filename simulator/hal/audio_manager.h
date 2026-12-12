/**
 * PC 端统一音频管理（SDL2 输出）。
 *
 * 职责：
 *   - 打开默认扬声器，固定输出格式（S16 / 48kHz / 立体声，必要时按设备实际格式转换）；
 *   - 本地音效（WAV）加载、混音、并发播放；
 *   - 总音量 / 静音 / 全局暂停；
 *   - 失败一律返回 false 并记录 last_error_，绝不用空实现冒充成功。
 *
 * 线程模型：
 *   - SDL 音频回调线程负责混音；对 voices_/音量的读写统一通过 SDL_LockAudioDevice 保护。
 *   - 回调中不调用任何会阻塞的接口。
 */
#ifndef SIM_AUDIO_MANAGER_H
#define SIM_AUDIO_MANAGER_H

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include <SDL.h>

class AudioManager {
public:
    static AudioManager& Get();

    bool Initialize();
    void Shutdown();

    // 播放本地 WAV（支持相对 assets/ 目录或绝对路径）。可叠加混音。
    bool PlaySound(const std::string& path);

    // ---- 音乐流（边解码边输出，阶段 5） ----
    // 打开一路流式音源：SDL_AudioStream 负责采样率/声道转换到设备格式。
    bool OpenMusicStream(int sample_rate, int channels);
    // 推入交错 PCM（samples 为交错采样数）。返回已消费采样数，0 表示缓冲已满（背压）。
    int PushMusicPcm(const int16_t* pcm, int samples);
    void CloseMusicStream();
    int MusicBufferedMs() const;
    bool MusicStreamOpen() const;

    void SetVolume(int percent);  // 0..100
    int Volume() const;
    void SetMuted(bool muted);
    bool Muted() const;

    void SetPaused(bool paused);
    bool Paused() const;

    void StopAll();

    bool IsReady() const { return device_ != 0; }
    int ActiveVoices() const;
    const std::string& LastError() const { return last_error_; }
    std::string OutputDescription() const;

private:
    AudioManager() = default;
    AudioManager(const AudioManager&) = delete;
    AudioManager& operator=(const AudioManager&) = delete;

    struct Voice {
        std::vector<int16_t> pcm;  // 已转换为输出格式的交错采样
        std::size_t pos = 0;
    };

    static void AudioCallback(void* userdata, Uint8* stream, int len);
    void MixLocked(int16_t* out, int frames);
    bool ResolvePath(const std::string& path, std::string& out) const;
    bool DecodeWav(const std::string& path, std::vector<int16_t>& out);

    SDL_AudioDeviceID device_ = 0;
    SDL_AudioSpec spec_{};
    std::vector<Voice> voices_;
    int volume_ = 80;
    bool muted_ = false;
    bool paused_ = false;
    std::string last_error_;

    SDL_AudioStream* music_stream_ = nullptr;
    int music_in_rate_ = 0;
    int music_in_channels_ = 0;
    std::vector<int16_t> mix_scratch_;  // 回调内复用，避免实时线程里分配内存
};

#endif  // SIM_AUDIO_MANAGER_H
