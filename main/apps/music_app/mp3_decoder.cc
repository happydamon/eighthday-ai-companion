#include "mp3_decoder.h"

#include <cstdlib>

#include <esp_log.h>
#ifdef ESP_PLATFORM
#include <esp_heap_caps.h>
#endif

namespace music {
namespace {
constexpr const char* kTag = "Mp3Decoder";
}  // namespace

Mp3Decoder::~Mp3Decoder() { Close(); }

bool Mp3Decoder::Open() {
    if (decoder_ != nullptr) {
        return true;
    }
    /* mp3dec_t（约 6.6KB）优先放内部 SRAM，避免与 AFE/LVGL 争抢 32KB L1 数据缓存导致 MP3 解码卡顿。
     */
#ifdef ESP_PLATFORM
    decoder_ = static_cast<mp3dec_t*>(
        heap_caps_malloc(sizeof(mp3dec_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (decoder_ == nullptr) {
        decoder_ = static_cast<mp3dec_t*>(malloc(sizeof(mp3dec_t)));
    }
#else
    decoder_ = static_cast<mp3dec_t*>(malloc(sizeof(mp3dec_t)));
#endif
    if (decoder_ == nullptr) {
        ESP_LOGE(kTag, "分配解码器失败");
        return false;
    }
    mp3dec_init(decoder_);
    info_ = mp3dec_frame_info_t{};
    return true;
}

void Mp3Decoder::Close() {
    if (decoder_ != nullptr) {
#ifdef ESP_PLATFORM
        heap_caps_free(decoder_);
#else
        free(decoder_);
#endif
        decoder_ = nullptr;
    }
}

int Mp3Decoder::Decode(const uint8_t* data, size_t size, int16_t* out, int max_per_channel,
                       size_t& consumed) {
    consumed = 0;
    if (decoder_ == nullptr || data == nullptr || size == 0 || out == nullptr) {
        return 0;
    }
    /* minimp3 需要至少 4 字节同步头 + 帧头才有意义 */
    if (size < 4) {
        return 0;
    }
    const int samples = mp3dec_decode_frame(decoder_, data, static_cast<int>(size), out, &info_);
    consumed = static_cast<size_t>(info_.frame_bytes);
    if (samples <= 0) {
        /* 跳过的 ID3/坏帧：consumed>0 时由调用方丢掉这些字节继续；consumed==0 表示要更多数据 */
        return 0;
    }
    if (samples > max_per_channel) {
        ESP_LOGW(kTag, "解码帧过大（%d > %d），丢弃", samples, max_per_channel);
        return 0;
    }
    return samples;
}

}  // namespace music
