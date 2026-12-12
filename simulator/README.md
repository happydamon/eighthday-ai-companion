# LVGL PC Simulator（MSVC x64 + SDL2）

在 Windows 上运行当前二开项目的 LVGL 页面，**直接引用** `main/apps/**` 源码，不复制 UI。

## 依赖

- Visual Studio Build Tools（MSVC x64）—— 已装
- SDL2 VC x64 开发包（`SDL2-devel-2.32.x-VC`）—— `D:\SDL2-2.32.2`
- CMake / Ninja —— 复用 ESP-IDF 自带（`D:\Espressif\tools`）

## 构建

```bat
cd d:\project\xiaozhi-esp32\simulator
build.bat            :: 配置 + 编译
:: build.bat configure   :: 仅配置
:: build.bat buildonly   :: 仅编译
```

自定义 SDL2 路径：

```bat
set SDL2_DIR=D:/your/SDL2-devel/cmake
build.bat
```

## 运行

```bat
build\xiaozhi_sim.exe
```

- 窗口 480×480，与真机一致
- 鼠标左键 = 触摸；按下拖动 = 滑动
- 右上「菜单」→ 功能页 → 「返回」

## 说明

- 页面源码：`../main/apps/app_ui.cc`、`../main/apps/ui_manager/ui_manager.cc`（共用，不复制）
- 图标字体：直接编译 `../managed_components/78__xiaozhi-fonts/src/font_material_symbols_30_4.c`（与真机同一份，30px Material Symbols）
- 硬件适配：`compat/esp_log.h`（日志 → printf）、`compat/esp_lvgl_port.h`（锁 → 空实现）
- LVGL：复用 `../managed_components/lvgl__lvgl`（若不存在，先在项目根执行 `idf.py reconfigure`）
- 配置：`lv_conf.h` 仅用于 PC；ESP 端仍用 `sdkconfig`
- 中文字体：Windows 系统字体 30px（`msyh.ttc`，回退 `simhei.ttf`），与真机 `font_noto_sans_basic_30_4` 同尺寸

## 调试

```bat
set XZS_PAGE=timer
build\xiaozhi_sim.exe
```

`XZS_PAGE` 可指定启动页（`home` / `launcher` / `ai` / `timer` / `alarm` / `weather` / `music` / `hanzi` / `settings`），方便逐页截图核对。

`XZS_WEATHER_CITY=上海` 可指定天气城市（默认北京，走 Open-Meteo，无需 Key）。

离屏截图（不依赖桌面，锁屏/远程桌面下也能用）：

```bat
set XZS_PAGE=timer
set XZS_SNAPSHOT=d:\tmp\timer.bmp
set XZS_SNAPSHOT_DELAY=1400
build\xiaozhi_sim.exe   :: 到点把当前屏幕存成 24 位 BMP 并退出
```

## 汉字学习（阶段 4）

- 数据：`main/hanzi/hanzi_strokes.bin`（笔顺，hanzi-writer-data）、`hanzi_dict.bin`（字典，
  CC-CEDICT + 人工例句），由 `tools/hanzi/build_hanzi_data.py` 生成；PC 读
  `simulator/assets/`，ESP 读 assets 分区，同一份数据格式。
- 代码：`main/apps/hanzi_app/*`（数据加载、光栅化画布、业务状态机、MCP 工具），
  PC 与固件编译同一份源码。
- 调试环境变量：

  ```bat
  set XZS_PAGE=hanzi
  set XZS_HANZI_CP=6C38      :: 永（16 进制码点，避免 cmd 中文编码问题）
  set XZS_HANZI_MODE=trace   :: order|trace|write|dict
  set XZS_TEST_HANZI=1       :: 打印评分/播放控制/字典自检日志
  ```

## 视觉与交互（对齐 d:/project/amoled-simulator 原型）

- 浅色「温馨桌面」主题：底色 `#FFFBF6`、卡片 `#FFFDF9` + 1px `#EADFD2`、
  文字 `#443A34`/`#8D7F73`，5 套强调色（鼠尾草/陶土/雾蓝/淡紫/焦糖）见 `app_ui.cc` 顶部宏。
- 状态栏 38px、页头 42px 带「返回」胶囊；卡片圆角 12~22，按钮 38 高、主按钮陶土渐变。
- 交互：页面切换 220ms 左移淡入、右滑返回（在 `UiManager` 里统一处理手势）、
  底部 Toast（1.9s）、闹钟弹层点遮罩关闭。
- 与原型一致的限制：LRGL 无背景模糊，弹层遮罩用 40/255 深色半透明代替 `backdrop-filter`。

## 闹钟与天气（阶段 2 / 3，与固件共用同一份业务代码）

- 业务核心：`../main/apps/alarm_app/alarm_app.cc`、`../main/apps/weather_app/weather_app.cc`，
  与 ESP 端编译同一份源码；`*_mcp.cc` 只在固件里编译（依赖 `mcp_server`）。
