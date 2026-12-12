/* 纸感票据风（Paper Ticket）多主题视觉系统（6 套主题 + NVS 持久化）。
 *
 * 面向微雪 ESP32-S3（480×480 圆角 AMOLED，CO5300 QSPI）与 LVGL 9 性能约束：
 *   - 结构体数组集中管理 6 套主题色板：
 *     0 鼠尾草浅绿 / 1 晨曦蜜桃杏 / 2 奶油暖阳黄 / 3 柔雾晴空蓝 / 4 极简高级灰 / 5 暗黑活力橙；
 *   - 零模糊阴影（shadow_width 统一为 0）、零毛玻璃滤镜；
 *   - 屏幕背景采用 8×8 Bayer 有序抖动 8×480 RGB565 静态平铺图，彻底消除 16 位色带；
 *   - 票据卡片采用纯色圆角 + 1px 细描边 + 细密虚线 + 随渐变 Y 坐标自动插值的半圆缺口遮罩。
 */
#ifndef UI_THEME_H
#define UI_THEME_H

#include <lvgl.h>

#include <cstdint>

namespace ui_theme {

enum class ThemeId : int {
    kSageGreen = 0,    /* 主题 0（默认）：鼠尾草浅绿 */
    kPeachApricot = 1, /* 主题 1：晨曦蜜桃杏 */
    kCreamYellow = 2,  /* 主题 2：奶油暖阳黄 */
    kMistBlue = 3,     /* 主题 3：柔雾晴空蓝 */
    kMinimalGray = 4,  /* 主题 4：极简高级灰 */
    kDarkOrange = 5,   /* 主题 5：暗黑活力橙 */
};

constexpr int kThemeCount = 6;

struct Palette {
    const char* name;
    const char* short_desc;
    bool is_dark;            /* 是否为暗黑模式（深灰卡片与深灰 6 宫格） */
    uint32_t bg_top;         /* 屏幕顶部渐变色 */
    uint32_t bg_bottom;      /* 屏幕底部底色 */
    uint32_t bg_card;        /* 卡片底色（亮色 #FFFFFF / 暗黑 #161618） */
    uint32_t text_statusbar; /* 顶部状态栏与页头标题文字色（深色顶栏配白字） */
    uint32_t text_primary;   /* 主文字色 */
    uint32_t text_secondary; /* 次文字色 */
    uint32_t text_muted;     /* 占位/禁用文字色 */
    uint32_t accent;         /* 主题强调色（主按钮/进度条/激活态） */
    uint32_t accent_deep;    /* 按压/深强调色 */
    uint32_t accent_soft;    /* 强调色浅底（印章/选中胶囊） */
    uint32_t accent_border;  /* 强调色浅描边 */
    uint32_t border_card;    /* 票据卡片 1px 细描边 */
    uint32_t border_strong;  /* 较深描边 */
    uint32_t border_dashed;  /* 虚线撕裂线颜色 */
    uint32_t bg_card_inset;  /* 卡片内嵌浅块/深块 */
    uint32_t bg_card_cool;   /* 天气/指标微色调内嵌块 */
};

/* ---------------- 主题生命周期与 NVS 持久化 ---------------- */
void Initialize();
int CurrentIndex();
ThemeId CurrentId();
const Palette& Current();
const Palette& PaletteAt(int index);
const char* CurrentName();
const char* NameAt(int index);

/* 切换主题并写入 NVS（返回是否发生变化） */
bool SetTheme(int index, bool persist = true);
/* 循环切换到下一套主题并持久化，返回新索引 */
int CycleTheme();

/* 8×480 RGB565 8×8 Bayer 有序抖动背景平铺图（仅占 7.5KB 静态内存，彻底消除 16 位色带） */
const lv_image_dsc_t* BackgroundImage();

/* ---------------- 屏幕氛围线性渐变（180deg，LVGL 原生） ---------------- */
constexpr uint8_t kBgGradStop = 184; /* 72% × 255 ≈ 184 */
inline bool IsDark() { return Current().is_dark; }
inline lv_color_t BgTop() { return lv_color_hex(Current().bg_top); }
inline lv_color_t BgBottom() { return lv_color_hex(Current().bg_bottom); }

/* ---------------- 纸感票据卡片与描边（亮色纯白 / 暗黑深灰） ---------------- */
inline lv_color_t BgCard() { return lv_color_hex(Current().bg_card); }
inline lv_color_t BgCardInset() { return lv_color_hex(Current().bg_card_inset); }
inline lv_color_t BgCardCool() { return lv_color_hex(Current().bg_card_cool); }
inline lv_color_t BorderCard() { return lv_color_hex(Current().border_card); }
inline lv_color_t BorderStrong() { return lv_color_hex(Current().border_strong); }
inline lv_color_t BorderDashed() { return lv_color_hex(Current().border_dashed); }

/* 底部 6 宫格卡片与图标底色（暗黑模式切为深灰 #1C1C1F + 1px 描边 #2C2C30，避免刺眼白块） */
inline lv_color_t BgTileCard() { return IsDark() ? lv_color_hex(0x1C1C1F) : BgCard(); }
inline lv_color_t BorderTileCard() { return IsDark() ? lv_color_hex(0x2C2C30) : BorderCard(); }
inline lv_color_t TileDarkIconBg() { return lv_color_hex(0x26262B); }
inline lv_color_t TileDarkIconFg() { return lv_color_hex(0xE5E5EA); }

/* ---------------- 票据左右半圆缺口匹配色（按 480px 渐变 Y 坐标自动插值） ---------------- */
lv_color_t NotchAtY(int screen_y);
inline lv_color_t NotchHome() { return NotchAtY(136); }
inline lv_color_t NotchWeather() { return NotchAtY(168); }
inline lv_color_t NotchMusic() { return NotchAtY(210); }
inline lv_color_t NotchTimer() { return NotchAtY(288); }
inline lv_color_t NotchBottom() { return BgBottom(); }

/* ---------------- 顶部浅明/暗黑控件与状态栏分隔 ---------------- */
inline lv_color_t HeaderChipBg() {
    return IsDark() ? lv_color_hex(0x1C1C1F) : lv_color_hex(0xFFFFFF);
}
constexpr lv_opa_t kHeaderChipOpa = 194;
inline lv_opa_t HeaderChipOpa() {
    return IsDark() ? static_cast<lv_opa_t>(LV_OPA_COVER) : kHeaderChipOpa;
}
inline lv_color_t HeaderChipBorder() {
    return IsDark() ? lv_color_hex(0x2C2C30) : lv_color_hex(Current().border_card);
}
inline lv_color_t StatusbarDivider() { return lv_color_hex(Current().text_statusbar); }
constexpr lv_opa_t kStatusbarDividerOpa = 26;

/* ---------------- 文字色体系 ---------------- */
inline lv_color_t TextStatusBar() { return lv_color_hex(Current().text_statusbar); }
inline lv_color_t TextStatusBarMuted() {
    return (Current().text_statusbar == 0xFFFFFFu) ? lv_color_hex(0xB8BDC6)
                                                   : lv_color_hex(Current().text_secondary);
}
inline lv_color_t TextPrimary() { return lv_color_hex(Current().text_primary); }
inline lv_color_t TextSecondary() { return lv_color_hex(Current().text_secondary); }
inline lv_color_t TextMuted() { return lv_color_hex(Current().text_muted); }
inline lv_color_t TextInverse() { return lv_color_hex(0xFFFFFF); }
inline lv_color_t ModalScrim() { return IsDark() ? lv_color_hex(0x000000) : TextPrimary(); }

/* ---------------- 主强调色与状态印章色（随当前主题动态切换） ---------------- */
inline lv_color_t Accent() { return lv_color_hex(Current().accent); }
inline lv_color_t AccentDeep() { return lv_color_hex(Current().accent_deep); }
inline lv_color_t AccentSoft() { return lv_color_hex(Current().accent_soft); }
inline lv_color_t AccentBorder() { return lv_color_hex(Current().accent_border); }

/* 兼容旧别名：均指向当前主题强调色 */
inline lv_color_t AccentForest() { return Accent(); }
inline lv_color_t AccentForestDeep() { return AccentDeep(); }
inline lv_color_t AccentForestSoft() { return AccentSoft(); }
inline lv_color_t AccentForestBorder() { return AccentBorder(); }

inline lv_color_t AccentApricot() { return lv_color_hex(0xC27D57); }
inline lv_color_t AccentApricotSoft() {
    return IsDark() ? lv_color_hex(0x2B1E17) : lv_color_hex(0xF8ECE3);
}
inline lv_color_t AccentApricotBorder() {
    return IsDark() ? lv_color_hex(0x5C3824) : lv_color_hex(0xE8CFC0);
}
inline lv_color_t Danger() { return lv_color_hex(0xD25949); }

/* ---------------- 6 宫格低饱和北欧粉彩底块（暗黑模式自动切深灰底块 + 浅色图标） ----------------
 */
inline lv_color_t TileSageBg() { return IsDark() ? TileDarkIconBg() : lv_color_hex(0xE3EFE8); }
inline lv_color_t TileSageFg() {
    return IsDark() ? lv_color_hex(0x7CCBA5) : lv_color_hex(0x539B79);
}

inline lv_color_t TileApricotBg() { return IsDark() ? TileDarkIconBg() : lv_color_hex(0xF8ECE3); }
inline lv_color_t TileApricotFg() {
    return IsDark() ? lv_color_hex(0xF29F74) : lv_color_hex(0xC27D57);
}

inline lv_color_t TileButterBg() { return IsDark() ? TileDarkIconBg() : lv_color_hex(0xF7F1DA); }
inline lv_color_t TileButterFg() {
    return IsDark() ? lv_color_hex(0xF0C96B) : lv_color_hex(0xB39040);
}

inline lv_color_t TileMistBg() { return IsDark() ? TileDarkIconBg() : lv_color_hex(0xE5EEF4); }
inline lv_color_t TileMistFg() {
    return IsDark() ? lv_color_hex(0x7EB5E8) : lv_color_hex(0x5B869E);
}

inline lv_color_t TileMintBg() { return IsDark() ? TileDarkIconBg() : lv_color_hex(0xE0F3F0); }
inline lv_color_t TileMintFg() {
    return IsDark() ? lv_color_hex(0x68CFC0) : lv_color_hex(0x429489);
}

inline lv_color_t TileEucalyptusBg() {
    return IsDark() ? TileDarkIconBg() : lv_color_hex(0xEBF0E6);
}
inline lv_color_t TileEucalyptusFg() {
    return IsDark() ? lv_color_hex(0x9EC2A2) : lv_color_hex(0x648567);
}

/* ---------------- 圆角规范（px） ---------------- */
constexpr int kRadiusHero = 20;     /* 票据主卡圆角 */
constexpr int kRadiusCard = 20;     /* 通用卡片圆角 */
constexpr int kRadiusInset = 14;    /* 内嵌胶囊/按钮圆角 */
constexpr int kRadiusTileIcon = 13; /* 宫格图标方块圆角 */
constexpr int kRadiusControl = 12;  /* 小控件圆角 */
constexpr int kRadiusPill = LV_RADIUS_CIRCLE;

/* ---------------- 画布、安全区与间距规范（480×480 圆角 AMOLED） ---------------- */
constexpr int kScreenW = 480;
constexpr int kScreenH = 480;
constexpr int kCornerSafeX = 48; /* 2.16" 物理圆角顶部状态栏左右安全内缩 */
constexpr int kStatusBarH = 38;  /* 顶部状态栏高度 */
constexpr int kPagePadX = 18;    /* 主内容区左右边距（内容宽 444px） */
constexpr int kSectionGap = 10;  /* 区块垂直间距 */
constexpr int kGridGapX = 12;    /* 宫格水平间距 */
constexpr int kGridGapY = 10;    /* 宫格垂直间距 */
constexpr int kBorderW = 1;      /* 纸感细描边宽度 */
constexpr int kShadowW = 0;      /* 防卡顿铁律：全局零模糊阴影 */

/* ---------------- 票据分隔线与半圆缺口尺寸 ---------------- */
constexpr int kTicketNotchD = 16; /* 缺口圆直径 16px（露出 8px 半圆） */
constexpr int kTicketDashW = 2;   /* 细密虚线短横宽度 */
constexpr int kTicketDashGap = 2; /* 细密虚线间隔 */

/* ---------------- 轻量样式辅助（零模糊阴影 / 原生渐变） ---------------- */
inline void ApplyNoShadow(lv_obj_t* obj) {
    lv_obj_set_style_shadow_width(obj, kShadowW, 0);
    lv_obj_set_style_shadow_opa(obj, LV_OPA_TRANSP, 0);
}

inline void ApplyScreenGradient(lv_obj_t* obj) {
    lv_obj_set_style_bg_color(obj, BgBottom(), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_image_src(obj, BackgroundImage(), 0);
    lv_obj_set_style_bg_image_tiled(obj, true, 0);
    lv_obj_set_style_bg_image_opa(obj, LV_OPA_COVER, 0);
}

inline void ApplyTicketSurface(lv_obj_t* obj, int radius = kRadiusCard) {
    lv_obj_set_style_bg_color(obj, BgCard(), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(obj, radius, 0);
    lv_obj_set_style_border_width(obj, kBorderW, 0);
    lv_obj_set_style_border_color(obj, BorderCard(), 0);
    lv_obj_set_style_border_opa(obj, LV_OPA_COVER, 0);
    ApplyNoShadow(obj);
}

inline void ApplyPaperStamp(lv_obj_t* obj, lv_color_t bg, lv_color_t border) {
    lv_obj_set_style_bg_color(obj, bg, 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(obj, kRadiusPill, 0);
    lv_obj_set_style_border_width(obj, kBorderW, 0);
    lv_obj_set_style_border_color(obj, border, 0);
    lv_obj_set_style_border_opa(obj, LV_OPA_COVER, 0);
    ApplyNoShadow(obj);
}

inline void ApplyPaperStamp(lv_obj_t* obj, bool accent_style = true) {
    ApplyPaperStamp(obj, accent_style ? AccentSoft() : BgCardInset(),
                    accent_style ? AccentBorder() : BorderCard());
}

}  // namespace ui_theme

#endif  // UI_THEME_H
