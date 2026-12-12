/* 鼠尾草纸感票据风（Nordic Sage Paper）统一视觉主题令牌。
 *
 * 严格映射自定稿 HTML 原型（D:\project\amoled-simulator\css\styles.css :root），
 * 面向 480×480 圆角 AMOLED（CO5300 QSPI）与 LVGL 9 性能约束：
 *   - 零模糊阴影（shadow_width 统一为 0）、零毛玻璃滤镜；
 *   - 屏幕背景采用 LVGL 原生垂直线性渐变；
 *   - 票据卡片采用纯白圆角 + 1px 细描边 + 虚线分隔 + 两侧半圆缺口遮罩。
 */
#ifndef UI_THEME_H
#define UI_THEME_H

#include <lvgl.h>

namespace ui_theme {

/* ---------------- 屏幕氛围线性渐变（180deg） ---------------- */
inline lv_color_t BgTop() { return lv_color_hex(0xB2D0C0); }     /* --bg-top: 柔和鼠尾草浅绿 */
inline lv_color_t BgMidSage() { return lv_color_hex(0xCCE1D5); } /* --bg-mid-sage (26%) */
inline lv_color_t BgMidSoft() { return lv_color_hex(0xE4EFE8); } /* --bg-mid-soft (52%) */
inline lv_color_t BgBottom() {
    return lv_color_hex(0xF4F8F5);
} /* --bg-bottom: 薄荷奶白 (72%~100%) */
constexpr uint8_t kBgGradStop = 184; /* 72% × 255 ≈ 184 */

/* ---------------- 纯白纸感票据卡片与描边 ---------------- */
inline lv_color_t BgCard() { return lv_color_hex(0xFFFFFF); }       /* --bg-card */
inline lv_color_t BgCardInset() { return lv_color_hex(0xEFF5F1); }  /* --bg-card-inset */
inline lv_color_t BgCardCool() { return lv_color_hex(0xEBF2F6); }   /* --bg-card-cool */
inline lv_color_t BorderCard() { return lv_color_hex(0xDCE5DF); }   /* --border-card */
inline lv_color_t BorderStrong() { return lv_color_hex(0xCBD8D0); } /* --border-strong */
inline lv_color_t BorderDashed() { return lv_color_hex(0xD5E0D9); } /* --border-dashed */

/* ---------------- 票据左右半圆缺口匹配色（按 480px 渐变 Y 坐标匹配） ---------------- */
inline lv_color_t NotchHome() { return lv_color_hex(0xCDE2D6); }    /* --notch-home */
inline lv_color_t NotchWeather() { return lv_color_hex(0xD8E8DF); } /* --notch-weather */
inline lv_color_t NotchMusic() { return lv_color_hex(0xDEEBE3); }   /* --notch-music */
inline lv_color_t NotchTimer() { return lv_color_hex(0xECF3EE); }   /* --notch-timer */
inline lv_color_t NotchBottom() { return lv_color_hex(0xF4F8F5); }  /* --notch-bottom */

/* ---------------- 顶部浅明控件与状态栏分隔 ---------------- */
inline lv_color_t HeaderChipBg() { return lv_color_hex(0xFFFFFF); } /* rgba(255,255,255,0.72) */
constexpr lv_opa_t kHeaderChipOpa = 184;
inline lv_color_t HeaderChipBorder() { return lv_color_hex(0xD4E1D9); } /* --header-chip-border */
inline lv_color_t StatusbarDivider() { return lv_color_hex(0x2B3630); } /* rgba(43,54,48,0.10) */
constexpr lv_opa_t kStatusbarDividerOpa = 26;

/* ---------------- 文字色体系 ---------------- */
inline lv_color_t TextPrimary() { return lv_color_hex(0x2B3630); }   /* --text-primary: 深林炭灰 */
inline lv_color_t TextSecondary() { return lv_color_hex(0x6E7D75); } /* --text-secondary */
inline lv_color_t TextMuted() { return lv_color_hex(0x9BA9A1); }     /* 占位/禁用态 */
inline lv_color_t TextInverse() { return lv_color_hex(0xFFFFFF); }   /* --text-inverse */

/* ---------------- 主强调色与状态印章色（森林绿 + 暖杏） ---------------- */
inline lv_color_t AccentForest() { return lv_color_hex(0x539B79); }     /* --accent-forest */
inline lv_color_t AccentForestDeep() { return lv_color_hex(0x438466); } /* --accent-forest-deep */
inline lv_color_t AccentForestSoft() { return lv_color_hex(0xE5F3EC); } /* --accent-forest-soft */
inline lv_color_t AccentForestBorder() {
    return lv_color_hex(0xC2DFD0);
} /* --accent-forest-border */
inline lv_color_t AccentApricot() { return lv_color_hex(0xC27D57); }     /* --accent-apricot */
inline lv_color_t AccentApricotSoft() { return lv_color_hex(0xF8ECE3); } /* --accent-apricot-soft */
inline lv_color_t AccentApricotBorder() { return lv_color_hex(0xE8CFC0); }
inline lv_color_t Danger() { return lv_color_hex(0xD25949); } /* 警示/录音中 */

/* ---------------- 6 宫格低饱和北欧粉彩底块 + 极简图标色 ---------------- */
inline lv_color_t TileSageBg() { return lv_color_hex(0xE3EFE8); }
inline lv_color_t TileSageFg() { return lv_color_hex(0x539B79); }

inline lv_color_t TileApricotBg() { return lv_color_hex(0xF8ECE3); }
inline lv_color_t TileApricotFg() { return lv_color_hex(0xC27D57); }

inline lv_color_t TileButterBg() { return lv_color_hex(0xF7F1DA); }
inline lv_color_t TileButterFg() { return lv_color_hex(0xB39040); }

inline lv_color_t TileMistBg() { return lv_color_hex(0xE5EEF4); }
inline lv_color_t TileMistFg() { return lv_color_hex(0x5B869E); }

inline lv_color_t TileMintBg() { return lv_color_hex(0xE0F3F0); }
inline lv_color_t TileMintFg() { return lv_color_hex(0x429489); }

inline lv_color_t TileEucalyptusBg() { return lv_color_hex(0xEBF0E6); }
inline lv_color_t TileEucalyptusFg() { return lv_color_hex(0x648567); }

/* ---------------- 圆角规范（px） ---------------- */
constexpr int kRadiusHero = 22;     /* --radius-hero */
constexpr int kRadiusCard = 20;     /* --radius-card */
constexpr int kRadiusInset = 14;    /* --radius-inset */
constexpr int kRadiusTileIcon = 13; /* .tile-icon-box */
constexpr int kRadiusControl = 12;  /* --radius-control */
constexpr int kRadiusPill = LV_RADIUS_CIRCLE;

/* ---------------- 画布、安全区与间距规范（480×480 圆角 AMOLED） ---------------- */
constexpr int kScreenW = 480;
constexpr int kScreenH = 480;
constexpr int kCornerSafeX = 48;   /* 2.16" 物理圆角顶部状态栏左右安全内缩 */
constexpr int kStatusBarH = 38;    /* 顶部状态栏高度 */
constexpr int kPagePadX = 18;      /* 主内容区左右边距（内容宽 444px） */
constexpr int kBottomRowPadX = 26; /* 底部磁贴行左右内缩，避开 48px 物理圆角 */
constexpr int kSectionGap = 10;    /* 区块垂直间距 */
constexpr int kGridGapX = 12;      /* 宫格水平间距 */
constexpr int kGridGapY = 10;      /* 宫格垂直间距 */
constexpr int kBorderW = 1;        /* 纸感细描边宽度 */
constexpr int kShadowW = 0;        /* 防卡顿铁律：全局零模糊阴影 */

/* ---------------- 票据分隔线与半圆缺口尺寸 ---------------- */
constexpr int kTicketNotchD = 16; /* 缺口圆直径 16px（露出 8px 半圆） */
constexpr int kTicketDashW = 2;   /* 细密虚线短横宽度（对齐浏览器 1px dashed 质感） */
constexpr int kTicketDashGap = 2; /* 细密虚线间隔 */

/* ---------------- 轻量样式辅助（零模糊阴影 / 原生渐变） ---------------- */
inline void ApplyNoShadow(lv_obj_t* obj) {
    lv_obj_set_style_shadow_width(obj, kShadowW, 0);
    lv_obj_set_style_shadow_opa(obj, LV_OPA_TRANSP, 0);
}

inline void ApplyScreenGradient(lv_obj_t* obj) {
    lv_obj_set_style_bg_color(obj, BgTop(), 0);
    lv_obj_set_style_bg_grad_color(obj, BgBottom(), 0);
    lv_obj_set_style_bg_grad_dir(obj, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_main_stop(obj, 0, 0);
    lv_obj_set_style_bg_grad_stop(obj, kBgGradStop, 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    ApplyNoShadow(obj);
}

inline void ApplyTicketSurface(lv_obj_t* obj, int radius = kRadiusHero) {
    lv_obj_set_style_radius(obj, radius, 0);
    lv_obj_set_style_bg_color(obj, BgCard(), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(obj, kBorderW, 0);
    lv_obj_set_style_border_color(obj, BorderCard(), 0);
    lv_obj_set_style_border_opa(obj, LV_OPA_COVER, 0);
    ApplyNoShadow(obj);
}

inline void ApplyPaperStamp(lv_obj_t* obj, lv_color_t bg, lv_color_t border) {
    lv_obj_set_style_radius(obj, kRadiusPill, 0);
    lv_obj_set_style_bg_color(obj, bg, 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(obj, kBorderW, 0);
    lv_obj_set_style_border_color(obj, border, 0);
    lv_obj_set_style_border_opa(obj, LV_OPA_COVER, 0);
    ApplyNoShadow(obj);
}

}  // namespace ui_theme

#endif  // UI_THEME_H
