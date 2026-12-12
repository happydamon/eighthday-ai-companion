/* 纸感票据风 6 套主题管理与 ESP32 NVS 持久化实现。 */
#include "ui_theme.h"

#include <esp_log.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <mutex>

#ifdef ESP_PLATFORM
#include <esp_err.h>
#include <nvs.h>
#endif

namespace ui_theme {
namespace {

constexpr const char* kTag = "UiTheme";
constexpr const char* kNvsNamespace = "ui_cfg";
constexpr const char* kNvsThemeKey = "theme_idx";

constexpr Palette kPalettes[kThemeCount] = {
    /* 0: 鼠尾草浅绿（默认） */
    {
        "鼠尾草浅绿", "清新护眼 · 北欧极简", false, /* is_dark */
        0xB2D0C0,                                   /* bg_top */
        0xF4F8F5,                                   /* bg_bottom */
        0xFFFFFF,                                   /* bg_card */
        0x2B3630,                                   /* text_statusbar */
        0x2B3630,                                   /* text_primary */
        0x6E7D75,                                   /* text_secondary */
        0x9BA9A1,                                   /* text_muted */
        0x539B79,                                   /* accent */
        0x438466,                                   /* accent_deep */
        0xE5F3EC,                                   /* accent_soft */
        0xC2DFD0,                                   /* accent_border */
        0xDCE5DF,                                   /* border_card */
        0xCBD8D0,                                   /* border_strong */
        0xD5E0D9,                                   /* border_dashed */
        0xEFF5F1,                                   /* bg_card_inset */
        0xEBF2F6,                                   /* bg_card_cool */
    },
    /* 1: 晨曦蜜桃杏 */
    {
        "晨曦蜜桃杏", "温柔治愈 · 暖橘纸感", false, /* is_dark */
        0xF2B99E,                                   /* bg_top */
        0xFAF6F0,                                   /* bg_bottom */
        0xFFFFFF,                                   /* bg_card */
        0x3A322C,                                   /* text_statusbar */
        0x3A322C,                                   /* text_primary */
        0x8C7F75,                                   /* text_secondary */
        0xB3A59B,                                   /* text_muted */
        0xE87A50,                                   /* accent */
        0xCE643C,                                   /* accent_deep */
        0xFDEEE7,                                   /* accent_soft */
        0xF3C7B5,                                   /* accent_border */
        0xEAE2D9,                                   /* border_card */
        0xDDD2C6,                                   /* border_strong */
        0xE2D7CC,                                   /* border_dashed */
        0xF5EFE8,                                   /* bg_card_inset */
        0xF7EFEA,                                   /* bg_card_cool */
    },
    /* 2: 奶油暖阳黄 */
    {
        "奶油暖阳黄", "明亮轻快 · 蜂蜜暖阳", false, /* is_dark */
        0xF4D799,                                   /* bg_top */
        0xFBF8F1,                                   /* bg_bottom */
        0xFFFFFF,                                   /* bg_card */
        0x3B3426,                                   /* text_statusbar */
        0x3B3426,                                   /* text_primary */
        0x8E836E,                                   /* text_secondary */
        0xB4A995,                                   /* text_muted */
        0xE59A38,                                   /* accent */
        0xCA8225,                                   /* accent_deep */
        0xFCF3E3,                                   /* accent_soft */
        0xF2D3A4,                                   /* accent_border */
        0xECE5D5,                                   /* border_card */
        0xDFD6C2,                                   /* border_strong */
        0xE4DBC7,                                   /* border_dashed */
        0xF6F1E5,                                   /* bg_card_inset */
        0xF7F2E6,                                   /* bg_card_cool */
    },
    /* 3: 柔雾晴空蓝 */
    {
        "柔雾晴空蓝", "干净通透 · 清爽解压", false, /* is_dark */
        0xB4D2EC,                                   /* bg_top */
        0xF4F7FB,                                   /* bg_bottom */
        0xFFFFFF,                                   /* bg_card */
        0x27323D,                                   /* text_statusbar */
        0x27323D,                                   /* text_primary */
        0x6D7C8B,                                   /* text_secondary */
        0x9AA8B6,                                   /* text_muted */
        0x4A90D9,                                   /* accent */
        0x3879BF,                                   /* accent_deep */
        0xE8F2FC,                                   /* accent_soft */
        0xBFD7F0,                                   /* accent_border */
        0xDAE3ED,                                   /* border_card */
        0xC7D4E3,                                   /* border_strong */
        0xCFDCE9,                                   /* border_dashed */
        0xEDF2F8,                                   /* bg_card_inset */
        0xE9F1F9,                                   /* bg_card_cool */
    },
    /* 4: 极简高级灰 */
    {
        "极简高级灰", "深灰顶韵 · 极简商务", false, /* is_dark */
        0x4A4E57,                                   /* bg_top */
        0xF2F3F5,                                   /* bg_bottom */
        0xFFFFFF,                                   /* bg_card */
        0xFFFFFF,                                   /* text_statusbar（顶部深灰配白字） */
        0x1F2328,                                   /* text_primary */
        0x7A808A,                                   /* text_secondary */
        0xA0A6B0,                                   /* text_muted */
        0x3B82F6,                                   /* accent */
        0x2563EB,                                   /* accent_deep */
        0xEBF3FE,                                   /* accent_soft */
        0xBFDBFE,                                   /* accent_border */
        0xE2E5E9,                                   /* border_card */
        0xCFD4DC,                                   /* border_strong */
        0xE2E5E9,                                   /* border_dashed */
        0xF3F4F6,                                   /* bg_card_inset */
        0xEEF2F6,                                   /* bg_card_cool */
    },
    /* 5: 暗黑活力橙 */
    {
        "暗黑活力橙", "深邃暗黑 · 活力橙光", true, /* is_dark */
        0x000000,                                  /* bg_top */
        0x0A0A0C,                                  /* bg_bottom */
        0x161618,                                  /* bg_card */
        0xFFFFFF,                                  /* text_statusbar */
        0xFFFFFF,                                  /* text_primary */
        0x8E8E93,                                  /* text_secondary */
        0x636366,                                  /* text_muted */
        0xFF5500,                                  /* accent */
        0xCC4400,                                  /* accent_deep */
        0x2B1910,                                  /* accent_soft */
        0x662B0E,                                  /* accent_border */
        0x26262A,                                  /* border_card */
        0x38383E,                                  /* border_strong */
        0x26262A,                                  /* border_dashed */
        0x1E1E22,                                  /* bg_card_inset */
        0x1C1C20,                                  /* bg_card_cool */
    },
};

std::atomic<int> g_current_index{0};
bool g_initialized = false;
#ifdef ESP_PLATFORM
std::mutex g_nvs_mutex;
#endif

/* 8×8 Bayer 有序抖动矩阵（64 级亚像素抖动，将 RGB565 16 位渐变平滑到接近 24 位无色带质感） */
constexpr uint8_t kBayer8[8][8] = {
    {0, 32, 8, 40, 2, 34, 10, 42},  {48, 16, 56, 24, 50, 18, 58, 26},
    {12, 44, 4, 36, 14, 46, 6, 38}, {60, 28, 52, 20, 62, 30, 54, 22},
    {3, 35, 11, 43, 1, 33, 9, 41},  {51, 19, 59, 27, 49, 17, 57, 25},
    {15, 47, 7, 39, 13, 45, 5, 37}, {63, 31, 55, 23, 61, 29, 53, 21},
};

constexpr int kBgTileW = 8;
constexpr int kBgTileH = kScreenH;
alignas(4) uint16_t g_bg_tile_pixels[kBgTileW * kBgTileH] = {};
lv_image_dsc_t g_bg_tile_dsc{};
int g_bg_tile_theme = -1;

/* 匹配 HTML 原型 0%→26%→52%→72%→100% 的缓出渐变曲线，全屏无折点 */
float GradientT(int screen_y) {
    if (screen_y <= 0) {
        return 0.0f;
    }
    if (screen_y >= kScreenH) {
        return 1.0f;
    }
    const float u = static_cast<float>(screen_y) / static_cast<float>(kScreenH);
    const float inv = 1.0f - u;
    return 1.0f - inv * inv;
}

void RebuildBackgroundTile() {
    const int cur = g_current_index.load(std::memory_order_acquire);
    if (g_bg_tile_theme == cur && g_bg_tile_dsc.data != nullptr) {
        return;
    }
    g_bg_tile_theme = cur;
    const Palette& p = kPalettes[cur];

    const float r1 = static_cast<float>((p.bg_top >> 16) & 0xFFu);
    const float g1 = static_cast<float>((p.bg_top >> 8) & 0xFFu);
    const float b1 = static_cast<float>(p.bg_top & 0xFFu);
    const float r2 = static_cast<float>((p.bg_bottom >> 16) & 0xFFu);
    const float g2 = static_cast<float>((p.bg_bottom >> 8) & 0xFFu);
    const float b2 = static_cast<float>(p.bg_bottom & 0xFFu);

    for (int y = 0; y < kBgTileH; ++y) {
        const float t = GradientT(y);
        const float rf = (r1 + (r2 - r1) * t) * (31.0f / 255.0f);
        const float gf = (g1 + (g2 - g1) * t) * (63.0f / 255.0f);
        const float bf = (b1 + (b2 - b1) * t) * (31.0f / 255.0f);
        uint16_t* row = g_bg_tile_pixels + y * kBgTileW;
        const uint8_t* bayer_row = kBayer8[y & 7];
        for (int x = 0; x < kBgTileW; ++x) {
            const float d = (static_cast<float>(bayer_row[x]) + 0.5f) * (1.0f / 64.0f);
            const int r5 = std::clamp(static_cast<int>(rf + d), 0, 31);
            const int g6 = std::clamp(static_cast<int>(gf + d), 0, 63);
            const int b5 = std::clamp(static_cast<int>(bf + d), 0, 31);
            row[x] = static_cast<uint16_t>((r5 << 11) | (g6 << 5) | b5);
        }
    }

    g_bg_tile_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    g_bg_tile_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    g_bg_tile_dsc.header.flags = 0;
    g_bg_tile_dsc.header.w = kBgTileW;
    g_bg_tile_dsc.header.h = kBgTileH;
    g_bg_tile_dsc.header.stride = kBgTileW * sizeof(uint16_t);
    g_bg_tile_dsc.header.reserved_2 = 0;
    g_bg_tile_dsc.data_size = sizeof(g_bg_tile_pixels);
    g_bg_tile_dsc.data = reinterpret_cast<const uint8_t*>(g_bg_tile_pixels);
}

int NormalizeIndex(int index) {
    if (index < 0 || index >= kThemeCount) {
        return 0;
    }
    return index;
}

#ifdef ESP_PLATFORM
/* 清理旧版固件遗留在 16KB NVS 分区中的 hanzi_online 笔顺缓存（曾占满全部 378 条 NVS
 * 槽位，导致主题、闹钟等任何新配置均因 ESP_ERR_NVS_NOT_ENOUGH_SPACE 无法落盘）。
 * 仅删除旧缓存命名空间内的条目，绝不影响 Wi-Fi、设备 UUID、闹钟、音量等用户数据。 */
void PurgeLegacyHanziOnlineNvs() {
    nvs_handle_t ro = 0;
    if (nvs_open("hanzi_online", NVS_READONLY, &ro) != ESP_OK) {
        return;
    }
    size_t used_entries = 0;
    nvs_get_used_entry_count(ro, &used_entries);
    nvs_close(ro);
    if (used_entries == 0) {
        return;
    }
    nvs_handle_t rw = 0;
    if (nvs_open("hanzi_online", NVS_READWRITE, &rw) == ESP_OK) {
        esp_err_t err = nvs_erase_all(rw);
        if (err == ESP_OK) {
            err = nvs_commit(rw);
        }
        nvs_close(rw);
        ESP_LOGW(kTag, "Purged legacy hanzi_online NVS cache (%u entries, err=%s)",
                 static_cast<unsigned>(used_entries), esp_err_to_name(err));
    }
}
#endif

}  // namespace

void Initialize() {
    if (g_initialized) {
        return;
    }
    g_initialized = true;
#ifdef ESP_PLATFORM
    PurgeLegacyHanziOnlineNvs();
    nvs_stats_t stats{};
    if (nvs_get_stats(nullptr, &stats) == ESP_OK) {
        ESP_LOGI(kTag, "NVS stats: used=%u free=%u total=%u ns=%u",
                 static_cast<unsigned>(stats.used_entries),
                 static_cast<unsigned>(stats.free_entries),
                 static_cast<unsigned>(stats.total_entries),
                 static_cast<unsigned>(stats.namespace_count));
    }
    nvs_handle_t handle = 0;
    esp_err_t err = nvs_open(kNvsNamespace, NVS_READONLY, &handle);
    if (err == ESP_OK) {
        int32_t saved = 0;
        err = nvs_get_i32(handle, kNvsThemeKey, &saved);
        nvs_close(handle);
        if (err == ESP_OK && saved >= 0 && saved < kThemeCount) {
            g_current_index.store(static_cast<int>(saved), std::memory_order_release);
        } else {
            g_current_index.store(0, std::memory_order_release);
            ESP_LOGI(kTag, "NVS(%s/%s) missing or out of range (err=%s, val=%ld), fallback to 0",
                     kNvsNamespace, kNvsThemeKey, esp_err_to_name(err), static_cast<long>(saved));
        }
    } else {
        g_current_index.store(0, std::memory_order_release);
        ESP_LOGI(kTag, "NVS(%s) not ready (%s), fallback to default theme 0", kNvsNamespace,
                 esp_err_to_name(err));
    }
#else
    if (const char* env = std::getenv("XZS_THEME"); env != nullptr && env[0] != '\0') {
        g_current_index.store(NormalizeIndex(std::atoi(env)), std::memory_order_release);
    } else {
        g_current_index.store(0, std::memory_order_release);
    }
#endif
    RebuildBackgroundTile();
    const int cur = g_current_index.load(std::memory_order_acquire);
    ESP_LOGI(kTag, "UI theme initialized: [%d] %s", cur, kPalettes[cur].name);
}

int CurrentIndex() { return g_current_index.load(std::memory_order_acquire); }

ThemeId CurrentId() { return static_cast<ThemeId>(CurrentIndex()); }

const Palette& Current() { return kPalettes[CurrentIndex()]; }

const Palette& PaletteAt(int index) { return kPalettes[NormalizeIndex(index)]; }

const char* CurrentName() { return kPalettes[CurrentIndex()].name; }

const char* NameAt(int index) { return kPalettes[NormalizeIndex(index)].name; }

bool SetTheme(int index, bool persist) {
    const int next = NormalizeIndex(index);
    const int prev = g_current_index.exchange(next, std::memory_order_acq_rel);
    const bool changed = (next != prev);
#ifdef ESP_PLATFORM
    if (persist) {
        std::lock_guard<std::mutex> lock(g_nvs_mutex);
        nvs_handle_t handle = 0;
        esp_err_t err = nvs_open(kNvsNamespace, NVS_READWRITE, &handle);
        if (err == ESP_OK) {
            err = nvs_set_i32(handle, kNvsThemeKey, static_cast<int32_t>(next));
            if (err == ESP_OK) {
                err = nvs_commit(handle);
            }
            nvs_close(handle);
            if (err != ESP_OK) {
                ESP_LOGW(kTag, "NVS save (%s/%s=%d) failed: %s", kNvsNamespace, kNvsThemeKey, next,
                         esp_err_to_name(err));
            } else {
                ESP_LOGI(kTag, "NVS committed (%s/%s=%d)", kNvsNamespace, kNvsThemeKey, next);
            }
        } else {
            ESP_LOGW(kTag, "nvs_open(%s, RW) failed: %s", kNvsNamespace, esp_err_to_name(err));
        }
    }
#else
    (void)persist;
#endif
    if (changed) {
        /* 仅在 LVGL 线程调用 BackgroundImage() 时重建抖动平铺图，避免跨线程写入像素缓冲。 */
        ESP_LOGI(kTag, "UI theme switched -> [%d] %s", next, kPalettes[next].name);
    }
    return changed;
}

int CycleTheme() {
    const int next = (CurrentIndex() + 1) % kThemeCount;
    SetTheme(next, true);
    return next;
}

const lv_image_dsc_t* BackgroundImage() {
    RebuildBackgroundTile();
    return &g_bg_tile_dsc;
}

lv_color_t NotchAtY(int screen_y) {
    const Palette& p = kPalettes[CurrentIndex()];
    const float t = GradientT(screen_y);
    const float r1 = static_cast<float>((p.bg_top >> 16) & 0xFFu);
    const float g1 = static_cast<float>((p.bg_top >> 8) & 0xFFu);
    const float b1 = static_cast<float>(p.bg_top & 0xFFu);
    const float r2 = static_cast<float>((p.bg_bottom >> 16) & 0xFFu);
    const float g2 = static_cast<float>((p.bg_bottom >> 8) & 0xFFu);
    const float b2 = static_cast<float>(p.bg_bottom & 0xFFu);

    const int r = std::clamp(static_cast<int>(r1 + (r2 - r1) * t + 0.5f), 0, 255);
    const int g = std::clamp(static_cast<int>(g1 + (g2 - g1) * t + 0.5f), 0, 255);
    const int b = std::clamp(static_cast<int>(b1 + (b2 - b1) * t + 0.5f), 0, 255);
    const uint32_t hex = (static_cast<uint32_t>(r) << 16) | (static_cast<uint32_t>(g) << 8) |
                         static_cast<uint32_t>(b);
    return lv_color_hex(hex);
}

}  // namespace ui_theme
