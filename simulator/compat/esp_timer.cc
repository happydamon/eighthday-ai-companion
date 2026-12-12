#include "esp_timer.h"

#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>

/*
 * PC 端 esp_timer 兼容实现：
 *   - 每个 timer 一个后台线程，用 condition_variable 等待到点；
 *   - 回调不持锁执行，因此回调里调用 esp_timer_stop() 不会死锁；
 *   - 时间基准与 ESP-IDF 一致：自启动起的微秒数。
 */

struct esp_timer_impl {
    esp_timer_cb_t callback = nullptr;
    void* arg = nullptr;
    char name[32] = {0};

    std::thread thread;
    std::mutex mutex;
    std::condition_variable cv;

    bool running = false;
    bool periodic = false;
    bool quit = false;
    uint64_t period_us = 0;
    std::chrono::steady_clock::time_point deadline;
};

namespace {

std::int64_t NowUs() {
    static const auto kStart = std::chrono::steady_clock::now();
    const auto delta = std::chrono::steady_clock::now() - kStart;
    return std::chrono::duration_cast<std::chrono::microseconds>(delta).count();
}

void TimerThread(esp_timer_impl* timer) {
    std::unique_lock<std::mutex> lock(timer->mutex);
    while (!timer->quit) {
        if (!timer->running) {
            timer->cv.wait(lock);
            continue;
        }

        const auto now = std::chrono::steady_clock::now();
        if (now < timer->deadline) {
            timer->cv.wait_until(lock, timer->deadline);
            continue;
        }

        const esp_timer_cb_t callback = timer->callback;
        void* const arg = timer->arg;
        if (timer->periodic) {
            timer->deadline += std::chrono::microseconds(timer->period_us);
            if (timer->deadline <= now) {
                timer->deadline = now + std::chrono::microseconds(timer->period_us);
            }
        } else {
            timer->running = false;
        }

        lock.unlock();
        if (callback != nullptr) {
            callback(arg);
        }
        lock.lock();
    }
}

}  // namespace

extern "C" {

int64_t esp_timer_get_time(void) { return NowUs(); }

esp_err_t esp_timer_create(const esp_timer_create_args_t* args, esp_timer_handle_t* out_handle) {
    if (args == nullptr || out_handle == nullptr || args->callback == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }
    auto* timer = new esp_timer_impl();
    timer->callback = args->callback;
    timer->arg = args->arg;
    if (args->name != nullptr) {
        std::strncpy(timer->name, args->name, sizeof(timer->name) - 1);
    }
    timer->thread = std::thread(TimerThread, timer);
    *out_handle = timer;
    return ESP_OK;
}

esp_err_t esp_timer_start_once(esp_timer_handle_t handle, uint64_t timeout_us) {
    if (handle == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }
    std::lock_guard<std::mutex> lock(handle->mutex);
    if (handle->quit) {
        return ESP_ERR_INVALID_STATE;
    }
    handle->periodic = false;
    handle->period_us = timeout_us;
    handle->deadline = std::chrono::steady_clock::now() + std::chrono::microseconds(timeout_us);
    handle->running = true;
    handle->cv.notify_all();
    return ESP_OK;
}

esp_err_t esp_timer_start_periodic(esp_timer_handle_t handle, uint64_t period_us) {
    if (handle == nullptr || period_us == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    std::lock_guard<std::mutex> lock(handle->mutex);
    if (handle->quit) {
        return ESP_ERR_INVALID_STATE;
    }
    handle->periodic = true;
    handle->period_us = period_us;
    handle->deadline = std::chrono::steady_clock::now() + std::chrono::microseconds(period_us);
    handle->running = true;
    handle->cv.notify_all();
    return ESP_OK;
}

esp_err_t esp_timer_stop(esp_timer_handle_t handle) {
    if (handle == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }
    std::lock_guard<std::mutex> lock(handle->mutex);
    if (!handle->running) {
        return ESP_ERR_INVALID_STATE;
    }
    handle->running = false;
    handle->cv.notify_all();
    return ESP_OK;
}

esp_err_t esp_timer_delete(esp_timer_handle_t handle) {
    if (handle == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }
    {
        std::lock_guard<std::mutex> lock(handle->mutex);
        handle->quit = true;
        handle->running = false;
    }
    handle->cv.notify_all();
    if (handle->thread.joinable()) {
        handle->thread.join();
    }
    delete handle;
    return ESP_OK;
}

bool esp_timer_is_active(esp_timer_handle_t handle) {
    if (handle == nullptr) {
        return false;
    }
    std::lock_guard<std::mutex> lock(handle->mutex);
    return handle->running;
}

}  // extern "C"
