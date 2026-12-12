#include "app_ui.h"

#include "alarm_app.h"
#include "hanzi_canvas.h"
#include "hanzi_data.h"
#include "hanzi_dict.h"
#include "hanzi_lesson.h"
#include "material_symbols.h"
#include "music_app.h"
#include "timer_app.h"
#include "ui_manager.h"
#include "weather_app.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <esp_log.h>
#include <lvgl.h>

#ifdef ESP_PLATFORM
#include <esp_heap_caps.h>
#include <cbin_font.h>

#include "application.h"
#include "assets.h"
#include "assets/lang_config.h"
#include "backlight.h"
#include "board.h"
#include "display.h"
#include "lvgl_font.h"
#include "settings.h"
#include "wifi_manager.h"
#else
#include "net/xz_client.h"
#endif

extern "C" {
LV_FONT_DECLARE(font_material_symbols_30_4);
#ifdef ESP_PLATFORM
LV_FONT_DECLARE(BUILTIN_TEXT_FONT);
LV_FONT_DECLARE(font_noto_sans_basic_16_4);
#endif
}

/*
 * 480×480 圆角 AMOLED（2.16" CO5300，DISPLAY_CORNER_INSET = 48）桌面智能设备 UI。
 *
 * 设计与性能原则：
 *   1. 安全区域：顶部状态栏（y=0..40）左右各内缩 48px；底部操作区左右内缩 32~36px
 *      且采用大圆角胶囊，完全避开 48px 物理圆角裁切。
 *   2. 零昂贵软阴影：CONFIG_LV_DRAW_SW_SHADOW_CACHE_SIZE=0 时软件模糊阴影严重拖慢
 *      QSPI 刷新，卡片统一采用暖色层叠底 + 1px 柔和描边，兼顾精致感与高帧率。
 *   3. 零 UAF 弹层：所有弹层（闹钟编辑、天气选城、音乐搜索/软键盘、音量调节、
 *      重配网确认、全局响铃提醒）均为预建隐藏复用，绝不在点击回调中同步删除祖先对象。
 *   4. 零无效重绘：状态栏、时钟、AI 状态、计时器、天气、音乐、汉字均按差异或 revision
 *      增量更新；页面隐藏时暂停呼吸动画与笔顺定时器。
 */
namespace {

constexpr const char* kTag = "AppUi";

/* ---------------- 线程安全本地时间 ---------------- */
bool LocalTimeNow(struct tm& out) {
    const time_t now = std::time(nullptr);
#ifdef _WIN32
    return localtime_s(&out, &now) == 0;
#else
    return localtime_r(&now, &out) != nullptr;
#endif
}

/* 仅当文案变化时更新 label，避免无意义重排与重绘。 */
void SetLabelIfChanged(lv_obj_t* label, const char* text) {
    if (label == nullptr || !lv_obj_is_valid(label) || text == nullptr) {
        return;
    }
    const char* cur = lv_label_get_text(label);
    if (cur != nullptr && std::strcmp(cur, text) == 0) {
        return;
    }
    lv_label_set_text(label, text);
}

/* ---------------- 生命周期页面包装 ---------------- */
class LifecyclePage : public UiPage {
public:
    LifecyclePage(std::string id, std::string title, std::function<void(lv_obj_t*)> create_fn,
                  std::function<void()> on_show, std::function<void()> on_hide)
        : id_(std::move(id)),
          title_(std::move(title)),
          create_fn_(std::move(create_fn)),
          on_show_(std::move(on_show)),
          on_hide_(std::move(on_hide)) {}

