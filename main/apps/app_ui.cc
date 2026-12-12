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
#include "ui_theme.h"
#include "weather_app.h"

#include <algorithm>
#include <atomic>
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

/* ---------------- 视觉变量（映射到 ui_theme.h 鼠尾草纸感票据风令牌） ---------------- */
#define C_BG ui_theme::BgBottom()
#define C_SURFACE ui_theme::BgCard()
#define C_SOFTBG ui_theme::BgCardInset()
#define C_LINE ui_theme::BorderCard()
#define C_TEXT ui_theme::TextPrimary()
#define C_SOFT ui_theme::TextPrimary()
#define C_MUTED ui_theme::TextSecondary()
#define C_DIM ui_theme::TextMuted()
#define C_GREEN ui_theme::AccentForest()
#define C_BLUE ui_theme::TileMistFg()
#define C_YELLOW ui_theme::TileButterFg()
#define C_PURPLE ui_theme::TileMintFg()
#define C_ROSE ui_theme::TileEucalyptusFg()
#define C_SALMON ui_theme::AccentApricot()
#define C_DANGER ui_theme::Danger()
#define C_WHITE ui_theme::TextInverse()
#define C_TRACK ui_theme::BorderStrong()
#define C_PAPER ui_theme::BgCard()

#define C_GREEN_SOFT ui_theme::TileSageBg()
#define C_CLAY_SOFT ui_theme::TileApricotBg()
#define C_BLUE_SOFT ui_theme::TileMistBg()
#define C_LILAC_SOFT ui_theme::TileMintBg()
#define C_CARAMEL_SOFT ui_theme::TileButterBg()
#define C_ROSE_SOFT ui_theme::TileEucalyptusBg()
#define C_SLATE_SOFT ui_theme::BgCardInset()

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
    ui_theme::ApplyNoShadow(o);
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
    lv_obj_t* o = MakeRect(parent, w, h, ui_theme::BgCard(), radius);
    ui_theme::ApplyTicketSurface(o, radius);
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

lv_obj_t* MakePrimaryButton(lv_obj_t* parent, int w, int h, const char* text, lv_event_cb_t cb,
                            void* user, int radius = ui_theme::kRadiusInset) {
    lv_obj_t* b = MakeRect(parent, w, h, ui_theme::AccentForest(), radius);
    lv_obj_set_style_border_width(b, ui_theme::kBorderW, 0);
    lv_obj_set_style_border_color(b, ui_theme::AccentForest(), 0);
    lv_obj_set_style_border_opa(b, LV_OPA_COVER, 0);
    EnableClick(b, cb, user);
    lv_obj_t* l = MakeText(b, text, ui_theme::TextInverse(), TextSize::kBody, true);
    lv_obj_center(l);
    return b;
}

lv_obj_t* MakeGhostButton(lv_obj_t* parent, int w, int h, const char* text, lv_event_cb_t cb,
                          void* user, int radius = ui_theme::kRadiusInset) {
    lv_obj_t* b = MakeCard(parent, w, h, radius);
    EnableClick(b, cb, user);
    lv_obj_t* l = MakeText(b, text, ui_theme::TextPrimary(), TextSize::kBody, true);
    lv_obj_center(l);
    return b;
}

/* 返回胶囊：浅明半透薄荷白（无毛玻璃），箭头与文字清晰居中 */
lv_obj_t* MakeBackButton(lv_obj_t* parent, lv_event_cb_t cb) {
    lv_obj_t* b = MakeRect(parent, 78, 36, ui_theme::HeaderChipBg(), ui_theme::kRadiusPill,
                           ui_theme::HeaderChipOpa());
    lv_obj_set_style_border_width(b, ui_theme::kBorderW, 0);
    lv_obj_set_style_border_color(b, ui_theme::HeaderChipBorder(), 0);
    lv_obj_set_style_border_opa(b, LV_OPA_COVER, 0);
    EnableClick(b, cb, nullptr);
    lv_obj_t* icon = MakeIcon20(b, MATERIAL_SYMBOLS_KEYBOARD_ARROW_LEFT, ui_theme::TextPrimary());
    lv_obj_align(icon, LV_ALIGN_LEFT_MID, 7, 0);
    lv_obj_t* label = MakeText(b, "返回", ui_theme::TextPrimary(), TextSize::kSmall, true);
    lv_obj_align(label, LV_ALIGN_RIGHT_MID, -13, 0);
    return b;
}

