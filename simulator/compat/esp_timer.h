/**
 * PC 端 esp_timer.h 兼容头。
 *
 * 只为模拟器里共用的业务代码（如 timer_app）提供 esp_timer 的最小实现：
 * create / start_once / start_periodic / stop / delete / get_time。
 *
 * 注意：回调在独立的定时线程中执行，**不允许在回调里直接操作 LVGL**，
 * 需要操作 UI 时应投递到主循环（模拟器用 lv_async_call 或状态标记）。
 */
#ifndef SIM_COMPAT_ESP_TIMER_H
#define SIM_COMPAT_ESP_TIMER_H

#include <cstdint>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct esp_timer_impl* esp_timer_handle_t;
typedef void (*esp_timer_cb_t)(void* arg);

typedef enum {
    ESP_TIMER_TASK = 0,
    ESP_TIMER_ISR = 1,
} esp_timer_dispatch_t;

typedef struct {
    esp_timer_cb_t callback;
    void* arg;
    esp_timer_dispatch_t dispatch_method;
    const char* name;
    bool skip_unhandled_events;
} esp_timer_create_args_t;

/* 微秒级单调时钟（自程序启动） */
int64_t esp_timer_get_time(void);

esp_err_t esp_timer_create(const esp_timer_create_args_t* args, esp_timer_handle_t* out_handle);
esp_err_t esp_timer_start_once(esp_timer_handle_t handle, uint64_t timeout_us);
esp_err_t esp_timer_start_periodic(esp_timer_handle_t handle, uint64_t period_us);
esp_err_t esp_timer_stop(esp_timer_handle_t handle);
esp_err_t esp_timer_delete(esp_timer_handle_t handle);
bool esp_timer_is_active(esp_timer_handle_t handle);

#ifdef __cplusplus
}
#endif

#endif /* SIM_COMPAT_ESP_TIMER_H */
