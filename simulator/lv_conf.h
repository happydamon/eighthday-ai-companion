/**
 * LVGL 9.5 PC Simulator 配置（仅用于 simulator，不影响 ESP-IDF 的 sdkconfig）
 */
#ifndef LV_CONF_H
#define LV_CONF_H

/* 与真机 RGB565 一致 */
#define LV_COLOR_DEPTH 16

/* tiny_ttf 渲染中文需要较大内存池：30px 中文字形缓存 + 图层缓冲，
 * 512KB 会导致字形缓存分配失败（表现为部分汉字渲染成别的字/报 cache not allocated）。 */
#define LV_MEM_SIZE (64 * 1024 * 1024U)

/* SDL2 显示与鼠标输入。
 * 本机 SDL2 VC 包的 include 布局为 include/SDL.h（无 SDL2/ 子目录）。 */
#define LV_USE_SDL 1
#if LV_USE_SDL
    #define LV_SDL_INCLUDE_PATH <SDL.h>
    #define LV_SDL_RENDER_MODE LV_DISPLAY_RENDER_MODE_DIRECT
    #define LV_SDL_BUF_COUNT 1
    #define LV_SDL_ACCELERATED 1
#endif

/* 默认字体（LVGL 内部控件使用） */
#define LV_FONT_MONTSERRAT_14 1
#define LV_FONT_DEFAULT &lv_font_montserrat_14

/* 文件系统（stdio）：tiny_ttf 从磁盘加载系统字体。
 * 'A:/Windows/Fonts/msyh.ttc' -> 'C:/Windows/Fonts/msyh.ttc' */
#define LV_USE_FS_STDIO 1
#if LV_USE_FS_STDIO
    #define LV_FS_STDIO_LETTER 'A'
    #define LV_FS_STDIO_PATH "C:"
    #define LV_FS_STDIO_CACHE_SIZE 0
#endif

/* 内置 TTF 解码器：直接加载 Windows 系统字体，中文完整、可任意字号 */
#define LV_USE_TINY_TTF 1
#if LV_USE_TINY_TTF
    #define LV_TINY_TTF_FILE_SUPPORT 1
    #define LV_TINY_TTF_CACHE_GLYPH_CNT 1024
#endif

/* 屏幕快照（XZS_SNAPSHOT 离屏截图用，仅 PC） */
#define LV_USE_SNAPSHOT 1

/* 日志 */
#define LV_USE_LOG 1
#define LV_LOG_LEVEL LV_LOG_LEVEL_WARN
#define LV_LOG_PRINTF 1

#endif /* LV_CONF_H */
