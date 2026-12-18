/* 1.8" 368×448 native layout adapter.
 *
 * 第八天 UI 的所有布局坐标都按 2.16" 480×480 设计空间编写。本头文件把
 * app_ui.cc 中 LVGL 几何/内边距调用映射到 368×448 原生屏幕：
 *   - 位置/宽度：x * 368/480，高度/纵向：y * 448/480；
 *   - 正方形控件（圆环/圆点/图标底座）等比按宽度缩放，保持正圆；
 *   - 满屏 480×480 画布/遮罩仍铺满 368×448；
 *   - 字体保持 LVGL 原生 30px / 16px / 图标 30px 渲染（不再整体缩小，清晰且更大）。
 */
#ifndef UI_LAYOUT_H
#define UI_LAYOUT_H

#include <lvgl.h>

#if defined(EIGHTHDAY_UI_368X448) && EIGHTHDAY_UI_368X448

namespace ui_layout {
constexpr int kDesignW = 480;
constexpr int kDesignH = 480;
constexpr int kTargetW = 368;
constexpr int kTargetH = 448;

inline int Sx(int v) {
    if (v <= 0 || v >= 6000) return v;
    return (v * kTargetW + kDesignW / 2) / kDesignW;
}
inline int Sy(int v) {
    if (v <= 0 || v >= 6000) return v;
    return (v * kTargetH + kDesignH / 2) / kDesignH;
}
inline int SxSigned(int v) {
    if (v == 0 || v <= -6000 || v >= 6000) return v;
    return (v > 0) ? (v * kTargetW + kDesignW / 2) / kDesignW
                   : -((-v * kTargetW + kDesignW / 2) / kDesignW);
}
inline int SySigned(int v) {
    if (v == 0 || v <= -6000 || v >= 6000) return v;
    return (v > 0) ? (v * kTargetH + kDesignH / 2) / kDesignH
                   : -((-v * kTargetH + kDesignH / 2) / kDesignH);
}
}  // namespace ui_layout

/* 原生像素（绕过缩放），用于单独精修的控件 */
inline void UiRawSetSize(lv_obj_t* o, int w, int h) { lv_obj_set_size(o, w, h); }
inline void UiRawSetPos(lv_obj_t* o, int x, int y) { lv_obj_set_pos(o, x, y); }
inline void UiRawSetWidth(lv_obj_t* o, int w) { lv_obj_set_width(o, w); }
inline void UiRawAlign(lv_obj_t* o, lv_align_t a, int x, int y) { lv_obj_align(o, a, x, y); }

