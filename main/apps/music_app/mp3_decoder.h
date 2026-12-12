/* MP3 解码封装（minimp3，CC0）。
 *
 * 参考实现用的是 esp-libhelix（chmorgan/esp-libhelix-mp3 组件），这里换成
 * 单头文件 minimp3：纯 C、无平台依赖，固件与 PC 模拟器共用同一份解码器，
 * 也不需要额外拉取组件，行为一致便于对拍。
 */
#ifndef MUSIC_MP3_DECODER_H
#define MUSIC_MP3_DECODER_H

#include <cstddef>
#include <cstdint>

#include "minimp3.h"

namespace music {

class Mp3Decoder {
public:
    Mp3Decoder() = default;
    ~Mp3Decoder();

    Mp3Decoder(const Mp3Decoder&) = delete;
    Mp3Decoder& operator=(const Mp3Decoder&) = delete;

    bool Open();
    void Close();
    bool opened() const { return decoder_ != nullptr; }

    /* 输入任意字节切片，输出一帧 PCM（交错）。
     * max_per_channel 为 out 能容纳的每声道采样数。
     * 返回每声道采样数（0 表示本帧被跳过或数据不足）；consumed 返回已消费字节数。 */
    int Decode(const uint8_t* data, size_t size, int16_t* out, int max_per_channel,
               size_t& consumed);

    int sample_rate() const { return info_.hz; }
    int channels() const { return info_.channels; }
    int bitrate_kbps() const { return info_.bitrate_kbps; }

    /* 单声道/双声道每帧最大采样数（MPEG1 layer3 为 1152） */
    static constexpr int kMaxSamplesPerFrame = 1152;

private:
    mp3dec_t* decoder_ = nullptr;
    mp3dec_frame_info_t info_{};
};

}  // namespace music

#endif  // MUSIC_MP3_DECODER_H
