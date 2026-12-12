/**
 * PC 端 esp_log.h 兼容头（仅 C++ 源码使用）。
 * 让 main/apps/** 页面源码无需修改即可在 PC 上编译。
 */
#ifndef SIM_COMPAT_ESP_LOG_H
#define SIM_COMPAT_ESP_LOG_H

#include <cstdio>

namespace simlog {

template <typename... Args>
inline void write(const char* level, const char* tag, const char* fmt, Args... args) {
    std::fprintf(stderr, "[%s] %s: ", level, tag);
    std::fprintf(stderr, fmt, args...);
    std::fputc('\n', stderr);
}

}  // namespace simlog

#define ESP_LOGE(tag, ...) ::simlog::write("E", tag, __VA_ARGS__)
#define ESP_LOGW(tag, ...) ::simlog::write("W", tag, __VA_ARGS__)
#define ESP_LOGI(tag, ...) ::simlog::write("I", tag, __VA_ARGS__)
#define ESP_LOGD(tag, ...) ::simlog::write("D", tag, __VA_ARGS__)
#define ESP_LOGV(tag, ...) ::simlog::write("V", tag, __VA_ARGS__)

#endif /* SIM_COMPAT_ESP_LOG_H */