/* 缩放后的几何包装 */
inline void UiSetPos(lv_obj_t* o, int x, int y) {
    lv_obj_set_pos(o, ui_layout::SxSigned(x), ui_layout::SySigned(y));
}
inline void UiSetSize(lv_obj_t* o, int w, int h) {
    if (w == h && w > 0 && w < 6000 && w < 480) {
        int s = ui_layout::Sx(w);
        lv_obj_set_size(o, s, s);
    } else {
        lv_obj_set_size(o, ui_layout::Sx(w), ui_layout::Sy(h));
    }
}
inline void UiSetWidth(lv_obj_t* o, int w) { lv_obj_set_width(o, ui_layout::Sx(w)); }
inline void UiSetHeight(lv_obj_t* o, int h) { lv_obj_set_height(o, ui_layout::Sy(h)); }
inline void UiSetX(lv_obj_t* o, int x) { lv_obj_set_x(o, ui_layout::SxSigned(x)); }
inline void UiSetY(lv_obj_t* o, int y) { lv_obj_set_y(o, ui_layout::SySigned(y)); }
inline void UiAlign(lv_obj_t* o, lv_align_t a, int x, int y) {
    lv_obj_align(o, a, ui_layout::SxSigned(x), ui_layout::SySigned(y));
}
inline void UiPadAll(lv_obj_t* o, int v, lv_style_selector_t sel) {
    lv_obj_set_style_pad_all(o, ui_layout::Sx(v), sel);
}
inline void UiPadHor(lv_obj_t* o, int v, lv_style_selector_t sel) {
    lv_obj_set_style_pad_hor(o, ui_layout::Sx(v), sel);
}
inline void UiPadVer(lv_obj_t* o, int v, lv_style_selector_t sel) {
    lv_obj_set_style_pad_ver(o, ui_layout::Sx(v), sel);
}
inline void UiPadTop(lv_obj_t* o, int v, lv_style_selector_t sel) {
    lv_obj_set_style_pad_top(o, ui_layout::Sx(v), sel);
}
inline void UiPadBottom(lv_obj_t* o, int v, lv_style_selector_t sel) {
    lv_obj_set_style_pad_bottom(o, ui_layout::Sx(v), sel);
}
inline void UiPadLeft(lv_obj_t* o, int v, lv_style_selector_t sel) {
    lv_obj_set_style_pad_left(o, ui_layout::Sx(v), sel);
}
inline void UiPadRight(lv_obj_t* o, int v, lv_style_selector_t sel) {
    lv_obj_set_style_pad_right(o, ui_layout::Sx(v), sel);
}
inline void UiPadRow(lv_obj_t* o, int v, lv_style_selector_t sel) {
    lv_obj_set_style_pad_row(o, ui_layout::Sx(v), sel);
}
inline void UiPadColumn(lv_obj_t* o, int v, lv_style_selector_t sel) {
    lv_obj_set_style_pad_column(o, ui_layout::Sx(v), sel);
}
inline void UiPadGap(lv_obj_t* o, int v, lv_style_selector_t sel) {
    lv_obj_set_style_pad_gap(o, ui_layout::Sx(v), sel);
}
inline void UiSetMaxWidth(lv_obj_t* o, int v, lv_style_selector_t sel) {
    lv_obj_set_style_max_width(o, ui_layout::Sx(v), sel);
}
inline void UiSetArcWidth(lv_obj_t* o, int v, lv_style_selector_t sel) {
    lv_obj_set_style_arc_width(o, ui_layout::Sx(v), sel);
}
inline void UiScrollToX(lv_obj_t* o, int x, lv_anim_enable_t anim) {
    lv_obj_scroll_to_x(o, ui_layout::SxSigned(x), anim);
}
inline void UiScrollToY(lv_obj_t* o, int y, lv_anim_enable_t anim) {
    lv_obj_scroll_to_y(o, ui_layout::SySigned(y), anim);
}
inline void UiImageSetScale(lv_obj_t* o, uint32_t scale) {
    lv_image_set_scale(o, static_cast<uint32_t>((scale * ui_layout::kTargetW) / ui_layout::kDesignW));
}

#define lv_obj_set_pos UiSetPos
#define lv_obj_set_size UiSetSize
#define lv_obj_set_width UiSetWidth
#define lv_obj_set_height UiSetHeight
#define lv_obj_set_x UiSetX
#define lv_obj_set_y UiSetY
#define lv_obj_align UiAlign
#define lv_obj_set_style_pad_all UiPadAll
#define lv_obj_set_style_pad_hor UiPadHor
#define lv_obj_set_style_pad_ver UiPadVer
#define lv_obj_set_style_pad_top UiPadTop
#define lv_obj_set_style_pad_bottom UiPadBottom
#define lv_obj_set_style_pad_left UiPadLeft
#define lv_obj_set_style_pad_right UiPadRight
#define lv_obj_set_style_pad_row UiPadRow
#define lv_obj_set_style_pad_column UiPadColumn
#define lv_obj_set_style_pad_gap UiPadGap
#define lv_obj_set_style_max_width UiSetMaxWidth
#define lv_obj_set_style_arc_width UiSetArcWidth
#define lv_obj_scroll_to_x UiScrollToX
#define lv_obj_scroll_to_y UiScrollToY
#define lv_image_set_scale UiImageSetScale

#else  /* 原始 480×480 屏幕（2.16 等）：不做任何布局变换 */

namespace ui_layout {
inline int Sx(int v) { return v; }
inline int Sy(int v) { return v; }
}  // namespace ui_layout

inline void UiRawSetSize(lv_obj_t* o, int w, int h) { lv_obj_set_size(o, w, h); }
inline void UiRawSetPos(lv_obj_t* o, int x, int y) { lv_obj_set_pos(o, x, y); }
inline void UiRawSetWidth(lv_obj_t* o, int w) { lv_obj_set_width(o, w); }
inline void UiRawAlign(lv_obj_t* o, lv_align_t a, int x, int y) { lv_obj_align(o, a, x, y); }

#endif  /* EIGHTHDAY_UI_368X448 */

#endif  // UI_LAYOUT_H
