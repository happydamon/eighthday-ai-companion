cmake_minimum_required(VERSION 3.16)
project(xiaozhi_sim LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# ---- 复用二开项目已拉取的 LVGL 组件，避免版本分叉 ----
set(LVGL_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../managed_components/lvgl__lvgl")
if(NOT EXISTS "${LVGL_DIR}/lvgl.h")
  message(FATAL_ERROR
    "LVGL not found at ${LVGL_DIR}\n"
    "Please run 'idf.py reconfigure' in the project root to fetch managed components.")
endif()

# PC 端使用独立的 lv_conf.h（与 ESP 的 sdkconfig 无关）
set(LV_BUILD_CONF_PATH "${CMAKE_CURRENT_SOURCE_DIR}/lv_conf.h" CACHE PATH "" FORCE)
set(CONFIG_LV_BUILD_DEMOS OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_USE_THORVG_INTERNAL OFF CACHE BOOL "" FORCE)

add_subdirectory(${LVGL_DIR} ${CMAKE_BINARY_DIR}/lvgl)

find_package(SDL2 REQUIRED)

# LVGL 的 SDL 驱动源码在 lvgl 库内编译，需要 SDL 头文件
target_link_libraries(lvgl PUBLIC SDL2::SDL2)

# ---- 直接引用二开项目的 LVGL 页面源码（不复制） ----
add_executable(xiaozhi_sim
  main.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/apps/ui_theme.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/apps/app_ui.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/apps/ui_manager/ui_manager.cc
  # 计时器业务核心（与 ESP 共用同一份源码，PC 端由 compat/esp_timer 提供时钟）
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/apps/timer_app/timer_app.cc
  # 闹钟 / 天气业务核心（同一份源码；MCP 工具仅在固件里注册，PC 端不编译 *_mcp.cc）
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/apps/alarm_app/alarm_app.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/apps/weather_app/weather_app.cc
  # 汉字学习：数据加载 + 光栅化 + 业务状态机（与固件同一份代码）
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/apps/hanzi_app/hanzi_data.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/apps/hanzi_app/hanzi_dict.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/apps/hanzi_app/hanzi_canvas.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/apps/hanzi_app/hanzi_lesson.cc
  # 在线音乐：业务核心 + MP3 解码 + 平台后端（与固件同一份代码/同一份解码器）
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/apps/music_app/music_app.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/apps/music_app/mp3_decoder.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/../components/mp3dec/mp3dec.c
  music/sim_music_platform.cc
  # MCP 工具层：与固件同一份工具定义 + 模拟器本地 JSON-RPC 入口（等价语音验收）
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/apps/mcp/mcp_tools.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/apps/timer_app/timer_mcp.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/apps/alarm_app/alarm_mcp.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/apps/weather_app/weather_mcp.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/apps/hanzi_app/hanzi_mcp.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/apps/music_app/music_mcp.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/apps/ui_theme_mcp.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/apps/ideabox_app/ideabox_app.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/apps/ideabox_app/ideabox_art.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/apps/ideabox_app/ideabox_mcp.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/apps/routine_app/routine_app.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/apps/routine_app/routine_mcp.cc
  mcp/sim_mcp.cc
  # 模拟器 HAL：音频输出、麦克风采集、状态日志
  compat/esp_timer.cc
  hal/audio_manager.cc
  hal/mic_capture.cc
  hal/sim_log.cc
  # 官方服务接入：设备身份、HTTP 激活、WebSocket 文本对话
  net/device_identity.cc
  net/http_client.cc
  net/ws_client.cc
  net/xz_client.cc
  # 复用固件的 cJSON（同一份源码）
  ${CMAKE_CURRENT_SOURCE_DIR}/../managed_components/espressif__cjson/cJSON/cJSON.c
  # 模拟器专属页面与入口按钮
  ui/sim_control_page.cc
  ui/sim_entry.cc
  # 图标字体（与真机同一份 C 源），页面用的 Material Symbols 图标靠它
  ${CMAKE_CURRENT_SOURCE_DIR}/../managed_components/78__xiaozhi-fonts/src/font_material_symbols_30_4.c
)

target_include_directories(xiaozhi_sim PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}                 # 让子目录文件也能 #include "net/http_client.h"
  ${CMAKE_CURRENT_SOURCE_DIR}/compat          # 兼容头优先（esp_log.h / esp_timer.h / esp_lvgl_port.h）
  ${CMAKE_CURRENT_SOURCE_DIR}/hal
  ${CMAKE_CURRENT_SOURCE_DIR}/net
  ${CMAKE_CURRENT_SOURCE_DIR}/ui
  ${CMAKE_CURRENT_SOURCE_DIR}/music
  ${CMAKE_CURRENT_SOURCE_DIR}/../managed_components/espressif__cjson/cJSON
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/apps
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/apps/ui_manager
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/apps/mcp
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/apps/timer_app
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/apps/alarm_app
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/apps/weather_app
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/apps/hanzi_app
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/apps/music_app
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/apps/ideabox_app
  ${CMAKE_CURRENT_SOURCE_DIR}/../main/apps/routine_app
  ${CMAKE_CURRENT_SOURCE_DIR}/../components/mp3dec
  ${CMAKE_CURRENT_SOURCE_DIR}/../managed_components/78__xiaozhi-fonts/include
)

# 自行提供 main（见 main.cpp 的 SDL_SetMainReady）；资源目录用于定位 timer_alarm.wav
target_compile_definitions(xiaozhi_sim PRIVATE
  SDL_MAIN_HANDLED
  SIM_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets"
)

# 音频资源随可执行文件输出，运行时不依赖源码目录
add_custom_command(TARGET xiaozhi_sim POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_directory
    "${CMAKE_CURRENT_SOURCE_DIR}/assets"
    "$<TARGET_FILE_DIR:xiaozhi_sim>/assets"
  COMMENT "Copy simulator assets (timer_alarm.wav)")

target_link_libraries(xiaozhi_sim PRIVATE lvgl::lvgl SDL2::SDL2 winhttp)

# MSVC 默认按系统代码页(GBK)解析源文件，会破坏 UTF-8 中文（C4819）。
# 强制以 UTF-8 解析，源码无需改动。
if(MSVC)
  target_compile_options(xiaozhi_sim PRIVATE /utf-8)
endif()

# 运行期依赖 SDL2.dll：链接后复制到可执行文件目录
get_target_property(_sdl2_implib SDL2::SDL2 IMPORTED_IMPLIB)
if(_sdl2_implib)
  get_filename_component(_sdl2_libdir "${_sdl2_implib}" DIRECTORY)
  set(_sdl2_dll "${_sdl2_libdir}/SDL2.dll")
endif()
if(_sdl2_dll AND EXISTS "${_sdl2_dll}")
  add_custom_command(TARGET xiaozhi_sim POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "${_sdl2_dll}" "$<TARGET_FILE_DIR:xiaozhi_sim>"
    COMMENT "Copy SDL2.dll next to xiaozhi_sim.exe")
else()
  message(WARNING "SDL2.dll not found; copy it next to xiaozhi_sim.exe manually")
endif()