    const char* Id() const override { return id_.c_str(); }
    const char* Title() const override { return title_.c_str(); }
    void Create(lv_obj_t* parent) override {
        if (create_fn_) {
            create_fn_(parent);
        }
    }
    void OnShow() override {
        if (on_show_) {
            on_show_();
        }
    }
    void OnHide() override {
        if (on_hide_) {
            on_hide_();
        }
    }

private:
    std::string id_;
    std::string title_;
    std::function<void(lv_obj_t*)> create_fn_;
    std::function<void()> on_show_;
    std::function<void()> on_hide_;
};

/* ---------------- 视觉变量（温馨现代桌面浅色主题） ---------------- */
#define C_BG lv_color_hex(0xFBF2E8)      /* 屏幕暖米白底 */
#define C_SURFACE lv_color_hex(0xFFFBF5) /* 卡片纯暖白 */
#define C_SOFTBG lv_color_hex(0xF4E9DC)  /* 次级底 */
#define C_LINE lv_color_hex(0xE6D9C9)    /* 卡片描边 */
#define C_TEXT lv_color_hex(0x3F352E)    /* 正文深褐 */
#define C_SOFT lv_color_hex(0x2F2722)    /* 标题重褐 */
#define C_MUTED lv_color_hex(0x84766A)   /* 次要说明 */
#define C_DIM lv_color_hex(0xB9ACA0)     /* 占位/禁用 */
#define C_GREEN lv_color_hex(0x5E9377)   /* 鼠尾草绿（AI/成功） */
#define C_BLUE lv_color_hex(0x5D88A0)    /* 雾蓝（天气） */
#define C_YELLOW lv_color_hex(0xC9924A)  /* 焦糖黄（闹钟） */
#define C_PURPLE lv_color_hex(0x8E7394)  /* 淡紫（音乐） */
#define C_ROSE lv_color_hex(0xBC737A)    /* 豆沙红（学写字） */
#define C_SALMON lv_color_hex(0xC96F55)  /* 陶土橘（主按钮/计时） */
#define C_DANGER lv_color_hex(0xD25949)  /* 警示/录音中 */
#define C_WHITE lv_color_hex(0xFFFFFF)
#define C_TRACK lv_color_hex(0xE3D9CE) /* 进度槽/开关关 */
#define C_PAPER lv_color_hex(0xFFFDF9) /* 写字纸底 */

#define C_GREEN_SOFT lv_color_hex(0xE8F3EC)
#define C_CLAY_SOFT lv_color_hex(0xF9EAE3)
#define C_BLUE_SOFT lv_color_hex(0xE8F1F6)
#define C_LILAC_SOFT lv_color_hex(0xF1ECF5)
#define C_CARAMEL_SOFT lv_color_hex(0xF9EFE0)
#define C_ROSE_SOFT lv_color_hex(0xF7ECEE)
#define C_SLATE_SOFT lv_color_hex(0xEFEAE4)

/* ---------------- 字体系统 ---------------- */
const lv_font_t* g_font = nullptr;
const lv_font_t* g_font_lg = nullptr;
const lv_font_t* g_font_sm = nullptr;
AppUi::FontResolver g_font_resolver = nullptr;

#ifdef ESP_PLATFORM
lv_font_t* g_ui_body_font = nullptr;
std::shared_ptr<LvglFont> g_ui_title_font;

void InitUiFonts() {
    void* asset_ptr = nullptr;
    size_t asset_size = 0;
    if (Assets::GetInstance().GetAssetData("font_noto_sans_common_16_4.bin", asset_ptr,
                                           asset_size) &&
        asset_ptr != nullptr && asset_size > 0) {
        auto* copy = static_cast<uint8_t*>(
            heap_caps_aligned_alloc(16, asset_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (copy == nullptr) {
            copy = static_cast<uint8_t*>(heap_caps_aligned_alloc(16, asset_size, MALLOC_CAP_8BIT));
        }
        if (copy != nullptr) {
            std::memcpy(copy, asset_ptr, asset_size);
            g_ui_body_font = cbin_font_create(copy);
            if (g_ui_body_font == nullptr) {
                heap_caps_free(copy);
                ESP_LOGW(kTag, "16px 全量字库解析失败，回退内置子集字库");
            }
        } else {
            ESP_LOGW(kTag, "字库缓冲分配失败，直接引用 assets 映射");
            g_ui_body_font = cbin_font_create(static_cast<uint8_t*>(asset_ptr));
        }
    } else {
        ESP_LOGW(kTag, "assets 中缺少 font_noto_sans_common_16_4.bin，回退内置子集字库");
    }
    ESP_LOGI(kTag, "ui body font=%p psram_free=%u", static_cast<void*>(g_ui_body_font),
             heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

/* 标题字体延迟解析：等待 Assets::Apply() 注入全量 30px 主题字体后再锁定缓存，
 * 避免在 SetupUI 早期把仅含 300 字的 BUILTIN_TEXT_FONT 锁死为标题字体。 */
const lv_font_t* TitleFont() {
    if (g_ui_title_font == nullptr) {
        Display* display = Board::GetInstance().GetDisplay();
        if (display != nullptr) {
            Theme* theme = display->GetTheme();
            if (theme != nullptr) {
                auto tf = theme->GetTextFont();
                if (tf != nullptr && tf->font() != nullptr && tf->font() != &BUILTIN_TEXT_FONT) {
                    g_ui_title_font = std::move(tf);
                }
            }
        }
    }
    if (g_ui_title_font != nullptr && g_ui_title_font->font() != nullptr) {
        return g_ui_title_font->font();
    }
    /* 若全量 30px 尚未就绪，使用 16px 全量字库或内置 30px 兜底（防止中文标题丢字） */
    return &BUILTIN_TEXT_FONT;
}
#endif

const lv_font_t* Body() {
#ifdef ESP_PLATFORM
    return &BUILTIN_TEXT_FONT;
#else
    return g_font != nullptr ? g_font : &lv_font_montserrat_14;
#endif
}

enum class TextSize { kSmall, kBody, kTitle };

const lv_font_t* TextFont(TextSize size) {
#ifdef ESP_PLATFORM
    switch (size) {
        case TextSize::kTitle:
            return TitleFont();
        case TextSize::kSmall:
        case TextSize::kBody:
        default:
            return g_ui_body_font != nullptr ? g_ui_body_font : &font_noto_sans_basic_16_4;
    }
#else
    (void)size;
    return Body();
#endif
}

int TextScale(TextSize size) {
#ifdef ESP_PLATFORM
    (void)size;
    return 256;
#else
    switch (size) {
        case TextSize::kTitle:
            return 222; /* 26px 视觉 */
        case TextSize::kBody:
            return 145; /* 17px 视觉 */
        case TextSize::kSmall:
        default:
            return 128; /* 15px 视觉 */
    }
#endif
}

const lv_font_t* ResolveRealFont(const lv_font_t* base, int scale) {
    if (g_font_resolver == nullptr || base != Body()) {
        return nullptr;
    }
    const int px = (scale * 30 + 128) / 256;
    if (px < 6 || px > 120) {
        return nullptr;
    }
    return g_font_resolver(px);
}

/* ---------------- 基础轻量组件（无软件模糊阴影） ---------------- */
void Reset(lv_obj_t* o) {
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_pad_all(o, 0, 0);
}

void EnableClick(lv_obj_t* o, lv_event_cb_t cb = nullptr, void* user = nullptr) {
    lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
    /* 按下态轻反馈（不创建图层、不改阴影） */
    lv_obj_set_style_bg_opa(o, LV_OPA_80, LV_STATE_PRESSED);
    if (cb != nullptr) {
        lv_obj_add_event_cb(o, cb, LV_EVENT_CLICKED, user);
    }
}

lv_obj_t* MakeRect(lv_obj_t* parent, int w, int h, lv_color_t color, int radius,
                   lv_opa_t opa = LV_OPA_COVER) {
    lv_obj_t* o = lv_obj_create(parent);
    Reset(o);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_radius(o, radius, 0);
    lv_obj_set_style_bg_color(o, color, 0);
    lv_obj_set_style_bg_opa(o, opa, 0);
    return o;
}

lv_obj_t* MakeCard(lv_obj_t* parent, int w, int h, int radius) {
    lv_obj_t* o = MakeRect(parent, w, h, C_SURFACE, radius);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_border_color(o, C_LINE, 0);
    lv_obj_set_style_border_opa(o, LV_OPA_COVER, 0);
    return o;
}

lv_obj_t* MakeTintCard(lv_obj_t* parent, int w, int h, int radius, lv_color_t soft_bg,
                       lv_color_t border_accent) {
    lv_obj_t* o = MakeRect(parent, w, h, soft_bg, radius);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_border_color(o, border_accent, 0);
    lv_obj_set_style_border_opa(o, 75, 0);
    return o;
}

lv_obj_t* MakeGradRect(lv_obj_t* parent, int w, int h, int radius, lv_color_t c1, lv_color_t c2) {
    lv_obj_t* o = MakeRect(parent, w, h, c1, radius);
    lv_obj_set_style_bg_grad_color(o, c2, 0);
    lv_obj_set_style_bg_grad_dir(o, LV_GRAD_DIR_VER, 0);
    return o;
}

lv_obj_t* MakeLabel(lv_obj_t* parent, const char* text, const lv_font_t* font, lv_color_t color) {
    lv_obj_t* l = lv_label_create(parent);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, color, 0);
    return l;
}

lv_obj_t* MakeScaled(lv_obj_t* parent, const char* text, const lv_font_t* font, lv_color_t color,
                     int scale, bool center_pivot) {
    if (const lv_font_t* real = ResolveRealFont(font, scale)) {
        return MakeLabel(parent, text, real, color);
    }
    lv_obj_t* l = MakeLabel(parent, text, font, color);
    if (scale != 256) {
        lv_obj_set_style_transform_scale_x(l, scale, 0);
        lv_obj_set_style_transform_scale_y(l, scale, 0);
        if (center_pivot) {
            lv_obj_set_style_transform_pivot_x(l, LV_PCT(50), 0);
            lv_obj_set_style_transform_pivot_y(l, LV_PCT(50), 0);
        } else {
            lv_obj_set_style_transform_pivot_x(l, 0, 0);
            lv_obj_set_style_transform_pivot_y(l, 0, 0);
        }
    }
    return l;
}

lv_obj_t* MakeText(lv_obj_t* parent, const char* text, lv_color_t color, TextSize size,
                   bool center_pivot = false) {
    return MakeScaled(parent, text, TextFont(size), color, TextScale(size), center_pivot);
}

const lv_font_t* DigitFont(int px) {
#ifdef ESP_PLATFORM
    if (px >= 40) {
        return &lv_font_montserrat_48;
    }
    if (px >= 24) {
        return &lv_font_montserrat_28;
    }
    return &lv_font_montserrat_14;
#else
    (void)px;
    return Body();
#endif
}

lv_obj_t* MakeDigits(lv_obj_t* parent, const char* text, lv_color_t color, int px) {
#ifdef ESP_PLATFORM
    return MakeLabel(parent, text, DigitFont(px), color);
#else
    return MakeScaled(parent, text, DigitFont(px), color, px * 256 / 30, true);
#endif
}

lv_obj_t* MakeIcon20(lv_obj_t* parent, const char* sym, lv_color_t color) {
    return MakeScaled(parent, sym, &font_material_symbols_30_4, color, 170, true);
}

lv_obj_t* MakeIcon(lv_obj_t* parent, const char* sym, lv_color_t color) {
    lv_obj_t* l = lv_label_create(parent);
    lv_label_set_text(l, sym);
    lv_obj_set_style_text_font(l, &font_material_symbols_30_4, 0);
    lv_obj_set_style_text_color(l, color, 0);
    return l;
}

lv_obj_t* MakeDot(lv_obj_t* parent, lv_color_t color, int size) {
    return MakeRect(parent, size, size, color, LV_RADIUS_CIRCLE);
}

lv_obj_t* MakeIconButton(lv_obj_t* parent, const char* sym, lv_color_t color, lv_event_cb_t cb,
                         void* user, int size = 44) {
    lv_obj_t* b = MakeCard(parent, size, size, size / 3);
    EnableClick(b, cb, user);
    lv_obj_t* i = MakeIcon20(b, sym, color);
    lv_obj_center(i);
    return b;
}

lv_obj_t* MakePrimaryButton(lv_obj_t* parent, int w, int h, const char* text, lv_event_cb_t cb,
                            void* user, int radius = 20) {
    lv_obj_t* b = MakeGradRect(parent, w, h, radius, C_SALMON, lv_color_hex(0xD88F74));
    EnableClick(b, cb, user);
    lv_obj_t* l = MakeText(b, text, C_WHITE, TextSize::kBody, true);
    lv_obj_center(l);
    return b;
}

lv_obj_t* MakeGhostButton(lv_obj_t* parent, int w, int h, const char* text, lv_event_cb_t cb,
                          void* user, int radius = 20) {
    lv_obj_t* b = MakeCard(parent, w, h, radius);
    EnableClick(b, cb, user);
    lv_obj_t* l = MakeText(b, text, lv_color_hex(0x695C51), TextSize::kBody, true);
    lv_obj_center(l);
    return b;
}

/* 返回胶囊：清晰间距，箭头与文字永不重叠 */
lv_obj_t* MakeBackButton(lv_obj_t* parent, lv_event_cb_t cb) {
    lv_obj_t* b = MakeCard(parent, 88, 42, 21);
    EnableClick(b, cb, nullptr);
    lv_obj_t* icon = MakeIcon20(b, MATERIAL_SYMBOLS_ARROW_BACK, lv_color_hex(0x695C51));
    lv_obj_align(icon, LV_ALIGN_LEFT_MID, 10, 0);
    lv_obj_t* label = MakeText(b, "返回", lv_color_hex(0x695C51), TextSize::kBody, true);
    lv_obj_align(label, LV_ALIGN_RIGHT_MID, -14, 0);
    return b;
}

lv_obj_t* MakeStepButton(lv_obj_t* parent, const char* text, lv_event_cb_t cb, void* user,
                         int w = 48, int h = 44) {
    lv_obj_t* b = MakeCard(parent, w, h, 14);
    EnableClick(b, cb, user);
    lv_obj_t* l = MakeText(b, text, C_TEXT, TextSize::kBody, true);
    lv_obj_center(l);
    return b;
}

bool SwitchState(lv_obj_t* sw) {
    return sw != nullptr && reinterpret_cast<intptr_t>(lv_obj_get_user_data(sw)) != 0;
}

void SetSwitchState(lv_obj_t* sw, bool on) {
    if (sw == nullptr || !lv_obj_is_valid(sw)) {
        return;
    }
    lv_obj_set_user_data(sw, reinterpret_cast<void*>(static_cast<intptr_t>(on ? 1 : 0)));
    lv_obj_set_style_bg_color(sw, on ? C_GREEN : C_TRACK, 0);
    lv_obj_set_style_bg_opa(sw, LV_OPA_COVER, 0);
    lv_obj_t* knob = lv_obj_get_child(sw, 0);
    if (knob != nullptr && lv_obj_is_valid(knob)) {
        lv_obj_align(knob, on ? LV_ALIGN_RIGHT_MID : LV_ALIGN_LEFT_MID, on ? -3 : 3, 0);
    }
}

lv_obj_t* MakeSwitch(lv_obj_t* parent, bool on, lv_event_cb_t cb) {
    lv_obj_t* sw = MakeRect(parent, 50, 28, on ? C_GREEN : C_TRACK, 14);
    lv_obj_add_flag(sw, LV_OBJ_FLAG_CLICKABLE);
    (void)MakeRect(sw, 22, 22, C_WHITE, LV_RADIUS_CIRCLE);
    SetSwitchState(sw, on);
    if (cb != nullptr) {
        lv_obj_add_event_cb(sw, cb, LV_EVENT_CLICKED, nullptr);
    }
    return sw;
}

void AddBackground(lv_obj_t* parent) {
    lv_obj_t* bg = MakeRect(parent, 480, 480, C_BG, 0);
    lv_obj_set_pos(bg, 0, 0);
    lv_obj_remove_flag(bg, LV_OBJ_FLAG_CLICKABLE);
}

/* ---------------- 全局设备状态辅助 ---------------- */
struct LiveDeviceInfo {
    const char* state_text = "待命";
    lv_color_t state_color = C_GREEN;
    bool listening = false;
    bool busy = false;
    bool wifi_connected = true;
    int battery_percent = 100;
    bool battery_charging = false;
    bool has_battery = false;
};

LiveDeviceInfo QueryDeviceInfo() {
    LiveDeviceInfo info;
#ifdef ESP_PLATFORM
    switch (Application::GetInstance().GetDeviceState()) {
        case kDeviceStateConnecting:
            info.state_text = "连接中";
            info.state_color = C_BLUE;
            info.busy = true;
            break;
        case kDeviceStateListening:
            info.state_text = "聆听中";
            info.state_color = C_DANGER;
            info.listening = true;
            info.busy = true;
            break;
        case kDeviceStateSpeaking:
            info.state_text = "回复中";
            info.state_color = C_BLUE;
            info.busy = true;
            break;
        case kDeviceStateNotifying:
            info.state_text = "播报中";
            info.state_color = C_YELLOW;
            info.busy = true;
            break;
        case kDeviceStateWifiConfiguring:
            info.state_text = "配网中";
            info.state_color = C_YELLOW;
            break;
        case kDeviceStateStarting:
        case kDeviceStateActivating:
            info.state_text = "启动中";
            info.state_color = C_MUTED;
            break;
        case kDeviceStateFatalError:
            info.state_text = "异常";
            info.state_color = C_DANGER;
            break;
        default:
            info.state_text = "待命";
            info.state_color = C_GREEN;
            break;
    }
    info.wifi_connected = WifiManager::GetInstance().IsConnected();
    int level = 100;
    bool charging = false;
    bool discharging = false;
    if (Board::GetInstance().GetBatteryLevel(level, charging, discharging)) {
        info.has_battery = true;
        info.battery_percent = std::clamp(level, 0, 100);
        info.battery_charging = charging;
    }
#else
    if (XzClient::Get().IsConnecting()) {
        info.state_text = "连接中";
        info.state_color = C_BLUE;
        info.busy = true;
    } else if (!XzClient::Get().IsConnected()) {
        info.state_text = "未连接";
        info.state_color = C_MUTED;
    }
    info.wifi_connected = true;
    info.has_battery = true;
    info.battery_percent = 85;
    info.battery_charging = false;
#endif
    return info;
}

/* ---------------- 全局状态栏 & 时钟注册表 ---------------- */
struct StatusBarSlot {
    lv_obj_t* clock = nullptr;
    lv_obj_t* dot = nullptr;
    lv_obj_t* state = nullptr;
    lv_obj_t* wifi = nullptr;
    lv_obj_t* bat_fill = nullptr;
    lv_obj_t* bat_pct = nullptr;
};
constexpr int kMaxStatusBars = 12;
StatusBarSlot g_status_bars[kMaxStatusBars] = {};
int g_status_bar_count = 0;

struct ClockEntry {
    lv_obj_t* time = nullptr;
    lv_obj_t* date = nullptr;
};
constexpr int kMaxClocks = 16;
ClockEntry g_clocks[kMaxClocks] = {};
int g_clock_count = 0;
int g_last_clock_min = -1;
int g_last_clock_mday = -1;

void RefreshClocks(bool force) {
    struct tm tmv{};
    if (!LocalTimeNow(tmv)) {
        return;
    }
    const int cur_min = tmv.tm_hour * 60 + tmv.tm_min;
    if (!force && cur_min == g_last_clock_min && tmv.tm_mday == g_last_clock_mday) {
        return;
    }
    g_last_clock_min = cur_min;
    g_last_clock_mday = tmv.tm_mday;

    char time_buf[16];
    std::snprintf(time_buf, sizeof(time_buf), "%02d:%02d", tmv.tm_hour, tmv.tm_min);
    static const char* kWday[7] = {"周日", "周一", "周二", "周三", "周四", "周五", "周六"};
    char date_buf[32];
    std::snprintf(date_buf, sizeof(date_buf), "%d月%d日 · %s", tmv.tm_mon + 1, tmv.tm_mday,
                  kWday[tmv.tm_wday % 7]);

    for (int i = 0; i < g_clock_count; ++i) {
        SetLabelIfChanged(g_clocks[i].time, time_buf);
        if (g_clocks[i].date != nullptr) {
            SetLabelIfChanged(g_clocks[i].date, date_buf);
        }
    }
    for (int i = 0; i < g_status_bar_count; ++i) {
        SetLabelIfChanged(g_status_bars[i].clock, time_buf);
    }
}

void RegisterClock(lv_obj_t* time_label, lv_obj_t* date_label) {
    if (time_label == nullptr) {
        return;
    }
    for (int i = 0; i < g_clock_count; ++i) {
        if (g_clocks[i].time == time_label || !lv_obj_is_valid(g_clocks[i].time)) {
            g_clocks[i].time = time_label;
            g_clocks[i].date = date_label;
            return;
        }
    }
    if (g_clock_count < kMaxClocks) {
        g_clocks[g_clock_count++] = ClockEntry{time_label, date_label};
    }
}

/* 顶部状态栏（y=0..40）：左右严格内缩 48px，完全避开 2.16" 圆角 AMOLED 裁切区 */
lv_obj_t* CreateStatusBar(lv_obj_t* parent) {
    lv_obj_t* bar = MakeRect(parent, 480, 40, C_SURFACE, 0);
    lv_obj_set_pos(bar, 0, 0);
    lv_obj_set_style_border_side(bar, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(bar, 1, 0);
    lv_obj_set_style_border_color(bar, lv_color_hex(0xEFE3D5), 0);
    lv_obj_set_style_border_opa(bar, LV_OPA_COVER, 0);

    lv_obj_t* clock = MakeText(bar, "--:--", lv_color_hex(0x5C4E44), TextSize::kSmall, false);
    lv_obj_align(clock, LV_ALIGN_LEFT_MID, 50, 0);

    lv_obj_t* dot = MakeDot(bar, C_GREEN, 7);
    lv_obj_align(dot, LV_ALIGN_LEFT_MID, 108, 0);

    lv_obj_t* st = MakeText(bar, "待命", C_MUTED, TextSize::kSmall, false);
    lv_obj_align(st, LV_ALIGN_LEFT_MID, 120, 0);

    lv_obj_t* wifi = MakeIcon20(bar, MATERIAL_SYMBOLS_WIFI, C_GREEN);
    lv_obj_align(wifi, LV_ALIGN_RIGHT_MID, -112, 0);

    /* 电池图标（含内部动态填充）+ 电量数字，全部在 x <= 432 内 */
    lv_obj_t* bat = MakeRect(bar, 24, 13, C_WHITE, 3, LV_OPA_TRANSP);
    lv_obj_set_style_border_width(bat, 1, 0);
    lv_obj_set_style_border_color(bat, C_GREEN, 0);
    lv_obj_set_style_border_opa(bat, 210, 0);
    lv_obj_align(bat, LV_ALIGN_RIGHT_MID, -82, 0);
    lv_obj_t* fill = MakeRect(bat, 18, 7, C_GREEN, 1);
    lv_obj_align(fill, LV_ALIGN_LEFT_MID, 2, 0);
    lv_obj_t* nub = MakeRect(bar, 2, 5, C_GREEN, 1, 210);
    lv_obj_align_to(nub, bat, LV_ALIGN_OUT_RIGHT_MID, 0, 0);

    lv_obj_t* bat_pct = MakeText(bar, "", C_MUTED, TextSize::kSmall, false);
    lv_obj_align(bat_pct, LV_ALIGN_RIGHT_MID, -48, 0);

    StatusBarSlot slot{clock, dot, st, wifi, fill, bat_pct};
    bool stored = false;
    for (int i = 0; i < g_status_bar_count; ++i) {
        if (g_status_bars[i].clock == nullptr || !lv_obj_is_valid(g_status_bars[i].clock)) {
            g_status_bars[i] = slot;
            stored = true;
            break;
        }
    }
    if (!stored && g_status_bar_count < kMaxStatusBars) {
        g_status_bars[g_status_bar_count++] = slot;
    }

    RefreshClocks(true);
    return st;
}

void RefreshStatusBars(const LiveDeviceInfo& info) {
    char pct_buf[12] = "";
    if (info.has_battery) {
        std::snprintf(pct_buf, sizeof(pct_buf), "%d%%", info.battery_percent);
    }
    const int fill_w = std::clamp(info.battery_percent * 18 / 100, 2, 18);
    const lv_color_t bat_col =
        info.battery_charging ? C_BLUE : (info.battery_percent <= 20 ? C_DANGER : C_GREEN);

    for (int i = 0; i < g_status_bar_count; ++i) {
        const auto& s = g_status_bars[i];
        if (s.state == nullptr || !lv_obj_is_valid(s.state)) {
            continue;
        }
        SetLabelIfChanged(s.state, info.state_text);
        if (s.dot != nullptr && lv_obj_is_valid(s.dot)) {
            lv_obj_set_style_bg_color(s.dot, info.state_color, 0);
        }
        if (s.wifi != nullptr && lv_obj_is_valid(s.wifi)) {
            SetLabelIfChanged(
                s.wifi, info.wifi_connected ? MATERIAL_SYMBOLS_WIFI : MATERIAL_SYMBOLS_WIFI_OFF);
            lv_obj_set_style_text_color(s.wifi, info.wifi_connected ? C_GREEN : C_DIM, 0);
        }
        if (s.bat_fill != nullptr && lv_obj_is_valid(s.bat_fill)) {
            lv_obj_set_width(s.bat_fill, fill_w);
            lv_obj_set_style_bg_color(s.bat_fill, bat_col, 0);
        }
        if (s.bat_pct != nullptr && lv_obj_is_valid(s.bat_pct)) {
            SetLabelIfChanged(s.bat_pct, pct_buf);
        }
    }
}

/* ---------------- 导航回调 ---------------- */
void OnBack(lv_event_t*) { UiManager::GetInstance().Back(); }
void OnHome(lv_event_t*) { UiManager::GetInstance().ShowPage("home"); }
void OnNavTo(lv_event_t* e) {
    const char* page = static_cast<const char*>(lv_event_get_user_data(e));
    if (page != nullptr) {
        UiManager::GetInstance().ShowPage(page);
    }
}

/* ---------------- 统一页头（y=44..88） ---------------- */
void CreateHeader(lv_obj_t* parent, const char* title, lv_event_cb_t right_cb = OnHome,
                  const char* right_icon = MATERIAL_SYMBOLS_HOME) {
    lv_obj_t* back = MakeBackButton(parent, OnBack);
    lv_obj_set_pos(back, 20, 45);

    lv_obj_t* t = MakeText(parent, title, C_SOFT, TextSize::kTitle, true);
    lv_obj_set_width(t, 240);
    lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(t, LV_LABEL_LONG_DOT);
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 49);

    if (right_cb != nullptr && right_icon != nullptr) {
        lv_obj_t* rb =
            MakeIconButton(parent, right_icon, lv_color_hex(0x695C51), right_cb, nullptr, 42);
        lv_obj_set_pos(rb, 418, 45);
    }
}

/* ---------------- 前向声明 ---------------- */
void WeatherRender();
void AlarmRender();
void TimerRender();
void MusicRender();
void HanziSync();
void RefreshHomeLiveState(const LiveDeviceInfo& info);
void OpenVolumeModal();
void CloseVolumeModal();

/* ================= 首页 ================= */
lv_obj_t* g_home_orb = nullptr;
lv_obj_t* g_home_ring = nullptr;
lv_obj_t* g_home_ai_title = nullptr;
lv_obj_t* g_home_ai_sub = nullptr;
lv_obj_t* g_home_ai_dot = nullptr;
lv_obj_t* g_home_ai_mic_bg = nullptr;
lv_obj_t* g_home_ai_mic_icon = nullptr;
lv_obj_t* g_home_weather_city = nullptr;
lv_obj_t* g_home_weather_temp = nullptr;
lv_obj_t* g_home_weather_desc = nullptr;
lv_obj_t* g_home_weather_icon = nullptr;
lv_obj_t* g_home_badge_timer = nullptr;
lv_obj_t* g_home_badge_alarm = nullptr;
lv_obj_t* g_home_badge_music = nullptr;

/* 首页状态球采用静态柔和光环（随 AI 状态切换色彩），不在 480×480 QSPI 上跑常驻 30fps
 * transform_scale 离屏缩放动画，把 CPU/PSRAM/总线留给音频、唤醒词与触控。 */
void StartHomeOrbAnim() {}

void StopHomeOrbAnim() {}

void OnAiMic(lv_event_t*);

void RefreshHomeLiveState(const LiveDeviceInfo& info) {
    if (g_home_ai_title != nullptr && lv_obj_is_valid(g_home_ai_title)) {
        const char* title = "小智正在待命";
        const char* sub = "点此进入对话 · 或说「你好小智」";
        if (info.listening) {
            title = "小智正在聆听…";
            sub = "请直接说话，点右侧按钮结束";
        } else if (std::strcmp(info.state_text, "回复中") == 0) {
            title = "小智正在回复…";
            sub = "点右侧按钮可随时打断";
        } else if (std::strcmp(info.state_text, "连接中") == 0) {
            title = "正在连接云端…";
            sub = "请稍候";
        } else if (!info.wifi_connected) {
            title = "网络未连接";
            sub = "请在设置中检查 Wi-Fi";
        }
        SetLabelIfChanged(g_home_ai_title, title);
        SetLabelIfChanged(g_home_ai_sub, sub);
    }
    if (g_home_ai_dot != nullptr && lv_obj_is_valid(g_home_ai_dot)) {
        lv_obj_set_style_bg_color(g_home_ai_dot, info.state_color, 0);
    }
    if (g_home_ai_mic_bg != nullptr && lv_obj_is_valid(g_home_ai_mic_bg)) {
        lv_obj_set_style_bg_color(g_home_ai_mic_bg, info.listening ? C_DANGER : C_GREEN, 0);
    }
    if (g_home_ai_mic_icon != nullptr && lv_obj_is_valid(g_home_ai_mic_icon)) {
        SetLabelIfChanged(g_home_ai_mic_icon,
                          info.listening ? MATERIAL_SYMBOLS_MIC : MATERIAL_SYMBOLS_MIC_OFF);
    }

    /* 首页磁贴动态角标：计时器剩余时间 / 已开闹钟数 / 音乐状态 */
    if (g_home_badge_timer != nullptr && lv_obj_is_valid(g_home_badge_timer)) {
        const auto ts = TimerApp::GetInstance().Get();
        if (ts.reminding) {
            SetLabelIfChanged(g_home_badge_timer, "时间到");
        } else if (ts.running) {
            SetLabelIfChanged(g_home_badge_timer, TimerApp::Format(ts.remaining_seconds).c_str());
        } else if (ts.active && ts.remaining_seconds != ts.total_seconds) {
            SetLabelIfChanged(g_home_badge_timer, "已暂停");
        } else {
            SetLabelIfChanged(g_home_badge_timer, "");
        }
    }
    if (g_home_badge_alarm != nullptr && lv_obj_is_valid(g_home_badge_alarm)) {
        const auto alarms = AlarmApp::GetInstance().List();
        int en = 0;
        for (const auto& a : alarms) {
            if (a.enabled)
                ++en;
        }
        char buf[24] = "";
        if (en > 0) {
            std::snprintf(buf, sizeof(buf), "%d个开启", en);
        }
        SetLabelIfChanged(g_home_badge_alarm, buf);
    }
    if (g_home_badge_music != nullptr && lv_obj_is_valid(g_home_badge_music)) {
        const auto st = music::MusicApp::Get().status();
        const char* txt = "";
        if (st == music::Status::kPlaying) {
            txt = "播放中";
        } else if (st == music::Status::kPaused) {
            txt = "已暂停";
        } else if (st == music::Status::kBuffering || st == music::Status::kSearching) {
            txt = "加载中";
        }
        SetLabelIfChanged(g_home_badge_music, txt);
    }
}

void CreateHomePage(lv_obj_t* parent) {
    AddBackground(parent);
    CreateStatusBar(parent);

    /* Hero 卡片（时钟 + 日期 + 右侧实时天气） */
    lv_obj_t* hero = MakeCard(parent, 440, 102, 22);
    lv_obj_set_pos(hero, 20, 48);

    lv_obj_t* clock = MakeDigits(hero, "--:--", C_SOFT, 48);
    lv_obj_align(clock, LV_ALIGN_TOP_LEFT, 18, 6);

    lv_obj_t* date_chip = MakeRect(hero, 178, 28, C_CARAMEL_SOFT, 14);
    lv_obj_align(date_chip, LV_ALIGN_BOTTOM_LEFT, 18, -12);
    lv_obj_t* date =
        MakeText(date_chip, "--月--日 · --", lv_color_hex(0x966B3B), TextSize::kSmall, true);
    lv_obj_center(date);
    RegisterClock(clock, date);
    RefreshClocks(true);

    /* 天气小卡：宽 150，文字全部限宽防溢出 */
    lv_obj_t* weather = MakeTintCard(hero, 150, 86, 18, C_BLUE_SOFT, C_BLUE);
    lv_obj_align(weather, LV_ALIGN_RIGHT_MID, -8, 0);
    EnableClick(weather, OnNavTo, const_cast<char*>("weather"));

    g_home_weather_city =
        MakeText(weather, "天气", lv_color_hex(0x52778C), TextSize::kSmall, false);
    lv_obj_set_width(g_home_weather_city, 96);
    lv_label_set_long_mode(g_home_weather_city, LV_LABEL_LONG_DOT);
    lv_obj_align(g_home_weather_city, LV_ALIGN_TOP_LEFT, 10, 6);

    g_home_weather_icon = MakeIcon20(weather, MATERIAL_SYMBOLS_BRIGHTNESS_6, C_BLUE);
    lv_obj_align(g_home_weather_icon, LV_ALIGN_TOP_RIGHT, -8, 6);

    g_home_weather_temp = MakeDigits(weather, "--°", C_SOFT, 28);
    lv_obj_align(g_home_weather_temp, LV_ALIGN_LEFT_MID, 10, 4);

    g_home_weather_desc =
        MakeText(weather, "点击查看", lv_color_hex(0x6C8798), TextSize::kSmall, false);
    lv_obj_set_width(g_home_weather_desc, 130);
    lv_label_set_long_mode(g_home_weather_desc, LV_LABEL_LONG_DOT);
    lv_obj_align(g_home_weather_desc, LV_ALIGN_BOTTOM_LEFT, 10, -6);

    /* AI 助手状态卡：整卡进入 AI 对话，右侧快捷麦克风一键对话 */
    lv_obj_t* ai = MakeTintCard(parent, 440, 70, 22, C_GREEN_SOFT, C_GREEN);
    lv_obj_set_pos(ai, 20, 160);
    EnableClick(ai, OnNavTo, const_cast<char*>("ai"));

    g_home_ring = MakeRect(ai, 48, 48, C_GREEN, LV_RADIUS_CIRCLE, LV_OPA_TRANSP);
    lv_obj_set_style_border_width(g_home_ring, 2, 0);
    lv_obj_set_style_border_color(g_home_ring, C_GREEN, 0);
    lv_obj_set_style_border_opa(g_home_ring, 70, 0);
    lv_obj_align(g_home_ring, LV_ALIGN_LEFT_MID, 12, 0);

    g_home_orb = MakeRect(ai, 38, 38, lv_color_hex(0xB8D4C2), LV_RADIUS_CIRCLE);
    lv_obj_align(g_home_orb, LV_ALIGN_LEFT_MID, 17, 0);
    lv_obj_t* orb_mid = MakeRect(g_home_orb, 26, 26, lv_color_hex(0x88B59B), LV_RADIUS_CIRCLE);
    lv_obj_center(orb_mid);
    lv_obj_t* orb_core = MakeRect(g_home_orb, 14, 14, C_GREEN, LV_RADIUS_CIRCLE);
    lv_obj_center(orb_core);

    g_home_ai_title = MakeText(ai, "小智正在待命", C_SOFT, TextSize::kBody, false);
    lv_obj_set_width(g_home_ai_title, 286);
    lv_label_set_long_mode(g_home_ai_title, LV_LABEL_LONG_DOT);
    lv_obj_align(g_home_ai_title, LV_ALIGN_TOP_LEFT, 72, 12);

    g_home_ai_dot = MakeDot(ai, C_GREEN, 7);
    lv_obj_align(g_home_ai_dot, LV_ALIGN_BOTTOM_LEFT, 72, -17);
    g_home_ai_sub = MakeText(ai, "点此进入对话 · 或说「你好小智」", lv_color_hex(0x5E7A69),
                             TextSize::kSmall, false);
    lv_obj_set_width(g_home_ai_sub, 274);
    lv_label_set_long_mode(g_home_ai_sub, LV_LABEL_LONG_DOT);
    lv_obj_align(g_home_ai_sub, LV_ALIGN_BOTTOM_LEFT, 86, -12);

    g_home_ai_mic_bg = MakeRect(ai, 46, 46, C_GREEN, LV_RADIUS_CIRCLE);
    lv_obj_align(g_home_ai_mic_bg, LV_ALIGN_RIGHT_MID, -12, 0);
    EnableClick(g_home_ai_mic_bg, OnAiMic, nullptr);
    lv_obj_clear_flag(g_home_ai_mic_bg, LV_OBJ_FLAG_EVENT_BUBBLE);
    g_home_ai_mic_icon = MakeIcon20(g_home_ai_mic_bg, MATERIAL_SYMBOLS_MIC_OFF, C_WHITE);
    lv_obj_center(g_home_ai_mic_icon);

    /* 6 个大桌面功能磁贴：第二行左右内缩至 x=32..448，完全避开 48px 底部圆角 */
    struct TileSpec {
        const char* icon;
        const char* title;
        const char* page;
        lv_color_t color;
        lv_color_t soft;
        lv_obj_t** badge_slot;
    };
    const TileSpec tiles[6] = {
        {MATERIAL_SYMBOLS_SCHEDULE, "计时器", "timer", C_SALMON, C_CLAY_SOFT, &g_home_badge_timer},
        {MATERIAL_SYMBOLS_ALARM, "闹钟", "alarm", C_YELLOW, C_CARAMEL_SOFT, &g_home_badge_alarm},
        {MATERIAL_SYMBOLS_BRIGHTNESS_6, "天气", "weather", C_BLUE, C_BLUE_SOFT, nullptr},
        {MATERIAL_SYMBOLS_MUSIC_NOTE, "在线音乐", "music", C_PURPLE, C_LILAC_SOFT,
         &g_home_badge_music},
        {MATERIAL_SYMBOLS_EDIT_SQUARE, "学写字", "hanzi", C_ROSE, C_ROSE_SOFT, nullptr},
        {MATERIAL_SYMBOLS_SETTINGS, "设置", "settings", lv_color_hex(0x6D5F53), C_SLATE_SOFT,
         nullptr},
    };
    for (int i = 0; i < 6; ++i) {
        const int col = i % 3;
        const int row = i / 3;
        const int margin_x = (row == 0) ? 20 : 32;
        const int total_w = 480 - margin_x * 2;
        const int gap = 12;
        const int tile_w = (total_w - gap * 2) / 3;
        const int tile_h = 98;
        const int x = margin_x + col * (tile_w + gap);
        const int y = 242 + row * 110;

        lv_obj_t* tile = MakeCard(parent, tile_w, tile_h, row == 1 ? 22 : 18);
        lv_obj_set_pos(tile, x, y);
        EnableClick(tile, OnNavTo, const_cast<char*>(tiles[i].page));

        lv_obj_t* icon_box = MakeRect(tile, 44, 44, tiles[i].soft, 14);
        lv_obj_align(icon_box, LV_ALIGN_TOP_MID, 0, 12);
        lv_obj_t* ic = MakeIcon(icon_box, tiles[i].icon, tiles[i].color);
        lv_obj_center(ic);

        lv_obj_t* tt = MakeText(tile, tiles[i].title, C_TEXT, TextSize::kBody, true);
        lv_obj_align(tt, LV_ALIGN_BOTTOM_MID, 0, -18);

        if (tiles[i].badge_slot != nullptr) {
            lv_obj_t* badge = MakeText(tile, "", tiles[i].color, TextSize::kSmall, true);
            lv_obj_align(badge, LV_ALIGN_BOTTOM_MID, 0, -2);
            *(tiles[i].badge_slot) = badge;
        }
    }

    StartHomeOrbAnim();
    WeatherRender();
    RefreshHomeLiveState(QueryDeviceInfo());
}

/* ================= 全部功能菜单 ================= */
void CreateLauncherPage(lv_obj_t* parent) {
    AddBackground(parent);
    CreateStatusBar(parent);
    CreateHeader(parent, "全部功能");

    struct Item {
        const char* icon;
        const char* title;
        const char* sub;
        const char* page;
        lv_color_t color;
        lv_color_t soft;
    };
    static const Item items[6] = {
        {MATERIAL_SYMBOLS_CHAT_BUBBLE, "AI 对话", "语音与快捷问答", "ai", C_GREEN, C_GREEN_SOFT},
        {MATERIAL_SYMBOLS_SCHEDULE, "计时器", "倒计时与任务提醒", "timer", C_SALMON, C_CLAY_SOFT},
        {MATERIAL_SYMBOLS_ALARM, "闹钟", "精准定时与重复", "alarm", C_YELLOW, C_CARAMEL_SOFT},
        {MATERIAL_SYMBOLS_BRIGHTNESS_6, "天气", "实时与四天预报", "weather", C_BLUE, C_BLUE_SOFT},
        {MATERIAL_SYMBOLS_MUSIC_NOTE, "在线音乐", "搜索播放与音量", "music", C_PURPLE,
         C_LILAC_SOFT},
        {MATERIAL_SYMBOLS_EDIT_SQUARE, "学写字", "笔顺演示与描红", "hanzi", C_ROSE, C_ROSE_SOFT},
    };
    for (int i = 0; i < 6; ++i) {
        const int col = i % 2;
        const int row = i / 2;
        const int margin_x = 20;
        const int card_w = (480 - margin_x * 2 - 12) / 2;
        const int card_h = 94;
        lv_obj_t* card = MakeCard(parent, card_w, card_h, 18);
        lv_obj_set_pos(card, margin_x + col * (card_w + 12), 94 + row * 102);
        EnableClick(card, OnNavTo, const_cast<char*>(items[i].page));

        lv_obj_t* ib = MakeRect(card, 44, 44, items[i].soft, 14);
        lv_obj_align(ib, LV_ALIGN_LEFT_MID, 14, 0);
        lv_obj_t* ic = MakeIcon(ib, items[i].icon, items[i].color);
        lv_obj_center(ic);

        lv_obj_t* t = MakeText(card, items[i].title, C_SOFT, TextSize::kBody, false);
        lv_obj_align(t, LV_ALIGN_TOP_LEFT, 68, 18);
        lv_obj_t* s = MakeText(card, items[i].sub, C_MUTED, TextSize::kSmall, false);
        lv_obj_set_width(s, card_w - 76);
        lv_label_set_long_mode(s, LV_LABEL_LONG_DOT);
        lv_obj_align(s, LV_ALIGN_BOTTOM_LEFT, 68, -18);
    }

    /* 底部安全区系统设置入口（左右内缩 64px 避开 48px 圆角） */
    lv_obj_t* set_btn = MakeCard(parent, 352, 48, 24);
    lv_obj_set_pos(set_btn, 64, 404);
    EnableClick(set_btn, OnNavTo, const_cast<char*>("settings"));
    lv_obj_t* sic = MakeIcon20(set_btn, MATERIAL_SYMBOLS_SETTINGS, C_MUTED);
    lv_obj_align(sic, LV_ALIGN_CENTER, -48, 0);
    lv_obj_t* st = MakeText(set_btn, "系统设置", C_TEXT, TextSize::kBody, true);
    lv_obj_align(st, LV_ALIGN_CENTER, 12, 0);
}

/* ================= AI 对话 ================= */
lv_obj_t* g_ai_log = nullptr;
lv_obj_t* g_ai_pill = nullptr;
lv_obj_t* g_ai_pill_label = nullptr;
lv_obj_t* g_ai_mic_btn = nullptr;
lv_obj_t* g_ai_mic_icon = nullptr;
std::mutex g_ai_chat_mutex;
std::vector<std::pair<std::string, std::string>> g_ai_chat_queue;
std::vector<std::pair<std::string, std::string>> g_ai_chat_history;
unsigned g_ai_chat_revision = 0;
unsigned g_ai_seen_chat_revision = 0;
std::vector<std::string> g_ai_echo_pending;
constexpr size_t kAiMaxBubbles = 32;

std::string AiTrim(const std::string& value) {
    size_t begin = 0;
    while (begin < value.size() && std::isspace(static_cast<unsigned char>(value[begin]))) {
        ++begin;
    }
    size_t end = value.size();
    while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1]))) {
        --end;
    }
    return value.substr(begin, end - begin);
}