lv_obj_t* MakeStepButton(lv_obj_t* parent, const char* text, lv_event_cb_t cb, void* user,
                         int w = 48, int h = 44) {
    lv_obj_t* b = MakeRect(parent, w, h, ui_theme::BgCardInset(), 10);
    lv_obj_set_style_border_width(b, ui_theme::kBorderW, 0);
    lv_obj_set_style_border_color(b, ui_theme::BorderCard(), 0);
    lv_obj_set_style_border_opa(b, LV_OPA_COVER, 0);
    EnableClick(b, cb, user);
    lv_obj_t* l = MakeText(b, text, ui_theme::TextPrimary(), TextSize::kBody, true);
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
    lv_obj_set_style_bg_color(sw, on ? ui_theme::AccentForest() : ui_theme::BgCardInset(), 0);
    lv_obj_set_style_bg_opa(sw, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(sw, on ? ui_theme::AccentForest() : ui_theme::BorderCard(), 0);
    lv_obj_t* knob = lv_obj_get_child(sw, 0);
    if (knob != nullptr && lv_obj_is_valid(knob)) {
        lv_obj_align(knob, on ? LV_ALIGN_RIGHT_MID : LV_ALIGN_LEFT_MID, on ? -3 : 3, 0);
        lv_obj_set_style_border_color(knob, on ? ui_theme::AccentForest() : ui_theme::BorderCard(),
                                      0);
    }
}

lv_obj_t* MakeSwitch(lv_obj_t* parent, bool on, lv_event_cb_t cb) {
    lv_obj_t* sw = MakeRect(parent, 48, 26, on ? ui_theme::AccentForest() : ui_theme::BgCardInset(),
                            ui_theme::kRadiusPill);
    lv_obj_set_style_border_width(sw, ui_theme::kBorderW, 0);
    lv_obj_set_style_border_color(sw, on ? ui_theme::AccentForest() : ui_theme::BorderCard(), 0);
    lv_obj_set_style_border_opa(sw, LV_OPA_COVER, 0);
    lv_obj_add_flag(sw, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t* knob = MakeRect(sw, 20, 20, ui_theme::TextInverse(), LV_RADIUS_CIRCLE);
    lv_obj_set_style_border_width(knob, ui_theme::kBorderW, 0);
    lv_obj_set_style_border_color(knob, ui_theme::BorderCard(), 0);
    lv_obj_set_style_border_opa(knob, LV_OPA_COVER, 0);
    SetSwitchState(sw, on);
    if (cb != nullptr) {
        lv_obj_add_event_cb(sw, cb, LV_EVENT_CLICKED, nullptr);
    }
    return sw;
}

void AddBackground(lv_obj_t* parent) {
    lv_obj_t* bg = MakeRect(parent, ui_theme::kScreenW, ui_theme::kScreenH, ui_theme::BgTop(), 0);
    lv_obj_set_pos(bg, 0, 0);
    ui_theme::ApplyScreenGradient(bg);
    lv_obj_remove_flag(bg, LV_OBJ_FLAG_CLICKABLE);
}

/* 票据虚线分隔 + 左右两侧半圆缺口遮罩（零阴影、纯 LVGL 原生图元）。 */
void AddTicketDivider(lv_obj_t* card, lv_obj_t* page_parent, int card_x, int card_y, int card_w,
                      int divider_y, lv_color_t notch_color, const lv_point_precise_t line_pts[2]) {
    lv_obj_t* dash = lv_line_create(card);
    Reset(dash);
    lv_line_set_points(dash, line_pts, 2);
    lv_obj_set_pos(dash, 0, divider_y);
    lv_obj_set_style_line_width(dash, 1, 0);
    lv_obj_set_style_line_color(dash, ui_theme::BorderDashed(), 0);
    lv_obj_set_style_line_opa(dash, LV_OPA_COVER, 0);
    lv_obj_set_style_line_dash_width(dash, ui_theme::kTicketDashW, 0);
    lv_obj_set_style_line_dash_gap(dash, ui_theme::kTicketDashGap, 0);

    const int notch_d = ui_theme::kTicketNotchD;
    const int notch_r = notch_d / 2;
    auto make_notch = [&](int local_x) {
        lv_obj_t* n = MakeRect(card, notch_d, notch_d, notch_color, LV_RADIUS_CIRCLE);
        lv_obj_set_pos(n, local_x, divider_y - notch_r);
        lv_obj_set_style_border_width(n, ui_theme::kBorderW, 0);
        lv_obj_set_style_border_color(n, ui_theme::BorderCard(), 0);
        lv_obj_set_style_border_opa(n, LV_OPA_COVER, 0);
    };
    make_notch(-notch_r - 1);
    make_notch(card_w - notch_r - 1);

    /* 在外层页面上用 2px 细条遮盖卡片外框缺口处竖线，使两侧半圆呈现真实纸票模切感。 */
    lv_obj_t* mask_l = MakeRect(page_parent, 2, notch_d - 2, notch_color, 0);
    lv_obj_set_pos(mask_l, card_x, card_y + divider_y - notch_r + 1);
    lv_obj_t* mask_r = MakeRect(page_parent, 2, notch_d - 2, notch_color, 0);
    lv_obj_set_pos(mask_r, card_x + card_w - 2, card_y + divider_y - notch_r + 1);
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

void OnCycleTheme(lv_event_t*);

/* 顶部状态栏（y=0..38）：透明透出顶部渐变，左右严格内缩 48px 避开物理圆角。
 * show_theme_dot=true 时在状态栏最左侧显示极简圆形主题色点按钮（点击按 0→5 循环切换 6 套主题）。 */
lv_obj_t* CreateStatusBar(lv_obj_t* parent, bool show_theme_dot = false) {
    lv_obj_t* bar = MakeRect(parent, ui_theme::kScreenW, ui_theme::kStatusBarH, ui_theme::BgTop(),
                             0, LV_OPA_TRANSP);
    lv_obj_set_pos(bar, 0, 0);
    lv_obj_set_style_border_side(bar, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(bar, ui_theme::kBorderW, 0);
    lv_obj_set_style_border_color(bar, ui_theme::StatusbarDivider(), 0);
    lv_obj_set_style_border_opa(bar, ui_theme::kStatusbarDividerOpa, 0);

    int clock_x = ui_theme::kCornerSafeX;
    if (show_theme_dot) {
        /* 28×28 易触控隐形热区 + 居中 16×16 主题强调色圆点（白细边，零阴影） */
        lv_obj_t* hit = MakeRect(bar, 28, 28, ui_theme::BgCard(), LV_RADIUS_CIRCLE, LV_OPA_TRANSP);
        lv_obj_align(hit, LV_ALIGN_LEFT_MID, ui_theme::kCornerSafeX - 6, 0);
        EnableClick(hit, OnCycleTheme, nullptr);

        lv_obj_t* swatch = MakeRect(hit, 16, 16, ui_theme::Accent(), LV_RADIUS_CIRCLE);
        lv_obj_set_style_border_width(swatch, 2, 0);
        lv_obj_set_style_border_color(swatch, ui_theme::TextInverse(), 0);
        lv_obj_set_style_border_opa(swatch, LV_OPA_COVER, 0);
        lv_obj_center(swatch);
        clock_x = ui_theme::kCornerSafeX + 26;
    }

    const lv_color_t sb_fg = ui_theme::TextStatusBar();
    lv_obj_t* clock = MakeText(bar, "--:--", sb_fg, TextSize::kSmall, false);
    lv_obj_align(clock, LV_ALIGN_LEFT_MID, clock_x, 0);

    lv_obj_t* dot = MakeDot(bar, ui_theme::Accent(), 7);
    lv_obj_align(dot, LV_ALIGN_LEFT_MID, clock_x + 56, 0);

    lv_obj_t* st = MakeText(bar, "待命", sb_fg, TextSize::kSmall, false);
    lv_obj_align(st, LV_ALIGN_LEFT_MID, clock_x + 68, 0);

    lv_obj_t* wifi = MakeIcon20(bar, MATERIAL_SYMBOLS_WIFI, sb_fg);
    lv_obj_align(wifi, LV_ALIGN_RIGHT_MID, -112, 0);

    /* 电池图标 + 电量百分比，全部在 x <= 432 内 */
    lv_obj_t* bat = MakeRect(bar, 24, 12, ui_theme::BgCard(), 3, LV_OPA_TRANSP);
    lv_obj_set_style_border_width(bat, 1, 0);
    lv_obj_set_style_border_color(bat, sb_fg, 0);
    lv_obj_set_style_border_opa(bat, LV_OPA_COVER, 0);
    lv_obj_align(bat, LV_ALIGN_RIGHT_MID, -82, 0);
    lv_obj_t* fill = MakeRect(bat, 18, 6, ui_theme::AccentForest(), 1);
    lv_obj_align(fill, LV_ALIGN_LEFT_MID, 2, 0);
    lv_obj_t* nub = MakeRect(bar, 2, 5, sb_fg, 1);
    lv_obj_align_to(nub, bat, LV_ALIGN_OUT_RIGHT_MID, 0, 0);

    lv_obj_t* bat_pct = MakeText(bar, "", sb_fg, TextSize::kSmall, false);
    lv_obj_align(bat_pct, LV_ALIGN_RIGHT_MID, -ui_theme::kCornerSafeX, 0);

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
        info.battery_charging
            ? ui_theme::TileButterFg()
            : (info.battery_percent <= 20 ? ui_theme::AccentApricot() : ui_theme::AccentForest());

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
            lv_obj_set_style_text_color(
                s.wifi,
                info.wifi_connected ? ui_theme::TextStatusBar() : ui_theme::TextStatusBarMuted(),
                0);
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

/* ---------------- 统一页头（y=44..84，深林炭灰标题 + 浅明胶囊控件） ---------------- */
void CreateHeader(lv_obj_t* parent, const char* title, lv_event_cb_t right_cb = OnHome,
                  const char* right_icon = MATERIAL_SYMBOLS_HOME) {
    lv_obj_t* back = MakeBackButton(parent, OnBack);
    lv_obj_set_pos(back, ui_theme::kPagePadX, 46);

    lv_obj_t* t = MakeText(parent, title, ui_theme::TextStatusBar(), TextSize::kTitle, true);
    lv_obj_set_width(t, 240);
    lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(t, LV_LABEL_LONG_DOT);
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 48);

    if (right_cb != nullptr && right_icon != nullptr) {
        lv_obj_t* rb = MakeRect(parent, 36, 36, ui_theme::HeaderChipBg(), ui_theme::kRadiusPill,
                                ui_theme::HeaderChipOpa());
        lv_obj_set_style_border_width(rb, ui_theme::kBorderW, 0);
        lv_obj_set_style_border_color(rb, ui_theme::HeaderChipBorder(), 0);
        lv_obj_set_style_border_opa(rb, LV_OPA_COVER, 0);
        EnableClick(rb, right_cb, nullptr);
        lv_obj_t* ic = MakeIcon20(rb, right_icon, ui_theme::TextPrimary());
        lv_obj_center(ic);
        lv_obj_set_pos(rb, ui_theme::kScreenW - ui_theme::kPagePadX - 36, 46);
    }
}

/* ---------------- 清晰 LVGL 矢量天气图标（零位图、零阴影，一眼辨识） ---------------- */
enum class WeatherGlyphKind : int {
    kNone = 0,
    kSun = 1,
    kPartly = 2,
    kCloud = 3,
    kRain = 4,
    kSnow = 5,
    kStorm = 6,
};

WeatherGlyphKind WeatherCodeToKind(int code) {
    if (code < 0) {
        return WeatherGlyphKind::kNone;
    }
    if (code == 0) {
        return WeatherGlyphKind::kSun;
    }
    if (code == 1 || code == 2) {
        return WeatherGlyphKind::kPartly;
    }
    if (code >= 95) {
        return WeatherGlyphKind::kStorm;
    }
    if ((code >= 71 && code <= 77) || code == 85 || code == 86) {
        return WeatherGlyphKind::kSnow;
    }
    if ((code >= 51 && code <= 67) || (code >= 80 && code <= 82)) {
        return WeatherGlyphKind::kRain;
    }
    return WeatherGlyphKind::kCloud;
}

lv_obj_t* CreateWeatherGlyphSlot(lv_obj_t* parent, int size) {
    lv_obj_t* slot = lv_obj_create(parent);
    Reset(slot);
    lv_obj_set_size(slot, size, size);
    lv_obj_remove_flag(slot, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_user_data(slot, nullptr);
    return slot;
}

void DrawWeatherCloud(lv_obj_t* slot, int s, int ox, int oy, int scale_pct, lv_color_t col) {
    auto sc = [s, scale_pct](int v) { return std::max(2, (v * s * scale_pct) / 3600); };
    const int base_w = sc(24);
    const int base_h = sc(10);
    const int puff_l = sc(12);
    const int puff_r = sc(15);
    lv_obj_t* p1 = MakeRect(slot, puff_l, puff_l, col, LV_RADIUS_CIRCLE);
    lv_obj_set_pos(p1, ox + sc(2), oy + sc(4));
    lv_obj_t* p2 = MakeRect(slot, puff_r, puff_r, col, LV_RADIUS_CIRCLE);
    lv_obj_set_pos(p2, ox + sc(9), oy);
    lv_obj_t* base = MakeRect(slot, base_w, base_h, col, LV_RADIUS_CIRCLE);
    lv_obj_set_pos(base, ox, oy + sc(7));
}

void SetWeatherGlyph(lv_obj_t* slot, int wmo_code, int size) {
    if (slot == nullptr || !lv_obj_is_valid(slot)) {
        return;
    }
    const WeatherGlyphKind kind = WeatherCodeToKind(wmo_code);
    const int tag = static_cast<int>(kind) * 64 + size;
    if (reinterpret_cast<intptr_t>(lv_obj_get_user_data(slot)) == tag) {
        return;
    }
    lv_obj_set_user_data(slot, reinterpret_cast<void*>(static_cast<intptr_t>(tag)));
    lv_obj_clean(slot);
    if (kind == WeatherGlyphKind::kNone) {
        return;
    }

    auto px = [size](int v) { return (v * size + 18) / 36; };
    const lv_color_t sun_col = lv_color_hex(0xF0A432);
    const lv_color_t sun_halo = lv_color_hex(0xF8D58B);
    const lv_color_t cloud_col = lv_color_hex(0x7496AE);
    const lv_color_t cloud_back = lv_color_hex(0x9BB6C9);
    const lv_color_t rain_col = lv_color_hex(0x4A90D9);
    const lv_color_t snow_col = lv_color_hex(0x63A9E0);
    const lv_color_t bolt_col = lv_color_hex(0xF0A432);

    switch (kind) {
        case WeatherGlyphKind::kSun: {
            /* 暖黄太阳圆心 + 4 向短光芒 + 柔和光圈，清晰醒目 */
            const int ray_l = std::max(3, px(6));
            const int ray_t = std::max(2, px(3));
            lv_obj_t* r_top = MakeRect(slot, ray_t, ray_l, sun_col, LV_RADIUS_CIRCLE);
            lv_obj_align(r_top, LV_ALIGN_TOP_MID, 0, px(1));
            lv_obj_t* r_bot = MakeRect(slot, ray_t, ray_l, sun_col, LV_RADIUS_CIRCLE);
            lv_obj_align(r_bot, LV_ALIGN_BOTTOM_MID, 0, -px(1));
            lv_obj_t* r_l = MakeRect(slot, ray_l, ray_t, sun_col, LV_RADIUS_CIRCLE);
            lv_obj_align(r_l, LV_ALIGN_LEFT_MID, px(1), 0);
            lv_obj_t* r_r = MakeRect(slot, ray_l, ray_t, sun_col, LV_RADIUS_CIRCLE);
            lv_obj_align(r_r, LV_ALIGN_RIGHT_MID, -px(1), 0);

            const int halo_d = std::max(10, px(20));
            lv_obj_t* halo = MakeRect(slot, halo_d, halo_d, sun_halo, LV_RADIUS_CIRCLE);
            lv_obj_center(halo);
            const int core_d = std::max(8, px(15));
            lv_obj_t* core = MakeRect(slot, core_d, core_d, sun_col, LV_RADIUS_CIRCLE);
            lv_obj_center(core);
            break;
        }
        case WeatherGlyphKind::kPartly: {
            /* 右上暖黄太阳 + 前景柔和白云（多云） */
            const int sun_d = std::max(7, px(14));
            lv_obj_t* sun = MakeRect(slot, sun_d, sun_d, sun_col, LV_RADIUS_CIRCLE);
            lv_obj_set_pos(sun, px(16), px(3));
            DrawWeatherCloud(slot, size, px(4), px(12), 100, cloud_col);
            break;
        }
        case WeatherGlyphKind::kCloud: {
            /* 双层柔雾云朵（阴天/雾） */
            DrawWeatherCloud(slot, size, px(10), px(7), 82, cloud_back);
            DrawWeatherCloud(slot, size, px(4), px(13), 100, cloud_col);
            break;
        }
        case WeatherGlyphKind::kRain: {
            /* 云朵 + 3 滴清晰蓝雨滴 */
            DrawWeatherCloud(slot, size, px(5), px(4), 100, cloud_col);
            const int dw = std::max(2, px(3));
            const int dh = std::max(4, px(7));
            for (int i = 0; i < 3; ++i) {
                lv_obj_t* drop = MakeRect(slot, dw, dh, rain_col, LV_RADIUS_CIRCLE);
                lv_obj_set_pos(drop, px(9 + i * 7), px(24 + (i == 1 ? 3 : 0)));
            }
            break;
        }
        case WeatherGlyphKind::kSnow: {
            /* 冰蓝云朵 + 3 颗雪花圆点 */
            DrawWeatherCloud(slot, size, px(5), px(4), 100, cloud_back);
            const int d = std::max(3, px(5));
            for (int i = 0; i < 3; ++i) {
                lv_obj_t* fl = MakeRect(slot, d, d, snow_col, LV_RADIUS_CIRCLE);
                lv_obj_set_pos(fl, px(8 + i * 7), px(25 + (i == 1 ? 3 : 0)));
            }
            break;
        }
        case WeatherGlyphKind::kStorm: {
            /* 深灰云朵 + 醒目暖黄闪电 */
            DrawWeatherCloud(slot, size, px(5), px(4), 100, lv_color_hex(0x5E7488));
            const int bw = std::max(3, px(6));
            const int bh = std::max(3, px(5));
            lv_obj_t* b1 = MakeRect(slot, bw, bh, bolt_col, 2);
            lv_obj_set_pos(b1, px(15), px(22));
            lv_obj_t* b2 = MakeRect(slot, bw, bh, bolt_col, 2);
            lv_obj_set_pos(b2, px(13), px(26));
            lv_obj_t* b3 = MakeRect(slot, std::max(2, px(4)), std::max(3, px(5)), bolt_col, 2);
            lv_obj_set_pos(b3, px(15), px(29));
            break;
        }
        default:
            break;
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

/* ================= 首页（纸感票据风 · 4 主题实时切换） ================= */
lv_obj_t* g_home_orb = nullptr;
lv_obj_t* g_home_ring = nullptr;
lv_obj_t* g_home_online_stamp = nullptr;
lv_obj_t* g_home_online_label = nullptr;
lv_obj_t* g_home_ai_title = nullptr;
lv_obj_t* g_home_ai_stamp = nullptr;
lv_obj_t* g_home_ai_stamp_label = nullptr;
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
    if (g_home_online_stamp != nullptr && lv_obj_is_valid(g_home_online_stamp)) {
        ui_theme::ApplyPaperStamp(
            g_home_online_stamp,
            info.wifi_connected ? ui_theme::AccentSoft() : ui_theme::BgCardInset(),
            info.wifi_connected ? ui_theme::AccentBorder() : ui_theme::BorderDashed());
    }
    if (g_home_online_label != nullptr && lv_obj_is_valid(g_home_online_label)) {
        SetLabelIfChanged(g_home_online_label, info.wifi_connected ? "在线" : "离线");
        lv_obj_set_style_text_color(
            g_home_online_label,
            info.wifi_connected ? ui_theme::Accent() : ui_theme::TextSecondary(), 0);
    }

    const char* title = "小智正在待命";
    const char* stamp_txt = "待命";
    lv_color_t stamp_bg = ui_theme::AccentSoft();
    lv_color_t stamp_bd = ui_theme::AccentBorder();
    lv_color_t stamp_fg = ui_theme::Accent();
    lv_color_t orb_col = ui_theme::Accent();

    if (info.listening) {
        title = "小智正在聆听…";
        stamp_txt = "聆听中";
        stamp_bg = ui_theme::AccentApricotSoft();
        stamp_bd = ui_theme::AccentApricotBorder();
        stamp_fg = ui_theme::Danger();
        orb_col = ui_theme::Danger();
    } else if (std::strcmp(info.state_text, "回复中") == 0) {
        title = "小智正在回答…";
        stamp_txt = "回答中";
        stamp_bg = ui_theme::TileMistBg();
        stamp_bd = ui_theme::BorderCard();
        stamp_fg = ui_theme::TileMistFg();
        orb_col = ui_theme::TileMistFg();
    } else if (std::strcmp(info.state_text, "连接中") == 0) {
        title = "正在连接云端…";
        stamp_txt = "连接中";
        stamp_bg = ui_theme::AccentApricotSoft();
        stamp_bd = ui_theme::AccentApricotBorder();
        stamp_fg = ui_theme::AccentApricot();
        orb_col = ui_theme::AccentApricot();
    } else if (!info.wifi_connected) {
        title = "网络未连接";
        stamp_txt = "离线";
        stamp_bg = ui_theme::BgCardInset();
        stamp_bd = ui_theme::BorderDashed();
        stamp_fg = ui_theme::TextSecondary();
        orb_col = ui_theme::TextSecondary();
    }

    if (g_home_ai_title != nullptr && lv_obj_is_valid(g_home_ai_title)) {
        SetLabelIfChanged(g_home_ai_title, title);
    }
    if (g_home_orb != nullptr && lv_obj_is_valid(g_home_orb)) {
        lv_obj_set_style_bg_color(g_home_orb, orb_col, 0);
    }
    if (g_home_ring != nullptr && lv_obj_is_valid(g_home_ring)) {
        lv_obj_set_style_bg_color(g_home_ring, stamp_bg, 0);
    }
    if (g_home_ai_stamp != nullptr && lv_obj_is_valid(g_home_ai_stamp)) {
        ui_theme::ApplyPaperStamp(g_home_ai_stamp, stamp_bg, stamp_bd);
    }
    if (g_home_ai_stamp_label != nullptr && lv_obj_is_valid(g_home_ai_stamp_label)) {
        SetLabelIfChanged(g_home_ai_stamp_label, stamp_txt);
        lv_obj_set_style_text_color(g_home_ai_stamp_label, stamp_fg, 0);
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
            std::snprintf(buf, sizeof(buf), "%d个", en);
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
    CreateStatusBar(parent, true);

    /* ---------- 1. 纯白纸感票据主卡（y=46..182, 444×136） ---------- */
    constexpr int kHeroX = ui_theme::kPagePadX;
    constexpr int kHeroY = 46;
    constexpr int kHeroW = ui_theme::kScreenW - kHeroX * 2; /* 444 */
    constexpr int kHeroH = 136;
    constexpr int kHeroDividerY = 92;

    lv_obj_t* hero = MakeCard(parent, kHeroW, kHeroH, ui_theme::kRadiusHero);
    lv_obj_set_pos(hero, kHeroX, kHeroY);

    /* 左侧超大时钟数字（48px，主字色） */
    lv_obj_t* clock = MakeDigits(hero, "--:--", ui_theme::TextPrimary(), 48);
    lv_obj_align(clock, LV_ALIGN_TOP_LEFT, 18, 22);

    /* 右侧柔和天气内嵌卡（点击进天气页） */
    lv_obj_t* weather = MakeRect(hero, 152, 68, ui_theme::BgCardCool(), ui_theme::kRadiusInset);
    lv_obj_set_style_border_width(weather, ui_theme::kBorderW, 0);
    lv_obj_set_style_border_color(weather, ui_theme::BorderCard(), 0);
    lv_obj_set_style_border_opa(weather, LV_OPA_COVER, 0);
    lv_obj_align(weather, LV_ALIGN_TOP_RIGHT, -14, 11);
    EnableClick(weather, OnNavTo, const_cast<char*>("weather"));

    g_home_weather_city =
        MakeText(weather, "实时天气", ui_theme::TextSecondary(), TextSize::kSmall, false);
    lv_obj_set_width(g_home_weather_city, 98);
    lv_label_set_long_mode(g_home_weather_city, LV_LABEL_LONG_DOT);
    lv_obj_align(g_home_weather_city, LV_ALIGN_TOP_LEFT, 10, 7);

    g_home_weather_icon = CreateWeatherGlyphSlot(weather, 24);
    lv_obj_align(g_home_weather_icon, LV_ALIGN_TOP_RIGHT, -8, 5);
    SetWeatherGlyph(g_home_weather_icon, 1, 24);

    g_home_weather_temp = MakeDigits(weather, "--°", ui_theme::TextPrimary(), 24);
    lv_obj_align(g_home_weather_temp, LV_ALIGN_BOTTOM_LEFT, 10, -7);

    g_home_weather_desc =
        MakeText(weather, "点击查看", ui_theme::TextSecondary(), TextSize::kSmall, false);
    lv_obj_set_width(g_home_weather_desc, 72);
    lv_obj_set_style_text_align(g_home_weather_desc, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_long_mode(g_home_weather_desc, LV_LABEL_LONG_DOT);
    lv_obj_align(g_home_weather_desc, LV_ALIGN_BOTTOM_RIGHT, -10, -9);

    /* 票据中间虚线分隔 + 两侧半圆模切缺口（随当前主题渐变 Y 自动插值匹配） */
    static const lv_point_precise_t kHomeDividerPts[2] = {{12, 0}, {kHeroW - 12, 0}};
    AddTicketDivider(hero, parent, kHeroX, kHeroY, kHeroW, kHeroDividerY,
                     ui_theme::NotchAtY(kHeroY + kHeroDividerY), kHomeDividerPts);

    /* 底部票根区：左侧主题强调色日期 + 右侧在线状态纸印章 */
    lv_obj_t* date = MakeText(hero, "--月--日 · --", ui_theme::Accent(), TextSize::kSmall, false);
    lv_obj_align(date, LV_ALIGN_BOTTOM_LEFT, 18, -10);
    RegisterClock(clock, date);
    RefreshClocks(true);

    g_home_online_stamp = MakeRect(hero, 56, 24, ui_theme::AccentSoft(), LV_RADIUS_CIRCLE);
    ui_theme::ApplyPaperStamp(g_home_online_stamp, ui_theme::AccentSoft(),
                              ui_theme::AccentBorder());
    lv_obj_align(g_home_online_stamp, LV_ALIGN_BOTTOM_RIGHT, -16, -7);
    g_home_online_label =
        MakeText(g_home_online_stamp, "在线", ui_theme::Accent(), TextSize::kSmall, true);
    lv_obj_center(g_home_online_label);

    /* ---------- 2. 纯白悬浮胶囊待命条（y=192..248, 444×56，精简单行不拥挤） ---------- */
    lv_obj_t* ai = MakeCard(parent, kHeroW, 56, ui_theme::kRadiusPill);
    lv_obj_set_pos(ai, kHeroX, 192);
    EnableClick(ai, OnNavTo, const_cast<char*>("ai"));

    /* 左侧主题强调色状态核心圆（外圈浅柔环 34px + 实心强调色 14px） */
    g_home_ring = MakeRect(ai, 34, 34, ui_theme::AccentSoft(), LV_RADIUS_CIRCLE);
    lv_obj_align(g_home_ring, LV_ALIGN_LEFT_MID, 12, 0);
    g_home_orb = MakeRect(g_home_ring, 14, 14, ui_theme::Accent(), LV_RADIUS_CIRCLE);
    lv_obj_center(g_home_orb);

    /* 单行垂直居中，清爽留白 */
    g_home_ai_title = MakeText(ai, "小智正在待命", ui_theme::TextPrimary(), TextSize::kBody, false);
    lv_obj_set_width(g_home_ai_title, 248);
    lv_label_set_long_mode(g_home_ai_title, LV_LABEL_LONG_DOT);
    lv_obj_align(g_home_ai_title, LV_ALIGN_LEFT_MID, 58, 0);

    /* 右侧状态纸印章（点印章快捷启停语音对话）+ 主题色右箭头 */
    g_home_ai_stamp = MakeRect(ai, 62, 24, ui_theme::AccentSoft(), LV_RADIUS_CIRCLE);
    ui_theme::ApplyPaperStamp(g_home_ai_stamp, ui_theme::AccentSoft(), ui_theme::AccentBorder());
    lv_obj_align(g_home_ai_stamp, LV_ALIGN_RIGHT_MID, -36, 0);
    EnableClick(g_home_ai_stamp, OnAiMic, nullptr);
    lv_obj_clear_flag(g_home_ai_stamp, LV_OBJ_FLAG_EVENT_BUBBLE);
    g_home_ai_stamp_label =
        MakeText(g_home_ai_stamp, "待命", ui_theme::Accent(), TextSize::kSmall, true);
    lv_obj_center(g_home_ai_stamp_label);

    lv_obj_t* ai_chev = MakeIcon20(ai, MATERIAL_SYMBOLS_KEYBOARD_ARROW_RIGHT, ui_theme::Accent());
    lv_obj_align(ai_chev, LV_ALIGN_RIGHT_MID, -10, 0);

    /* ---------- 3. 底部 2×3 低饱和粉彩六宫格（计时器/闹钟/天气/在线音乐/学写字/设置） ----------
     */
    struct TileSpec {
        const char* icon;
        const char* title;
        const char* page;
        lv_color_t fg;
        lv_color_t bg;
        lv_obj_t** badge_slot;
    };
    const TileSpec tiles[6] = {
        {MATERIAL_SYMBOLS_SCHEDULE, "计时器", "timer", ui_theme::TileApricotFg(),
         ui_theme::TileApricotBg(), &g_home_badge_timer},
        {MATERIAL_SYMBOLS_ALARM, "闹钟", "alarm", ui_theme::TileButterFg(),
         ui_theme::TileButterBg(), &g_home_badge_alarm},
        {MATERIAL_SYMBOLS_BRIGHTNESS_6, "天气", "weather", ui_theme::TileMistFg(),
         ui_theme::TileMistBg(), nullptr},
        {MATERIAL_SYMBOLS_MUSIC_NOTE, "在线音乐", "music", ui_theme::TileMintFg(),
         ui_theme::TileMintBg(), &g_home_badge_music},
        {MATERIAL_SYMBOLS_EDIT_SQUARE, "学写字", "hanzi", ui_theme::TileEucalyptusFg(),
         ui_theme::TileEucalyptusBg(), nullptr},
        {MATERIAL_SYMBOLS_SETTINGS, "设置", "settings", ui_theme::TileSageFg(),
         ui_theme::TileSageBg(), nullptr},
    };
    for (int i = 0; i < 6; ++i) {
        const int col = i % 3;
        const int row = i / 3;
        constexpr int margin_x = ui_theme::kPagePadX;
        constexpr int total_w = ui_theme::kScreenW - margin_x * 2;
        constexpr int gap_x = ui_theme::kGridGapX;
        constexpr int tile_w = (total_w - gap_x * 2) / 3;
        constexpr int tile_h = 96;
        const int x = margin_x + col * (tile_w + gap_x);
        const int y = 258 + row * (tile_h + ui_theme::kGridGapY);

        lv_obj_t* tile = MakeCard(parent, tile_w, tile_h, ui_theme::kRadiusCard);
        if (ui_theme::IsDark()) {
            lv_obj_set_style_bg_color(tile, ui_theme::BgTileCard(), 0);
            lv_obj_set_style_border_color(tile, ui_theme::BorderTileCard(), 0);
        }
        lv_obj_set_pos(tile, x, y);
        EnableClick(tile, OnNavTo, const_cast<char*>(tiles[i].page));

        const lv_color_t box_bg = ui_theme::IsDark() ? ui_theme::TileDarkIconBg() : tiles[i].bg;
        const lv_color_t icon_fg = ui_theme::IsDark() ? ui_theme::TileDarkIconFg() : tiles[i].fg;
        lv_obj_t* icon_box = MakeRect(tile, 42, 42, box_bg, ui_theme::kRadiusTileIcon);
        lv_obj_align(icon_box, LV_ALIGN_TOP_MID, 0, 14);
        if (std::strcmp(tiles[i].page, "weather") == 0) {
            lv_obj_t* wg = CreateWeatherGlyphSlot(icon_box, 26);
            lv_obj_center(wg);
            SetWeatherGlyph(wg, 1, 26);
        } else {
            lv_obj_t* ic = MakeIcon20(icon_box, tiles[i].icon, icon_fg);
            lv_obj_center(ic);
        }

        lv_obj_t* tt =
            MakeText(tile, tiles[i].title, ui_theme::TextPrimary(), TextSize::kBody, true);
        lv_obj_align(tt, LV_ALIGN_BOTTOM_MID, 0, -13);

        if (tiles[i].badge_slot != nullptr) {
            const lv_color_t badge_fg = ui_theme::IsDark() ? ui_theme::Accent() : tiles[i].fg;
            lv_obj_t* badge = MakeText(tile, "", badge_fg, TextSize::kSmall, false);
            lv_obj_align(badge, LV_ALIGN_TOP_RIGHT, -8, 6);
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
    const Item items[6] = {
        {MATERIAL_SYMBOLS_CHAT_BUBBLE, "AI 对话", "语音与快捷问答", "ai", ui_theme::TileSageFg(),
         ui_theme::TileSageBg()},
        {MATERIAL_SYMBOLS_SCHEDULE, "计时器", "倒计时与任务提醒", "timer",
         ui_theme::TileApricotFg(), ui_theme::TileApricotBg()},
        {MATERIAL_SYMBOLS_ALARM, "闹钟", "精准定时与重复", "alarm", ui_theme::TileButterFg(),
         ui_theme::TileButterBg()},
        {MATERIAL_SYMBOLS_BRIGHTNESS_6, "天气", "实时与四天预报", "weather", ui_theme::TileMistFg(),
         ui_theme::TileMistBg()},
        {MATERIAL_SYMBOLS_MUSIC_NOTE, "在线音乐", "搜索播放与音量", "music", ui_theme::TileMintFg(),
         ui_theme::TileMintBg()},
        {MATERIAL_SYMBOLS_EDIT_SQUARE, "学写字", "笔顺演示与描红", "hanzi",
         ui_theme::TileEucalyptusFg(), ui_theme::TileEucalyptusBg()},
    };
    for (int i = 0; i < 6; ++i) {
        const int col = i % 2;
        const int row = i / 2;
        constexpr int margin_x = ui_theme::kPagePadX;
        constexpr int card_w = (ui_theme::kScreenW - margin_x * 2 - ui_theme::kGridGapX) / 2;
        constexpr int card_h = 94;
        lv_obj_t* card = MakeCard(parent, card_w, card_h, ui_theme::kRadiusCard);
        lv_obj_set_pos(card, margin_x + col * (card_w + ui_theme::kGridGapX), 92 + row * 104);
        EnableClick(card, OnNavTo, const_cast<char*>(items[i].page));

        lv_obj_t* ib = MakeRect(card, 44, 44, items[i].soft, ui_theme::kRadiusTileIcon);
        lv_obj_align(ib, LV_ALIGN_LEFT_MID, 14, 0);
        lv_obj_t* ic = MakeIcon20(ib, items[i].icon, items[i].color);
        lv_obj_center(ic);

        lv_obj_t* t =
            MakeText(card, items[i].title, ui_theme::TextPrimary(), TextSize::kBody, false);
        lv_obj_align(t, LV_ALIGN_TOP_LEFT, 68, 18);
        lv_obj_t* s =
            MakeText(card, items[i].sub, ui_theme::TextSecondary(), TextSize::kSmall, false);
        lv_obj_set_width(s, card_w - 76);
        lv_label_set_long_mode(s, LV_LABEL_LONG_DOT);
        lv_obj_align(s, LV_ALIGN_BOTTOM_LEFT, 68, -18);
    }

    /* 底部安全区系统设置入口（左右内缩 64px 避开 48px 物理圆角） */
    lv_obj_t* set_btn = MakeCard(parent, 352, 46, ui_theme::kRadiusPill);
    lv_obj_set_pos(set_btn, 64, 408);
    EnableClick(set_btn, OnNavTo, const_cast<char*>("settings"));
    lv_obj_t* sic = MakeIcon20(set_btn, MATERIAL_SYMBOLS_SETTINGS, ui_theme::AccentForest());
    lv_obj_align(sic, LV_ALIGN_CENTER, -48, 0);
    lv_obj_t* st = MakeText(set_btn, "系统设置", ui_theme::TextPrimary(), TextSize::kBody, true);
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

    /* 每条消息放在 440px 全宽行容器里，左右配 34×34 纸感头像（「智」/「我」） */
    lv_obj_t* row = lv_obj_create(g_ai_log);
    Reset(row);
    lv_obj_set_width(row, 440);
    lv_obj_set_height(row, LV_SIZE_CONTENT);

    if (sys) {
        lv_obj_t* pill =
            MakeRect(row, 340, LV_SIZE_CONTENT, ui_theme::BgCardInset(), ui_theme::kRadiusInset);
        lv_obj_set_style_border_width(pill, ui_theme::kBorderW, 0);
        lv_obj_set_style_border_color(pill, ui_theme::BorderCard(), 0);
        lv_obj_set_style_border_opa(pill, LV_OPA_COVER, 0);
        lv_obj_set_style_pad_hor(pill, 12, 0);
        lv_obj_set_style_pad_ver(pill, 7, 0);
        lv_obj_align(pill, LV_ALIGN_TOP_MID, 0, 0);
        lv_obj_t* label =
            MakeText(pill, text.c_str(), ui_theme::TextSecondary(), TextSize::kSmall, false);
        lv_obj_set_width(label, 316);
        lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
        return;
    }

    lv_obj_t* avatar =
        MakeRect(row, 34, 34, user ? ui_theme::TileMistBg() : ui_theme::AccentForestSoft(),
                 ui_theme::kRadiusControl);
    lv_obj_set_style_border_width(avatar, ui_theme::kBorderW, 0);
    lv_obj_set_style_border_color(
        avatar, user ? ui_theme::BorderCard() : ui_theme::AccentForestBorder(), 0);
    lv_obj_set_style_border_opa(avatar, LV_OPA_COVER, 0);
    lv_obj_align(avatar, user ? LV_ALIGN_TOP_RIGHT : LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_t* av_lbl =
        MakeText(avatar, user ? "我" : "智",
                 user ? ui_theme::TileMistFg() : ui_theme::AccentForest(), TextSize::kSmall, true);
    lv_obj_center(av_lbl);

    lv_obj_t* bubble = MakeRect(row, 342, LV_SIZE_CONTENT,
                                user ? ui_theme::AccentForestSoft() : ui_theme::BgCard(), 18);
    lv_obj_set_style_border_width(bubble, ui_theme::kBorderW, 0);
    lv_obj_set_style_border_color(
        bubble, user ? ui_theme::AccentForestBorder() : ui_theme::BorderCard(), 0);
    lv_obj_set_style_border_opa(bubble, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(bubble, 14, 0);
    lv_obj_set_style_pad_ver(bubble, 10, 0);
    lv_obj_align(bubble, user ? LV_ALIGN_TOP_RIGHT : LV_ALIGN_TOP_LEFT, user ? -44 : 44, 0);

    lv_obj_t* label =
        MakeText(bubble, text.c_str(), ui_theme::TextPrimary(), TextSize::kBody, false);
    lv_obj_set_width(label, 314);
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
    const bool active = info.busy || info.listening;
    const lv_color_t pill_bg = info.listening
                                   ? ui_theme::Danger()
                                   : (active ? ui_theme::AccentForest() : ui_theme::HeaderChipBg());
    const lv_opa_t pill_opa =
        active ? static_cast<lv_opa_t>(LV_OPA_COVER) : ui_theme::kHeaderChipOpa;
    const lv_color_t pill_bd =
        info.listening ? ui_theme::Danger()
                       : (active ? ui_theme::AccentForest() : ui_theme::AccentForestBorder());
    const lv_color_t pill_fg = active ? ui_theme::TextInverse() : ui_theme::AccentForest();

    if (g_ai_pill_label != nullptr && lv_obj_is_valid(g_ai_pill_label)) {
        SetLabelIfChanged(g_ai_pill_label, info.state_text);
        lv_obj_set_style_text_color(g_ai_pill_label, pill_fg, 0);
    }
    if (g_ai_pill != nullptr && lv_obj_is_valid(g_ai_pill)) {
        lv_obj_set_style_bg_color(g_ai_pill, pill_bg, 0);
        lv_obj_set_style_bg_opa(g_ai_pill, pill_opa, 0);
        lv_obj_set_style_border_color(g_ai_pill, pill_bd, 0);
    }
    if (g_ai_mic_btn != nullptr && lv_obj_is_valid(g_ai_mic_btn)) {
        const lv_color_t bg = info.listening
                                  ? ui_theme::Danger()
                                  : (info.busy ? ui_theme::TileMistFg() : ui_theme::AccentForest());
        lv_obj_set_style_bg_color(g_ai_mic_btn, bg, 0);
    }
    if (g_ai_mic_icon != nullptr && lv_obj_is_valid(g_ai_mic_icon)) {
        SetLabelIfChanged(g_ai_mic_icon,
                          info.listening ? MATERIAL_SYMBOLS_MIC : MATERIAL_SYMBOLS_MIC_OFF);
        lv_obj_set_style_text_color(g_ai_mic_icon, ui_theme::TextInverse(), 0);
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
    lv_obj_set_pos(back, ui_theme::kPagePadX, 46);
    lv_obj_t* title = MakeText(parent, "AI 对话", ui_theme::TextPrimary(), TextSize::kTitle, true);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 48);

    /* 右上角状态印章胶囊（待命半透薄荷白 / 对话中森林绿实底，点击也可快捷启停对话） */
    g_ai_pill = MakeRect(parent, 74, 30, ui_theme::HeaderChipBg(), ui_theme::kRadiusPill,
                         ui_theme::kHeaderChipOpa);
    lv_obj_set_style_border_width(g_ai_pill, ui_theme::kBorderW, 0);
    lv_obj_set_style_border_color(g_ai_pill, ui_theme::AccentForestBorder(), 0);
    lv_obj_set_style_border_opa(g_ai_pill, LV_OPA_COVER, 0);
    lv_obj_set_pos(g_ai_pill, ui_theme::kScreenW - ui_theme::kPagePadX - 74, 49);
    EnableClick(g_ai_pill, OnAiMic, nullptr);
    g_ai_pill_label = MakeText(g_ai_pill, "待命", ui_theme::AccentForest(), TextSize::kSmall, true);
    lv_obj_center(g_ai_pill_label);

    g_ai_log = lv_obj_create(parent);
    Reset(g_ai_log);
    lv_obj_set_pos(g_ai_log, ui_theme::kPagePadX, 92);
    lv_obj_set_size(g_ai_log, ui_theme::kScreenW - ui_theme::kPagePadX * 2, 304);
    lv_obj_add_flag(g_ai_log, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(g_ai_log, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(g_ai_log, LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_set_scroll_dir(g_ai_log, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(g_ai_log, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_flex_flow(g_ai_log, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(g_ai_log, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_gap(g_ai_log, 12, 0);
    lv_obj_set_style_pad_top(g_ai_log, 4, 0);
    lv_obj_set_style_pad_bottom(g_ai_log, 8, 0);

    /* 底部操作区：纯白胶囊快捷指令 + 森林绿语音按钮（安全避开底部 48px 物理圆角） */
    static const char* kChips[3] = {"今天天气", "放首音乐", "教我写字"};
    for (int i = 0; i < 3; ++i) {
        lv_obj_t* chip = MakeCard(parent, 110, 42, ui_theme::kRadiusPill);
        lv_obj_set_pos(chip, 26 + i * 118, 411);
        EnableClick(chip, OnAiChip, const_cast<char*>(kChips[i]));
        lv_obj_t* cl = MakeText(chip, kChips[i], ui_theme::TextPrimary(), TextSize::kBody, true);
        lv_obj_center(cl);
    }

    g_ai_mic_btn = MakeRect(parent, 52, 52, ui_theme::AccentForest(), LV_RADIUS_CIRCLE);
    lv_obj_set_pos(g_ai_mic_btn, 396, 406);
    EnableClick(g_ai_mic_btn, OnAiMic, nullptr);
    g_ai_mic_icon = MakeIcon20(g_ai_mic_btn, MATERIAL_SYMBOLS_MIC_OFF, ui_theme::TextInverse());
    lv_obj_center(g_ai_mic_icon);

    std::vector<std::pair<std::string, std::string>> history;
    {
        std::lock_guard<std::mutex> lock(g_ai_chat_mutex);
        history = g_ai_chat_history;
        g_ai_chat_queue.clear();
        g_ai_seen_chat_revision = g_ai_chat_revision;
    }
    if (history.empty()) {
        AiAddBubble("assistant",
                    "你好，我是小智。点下方快捷指令，或直接说「你好小智」开始对话吧。");
    } else {
        for (const auto& item : history) {
            AiAddBubble(item.first.c_str(), item.second);
        }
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
lv_obj_t* g_timer_state_pill = nullptr;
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
        lv_color_t text_col = ui_theme::TextSecondary();
        lv_color_t pill_bg = ui_theme::BgCardInset();
        lv_color_t pill_border = ui_theme::BorderCard();
        if (timer.reminding) {
            state = "时间到 · 已提醒 " + std::to_string(timer.reminder_count) + " 次";
            text_col = ui_theme::Danger();
            pill_bg = ui_theme::AccentApricotSoft();
            pill_border = ui_theme::Danger();
        } else if (timer.finished || timer.remaining_seconds <= 0) {
            state = "时间到";
            text_col = ui_theme::Danger();
            pill_bg = ui_theme::AccentApricotSoft();
            pill_border = ui_theme::Danger();
        } else if (timer.running) {
            state = "倒计时中";
            text_col = ui_theme::AccentForest();
            pill_bg = ui_theme::AccentForestSoft();
            pill_border = ui_theme::AccentForestBorder();
        } else if (timer.active && timer.remaining_seconds != timer.total_seconds) {
            state = "已暂停";
            text_col = ui_theme::AccentApricot();
            pill_bg = ui_theme::AccentApricotSoft();
            pill_border = ui_theme::AccentApricotBorder();
        }
        SetLabelIfChanged(g_timer_state, state.c_str());
        lv_obj_set_style_text_color(g_timer_state, text_col, 0);
        if (g_timer_state_pill != nullptr && lv_obj_is_valid(g_timer_state_pill)) {
            lv_obj_set_style_bg_color(g_timer_state_pill, pill_bg, 0);
            lv_obj_set_style_border_color(g_timer_state_pill, pill_border, 0);
        }
    }
    if (g_timer_arc != nullptr && lv_obj_is_valid(g_timer_arc)) {
        const int pct = timer.total_seconds > 0 ? (display_sec * 100) / timer.total_seconds : 0;
        lv_arc_set_value(g_timer_arc, pct);
        const lv_color_t arc_col = timer.reminding ? ui_theme::Danger()
                                                   : (timer.running ? ui_theme::AccentForestDeep()
                                                                    : ui_theme::AccentForest());
        lv_obj_set_style_arc_color(g_timer_arc, arc_col, LV_PART_INDICATOR);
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
        lv_obj_set_style_bg_color(card, on ? ui_theme::AccentForestSoft() : ui_theme::BgCard(), 0);
        lv_obj_set_style_border_color(card, on ? ui_theme::AccentForest() : ui_theme::BorderCard(),
                                      0);
        if (g_preset_labels[i] != nullptr && lv_obj_is_valid(g_preset_labels[i])) {
            lv_obj_set_style_text_color(
                g_preset_labels[i], on ? ui_theme::AccentForest() : ui_theme::TextSecondary(), 0);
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

    /* 纯白票据主卡（y=90..346，上半部倒计时圆环 + 虚线缺口 + 下半部设定时长存根） */
    constexpr int kCardX = ui_theme::kPagePadX;
    constexpr int kCardY = 90;
    constexpr int kCardW = ui_theme::kScreenW - ui_theme::kPagePadX * 2;
    constexpr int kCardH = 256;
    constexpr int kDivY = 198;

    lv_obj_t* ticket = MakeCard(parent, kCardW, kCardH, ui_theme::kRadiusHero);
    lv_obj_set_pos(ticket, kCardX, kCardY);

    lv_obj_t* arc = lv_arc_create(ticket);
    lv_obj_set_size(arc, 174, 174);
    lv_obj_align(arc, LV_ALIGN_TOP_MID, 0, 12);
    lv_obj_set_style_bg_opa(arc, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(arc, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(arc, 0, LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc, 10, LV_PART_MAIN);
    lv_obj_set_style_arc_color(arc, ui_theme::BgCardInset(), LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(arc, true, LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc, 10, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(arc, ui_theme::AccentForest(), LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(arc, true, LV_PART_INDICATOR);
    lv_obj_remove_style(arc, nullptr, LV_PART_KNOB);
    lv_obj_remove_flag(arc, LV_OBJ_FLAG_CLICKABLE);
    lv_arc_set_bg_angles(arc, 0, 360);
    lv_arc_set_rotation(arc, 270);
    lv_arc_set_range(arc, 0, 100);
    lv_arc_set_value(arc, 100);
    g_timer_arc = arc;

    g_timer_task = MakeText(arc, "倒计时", ui_theme::TextSecondary(), TextSize::kSmall, true);
    lv_obj_set_width(g_timer_task, 124);
    lv_obj_set_style_text_align(g_timer_task, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(g_timer_task, LV_LABEL_LONG_DOT);
    lv_obj_align(g_timer_task, LV_ALIGN_CENTER, 0, -48);

    g_timer_digits = MakeDigits(arc, "05:00", ui_theme::TextPrimary(), 48);
    lv_obj_align(g_timer_digits, LV_ALIGN_CENTER, 0, -4);

    g_timer_state_pill =
        MakeRect(arc, LV_SIZE_CONTENT, 24, ui_theme::BgCardInset(), ui_theme::kRadiusPill);
    lv_obj_set_style_border_width(g_timer_state_pill, ui_theme::kBorderW, 0);
    lv_obj_set_style_border_color(g_timer_state_pill, ui_theme::BorderCard(), 0);
    lv_obj_set_style_border_opa(g_timer_state_pill, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(g_timer_state_pill, 10, 0);
    lv_obj_set_style_pad_ver(g_timer_state_pill, 2, 0);
    lv_obj_align(g_timer_state_pill, LV_ALIGN_CENTER, 0, 40);

    g_timer_state =
        MakeText(g_timer_state_pill, "准备就绪", ui_theme::TextSecondary(), TextSize::kSmall, true);
    lv_obj_set_style_max_width(g_timer_state, 124, 0);
    lv_label_set_long_mode(g_timer_state, LV_LABEL_LONG_DOT);
    lv_obj_center(g_timer_state);

    static const lv_point_precise_t kTimerDivPts[2] = {{14, 0}, {kCardW - 14, 0}};
    AddTicketDivider(ticket, parent, kCardX, kCardY, kCardW, kDivY,
                     ui_theme::NotchAtY(kCardY + kDivY), kTimerDivPts);

    /* 下半部票据存根：设定时长 + 微调步进器 */
    lv_obj_t* stub_lbl =
        MakeText(ticket, "设定时长", ui_theme::TextSecondary(), TextSize::kSmall, true);
    lv_obj_set_pos(stub_lbl, 18, 218);

    auto make_stub_btn = [ticket](const char* text, lv_event_cb_t cb) {
        lv_obj_t* b = MakeRect(ticket, 62, 34, ui_theme::BgCardInset(), 10);
        lv_obj_set_style_border_width(b, ui_theme::kBorderW, 0);
        lv_obj_set_style_border_color(b, ui_theme::BorderCard(), 0);
        lv_obj_set_style_border_opa(b, LV_OPA_COVER, 0);
        EnableClick(b, cb, nullptr);
        lv_obj_t* l = MakeText(b, text, ui_theme::TextPrimary(), TextSize::kSmall, true);
        lv_obj_center(l);
        return b;
    };
    lv_obj_t* minus = make_stub_btn("-1分", OnTimerMinus);
    lv_obj_set_pos(minus, 218, 210);

    g_timer_duration = MakeDigits(ticket, "05:00", ui_theme::TextPrimary(), 28);
    lv_obj_set_width(g_timer_duration, 86);
    lv_obj_set_style_text_align(g_timer_duration, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(g_timer_duration, 282, 212);

    lv_obj_t* plus = make_stub_btn("+1分", OnTimerPlus);
    lv_obj_set_pos(plus, 368, 210);

    /* 预设时长：4 列齐宽（18..462） */
    for (int i = 0; i < kPresetCount; ++i) {
        lv_obj_t* card = MakeCard(parent, 105, 38, ui_theme::kRadiusControl);
        lv_obj_set_pos(card, ui_theme::kPagePadX + i * 113, 356);
        EnableClick(card, OnTimerPreset,
                    reinterpret_cast<void*>(static_cast<intptr_t>(kPresetSec[i])));
        g_preset_cards[i] = card;
        g_preset_labels[i] =
            MakeText(card, kPresetText[i], ui_theme::TextSecondary(), TextSize::kSmall, true);
        lv_obj_center(g_preset_labels[i]);
    }

    /* 底部主/次操作按钮：左右内缩 36px 避开底部物理圆角 */
    lv_obj_t* start = MakePrimaryButton(parent, 198, 44, "开始", OnTimerStartPause, nullptr,
                                        ui_theme::kRadiusInset);
    lv_obj_set_pos(start, 36, 406);
    g_timer_toggle = lv_obj_get_child(start, 0);

    lv_obj_t* reset =
        MakeGhostButton(parent, 198, 44, "重置", OnTimerReset, nullptr, ui_theme::kRadiusInset);
    lv_obj_set_pos(reset, 246, 406);
    g_timer_reset_label = lv_obj_get_child(reset, 0);

    g_timer_seen_rev = 0xFFFFFFFFu;
    TimerRender();
}

/* ================= 闹钟 ================= */
constexpr int kAlarmRowHeight = 66;
constexpr int kAlarmRowGap = 8;

lv_obj_t* g_alarm_list = nullptr;
lv_obj_t* g_alarm_empty = nullptr;
lv_obj_t* g_alarm_editor = nullptr;
lv_obj_t* g_alarm_edit_hour_lbl = nullptr;
lv_obj_t* g_alarm_edit_min_lbl = nullptr;
lv_obj_t* g_alarm_edit_label_lbl = nullptr;
lv_obj_t* g_alarm_edit_title = nullptr;
lv_obj_t* g_alarm_repeat_btns[3] = {};
lv_obj_t* g_alarm_repeat_labels[3] = {};
constexpr std::uint8_t kRepeatMasks[3] = {0x00, 0x3E, 0x80};
constexpr const char* kRepeatNames[3] = {"每天", "工作日", "单次"};
constexpr int kAlarmLabelPresetCount = 6;
constexpr const char* kAlarmLabelPresets[kAlarmLabelPresetCount] = {"新闹钟", "起床", "喝水",
                                                                    "提醒",   "运动", "睡觉"};

std::uint64_t g_alarm_edit_id = 0;
int g_alarm_edit_hour = 7;
int g_alarm_edit_minute = 0;
std::uint8_t g_alarm_edit_mask = 0;
std::string g_alarm_edit_label = "新闹钟";
int g_alarm_label_idx = 0;
unsigned g_alarm_revision = 0xFFFFFFFFu;

void AlarmEditorRender() {
    char hbuf[8];
    char mbuf[8];
    std::snprintf(hbuf, sizeof(hbuf), "%02d", g_alarm_edit_hour);
    std::snprintf(mbuf, sizeof(mbuf), "%02d", g_alarm_edit_minute);
    SetLabelIfChanged(g_alarm_edit_hour_lbl, hbuf);
    SetLabelIfChanged(g_alarm_edit_min_lbl, mbuf);
    SetLabelIfChanged(g_alarm_edit_label_lbl,
                      g_alarm_edit_label.empty() ? "新闹钟" : g_alarm_edit_label.c_str());
    SetLabelIfChanged(g_alarm_edit_title, g_alarm_edit_id != 0 ? "编辑闹钟" : "添加闹钟");
    for (int i = 0; i < 3; ++i) {
        if (g_alarm_repeat_btns[i] == nullptr || !lv_obj_is_valid(g_alarm_repeat_btns[i])) {
            continue;
        }
        const bool active = (i == 0 && (g_alarm_edit_mask == 0 || g_alarm_edit_mask == 0x7F)) ||
                            (i > 0 && g_alarm_edit_mask == kRepeatMasks[i]);
        lv_obj_set_style_bg_color(g_alarm_repeat_btns[i],
                                  active ? ui_theme::AccentSoft() : ui_theme::BgBottom(), 0);
        lv_obj_set_style_border_color(g_alarm_repeat_btns[i],
                                      active ? ui_theme::Accent() : ui_theme::BorderCard(), 0);
        if (g_alarm_repeat_labels[i] != nullptr && lv_obj_is_valid(g_alarm_repeat_labels[i])) {
            lv_obj_set_style_text_color(g_alarm_repeat_labels[i],
                                        active ? ui_theme::Accent() : ui_theme::TextSecondary(), 0);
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
        g_alarm_edit_label = target->label.empty() ? "新闹钟" : target->label;
        g_alarm_edit_id = target->id;
    } else {
        g_alarm_edit_hour = 7;
        g_alarm_edit_minute = 0;
        g_alarm_edit_mask = 0;
        g_alarm_edit_label = "新闹钟";
        g_alarm_label_idx = 0;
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

void OnAlarmLabelCycle(lv_event_t*) {
    g_alarm_label_idx = (g_alarm_label_idx + 1) % kAlarmLabelPresetCount;
    g_alarm_edit_label = kAlarmLabelPresets[g_alarm_label_idx];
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
    const std::string lbl = g_alarm_edit_label.empty() ? "闹钟" : g_alarm_edit_label;
    if (g_alarm_edit_id != 0) {
        app.UpdateById(g_alarm_edit_id, g_alarm_edit_hour, g_alarm_edit_minute, lbl,
                       g_alarm_edit_mask);
    } else {
        app.Add(g_alarm_edit_hour, g_alarm_edit_minute, lbl, g_alarm_edit_mask);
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

    static const lv_point_precise_t kAlarmVDivPts[2] = {{0, 0}, {0, 36}};
    constexpr int kRowW = ui_theme::kScreenW - ui_theme::kPagePadX * 2;

    for (size_t i = 0; i < alarms.size(); ++i) {
        const auto& alarm = alarms[i];
        lv_obj_t* card = MakeCard(g_alarm_list, kRowW, kAlarmRowHeight, ui_theme::kRadiusCard);
        lv_obj_set_pos(card, 0, static_cast<int>(i) * (kAlarmRowHeight + kAlarmRowGap));
        EnableClick(card, OnAlarmEdit, reinterpret_cast<void*>(static_cast<uintptr_t>(alarm.id)));
        if (!alarm.enabled) {
            lv_obj_set_style_bg_color(card, ui_theme::BgCardInset(), 0);
        }

        char tbuf[12];
        std::snprintf(tbuf, sizeof(tbuf), "%02d:%02d", alarm.hour, alarm.minute);
        lv_obj_t* time_label = MakeDigits(
            card, tbuf, alarm.enabled ? ui_theme::TextPrimary() : ui_theme::TextMuted(), 28);
        lv_obj_align(time_label, LV_ALIGN_LEFT_MID, 14, 0);

        lv_obj_t* vdash = lv_line_create(card);
        Reset(vdash);
        lv_line_set_points(vdash, kAlarmVDivPts, 2);
        lv_obj_align(vdash, LV_ALIGN_LEFT_MID, 108, 0);
        lv_obj_set_style_line_width(vdash, 1, 0);
        lv_obj_set_style_line_color(vdash, ui_theme::BorderDashed(), 0);
        lv_obj_set_style_line_opa(vdash, LV_OPA_COVER, 0);
        lv_obj_set_style_line_dash_width(vdash, ui_theme::kTicketDashW, 0);
        lv_obj_set_style_line_dash_gap(vdash, ui_theme::kTicketDashGap, 0);

        const std::string title_txt = alarm.label.empty() ? std::string("闹钟") : alarm.label;
        lv_obj_t* title = MakeText(card, title_txt.c_str(),
                                   alarm.enabled ? ui_theme::TextPrimary() : ui_theme::TextMuted(),
                                   TextSize::kBody, false);
        lv_obj_set_width(title, 200);
        lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
        lv_obj_align(title, LV_ALIGN_TOP_LEFT, 120, 12);

        const std::string rep_txt = AlarmApp::RepeatText(alarm.weekday_mask);
        lv_obj_t* rep = MakeText(card, rep_txt.c_str(),
                                 alarm.enabled ? ui_theme::TextSecondary() : ui_theme::TextMuted(),
                                 TextSize::kSmall, false);
        lv_obj_set_width(rep, 200);
        lv_label_set_long_mode(rep, LV_LABEL_LONG_DOT);
        lv_obj_align(rep, LV_ALIGN_BOTTOM_LEFT, 120, -11);

        lv_obj_t* sw = MakeSwitch(card, alarm.enabled, nullptr);
        lv_obj_add_event_cb(sw, OnAlarmToggle, LV_EVENT_CLICKED,
                            reinterpret_cast<void*>(static_cast<uintptr_t>(alarm.id)));
        lv_obj_align(sw, LV_ALIGN_RIGHT_MID, -56, 0);
        lv_obj_clear_flag(sw, LV_OBJ_FLAG_EVENT_BUBBLE);

        lv_obj_t* del = MakeRect(card, 34, 34, ui_theme::BgCardInset(), 10);
        lv_obj_align(del, LV_ALIGN_RIGHT_MID, -12, 0);
        EnableClick(del, OnAlarmDelete, reinterpret_cast<void*>(static_cast<uintptr_t>(alarm.id)));
        lv_obj_clear_flag(del, LV_OBJ_FLAG_EVENT_BUBBLE);
        lv_obj_t* del_ic = MakeIcon20(del, MATERIAL_SYMBOLS_DELETE, ui_theme::TextSecondary());
        lv_obj_center(del_ic);
    }
}

void CreateAlarmPage(lv_obj_t* parent) {
    AddBackground(parent);
    CreateStatusBar(parent);
    CreateHeader(parent, "闹钟");

    constexpr int kCardW = ui_theme::kScreenW - ui_theme::kPagePadX * 2;

    /* 直接展示闹钟列表（去掉顶部多余的模拟时钟摘要卡） */
    g_alarm_list = lv_obj_create(parent);
    Reset(g_alarm_list);
    lv_obj_set_pos(g_alarm_list, ui_theme::kPagePadX, 92);
    lv_obj_set_size(g_alarm_list, kCardW, 302);
    lv_obj_add_flag(g_alarm_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(g_alarm_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(g_alarm_list, LV_SCROLLBAR_MODE_OFF);

    g_alarm_empty = MakeCard(parent, kCardW, 96, ui_theme::kRadiusCard);
    lv_obj_set_pos(g_alarm_empty, ui_theme::kPagePadX, 136);
    lv_obj_t* empty_lbl = MakeText(g_alarm_empty, "还没有闹钟，点击下方按钮添加",
                                   ui_theme::TextSecondary(), TextSize::kSmall, true);
    lv_obj_center(empty_lbl);

    /* 底部主按钮：左右内缩 36px 避开底部物理圆角 */
    lv_obj_t* add = MakePrimaryButton(parent, 408, 44, "+ 添加闹钟", OnAlarmAdd, nullptr,
                                      ui_theme::kRadiusInset);
    lv_obj_set_pos(add, 36, 408);

    /* 严格对齐原型 HTML 的添加/编辑闹钟弹层 */
    g_alarm_editor = MakeRect(parent, 480, 480, ui_theme::ModalScrim(), 0, 115);
    lv_obj_set_pos(g_alarm_editor, 0, 0);
    EnableClick(g_alarm_editor, OnAlarmEditorCancel, nullptr);

    lv_obj_t* card = MakeCard(g_alarm_editor, 404, 282, ui_theme::kRadiusHero);
    lv_obj_center(card);
    EnableClick(card, nullptr);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_EVENT_BUBBLE);

    g_alarm_edit_title =
        MakeText(card, "添加闹钟", ui_theme::TextPrimary(), TextSize::kTitle, false);
    lv_obj_set_pos(g_alarm_edit_title, 20, 16);

    /* 行 1：时间  [ - ] 07 [ + ] : [ - ] 00 [ + ] */
    lv_obj_t* time_lbl = MakeText(card, "时间", ui_theme::TextSecondary(), TextSize::kSmall, false);
    lv_obj_set_pos(time_lbl, 20, 72);

    auto make_small_step = [card](const char* text, lv_event_cb_t cb, int delta) {
        lv_obj_t* b = MakeRect(card, 38, 36, ui_theme::BgBottom(), 10);
        lv_obj_set_style_border_width(b, ui_theme::kBorderW, 0);
        lv_obj_set_style_border_color(b, ui_theme::BorderCard(), 0);
        lv_obj_set_style_border_opa(b, LV_OPA_COVER, 0);
        EnableClick(b, cb, reinterpret_cast<void*>(static_cast<intptr_t>(delta)));
        lv_obj_t* l = MakeText(b, text, ui_theme::TextPrimary(), TextSize::kBody, true);
        lv_obj_center(l);
        return b;
    };
    lv_obj_t* h_dn = make_small_step("-", OnAlarmHourStep, -1);
    lv_obj_set_pos(h_dn, 94, 62);
    g_alarm_edit_hour_lbl = MakeText(card, "07", ui_theme::TextPrimary(), TextSize::kBody, true);
    lv_obj_set_width(g_alarm_edit_hour_lbl, 56);
    lv_obj_set_style_text_align(g_alarm_edit_hour_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(g_alarm_edit_hour_lbl, 134, 70);
    lv_obj_t* h_up = make_small_step("+", OnAlarmHourStep, 1);
    lv_obj_set_pos(h_up, 192, 62);

    lv_obj_t* colon = MakeText(card, ":", ui_theme::TextSecondary(), TextSize::kBody, true);
    lv_obj_set_width(colon, 16);
    lv_obj_set_style_text_align(colon, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(colon, 232, 70);

    lv_obj_t* m_dn = make_small_step("-", OnAlarmMinuteStep, -1);
    lv_obj_set_pos(m_dn, 250, 62);
    g_alarm_edit_min_lbl = MakeText(card, "00", ui_theme::TextPrimary(), TextSize::kBody, true);
    lv_obj_set_width(g_alarm_edit_min_lbl, 56);
    lv_obj_set_style_text_align(g_alarm_edit_min_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(g_alarm_edit_min_lbl, 290, 70);
    lv_obj_t* m_up = make_small_step("+", OnAlarmMinuteStep, 1);
    lv_obj_set_pos(m_up, 348, 62);

    /* 行 2：标签（点击循环切换常用闹钟标签） */
    lv_obj_t* tag_lbl = MakeText(card, "标签", ui_theme::TextSecondary(), TextSize::kSmall, false);
    lv_obj_set_pos(tag_lbl, 20, 122);
    lv_obj_t* tag_box = MakeRect(card, 292, 38, ui_theme::BgBottom(), 10);
    lv_obj_set_style_border_width(tag_box, ui_theme::kBorderW, 0);
    lv_obj_set_style_border_color(tag_box, ui_theme::BorderCard(), 0);
    lv_obj_set_style_border_opa(tag_box, LV_OPA_COVER, 0);
    lv_obj_set_pos(tag_box, 94, 112);
    EnableClick(tag_box, OnAlarmLabelCycle, nullptr);
    g_alarm_edit_label_lbl =
        MakeText(tag_box, "新闹钟", ui_theme::TextPrimary(), TextSize::kSmall, false);
    lv_obj_align(g_alarm_edit_label_lbl, LV_ALIGN_LEFT_MID, 12, 0);
    lv_obj_t* tag_hint =
        MakeText(tag_box, "点击切换", ui_theme::TextMuted(), TextSize::kSmall, false);
    lv_obj_align(tag_hint, LV_ALIGN_RIGHT_MID, -10, 0);

    /* 行 3：重复（每天 / 工作日 / 单次） */
    lv_obj_t* rep_lbl = MakeText(card, "重复", ui_theme::TextSecondary(), TextSize::kSmall, false);
    lv_obj_set_pos(rep_lbl, 20, 174);
    for (int i = 0; i < 3; ++i) {
        lv_obj_t* rb = MakeCard(card, 92, 36, 10);
        lv_obj_set_pos(rb, 94 + i * 100, 164);
        EnableClick(rb, OnAlarmRepeatSelect, reinterpret_cast<void*>(static_cast<intptr_t>(i)));
        g_alarm_repeat_btns[i] = rb;
        g_alarm_repeat_labels[i] =
            MakeText(rb, kRepeatNames[i], ui_theme::TextSecondary(), TextSize::kSmall, true);
        lv_obj_center(g_alarm_repeat_labels[i]);
    }

    /* 右下角：取消 + 保存 */
    lv_obj_t* cancel = MakeGhostButton(card, 78, 40, "取消", OnAlarmEditorCancel, nullptr,
                                       ui_theme::kRadiusControl);
    lv_obj_set_pos(cancel, 222, 222);
    lv_obj_t* save = MakePrimaryButton(card, 78, 40, "保存", OnAlarmEditorSave, nullptr,
                                       ui_theme::kRadiusControl);
    lv_obj_set_pos(save, 308, 222);

    lv_obj_add_flag(g_alarm_editor, LV_OBJ_FLAG_HIDDEN);
    AlarmRender();
}

/* ================= 天气 ================= */
constexpr int kWeatherHours = 6; /* 6 列宽敞排版，不出现空的第 8 列 */
constexpr int kWeatherDays = 4;
constexpr int kWeatherBarW = 168;

lv_obj_t* g_weather_temp = nullptr;
lv_obj_t* g_weather_desc = nullptr;
lv_obj_t* g_weather_place = nullptr;
lv_obj_t* g_weather_icon = nullptr;
lv_obj_t* g_weather_metrics = nullptr;
lv_obj_t* g_weather_updated = nullptr;
lv_obj_t* g_weather_mode_pill = nullptr;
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
    int icon_code = 1;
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
            icon_code = data.code;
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
        icon_code = data.code;
    } else {
        place_text = "点右上角刷新获取实时天气";
    }

    SetLabelIfChanged(g_weather_temp, temp_text);
    SetLabelIfChanged(g_weather_desc, desc_text.c_str());
    if (g_weather_place != nullptr && lv_obj_is_valid(g_weather_place)) {
        SetLabelIfChanged(g_weather_place, place_text.c_str());
        lv_obj_set_style_text_color(g_weather_place,
                                    has_error ? ui_theme::Danger() : ui_theme::TextSecondary(), 0);
    }
    SetWeatherGlyph(g_weather_icon, icon_code, 36);
    SetLabelIfChanged(g_weather_metrics,
                      metrics_text.empty() ? "实时天气数据" : metrics_text.c_str());
    SetLabelIfChanged(g_weather_updated, updated_text.empty() ? "待更新" : updated_text.c_str());

    g_weather_return_seconds = weather.SecondsUntilLocalReturn();
    if (g_weather_mode != nullptr && lv_obj_is_valid(g_weather_mode)) {
        char entry[64];
        const std::string city = data.valid ? data.city : weather.City();
        const bool is_temp = g_weather_return_seconds > 0;
        if (is_temp) {
            std::snprintf(entry, sizeof(entry), "临时 %d:%02d", g_weather_return_seconds / 60,
                          g_weather_return_seconds % 60);
        } else {
            std::snprintf(entry, sizeof(entry), "%s · 切换", city.c_str());
        }
        SetLabelIfChanged(g_weather_mode, entry);
        lv_obj_set_style_text_color(
            g_weather_mode, is_temp ? ui_theme::AccentApricot() : ui_theme::AccentForest(), 0);
        if (g_weather_mode_pill != nullptr && lv_obj_is_valid(g_weather_mode_pill)) {
            lv_obj_set_style_bg_color(
                g_weather_mode_pill,
                is_temp ? ui_theme::AccentApricotSoft() : ui_theme::AccentForestSoft(), 0);
            lv_obj_set_style_border_color(
                g_weather_mode_pill,
                is_temp ? ui_theme::AccentApricotBorder() : ui_theme::AccentForestBorder(), 0);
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
            SetWeatherGlyph(g_weather_hour_icon[i], h.code, 22);
            SetLabelIfChanged(g_weather_hour_temp[i], t);
        } else {
            SetLabelIfChanged(g_weather_hour_label[i], "--");
            SetWeatherGlyph(g_weather_hour_icon[i], -1, 22);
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
            SetWeatherGlyph(g_weather_day_icon[i], day.code, 20);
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
            SetWeatherGlyph(g_weather_day_icon[i], -1, 20);
            SetLabelIfChanged(g_weather_day_range[i], "--");
            lv_obj_add_flag(g_weather_day_bar[i], LV_OBJ_FLAG_HIDDEN);
        }
    }

    /* 同步首页天气小卡 */
    SetLabelIfChanged(g_home_weather_city, data.valid ? data.city.c_str() : weather.City().c_str());
    SetLabelIfChanged(g_home_weather_temp, temp_text);
    SetLabelIfChanged(g_home_weather_desc, desc_text.c_str());
    SetWeatherGlyph(g_home_weather_icon, icon_code, 24);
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

    /* 1. 实时天气纯白票据主卡（y=90..208，虚线分隔 + 两侧半圆缺口 + 存根指标/城市切换印章） */
    constexpr int kCardX = ui_theme::kPagePadX;
    constexpr int kCardY = 90;
    constexpr int kCardW = ui_theme::kScreenW - ui_theme::kPagePadX * 2;
    constexpr int kCardH = 118;
    constexpr int kDivY = 78;

    lv_obj_t* now = MakeCard(parent, kCardW, kCardH, ui_theme::kRadiusHero);
    lv_obj_set_pos(now, kCardX, kCardY);

    g_weather_temp = MakeDigits(now, "--°", ui_theme::TextPrimary(), 48);
    lv_obj_align(g_weather_temp, LV_ALIGN_TOP_LEFT, 16, 6);

    g_weather_desc = MakeText(now, "加载中…", ui_theme::TextPrimary(), TextSize::kBody, false);
    lv_obj_set_width(g_weather_desc, 224);
    lv_label_set_long_mode(g_weather_desc, LV_LABEL_LONG_DOT);
    lv_obj_align(g_weather_desc, LV_ALIGN_TOP_LEFT, 122, 12);

    g_weather_place =
        MakeText(now, "正在获取…", ui_theme::TextSecondary(), TextSize::kSmall, false);
    lv_obj_set_width(g_weather_place, 224);
    lv_label_set_long_mode(g_weather_place, LV_LABEL_LONG_DOT);
    lv_obj_align(g_weather_place, LV_ALIGN_TOP_LEFT, 122, 42);

    lv_obj_t* icon_bg = MakeRect(now, 54, 54, ui_theme::BgCardCool(), LV_RADIUS_CIRCLE);
    lv_obj_set_style_border_width(icon_bg, ui_theme::kBorderW, 0);
    lv_obj_set_style_border_color(icon_bg, ui_theme::BorderCard(), 0);
    lv_obj_set_style_border_opa(icon_bg, LV_OPA_COVER, 0);
    lv_obj_align(icon_bg, LV_ALIGN_TOP_RIGHT, -16, 11);
    g_weather_icon = CreateWeatherGlyphSlot(icon_bg, 36);
    lv_obj_center(g_weather_icon);
    SetWeatherGlyph(g_weather_icon, 1, 36);

    static const lv_point_precise_t kWeatherDivPts[2] = {{14, 0}, {kCardW - 14, 0}};
    AddTicketDivider(now, parent, kCardX, kCardY, kCardW, kDivY, ui_theme::NotchAtY(kCardY + kDivY),
                     kWeatherDivPts);

    /* 下半部票据存根：左侧天气指标胶囊 + 右侧可点击切换城市印章 */
    lv_obj_t* metrics_pill =
        MakeRect(now, LV_SIZE_CONTENT, 24, ui_theme::BgCardCool(), ui_theme::kRadiusPill);
    lv_obj_set_style_pad_hor(metrics_pill, 10, 0);
    lv_obj_set_style_pad_ver(metrics_pill, 2, 0);
    lv_obj_align(metrics_pill, LV_ALIGN_BOTTOM_LEFT, 14, -8);
    g_weather_metrics =
        MakeText(metrics_pill, "实时天气数据", ui_theme::TextPrimary(), TextSize::kSmall, false);
    lv_obj_set_style_max_width(g_weather_metrics, 272, 0);
    lv_label_set_long_mode(g_weather_metrics, LV_LABEL_LONG_DOT);
    lv_obj_center(g_weather_metrics);

    g_weather_mode_pill =
        MakeRect(now, LV_SIZE_CONTENT, 24, ui_theme::AccentForestSoft(), ui_theme::kRadiusPill);
    lv_obj_set_style_border_width(g_weather_mode_pill, ui_theme::kBorderW, 0);
    lv_obj_set_style_border_color(g_weather_mode_pill, ui_theme::AccentForestBorder(), 0);
    lv_obj_set_style_border_opa(g_weather_mode_pill, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(g_weather_mode_pill, 10, 0);
    lv_obj_set_style_pad_ver(g_weather_mode_pill, 2, 0);
    lv_obj_align(g_weather_mode_pill, LV_ALIGN_BOTTOM_RIGHT, -14, -8);
    EnableClick(g_weather_mode_pill, OnWeatherSheetOpen, nullptr);
    g_weather_mode =
        MakeText(g_weather_mode_pill, "切换城市", ui_theme::AccentForest(), TextSize::kSmall, true);
    lv_obj_set_style_max_width(g_weather_mode, 120, 0);
    lv_label_set_long_mode(g_weather_mode, LV_LABEL_LONG_DOT);
    lv_obj_center(g_weather_mode);

    /* 2. 逐小时预报标题 + 6 枚独立纯白圆角小卡（y=214..308） */
    lv_obj_t* h_title =
        MakeText(parent, "逐小时预报", ui_theme::TextPrimary(), TextSize::kSmall, false);
    lv_obj_set_pos(h_title, 22, 214);
    g_weather_updated = MakeText(parent, "", ui_theme::TextSecondary(), TextSize::kSmall, false);
    lv_obj_align(g_weather_updated, LV_ALIGN_TOP_RIGHT, -22, 214);

    constexpr int kHourW = 68;
    constexpr int kHourGap = 7;
    for (int i = 0; i < kWeatherHours; ++i) {
        lv_obj_t* hc = MakeCard(parent, kHourW, 72, ui_theme::kRadiusInset);
        lv_obj_set_pos(hc, kCardX + i * (kHourW + kHourGap), 236);
        g_weather_hour_label[i] =
            MakeText(hc, "--", ui_theme::TextSecondary(), TextSize::kSmall, true);
        lv_obj_align(g_weather_hour_label[i], LV_ALIGN_TOP_MID, 0, 5);
        g_weather_hour_icon[i] = CreateWeatherGlyphSlot(hc, 22);
        lv_obj_align(g_weather_hour_icon[i], LV_ALIGN_CENTER, 0, 1);
        g_weather_hour_temp[i] =
            MakeText(hc, "--", ui_theme::TextPrimary(), TextSize::kSmall, true);
        lv_obj_align(g_weather_hour_temp[i], LV_ALIGN_BOTTOM_MID, 0, -5);
    }

    /* 3. 未来四天标题 + 纯白票据列表卡（虚线行分隔 + 森林绿温差条，底部安全内缩） */
    lv_obj_t* d_title =
        MakeText(parent, "未来四天", ui_theme::TextPrimary(), TextSize::kSmall, false);
    lv_obj_set_pos(d_title, 22, 314);

    constexpr int kDayCardW = 424;
    lv_obj_t* dcard = MakeCard(parent, kDayCardW, 122, ui_theme::kRadiusHero);
    lv_obj_set_pos(dcard, (ui_theme::kScreenW - kDayCardW) / 2, 336);
    static const lv_point_precise_t kDayRowDivPts[2] = {{14, 0}, {kDayCardW - 14, 0}};
    for (int i = 0; i < kWeatherDays; ++i) {
        const int y = 7 + i * 28;
        g_weather_day_label[i] =
            MakeText(dcard, "--", ui_theme::TextPrimary(), TextSize::kSmall, false);
        lv_obj_set_pos(g_weather_day_label[i], 14, y);
        g_weather_day_icon[i] = CreateWeatherGlyphSlot(dcard, 20);
        lv_obj_set_pos(g_weather_day_icon[i], 64, y - 1);

        lv_obj_t* track =
            MakeRect(dcard, kWeatherBarW, 7, ui_theme::BgCardInset(), ui_theme::kRadiusPill);
        lv_obj_set_pos(track, 108, y + 6);
        g_weather_day_bar[i] =
            MakeRect(track, 60, 7, ui_theme::AccentForest(), ui_theme::kRadiusPill);
        lv_obj_align(g_weather_day_bar[i], LV_ALIGN_LEFT_MID, 0, 0);
        lv_obj_add_flag(g_weather_day_bar[i], LV_OBJ_FLAG_HIDDEN);

        g_weather_day_range[i] =
            MakeText(dcard, "--", ui_theme::TextSecondary(), TextSize::kSmall, false);
        lv_obj_align(g_weather_day_range[i], LV_ALIGN_TOP_RIGHT, -14, y);

        if (i < kWeatherDays - 1) {
            lv_obj_t* sep = lv_line_create(dcard);
            Reset(sep);
            lv_line_set_points(sep, kDayRowDivPts, 2);
            lv_obj_set_pos(sep, 0, y + 23);
            lv_obj_set_style_line_width(sep, 1, 0);
            lv_obj_set_style_line_color(sep, ui_theme::BorderDashed(), 0);
            lv_obj_set_style_line_opa(sep, LV_OPA_COVER, 0);
            lv_obj_set_style_line_dash_width(sep, ui_theme::kTicketDashW, 0);
            lv_obj_set_style_line_dash_gap(sep, ui_theme::kTicketDashGap, 0);
        }
    }

    /* 城市快速选择弹层（内置 8 个常用城市 + 返回本地 + 设为常驻） */
    g_weather_sheet = MakeRect(parent, 480, 480, ui_theme::ModalScrim(), 0, 110);
    lv_obj_set_pos(g_weather_sheet, 0, 0);
    EnableClick(g_weather_sheet, OnWeatherSheetClose, nullptr);

    lv_obj_t* panel = MakeCard(g_weather_sheet, 416, 332, ui_theme::kRadiusHero);
    lv_obj_center(panel);
    EnableClick(panel, nullptr);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_EVENT_BUBBLE);

    lv_obj_t* st = MakeText(panel, "选择城市", ui_theme::TextPrimary(), TextSize::kBody, false);
    lv_obj_set_pos(st, 20, 16);

    static const char* kHotCities[8] = {"北京", "上海", "广州", "深圳",
                                        "杭州", "成都", "武汉", "西安"};
    for (int i = 0; i < 8; ++i) {
        const int col = i % 4;
        const int row = i / 4;
        lv_obj_t* cb = MakeRect(panel, 88, 46, ui_theme::BgCardCool(), ui_theme::kRadiusControl);
        lv_obj_set_style_border_width(cb, ui_theme::kBorderW, 0);
        lv_obj_set_style_border_color(cb, ui_theme::BorderCard(), 0);
        lv_obj_set_style_border_opa(cb, LV_OPA_COVER, 0);
        lv_obj_set_pos(cb, 20 + col * 96, 54 + row * 56);
        EnableClick(cb, OnWeatherPickCity, const_cast<char*>(kHotCities[i]));
        lv_obj_t* cl = MakeText(cb, kHotCities[i], ui_theme::TextPrimary(), TextSize::kBody, true);
        lv_obj_center(cl);
    }

    lv_obj_t* ret_local = MakeGhostButton(panel, 182, 44, "返回本地", OnWeatherReturnLocal, nullptr,
                                          ui_theme::kRadiusInset);
    lv_obj_set_pos(ret_local, 20, 180);
    lv_obj_t* set_local = MakePrimaryButton(panel, 182, 44, "设为常驻", OnWeatherSetLocal, nullptr,
                                            ui_theme::kRadiusInset);
    lv_obj_set_pos(set_local, 214, 180);
    lv_obj_t* close = MakeGhostButton(panel, 376, 44, "关闭", OnWeatherSheetClose, nullptr,
                                      ui_theme::kRadiusInset);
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
    g_vol_modal = MakeRect(host, 480, 480, ui_theme::ModalScrim(), 0, 110);
    lv_obj_set_pos(g_vol_modal, 0, 0);
    EnableClick(g_vol_modal, OnVolumeClose, nullptr);

    lv_obj_t* card = MakeCard(g_vol_modal, 360, 266, ui_theme::kRadiusHero);
    lv_obj_center(card);
    EnableClick(card, nullptr);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_EVENT_BUBBLE);

    lv_obj_t* t = MakeText(card, "音量调节", ui_theme::TextPrimary(), TextSize::kBody, false);
    lv_obj_set_pos(t, 22, 16);

    g_vol_digits = MakeDigits(card, "60%", ui_theme::TextPrimary(), 48);
    lv_obj_align(g_vol_digits, LV_ALIGN_TOP_MID, 0, 44);

    lv_obj_t* track = MakeRect(card, 280, 8, ui_theme::BgCardInset(), ui_theme::kRadiusPill);
    lv_obj_align(track, LV_ALIGN_TOP_MID, 0, 114);
    g_vol_bar = MakeRect(track, 168, 8, ui_theme::AccentForest(), ui_theme::kRadiusPill);
    lv_obj_align(g_vol_bar, LV_ALIGN_LEFT_MID, 0, 0);

    lv_obj_t* dn = MakeStepButton(card, "-10", OnVolumeStep,
                                  reinterpret_cast<void*>(static_cast<intptr_t>(-10)), 86, 46);
    lv_obj_set_pos(dn, 26, 138);
    lv_obj_t* mute = MakeStepButton(card, "静音", OnVolumeMute, nullptr, 92, 46);
    lv_obj_set_pos(mute, 134, 138);
    lv_obj_t* up = MakeStepButton(card, "+10", OnVolumeStep,
                                  reinterpret_cast<void*>(static_cast<intptr_t>(10)), 86, 46);
    lv_obj_set_pos(up, 248, 138);

    lv_obj_t* done =
        MakePrimaryButton(card, 308, 44, "完成", OnVolumeClose, nullptr, ui_theme::kRadiusInset);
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
constexpr int kMusicWaveBars = 9;
constexpr int kMusicWaveBaseY = 78;

lv_obj_t* g_music_title = nullptr;
lv_obj_t* g_music_artist = nullptr;
lv_obj_t* g_music_duration = nullptr;
lv_obj_t* g_music_position = nullptr;
lv_obj_t* g_music_fill = nullptr;
lv_obj_t* g_music_knob = nullptr;
lv_obj_t* g_music_play_icon = nullptr;
lv_obj_t* g_music_list = nullptr;
lv_obj_t* g_music_waves[kMusicWaveBars] = {};
lv_timer_t* g_music_wave_timer = nullptr;
uint8_t g_music_wave_phase = 0;
std::string g_music_rows_key;
int g_music_seen_revision = -1;

void UpdateMusicWaves(bool playing) {
    static constexpr uint8_t kWavePattern[8][kMusicWaveBars] = {
        {5, 9, 13, 8, 6, 12, 7, 11, 9},  {8, 13, 7, 11, 10, 6, 12, 8, 5},
        {11, 6, 10, 14, 7, 9, 13, 6, 8}, {6, 11, 14, 7, 12, 8, 5, 13, 10},
        {9, 7, 11, 6, 14, 10, 8, 12, 6}, {13, 9, 6, 12, 8, 14, 10, 7, 11},
        {7, 12, 9, 13, 6, 11, 14, 9, 7}, {10, 8, 12, 9, 13, 7, 9, 11, 13},
    };
    const uint8_t* heights = kWavePattern[g_music_wave_phase & 7u];
    for (int i = 0; i < kMusicWaveBars; ++i) {
        lv_obj_t* bar = g_music_waves[i];
        if (bar == nullptr || !lv_obj_is_valid(bar)) {
            continue;
        }
        const int h = playing ? static_cast<int>(heights[i]) : 4;
        lv_obj_set_height(bar, h);
        lv_obj_set_y(bar, kMusicWaveBaseY - h);
        lv_obj_set_style_bg_opa(bar, playing ? LV_OPA_COVER : 88, 0);
    }
}

void UpdateMusicWaveTimerState() {
    if (g_music_wave_timer == nullptr) {
        return;
    }
    const UiManager& ui = UiManager::GetInstance();
    const bool active = ui.IsPageVisible() && ui.CurrentPageId() == "music" &&
                        Music().status() == music::Status::kPlaying;
    if (active) {
        lv_timer_resume(g_music_wave_timer);
    } else {
        lv_timer_pause(g_music_wave_timer);
        UpdateMusicWaves(false);
    }
}

void MusicWaveTimerCb(lv_timer_t*) {
    const UiManager& ui = UiManager::GetInstance();
    if (!ui.IsPageVisible() || ui.CurrentPageId() != "music" ||
        Music().status() != music::Status::kPlaying) {
        UpdateMusicWaveTimerState();
        return;
    }
    ++g_music_wave_phase;
    UpdateMusicWaves(true);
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
        key += ':';
        key += std::to_string(track.duration_s);
        key += '|';
    }
    if (key == g_music_rows_key && lv_obj_get_child_count(g_music_list) > 0) {
        return;
    }
    g_music_rows_key = key;

    lv_obj_clean(g_music_list);
    constexpr int kRowW = ui_theme::kScreenW - ui_theme::kPagePadX * 2;
    if (tracks.empty()) {
        lv_obj_t* empty_card = MakeCard(g_music_list, kRowW, 82, ui_theme::kRadiusCard);
        lv_obj_set_pos(empty_card, 0, 8);
        lv_obj_t* hint = MakeText(empty_card, "对小智说「播放 青花瓷」开始听歌",
                                  ui_theme::TextSecondary(), TextSize::kSmall, true);
        lv_obj_center(hint);
        return;
    }

    constexpr int kRowH = 62;
    constexpr int kRowGap = 8;
    for (size_t i = 0; i < tracks.size(); ++i) {
        const music::Track& track = tracks[i];
        const bool active = static_cast<int>(i) == current;
        lv_obj_t* row = MakeCard(g_music_list, kRowW, kRowH, ui_theme::kRadiusInset);
        lv_obj_set_pos(row, 0, static_cast<int>(i) * (kRowH + kRowGap));
        if (active) {
            lv_obj_set_style_bg_color(row, ui_theme::AccentSoft(), 0);
            lv_obj_set_style_border_color(row, ui_theme::AccentBorder(), 0);
        }
        EnableClick(row, OnMusicTrack, reinterpret_cast<void*>(static_cast<intptr_t>(i)));

        const lv_color_t dot_colors[4] = {ui_theme::Accent(), ui_theme::TileMintFg(),
                                          ui_theme::TileMistFg(), ui_theme::AccentApricot()};
        lv_obj_t* cover = MakeRect(row, 36, 36, dot_colors[i % 4], 10);
        lv_obj_align(cover, LV_ALIGN_LEFT_MID, 12, 0);
        lv_obj_t* ci =
            MakeIcon20(cover, active ? MATERIAL_SYMBOLS_PLAY_ARROW : MATERIAL_SYMBOLS_MUSIC_NOTE,
                       ui_theme::TextInverse());
        lv_obj_center(ci);

        lv_obj_t* title =
            MakeText(row, track.title.c_str(),
                     active ? ui_theme::Accent() : ui_theme::TextPrimary(), TextSize::kBody, false);
        lv_obj_set_width(title, 304);
        lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
        lv_obj_align(title, LV_ALIGN_TOP_LEFT, 58, 8);

        lv_obj_t* artist = MakeText(row, track.artist.empty() ? "未知歌手" : track.artist.c_str(),
                                    ui_theme::TextSecondary(), TextSize::kSmall, false);
        lv_obj_set_width(artist, 304);
        lv_label_set_long_mode(artist, LV_LABEL_LONG_DOT);
        lv_obj_align(artist, LV_ALIGN_BOTTOM_LEFT, 58, -8);

        const std::string len = track.duration_s > 0
                                    ? music::MusicApp::FormatTime(track.duration_s * 1000)
                                    : std::string("--:--");
        lv_obj_t* dur =
            MakeText(row, len.c_str(), ui_theme::TextSecondary(), TextSize::kSmall, false);
        lv_obj_align(dur, LV_ALIGN_RIGHT_MID, -14, 0);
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
        line = "对小智说「播放 青花瓷」开始听歌";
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
        lv_obj_set_style_text_color(
            g_music_artist,
            app.status() == music::Status::kError ? ui_theme::Danger() : ui_theme::TextSecondary(),
            0);
    }

    const int duration = app.duration_ms();
    const int position = app.position_ms();
    SetLabelIfChanged(g_music_duration,
                      duration > 0 ? music::MusicApp::FormatTime(duration).c_str() : "--:--");
    SetLabelIfChanged(g_music_position, music::MusicApp::FormatTime(position).c_str());

    constexpr int kTrackW = 412;
    int fill_w = 0;
    if (duration > 0 && position > 0) {
        fill_w = std::clamp(static_cast<int>(static_cast<long long>(kTrackW) * position / duration),
                            0, kTrackW);
    }
    if (g_music_fill != nullptr && lv_obj_is_valid(g_music_fill)) {
        lv_obj_set_width(g_music_fill, fill_w);
    }
    if (g_music_knob != nullptr && lv_obj_is_valid(g_music_knob)) {
        lv_obj_set_x(g_music_knob, 16 + fill_w - 6);
    }

    const bool playing = app.status() == music::Status::kPlaying;
    SetLabelIfChanged(g_music_play_icon,
                      playing ? MATERIAL_SYMBOLS_PAUSE : MATERIAL_SYMBOLS_PLAY_ARROW);

    UpdateMusicWaveTimerState();
    SyncVolumeLabels();
    BuildMusicRows();
}

void CreateMusicPage(lv_obj_t* parent) {
    AddBackground(parent);
    CreateStatusBar(parent);
    CreateHeader(parent, "在线音乐");

    constexpr int kCardX = ui_theme::kPagePadX;
    constexpr int kCardW = ui_theme::kScreenW - ui_theme::kPagePadX * 2;

    /* 1. 正在播放纯白票据主卡（y=92..228，含 9 条动态音符波纹 + 虚线缺口 + 进度条） */
    constexpr int kTicketY = 92;
    constexpr int kTicketH = 136;
    constexpr int kDivY = 88;

    lv_obj_t* ticket = MakeCard(parent, kCardW, kTicketH, ui_theme::kRadiusHero);
    lv_obj_set_pos(ticket, kCardX, kTicketY);

    lv_obj_t* cover = MakeRect(ticket, 58, 58, ui_theme::Accent(), ui_theme::kRadiusInset);
    lv_obj_set_pos(cover, 14, 15);
    lv_obj_t* ci = MakeIcon(cover, MATERIAL_SYMBOLS_MUSIC_NOTE, ui_theme::TextInverse());
    lv_obj_center(ci);

    g_music_title =
        MakeText(ticket, "还没有在播放", ui_theme::TextPrimary(), TextSize::kBody, false);
    lv_obj_set_width(g_music_title, 344);
    lv_label_set_long_mode(g_music_title, LV_LABEL_LONG_DOT);
    lv_obj_set_pos(g_music_title, 84, 12);

    g_music_artist = MakeText(ticket, "对小智说「播放 青花瓷」开始听歌", ui_theme::TextSecondary(),
                              TextSize::kSmall, false);
    lv_obj_set_width(g_music_artist, 344);
    lv_label_set_long_mode(g_music_artist, LV_LABEL_LONG_DOT);
    lv_obj_set_pos(g_music_artist, 84, 38);

    /* 播放态动态 9 根音符波纹条（位于歌手名正下方，暂停/空闲时静止低矮半透明） */
    for (int i = 0; i < kMusicWaveBars; ++i) {
        lv_obj_t* bar = MakeRect(ticket, 4, 4, ui_theme::Accent(), 2, 88);
        lv_obj_set_pos(bar, 84 + i * 7, kMusicWaveBaseY - 4);
        g_music_waves[i] = bar;
    }

    static const lv_point_precise_t kMusicDivPts[2] = {{14, 0}, {kCardW - 14, 0}};
    AddTicketDivider(ticket, parent, kCardX, kTicketY, kCardW, kDivY,
                     ui_theme::NotchAtY(kTicketY + kDivY), kMusicDivPts);

    /* 票据存根内嵌进度条 + 当前/总时长 */
    lv_obj_t* track = MakeRect(ticket, 412, 7, ui_theme::BgCardInset(), ui_theme::kRadiusPill);
    lv_obj_set_pos(track, 16, 100);
    g_music_fill = MakeRect(track, 0, 7, ui_theme::Accent(), ui_theme::kRadiusPill);
    lv_obj_align(g_music_fill, LV_ALIGN_LEFT_MID, 0, 0);

    g_music_knob = MakeRect(ticket, 13, 13, ui_theme::BgCard(), LV_RADIUS_CIRCLE);
    lv_obj_set_style_border_width(g_music_knob, 2, 0);
    lv_obj_set_style_border_color(g_music_knob, ui_theme::Accent(), 0);
    lv_obj_set_style_border_opa(g_music_knob, LV_OPA_COVER, 0);
    lv_obj_set_pos(g_music_knob, 16 - 6, 97);

    g_music_position =
        MakeText(ticket, "00:00", ui_theme::TextSecondary(), TextSize::kSmall, false);
    lv_obj_set_pos(g_music_position, 16, 112);
    g_music_duration =
        MakeText(ticket, "--:--", ui_theme::TextSecondary(), TextSize::kSmall, false);
    lv_obj_align(g_music_duration, LV_ALIGN_TOP_RIGHT, -16, 112);

    /* 2. 居中三键播放控制（上一首 / 播放暂停 / 下一首，已去掉音量按钮） */
    lv_obj_t* prev = MakeCard(parent, 44, 44, LV_RADIUS_CIRCLE);
    lv_obj_set_pos(prev, 152, 240);
    EnableClick(prev, OnMusicPrev, nullptr);
    lv_obj_t* pi = MakeIcon20(prev, MATERIAL_SYMBOLS_SKIP_PREVIOUS, ui_theme::TextPrimary());
    lv_obj_center(pi);

    lv_obj_t* play = MakeRect(parent, 50, 50, ui_theme::Accent(), LV_RADIUS_CIRCLE);
    lv_obj_set_pos(play, 215, 237);
    EnableClick(play, OnMusicToggle, nullptr);
    g_music_play_icon = MakeIcon(play, MATERIAL_SYMBOLS_PLAY_ARROW, ui_theme::TextInverse());
    lv_obj_center(g_music_play_icon);

    lv_obj_t* next = MakeCard(parent, 44, 44, LV_RADIUS_CIRCLE);
    lv_obj_set_pos(next, 284, 240);
    EnableClick(next, OnMusicNext, nullptr);
    lv_obj_t* ni = MakeIcon20(next, MATERIAL_SYMBOLS_SKIP_NEXT, ui_theme::TextPrimary());
    lv_obj_center(ni);

    /* 3. 曲目列表（每行 62px，歌名与歌手留白充裕不重叠） */
    g_music_list = lv_obj_create(parent);
    Reset(g_music_list);
    lv_obj_set_pos(g_music_list, kCardX, 298);
    lv_obj_set_size(g_music_list, kCardW, 164);
    lv_obj_add_flag(g_music_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(g_music_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(g_music_list, LV_SCROLLBAR_MODE_OFF);

    if (g_music_wave_timer == nullptr) {
        g_music_wave_timer = lv_timer_create(MusicWaveTimerCb, 140, nullptr);
        lv_timer_pause(g_music_wave_timer);
    }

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

    SetLabelIfChanged(g_hanzi_current, has_char ? ch.c_str() : "字");
    if (!has_char) {
        SetLabelIfChanged(g_hanzi_pinyin, "待选字");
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
        lv_obj_set_style_bg_color(g_hanzi_mode_btns[i],
                                  on ? ui_theme::AccentForestSoft() : ui_theme::BgCard(), 0);
        lv_obj_set_style_border_color(g_hanzi_mode_btns[i],
                                      on ? ui_theme::AccentForest() : ui_theme::BorderCard(), 0);
        if (g_hanzi_mode_labels[i] != nullptr && lv_obj_is_valid(g_hanzi_mode_labels[i])) {
            lv_obj_set_style_text_color(g_hanzi_mode_labels[i],
                                        on ? ui_theme::AccentForest() : ui_theme::TextSecondary(),
                                        0);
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
    if (lesson.mode() == hanzi::Mode::kDict) {
        lesson.SetMode(hanzi::Mode::kOrder);
    }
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

    constexpr int kCardX = ui_theme::kPagePadX;
    constexpr int kCardW = ui_theme::kScreenW - ui_theme::kPagePadX * 2;

    /* 1. 顶部当前字信息栏（纯白卡片 + 尤加利粉彩字块 + 实时印章，无切字按钮） */
    lv_obj_t* info_bar = MakeCard(parent, kCardW, 52, ui_theme::kRadiusCard);
    lv_obj_set_pos(info_bar, kCardX, 88);

    lv_obj_t* glyph_box =
        MakeRect(info_bar, 38, 38, ui_theme::TileEucalyptusBg(), ui_theme::kRadiusControl);
    lv_obj_align(glyph_box, LV_ALIGN_LEFT_MID, 10, 0);
    g_hanzi_current = MakeText(glyph_box, "字", ui_theme::TextPrimary(), TextSize::kTitle, true);
    lv_obj_center(g_hanzi_current);

    g_hanzi_pinyin = MakeText(info_bar, "待选字", ui_theme::AccentForest(), TextSize::kBody, false);
    lv_obj_set_width(g_hanzi_pinyin, 110);
    lv_label_set_long_mode(g_hanzi_pinyin, LV_LABEL_LONG_DOT);
    lv_obj_align(g_hanzi_pinyin, LV_ALIGN_LEFT_MID, 58, 0);

    g_hanzi_meta = MakeText(info_bar, "对小智说「教我写某个字」", ui_theme::TextSecondary(),
                            TextSize::kSmall, false);
    lv_obj_set_width(g_hanzi_meta, 206);
    lv_obj_set_style_text_align(g_hanzi_meta, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_long_mode(g_hanzi_meta, LV_LABEL_LONG_DOT);
    lv_obj_align(g_hanzi_meta, LV_ALIGN_RIGHT_MID, -66, 0);

    lv_obj_t* src_stamp =
        MakeRect(info_bar, 48, 24, ui_theme::AccentForestSoft(), ui_theme::kRadiusPill);
    lv_obj_set_style_border_width(src_stamp, ui_theme::kBorderW, 0);
    lv_obj_set_style_border_color(src_stamp, ui_theme::AccentForestBorder(), 0);
    lv_obj_set_style_border_opa(src_stamp, LV_OPA_COVER, 0);
    lv_obj_align(src_stamp, LV_ALIGN_RIGHT_MID, -10, 0);
    lv_obj_t* src_lbl =
        MakeText(src_stamp, "实时", ui_theme::AccentForest(), TextSize::kSmall, true);
    lv_obj_center(src_lbl);

    /* 2. 四模式切换条：笔顺 / 描红 / 写字 / 字典（4×105 + 3×8 = 444px） */
    for (int i = 0; i < 4; ++i) {
        lv_obj_t* mb = MakeCard(parent, 105, 32, ui_theme::kRadiusControl);
        lv_obj_set_pos(mb, kCardX + i * 113, 146);
        EnableClick(mb, OnHanziModeSelect, reinterpret_cast<void*>(static_cast<intptr_t>(i)));
        g_hanzi_mode_btns[i] = mb;
        g_hanzi_mode_labels[i] =
            MakeText(mb, kUiHanziModeNames[i], ui_theme::TextSecondary(), TextSize::kSmall, true);
        lv_obj_center(g_hanzi_mode_labels[i]);
    }

    /* 3. 212×212 宽大米字格画板 + 右侧快捷控制（左 52 + 216 + 20 + 136 + 右 56 = 480） */
    g_hanzi_board = MakeCard(parent, 216, 216, ui_theme::kRadiusCard);
    lv_obj_set_pos(g_hanzi_board, 52, 184);
    lv_obj_set_style_clip_corner(g_hanzi_board, true, 0);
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

    /* 右侧快捷控制（速度胶囊 / 上一笔 / 下一笔） */
    g_hanzi_side_panel = lv_obj_create(parent);
    Reset(g_hanzi_side_panel);
    lv_obj_set_pos(g_hanzi_side_panel, 288, 184);
    lv_obj_set_size(g_hanzi_side_panel, 140, 216);

    lv_obj_t* spd =
        MakeRect(g_hanzi_side_panel, 128, 46, ui_theme::AccentForest(), ui_theme::kRadiusPill);
    lv_obj_set_pos(spd, 6, 12);
    EnableClick(spd, OnHanziSpeed, nullptr);
    g_hanzi_speed_label = MakeText(spd, "1x", ui_theme::TextInverse(), TextSize::kBody, true);
    lv_obj_center(g_hanzi_speed_label);

    lv_obj_t* prev_s = MakeGhostButton(g_hanzi_side_panel, 128, 50, "上一笔", OnHanziPrevStroke,
                                       nullptr, ui_theme::kRadiusInset);
    lv_obj_set_pos(prev_s, 6, 78);
    lv_obj_t* next_s = MakeGhostButton(g_hanzi_side_panel, 128, 50, "下一笔", OnHanziNextStroke,
                                       nullptr, ui_theme::kRadiusInset);
    lv_obj_set_pos(next_s, 6, 146);

    /* 字典模式可滚动卡片（必须开启 CLICKABLE + SCROLLABLE 才能响应触摸上下滑动！） */
    g_hanzi_dict_card = MakeCard(parent, kCardW, 216, ui_theme::kRadiusCard);
    lv_obj_set_pos(g_hanzi_dict_card, kCardX, 184);
    lv_obj_add_flag(g_hanzi_dict_card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(g_hanzi_dict_card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(g_hanzi_dict_card, LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_clear_flag(g_hanzi_dict_card, LV_OBJ_FLAG_SCROLL_CHAIN_VER);
    lv_obj_clear_flag(g_hanzi_dict_card, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_set_scroll_dir(g_hanzi_dict_card, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(g_hanzi_dict_card, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_pad_all(g_hanzi_dict_card, 14, 0);
    g_hanzi_dict_label =
        MakeText(g_hanzi_dict_card, "", ui_theme::TextPrimary(), TextSize::kSmall, false);
    lv_obj_set_width(g_hanzi_dict_label, 408);
    lv_obj_set_height(g_hanzi_dict_label, LV_SIZE_CONTENT);
    lv_label_set_long_mode(g_hanzi_dict_label, LV_LABEL_LONG_WRAP);
    lv_obj_remove_flag(g_hanzi_dict_label, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(g_hanzi_dict_card, LV_OBJ_FLAG_HIDDEN);

    g_hanzi_hint = MakeText(parent, "对小智说「教我写某个字」实时获取笔顺与字典",
                            ui_theme::TextSecondary(), TextSize::kSmall, true);
    lv_obj_set_width(g_hanzi_hint, 432);
    lv_obj_set_style_text_align(g_hanzi_hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(g_hanzi_hint, LV_LABEL_LONG_DOT);
    lv_obj_align(g_hanzi_hint, LV_ALIGN_TOP_MID, 0, 404);

    /* 4. 底部双宽大按钮（无切字按钮，左右内缩 44px 避开 48px 物理圆角） */
    lv_obj_t* b1 = MakePrimaryButton(parent, 190, 40, "播放笔顺", OnHanziBtn1, nullptr,
                                     ui_theme::kRadiusInset);
    lv_obj_set_pos(b1, 44, 424);
    g_hanzi_btn1_label = lv_obj_get_child(b1, 0);

    lv_obj_t* b2 =
        MakeGhostButton(parent, 190, 40, "从头重播", OnHanziBtn2, nullptr, ui_theme::kRadiusInset);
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
lv_obj_t* g_theme_modal = nullptr;
int g_bright_level_index = 2;
AppUi::ReconfigureWifiCallback g_reconfigure_wifi_cb;

void TriggerThemeRebuild();

void CloseThemeModal() {
    if (g_theme_modal != nullptr && lv_obj_is_valid(g_theme_modal)) {
        lv_obj_add_flag(g_theme_modal, LV_OBJ_FLAG_HIDDEN);
    }
}

void OnThemeModalOpen(lv_event_t*) {
    if (g_theme_modal != nullptr && lv_obj_is_valid(g_theme_modal)) {
        lv_obj_remove_flag(g_theme_modal, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(g_theme_modal);
    }
}

void OnThemeModalClose(lv_event_t*) { CloseThemeModal(); }

void OnThemeSelect(lv_event_t* e) {
    const int idx = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    CloseThemeModal();
    if (ui_theme::SetTheme(idx, true)) {
        TriggerThemeRebuild();
    }
}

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

    constexpr int kCardX = ui_theme::kPagePadX;
    constexpr int kCardW = ui_theme::kScreenW - ui_theme::kPagePadX * 2;

    lv_obj_t* list = lv_obj_create(parent);
    Reset(list);
    lv_obj_set_pos(list, kCardX, 90);
    lv_obj_set_size(list, kCardW, 368);
    lv_obj_add_flag(list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_pad_bottom(list, 18, 0);

    int y = 0;
    constexpr int row_h = 62;
    constexpr int gap = 8;

    auto make_icon_box = [](lv_obj_t* row, const char* sym, lv_color_t bg, lv_color_t fg) {
        lv_obj_t* box = MakeRect(row, 38, 38, bg, ui_theme::kRadiusControl);
        lv_obj_align(box, LV_ALIGN_LEFT_MID, 12, 0);
        lv_obj_t* ic = MakeIcon20(box, sym, fg);
        lv_obj_center(ic);
    };

    /* 0. 界面主题（支持 6 套主题，NVS 持久化） */
    lv_obj_t* theme_row = MakeCard(list, kCardW, row_h, ui_theme::kRadiusCard);
    lv_obj_set_pos(theme_row, 0, y);
    y += row_h + gap;
    EnableClick(theme_row, OnThemeModalOpen, nullptr);
    lv_obj_t* theme_box =
        MakeRect(theme_row, 38, 38, ui_theme::AccentSoft(), ui_theme::kRadiusControl);
    lv_obj_align(theme_box, LV_ALIGN_LEFT_MID, 12, 0);
    lv_obj_t* theme_dot = MakeRect(theme_box, 18, 18, ui_theme::Accent(), LV_RADIUS_CIRCLE);
    lv_obj_set_style_border_width(theme_dot, 2, 0);
    lv_obj_set_style_border_color(theme_dot, ui_theme::TextInverse(), 0);
    lv_obj_set_style_border_opa(theme_dot, LV_OPA_COVER, 0);
    lv_obj_center(theme_dot);

    lv_obj_t* th_t =
        MakeText(theme_row, "界面主题", ui_theme::TextPrimary(), TextSize::kBody, false);
    lv_obj_align(th_t, LV_ALIGN_LEFT_MID, 60, 0);
    lv_obj_t* th_val =
        MakeText(theme_row, ui_theme::CurrentName(), ui_theme::Accent(), TextSize::kBody, false);
    lv_obj_align(th_val, LV_ALIGN_RIGHT_MID, -40, 0);
    lv_obj_t* th_a =
        MakeIcon20(theme_row, MATERIAL_SYMBOLS_KEYBOARD_ARROW_RIGHT, ui_theme::TextSecondary());
    lv_obj_align(th_a, LV_ALIGN_RIGHT_MID, -12, 0);

    /* 1. Wi-Fi */
    lv_obj_t* wifi_row = MakeCard(list, kCardW, row_h, ui_theme::kRadiusCard);
    lv_obj_set_pos(wifi_row, 0, y);
    y += row_h + gap;
    make_icon_box(wifi_row, MATERIAL_SYMBOLS_WIFI, ui_theme::TileSageBg(), ui_theme::TileSageFg());
    lv_obj_t* wt =
        MakeText(wifi_row, "Wi-Fi 网络", ui_theme::TextPrimary(), TextSize::kBody, false);
    lv_obj_align(wt, LV_ALIGN_TOP_LEFT, 60, 10);
    g_settings_wifi_sub =
        MakeText(wifi_row, "检查中…", ui_theme::TextSecondary(), TextSize::kSmall, false);
    lv_obj_set_width(g_settings_wifi_sub, 290);
    lv_label_set_long_mode(g_settings_wifi_sub, LV_LABEL_LONG_DOT);
    lv_obj_align(g_settings_wifi_sub, LV_ALIGN_BOTTOM_LEFT, 60, -10);
#ifdef ESP_PLATFORM
    Settings ui_settings("ui", false);
    const bool wifi_enabled = ui_settings.GetBool("wifi_enabled", true);
#else
    const bool wifi_enabled = true;
#endif
    lv_obj_t* wsw = MakeSwitch(wifi_row, wifi_enabled, OnWifiSwitchToggle);
    lv_obj_align(wsw, LV_ALIGN_RIGHT_MID, -14, 0);

    /* 2. 音量 */
    lv_obj_t* vol_row = MakeCard(list, kCardW, row_h, ui_theme::kRadiusCard);
    lv_obj_set_pos(vol_row, 0, y);
    y += row_h + gap;
    EnableClick(vol_row, OnOpenVolume, nullptr);
    make_icon_box(vol_row, MATERIAL_SYMBOLS_VOLUME_UP, ui_theme::TileMintBg(),
                  ui_theme::TileMintFg());
    lv_obj_t* vt = MakeText(vol_row, "音量调节", ui_theme::TextPrimary(), TextSize::kBody, false);
    lv_obj_align(vt, LV_ALIGN_LEFT_MID, 60, 0);
    g_settings_vol_val = MakeText(vol_row, "60%", ui_theme::AccentForest(), TextSize::kBody, false);
    lv_obj_align(g_settings_vol_val, LV_ALIGN_RIGHT_MID, -40, 0);
    lv_obj_t* va =
        MakeIcon20(vol_row, MATERIAL_SYMBOLS_KEYBOARD_ARROW_RIGHT, ui_theme::TextSecondary());
    lv_obj_align(va, LV_ALIGN_RIGHT_MID, -12, 0);

    /* 3. 亮度 */
    lv_obj_t* bright_row = MakeCard(list, kCardW, row_h, ui_theme::kRadiusCard);
    lv_obj_set_pos(bright_row, 0, y);
    y += row_h + gap;
    EnableClick(bright_row, OnBrightnessCycle, nullptr);
    make_icon_box(bright_row, MATERIAL_SYMBOLS_BRIGHTNESS_6, ui_theme::TileButterBg(),
                  ui_theme::TileButterFg());
    lv_obj_t* bt =
        MakeText(bright_row, "屏幕亮度", ui_theme::TextPrimary(), TextSize::kBody, false);
    lv_obj_align(bt, LV_ALIGN_LEFT_MID, 60, 0);
    char bbuf[16];
    std::snprintf(bbuf, sizeof(bbuf), "%d%%", kBrightLevels[g_bright_level_index]);
    g_bright_value = MakeText(bright_row, bbuf, ui_theme::AccentForest(), TextSize::kBody, false);
    lv_obj_align(g_bright_value, LV_ALIGN_RIGHT_MID, -40, 0);
    lv_obj_t* ba =
        MakeIcon20(bright_row, MATERIAL_SYMBOLS_KEYBOARD_ARROW_RIGHT, ui_theme::TextSecondary());
    lv_obj_align(ba, LV_ALIGN_RIGHT_MID, -12, 0);

    /* 4. 重新配网 */
    lv_obj_t* reconfig = MakeCard(list, kCardW, row_h, ui_theme::kRadiusCard);
    lv_obj_set_pos(reconfig, 0, y);
    y += row_h + gap;
    EnableClick(reconfig, OnWifiReconfigAsk, nullptr);
    make_icon_box(reconfig, MATERIAL_SYMBOLS_SETTINGS, ui_theme::TileApricotBg(),
                  ui_theme::TileApricotFg());
    lv_obj_t* rt =
        MakeText(reconfig, "重新配置 Wi-Fi", ui_theme::TextPrimary(), TextSize::kBody, false);
    lv_obj_align(rt, LV_ALIGN_LEFT_MID, 60, 0);
    lv_obj_t* ra =
        MakeIcon20(reconfig, MATERIAL_SYMBOLS_KEYBOARD_ARROW_RIGHT, ui_theme::TextSecondary());
    lv_obj_align(ra, LV_ALIGN_RIGHT_MID, -12, 0);

    /* 5. 全部功能 */
    lv_obj_t* all = MakeCard(list, kCardW, row_h, ui_theme::kRadiusCard);
    lv_obj_set_pos(all, 0, y);
    y += row_h + gap;
    EnableClick(all, OnNavTo, const_cast<char*>("launcher"));
    make_icon_box(all, MATERIAL_SYMBOLS_EXPLORE, ui_theme::TileMistBg(), ui_theme::TileMistFg());
    lv_obj_t* at = MakeText(all, "全部功能", ui_theme::TextPrimary(), TextSize::kBody, false);
    lv_obj_align(at, LV_ALIGN_LEFT_MID, 60, 0);
    lv_obj_t* aa =
        MakeIcon20(all, MATERIAL_SYMBOLS_KEYBOARD_ARROW_RIGHT, ui_theme::TextSecondary());
    lv_obj_align(aa, LV_ALIGN_RIGHT_MID, -12, 0);

    /* 6. 关于设备 */
    lv_obj_t* about = MakeCard(list, kCardW, row_h, ui_theme::kRadiusCard);
    lv_obj_set_pos(about, 0, y);
    make_icon_box(about, MATERIAL_SYMBOLS_INFO, ui_theme::TileEucalyptusBg(),
                  ui_theme::TileEucalyptusFg());
    lv_obj_t* abt = MakeText(about, "关于小智", ui_theme::TextPrimary(), TextSize::kBody, false);
    lv_obj_align(abt, LV_ALIGN_TOP_LEFT, 60, 10);
    g_settings_about_sub =
        MakeText(about, "v2.6.0", ui_theme::TextSecondary(), TextSize::kSmall, false);
    lv_obj_set_width(g_settings_about_sub, 360);
    lv_label_set_long_mode(g_settings_about_sub, LV_LABEL_LONG_DOT);
    lv_obj_align(g_settings_about_sub, LV_ALIGN_BOTTOM_LEFT, 60, -10);

    /* 重新配网二次确认弹层 */
    g_wifi_confirm_modal = MakeRect(parent, 480, 480, ui_theme::ModalScrim(), 0, 110);
    lv_obj_set_pos(g_wifi_confirm_modal, 0, 0);
    EnableClick(g_wifi_confirm_modal, OnWifiReconfigCancel, nullptr);

    lv_obj_t* card = MakeCard(g_wifi_confirm_modal, 376, 200, ui_theme::kRadiusHero);
    lv_obj_center(card);
    EnableClick(card, nullptr);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_EVENT_BUBBLE);

    lv_obj_t* ct = MakeText(card, "重新配置 Wi-Fi", ui_theme::TextPrimary(), TextSize::kBody, true);
    lv_obj_align(ct, LV_ALIGN_TOP_MID, 0, 20);
    lv_obj_t* cd = MakeText(card, "将断开当前网络并开启配网热点，是否继续？",
                            ui_theme::TextSecondary(), TextSize::kSmall, false);
    lv_obj_set_width(cd, 330);
    lv_label_set_long_mode(cd, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(cd, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(cd, LV_ALIGN_CENTER, 0, -6);

    lv_obj_t* cc = MakeGhostButton(card, 158, 44, "取消", OnWifiReconfigCancel, nullptr,
                                   ui_theme::kRadiusInset);
    lv_obj_set_pos(cc, 22, 136);
    lv_obj_t* ok = MakePrimaryButton(card, 158, 44, "确认配网", OnWifiReconfigConfirm, nullptr,
                                     ui_theme::kRadiusInset);
    lv_obj_set_pos(ok, 196, 136);

    lv_obj_add_flag(g_wifi_confirm_modal, LV_OBJ_FLAG_HIDDEN);

    /* 6 套主题选择弹层（2×3 网格，每张卡自带主题真实底色预览） */
    g_theme_modal = MakeRect(parent, 480, 480, ui_theme::ModalScrim(), 0, 130);
    lv_obj_set_pos(g_theme_modal, 0, 0);
    EnableClick(g_theme_modal, OnThemeModalClose, nullptr);

    lv_obj_t* tcard = MakeCard(g_theme_modal, 420, 396, ui_theme::kRadiusHero);
    lv_obj_center(tcard);
    EnableClick(tcard, nullptr);
    lv_obj_clear_flag(tcard, LV_OBJ_FLAG_EVENT_BUBBLE);

    lv_obj_t* th_title =
        MakeText(tcard, "选择界面主题", ui_theme::TextPrimary(), TextSize::kBody, false);
    lv_obj_set_pos(th_title, 20, 16);

    const int cur_theme = ui_theme::CurrentIndex();
    for (int i = 0; i < ui_theme::kThemeCount; ++i) {
        const ui_theme::Palette& pal = ui_theme::PaletteAt(i);
        const bool selected = (i == cur_theme);
        const int col = i % 2;
        const int row = i / 2;
        constexpr int opt_w = 186;
        constexpr int opt_h = 84;
        lv_obj_t* opt = MakeRect(tcard, opt_w, opt_h,
                                 lv_color_hex(selected ? pal.accent_soft : pal.bg_card), 14);
        lv_obj_set_style_border_width(opt, selected ? 2 : 1, 0);
        lv_obj_set_style_border_color(opt, lv_color_hex(selected ? pal.accent : pal.border_card),
                                      0);
        lv_obj_set_style_border_opa(opt, LV_OPA_COVER, 0);
        ui_theme::ApplyNoShadow(opt);
        lv_obj_set_pos(opt, 18 + col * (opt_w + 12), 52 + row * (opt_h + 10));
        EnableClick(opt, OnThemeSelect, reinterpret_cast<void*>(static_cast<intptr_t>(i)));

        /* 双色预览圆点（顶色渐变底 + 内圈强调色） */
        lv_obj_t* outer = MakeRect(opt, 30, 30, lv_color_hex(pal.bg_top), LV_RADIUS_CIRCLE);
        lv_obj_set_style_border_width(outer, 1, 0);
        lv_obj_set_style_border_color(outer, lv_color_hex(pal.border_card), 0);
        lv_obj_set_style_border_opa(outer, LV_OPA_COVER, 0);
        lv_obj_align(outer, LV_ALIGN_TOP_LEFT, 10, 12);
        lv_obj_t* inner = MakeRect(outer, 14, 14, lv_color_hex(pal.accent), LV_RADIUS_CIRCLE);
        lv_obj_set_style_border_width(inner, 2, 0);
        lv_obj_set_style_border_color(inner, ui_theme::TextInverse(), 0);
        lv_obj_set_style_border_opa(inner, LV_OPA_COVER, 0);
        lv_obj_center(inner);

        lv_obj_t* name =
            MakeText(opt, pal.name, lv_color_hex(pal.text_primary), TextSize::kSmall, false);
        lv_obj_align(name, LV_ALIGN_TOP_LEFT, 48, 16);

        lv_obj_t* desc = MakeText(opt, pal.short_desc, lv_color_hex(pal.text_secondary),
                                  TextSize::kSmall, false);
        lv_obj_set_width(desc, opt_w - 20);
        lv_label_set_long_mode(desc, LV_LABEL_LONG_DOT);
        lv_obj_align(desc, LV_ALIGN_BOTTOM_LEFT, 10, -10);

        if (selected) {
            lv_obj_t* tag = MakeRect(opt, 38, 18, lv_color_hex(pal.accent), ui_theme::kRadiusPill);
            lv_obj_align(tag, LV_ALIGN_TOP_RIGHT, -8, 8);
            lv_obj_t* tl = MakeText(tag, "当前", ui_theme::TextInverse(), TextSize::kSmall, true);
            lv_obj_center(tl);
        }
    }

    lv_obj_t* th_close =
        MakeGhostButton(tcard, 384, 40, "关闭", OnThemeModalClose, nullptr, ui_theme::kRadiusInset);
    lv_obj_set_pos(th_close, 18, 340);

    lv_obj_add_flag(g_theme_modal, LV_OBJ_FLAG_HIDDEN);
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
    g_ring_modal = MakeRect(host, 480, 480, ui_theme::ModalScrim(), 0, 130);
    lv_obj_set_pos(g_ring_modal, 0, 0);
    EnableClick(g_ring_modal, nullptr);

    lv_obj_t* card = MakeCard(g_ring_modal, 396, 250, ui_theme::kRadiusHero);
    lv_obj_center(card);
    lv_obj_set_style_border_width(card, 2, 0);
    lv_obj_set_style_border_color(card, ui_theme::AccentApricot(), 0);

    lv_obj_t* icon_bg = MakeRect(card, 56, 56, ui_theme::AccentApricotSoft(), LV_RADIUS_CIRCLE);
    lv_obj_align(icon_bg, LV_ALIGN_TOP_MID, 0, 18);
    lv_obj_t* ic = MakeIcon(icon_bg, MATERIAL_SYMBOLS_ALARM, ui_theme::AccentApricot());
    lv_obj_center(ic);

    g_ring_title = MakeText(card, "时间到了", ui_theme::TextPrimary(), TextSize::kTitle, true);
    lv_obj_align(g_ring_title, LV_ALIGN_TOP_MID, 0, 82);

    g_ring_detail = MakeText(card, "", ui_theme::TextSecondary(), TextSize::kBody, true);
    lv_obj_set_width(g_ring_detail, 356);
    lv_label_set_long_mode(g_ring_detail, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(g_ring_detail, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(g_ring_detail, LV_ALIGN_TOP_MID, 0, 130);

    lv_obj_t* stop_btn = MakePrimaryButton(card, 174, 48, "关闭提醒", OnRingDismiss, nullptr,
                                           ui_theme::kRadiusInset);
    lv_obj_set_pos(stop_btn, 18, 182);
    g_ring_primary_label = lv_obj_get_child(stop_btn, 0);

    lv_obj_t* snooze_btn =
        MakeGhostButton(card, 174, 48, "5分钟后", OnRingSnooze, nullptr, ui_theme::kRadiusInset);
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
std::atomic<bool> g_theme_external_refresh{false};
void TriggerThemeRebuild();

void AppTick(lv_timer_t*) {
    if (g_theme_external_refresh.exchange(false, std::memory_order_acq_rel)) {
        TriggerThemeRebuild();
    }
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
            if (auto* backlight = Board::GetInstance().GetBacklight(); backlight != nullptr) {
                backlight->RestoreBrightness();
            }
            Application::GetInstance().Alert("闹钟", message.c_str(), "neutral",
                                             Lang::Sounds::OGG_VIBRATION);
            // 云端 listen/detect 仅接受唤醒词级别的短文本，触发后由大模型调
            // self.alarm.manage(action=status) 获取响铃详情并语音提醒用户。
            Application::GetInstance().PromptVoice("闹钟响了", true);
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

/* ================= 实时主题切换与安全重建 ================= */
bool g_theme_rebuild_pending = false;

void ResetAllWidgetPointersForTheme() {
    StopHomeOrbAnim();
    if (g_hanzi_timer != nullptr) {
        lv_timer_pause(g_hanzi_timer);
    }
    delete g_hanzi_canvas;
    g_hanzi_canvas = nullptr;
    g_hanzi_touch_active = false;

    if (g_vol_modal != nullptr && lv_obj_is_valid(g_vol_modal)) {
        lv_obj_delete(g_vol_modal);
    }
    g_vol_modal = nullptr;
    g_vol_digits = nullptr;
    g_vol_bar = nullptr;

    if (g_ring_modal != nullptr && lv_obj_is_valid(g_ring_modal)) {
        lv_obj_delete(g_ring_modal);
    }
    g_ring_modal = nullptr;
    g_ring_title = nullptr;
    g_ring_detail = nullptr;
    g_ring_primary_label = nullptr;
    g_ring_secondary_label = nullptr;

    g_status_bar_count = 0;
    for (auto& s : g_status_bars) {
        s = StatusBarSlot{};
    }
    g_clock_count = 0;
    for (auto& c : g_clocks) {
        c = ClockEntry{};
    }

    g_home_orb = nullptr;
    g_home_ring = nullptr;
    g_home_online_stamp = nullptr;
    g_home_online_label = nullptr;
    g_home_ai_title = nullptr;
    g_home_ai_stamp = nullptr;
    g_home_ai_stamp_label = nullptr;
    g_home_weather_city = nullptr;
    g_home_weather_temp = nullptr;
    g_home_weather_desc = nullptr;
    g_home_weather_icon = nullptr;
    g_home_badge_timer = nullptr;
    g_home_badge_alarm = nullptr;
    g_home_badge_music = nullptr;

    g_ai_log = nullptr;
    g_ai_pill = nullptr;
    g_ai_pill_label = nullptr;
    g_ai_mic_btn = nullptr;
    g_ai_mic_icon = nullptr;

    g_timer_arc = nullptr;
    g_timer_digits = nullptr;
    g_timer_state_pill = nullptr;
    g_timer_state = nullptr;
    g_timer_task = nullptr;
    g_timer_duration = nullptr;
    g_timer_toggle = nullptr;
    g_timer_reset_label = nullptr;
    for (int i = 0; i < kPresetCount; ++i) {
        g_preset_cards[i] = nullptr;
        g_preset_labels[i] = nullptr;
    }
    g_timer_seen_rev = 0xFFFFFFFFu;

    g_alarm_list = nullptr;
    g_alarm_empty = nullptr;
    g_alarm_editor = nullptr;
    g_alarm_edit_hour_lbl = nullptr;
    g_alarm_edit_min_lbl = nullptr;
    g_alarm_edit_label_lbl = nullptr;
    g_alarm_edit_title = nullptr;
    for (int i = 0; i < 3; ++i) {
        g_alarm_repeat_btns[i] = nullptr;
        g_alarm_repeat_labels[i] = nullptr;
    }
    g_alarm_revision = 0xFFFFFFFFu;

    g_weather_temp = nullptr;
    g_weather_desc = nullptr;
    g_weather_place = nullptr;
    g_weather_icon = nullptr;
    g_weather_metrics = nullptr;
    g_weather_updated = nullptr;
    g_weather_mode_pill = nullptr;
    g_weather_mode = nullptr;
    for (int i = 0; i < kWeatherHours; ++i) {
        g_weather_hour_label[i] = nullptr;
        g_weather_hour_icon[i] = nullptr;
        g_weather_hour_temp[i] = nullptr;
    }
    for (int i = 0; i < kWeatherDays; ++i) {
        g_weather_day_label[i] = nullptr;
        g_weather_day_icon[i] = nullptr;
        g_weather_day_bar[i] = nullptr;
        g_weather_day_range[i] = nullptr;
    }
    g_weather_sheet = nullptr;
    g_weather_revision = 0xFFFFFFFFu;

    if (g_music_wave_timer != nullptr) {
        lv_timer_pause(g_music_wave_timer);
    }
    g_music_title = nullptr;
    g_music_artist = nullptr;
    g_music_duration = nullptr;
    g_music_position = nullptr;
    g_music_fill = nullptr;
    g_music_knob = nullptr;
    g_music_play_icon = nullptr;
    g_music_list = nullptr;
    for (int i = 0; i < kMusicWaveBars; ++i) {
        g_music_waves[i] = nullptr;
    }
    g_music_vol_btn_label = nullptr;
    g_music_rows_key.clear();
    g_music_seen_revision = -1;

    g_hanzi_current = nullptr;
    g_hanzi_pinyin = nullptr;
    g_hanzi_meta = nullptr;
    g_hanzi_hint = nullptr;
    g_hanzi_board = nullptr;
    g_hanzi_side_panel = nullptr;
    g_hanzi_dict_card = nullptr;
    g_hanzi_dict_label = nullptr;
    g_hanzi_speed_label = nullptr;
    for (int i = 0; i < 4; ++i) {
        g_hanzi_mode_btns[i] = nullptr;
        g_hanzi_mode_labels[i] = nullptr;
    }
    g_hanzi_btn1_label = nullptr;
    g_hanzi_btn2_label = nullptr;
    g_hanzi_seen_revision = -1;

    g_bright_value = nullptr;
    g_settings_wifi_sub = nullptr;
    g_settings_about_sub = nullptr;
    g_settings_vol_val = nullptr;
    g_wifi_confirm_modal = nullptr;
    g_theme_modal = nullptr;
}

void AsyncRebuildForTheme(void*) {
    g_theme_rebuild_pending = false;
    g_theme_external_refresh.store(false, std::memory_order_release);
    UiManager::GetInstance().RebuildAllPages(ResetAllWidgetPointersForTheme, ui_theme::BgBottom());
    RefreshStatusBars(QueryDeviceInfo());
}

void TriggerThemeRebuild() {
    if (g_theme_rebuild_pending) {
        return;
    }
    g_theme_rebuild_pending = true;
    lv_async_call(AsyncRebuildForTheme, nullptr);
}

void OnCycleTheme(lv_event_t*) {
    ui_theme::CycleTheme();
    TriggerThemeRebuild();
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

void RequestThemeRefresh() {
    g_theme_external_refresh.store(true, std::memory_order_release);
#ifdef ESP_PLATFORM
    if (Display* display = Board::GetInstance().GetDisplay(); display != nullptr) {
        DisplayLockGuard lock(display);
        TriggerThemeRebuild();
    }
#endif
}

void Initialize(lv_obj_t* root, const lv_font_t* font) {
    static bool s_initialized = false;
    if (s_initialized) {
        ESP_LOGW(kTag, "AppUi::Initialize() called twice, ignored");
        return;
    }
    s_initialized = true;

    ui_theme::Initialize();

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
    if (lv_obj_t* layer = ui.OverlayLayer(); layer != nullptr && lv_obj_is_valid(layer)) {
        lv_obj_set_style_bg_color(layer, ui_theme::BgBottom(), 0);
    }

    ui.SetGlobalHideCallback([]() {
        AlarmEditorHide();
        WeatherSheetHide();
        CloseVolumeModal();
        CloseWifiConfirmModal();
        CloseThemeModal();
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
        "music", "在线音乐", CreateMusicPage,
        []() {
            MusicRender();
            UpdateMusicWaveTimerState();
        },
        []() {
            if (g_music_wave_timer != nullptr) {
                lv_timer_pause(g_music_wave_timer);
            }
        }));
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
