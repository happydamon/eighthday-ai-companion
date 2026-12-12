/**
 * 模拟器侧音乐平台后端（阶段 5）：
 *   - HTTP：WinHTTP（net/http_client，支持流式读取）
 *   - 输出：SDL2（hal/audio_manager 的音乐流）
 *
 * 与固件走同一份业务核心 main/apps/music_app/music_app.cc，
 * 只有这一层是平台相关的。
 */
#include "music_app.h"

#include <cstdlib>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "audio_manager.h"
#include "net/http_client.h"
#include "sim_log.h"

namespace {

const std::vector<std::pair<std::string, std::string>>& JsonHeaders() {
    static const std::vector<std::pair<std::string, std::string>> headers = {
        {"User-Agent", "xiaozhi-sim/1.0"}, {"Accept", "application/json"}};
    return headers;
}

bool SimHttpGet(const std::string& url, std::string& body, std::string& error) {
    const HttpResult result = HttpGet(url, JsonHeaders());
    if (!result.error.empty()) {
        error = result.error;
        return false;
    }
    if (result.status < 200 || result.status >= 300) {
        error = "音乐服务返回 HTTP " + std::to_string(result.status);
        return false;
    }
    if (result.body.empty()) {
        error = "音乐服务响应为空";
        return false;
    }
    body = result.body;
    return true;
}

class SimStreamReader : public music::StreamReader {
public:
    explicit SimStreamReader(std::unique_ptr<HttpStreamReader> inner) : inner_(std::move(inner)) {}

    int Read(uint8_t* buffer, int size) override {
        if (inner_ == nullptr) {
            return 0;
        }
        return inner_->Read(reinterpret_cast<char*>(buffer), static_cast<size_t>(size));
    }

    void Close() override { inner_.reset(); }

private:
    std::unique_ptr<HttpStreamReader> inner_;
};

std::unique_ptr<music::StreamReader> SimOpenStream(const std::string& url, std::string& error) {
    static const std::vector<std::pair<std::string, std::string>> headers = {
        {"User-Agent", "xiaozhi-sim/1.0"}, {"Accept", "*/*"}};
    std::string open_error;
    auto inner = HttpOpenStream(url, headers, open_error);
    if (inner == nullptr) {
        error = open_error;
        return nullptr;
    }
    return std::make_unique<SimStreamReader>(std::move(inner));
}

class SdlSink : public music::AudioSink {
public:
    bool Open(int sample_rate, int channels) override {
        return AudioManager::Get().OpenMusicStream(sample_rate, channels);
    }

    int Write(const int16_t* pcm, int samples) override {
        return AudioManager::Get().PushMusicPcm(pcm, samples);
    }

    void Close() override { AudioManager::Get().CloseMusicStream(); }

    const char* Name() const override { return "sdl2"; }
};

}  // namespace

namespace music {

/* PC 端不持久化（模拟器每次启动都从环境变量/默认值读） */
void PersistApiBase(const std::string& url) {
    SimLog::Add("音乐服务地址已设置（模拟器不持久化）：" + url);
}

void InstallPlatformBackend(MusicApp& app) {
    static SdlSink sink;
    Backend backend;
    backend.get_json = SimHttpGet;
    backend.open_stream = SimOpenStream;
    backend.sink = &sink;
    backend.set_volume = [](int volume) { AudioManager::Get().SetVolume(volume); };
    backend.get_volume = []() { return AudioManager::Get().Volume(); };
    app.SetBackend(backend);

    /* 音乐服务地址：XZS_MUSIC_API 覆盖默认值 */
    const char* api = std::getenv("XZS_MUSIC_API");
    if (api != nullptr && api[0] != '\0') {
        app.SetApiBase(api);
        SimLog::Add(std::string("音乐服务地址（XZS_MUSIC_API）：") + api);
    } else {
        SimLog::Add("音乐服务地址（默认）：" + app.ApiBase());
    }
}

}  // namespace music
