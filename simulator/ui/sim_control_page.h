/**
 * 模拟器控制页（只在 PC 模拟器中注册，ESP 固件不包含）。
 *
 * 展示并操作：麦克风选择 / 按住说话 / 电平、扬声器音量与静音、测试提示音、
 * 云端连接与激活状态（真实状态，未连接就显示未连接）、AI 对话日志。
 */
#ifndef SIM_CONTROL_PAGE_H
#define SIM_CONTROL_PAGE_H

#include <lvgl.h>

// 由 main 传入 PC 端字体（30px 标题 / 18px 细节）。
void SetSimUiFonts(const lv_font_t* big, const lv_font_t* small);

// 注册给 UiManager 的页面创建函数。
void CreateSimControlPage(lv_obj_t* parent);

// 文本弹层打开时，按 Enter 发送（由 main 的事件监听调用，主线程执行）。
void SimUiHandleEnterKey();

#endif  // SIM_CONTROL_PAGE_H
