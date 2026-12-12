/**
 * PC 端 esp_lvgl_port.h 兼容头（仅 C++ 源码使用）。
 * 模拟器为单线程（主循环 + SDL 事件在同一线程），锁为空实现即可。
 * 与 ESP 端 esp_lvgl_port 的递归锁语义兼容。
 */
#ifndef SIM_COMPAT_ESP_LVGL_PORT_H
#define SIM_COMPAT_ESP_LVGL_PORT_H

#include <cstdint>

static inline bool lvgl_port_lock(uint32_t timeout_ms) {
    (void)timeout_ms;
    return true;
}

static inline void lvgl_port_unlock(void) {}

#endif /* SIM_COMPAT_ESP_LVGL_PORT_H */