void AiEnqueueChat(const char* role, const std::string& text) {
    if (role == nullptr || text.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_ai_chat_mutex);
    if (std::strcmp(role, "user") == 0) {
        for (auto it = g_ai_echo_pending.begin(); it != g_ai_echo_pending.end(); ++it) {
            if (*it == text) {
                g_ai_echo_pending.erase(it);
                return;
            }
        }
    }
    g_ai_chat_queue.emplace_back(role, text);
    g_ai_chat_history.emplace_back(role, text);
    if (g_ai_chat_queue.size() > kAiMaxBubbles) {
        g_ai_chat_queue.erase(g_ai_chat_queue.begin(),
                              g_ai_chat_queue.begin() + (g_ai_chat_queue.size() - kAiMaxBubbles));
    }
    if (g_ai_chat_history.size() > kAiMaxBubbles) {
        g_ai_chat_history.erase(
            g_ai_chat_history.begin(),
            g_ai_chat_history.begin() + (g_ai_chat_history.size() - kAiMaxBubbles));
    }
    ++g_ai_chat_revision;
}

void AiAddBubble(const char* role, const std::string& text) {
    if (g_ai_log == nullptr || !lv_obj_is_valid(g_ai_log)) {
        return;
    }
    const bool user = std::strcmp(role, "user") == 0;
    const bool sys = std::strcmp(role, "system") == 0;

    /* 每条消息放在 440px 全宽行容器里，方便左右对齐气泡 */
    lv_obj_t* row = lv_obj_create(g_ai_log);
    Reset(row);
    lv_obj_set_width(row, 436);
    lv_obj_set_height(row, LV_SIZE_CONTENT);

    lv_obj_t* bubble = MakeCard(row, 344, LV_SIZE_CONTENT, 16);
    lv_obj_set_style_pad_all(bubble, 10, 0);
    lv_obj_set_style_bg_color(bubble, user ? C_CLAY_SOFT : (sys ? C_SOFTBG : C_GREEN_SOFT), 0);
    lv_obj_set_style_border_color(bubble, user ? C_SALMON : (sys ? C_LINE : C_GREEN), 0);
    lv_obj_set_style_border_opa(bubble, 70, 0);
    lv_obj_align(bubble, user ? LV_ALIGN_TOP_RIGHT : (sys ? LV_ALIGN_TOP_MID : LV_ALIGN_TOP_LEFT),
                 0, 0);

    lv_obj_t* label =
        MakeText(bubble, text.c_str(), user ? lv_color_hex(0x7F4332) : (sys ? C_MUTED : C_TEXT),
                 TextSize::kBody, false);
    lv_obj_set_width(label, 320);
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
}

void AiDrainChatQueue() {
    const UiManager& ui = UiManager::GetInstance();
    if (!ui.IsPageVisible() || ui.CurrentPageId() != "ai" || g_ai_log == nullptr ||
        !lv_obj_is_valid(g_ai_log)) {
        return;
    }
    std::vector<std::pair<std::string, std::string>> pending;
    {
        std::lock_guard<std::mutex> lock(g_ai_chat_mutex);
        if (g_ai_chat_revision == g_ai_seen_chat_revision) {
            return;
        }
        pending.swap(g_ai_chat_queue);
        g_ai_seen_chat_revision = g_ai_chat_revision;
    }
    const bool at_bottom = lv_obj_get_scroll_bottom(g_ai_log) <= 16;
    for (const auto& item : pending) {
        AiAddBubble(item.first.c_str(), item.second);
    }
    while (lv_obj_get_child_count(g_ai_log) > kAiMaxBubbles) {
        lv_obj_delete(lv_obj_get_child(g_ai_log, 0));
    }
    if (at_bottom) {
        lv_obj_scroll_to_y(g_ai_log, LV_COORD_MAX, LV_ANIM_OFF);
    }
}

void AiUpdateStatus(const LiveDeviceInfo& info) {
    const UiManager& ui = UiManager::GetInstance();
    if (!ui.IsPageVisible() || ui.CurrentPageId() != "ai") {
        return;
    }
    if (g_ai_pill_label != nullptr && lv_obj_is_valid(g_ai_pill_label)) {
        SetLabelIfChanged(g_ai_pill_label, info.state_text);
        lv_obj_set_style_text_color(g_ai_pill_label, info.state_color, 0);
    }
    if (g_ai_pill != nullptr && lv_obj_is_valid(g_ai_pill)) {
        lv_obj_set_style_border_color(g_ai_pill, info.state_color, 0);
    }
    if (g_ai_mic_btn != nullptr && lv_obj_is_valid(g_ai_mic_btn)) {
        const lv_color_t bg = info.listening ? C_DANGER : (info.busy ? C_BLUE : C_GREEN);
        lv_obj_set_style_bg_color(g_ai_mic_btn, bg, 0);
    }
    if (g_ai_mic_icon != nullptr && lv_obj_is_valid(g_ai_mic_icon)) {
        /* 修复原 Bug：图标始终为纯白色，绝不与绿色底同色隐身 */
        SetLabelIfChanged(g_ai_mic_icon,
                          info.listening ? MATERIAL_SYMBOLS_MIC : MATERIAL_SYMBOLS_MIC_OFF);
        lv_obj_set_style_text_color(g_ai_mic_icon, C_WHITE, 0);
    }
}

void AiSubmitText(const std::string& raw) {
    const std::string text = AiTrim(raw);
    if (text.empty()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(g_ai_chat_mutex);
        if (g_ai_echo_pending.size() >= 8) {
            g_ai_echo_pending.erase(g_ai_echo_pending.begin());
        }
        g_ai_echo_pending.push_back(text);
    }
    AiEnqueueChat("user", text);

    bool sent = false;
#ifdef ESP_PLATFORM
    sent = Application::GetInstance().AskText(text);
#else
    sent = XzClient::Get().SendText(text);
#endif
    if (!sent) {
        AiEnqueueChat("system", "发送失败：云端尚未连接，请检查网络。");
    }
    AiDrainChatQueue();
}

void OnAiChip(lv_event_t* e) {
    const char* text = static_cast<const char*>(lv_event_get_user_data(e));
    if (text != nullptr) {
        AiSubmitText(text);
    }
}

void OnAiMic(lv_event_t*) {
    static uint32_t last_ms = 0;
    const uint32_t now = lv_tick_get();
    if (last_ms != 0 && (now - last_ms) < 350) {
        return;
    }
    last_ms = now;
#ifdef ESP_PLATFORM
    Application::GetInstance().ToggleChatState();
#else
    if (!XzClient::Get().IsConnected()) {
        AiEnqueueChat("system", XzClient::Get().IsConnecting()
                                    ? "云端正在连接，请稍后再说。"
                                    : "云端尚未连接，请先在 SIM 控制台连接云端。");
    } else {
        AiEnqueueChat("system", "PC 模拟器无上行麦克风，请点下方快捷指令测试对话。");
    }
    AiDrainChatQueue();
#endif
}

