#ifndef APP_UI_H
#define APP_UI_H

#include <functional>

#include <lvgl.h>

namespace AppUi {

// 初始化功能页面框架与首页。需在 LVGL 已初始化、并已持有 LVGL 锁时调用。
// font 为正文/标题字体（中文）；传 nullptr 使用 LVGL 默认字体。
void Initialize(lv_obj_t* root, const lv_font_t* font);

// 可选：设置大号字体（时钟/大数字）与小号字体（副标题/状态栏）。
// 未设置时：large 回退正文 font，small 回退 lv_font_montserrat_14。
void SetDisplayFonts(const lv_font_t* large, const lv_font_t* small);

// 可选：真实字号解析器。UI 的小字默认是把 30px 字库做 transform 缩放，
// 位图缩放会发虚；提供解析器后（模拟器用 tiny_ttf 按需生成任意字号），
// 文本直接以目标像素字号渲染，不再缩放。返回 nullptr 表示该字号不可用，
// 对应文本回退到原来的缩放方式。固件不设置则行为完全不变。
using FontResolver = const lv_font_t* (*)(int pixel_size);
void SetFontResolver(FontResolver resolver);

// 可选：板级注册“重新配网”回调，避免应用层直接依赖具体板型类（无 RTTI 依赖）。
using ReconfigureWifiCallback = std::function<void()>;
void SetReconfigureWifiCallback(ReconfigureWifiCallback callback);

// 线程安全地请求按当前 ui_theme 重建全部页面（可供 MCP 语音工具跨线程调用）。
void RequestThemeRefresh();

}  // namespace AppUi

#endif  // APP_UI_H