- 闹钟：`AlarmApp` 负责列表/开关/到点判定（本地时间，每分钟去重），
  触摸页与语音工具改同一份数据；ESP 端持久化到 NVS，PC 端只存内存（重启即空，不假装持久化）。
  到点：ESP 走 `Application::Alert`，PC 由 `main.cpp` 注入 `AudioManager::PlaySound("timer_alarm.wav")`。
- 天气：`WeatherApp` 用 Open-Meteo（geocoding + forecast，两次 HTTPS GET），
  后台线程拉取并缓存 10 分钟，失败 60 秒后重试。
  ESP 端走 Board 的 `HttpClient`；PC 端由 `main.cpp` 注入 `HttpGet()`（WinHTTP）实现。
- 跨线程安全：网络/MCP 线程只改业务对象，UI 靠 `app_ui.cc` 里 500ms 的 `AppTick` 比 revision 重绘，
  不在非 LVGL 线程碰控件。

## 音频（阶段 1）

- 扬声器：`hal/audio_manager.cc`，SDL2 输出（S16/48kHz/立体声，设备不支持时自动转换）。
  支持 WAV 加载、多音源混音、总音量、静音、暂停，失败会打印明确错误并返回 false。
- 麦克风：`hal/mic_capture.cc`，SDL2 采集（请求 16kHz 单声道），支持设备枚举/切换、
  按住说话、实时电平；采到的 PCM 暂存供后续 Opus 上行使用。
- 本地提示音：`assets/timer_alarm.wav`（由 `assets/gen_alarm_wav.py` 生成），
  构建后自动复制到 `build/assets/`。
- 倒计时结束：`TimerApp::SetFinishHandler` 注入 `AudioManager::PlaySound("timer_alarm.wav")`。
  ESP 端仍走 `Application::Alert(...)`（`timer_app.cc` 中用 `ESP_PLATFORM` 区分）。
- 自检（验证真的会出声，而不是空实现）：

  ```bat
  set XZS_TEST_ALARM=1
  build\xiaozhi_sim.exe
  ```

## 模拟器控制台

窗口右下角常驻「SIM」小按钮（位于 `lv_layer_top()`，不影响任何设备页面），
点击进入「模拟器控制台」页面：

- 麦克风：当前设备、上一个/下一个、按住说话、录音时长与电平条
- 扬声器：音量 -/+、静音切换、测试提示音
- 状态：云端连接、设备激活（真实状态，未接入时显示"未连接/未激活"）
- 日志：最近 4 条运行事件（音频、录音、错误等）

## 官方服务接入（阶段 2，已实测）

- 设备身份：`net/device_identity.cc`，首次运行生成 `02:xx:...` 本地虚拟 MAC + UUID，
  持久化在 `%APPDATA%\xiaozhi-sim\device.json`，之后固定复用。
- 激活：`net/xz_client.cc` 调用真实 OTA 接口 `https://api.tenclass.net/xiaozhi/ota/`
  （`Activation-Version: 1`、`Device-Id`、`Client-Id`、系统信息 JSON）。
  返回激活码时界面显示「未绑定，验证码 XXXXXX」，需在 <https://xiaozhi.me> 输入，
  **不伪造激活成功，也不跳过服务端认证**。
- 连接：`net/ws_client.cc` 用 WinHTTP 建立 wss（`wss://` 会归一化为 `https://` 再升级），
  请求头与固件一致：`Authorization: Bearer <token>`、`Protocol-Version: 1`、`Device-Id`、`Client-Id`；
  连上后发送 `hello`（opus / 16000 / 单声道 / 60ms）。
- 文本对话：发送 `{"type":"listen","state":"detect","text":"..."}`，
  接收并显示 `stt` / `tts.sentence_start` / `llm` 文本；服务端二进制音频帧只统计字节数，
  明确标记「阶段 3 解码」，不做假播放。

实测日志（真实服务器）：

```
[SIM] OTA 响应字段: server_time firmware mqtt websocket activation
[SIM] 激活提示：xiaozhi.me
[SIM] 服务端要求绑定设备：在 xiaozhi.me 输入验证码 836050
[SIM] WebSocket 已连接，发送 hello
[SIM] 会话已建立 session=3bda3860，服务端音频 opus 24000 Hz
[SIM] 发送文本：你好
[SIM] >> 你好
[SIM] AI: 请登录到控制面板添加设备，
[SIM] AI: 输入验证码：836050
```

## 尚未实现（后续阶段）

- Opus 编解码与语音上下行（阶段 3，需要引入 libopus；ESP 端的 `esp_opus_*` 为 xtensa 静态库，PC 不可用）
- MQTT+UDP 通道、语音唤醒（阶段 4）
- MCP 工具调用（模拟器当前忽略服务端 `mcp` 请求，只影响设备工具，不影响文本对话）

## 不影响 ESP-IDF

`simulator/` 不在 `main/`、`components/`、`managed_components/` 之下，ESP-IDF 组件发现不会包含它；仅调用 IDF 自带的 cmake/ninja 二进制。
对固件代码的唯一改动是 `main/apps/timer_app/timer_app.cc` 的到点提示分支（`#ifdef ESP_PLATFORM`），ESP 行为不变，`idf.py build` 已实测通过。
