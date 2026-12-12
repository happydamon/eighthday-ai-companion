/**
 * PC 端 esp_err.h 兼容头。
 * 仅提供模拟器用到的最小符号；语义与 ESP-IDF 保持一致。
 */
#ifndef SIM_COMPAT_ESP_ERR_H
#define SIM_COMPAT_ESP_ERR_H

#ifdef __cplusplus
extern "C" {
#endif

typedef int esp_err_t;

#define ESP_OK 0
#define ESP_FAIL (-1)
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_INVALID_STATE 0x103
#define ESP_ERR_INVALID_SIZE 0x104
#define ESP_ERR_NOT_FOUND 0x105
#define ESP_ERR_NO_MEM 0x101

#ifdef __cplusplus
}
#endif

#include <cstdio>

#define ESP_ERROR_CHECK(x)                                                     \
    do {                                                                       \
        esp_err_t err_rc_ = (x);                                               \
        if (err_rc_ != ESP_OK) {                                               \
            std::fprintf(stderr, "[E] ESP_ERROR_CHECK failed: %s:%d (%s) = %d\n", \
                         __FILE__, __LINE__, #x, (int)err_rc_);                \
        }                                                                      \
    } while (0)

#endif /* SIM_COMPAT_ESP_ERR_H */
