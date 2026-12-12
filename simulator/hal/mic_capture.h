/**
 * PC 端麦克风采集（SDL2 Audio Capture）。
 *
 * 第一版：按住说话（press-to-talk）。采到的 PCM 暂存在本地缓冲区，
 * 供后续阶段做 Opus 编码上行；本阶段只做真实采集 + 电平显示。
 */
#ifndef SIM_MIC_CAPTURE_H
#define SIM_MIC_CAPTURE_H

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include <SDL.h>

class MicCapture {
public:
    static MicCapture& Get();

    bool Initialize();
    void Shutdown();

    // 设备枚举（每次调用刷新一次）
    void RefreshDevices();
    int DeviceCount() const;
    std::string DeviceName(int index) const;
    int CurrentDevice() const;
    bool SelectDevice(int index);
    bool NextDevice();
    bool PrevDevice();

    // 按住说话
    bool Start();
    void Stop();
    bool IsCapturing() const { return capturing_.load(); }

    // 0..100 的瞬时电平（带衰减），用于波形/电平条
    int Level() const { return level_.load(); }
    int CapturedMs() const;
    int SampleRate() const { return spec_.freq; }
    std::string DeviceSpec() const;

    // 取走本次采集的 PCM（交错、S16）。阶段 3 用于 Opus 编码。
    std::vector<int16_t> TakePcm();

    const std::string& LastError() const { return last_error_; }

    static void AudioCallback(void* userdata, Uint8* stream, int len);

private:
    MicCapture() = default;
    MicCapture(const MicCapture&) = delete;
    MicCapture& operator=(const MicCapture&) = delete;

    bool OpenDevice();
    void CloseDevice();

    SDL_AudioDeviceID device_ = 0;
    SDL_AudioSpec spec_{};
    std::vector<std::string> devices_;
    int preferred_device_ = -1;

    mutable std::mutex mutex_;
    std::vector<int16_t> pcm_;

    std::atomic<bool> capturing_{false};
    std::atomic<int> level_{0};
    std::string last_error_;
};

#endif  // SIM_MIC_CAPTURE_H