void CreateAiPage(lv_obj_t* parent) {
    AddBackground(parent);
    CreateStatusBar(parent);

    lv_obj_t* back = MakeBackButton(parent, OnBack);
    lv_obj_set_pos(back, 20, 45);
    lv_obj_t* title = MakeText(parent, "AI 对话", C_SOFT, TextSize::kTitle, true);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 49);

    g_ai_pill = MakeRect(parent, 82, 34, C_SURFACE, 17);
    lv_obj_set_style_border_width(g_ai_pill, 1, 0);
    lv_obj_set_style_border_color(g_ai_pill, C_GREEN, 0);
    lv_obj_set_pos(g_ai_pill, 378, 49);
    g_ai_pill_label = MakeText(g_ai_pill, "待命", C_GREEN, TextSize::kSmall, true);
    lv_obj_center(g_ai_pill_label);

    g_ai_log = lv_obj_create(parent);
    Reset(g_ai_log);
    lv_obj_set_pos(g_ai_log, 20, 96);
    lv_obj_set_size(g_ai_log, 440, 294);
    lv_obj_add_flag(g_ai_log, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(g_ai_log, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(g_ai_log, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_flex_flow(g_ai_log, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(g_ai_log, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_gap(g_ai_log, 10, 0);
    lv_obj_set_style_pad_bottom(g_ai_log, 8, 0);

    /* 底部操作区（左右内缩 32px，避开 48px 底部圆角） */
    static const char* kChips[3] = {"今天天气", "放首音乐", "教我写字"};
    for (int i = 0; i < 3; ++i) {
        lv_obj_t* chip = MakeCard(parent, 110, 46, 20);
        lv_obj_set_pos(chip, 32 + i * 116, 408);
        EnableClick(chip, OnAiChip, const_cast<char*>(kChips[i]));
        lv_obj_t* cl = MakeText(chip, kChips[i], C_TEXT, TextSize::kBody, true);
        lv_obj_center(cl);
    }

    g_ai_mic_btn = MakeRect(parent, 56, 56, C_GREEN, LV_RADIUS_CIRCLE);
    lv_obj_set_pos(g_ai_mic_btn, 390, 403);
    EnableClick(g_ai_mic_btn, OnAiMic, nullptr);
    g_ai_mic_icon = MakeIcon(g_ai_mic_btn, MATERIAL_SYMBOLS_MIC_OFF, C_WHITE);
    lv_obj_center(g_ai_mic_icon);

    std::vector<std::pair<std::string, std::string>> history;
    {
        std::lock_guard<std::mutex> lock(g_ai_chat_mutex);
        history = g_ai_chat_history;
        g_ai_chat_queue.clear();
        g_ai_seen_chat_revision = g_ai_chat_revision;
    }
    for (const auto& item : history) {
        AiAddBubble(item.first.c_str(), item.second);
    }
    lv_obj_scroll_to_y(g_ai_log, LV_COORD_MAX, LV_ANIM_OFF);
    AiUpdateStatus(QueryDeviceInfo());
}

/* ================= 计时器 ================= */
constexpr int kPresetCount = 4;
constexpr int kPresetSec[kPresetCount] = {60, 180, 300, 600};
constexpr const char* kPresetText[kPresetCount] = {"1 分钟", "3 分钟", "5 分钟", "10 分钟"};

lv_obj_t* g_timer_arc = nullptr;
lv_obj_t* g_timer_digits = nullptr;
lv_obj_t* g_timer_state = nullptr;
lv_obj_t* g_timer_task = nullptr;
lv_obj_t* g_timer_duration = nullptr;
lv_obj_t* g_timer_toggle = nullptr;
lv_obj_t* g_timer_reset_label = nullptr;
lv_obj_t* g_preset_cards[kPresetCount] = {};
lv_obj_t* g_preset_labels[kPresetCount] = {};
int g_timer_last_sec = -1;
int g_timer_last_total = -1;
bool g_timer_last_running = false;
bool g_timer_last_reminding = false;
unsigned g_timer_seen_rev = 0xFFFFFFFFu;

void TimerRender() {
    const TimerApp::Snapshot timer = TimerApp::GetInstance().Get();
    const unsigned rev = TimerApp::GetInstance().Revision();
    const int display_sec = (timer.finished || timer.reminding) ? 0 : timer.remaining_seconds;
    if (rev == g_timer_seen_rev && display_sec == g_timer_last_sec &&
        timer.total_seconds == g_timer_last_total && timer.running == g_timer_last_running &&
        timer.reminding == g_timer_last_reminding) {
        return;
    }
    g_timer_seen_rev = rev;
    g_timer_last_sec = display_sec;
    g_timer_last_total = timer.total_seconds;
    g_timer_last_running = timer.running;
    g_timer_last_reminding = timer.reminding;

    if (g_timer_task != nullptr && lv_obj_is_valid(g_timer_task)) {
        const std::string task =
            timer.active && !timer.task_name.empty() ? timer.task_name : std::string("倒计时");
        SetLabelIfChanged(g_timer_task, task.c_str());
    }
    SetLabelIfChanged(g_timer_digits, TimerApp::Format(display_sec).c_str());
    SetLabelIfChanged(g_timer_duration, TimerApp::Format(timer.total_seconds).c_str());

    if (g_timer_state != nullptr && lv_obj_is_valid(g_timer_state)) {
        std::string state = "准备就绪";
        lv_color_t col = C_MUTED;
        if (timer.reminding) {
            state = "时间到 · 已提醒 " + std::to_string(timer.reminder_count) + " 次";
            col = C_DANGER;
        } else if (timer.finished || timer.remaining_seconds <= 0) {
            state = "时间到";
            col = C_DANGER;
        } else if (timer.running) {
            state = "倒计时中";
            col = C_SALMON;
        } else if (timer.active && timer.remaining_seconds != timer.total_seconds) {
            state = "已暂停";
            col = C_YELLOW;
        }
        SetLabelIfChanged(g_timer_state, state.c_str());
        lv_obj_set_style_text_color(g_timer_state, col, 0);
    }
    if (g_timer_arc != nullptr && lv_obj_is_valid(g_timer_arc)) {
        const int pct = timer.total_seconds > 0 ? (display_sec * 100) / timer.total_seconds : 0;
        lv_arc_set_value(g_timer_arc, pct);
        lv_obj_set_style_arc_color(g_timer_arc, timer.reminding ? C_DANGER : C_SALMON,
                                   LV_PART_INDICATOR);
    }
    if (g_timer_toggle != nullptr && lv_obj_is_valid(g_timer_toggle)) {
        const char* label = "开始";
        if (timer.reminding) {
            label = "重新开始";
        } else if (timer.running) {
            label = "暂停";
        } else if (timer.active && timer.remaining_seconds > 0 &&
                   timer.remaining_seconds != timer.total_seconds) {
            label = "继续";
        }
        SetLabelIfChanged(g_timer_toggle, label);
    }
    SetLabelIfChanged(g_timer_reset_label, timer.reminding ? "停止提醒" : "重置");

    for (int i = 0; i < kPresetCount; ++i) {
        lv_obj_t* card = g_preset_cards[i];
        if (card == nullptr || !lv_obj_is_valid(card)) {
            continue;
        }
        const bool on = (timer.total_seconds == kPresetSec[i]);
        lv_obj_set_style_bg_color(card, on ? C_CLAY_SOFT : C_SURFACE, 0);
        lv_obj_set_style_border_color(card, on ? C_SALMON : C_LINE, 0);
        if (g_preset_labels[i] != nullptr && lv_obj_is_valid(g_preset_labels[i])) {
            lv_obj_set_style_text_color(g_preset_labels[i], on ? lv_color_hex(0x9E4F38) : C_MUTED,
                                        0);
        }
    }
}

void OnTimerStartPause(lv_event_t*) {
    TimerApp& timer = TimerApp::GetInstance();
    const TimerApp::Snapshot snapshot = timer.Get();
    if (snapshot.reminding) {
        timer.Start(snapshot.total_seconds, snapshot.task_name);
    } else if (snapshot.running) {
        timer.Pause();
    } else if (snapshot.active && snapshot.remaining_seconds > 0) {
        timer.Resume();
    } else {
        timer.Start(snapshot.total_seconds);
    }
    g_timer_seen_rev = 0xFFFFFFFFu;
    TimerRender();
}

void OnTimerReset(lv_event_t*) {
    TimerApp& timer = TimerApp::GetInstance();
    if (timer.Get().reminding) {
        timer.AcknowledgeReminder();
        music::MusicApp::Get().EndDuck();
    } else {
        timer.Stop();
    }
    g_timer_seen_rev = 0xFFFFFFFFu;
    TimerRender();
}

void OnTimerPreset(lv_event_t* e) {
    const int sec = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    TimerApp& timer = TimerApp::GetInstance();
    timer.Stop();
    timer.SetDuration(sec);
    g_timer_seen_rev = 0xFFFFFFFFu;
    TimerRender();
}

void TimerStep(int delta) {
    TimerApp& timer = TimerApp::GetInstance();
    const int total = std::clamp(timer.Get().total_seconds + delta, 60, 3600);
    timer.Stop();
    timer.SetDuration(total);
    g_timer_seen_rev = 0xFFFFFFFFu;
    TimerRender();
}

void OnTimerPlus(lv_event_t*) { TimerStep(60); }
void OnTimerMinus(lv_event_t*) { TimerStep(-60); }

void CreateTimerPage(lv_obj_t* parent) {
    AddBackground(parent);
    CreateStatusBar(parent);
    CreateHeader(parent, "计时器");

    lv_obj_t* arc = lv_arc_create(parent);
    lv_obj_set_size(arc, 214, 214);
    lv_obj_align(arc, LV_ALIGN_TOP_MID, 0, 94);
    lv_obj_set_style_bg_opa(arc, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(arc, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(arc, 0, LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc, 11, LV_PART_MAIN);
    lv_obj_set_style_arc_color(arc, lv_color_hex(0xF0E1D8), LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(arc, true, LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc, 11, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(arc, C_SALMON, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(arc, true, LV_PART_INDICATOR);
    lv_obj_remove_style(arc, nullptr, LV_PART_KNOB);
    lv_obj_remove_flag(arc, LV_OBJ_FLAG_CLICKABLE);
    lv_arc_set_bg_angles(arc, 0, 360);
    lv_arc_set_rotation(arc, 270);
    lv_arc_set_range(arc, 0, 100);
    lv_arc_set_value(arc, 100);
    g_timer_arc = arc;

    g_timer_task = MakeText(arc, "倒计时", C_MUTED, TextSize::kSmall, true);
    lv_obj_set_width(g_timer_task, 160);
    lv_obj_set_style_text_align(g_timer_task, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(g_timer_task, LV_LABEL_LONG_DOT);
    lv_obj_align(g_timer_task, LV_ALIGN_CENTER, 0, -56);

    g_timer_digits = MakeDigits(arc, "05:00", C_SOFT, 48);
    lv_obj_align(g_timer_digits, LV_ALIGN_CENTER, 0, -2);

    g_timer_state = MakeText(arc, "准备就绪", C_MUTED, TextSize::kSmall, true);
    lv_obj_set_width(g_timer_state, 168);
    lv_obj_set_style_text_align(g_timer_state, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(g_timer_state, LV_LABEL_LONG_DOT);
    lv_obj_align(g_timer_state, LV_ALIGN_CENTER, 0, 44);

    /* 预设时长：4 列 */
    for (int i = 0; i < kPresetCount; ++i) {
        lv_obj_t* card = MakeCard(parent, 104, 42, 14);
        lv_obj_set_pos(card, 20 + i * 112, 318);
        EnableClick(card, OnTimerPreset,
                    reinterpret_cast<void*>(static_cast<intptr_t>(kPresetSec[i])));
        g_preset_cards[i] = card;
        g_preset_labels[i] = MakeText(card, kPresetText[i], C_MUTED, TextSize::kSmall, true);
        lv_obj_center(g_preset_labels[i]);
    }

    /* 时长微调 */
    lv_obj_t* minus = MakeStepButton(parent, "-1分", OnTimerMinus, nullptr, 72, 40);
    lv_obj_set_pos(minus, 114, 368);
    g_timer_duration = MakeDigits(parent, "05:00", C_SOFT, 28);
    lv_obj_align(g_timer_duration, LV_ALIGN_TOP_MID, 0, 372);
    lv_obj_t* plus = MakeStepButton(parent, "+1分", OnTimerPlus, nullptr, 72, 40);
    lv_obj_set_pos(plus, 294, 368);

    /* 底部主/次操作按钮：左右内缩 36px 避开底部圆角 */
    lv_obj_t* start = MakePrimaryButton(parent, 198, 44, "开始", OnTimerStartPause, nullptr, 22);
    lv_obj_set_pos(start, 36, 418);
    g_timer_toggle = lv_obj_get_child(start, 0);

    lv_obj_t* reset = MakeGhostButton(parent, 198, 44, "重置", OnTimerReset, nullptr, 22);
    lv_obj_set_pos(reset, 246, 418);
    g_timer_reset_label = lv_obj_get_child(reset, 0);

    g_timer_seen_rev = 0xFFFFFFFFu;
    TimerRender();
}

/* ================= 闹钟 ================= */
constexpr int kAlarmRowHeight = 64;
constexpr int kAlarmRowGap = 8;

lv_obj_t* g_alarm_list = nullptr;
lv_obj_t* g_alarm_note = nullptr;
lv_obj_t* g_alarm_empty = nullptr;
lv_obj_t* g_alarm_editor = nullptr;
lv_obj_t* g_alarm_edit_time = nullptr;
lv_obj_t* g_alarm_edit_title = nullptr;
lv_obj_t* g_alarm_repeat_btns[3] = {};
lv_obj_t* g_alarm_repeat_labels[3] = {};
constexpr std::uint8_t kRepeatMasks[3] = {0x00, 0x3E, 0x41};
constexpr const char* kRepeatNames[3] = {"每天", "工作日", "周末"};

std::uint64_t g_alarm_edit_id = 0;
int g_alarm_edit_hour = 7;
int g_alarm_edit_minute = 0;
std::uint8_t g_alarm_edit_mask = 0;
unsigned g_alarm_revision = 0xFFFFFFFFu;

void AlarmEditorRender() {
    if (g_alarm_edit_time != nullptr && lv_obj_is_valid(g_alarm_edit_time)) {
        char buf[12];
        std::snprintf(buf, sizeof(buf), "%02d:%02d", g_alarm_edit_hour, g_alarm_edit_minute);
        SetLabelIfChanged(g_alarm_edit_time, buf);
    }
    SetLabelIfChanged(g_alarm_edit_title, g_alarm_edit_id != 0 ? "编辑闹钟" : "添加闹钟");
    for (int i = 0; i < 3; ++i) {
        if (g_alarm_repeat_btns[i] == nullptr || !lv_obj_is_valid(g_alarm_repeat_btns[i])) {
            continue;
        }
        const bool active = (i == 0 && (g_alarm_edit_mask == 0 || g_alarm_edit_mask == 0x7F)) ||
                            (i > 0 && g_alarm_edit_mask == kRepeatMasks[i]);
        lv_obj_set_style_bg_color(g_alarm_repeat_btns[i], active ? C_CARAMEL_SOFT : C_SURFACE, 0);
        lv_obj_set_style_border_color(g_alarm_repeat_btns[i], active ? C_YELLOW : C_LINE, 0);
        if (g_alarm_repeat_labels[i] != nullptr && lv_obj_is_valid(g_alarm_repeat_labels[i])) {
            lv_obj_set_style_text_color(g_alarm_repeat_labels[i],
                                        active ? lv_color_hex(0x9A692C) : C_MUTED, 0);
        }
    }
}

void AlarmEditorHide() {
    if (g_alarm_editor != nullptr && lv_obj_is_valid(g_alarm_editor)) {
        lv_obj_add_flag(g_alarm_editor, LV_OBJ_FLAG_HIDDEN);
    }
    g_alarm_edit_id = 0;
}

void AlarmEditorShow(std::uint64_t id) {
    const auto alarms = AlarmApp::GetInstance().List();
    const AlarmApp::Alarm* target = nullptr;
    for (const auto& alarm : alarms) {
        if (alarm.id == id && id != 0) {
            target = &alarm;
            break;
        }
    }
    if (target != nullptr) {
        g_alarm_edit_hour = target->hour;
        g_alarm_edit_minute = target->minute;
        g_alarm_edit_mask = target->weekday_mask;
        g_alarm_edit_id = target->id;
    } else {
        struct tm tmv{};
        if (LocalTimeNow(tmv)) {
            g_alarm_edit_hour = (tmv.tm_hour + 1) % 24;
        } else {
            g_alarm_edit_hour = 7;
        }
        g_alarm_edit_minute = 0;
        g_alarm_edit_mask = 0;
        g_alarm_edit_id = 0;
    }
    AlarmEditorRender();
    if (g_alarm_editor != nullptr && lv_obj_is_valid(g_alarm_editor)) {
        lv_obj_remove_flag(g_alarm_editor, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(g_alarm_editor);
    }
}

void OnAlarmHourStep(lv_event_t* e) {
    const int d = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    g_alarm_edit_hour = (g_alarm_edit_hour + d + 24) % 24;
    AlarmEditorRender();
}

void OnAlarmMinuteStep(lv_event_t* e) {
    const int d = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    g_alarm_edit_minute = (g_alarm_edit_minute + d + 60) % 60;
    AlarmEditorRender();
}

void OnAlarmRepeatSelect(lv_event_t* e) {
    const int idx = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (idx >= 0 && idx < 3) {
        g_alarm_edit_mask = kRepeatMasks[idx];
        AlarmEditorRender();
    }
}

void OnAlarmEditorCancel(lv_event_t*) { AlarmEditorHide(); }

void OnAlarmEditorSave(lv_event_t*) {
    AlarmApp& app = AlarmApp::GetInstance();
    if (g_alarm_edit_id != 0) {
        app.UpdateById(g_alarm_edit_id, g_alarm_edit_hour, g_alarm_edit_minute, "",
                       g_alarm_edit_mask);
    } else {
        app.Add(g_alarm_edit_hour, g_alarm_edit_minute, "", g_alarm_edit_mask);
    }
    AlarmEditorHide();
    AlarmRender();
}

void OnAlarmToggle(lv_event_t* e) {
    const auto id =
        static_cast<std::uint64_t>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(e)));
    AlarmApp& app = AlarmApp::GetInstance();
    for (const auto& alarm : app.List()) {
        if (alarm.id == id) {
            app.SetEnabledById(id, !alarm.enabled);
            AlarmRender();
            return;
        }
    }
}

void OnAlarmDelete(lv_event_t* e) {
    const auto id =
        static_cast<std::uint64_t>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(e)));
    AlarmApp::GetInstance().RemoveById(id);
    AlarmRender();
}

void OnAlarmEdit(lv_event_t* e) {
    const auto id =
        static_cast<std::uint64_t>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(e)));
    AlarmEditorShow(id);
}

void OnAlarmAdd(lv_event_t*) { AlarmEditorShow(0); }

void AlarmRender() {
    AlarmApp& app = AlarmApp::GetInstance();
    g_alarm_revision = app.Revision();
    if (g_alarm_list == nullptr || !lv_obj_is_valid(g_alarm_list)) {
        return;
    }
    lv_obj_clean(g_alarm_list);
    const auto alarms = app.List();

    if (g_alarm_empty != nullptr && lv_obj_is_valid(g_alarm_empty)) {
        if (alarms.empty()) {
            lv_obj_remove_flag(g_alarm_empty, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(g_alarm_empty, LV_OBJ_FLAG_HIDDEN);
        }
    }

    int enabled_count = 0;
    for (size_t i = 0; i < alarms.size(); ++i) {
        const auto& alarm = alarms[i];
        if (alarm.enabled) {
            ++enabled_count;
        }
        lv_obj_t* card = MakeCard(g_alarm_list, 440, kAlarmRowHeight, 16);
        lv_obj_set_pos(card, 0, static_cast<int>(i) * (kAlarmRowHeight + kAlarmRowGap));
        EnableClick(card, OnAlarmEdit, reinterpret_cast<void*>(static_cast<uintptr_t>(alarm.id)));
        if (!alarm.enabled) {
            lv_obj_set_style_bg_color(card, C_SOFTBG, 0);
        }

        char tbuf[12];
        std::snprintf(tbuf, sizeof(tbuf), "%02d:%02d", alarm.hour, alarm.minute);
        lv_obj_t* time_label = MakeDigits(card, tbuf, alarm.enabled ? C_SOFT : C_DIM, 28);
        lv_obj_align(time_label, LV_ALIGN_LEFT_MID, 14, 0);

        std::string sub = alarm.label + " · " + AlarmApp::RepeatText(alarm.weekday_mask);
        lv_obj_t* label =
            MakeText(card, sub.c_str(), alarm.enabled ? C_MUTED : C_DIM, TextSize::kSmall, false);
        lv_obj_set_width(label, 198);
        lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
        lv_obj_align(label, LV_ALIGN_LEFT_MID, 112, 0);

        lv_obj_t* del =
            MakeIconButton(card, MATERIAL_SYMBOLS_DELETE, lv_color_hex(0xA69688), OnAlarmDelete,
                           reinterpret_cast<void*>(static_cast<uintptr_t>(alarm.id)), 40);
        lv_obj_align(del, LV_ALIGN_RIGHT_MID, -70, 0);
        lv_obj_clear_flag(del, LV_OBJ_FLAG_EVENT_BUBBLE);

        lv_obj_t* sw = MakeSwitch(card, alarm.enabled, nullptr);
        lv_obj_add_event_cb(sw, OnAlarmToggle, LV_EVENT_CLICKED,
                            reinterpret_cast<void*>(static_cast<uintptr_t>(alarm.id)));
        lv_obj_align(sw, LV_ALIGN_RIGHT_MID, -12, 0);
        lv_obj_clear_flag(sw, LV_OBJ_FLAG_EVENT_BUBBLE);
    }

    if (g_alarm_note != nullptr && lv_obj_is_valid(g_alarm_note)) {
        if (alarms.empty()) {
            SetLabelIfChanged(g_alarm_note, "还没有闹钟 · 点击下方添加");
        } else {
            const int mins = app.MinutesToNext();
            char buf[96];
            if (mins > 0) {
                if (mins >= 60) {
                    std::snprintf(buf, sizeof(buf), "%d个开启 · %d小时%d分后响铃", enabled_count,
                                  mins / 60, mins % 60);
                } else {
                    std::snprintf(buf, sizeof(buf), "%d个开启 · %d分钟后响铃", enabled_count, mins);
                }
            } else {
                std::snprintf(buf, sizeof(buf), "共 %d 个闹钟 · 全部已关闭",
                              static_cast<int>(alarms.size()));
            }
            SetLabelIfChanged(g_alarm_note, buf);
        }
    }
}

void CreateAlarmPage(lv_obj_t* parent) {
    AddBackground(parent);
    CreateStatusBar(parent);
    CreateHeader(parent, "闹钟");

    lv_obj_t* summary = MakeTintCard(parent, 440, 58, 18, C_GREEN_SOFT, C_GREEN);
    lv_obj_set_pos(summary, 20, 94);
    lv_obj_t* ai = MakeIcon(summary, MATERIAL_SYMBOLS_ALARM, C_GREEN);
    lv_obj_align(ai, LV_ALIGN_LEFT_MID, 14, 0);
    lv_obj_t* now = MakeDigits(summary, "--:--", C_SOFT, 28);
    lv_obj_align(now, LV_ALIGN_LEFT_MID, 54, 0);
    RegisterClock(now, nullptr);
    RefreshClocks(true);

    g_alarm_note = MakeText(summary, "还没有闹钟", lv_color_hex(0x4F745F), TextSize::kSmall, false);
    lv_obj_set_width(g_alarm_note, 260);
    lv_label_set_long_mode(g_alarm_note, LV_LABEL_LONG_DOT);
    lv_obj_align(g_alarm_note, LV_ALIGN_RIGHT_MID, -14, 0);

    g_alarm_list = lv_obj_create(parent);
    Reset(g_alarm_list);
    lv_obj_set_pos(g_alarm_list, 20, 160);
    lv_obj_set_size(g_alarm_list, 440, 248);
    lv_obj_add_flag(g_alarm_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(g_alarm_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(g_alarm_list, LV_SCROLLBAR_MODE_OFF);

    g_alarm_empty = MakeText(parent, "还没有闹钟，点下方按钮添加", C_DIM, TextSize::kBody, true);
    lv_obj_align(g_alarm_empty, LV_ALIGN_TOP_MID, 0, 264);

    /* 底部按钮：左右内缩 36px 避开底部圆角 */
    lv_obj_t* add = MakePrimaryButton(parent, 408, 44, "+ 添加闹钟", OnAlarmAdd, nullptr, 22);
    lv_obj_set_pos(add, 36, 418);

    /* 复用编辑弹层（预建隐藏，支持小时 +/-、分钟 +/-1 & +/-5 与重复周期） */
    g_alarm_editor = MakeRect(parent, 480, 480, lv_color_hex(0x3C2E24), 0, 110);
    lv_obj_set_pos(g_alarm_editor, 0, 0);
    EnableClick(g_alarm_editor, OnAlarmEditorCancel, nullptr);

    lv_obj_t* card = MakeCard(g_alarm_editor, 420, 326, 22);
    lv_obj_center(card);
    EnableClick(card, nullptr);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_EVENT_BUBBLE);

    g_alarm_edit_title = MakeText(card, "添加闹钟", C_SOFT, TextSize::kBody, false);
    lv_obj_align(g_alarm_edit_title, LV_ALIGN_TOP_LEFT, 20, 14);
    g_alarm_edit_time = MakeDigits(card, "07:00", C_SOFT, 48);
    lv_obj_align(g_alarm_edit_time, LV_ALIGN_TOP_MID, 0, 40);

    /* 小时 +/- 与 分钟 -5 / -1 / +1 / +5 */
    lv_obj_t* h_lbl = MakeText(card, "时", C_MUTED, TextSize::kSmall, true);
    lv_obj_set_pos(h_lbl, 22, 116);
    lv_obj_t* h_dn = MakeStepButton(card, "-1", OnAlarmHourStep,
                                    reinterpret_cast<void*>(static_cast<intptr_t>(-1)), 54, 42);
    lv_obj_set_pos(h_dn, 52, 106);
    lv_obj_t* h_up = MakeStepButton(card, "+1", OnAlarmHourStep,
                                    reinterpret_cast<void*>(static_cast<intptr_t>(1)), 54, 42);
    lv_obj_set_pos(h_up, 112, 106);

    lv_obj_t* m_lbl = MakeText(card, "分", C_MUTED, TextSize::kSmall, true);
    lv_obj_set_pos(m_lbl, 182, 116);
    lv_obj_t* m_m5 = MakeStepButton(card, "-5", OnAlarmMinuteStep,
                                    reinterpret_cast<void*>(static_cast<intptr_t>(-5)), 48, 42);
    lv_obj_set_pos(m_m5, 206, 106);
    lv_obj_t* m_m1 = MakeStepButton(card, "-1", OnAlarmMinuteStep,
                                    reinterpret_cast<void*>(static_cast<intptr_t>(-1)), 46, 42);
    lv_obj_set_pos(m_m1, 258, 106);
    lv_obj_t* m_p1 = MakeStepButton(card, "+1", OnAlarmMinuteStep,
                                    reinterpret_cast<void*>(static_cast<intptr_t>(1)), 46, 42);
    lv_obj_set_pos(m_p1, 308, 106);
    lv_obj_t* m_p5 = MakeStepButton(card, "+5", OnAlarmMinuteStep,
                                    reinterpret_cast<void*>(static_cast<intptr_t>(5)), 48, 42);
    lv_obj_set_pos(m_p5, 358, 106);

    /* 重复周期选择：每天 / 工作日 / 周末 */
    for (int i = 0; i < 3; ++i) {
        lv_obj_t* rb = MakeCard(card, 120, 42, 14);
        lv_obj_set_pos(rb, 20 + i * 130, 170);
        EnableClick(rb, OnAlarmRepeatSelect, reinterpret_cast<void*>(static_cast<intptr_t>(i)));
        g_alarm_repeat_btns[i] = rb;
        g_alarm_repeat_labels[i] = MakeText(rb, kRepeatNames[i], C_MUTED, TextSize::kBody, true);
        lv_obj_center(g_alarm_repeat_labels[i]);
    }

    lv_obj_t* cancel = MakeGhostButton(card, 184, 44, "取消", OnAlarmEditorCancel, nullptr, 20);
    lv_obj_set_pos(cancel, 20, 260);
    lv_obj_t* save = MakePrimaryButton(card, 184, 44, "保存", OnAlarmEditorSave, nullptr, 20);
    lv_obj_set_pos(save, 216, 260);

    lv_obj_add_flag(g_alarm_editor, LV_OBJ_FLAG_HIDDEN);
    AlarmRender();
}

/* ================= 天气 ================= */
constexpr int kWeatherHours = 6; /* 6 列宽敞排版，不出现空的第 8 列 */
constexpr int kWeatherDays = 4;
constexpr int kWeatherBarW = 176;

lv_obj_t* g_weather_temp = nullptr;
lv_obj_t* g_weather_desc = nullptr;
lv_obj_t* g_weather_place = nullptr;
lv_obj_t* g_weather_icon = nullptr;
lv_obj_t* g_weather_metrics = nullptr;
lv_obj_t* g_weather_updated = nullptr;
lv_obj_t* g_weather_mode = nullptr;
lv_obj_t* g_weather_hour_label[kWeatherHours] = {};
lv_obj_t* g_weather_hour_icon[kWeatherHours] = {};
lv_obj_t* g_weather_hour_temp[kWeatherHours] = {};
lv_obj_t* g_weather_day_label[kWeatherDays] = {};
lv_obj_t* g_weather_day_icon[kWeatherDays] = {};
lv_obj_t* g_weather_day_bar[kWeatherDays] = {};
lv_obj_t* g_weather_day_range[kWeatherDays] = {};
lv_obj_t* g_weather_sheet = nullptr;
unsigned g_weather_revision = 0xFFFFFFFFu;
int g_weather_return_seconds = -1;

const char* WeatherSymbol(int code) {
    if (code == 0)
        return MATERIAL_SYMBOLS_BRIGHTNESS_6;
    if (code >= 95)
        return MATERIAL_SYMBOLS_WARNING;
    if (code >= 51)
        return MATERIAL_SYMBOLS_CLOUD_DOWNLOAD;
    return MATERIAL_SYMBOLS_CLOUD_OFF;
}

void WeatherRender() {
    WeatherApp& weather = WeatherApp::GetInstance();
    g_weather_revision = weather.Revision();
    const WeatherApp::Snapshot snapshot = weather.GetSnapshot();
    const WeatherApp::Data& data = snapshot.data;
    const WeatherApp::Status status = snapshot.status;

    char temp_text[16] = "--°";
    std::string desc_text = "暂未获取";
    std::string place_text = weather.City();
    std::string metrics_text;
    std::string updated_text;
    const char* symbol = MATERIAL_SYMBOLS_BRIGHTNESS_6;
    bool has_error = false;

    if (status == WeatherApp::Status::kError) {
        place_text = "获取失败：" + snapshot.error;
        desc_text = "点右上角重试";
        has_error = true;
    } else if (status == WeatherApp::Status::kLoading) {
        place_text = weather.City() + " · 正在更新…";
        if (data.valid) {
            std::snprintf(temp_text, sizeof(temp_text), "%.0f°", data.temp_c);
            desc_text = data.desc;
        } else {
            desc_text = "加载中…";
        }
    } else if (data.valid) {
        std::snprintf(temp_text, sizeof(temp_text), "%.0f°", data.temp_c);
        desc_text = data.desc;
        place_text = data.city;
        if (!data.region.empty()) {
            place_text += "·" + data.region;
        }
        if (data.humidity >= 0) {
            metrics_text += "湿度 " + std::to_string(data.humidity) + "%";
        }
        if (!data.wind_text.empty()) {
            if (!metrics_text.empty())
                metrics_text += " · ";
            metrics_text += data.wind_text;
        }
        if (data.aqi >= 0) {
            if (!metrics_text.empty())
                metrics_text += " · ";
            metrics_text += "AQI " + std::to_string(data.aqi);
        }
        if (!data.fetched.empty()) {
            updated_text = data.fetched.substr(0, 5) + " 更新";
        }
        symbol = WeatherSymbol(data.code);
    } else {
        place_text = "点右上角刷新获取实时天气";
    }

    SetLabelIfChanged(g_weather_temp, temp_text);
    SetLabelIfChanged(g_weather_desc, desc_text.c_str());
    if (g_weather_place != nullptr && lv_obj_is_valid(g_weather_place)) {
        SetLabelIfChanged(g_weather_place, place_text.c_str());
        lv_obj_set_style_text_color(g_weather_place, has_error ? C_DANGER : C_MUTED, 0);
    }
    SetLabelIfChanged(g_weather_icon, symbol);
    SetLabelIfChanged(g_weather_metrics, metrics_text.c_str());
    SetLabelIfChanged(g_weather_updated, updated_text.c_str());

    g_weather_return_seconds = weather.SecondsUntilLocalReturn();
    if (g_weather_mode != nullptr && lv_obj_is_valid(g_weather_mode)) {
        char entry[112];
        const std::string city = data.valid ? data.city : weather.City();
        if (g_weather_return_seconds > 0) {
            std::snprintf(entry, sizeof(entry), "%s · 临时（%d:%02d后返回）", city.c_str(),
                          g_weather_return_seconds / 60, g_weather_return_seconds % 60);
            SetLabelIfChanged(g_weather_mode, entry);
            lv_obj_set_style_text_color(g_weather_mode, C_SALMON, 0);
        } else {
            std::snprintf(entry, sizeof(entry), "%s · %s（点击切换城市）", city.c_str(),
                          weather.IsTemporary() ? "临时查询" : "常驻城市");
            SetLabelIfChanged(g_weather_mode, entry);
            lv_obj_set_style_text_color(g_weather_mode, C_TEXT, 0);
        }
    }

    for (int i = 0; i < kWeatherHours; ++i) {
        if (g_weather_hour_label[i] == nullptr || !lv_obj_is_valid(g_weather_hour_label[i])) {
            continue;
        }
        if (i < static_cast<int>(data.hourly.size())) {
            const auto& h = data.hourly[static_cast<size_t>(i)];
            char t[16];
            std::snprintf(t, sizeof(t), "%.0f°", h.temp_c);
            SetLabelIfChanged(g_weather_hour_label[i], h.label.c_str());
            SetLabelIfChanged(g_weather_hour_icon[i], WeatherSymbol(h.code));
            SetLabelIfChanged(g_weather_hour_temp[i], t);
        } else {
            SetLabelIfChanged(g_weather_hour_label[i], "--");
            SetLabelIfChanged(g_weather_hour_icon[i], "");
            SetLabelIfChanged(g_weather_hour_temp[i], "--");
        }
    }

    /* 修复原 Bug：用有效初值求真实四天最小/最高温（兼容 0°C 与负温） */
    bool has_range = false;
    double lo = 0.0;
    double hi = 0.0;
    for (const auto& day : data.days) {
        if (!has_range) {
            lo = day.min_c;
            hi = day.max_c;
            has_range = true;
        } else {
            lo = std::min(lo, day.min_c);
            hi = std::max(hi, day.max_c);
        }
    }
    const double span = (has_range && hi > lo) ? (hi - lo) : 1.0;

    for (int i = 0; i < kWeatherDays; ++i) {
        if (g_weather_day_label[i] == nullptr || !lv_obj_is_valid(g_weather_day_label[i])) {
            continue;
        }
        if (i < static_cast<int>(data.days.size())) {
            const auto& day = data.days[static_cast<size_t>(i)];
            char range[32];
            std::snprintf(range, sizeof(range), "%.0f° / %.0f°", day.min_c, day.max_c);
            SetLabelIfChanged(g_weather_day_label[i], day.label.c_str());
            SetLabelIfChanged(g_weather_day_icon[i], WeatherSymbol(day.code));
            SetLabelIfChanged(g_weather_day_range[i], range);
            int x = static_cast<int>((day.min_c - lo) / span * kWeatherBarW);
            int w = static_cast<int>((day.max_c - day.min_c) / span * kWeatherBarW);
            w = std::clamp(w, 12, kWeatherBarW);
            x = std::clamp(x, 0, kWeatherBarW - w);
            lv_obj_set_x(g_weather_day_bar[i], x);
            lv_obj_set_width(g_weather_day_bar[i], w);
            lv_obj_clear_flag(g_weather_day_bar[i], LV_OBJ_FLAG_HIDDEN);
        } else {
            SetLabelIfChanged(g_weather_day_label[i], "--");
            SetLabelIfChanged(g_weather_day_icon[i], "");
            SetLabelIfChanged(g_weather_day_range[i], "--");
            lv_obj_add_flag(g_weather_day_bar[i], LV_OBJ_FLAG_HIDDEN);
        }
    }

    /* 同步首页天气小卡 */
    SetLabelIfChanged(g_home_weather_city, data.valid ? data.city.c_str() : weather.City().c_str());
    SetLabelIfChanged(g_home_weather_temp, temp_text);
    SetLabelIfChanged(g_home_weather_desc, desc_text.c_str());
    SetLabelIfChanged(g_home_weather_icon, symbol);
}

void WeatherSheetHide() {
    if (g_weather_sheet != nullptr && lv_obj_is_valid(g_weather_sheet)) {
        lv_obj_add_flag(g_weather_sheet, LV_OBJ_FLAG_HIDDEN);
    }
}

void OnWeatherRefresh(lv_event_t*) {
    WeatherApp::GetInstance().RequestRefresh(true);
    WeatherRender();
}

void OnWeatherSheetOpen(lv_event_t*) {
    if (g_weather_sheet != nullptr && lv_obj_is_valid(g_weather_sheet)) {
        lv_obj_remove_flag(g_weather_sheet, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(g_weather_sheet);
    }
}

void OnWeatherSheetClose(lv_event_t*) { WeatherSheetHide(); }

void OnWeatherPickCity(lv_event_t* e) {
    const char* city = static_cast<const char*>(lv_event_get_user_data(e));
    if (city != nullptr) {
        WeatherApp::GetInstance().QueryCity(city);
    }
    WeatherSheetHide();
    WeatherRender();
}

void OnWeatherReturnLocal(lv_event_t*) {
    WeatherApp::GetInstance().ReturnToLocal();
    WeatherSheetHide();
    WeatherRender();
}

void OnWeatherSetLocal(lv_event_t*) {
    WeatherApp& w = WeatherApp::GetInstance();
    w.SetLocalCity(w.City());
    WeatherSheetHide();
    WeatherRender();
}

void CreateWeatherPage(lv_obj_t* parent) {
    AddBackground(parent);
    CreateStatusBar(parent);
    CreateHeader(parent, "天气", OnWeatherRefresh, MATERIAL_SYMBOLS_REFRESH);

    /* 实时天气主卡 */
    lv_obj_t* now = MakeTintCard(parent, 440, 114, 20, C_BLUE_SOFT, C_BLUE);
    lv_obj_set_pos(now, 20, 92);

    g_weather_temp = MakeDigits(now, "--°", C_SOFT, 48);
    lv_obj_align(g_weather_temp, LV_ALIGN_TOP_LEFT, 16, 4);

    g_weather_desc = MakeText(now, "加载中…", lv_color_hex(0x496F85), TextSize::kBody, false);
    lv_obj_set_width(g_weather_desc, 190);
    lv_label_set_long_mode(g_weather_desc, LV_LABEL_LONG_DOT);
    lv_obj_align(g_weather_desc, LV_ALIGN_TOP_LEFT, 128, 12);

    g_weather_place = MakeText(now, "正在获取…", C_MUTED, TextSize::kSmall, false);
    lv_obj_set_width(g_weather_place, 210);
    lv_label_set_long_mode(g_weather_place, LV_LABEL_LONG_DOT);
    lv_obj_align(g_weather_place, LV_ALIGN_TOP_LEFT, 128, 38);

    g_weather_metrics = MakeText(now, "", C_MUTED, TextSize::kSmall, false);
    lv_obj_set_width(g_weather_metrics, 320);
    lv_label_set_long_mode(g_weather_metrics, LV_LABEL_LONG_DOT);
    lv_obj_align(g_weather_metrics, LV_ALIGN_BOTTOM_LEFT, 16, -12);

    lv_obj_t* icon_bg = MakeRect(now, 58, 58, C_WHITE, LV_RADIUS_CIRCLE, 220);
    lv_obj_align(icon_bg, LV_ALIGN_TOP_RIGHT, -16, 12);
    g_weather_icon = MakeIcon(icon_bg, MATERIAL_SYMBOLS_BRIGHTNESS_6, C_BLUE);
    lv_obj_center(g_weather_icon);

    g_weather_updated = MakeText(now, "", C_MUTED, TextSize::kSmall, false);
    lv_obj_align(g_weather_updated, LV_ALIGN_BOTTOM_RIGHT, -14, -12);

    /* 城市选择条 */
    lv_obj_t* city = MakeCard(parent, 440, 42, 14);
    lv_obj_set_pos(city, 20, 212);
    EnableClick(city, OnWeatherSheetOpen, nullptr);
    lv_obj_t* pin = MakeIcon20(city, MATERIAL_SYMBOLS_LOCATION_ON, C_BLUE);
    lv_obj_align(pin, LV_ALIGN_LEFT_MID, 12, 0);
    g_weather_mode = MakeText(city, "点击切换城市", C_TEXT, TextSize::kSmall, false);
    lv_obj_set_width(g_weather_mode, 354);
    lv_label_set_long_mode(g_weather_mode, LV_LABEL_LONG_DOT);
    lv_obj_align(g_weather_mode, LV_ALIGN_LEFT_MID, 42, 0);
    lv_obj_t* chevron = MakeIcon20(city, MATERIAL_SYMBOLS_KEYBOARD_ARROW_DOWN, C_DIM);
    lv_obj_align(chevron, LV_ALIGN_RIGHT_MID, -12, 0);

    /* 逐小时预报卡片（6 列，清晰不拥挤） */
    lv_obj_t* hcard = MakeCard(parent, 440, 78, 16);
    lv_obj_set_pos(hcard, 20, 260);
    const int col_w = 424 / kWeatherHours;
    for (int i = 0; i < kWeatherHours; ++i) {
        const int cx = 8 + col_w * i + col_w / 2 - 220;
        g_weather_hour_label[i] = MakeText(hcard, "--", C_MUTED, TextSize::kSmall, true);
        lv_obj_align(g_weather_hour_label[i], LV_ALIGN_TOP_MID, cx, 6);
        g_weather_hour_icon[i] = MakeIcon20(hcard, "", C_BLUE);
        lv_obj_align(g_weather_hour_icon[i], LV_ALIGN_CENTER, cx, 2);
        g_weather_hour_temp[i] = MakeText(hcard, "--", C_SOFT, TextSize::kSmall, true);
        lv_obj_align(g_weather_hour_temp[i], LV_ALIGN_BOTTOM_MID, cx, -6);
    }

    /* 未来四天预报卡片（底部圆角安全内缩） */
    lv_obj_t* dcard = MakeCard(parent, 420, 114, 22);
    lv_obj_set_pos(dcard, 30, 344);
    for (int i = 0; i < kWeatherDays; ++i) {
        const int y = 8 + i * 25;
        g_weather_day_label[i] = MakeText(dcard, "--", C_TEXT, TextSize::kSmall, false);
        lv_obj_set_pos(g_weather_day_label[i], 14, y);
        g_weather_day_icon[i] = MakeIcon20(dcard, MATERIAL_SYMBOLS_CLOUD_OFF, C_BLUE);
        lv_obj_set_pos(g_weather_day_icon[i], 64, y - 2);

        lv_obj_t* track = MakeRect(dcard, kWeatherBarW, 7, lv_color_hex(0xEFE3D6), 4);
        lv_obj_set_pos(track, 108, y + 6);
        g_weather_day_bar[i] = MakeGradRect(track, 60, 7, 4, C_BLUE, C_SALMON);
        lv_obj_set_style_bg_grad_dir(g_weather_day_bar[i], LV_GRAD_DIR_HOR, 0);
        lv_obj_align(g_weather_day_bar[i], LV_ALIGN_LEFT_MID, 0, 0);
        lv_obj_add_flag(g_weather_day_bar[i], LV_OBJ_FLAG_HIDDEN);

        g_weather_day_range[i] = MakeText(dcard, "--", C_MUTED, TextSize::kSmall, false);
        lv_obj_align(g_weather_day_range[i], LV_ALIGN_TOP_RIGHT, -14, y);
    }

    /* 城市快速选择弹层（内置 8 个常用城市 + 返回本地 + 设为常驻） */
    g_weather_sheet = MakeRect(parent, 480, 480, lv_color_hex(0x3C2E24), 0, 110);
    lv_obj_set_pos(g_weather_sheet, 0, 0);
    EnableClick(g_weather_sheet, OnWeatherSheetClose, nullptr);

    lv_obj_t* panel = MakeCard(g_weather_sheet, 416, 332, 22);
    lv_obj_center(panel);
    EnableClick(panel, nullptr);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_EVENT_BUBBLE);

    lv_obj_t* st = MakeText(panel, "选择城市", C_SOFT, TextSize::kBody, false);
    lv_obj_set_pos(st, 20, 16);

    static const char* kHotCities[8] = {"北京", "上海", "广州", "深圳",
                                        "杭州", "成都", "武汉", "西安"};
    for (int i = 0; i < 8; ++i) {
        const int col = i % 4;
        const int row = i / 4;
        lv_obj_t* cb = MakeCard(panel, 88, 46, 14);
        lv_obj_set_pos(cb, 20 + col * 96, 54 + row * 56);
        lv_obj_set_style_bg_color(cb, C_BLUE_SOFT, 0);
        EnableClick(cb, OnWeatherPickCity, const_cast<char*>(kHotCities[i]));
        lv_obj_t* cl = MakeText(cb, kHotCities[i], lv_color_hex(0x41677C), TextSize::kBody, true);
        lv_obj_center(cl);
    }

    lv_obj_t* ret_local =
        MakeGhostButton(panel, 182, 44, "返回本地", OnWeatherReturnLocal, nullptr, 16);
    lv_obj_set_pos(ret_local, 20, 180);
    lv_obj_t* set_local =
        MakePrimaryButton(panel, 182, 44, "设为常驻", OnWeatherSetLocal, nullptr, 16);
    lv_obj_set_pos(set_local, 214, 180);
    lv_obj_t* close = MakeGhostButton(panel, 376, 44, "关闭", OnWeatherSheetClose, nullptr, 16);
    lv_obj_set_pos(close, 20, 268);

    lv_obj_add_flag(g_weather_sheet, LV_OBJ_FLAG_HIDDEN);

    WeatherRender();
    WeatherApp::GetInstance().RequestRefresh(false);
}

/* ================= 全局复用音量弹层（挂在 OverlayLayer） ================= */
lv_obj_t* g_vol_modal = nullptr;
lv_obj_t* g_vol_digits = nullptr;
lv_obj_t* g_vol_bar = nullptr;
lv_obj_t* g_music_vol_btn_label = nullptr;
lv_obj_t* g_settings_vol_val = nullptr;

music::MusicApp& Music() {
    auto& app = music::MusicApp::Get();
    app.EnsureReady();
    return app;
}

void SyncVolumeLabels() {
    const int vol = Music().Volume();
    char pct[16];
    std::snprintf(pct, sizeof(pct), "%d%%", vol);
    SetLabelIfChanged(g_vol_digits, pct);
    SetLabelIfChanged(g_music_vol_btn_label, pct);
    SetLabelIfChanged(g_settings_vol_val, pct);
    if (g_vol_bar != nullptr && lv_obj_is_valid(g_vol_bar)) {
        lv_obj_set_width(g_vol_bar, std::clamp(vol * 280 / 100, 0, 280));
    }
}

void CloseVolumeModal() {
    if (g_vol_modal != nullptr && lv_obj_is_valid(g_vol_modal)) {
        lv_obj_add_flag(g_vol_modal, LV_OBJ_FLAG_HIDDEN);
    }
}

void OnVolumeStep(lv_event_t* e) {
    const int delta = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    auto& app = Music();
    app.SetVolume(app.Volume() + delta);
    SyncVolumeLabels();
}

void OnVolumeMute(lv_event_t*) {
    auto& app = Music();
    app.SetVolume(app.Volume() > 0 ? 0 : 60);
    SyncVolumeLabels();
}

void OnVolumeClose(lv_event_t*) { CloseVolumeModal(); }

void EnsureVolumeModal() {
    if (g_vol_modal != nullptr && lv_obj_is_valid(g_vol_modal)) {
        return;
    }
    lv_obj_t* host = UiManager::GetInstance().OverlayLayer();
    if (host == nullptr) {
        host = lv_screen_active();
    }
    g_vol_modal = MakeRect(host, 480, 480, lv_color_hex(0x3C2E24), 0, 110);
    lv_obj_set_pos(g_vol_modal, 0, 0);
    EnableClick(g_vol_modal, OnVolumeClose, nullptr);

    lv_obj_t* card = MakeCard(g_vol_modal, 360, 266, 22);
    lv_obj_center(card);
    EnableClick(card, nullptr);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_EVENT_BUBBLE);

    lv_obj_t* t = MakeText(card, "音量调节", C_SOFT, TextSize::kBody, false);
    lv_obj_set_pos(t, 22, 16);

    g_vol_digits = MakeDigits(card, "60%", C_SOFT, 48);
    lv_obj_align(g_vol_digits, LV_ALIGN_TOP_MID, 0, 44);

    lv_obj_t* track = MakeRect(card, 280, 8, C_TRACK, 4);
    lv_obj_align(track, LV_ALIGN_TOP_MID, 0, 114);
    g_vol_bar = MakeRect(track, 168, 8, C_SALMON, 4);
    lv_obj_align(g_vol_bar, LV_ALIGN_LEFT_MID, 0, 0);

    lv_obj_t* dn = MakeStepButton(card, "-10", OnVolumeStep,
                                  reinterpret_cast<void*>(static_cast<intptr_t>(-10)), 86, 46);
    lv_obj_set_pos(dn, 26, 138);
    lv_obj_t* mute = MakeStepButton(card, "静音", OnVolumeMute, nullptr, 92, 46);
    lv_obj_set_pos(mute, 134, 138);
    lv_obj_t* up = MakeStepButton(card, "+10", OnVolumeStep,
                                  reinterpret_cast<void*>(static_cast<intptr_t>(10)), 86, 46);
    lv_obj_set_pos(up, 248, 138);

    lv_obj_t* done = MakePrimaryButton(card, 308, 44, "完成", OnVolumeClose, nullptr, 20);
    lv_obj_set_pos(done, 26, 204);

    lv_obj_add_flag(g_vol_modal, LV_OBJ_FLAG_HIDDEN);
}

void OpenVolumeModal() {
    EnsureVolumeModal();
    SyncVolumeLabels();
    if (g_vol_modal != nullptr && lv_obj_is_valid(g_vol_modal)) {
        lv_obj_remove_flag(g_vol_modal, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(g_vol_modal);
    }
}

void OnOpenVolume(lv_event_t*) { OpenVolumeModal(); }

/* ================= 在线音乐 ================= */
lv_obj_t* g_music_title = nullptr;
lv_obj_t* g_music_artist = nullptr;
lv_obj_t* g_music_duration = nullptr;
lv_obj_t* g_music_position = nullptr;
lv_obj_t* g_music_fill = nullptr;
lv_obj_t* g_music_knob = nullptr;
lv_obj_t* g_music_play_icon = nullptr;
lv_obj_t* g_music_list = nullptr;
lv_obj_t* g_music_search_modal = nullptr;
lv_obj_t* g_music_ta = nullptr;
std::string g_music_rows_key;
int g_music_seen_revision = -1;

void CloseMusicSearch() {
    if (g_music_search_modal != nullptr && lv_obj_is_valid(g_music_search_modal)) {
        lv_obj_add_flag(g_music_search_modal, LV_OBJ_FLAG_HIDDEN);
    }
}

void SubmitMusicQuery(const std::string& query) {
    CloseMusicSearch();
    if (query.empty()) {
        return;
    }
    auto& app = Music();
    if (!app.ApiBase().empty()) {
        app.SearchAndPlayAsync(query);
        MusicRender();
        return;
    }
#ifdef ESP_PLATFORM
    /* 纯云端 MCP 直链模式：触摸搜索/快捷点播直接触发小智云端去调群晖音乐 MCP 再下发直链。 */
    Application::GetInstance().AskText("播放" + query);
    if (g_music_artist != nullptr && lv_obj_is_valid(g_music_artist)) {
        SetLabelIfChanged(g_music_artist, ("正在请小智点播「" + query + "」…").c_str());
        lv_obj_set_style_text_color(g_music_artist, C_MUTED, 0);
    }
#else
    app.SearchAndPlayAsync(query);
    MusicRender();
#endif
}

void OnMusicSearchSubmit(lv_event_t*) {
    std::string q;
    if (g_music_ta != nullptr && lv_obj_is_valid(g_music_ta)) {
        q = lv_textarea_get_text(g_music_ta);
    }
    SubmitMusicQuery(q);
}

void OnMusicSearchHot(lv_event_t* e) {
    const char* q = static_cast<const char*>(lv_event_get_user_data(e));
    if (q != nullptr) {
        SubmitMusicQuery(q);
    }
}

void OnMusicSearchCancel(lv_event_t*) { CloseMusicSearch(); }

void OnMusicSearchOpen(lv_event_t*) {
    if (g_music_search_modal != nullptr && lv_obj_is_valid(g_music_search_modal)) {
        if (g_music_ta != nullptr && lv_obj_is_valid(g_music_ta)) {
            lv_textarea_set_text(g_music_ta, "");
        }
        lv_obj_remove_flag(g_music_search_modal, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(g_music_search_modal);
    }
}

/* 自研轻量触摸软键盘按键回调（不依赖 LV_USE_KEYBOARD，真机/模拟器 100% 稳定可用） */
void OnSoftKeyChar(lv_event_t* e) {
    const char* ch = static_cast<const char*>(lv_event_get_user_data(e));
    if (g_music_ta != nullptr && lv_obj_is_valid(g_music_ta) && ch != nullptr) {
        lv_textarea_add_text(g_music_ta, ch);
    }
}

void OnSoftKeyBackspace(lv_event_t*) {
    if (g_music_ta != nullptr && lv_obj_is_valid(g_music_ta)) {
        lv_textarea_delete_char(g_music_ta);
    }
}

void OnSoftKeyClear(lv_event_t*) {
    if (g_music_ta != nullptr && lv_obj_is_valid(g_music_ta)) {
        lv_textarea_set_text(g_music_ta, "");
    }
}

void OnMusicTrack(lv_event_t* e) {
    const int index = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    auto& app = Music();
    const bool ok = app.NeedConfirm() ? app.ConfirmCandidate(index) : app.PlayIndex(index);
    if (ok) {
        MusicRender();
    }
}

void OnMusicToggle(lv_event_t*) {
    Music().Toggle();
    MusicRender();
}

void OnMusicPrev(lv_event_t*) {
    Music().Previous();
    MusicRender();
}

void OnMusicNext(lv_event_t*) {
    Music().Next();
    MusicRender();
}

void BuildMusicRows() {
    if (g_music_list == nullptr || !lv_obj_is_valid(g_music_list)) {
        return;
    }
    auto& app = Music();
    const std::vector<music::Track> tracks = app.tracks();
    const int current = app.current_index();

    std::string key = std::to_string(current) + '#';
    for (const auto& track : tracks) {
        key += track.id;
        key += '|';
    }
    if (key == g_music_rows_key && lv_obj_get_child_count(g_music_list) > 0) {
        return;
    }
    g_music_rows_key = key;

    lv_obj_clean(g_music_list);
    if (tracks.empty()) {
        lv_obj_t* hint = MakeText(g_music_list, "搜索歌名或歌手，播放队列将显示在这里", C_DIM,
                                  TextSize::kSmall, true);
        lv_obj_center(hint);
        return;
    }

    for (size_t i = 0; i < tracks.size(); ++i) {
        const music::Track& track = tracks[i];
        const bool active = static_cast<int>(i) == current;
        lv_obj_t* row = MakeCard(g_music_list, 440, 48, 14);
        lv_obj_set_pos(row, 0, static_cast<int>(i) * 54);
        if (active) {
            lv_obj_set_style_bg_color(row, C_LILAC_SOFT, 0);
            lv_obj_set_style_border_color(row, C_PURPLE, 0);
        }
        EnableClick(row, OnMusicTrack, reinterpret_cast<void*>(static_cast<intptr_t>(i)));

        const lv_color_t dot_colors[4] = {C_SALMON, C_PURPLE, C_GREEN, C_BLUE};
        lv_obj_t* cover = MakeRect(row, 34, 34, dot_colors[i % 4], 10);
        lv_obj_align(cover, LV_ALIGN_LEFT_MID, 8, 0);
        lv_obj_t* ci = MakeIcon20(
            cover, active ? MATERIAL_SYMBOLS_PLAY_ARROW : MATERIAL_SYMBOLS_MUSIC_NOTE, C_WHITE);
        lv_obj_center(ci);

        lv_obj_t* title =
            MakeText(row, track.title.c_str(), active ? C_PURPLE : C_SOFT, TextSize::kSmall, false);
        lv_obj_set_width(title, 310);
        lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
        lv_obj_align(title, LV_ALIGN_TOP_LEFT, 50, 4);

        lv_obj_t* artist = MakeText(row, track.artist.empty() ? "未知歌手" : track.artist.c_str(),
                                    C_MUTED, TextSize::kSmall, false);
        lv_obj_set_width(artist, 310);
        lv_label_set_long_mode(artist, LV_LABEL_LONG_DOT);
        lv_obj_align(artist, LV_ALIGN_BOTTOM_LEFT, 50, -4);

        const std::string len = track.duration_s > 0
                                    ? music::MusicApp::FormatTime(track.duration_s * 1000)
                                    : std::string("--:--");
        lv_obj_t* dur = MakeText(row, len.c_str(), C_MUTED, TextSize::kSmall, false);
        lv_obj_align(dur, LV_ALIGN_RIGHT_MID, -12, 0);
    }
}

void MusicRender() {
    auto& app = Music();
    g_music_seen_revision = app.Revision();

    const music::Track track = app.current();
    const bool has_track = !track.title.empty();
    SetLabelIfChanged(g_music_title, has_track ? track.title.c_str() : "还没有在播放");

    std::string line;
    if (app.NeedConfirm()) {
        line = "找到多首同名歌曲，请点列表选择";
    } else if (app.status() == music::Status::kSearching) {
        line = "正在搜索曲库…";
    } else if (app.status() == music::Status::kError) {
        line = app.error().empty() ? "播放出错，请重试" : app.error();
    } else if (!has_track) {
        line = "点上方搜索，或说「播放 青花瓷」";
    } else {
        line = track.artist.empty() ? "未知歌手" : track.artist;
        if (app.status() == music::Status::kPaused) {
            line += " · 已暂停";
        } else if (app.status() == music::Status::kBuffering) {
            line += " · 缓冲中…";
        }
    }
    if (g_music_artist != nullptr && lv_obj_is_valid(g_music_artist)) {
        SetLabelIfChanged(g_music_artist, line.c_str());
        lv_obj_set_style_text_color(g_music_artist,
                                    app.status() == music::Status::kError ? C_DANGER : C_MUTED, 0);
    }

    const int duration = app.duration_ms();
    const int position = app.position_ms();
    SetLabelIfChanged(g_music_duration,
                      duration > 0 ? music::MusicApp::FormatTime(duration).c_str() : "--:--");
    SetLabelIfChanged(g_music_position, music::MusicApp::FormatTime(position).c_str());

    int fill_w = 0;
    if (duration > 0 && position > 0) {
        fill_w = std::clamp(static_cast<int>(428LL * position / duration), 0, 428);
    }
    if (g_music_fill != nullptr && lv_obj_is_valid(g_music_fill)) {
        lv_obj_set_width(g_music_fill, fill_w);
    }
    if (g_music_knob != nullptr && lv_obj_is_valid(g_music_knob)) {
        lv_obj_set_x(g_music_knob, 26 + fill_w - 6);
    }

    const bool playing = app.status() == music::Status::kPlaying;
    SetLabelIfChanged(g_music_play_icon,
                      playing ? MATERIAL_SYMBOLS_PAUSE : MATERIAL_SYMBOLS_PLAY_ARROW);

    SyncVolumeLabels();
    BuildMusicRows();
}

void CreateMusicSearchModal(lv_obj_t* parent) {
    g_music_search_modal = MakeRect(parent, 480, 480, lv_color_hex(0x3C2E24), 0, 120);
    lv_obj_set_pos(g_music_search_modal, 0, 0);
    EnableClick(g_music_search_modal, OnMusicSearchCancel, nullptr);

    lv_obj_t* box = MakeCard(g_music_search_modal, 448, 412, 22);
    lv_obj_align(box, LV_ALIGN_CENTER, 0, 6);
    EnableClick(box, nullptr);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_EVENT_BUBBLE);

    /* 输入框 + 搜索 + 取消（顶部区域永不被软键盘遮挡） */
    g_music_ta = lv_textarea_create(box);
    lv_obj_set_size(g_music_ta, 260, 42);
    lv_obj_set_pos(g_music_ta, 14, 14);
    lv_textarea_set_one_line(g_music_ta, true);
    lv_textarea_set_max_length(g_music_ta, 32);
    lv_textarea_set_placeholder_text(g_music_ta, "输入歌名 / 拼音");
    lv_obj_set_style_text_font(g_music_ta, TextFont(TextSize::kBody), 0);
    lv_obj_set_style_radius(g_music_ta, 12, 0);
    lv_obj_set_style_border_color(g_music_ta, C_LINE, 0);

    lv_obj_t* go = MakePrimaryButton(box, 80, 42, "搜索", OnMusicSearchSubmit, nullptr, 12);
    lv_obj_set_pos(go, 282, 14);
    lv_obj_t* cancel = MakeGhostButton(box, 68, 42, "取消", OnMusicSearchCancel, nullptr, 12);
    lv_obj_set_pos(cancel, 368, 14);

    /* 热门快捷搜索标签（一键点播，减少小屏打字） */
    lv_obj_t* hot_lbl = MakeText(box, "快捷点播", C_MUTED, TextSize::kSmall, false);
    lv_obj_set_pos(hot_lbl, 16, 64);

    static const char* kHotSongs[6] = {"周杰伦", "晴天", "青花瓷", "稻香", "轻音乐", "儿歌"};
    for (int i = 0; i < 6; ++i) {
        const int col = i % 3;
        const int row = i / 3;
        lv_obj_t* chip = MakeRect(box, 134, 34, C_LILAC_SOFT, 12);
        lv_obj_set_pos(chip, 14 + col * 142, 86 + row * 40);
        EnableClick(chip, OnMusicSearchHot, const_cast<char*>(kHotSongs[i]));
        lv_obj_t* cl = MakeText(chip, kHotSongs[i], lv_color_hex(0x6D5275), TextSize::kSmall, true);
        lv_obj_center(cl);
    }

    /* 自研轻量 QWERTY 触摸软键盘（零依赖 LV_USE_KEYBOARD，绝不崩溃） */
    static const char* kRow1[10] = {"q", "w", "e", "r", "t", "y", "u", "i", "o", "p"};
    static const char* kRow2[9] = {"a", "s", "d", "f", "g", "h", "j", "k", "l"};
    static const char* kRow3[7] = {"z", "x", "c", "v", "b", "n", "m"};

    auto add_key = [box](int x, int y, int w, int h, const char* label, lv_event_cb_t cb,
                         const char* data, bool accent = false) {
        lv_obj_t* k = MakeCard(box, w, h, 10);
        lv_obj_set_pos(k, x, y);
        if (accent) {
            lv_obj_set_style_bg_color(k, C_SOFTBG, 0);
        }
        EnableClick(k, cb, const_cast<char*>(data));
        lv_obj_t* l = MakeText(k, label, C_SOFT, TextSize::kSmall, true);
        lv_obj_center(l);
    };

    for (int i = 0; i < 10; ++i) {
        add_key(10 + i * 43, 178, 39, 46, kRow1[i], OnSoftKeyChar, kRow1[i]);
    }
    for (int i = 0; i < 9; ++i) {
        add_key(30 + i * 43, 232, 39, 46, kRow2[i], OnSoftKeyChar, kRow2[i]);
    }
    for (int i = 0; i < 7; ++i) {
        add_key(10 + i * 43, 286, 39, 46, kRow3[i], OnSoftKeyChar, kRow3[i]);
    }
    add_key(314, 286, 122, 46, "退格", OnSoftKeyBackspace, nullptr, true);

    add_key(10, 342, 92, 46, "清空", OnSoftKeyClear, nullptr, true);
    add_key(110, 342, 206, 46, "空格", OnSoftKeyChar, " ", true);
    lv_obj_t* enter = MakePrimaryButton(box, 114, 46, "搜索", OnMusicSearchSubmit, nullptr, 12);
    lv_obj_set_pos(enter, 324, 342);

    lv_obj_add_flag(g_music_search_modal, LV_OBJ_FLAG_HIDDEN);
}

void CreateMusicPage(lv_obj_t* parent) {
    AddBackground(parent);
    CreateStatusBar(parent);
    CreateHeader(parent, "在线音乐");

    /* 搜索栏 */
    lv_obj_t* search = MakeCard(parent, 386, 42, 14);
    lv_obj_set_pos(search, 20, 92);
    EnableClick(search, OnMusicSearchOpen, nullptr);
    lv_obj_t* sh = MakeText(search, "点此搜索歌曲 / 热门点播", C_DIM, TextSize::kSmall, false);
    lv_obj_align(sh, LV_ALIGN_LEFT_MID, 14, 0);

    lv_obj_t* go = MakeIconButton(parent, MATERIAL_SYMBOLS_SEARCH, lv_color_hex(0x695C51),
                                  OnMusicSearchOpen, nullptr, 42);
    lv_obj_set_pos(go, 418, 92);

    /* 正在播放主卡 */
    lv_obj_t* now = MakeTintCard(parent, 440, 82, 18, C_LILAC_SOFT, C_PURPLE);
    lv_obj_set_pos(now, 20, 140);
    lv_obj_t* cover = MakeGradRect(now, 62, 62, 14, C_PURPLE, C_SALMON);
    lv_obj_align(cover, LV_ALIGN_LEFT_MID, 10, 0);
    lv_obj_t* ci = MakeIcon(cover, MATERIAL_SYMBOLS_MUSIC_NOTE, C_WHITE);
    lv_obj_center(ci);

    g_music_title = MakeText(now, "还没有在播放", C_SOFT, TextSize::kBody, false);
    lv_obj_set_width(g_music_title, 342);
    lv_label_set_long_mode(g_music_title, LV_LABEL_LONG_DOT);
    lv_obj_align(g_music_title, LV_ALIGN_TOP_LEFT, 84, 14);

    g_music_artist =
        MakeText(now, "点上方搜索，或说「播放 青花瓷」", C_MUTED, TextSize::kSmall, false);
    lv_obj_set_width(g_music_artist, 342);
    lv_label_set_long_mode(g_music_artist, LV_LABEL_LONG_DOT);
    lv_obj_align(g_music_artist, LV_ALIGN_BOTTOM_LEFT, 84, -14);

    /* 进度条 */
    lv_obj_t* track = MakeRect(parent, 428, 6, lv_color_hex(0xEFE3D6), 3);
    lv_obj_set_pos(track, 26, 232);
    g_music_fill = MakeGradRect(track, 0, 6, 3, C_PURPLE, C_SALMON);
    lv_obj_set_style_bg_grad_dir(g_music_fill, LV_GRAD_DIR_HOR, 0);
    lv_obj_align(g_music_fill, LV_ALIGN_LEFT_MID, 0, 0);
    g_music_knob = MakeRect(parent, 12, 12, C_WHITE, LV_RADIUS_CIRCLE);
    lv_obj_set_style_border_width(g_music_knob, 2, 0);
    lv_obj_set_style_border_color(g_music_knob, C_SALMON, 0);
    lv_obj_set_pos(g_music_knob, 26 - 6, 229);

    g_music_position = MakeText(parent, "00:00", C_MUTED, TextSize::kSmall, false);
    lv_obj_set_pos(g_music_position, 20, 242);
    g_music_duration = MakeText(parent, "--:--", C_MUTED, TextSize::kSmall, false);
    lv_obj_align(g_music_duration, LV_ALIGN_TOP_RIGHT, -20, 242);

    /* 播放控制 + 音量入口 */
    lv_obj_t* prev = MakeCard(parent, 46, 46, LV_RADIUS_CIRCLE);
    lv_obj_set_pos(prev, 108, 268);
    EnableClick(prev, OnMusicPrev, nullptr);
    lv_obj_t* pi = MakeIcon(prev, MATERIAL_SYMBOLS_SKIP_PREVIOUS, lv_color_hex(0x695C51));
    lv_obj_center(pi);

    lv_obj_t* play =
        MakeGradRect(parent, 54, 54, LV_RADIUS_CIRCLE, C_SALMON, lv_color_hex(0xD88F74));
    lv_obj_set_pos(play, 182, 264);
    EnableClick(play, OnMusicToggle, nullptr);
    g_music_play_icon = MakeIcon(play, MATERIAL_SYMBOLS_PLAY_ARROW, C_WHITE);
    lv_obj_center(g_music_play_icon);

    lv_obj_t* next = MakeCard(parent, 46, 46, LV_RADIUS_CIRCLE);
    lv_obj_set_pos(next, 264, 268);
    EnableClick(next, OnMusicNext, nullptr);
    lv_obj_t* ni = MakeIcon(next, MATERIAL_SYMBOLS_SKIP_NEXT, lv_color_hex(0x695C51));
    lv_obj_center(ni);

    lv_obj_t* vol = MakeCard(parent, 86, 44, 22);
    lv_obj_set_pos(vol, 374, 269);
    EnableClick(vol, OnOpenVolume, nullptr);
    lv_obj_t* vi = MakeIcon20(vol, MATERIAL_SYMBOLS_VOLUME_UP, C_PURPLE);
    lv_obj_align(vi, LV_ALIGN_LEFT_MID, 10, 0);
    g_music_vol_btn_label = MakeText(vol, "60%", C_TEXT, TextSize::kSmall, false);
    lv_obj_align(g_music_vol_btn_label, LV_ALIGN_RIGHT_MID, -10, 0);

    /* 曲目列表（底部安全区内缩） */
    g_music_list = lv_obj_create(parent);
    Reset(g_music_list);
    lv_obj_set_pos(g_music_list, 20, 326);
    lv_obj_set_size(g_music_list, 440, 128);
    lv_obj_add_flag(g_music_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(g_music_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(g_music_list, LV_SCROLLBAR_MODE_OFF);

    CreateMusicSearchModal(parent);

    g_music_rows_key.clear();
    MusicRender();
}

/* ================= 学写字（笔顺演示 + 描红练习 + 字典） ================= */
lv_obj_t* g_hanzi_current = nullptr;
lv_obj_t* g_hanzi_pinyin = nullptr;
lv_obj_t* g_hanzi_meta = nullptr;
lv_obj_t* g_hanzi_hint = nullptr;
lv_obj_t* g_hanzi_board = nullptr;
lv_obj_t* g_hanzi_side_panel = nullptr;
lv_obj_t* g_hanzi_dict_card = nullptr;
lv_obj_t* g_hanzi_dict_label = nullptr;
lv_obj_t* g_hanzi_speed_label = nullptr;
lv_obj_t* g_hanzi_mode_btns[4] = {};
lv_obj_t* g_hanzi_mode_labels[4] = {};
lv_obj_t* g_hanzi_btn1_label = nullptr;
lv_obj_t* g_hanzi_btn2_label = nullptr;
hanzi::Canvas* g_hanzi_canvas = nullptr;
lv_timer_t* g_hanzi_timer = nullptr;
bool g_hanzi_touch_active = false;
unsigned g_hanzi_online_revision = 0;
unsigned g_hanzi_dict_revision = 0;
char32_t g_hanzi_dict_scrolled_char = 0;
int g_hanzi_seen_revision = -1;

constexpr hanzi::Mode kUiHanziModes[4] = {hanzi::Mode::kOrder, hanzi::Mode::kTrace,
                                          hanzi::Mode::kWrite, hanzi::Mode::kDict};
constexpr const char* kUiHanziModeNames[4] = {"笔顺", "描红", "写字", "字典"};

void UpdateHanziTimerState() {
    if (g_hanzi_timer == nullptr) {
        return;
    }
    const UiManager& ui = UiManager::GetInstance();
    const bool active =
        ui.IsPageVisible() && ui.CurrentPageId() == "hanzi" && hanzi::Lesson::Get().Playing();
    if (active) {
        lv_timer_resume(g_hanzi_timer);
    } else {
        lv_timer_pause(g_hanzi_timer);
    }
}

void HanziRenderBoard() {
    auto& lesson = hanzi::Lesson::Get();
    if (g_hanzi_canvas == nullptr) {
        return;
    }
    const hanzi::ViewSnapshot view = lesson.View();
    const bool is_order = (view.mode == hanzi::Mode::kOrder);
    const bool is_trace = (view.mode == hanzi::Mode::kTrace);
    const bool is_write = (view.mode == hanzi::Mode::kWrite);
    g_hanzi_canvas->SetGlyph(view.glyph);
    g_hanzi_canvas->SetInk(view.ink);
    /* 笔顺、描红、自由写都显示浅灰参考底字（写字模式更易对照间架结构） */
    g_hanzi_canvas->SetReferenceVisible(is_order || is_trace || is_write);
    /* 仅描红模式显示起笔红点 */
    g_hanzi_canvas->SetShowStartDot(is_trace && view.glyph != nullptr &&
                                    view.stroke_index < view.stroke_count);
    if (is_order && view.stroke_count > 0) {
        if (view.stroke_index < view.stroke_count) {
            g_hanzi_canvas->SetActiveStroke(view.stroke_index);
            g_hanzi_canvas->SetStrokeProgress(view.progress);
        } else {
            g_hanzi_canvas->SetActiveStroke(view.stroke_count);
            g_hanzi_canvas->SetStrokeProgress(1.0f);
        }
    } else if (is_trace && view.stroke_count > 0) {
        if (view.stroke_index < view.stroke_count) {
            g_hanzi_canvas->SetActiveStroke(view.stroke_index);
            g_hanzi_canvas->SetStrokeProgress(1.0f);
        } else {
            g_hanzi_canvas->SetActiveStroke(view.stroke_count);
            g_hanzi_canvas->SetStrokeProgress(1.0f);
        }
    } else {
        g_hanzi_canvas->SetActiveStroke(-1);
        g_hanzi_canvas->SetStrokeProgress(1.0f);
    }
    g_hanzi_canvas->Render();
}

void HanziSync() {
    auto& lesson = hanzi::Lesson::Get();
    lesson.Initialize();
    const hanzi::ViewSnapshot view = lesson.View();
    const bool has_char = (view.current != 0);
    const std::string ch = has_char ? hanzi::ToUtf8(view.current) : "";

    SetLabelIfChanged(g_hanzi_current, has_char ? ch.c_str() : "学写字");
    if (!has_char) {
        SetLabelIfChanged(g_hanzi_pinyin, "");
        SetLabelIfChanged(g_hanzi_meta, "对小智说「教我写某个字」");
    } else {
        SetLabelIfChanged(g_hanzi_pinyin, !view.pinyin.empty() ? view.pinyin.c_str() : "查询中…");
        std::string meta;
        if (view.info != nullptr && !view.info->radical.empty()) {
            meta += view.info->radical + "部";
        }
        const int strokes = (view.info != nullptr && view.info->stroke_count > 0)
                                ? view.info->stroke_count
                                : view.stroke_count;
        if (strokes > 0) {
            if (!meta.empty()) {
                meta += " · ";
            }
            meta += std::to_string(strokes) + "画";
        }
        if (view.info != nullptr && !view.info->structure.empty()) {
            if (!meta.empty()) {
                meta += " · ";
            }
            meta += view.info->structure;
        }
        if (meta.empty()) {
            meta = "实时获取中…";
        }
        SetLabelIfChanged(g_hanzi_meta, meta.c_str());
    }

    for (int i = 0; i < 4; ++i) {
        if (g_hanzi_mode_btns[i] == nullptr || !lv_obj_is_valid(g_hanzi_mode_btns[i])) {
            continue;
        }
        const bool on = (view.mode == kUiHanziModes[i]);
        lv_obj_set_style_bg_color(g_hanzi_mode_btns[i], on ? C_ROSE_SOFT : C_SURFACE, 0);
        lv_obj_set_style_border_color(g_hanzi_mode_btns[i], on ? C_ROSE : C_LINE, 0);
        if (g_hanzi_mode_labels[i] != nullptr && lv_obj_is_valid(g_hanzi_mode_labels[i])) {
            lv_obj_set_style_text_color(g_hanzi_mode_labels[i],
                                        on ? lv_color_hex(0x9A4B53) : C_MUTED, 0);
        }
    }

    const bool playing = lesson.Playing();
    const bool dict_mode = (view.mode == hanzi::Mode::kDict);
    const bool trace_mode = (view.mode == hanzi::Mode::kTrace);
    const bool write_mode = (view.mode == hanzi::Mode::kWrite);
    const hanzi::FetchState fetch_state =
        has_char ? hanzi::GetFetchState(view.current) : hanzi::FetchState::kNone;
    const hanzi::DictFetchState dict_state =
        has_char ? hanzi::GetDictFetchState(view.current) : hanzi::DictFetchState::kNone;
    const bool glyph_missing = (view.glyph == nullptr);

    if (dict_mode) {
        SetLabelIfChanged(g_hanzi_btn1_label, (has_char && view.info == nullptr &&
                                               dict_state == hanzi::DictFetchState::kFailed)
                                                  ? "重新获取"
                                                  : "笔顺演示");
        SetLabelIfChanged(g_hanzi_btn2_label, "描红练习");
    } else if (write_mode) {
        SetLabelIfChanged(g_hanzi_btn1_label, "清空重写");
        SetLabelIfChanged(g_hanzi_btn2_label, "演示此字");
    } else if (!has_char) {
        SetLabelIfChanged(g_hanzi_btn1_label, "自由写字");
        SetLabelIfChanged(g_hanzi_btn2_label, "清空画板");
    } else if (glyph_missing && fetch_state == hanzi::FetchState::kFailed) {
        SetLabelIfChanged(g_hanzi_btn1_label, "重新获取");
        SetLabelIfChanged(g_hanzi_btn2_label, "自由写字");
    } else if (glyph_missing && fetch_state == hanzi::FetchState::kFetching) {
        SetLabelIfChanged(g_hanzi_btn1_label, "获取中…");
        SetLabelIfChanged(g_hanzi_btn2_label, "自由写字");
    } else if (trace_mode) {
        SetLabelIfChanged(g_hanzi_btn1_label, "清空重写");
        SetLabelIfChanged(g_hanzi_btn2_label, "演示此字");
    } else {
        SetLabelIfChanged(g_hanzi_btn1_label, playing ? "暂停" : "播放笔顺");
        SetLabelIfChanged(g_hanzi_btn2_label, "从头重播");
    }

    if (g_hanzi_hint != nullptr && lv_obj_is_valid(g_hanzi_hint)) {
        std::string hint;
        if (!has_char) {
            hint = write_mode ? "米字格内手指滑动自由写字"
                              : "对小智说「教我写某个字」实时获取笔顺与字典";
        } else if (dict_mode) {
            if (view.info != nullptr) {
                hint = "上下滑动阅读完整释义、组词与例句";
            } else if (dict_state == hanzi::DictFetchState::kFailed) {
                hint = "在线字典获取失败，点「重新获取」重试";
            } else {
                hint = "正在实时获取「" + ch + "」的汉语字典…";
            }
        } else if (write_mode) {
            const auto sc = lesson.last_score();
            hint = !sc.reason.empty() ? (sc.reason + " · 自由书写模式") : "米字格内直接手写练习";
        } else if (glyph_missing) {
            hint = (fetch_state == hanzi::FetchState::kFailed)
                       ? ("实时获取「" + ch + "」失败，点「重新获取」重试")
                       : ("正在实时获取「" + ch + "」的笔顺…");
        } else if (trace_mode) {
            const auto sc = lesson.last_score();
            if (!sc.reason.empty()) {
                hint = sc.reason + " · " + lesson.StrokeText();
            } else {
                hint = lesson.StrokeText() + " · 从红点开始描红";
            }
        } else {
            hint = lesson.StrokeText();
            if (playing) {
                hint += " · 正在演示…";
            }
        }
        SetLabelIfChanged(g_hanzi_hint, hint.c_str());
    }

    if (g_hanzi_speed_label != nullptr && lv_obj_is_valid(g_hanzi_speed_label)) {
        const int pct = lesson.SpeedPercent();
        const char* txt = pct == 50 ? "0.5x" : (pct == 200 ? "2x" : "1x");
        SetLabelIfChanged(g_hanzi_speed_label, txt);
    }

    if (g_hanzi_board != nullptr && lv_obj_is_valid(g_hanzi_board)) {
        if (dict_mode) {
            lv_obj_add_flag(g_hanzi_board, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_clear_flag(g_hanzi_board, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (g_hanzi_side_panel != nullptr && lv_obj_is_valid(g_hanzi_side_panel)) {
        if (dict_mode) {
            lv_obj_add_flag(g_hanzi_side_panel, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_clear_flag(g_hanzi_side_panel, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (g_hanzi_dict_card != nullptr && lv_obj_is_valid(g_hanzi_dict_card)) {
        if (dict_mode) {
            std::string text;
            const auto info = view.info;
            if (!has_char) {
                text =
                    "当前还没有选字。\n\n请对小智说「教我写某个字」或「查一下某个字」，"
                    "设备将实时获取笔顺与权威汉语字典内容。";
            } else if (info == nullptr) {
                if (dict_state == hanzi::DictFetchState::kFailed) {
                    text =
                        "「" + ch + "」实时字典获取失败。\n\n请检查网络后点击左下角「重新获取」。";
                } else {
                    text = "正在从百度汉语实时获取「" + ch + "」的拼音、部首、释义、组词与例句…";
                }
            } else {
                text = info->character + "   " + info->pinyin;
                if (!info->radical.empty()) {
                    text += "   ·   部首：" + info->radical;
                }
                if (info->stroke_count > 0) {
                    text += "   ·   " + std::to_string(info->stroke_count) + " 画";
                }
                if (!info->structure.empty()) {
                    text += "\n结构：" + info->structure;
                }
                if (!info->tips.empty()) {
                    text += "\n\n【书写要点】\n" + info->tips[0];
                }
                if (!info->definitions.empty()) {
                    text += "\n\n【基本释义】\n";
                    for (size_t i = 0; i < info->definitions.size(); ++i) {
                        text += std::to_string(i + 1) + ". " + info->definitions[i] + "\n";
                    }
                }
                if (!info->words.empty()) {
                    text += "\n【常用组词】\n";
                    for (size_t i = 0; i < info->words.size(); ++i) {
                        if (i > 0) {
                            text += "   ";
                        }
                        text += info->words[i].word;
                    }
                    text += "\n";
                }
                if (!info->sentences.empty()) {
                    text += "\n【例句】\n";
                    for (const auto& s : info->sentences) {
                        text += "· " + s + "\n";
                    }
                }
                if (!info->source.empty()) {
                    text += "\n数据来源：" + info->source;
                }
            }
            SetLabelIfChanged(g_hanzi_dict_label, text.c_str());
            if (g_hanzi_dict_scrolled_char != view.current) {
                g_hanzi_dict_scrolled_char = view.current;
                lv_obj_scroll_to_y(g_hanzi_dict_card, 0, LV_ANIM_OFF);
            }
            lv_obj_clear_flag(g_hanzi_dict_card, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(g_hanzi_dict_card, LV_OBJ_FLAG_HIDDEN);
        }
    }

    if (!dict_mode) {
        HanziRenderBoard();
    }
    g_hanzi_seen_revision = view.revision;
    UpdateHanziTimerState();
}

void OnHanziModeSelect(lv_event_t* e) {
    const int idx = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (idx >= 0 && idx < 4) {
        hanzi::Lesson::Get().SetMode(kUiHanziModes[idx]);
        if (kUiHanziModes[idx] == hanzi::Mode::kDict) {
            hanzi::Lesson::Get().EnsureCurrentFetched();
        }
        HanziSync();
    }
}

void OnHanziSpeed(lv_event_t*) {
    auto& lesson = hanzi::Lesson::Get();
    const int cur = lesson.SpeedPercent();
    lesson.SetSpeedPercent(cur == 100 ? 200 : (cur == 200 ? 50 : 100));
    HanziSync();
}

void OnHanziPrevStroke(lv_event_t*) {
    auto& lesson = hanzi::Lesson::Get();
    lesson.SetMode(hanzi::Mode::kOrder);
    lesson.PrevStroke();
    HanziSync();
}

void OnHanziNextStroke(lv_event_t*) {
    auto& lesson = hanzi::Lesson::Get();
    if (lesson.mode() == hanzi::Mode::kDict) {
        lesson.SetMode(hanzi::Mode::kOrder);
    }
    lesson.NextStroke();
    HanziSync();
}

void OnHanziBtn1(lv_event_t*) {
    auto& lesson = hanzi::Lesson::Get();
    const auto mode = lesson.mode();
    const bool has_char = (lesson.Current() != 0);
    if (mode == hanzi::Mode::kDict) {
        if (has_char && lesson.DictInfoSnapshot() == nullptr &&
            hanzi::GetDictFetchState(lesson.Current()) == hanzi::DictFetchState::kFailed) {
            lesson.RetryFetch();
        } else {
            lesson.SetMode(hanzi::Mode::kOrder);
            lesson.PlayAll();
        }
    } else if (mode == hanzi::Mode::kWrite) {
        lesson.ClearInk();
    } else if (!has_char) {
        lesson.SetMode(hanzi::Mode::kWrite);
    } else if (lesson.GlyphSnapshot() == nullptr) {
        lesson.RetryFetch();
    } else if (mode == hanzi::Mode::kTrace) {
        lesson.ClearInk();
    } else {
        if (lesson.Playing()) {
            lesson.Pause();
        } else if (lesson.Finished() || lesson.StrokeIndex() >= lesson.StrokeCount()) {
            lesson.Replay();
        } else if (lesson.StrokeIndex() > 0) {
            lesson.Resume();
        } else {
            lesson.PlayAll();
        }
    }
    HanziSync();
}

void OnHanziBtn2(lv_event_t*) {
    auto& lesson = hanzi::Lesson::Get();
    const auto mode = lesson.mode();
    const bool has_char = (lesson.Current() != 0);
    if (mode == hanzi::Mode::kDict) {
        lesson.SetMode(hanzi::Mode::kTrace);
    } else if (!has_char) {
        lesson.ClearInk();
    } else if (lesson.GlyphSnapshot() == nullptr) {
        lesson.SetMode(hanzi::Mode::kWrite);
    } else if (mode == hanzi::Mode::kTrace || mode == hanzi::Mode::kWrite) {
        lesson.SetMode(hanzi::Mode::kOrder);
        lesson.Replay();
    } else {
        lesson.Replay();
    }
    HanziSync();
}

void OnHanziTouch(lv_event_t* e) {
    if (g_hanzi_canvas == nullptr || !g_hanzi_canvas->ready()) {
        return;
    }
    auto& lesson = hanzi::Lesson::Get();
    const auto mode = lesson.mode();
    if (mode == hanzi::Mode::kDict) {
        return;
    }
    if (mode == hanzi::Mode::kOrder) {
        if (lv_event_get_code(e) == LV_EVENT_PRESSED && !lesson.Playing()) {
            SetLabelIfChanged(g_hanzi_hint, "点上方「描红」或「写字」即可手写练习");
        }
        return;
    }
    const lv_event_code_t code = lv_event_get_code(e);
    if ((code == LV_EVENT_PRESSING || code == LV_EVENT_RELEASED) && !g_hanzi_touch_active) {
        return;
    }
    lv_indev_t* indev = lv_indev_active();
    if (indev == nullptr) {
        return;
    }
    lv_point_t point;
    lv_indev_get_point(indev, &point);
    lv_area_t coords;
    lv_obj_get_coords(g_hanzi_canvas->widget(), &coords);
    const int16_t px = static_cast<int16_t>(point.x - coords.x1);
    const int16_t py = static_cast<int16_t>(point.y - coords.y1);
    const hanzi::Point data = g_hanzi_canvas->ToData(px, py);

    bool stroke_done = false;
    if (code == LV_EVENT_PRESSED) {
        if (g_hanzi_touch_active)
            return;
        g_hanzi_touch_active = true;
        lesson.BeginInk(data.x, data.y);
        g_hanzi_canvas->InkBegin(px, py);
    } else if (code == LV_EVENT_PRESSING) {
        lesson.AddInk(data.x, data.y);
        g_hanzi_canvas->InkAdd(px, py);
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        g_hanzi_touch_active = false;
        lesson.EndInk();
        g_hanzi_canvas->InkEnd();
        stroke_done = true;
    } else {
        return;
    }

    if (stroke_done) {
        HanziSync();
    }
}

/* 33ms（30fps）驱动笔顺动画，配合 RGB565 增量像素表与极小脏区刷新，每帧 <0.3ms，丝滑不卡顿。 */
void HanziAnimTimer(lv_timer_t*) {
    const UiManager& ui = UiManager::GetInstance();
    if (!ui.IsPageVisible() || ui.CurrentPageId() != "hanzi") {
        UpdateHanziTimerState();
        return;
    }
    auto& lesson = hanzi::Lesson::Get();
    if (!lesson.Playing()) {
        UpdateHanziTimerState();
        return;
    }
    lesson.Tick(33);
    HanziRenderBoard();
    if (!lesson.Playing()) {
        HanziSync();
    }
}

void CreateHanziPage(lv_obj_t* parent) {
    AddBackground(parent);
    CreateStatusBar(parent);
    CreateHeader(parent, "学写字");

    hanzi::Lesson::Get().Initialize();

    /* 顶部当前字信息栏（无切字按钮，专注当前实时学习的字） */
    lv_obj_t* info_bar = MakeCard(parent, 440, 50, 16);
    lv_obj_set_pos(info_bar, 20, 90);
    g_hanzi_current = MakeText(info_bar, "学写字", C_SOFT, TextSize::kTitle, false);
    lv_obj_align(g_hanzi_current, LV_ALIGN_LEFT_MID, 18, 0);
    g_hanzi_pinyin = MakeText(info_bar, "", C_ROSE, TextSize::kBody, false);
    lv_obj_set_width(g_hanzi_pinyin, 136);
    lv_label_set_long_mode(g_hanzi_pinyin, LV_LABEL_LONG_DOT);
    lv_obj_align(g_hanzi_pinyin, LV_ALIGN_LEFT_MID, 66, 0);
    g_hanzi_meta = MakeText(info_bar, "对小智说「教我写某个字」", C_MUTED, TextSize::kSmall, false);
    lv_obj_set_width(g_hanzi_meta, 214);
    lv_obj_set_style_text_align(g_hanzi_meta, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_long_mode(g_hanzi_meta, LV_LABEL_LONG_DOT);
    lv_obj_align(g_hanzi_meta, LV_ALIGN_RIGHT_MID, -16, 0);

    /* 四模式切换条：笔顺 / 描红 / 写字 / 字典（4×104 + 3×8 = 440px） */
    for (int i = 0; i < 4; ++i) {
        lv_obj_t* mb = MakeCard(parent, 104, 34, 12);
        lv_obj_set_pos(mb, 20 + i * 112, 146);
        EnableClick(mb, OnHanziModeSelect, reinterpret_cast<void*>(static_cast<intptr_t>(i)));
        g_hanzi_mode_btns[i] = mb;
        g_hanzi_mode_labels[i] =
            MakeText(mb, kUiHanziModeNames[i], C_MUTED, TextSize::kSmall, true);
        lv_obj_center(g_hanzi_mode_labels[i]);
    }

    /* 212×212 宽大米字格画板 + 右侧快捷控制（左 56 + 216 + 20 + 132 + 右 56 = 480） */
    g_hanzi_board = MakeRect(parent, 216, 216, C_PAPER, 16);
    lv_obj_set_pos(g_hanzi_board, 56, 186);
    lv_obj_set_style_clip_corner(g_hanzi_board, true, 0);
    lv_obj_set_style_border_width(g_hanzi_board, 1, 0);
    lv_obj_set_style_border_color(g_hanzi_board, C_ROSE, 0);
    lv_obj_set_style_border_opa(g_hanzi_board, 90, 0);
    lv_obj_clear_flag(g_hanzi_board, LV_OBJ_FLAG_GESTURE_BUBBLE);

    delete g_hanzi_canvas;
    g_hanzi_canvas = new hanzi::Canvas();
    std::string board_error;
    if (g_hanzi_canvas->Attach(g_hanzi_board, 212)) {
        lv_obj_center(g_hanzi_canvas->widget());
        lv_obj_add_flag(g_hanzi_canvas->widget(), LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(g_hanzi_canvas->widget(), LV_OBJ_FLAG_PRESS_LOCK);
        lv_obj_clear_flag(g_hanzi_canvas->widget(), LV_OBJ_FLAG_GESTURE_BUBBLE);
        lv_obj_clear_flag(g_hanzi_canvas->widget(), LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(g_hanzi_canvas->widget(), OnHanziTouch, LV_EVENT_PRESSED, nullptr);
        lv_obj_add_event_cb(g_hanzi_canvas->widget(), OnHanziTouch, LV_EVENT_PRESSING, nullptr);
        lv_obj_add_event_cb(g_hanzi_canvas->widget(), OnHanziTouch, LV_EVENT_RELEASED, nullptr);
        lv_obj_add_event_cb(g_hanzi_canvas->widget(), OnHanziTouch, LV_EVENT_PRESS_LOST, nullptr);
    } else {
        board_error = g_hanzi_canvas->last_error_text();
        delete g_hanzi_canvas;
        g_hanzi_canvas = nullptr;
    }

    /* 右侧快捷控制（速度 / 上一笔 / 下一笔） */
    g_hanzi_side_panel = lv_obj_create(parent);
    Reset(g_hanzi_side_panel);
    lv_obj_set_pos(g_hanzi_side_panel, 292, 188);
    lv_obj_set_size(g_hanzi_side_panel, 132, 212);

    lv_obj_t* spd = MakeCard(g_hanzi_side_panel, 124, 52, 14);
    lv_obj_set_pos(spd, 4, 8);
    EnableClick(spd, OnHanziSpeed, nullptr);
    g_hanzi_speed_label = MakeText(spd, "1x", C_TEXT, TextSize::kBody, true);
    lv_obj_center(g_hanzi_speed_label);

    lv_obj_t* prev_s =
        MakeGhostButton(g_hanzi_side_panel, 124, 52, "上一笔", OnHanziPrevStroke, nullptr, 14);
    lv_obj_set_pos(prev_s, 4, 78);
    lv_obj_t* next_s =
        MakeGhostButton(g_hanzi_side_panel, 124, 52, "下一笔", OnHanziNextStroke, nullptr, 14);
    lv_obj_set_pos(next_s, 4, 148);

    /* 字典模式可滚动卡片（必须开启 CLICKABLE + SCROLLABLE 才能响应触摸上下滑动！） */
    g_hanzi_dict_card = MakeCard(parent, 440, 214, 16);
    lv_obj_set_pos(g_hanzi_dict_card, 20, 186);
    lv_obj_add_flag(g_hanzi_dict_card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(g_hanzi_dict_card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(g_hanzi_dict_card, LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_clear_flag(g_hanzi_dict_card, LV_OBJ_FLAG_SCROLL_CHAIN_VER);
    lv_obj_clear_flag(g_hanzi_dict_card, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_set_scroll_dir(g_hanzi_dict_card, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(g_hanzi_dict_card, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_pad_all(g_hanzi_dict_card, 14, 0);
    g_hanzi_dict_label = MakeText(g_hanzi_dict_card, "", C_TEXT, TextSize::kSmall, false);
    lv_obj_set_width(g_hanzi_dict_label, 404);
    lv_obj_set_height(g_hanzi_dict_label, LV_SIZE_CONTENT);
    lv_label_set_long_mode(g_hanzi_dict_label, LV_LABEL_LONG_WRAP);
    lv_obj_remove_flag(g_hanzi_dict_label, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(g_hanzi_dict_card, LV_OBJ_FLAG_HIDDEN);

    g_hanzi_hint = MakeText(parent, "对小智说「教我写某个字」实时获取笔顺与字典", C_MUTED,
                            TextSize::kSmall, true);
    lv_obj_set_width(g_hanzi_hint, 432);
    lv_obj_set_style_text_align(g_hanzi_hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(g_hanzi_hint, LV_LABEL_LONG_DOT);
    lv_obj_align(g_hanzi_hint, LV_ALIGN_TOP_MID, 0, 403);

    /* 底部双宽大按钮（无切字按钮，左右内缩 44px 避开 48px 圆角） */
    lv_obj_t* b1 = MakePrimaryButton(parent, 190, 42, "播放笔顺", OnHanziBtn1, nullptr, 21);
    lv_obj_set_pos(b1, 44, 424);
    g_hanzi_btn1_label = lv_obj_get_child(b1, 0);

    lv_obj_t* b2 = MakeGhostButton(parent, 190, 42, "从头重播", OnHanziBtn2, nullptr, 21);
    lv_obj_set_pos(b2, 246, 424);
    g_hanzi_btn2_label = lv_obj_get_child(b2, 0);

    if (g_hanzi_timer == nullptr) {
        g_hanzi_timer = lv_timer_create(HanziAnimTimer, 33, nullptr);
    }
    HanziSync();
    if (!board_error.empty()) {
        SetLabelIfChanged(g_hanzi_hint, board_error.c_str());
    }
}

/* ================= 设置 ================= */
constexpr int kBrightLevels[] = {25, 50, 75, 100};
constexpr int kBrightLevelCount = 4;
lv_obj_t* g_bright_value = nullptr;
lv_obj_t* g_settings_wifi_sub = nullptr;
lv_obj_t* g_settings_about_sub = nullptr;
lv_obj_t* g_wifi_confirm_modal = nullptr;
int g_bright_level_index = 2;
AppUi::ReconfigureWifiCallback g_reconfigure_wifi_cb;

int BrightnessLevelIndex(int brightness) {
    int idx = 0;
    for (int i = 0; i < kBrightLevelCount; ++i) {
        if (brightness >= kBrightLevels[i])
            idx = i;
    }
    return idx;
}

void OnWifiSwitchToggle(lv_event_t* e) {
    auto* sw = static_cast<lv_obj_t*>(lv_event_get_target(e));
    if (sw == nullptr)
        return;
    const bool on = !SwitchState(sw);
    SetSwitchState(sw, on);
#ifdef ESP_PLATFORM
    if (on) {
        WifiManager::GetInstance().StartStation();
    } else {
        WifiManager::GetInstance().StopStation();
    }
    Settings settings("ui", true);
    settings.SetBool("wifi_enabled", on);
    ESP_LOGI(kTag, "wifi switch -> %s", on ? "on" : "off");
#endif
}

void OnBrightnessCycle(lv_event_t*) {
    g_bright_level_index = (g_bright_level_index + 1) % kBrightLevelCount;
    const int level = kBrightLevels[g_bright_level_index];
#ifdef ESP_PLATFORM
    if (Backlight* backlight = Board::GetInstance().GetBacklight()) {
        backlight->SetBrightness(static_cast<uint8_t>(level), true);
    }
#endif
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%d%%", level);
    SetLabelIfChanged(g_bright_value, buf);
}

void CloseWifiConfirmModal() {
    if (g_wifi_confirm_modal != nullptr && lv_obj_is_valid(g_wifi_confirm_modal)) {
        lv_obj_add_flag(g_wifi_confirm_modal, LV_OBJ_FLAG_HIDDEN);
    }
}

void OnWifiReconfigAsk(lv_event_t*) {
    if (g_wifi_confirm_modal != nullptr && lv_obj_is_valid(g_wifi_confirm_modal)) {
        lv_obj_remove_flag(g_wifi_confirm_modal, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(g_wifi_confirm_modal);
    }
}

void OnWifiReconfigCancel(lv_event_t*) { CloseWifiConfirmModal(); }

void OnWifiReconfigConfirm(lv_event_t*) {
    CloseWifiConfirmModal();
#ifdef ESP_PLATFORM
    Application::GetInstance().Schedule([]() {
        if (g_reconfigure_wifi_cb) {
            g_reconfigure_wifi_cb();
        } else {
            ESP_LOGW(kTag, "Reconfigure Wi-Fi callback not registered");
        }
    });
#endif
}

void RefreshSettingsLive() {
    if (g_settings_wifi_sub != nullptr && lv_obj_is_valid(g_settings_wifi_sub)) {
#ifdef ESP_PLATFORM
        auto& wm = WifiManager::GetInstance();
        if (wm.IsConfigMode()) {
            SetLabelIfChanged(g_settings_wifi_sub, "配网热点模式");
        } else if (wm.IsConnected()) {
            std::string s = wm.GetSsid();
            if (!s.empty()) {
                s += " · " + wm.GetIpAddress();
            } else {
                s = "已连接";
            }
            SetLabelIfChanged(g_settings_wifi_sub, s.c_str());
        } else {
            SetLabelIfChanged(g_settings_wifi_sub, "未连接");
        }
#else
        SetLabelIfChanged(g_settings_wifi_sub, "模拟器网络");
#endif
    }
    if (g_settings_about_sub != nullptr && lv_obj_is_valid(g_settings_about_sub)) {
#ifdef ESP_PLATFORM
        char buf[64];
        std::snprintf(buf, sizeof(buf), "v2.6.0 · RAM %uK / PSRAM %uK",
                      static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
                      static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
        SetLabelIfChanged(g_settings_about_sub, buf);
#else
        SetLabelIfChanged(g_settings_about_sub, "v2.6.0 · 480×480 模拟器");
#endif
    }
    SyncVolumeLabels();
}

void CreateSettingsPage(lv_obj_t* parent) {
    AddBackground(parent);
    CreateStatusBar(parent);
    CreateHeader(parent, "设置");

#ifdef ESP_PLATFORM
    if (Backlight* bl = Board::GetInstance().GetBacklight()) {
        g_bright_level_index = BrightnessLevelIndex(bl->brightness());
    }
#endif

    lv_obj_t* list = lv_obj_create(parent);
    Reset(list);
    lv_obj_set_pos(list, 20, 94);
    lv_obj_set_size(list, 440, 360);
    lv_obj_add_flag(list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_pad_bottom(list, 18, 0);

    int y = 0;
    const int row_h = 62;
    const int gap = 8;

    /* 1. Wi-Fi */
    lv_obj_t* wifi_row = MakeCard(list, 440, row_h, 16);
    lv_obj_set_pos(wifi_row, 0, y);
    y += row_h + gap;
    lv_obj_t* wic = MakeIcon(wifi_row, MATERIAL_SYMBOLS_WIFI, C_GREEN);
    lv_obj_align(wic, LV_ALIGN_LEFT_MID, 14, 0);
    lv_obj_t* wt = MakeText(wifi_row, "Wi-Fi 网络", C_SOFT, TextSize::kBody, false);
    lv_obj_align(wt, LV_ALIGN_TOP_LEFT, 54, 10);
    g_settings_wifi_sub = MakeText(wifi_row, "检查中…", C_MUTED, TextSize::kSmall, false);
    lv_obj_set_width(g_settings_wifi_sub, 290);
    lv_label_set_long_mode(g_settings_wifi_sub, LV_LABEL_LONG_DOT);
    lv_obj_align(g_settings_wifi_sub, LV_ALIGN_BOTTOM_LEFT, 54, -10);
#ifdef ESP_PLATFORM
    Settings ui_settings("ui", false);
    const bool wifi_enabled = ui_settings.GetBool("wifi_enabled", true);
#else
    const bool wifi_enabled = true;
#endif
    lv_obj_t* wsw = MakeSwitch(wifi_row, wifi_enabled, OnWifiSwitchToggle);
    lv_obj_align(wsw, LV_ALIGN_RIGHT_MID, -14, 0);

    /* 2. 音量 */
    lv_obj_t* vol_row = MakeCard(list, 440, row_h, 16);
    lv_obj_set_pos(vol_row, 0, y);
    y += row_h + gap;
    EnableClick(vol_row, OnOpenVolume, nullptr);
    lv_obj_t* vic = MakeIcon(vol_row, MATERIAL_SYMBOLS_VOLUME_UP, C_BLUE);
    lv_obj_align(vic, LV_ALIGN_LEFT_MID, 14, 0);
    lv_obj_t* vt = MakeText(vol_row, "音量调节", C_SOFT, TextSize::kBody, false);
    lv_obj_align(vt, LV_ALIGN_LEFT_MID, 54, 0);
    g_settings_vol_val = MakeText(vol_row, "60%", C_MUTED, TextSize::kBody, false);
    lv_obj_align(g_settings_vol_val, LV_ALIGN_RIGHT_MID, -42, 0);
    lv_obj_t* va = MakeIcon20(vol_row, MATERIAL_SYMBOLS_ARROW_FORWARD, C_DIM);
    lv_obj_align(va, LV_ALIGN_RIGHT_MID, -14, 0);

    /* 3. 亮度 */
    lv_obj_t* bright_row = MakeCard(list, 440, row_h, 16);
    lv_obj_set_pos(bright_row, 0, y);
    y += row_h + gap;
    EnableClick(bright_row, OnBrightnessCycle, nullptr);
    lv_obj_t* bic = MakeIcon(bright_row, MATERIAL_SYMBOLS_BRIGHTNESS_6, C_YELLOW);
    lv_obj_align(bic, LV_ALIGN_LEFT_MID, 14, 0);
    lv_obj_t* bt = MakeText(bright_row, "屏幕亮度", C_SOFT, TextSize::kBody, false);
    lv_obj_align(bt, LV_ALIGN_LEFT_MID, 54, 0);
    char bbuf[16];
    std::snprintf(bbuf, sizeof(bbuf), "%d%%", kBrightLevels[g_bright_level_index]);
    g_bright_value = MakeText(bright_row, bbuf, C_MUTED, TextSize::kBody, false);
    lv_obj_align(g_bright_value, LV_ALIGN_RIGHT_MID, -42, 0);
    lv_obj_t* ba = MakeIcon20(bright_row, MATERIAL_SYMBOLS_ARROW_FORWARD, C_DIM);
    lv_obj_align(ba, LV_ALIGN_RIGHT_MID, -14, 0);

    /* 4. 重新配网 */
    lv_obj_t* reconfig = MakeCard(list, 440, row_h, 16);
    lv_obj_set_pos(reconfig, 0, y);
    y += row_h + gap;
    EnableClick(reconfig, OnWifiReconfigAsk, nullptr);
    lv_obj_t* ric = MakeIcon(reconfig, MATERIAL_SYMBOLS_SETTINGS, C_SALMON);
    lv_obj_align(ric, LV_ALIGN_LEFT_MID, 14, 0);
    lv_obj_t* rt = MakeText(reconfig, "重新配置 Wi-Fi", C_SOFT, TextSize::kBody, false);
    lv_obj_align(rt, LV_ALIGN_LEFT_MID, 54, 0);
    lv_obj_t* ra = MakeIcon20(reconfig, MATERIAL_SYMBOLS_ARROW_FORWARD, C_DIM);
    lv_obj_align(ra, LV_ALIGN_RIGHT_MID, -14, 0);

    /* 5. 全部功能 */
    lv_obj_t* all = MakeCard(list, 440, row_h, 16);
    lv_obj_set_pos(all, 0, y);
    y += row_h + gap;
    EnableClick(all, OnNavTo, const_cast<char*>("launcher"));
    lv_obj_t* aic = MakeIcon(all, MATERIAL_SYMBOLS_EXPLORE, C_PURPLE);
    lv_obj_align(aic, LV_ALIGN_LEFT_MID, 14, 0);
    lv_obj_t* at = MakeText(all, "全部功能", C_SOFT, TextSize::kBody, false);
    lv_obj_align(at, LV_ALIGN_LEFT_MID, 54, 0);
    lv_obj_t* aa = MakeIcon20(all, MATERIAL_SYMBOLS_ARROW_FORWARD, C_DIM);
    lv_obj_align(aa, LV_ALIGN_RIGHT_MID, -14, 0);

    /* 6. 关于设备 */
    lv_obj_t* about = MakeCard(list, 440, row_h, 16);
    lv_obj_set_pos(about, 0, y);
    lv_obj_t* iic = MakeIcon(about, MATERIAL_SYMBOLS_INFO, C_MUTED);
    lv_obj_align(iic, LV_ALIGN_LEFT_MID, 14, 0);
    lv_obj_t* abt = MakeText(about, "关于小智", C_SOFT, TextSize::kBody, false);
    lv_obj_align(abt, LV_ALIGN_TOP_LEFT, 54, 10);
    g_settings_about_sub = MakeText(about, "v2.6.0", C_MUTED, TextSize::kSmall, false);
    lv_obj_set_width(g_settings_about_sub, 360);
    lv_label_set_long_mode(g_settings_about_sub, LV_LABEL_LONG_DOT);
    lv_obj_align(g_settings_about_sub, LV_ALIGN_BOTTOM_LEFT, 54, -10);

    /* 重新配网二次确认弹层 */
    g_wifi_confirm_modal = MakeRect(parent, 480, 480, lv_color_hex(0x3C2E24), 0, 110);
    lv_obj_set_pos(g_wifi_confirm_modal, 0, 0);
    EnableClick(g_wifi_confirm_modal, OnWifiReconfigCancel, nullptr);

    lv_obj_t* card = MakeCard(g_wifi_confirm_modal, 376, 200, 22);
    lv_obj_center(card);
    EnableClick(card, nullptr);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_EVENT_BUBBLE);

    lv_obj_t* ct = MakeText(card, "重新配置 Wi-Fi", C_SOFT, TextSize::kBody, true);
    lv_obj_align(ct, LV_ALIGN_TOP_MID, 0, 20);
    lv_obj_t* cd = MakeText(card, "将断开当前网络并开启配网热点，是否继续？", C_MUTED,
                            TextSize::kSmall, false);
    lv_obj_set_width(cd, 330);
    lv_label_set_long_mode(cd, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(cd, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(cd, LV_ALIGN_CENTER, 0, -6);

    lv_obj_t* cc = MakeGhostButton(card, 158, 44, "取消", OnWifiReconfigCancel, nullptr, 18);
    lv_obj_set_pos(cc, 22, 136);
    lv_obj_t* ok = MakePrimaryButton(card, 158, 44, "确认配网", OnWifiReconfigConfirm, nullptr, 18);
    lv_obj_set_pos(ok, 196, 136);

    lv_obj_add_flag(g_wifi_confirm_modal, LV_OBJ_FLAG_HIDDEN);
    RefreshSettingsLive();
}

/* ================= 全局响铃提醒弹层（闹钟 / 计时器到期时跨页置顶提示） ================= */
lv_obj_t* g_ring_modal = nullptr;
lv_obj_t* g_ring_title = nullptr;
lv_obj_t* g_ring_detail = nullptr;
lv_obj_t* g_ring_primary_label = nullptr;
lv_obj_t* g_ring_secondary_label = nullptr;
bool g_ring_is_alarm = false;

void OnRingDismiss(lv_event_t*) {
    if (g_ring_is_alarm) {
        AlarmApp::GetInstance().DismissRinging();
    } else {
        TimerApp::GetInstance().AcknowledgeReminder();
    }
    music::MusicApp::Get().EndDuck();
    if (g_ring_modal != nullptr && lv_obj_is_valid(g_ring_modal)) {
        lv_obj_add_flag(g_ring_modal, LV_OBJ_FLAG_HIDDEN);
    }
}

void OnRingSnooze(lv_event_t*) {
    if (g_ring_is_alarm) {
        AlarmApp::GetInstance().SnoozeRinging(5);
    } else {
        TimerApp::GetInstance().Extend(300);
    }
    music::MusicApp::Get().EndDuck();
    if (g_ring_modal != nullptr && lv_obj_is_valid(g_ring_modal)) {
        lv_obj_add_flag(g_ring_modal, LV_OBJ_FLAG_HIDDEN);
    }
}

void EnsureRingModal() {
    if (g_ring_modal != nullptr && lv_obj_is_valid(g_ring_modal)) {
        return;
    }
    lv_obj_t* host = UiManager::GetInstance().OverlayLayer();
    if (host == nullptr) {
        return;
    }
    g_ring_modal = MakeRect(host, 480, 480, lv_color_hex(0x3C2E24), 0, 130);
    lv_obj_set_pos(g_ring_modal, 0, 0);
    EnableClick(g_ring_modal, nullptr);

    lv_obj_t* card = MakeCard(g_ring_modal, 396, 250, 24);
    lv_obj_center(card);
    lv_obj_set_style_border_width(card, 2, 0);
    lv_obj_set_style_border_color(card, C_SALMON, 0);

    lv_obj_t* icon_bg = MakeRect(card, 56, 56, C_CLAY_SOFT, LV_RADIUS_CIRCLE);
    lv_obj_align(icon_bg, LV_ALIGN_TOP_MID, 0, 18);
    lv_obj_t* ic = MakeIcon(icon_bg, MATERIAL_SYMBOLS_ALARM, C_SALMON);
    lv_obj_center(ic);

    g_ring_title = MakeText(card, "时间到了", C_SOFT, TextSize::kTitle, true);
    lv_obj_align(g_ring_title, LV_ALIGN_TOP_MID, 0, 82);

    g_ring_detail = MakeText(card, "", C_MUTED, TextSize::kBody, true);
    lv_obj_set_width(g_ring_detail, 356);
    lv_label_set_long_mode(g_ring_detail, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(g_ring_detail, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(g_ring_detail, LV_ALIGN_TOP_MID, 0, 130);

    lv_obj_t* stop_btn = MakePrimaryButton(card, 174, 48, "关闭提醒", OnRingDismiss, nullptr, 22);
    lv_obj_set_pos(stop_btn, 18, 182);
    g_ring_primary_label = lv_obj_get_child(stop_btn, 0);

    lv_obj_t* snooze_btn = MakeGhostButton(card, 174, 48, "5分钟后", OnRingSnooze, nullptr, 22);
    lv_obj_set_pos(snooze_btn, 204, 182);
    g_ring_secondary_label = lv_obj_get_child(snooze_btn, 0);

    lv_obj_add_flag(g_ring_modal, LV_OBJ_FLAG_HIDDEN);
}

void SyncRingModal() {
    const bool alarm_ringing = AlarmApp::GetInstance().IsRinging();
    const auto timer = TimerApp::GetInstance().Get();
    const bool timer_ringing = timer.reminding;

    if (!alarm_ringing && !timer_ringing) {
        if (g_ring_modal != nullptr && lv_obj_is_valid(g_ring_modal)) {
            lv_obj_add_flag(g_ring_modal, LV_OBJ_FLAG_HIDDEN);
        }
        return;
    }

    EnsureRingModal();
    if (g_ring_modal == nullptr || !lv_obj_is_valid(g_ring_modal)) {
        return;
    }
    const bool was_hidden = lv_obj_has_flag(g_ring_modal, LV_OBJ_FLAG_HIDDEN);
    if (was_hidden) {
        UiManager::GetInstance().NotifyUserActivity();
    }

    if (alarm_ringing) {
        g_ring_is_alarm = true;
        const auto a = AlarmApp::GetInstance().RingingAlarm();
        SetLabelIfChanged(g_ring_title, "闹钟响了");
        SetLabelIfChanged(g_ring_detail, AlarmApp::Format(a).c_str());
        SetLabelIfChanged(g_ring_primary_label, "关闭闹钟");
        SetLabelIfChanged(g_ring_secondary_label, "贪睡 5 分");
    } else {
        g_ring_is_alarm = false;
        const int overdue_min = std::max(0, timer.reminder_count - 1);
        SetLabelIfChanged(g_ring_title, overdue_min > 0 ? "计时器已超时" : "计时器已结束");
        std::string detail = timer.task_name.empty() ? "倒计时" : timer.task_name;
        if (overdue_min > 0) {
            detail += " · 已超时 " + std::to_string(overdue_min) + " 分钟";
        } else {
            detail += " · 要关闭或延长时间吗？";
        }
        SetLabelIfChanged(g_ring_detail, detail.c_str());
        SetLabelIfChanged(g_ring_primary_label, "关闭计时器");
        SetLabelIfChanged(g_ring_secondary_label, "延长 5 分");
    }
    lv_obj_remove_flag(g_ring_modal, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(g_ring_modal);
}

/* ================= 统一业务心跳（500ms） ================= */
void AppTick(lv_timer_t*) {
    static uint32_t s_tick_count = 0;
    ++s_tick_count;

    RefreshClocks(false);

    /* 每 1 秒采样一次设备状态（减少电池 I2C 读取频率） */
    static LiveDeviceInfo s_cached_info;
    if (s_tick_count % 2 == 1) {
        s_cached_info = QueryDeviceInfo();
        RefreshStatusBars(s_cached_info);
    }

    AlarmApp& alarm = AlarmApp::GetInstance();
    alarm.Tick();
    if (alarm.Revision() != g_alarm_revision) {
        AlarmRender();
    }

    WeatherApp& weather = WeatherApp::GetInstance();
    weather.Tick();
    const UiManager& ui = UiManager::GetInstance();
    const bool visible = ui.IsPageVisible();
    const std::string page = ui.CurrentPageId();

    const int left = weather.SecondsUntilLocalReturn();
    if (weather.Revision() != g_weather_revision ||
        (visible && page == "weather" && left != g_weather_return_seconds)) {
        WeatherRender();
    }
    /* 天气自动新鲜度检查降频到每 10 秒一次，避免 500ms 空跑 */
    if (s_tick_count % 20 == 2) {
        weather.RequestRefresh(false);
    }

    if (visible && page == "home") {
        RefreshHomeLiveState(s_cached_info);
    } else if (visible && page == "timer") {
        TimerRender();
    } else if (visible && page == "hanzi" && g_hanzi_board != nullptr &&
               lv_obj_is_valid(g_hanzi_board)) {
        hanzi::Lesson& lesson = hanzi::Lesson::Get();
        const unsigned online_rev = hanzi::OnlineRevision();
        const unsigned dict_rev = hanzi::DictRevision();
        if (online_rev != g_hanzi_online_revision || dict_rev != g_hanzi_dict_revision) {
            g_hanzi_online_revision = online_rev;
            g_hanzi_dict_revision = dict_rev;
            lesson.RefreshOnline();
        }
        if (lesson.Revision() != g_hanzi_seen_revision) {
            HanziSync();
        }
    } else if (visible && page == "music" && g_music_list != nullptr &&
               lv_obj_is_valid(g_music_list)) {
        if (Music().Revision() != g_music_seen_revision) {
            MusicRender();
        }
    } else if (visible && page == "ai") {
        AiDrainChatQueue();
        AiUpdateStatus(s_cached_info);
    } else if (visible && page == "settings" && s_tick_count % 4 == 0) {
        RefreshSettingsLive();
    }

    SyncRingModal();
}

void InstallAlarmHandler() {
#ifdef ESP_PLATFORM
    AlarmApp::GetInstance().SetFireHandler([](const AlarmApp::Alarm& alarm) {
        const std::string message = AlarmApp::Format(alarm);
        Application::GetInstance().Schedule([message]() {
            music::MusicApp::Get().DuckForAlert(10000);
            Application::GetInstance().Alert("闹钟", message.c_str(), "neutral",
                                             Lang::Sounds::OGG_VIBRATION);
        });
    });
#endif
}

void InstallTimerHandler() {
#ifdef ESP_PLATFORM
    auto& app = Application::GetInstance();
    TimerApp::GetInstance().SetFinishHandler([&app]() {
        app.Schedule([]() {
            music::MusicApp::Get().DuckForAlert(5000);
            Application::GetInstance().Alert("计时器", "倒计时已结束", "neutral",
                                             Lang::Sounds::OGG_VIBRATION);
        });
    });
    TimerApp::GetInstance().SetWarningHandler([&app](const std::string& text, int) {
        app.Schedule([text]() {
            music::MusicApp::Get().DuckForAlert(6000);
            Application::GetInstance().Alert("即将结束", text.c_str(), "neutral",
                                             Lang::Sounds::OGG_POPUP);
            // 云端 listen/detect 仅接受唤醒词级别的短文本，由大模型调 self.timer.status 播报详情。
            Application::GetInstance().PromptVoice("计时器快到了", false);
        });
    });
    TimerApp::GetInstance().SetReminderHandler([&app](const std::string& text, int count) {
        app.Schedule([count, text]() {
            music::MusicApp::Get().DuckForAlert(8000);
            char status[32];
            if (count <= 1) {
                std::snprintf(status, sizeof(status), "计时结束");
            } else {
                std::snprintf(status, sizeof(status), "超时 %d 分", count - 1);
            }
            Application::GetInstance().Alert(status, text.c_str(), "neutral",
                                             Lang::Sounds::OGG_VIBRATION);
            Application::GetInstance().PromptVoice(count <= 1 ? "计时器到了" : "计时器超时了",
                                                   true);
        });
    });
#endif
}

}  // namespace

namespace AppUi {

void SetDisplayFonts(const lv_font_t* large, const lv_font_t* small) {
    g_font_lg = large;
    g_font_sm = small;
}

void SetFontResolver(FontResolver resolver) { g_font_resolver = resolver; }

void SetReconfigureWifiCallback(ReconfigureWifiCallback callback) {
    g_reconfigure_wifi_cb = std::move(callback);
}

void Initialize(lv_obj_t* root, const lv_font_t* font) {
    static bool s_initialized = false;
    if (s_initialized) {
        ESP_LOGW(kTag, "AppUi::Initialize() called twice, ignored");
        return;
    }
    s_initialized = true;

    g_font = font;
    if (g_font_lg == nullptr) {
        g_font_lg = font != nullptr ? font : &lv_font_montserrat_14;
    }
    if (g_font_sm == nullptr) {
        g_font_sm = font != nullptr ? font : &lv_font_montserrat_14;
    }

#ifdef ESP_PLATFORM
    InitUiFonts();
#endif

    UiManager& ui = UiManager::GetInstance();
    ui.Initialize(root);

    ui.SetGlobalHideCallback([]() {
        AlarmEditorHide();
        WeatherSheetHide();
        CloseVolumeModal();
        CloseMusicSearch();
        CloseWifiConfirmModal();
    });

    ui.RegisterPage(std::make_unique<LifecyclePage>(
        "home", "首页", CreateHomePage,
        []() {
            StartHomeOrbAnim();
            WeatherRender();
            WeatherApp::GetInstance().RequestRefresh(false);
            RefreshHomeLiveState(QueryDeviceInfo());
        },
        []() { StopHomeOrbAnim(); }));
    ui.RegisterPage(
        std::make_unique<LifecyclePage>("launcher", "功能", CreateLauncherPage, []() {}, []() {}));
    ui.RegisterPage(std::make_unique<LifecyclePage>(
        "ai", "AI 对话", CreateAiPage,
        []() {
            AiUpdateStatus(QueryDeviceInfo());
            AiDrainChatQueue();
            if (g_ai_log != nullptr && lv_obj_is_valid(g_ai_log)) {
                lv_obj_scroll_to_y(g_ai_log, LV_COORD_MAX, LV_ANIM_OFF);
            }
        },
        []() {}));
    ui.RegisterPage(std::make_unique<LifecyclePage>(
        "timer", "计时器", CreateTimerPage,
        []() {
            g_timer_seen_rev = 0xFFFFFFFFu;
            TimerRender();
        },
        []() {}));
    ui.RegisterPage(std::make_unique<LifecyclePage>(
        "alarm", "闹钟", CreateAlarmPage, []() { AlarmRender(); }, []() {}));
    ui.RegisterPage(std::make_unique<LifecyclePage>(
        "weather", "天气", CreateWeatherPage,
        []() {
            WeatherRender();
            WeatherApp::GetInstance().RequestRefresh(false);
        },
        []() {}));
    ui.RegisterPage(std::make_unique<LifecyclePage>(
        "music", "在线音乐", CreateMusicPage, []() { MusicRender(); }, []() {}));
    ui.RegisterPage(std::make_unique<LifecyclePage>(
        "hanzi", "学写字", CreateHanziPage,
        []() {
            hanzi::Lesson::Get().EnsureCurrentFetched();
            HanziSync();
            UpdateHanziTimerState();
        },
        []() {
            if (g_hanzi_timer != nullptr) {
                lv_timer_pause(g_hanzi_timer);
            }
            g_hanzi_touch_active = false;
        }));
    ui.RegisterPage(std::make_unique<LifecyclePage>(
        "settings", "设置", CreateSettingsPage, []() { RefreshSettingsLive(); }, []() {}));

    AlarmApp::GetInstance().Initialize();
    WeatherApp::GetInstance().Initialize();
#ifdef ESP_PLATFORM
    WeatherApp::GetInstance().SetNetworkReadyChecker([]() {
        switch (Application::GetInstance().GetDeviceState()) {
            case kDeviceStateIdle:
            case kDeviceStateConnecting:
            case kDeviceStateListening:
            case kDeviceStateSpeaking:
            case kDeviceStateNotifying:
                return WifiManager::GetInstance().IsConnected();
            default:
                return false;
        }
    });
#endif
    InstallAlarmHandler();
    InstallTimerHandler();

#ifdef ESP_PLATFORM
    Application::GetInstance().RegisterChatTextCallback(
        [](const char* role, const std::string& text) { AiEnqueueChat(role, text); });
#else
    XzClient::Get().RegisterChatTextCallback(
        [](const char* role, const std::string& text) { AiEnqueueChat(role, text); });
#endif
    AiEnqueueChat("assistant", "你好，我是小智。有什么可以帮你？");

    static lv_timer_t* s_app_tick = nullptr;
    if (s_app_tick == nullptr) {
        s_app_tick = lv_timer_create(AppTick, 500, nullptr);
    }

    ui.ShowPage("home", true);

    ESP_LOGI(kTag, "App UI ready (480x480 rounded AMOLED optimized)");
}

}  // namespace AppUi
