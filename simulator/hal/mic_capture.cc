#include "mic_capture.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "sim_log.h"

namespace {
constexpr int kCaptureFreq = 16000;       // 小智协议上行采样率
constexpr int kMaxCaptureSeconds = 15;    // 本地缓冲上限，防止无限增长
}  // namespace

MicCapture& MicCapture::Get() {
    static MicCapture instance;
    return instance;
}

bool MicCapture::Initialize() {
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        last_error_ = std::string("SDL_InitSubSystem(AUDIO) 失败: ") + SDL_GetError();
        SimLog::Add(last_error_);
        return false;
    }
    RefreshDevices();
    if (devices_.empty()) {
        last_error_ = "未检测到麦克风设备";
        SimLog::Add(last_error_);
        return false;
    }
    if (preferred_device_ < 0) {
        preferred_device_ = 0;
    }
    SimLog::Add("麦克风设备数量: " + std::to_string(devices_.size()));
    return true;
}

void MicCapture::Shutdown() {
    Stop();
    CloseDevice();
}

void MicCapture::RefreshDevices() {
    devices_.clear();
    const int count = SDL_GetNumAudioDevices(1);
    for (int i = 0; i < count; ++i) {
        const char* name = SDL_GetAudioDeviceName(i, 1);
        devices_.push_back(name != nullptr ? name : "(未命名设备)");
    }
    if (preferred_device_ >= static_cast<int>(devices_.size())) {
        preferred_device_ = devices_.empty() ? -1 : 0;
    }
}

int MicCapture::DeviceCount() const { return static_cast<int>(devices_.size()); }

std::string MicCapture::DeviceName(int index) const {
    if (index < 0 || index >= static_cast<int>(devices_.size())) {
        return "(无设备)";
    }
    return devices_[index];
}

int MicCapture::CurrentDevice() const { return preferred_device_; }

bool MicCapture::SelectDevice(int index) {
    if (index < 0 || index >= static_cast<int>(devices_.size())) {
        return false;
    }
    preferred_device_ = index;
    SimLog::Add("选择麦克风: " + devices_[index]);
    if (IsCapturing()) {
        Stop();
        return Start();
    }
    return true;
}

bool MicCapture::NextDevice() {
    if (devices_.empty()) {
        return false;
    }
    return SelectDevice((preferred_device_ + 1) % static_cast<int>(devices_.size()));
}

bool MicCapture::PrevDevice() {
    if (devices_.empty()) {
        return false;
    }
    const int count = static_cast<int>(devices_.size());
    return SelectDevice((preferred_device_ - 1 + count) % count);
}

bool MicCapture::OpenDevice() {
    if (device_ != 0) {
        return true;
    }
    SDL_AudioSpec want{};
    want.freq = kCaptureFreq;
    want.format = AUDIO_S16SYS;
    want.channels = 1;
    want.samples = 512;
    want.callback = &MicCapture::AudioCallback;
    want.userdata = this;

    const char* name = nullptr;
    if (preferred_device_ >= 0 && preferred_device_ < static_cast<int>(devices_.size())) {
        name = devices_[preferred_device_].c_str();
    }

    SDL_AudioSpec have{};
    device_ = SDL_OpenAudioDevice(name, 1, &want, &have, 0);
    if (device_ == 0) {
        device_ = SDL_OpenAudioDevice(name, 1, &want, &have,
                                      SDL_AUDIO_ALLOW_FREQUENCY_CHANGE);
        if (device_ == 0) {
            last_error_ = std::string("打开麦克风失败: ") + SDL_GetError();
            SimLog::Add(last_error_);
            return false;
        }
        SimLog::Add("麦克风采样率被系统改为 " + std::to_string(have.freq) +
                    " Hz（上行阶段需要重采样）");
    }
    spec_ = have;
    return true;
}

void MicCapture::CloseDevice() {
    if (device_ != 0) {
        SDL_CloseAudioDevice(device_);
        device_ = 0;
    }
}

bool MicCapture::Start() {
    if (IsCapturing()) {
        return true;
    }
    if (devices_.empty()) {
        RefreshDevices();
    }
    if (!OpenDevice()) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        pcm_.clear();
    }
    level_.store(0);
    capturing_.store(true);
    SDL_PauseAudioDevice(device_, 0);
    SimLog::Add("开始录音，设备: " + DeviceSpec());
    return true;
}

void MicCapture::Stop() {
    if (device_ == 0) {
        capturing_.store(false);
        return;
    }
    SDL_PauseAudioDevice(device_, 1);
    capturing_.store(false);
    level_.store(0);
    SimLog::Add("停止录音，时长 " + std::to_string(CapturedMs()) + " ms");
}

void MicCapture::AudioCallback(void* userdata, Uint8* stream, int len) {
    auto* self = static_cast<MicCapture*>(userdata);
    const int samples = len / static_cast<int>(sizeof(int16_t));
    if (samples <= 0) {
        return;
    }
    const auto* input = reinterpret_cast<const int16_t*>(stream);

    double sum = 0.0;
    for (int i = 0; i < samples; ++i) {
        const double value = static_cast<double>(input[i]);
        sum += value * value;
    }
    const double rms = std::sqrt(sum / samples) / 32768.0;
    const int instant = static_cast<int>(std::clamp(rms * 400.0, 0.0, 100.0));
    const int previous = self->level_.load();
    const int smoothed = std::max(instant, static_cast<int>(previous * 0.75));
    self->level_.store(std::min(100, smoothed));

    std::lock_guard<std::mutex> lock(self->mutex_);
    const int channels = std::max(1, static_cast<int>(self->spec_.channels));
    const std::size_t limit = static_cast<std::size_t>(self->spec_.freq) * kMaxCaptureSeconds *
                              static_cast<std::size_t>(channels);
    if (self->pcm_.size() >= limit) {
        return;
    }
    self->pcm_.insert(self->pcm_.end(), input, input + samples);
}

int MicCapture::CapturedMs() const {
    std::lock_guard<std::mutex> lock(mutex_);
    const int channels = std::max(1, static_cast<int>(spec_.channels));
    if (spec_.freq <= 0) {
        return 0;
    }
    return static_cast<int>(pcm_.size() / static_cast<std::size_t>(channels) * 1000 /
                            static_cast<std::size_t>(spec_.freq));
}

std::string MicCapture::DeviceSpec() const {
    char buffer[128];
    std::snprintf(buffer, sizeof(buffer), "%s (%d Hz / %d ch, %d ms)",
                  DeviceName(preferred_device_).c_str(), spec_.freq, spec_.channels, CapturedMs());
    return buffer;
}

std::vector<int16_t> MicCapture::TakePcm() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<int16_t> result;
    result.swap(pcm_);
    return result;
}
