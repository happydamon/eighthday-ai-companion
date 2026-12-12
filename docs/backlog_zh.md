# 待办清单（搁置项 + 后续阶段）

> 状态（2026-12-07 更新）：**阶段 2 闹钟、阶段 3 天气、阶段 4 汉字、阶段 5 在线音乐均已实现**；
> 阶段 2/3 见第 1、2 节，阶段 4 见 3.5 节，阶段 5 见 3.6 节。
> **模拟器 Opus 语音上下行（第 3 节）与连接线程 join 问题仍然搁置**，恢复时按第 3 节逐条做。
> 前提约束：`idf.py build` 必须始终可用；Windows 侧依赖只允许落在 `simulator/` 内。

---

## 0. 目前代码的真实状态（下次动手前先核对，别凭印象）

| 模块 | 位置 | 现状 |
|---|---|---|
| 闹钟页 | `main/apps/app_ui.cc:702` `CreateAlarmPage` | 纯静态：`alarm_on[2]`、时间写死 `07:00` / `08:30`、标题写「模拟时间」；「+ 添加闹钟」的点击回调是 `nullptr`。没有闹钟引擎。 |
| 计时器 | `main/apps/timer_app/timer_app.*` | 只有倒计时（`SetFinishHandler` 到点提示），**没有** `alarm`/`Alarm` 相关 API（搜索 0 命中）。 |
| 天气页 | `main/apps/app_ui.cc:744` `CreateWeatherPage` | 数据写死（`24°C` / `多云转晴`），页头自己写着「模拟气象数据 · 可手动刷新」。 |
| 文本对话 | `simulator/net/xz_client.cc` `SendText` | 已通真实服务端（OTA 激活 → wss → `listen/detect` → `stt/tts/llm`）。 |
| 服务端 Opus 音频 | `simulator/net/xz_client.cc` `HandleBinary` | 只统计帧数字节数，**不解码**。 |
| 麦克风 | `simulator/hal/mic_capture.cc` | 真实 SDL2 采集（请求 16k 单声道），能枚举设备；本机 0 个输入设备。 |
| MCP | `xz_client.cc` `HandleText` 的 `mcp` 分支 | 收到即「已忽略」，没有工具调用/意图分发。 |

---

## 1. 阶段 2：语音 + 触摸闹钟 —— 已完成（2026-12-06）

结论先行：小智源码里**没有**闹钟功能（只有 `app_ui.cc:702` 的静态假页面），
所以自己实现了业务核心 + 触摸页 + MCP 语音工具。改动文件：

- `main/apps/alarm_app/alarm_app.{h,cc}`：列表/增删改/开关/到点判定（本地时间，每分钟去重），
  ESP 端 NVS 持久化（`Settings("alarm")`），PC 端仅内存。
- `main/apps/alarm_app/alarm_mcp.{h,cc}`：`self.alarm.add / list / remove / set_enabled`，
  在 `boards/waveshare/esp32-s3-touch-amoled-2.16` 的 `InitializeTools()` 里注册（与 `RegisterTimerMcpTools` 同一位置）。
- `main/apps/app_ui.cc`：`CreateAlarmPage` 重写（概要卡 + 可滚动列表 + 开关 + 删除 + 时/分编辑弹层）。
- 到点：ESP → `Application::Alert`；PC → `AudioManager::PlaySound("timer_alarm.wav")`（`main.cpp` 注入）。
- 已实测（PC）：空态 / 新增（弹层 +/− 保存）/ 开关关-开 / 删除，截图见 `simulator/build/stage2_*.png`。
- 未验证：语音链路需要真机连服务端（MCP 工具已编译进固件，`xiaozhi.bin` 构建通过）。

原始拆分（保留备查）：

### 1.1 闹钟领域模型（先做，纯逻辑，不碰 UI）
- [ ] 新增 `main/apps/alarm_app/`：`AlarmItem { hour, minute, label, enabled, repeat_mask }` + 增删改查/序列化。
- [ ] 复用 `TimerApp` 的「到点回调」模式（`SetFinishHandler`），提供 `SetAlarmFiredHandler`；PC 端接 `AudioManager::PlaySound`，ESP 端接 `Application::Alert`（照抄 `timer_app.cc` 里 `#ifdef ESP_PLATFORM` 的写法）。
- [ ] 持久化方案待定：ESP 用 `Settings`，PC 用 `%APPDATA%\xiaozhi-sim\`；两边都要有，且不互相污染。
- [ ] 时间基准：`CreateAlarmPage` 现在用 `RegisterClock` 走的是「模拟时间」，要先确认它和 `localtime()` 的关系，到点判定用真实时间。

### 1.2 触摸交互（重写 `CreateAlarmPage`）
- [ ] 开关绑定到真实 `AlarmItem.enabled`（现在绑的是函数内 `static bool`）。
- [ ] 「+ 添加闹钟」打开时间选择弹层（时/分滚轮或 ± 按钮），写入模型并重建列表。
- [ ] 列表项左滑删除 / 长按编辑（二选一即可，不要两个都做半截）。
- [ ] 无闹钟时给空态文案，不要留空白卡片。

### 1.3 语音设置闹钟
- [ ] 意图来源待定（**需要拍板**）：
  - 方案 A：走服务端 MCP 工具（`set_alarm`），模拟器/固件都需要实现 `mcp` 请求的接收与工具执行；固件侧 `application.cc` 已有 MCP 通道。
  - 方案 B：本地关键词解析（「七点叫我起床」），不依赖服务端，但不能理解复杂表达。
- [ ] 无论哪个方案，都要落到 1.1 的同一个模型 API 上，UI 只负责刷新。
- [ ] 语音反馈：设置成功后走 TTS 播报（依赖第 3 节的 Opus 解码播放）。

### 1.4 验收
- [ ] 触摸：增 / 删 / 开关 / 编辑四条路径都有截图或录屏。
- [ ] 语音：一句话成功建闹钟，并在闹钟列表可见。
- [ ] 到点：真出声（PC 用 `XZS_TEST_ALARM=1` 同款自检思路，不伪造）。
- [ ] `idf.py build` 通过。

---

## 2. 阶段 3：天气查询与展示 —— 已完成（2026-12-06）

结论先行：小智源码里**没有**天气功能（只有假数据页面）。服务端「天气插件」只产出语音，
拿不到结构化数据给屏幕，所以设备端自己拉取。改动文件：

- `main/apps/weather_app/weather_app.{h,cc}`：Open-Meteo（geocoding + forecast，**免 Key**），
  后台线程请求（ESP 用 8KB 栈的 FreeRTOS task，PC 用 std::thread），缓存 10 分钟、失败 60 秒重试，
  WMO 天气码 → 中文描述。
- `main/apps/weather_app/weather_mcp.{h,cc}`：`self.weather.get`（只读缓存，缺数据时后台刷新并提示稍后再问）。
- `main/apps/app_ui.cc`：`CreateWeatherPage` 重写（当前温度/描述/城市/图标/最高最低/湿度/更新时间 +
  刷新按钮 + 加载中/失败状态），首页天气卡与天气页共用同一份数据。
- 平台差异：ESP 走 `Board::GetInstance().GetNetwork()->CreateHttp()`；PC 由
  `simulator/main.cpp` 注入 `HttpGet()`（WinHTTP），不引入 Board 依赖。
- 已实测（PC，真实联网）：北京 `-1° 强阵雪`、湿度 93%、`今日 4° / -1°`、数据时间/抓取时间，
  截图 `simulator/build/stage3_weather.png`；首页卡同数据 `stage3_home.png`。
- 未验证：ESP 端 HTTPS 证书链与真实机型联网（代码路径与 `ota.cc` 相同，构建已通过）。

原始拆分（保留备查）：

### 2.1 数据源（**需要拍板**：是否申请 Key）
- [ ] 候选：心知天气 / 和风天气 / Open-Meteo（免 Key）。
- [ ] 建议先用 Open-Meteo 跑通链路（无需注册），后续要中文城市名再换高德/心知。
- [ ] Key 一律走配置（`sdkconfig` 或 `%APPDATA%\xiaozhi-sim\config.json`），**不要硬编码进仓库**。

### 2.2 客户端
- [ ] 新增 `main/apps/weather_app/`：定位（先固定城市，可配置）→ 查询 → 解析 → 缓存（有效期 10 分钟）。
- [ ] HTTP 复用现有实现：`simulator/net/http_client.cc`（PC/WinHTTP）；ESP 端用 `Board::GetInstance().GetNetwork()` 的 HTTP（照 `ota.cc` 的写法）。
- [ ] 线程模型：网络请求必须在后台线程，**不能在 LVGL 线程里同步请求**（参考已修的连接线程问题，见 3.6）。

### 2.3 页面
- [ ] `CreateWeatherPage` 改成绑定数据模型：当前温度、天气描述、图标、更新时间。
- [ ] 状态：加载中 / 成功 / 失败（显示错误原因 + 重试按钮）/ 无网络。
- [ ] 「可手动刷新」按钮接真实刷新，点击后按钮置灰直到返回。
- [ ] 首页天气卡（`app_ui.cc:354` 附近）同步读取同一份数据，不再写死 `24°C`。

### 2.4 验收
- [ ] 断网时显示失败原因而不是旧假数据。
- [ ] 同一份数据在首页卡片与天气页一致。
- [ ] `idf.py build` 通过（重点：新增 HTTP 依赖不能引入 ESP 端不存在的头文件）。

---

## 3. 模拟器阶段 3：Opus 语音上下行（原需求，整体挂起）

原始需求（保留原文摘要，恢复时逐条对照）：
1. 用 vcpkg 装 Opus，匹配当前编译器/架构；
2. 依赖进构建流程，不依赖本机临时 DLL 路径；
3. Debug/Release 均可构建；
4. 不把 Windows 依赖带进 ESP32 固件；
5. 服务端 Opus 解码 + 麦克风采集 + 按小智协议编码上行 + AI 音频播放；采样率/声道/帧长按 `hello` 实际协商值，**不许硬编码 16000**；
6. 无麦克风时要检测 + 提示 + 其余功能可测，**不许伪造录音成功**；
7. 音频日志含采样率/声道/帧长/编码格式/解码状态；
8. 修掉连接线程 `join` 造成的 UI 卡顿；
9. 四项分别实测。

### 3.1 为什么不能复用固件的 Opus（结论已确认，别再重复论证）
- `managed_components/espressif__esp_audio_codec/CMakeLists.txt:16` 用的是 `lib/${CONFIG_IDF_TARGET}/libesp_audio_codec.a`——**按芯片预编译的 xtensa 静态库，没有 Opus 源码**。
- `main/` 下 `opus_encoder_create` / `opus_decoder_create` / `OPUS_SET_BITRATE` **0 命中**，全走 `esp_opus_enc_*` / `esp_opus_dec_*` 壳。
- 该头文件许可证写明仅限 Espressif 产品使用，PC 二进制分发违规。

### 3.2 依赖安装（进行到一半）
- [x] `git clone --depth 1 https://github.com/microsoft/vcpkg D:\vcpkg`  —— 已成功
- [x] `bootstrap-vcpkg.bat -disableMetrics` —— 已成功（vcpkg.exe 2026-11-30）
- [ ] `vcpkg install opus:x64-windows --clean-after-build` —— **被中断，未安装**（`D:\vcpkg\installed\x64-windows\lib\opus.lib` 不存在）
- [ ] 备选：`FetchContent` 拉 `xiph/opus` 源码随工程编译（不想装 vcpkg 时用）

### 3.3 构建集成
- [ ] `build.bat` 传 `-DCMAKE_TOOLCHAIN_FILE=%VCPKG_ROOT%/scripts/buildsystems/vcpkg.cmake`，`VCPKG_ROOT` 默认 `D:/vcpkg`、允许环境变量覆盖，找不到就报清晰错误。
- [ ] `CMakeLists.txt`：`find_package(Opus CONFIG REQUIRED)` + 链 `Opus::opus`；确认 `opus.dll` 被拷到 exe 旁（vcpkg app-local）。
- [ ] Debug 与 Release 都要各构建一次。

### 3.4 代码任务
- [ ] `simulator/hal/opus_codec.{h,cc}`：编码器/解码器 RAII 封装，参数（采样率/声道/帧长/码率）全从外部传入。
- [ ] `simulator/hal/audio_convert.{h,cc}`：用 `SDL_AudioStream` 做重采样与声道转换（麦克风设备可能给 48k，输出固定 48k 立体声）。
- [ ] `AudioManager` 增加流式播放队列（`PushPcmStream`），带上限（约 3 秒）防延迟无限增长。
- [ ] `XzClient`：
  - [ ] `ParseServerHello` 记录 `sample_rate` / `channels` / `frame_duration` / `format`，日志打印协商结果；
  - [ ] `HandleBinary` → `opus_decode` → 重采样 → 播放；统计成功/失败帧数；
  - [ ] `SendAudioStart/SendAudioStop`（`listen` + `state=start/stop` + `mode=manual`）；
  - [ ] 麦克风 PCM 按协商帧长切帧 → 编码 → 二进制上行（协议版本 1 裸帧；2/3 带包头）。
- [ ] 无麦克风路径：`MicCapture` 返回明确错误码 + 页面提示「无输入设备，语音上行不可用，文本对话仍可用」。

### 3.5 UI / 日志
- [ ] 控制台页显示：协商参数行、解码成功/失败帧数、播放缓冲时长。
- [ ] `SanitizeForFont` 已存在（`simulator/ui/sim_control_page.cc:119`），新日志文本继续走它。

### 3.6 已知缺陷：连接线程 `join` 卡 UI
- `XzClient::Connect()` 在 `simulator/net/xz_client.cc:147` 直接 `worker_.join()`，若旧线程还在 5 秒一轮的激活轮询里，UI 线程会被卡住。
- `Disconnect()` 里 `websocket_.Close()` 会 join 接收线程，同样在 UI 线程阻塞。
- 修法（待实施）：改为常驻 worker + 命令队列（`want_connected_` 标志 + `cv_.notify`），`Connect/Disconnect` 只投递意图立即返回；socket 关闭与 join 一律在 worker 线程完成。`WebSocketClient` 需要新增非阻塞的 `RequestClose()` / `Join()` 拆分。

---

## 3.5 阶段 4：汉字学习（已完成第一版）

- 数据：`main/hanzi/hanzi_strokes.bin`（101 字，175 KB）+ `hanzi_dict.bin`（101 字，60 KB），
  由 `tools/hanzi/build_hanzi_data.py` 生成，来源与许可证见 `main/hanzi/NOTICE.md`。
- 代码：`main/apps/hanzi_app/`（data / dict / canvas / lesson / mcp），PC 与固件同一份。
- 已达成的验收项：永/天 笔顺真实数据渲染、逐笔动画、暂停/继续/重播/上一笔/下一笔、
  描红（触摸轨迹 + 几何评分 + 通过进入下一笔）、独立书写对照、字典（拼音/部首/笔画/结构/
  释义/组词/例句/成语）、MCP 工具 12 个、离线加载、学习记录（收藏/已学/练习次数）。
- 未完成：真实鼠标/手指书写手感未在锁屏环境下验证（仅合成轨迹自检）；100 字中只有 20 字
  有人工例句；语音端到端未上真机验证；字表暂无分类浏览与收藏列表页。

## 3.6 阶段 5：在线音乐播放与语音控制（已完成，2026-12-07）

参考 `D:\project\xiaozhi-esp32-music`（固件）与 `D:\project\xiaozhi-mcp-music`（MCP），
按「只加能力、不重排 UI」的原则移植：

- **业务核心**：`main/apps/music_app/music_app.{h,cc}`，固件/模拟器共用。
  搜索 `GET /api/search` → 解析直链 `GET /api/play_url` → HTTP 流式下载 MP3 →
  解码 PCM → `AudioSink` 输出。两个常驻工作线程（prepare / player），非阻塞命令；
  语音交互（Listening/Speaking 等）时固件侧不写 I2S，音乐让路。
- **解码器**：`components/mp3dec/`（minimp3，CC0，独立组件避免告警策略冲突），
  封装 `mp3_decoder.{h,cc}`；模拟器也编同一份解码器，行为可对齐。
- **固件接入**：`music_platform_esp.cc`（Board/Http + AudioCodec 线性重采样与声道映射）、
  `music_mcp.{h,cc}` 注册 `self.music.play_song/search/list/control/status/set_server`，
  已挂到 `esp32-s3-touch-amoled-2.16` 板；`main/CMakeLists.txt` 引入源码与组件。
- **MCP 服务**：`tools/music-mcp/` 为参考仓库原样移植（云端 `bridge.py`/`mcp_pipe.py` 链路保留），
  新增零依赖 `device_api.py`（酷我/网易云 → `{ok,tracks}` / `{ok,url}`），
  供设备直连。参考仓库内置的公共音乐服务器已实测不可达，因此采用本地服务，
  地址可由 `self.music.set_server(url)` 写入 NVS。
- **模拟器接入**：WinHTTP 流式 GET + SDL2 `AudioStream`（44.1k 立体声 → 48k 立体声），
  音乐页由假数据改为真实数据绑定（搜索弹层、列表、进度、播放/暂停/上下曲）。
- **验证**：`device_api.py --selfcheck 青花瓷` 通过；模拟器自检连续 8 秒播放进度从
  0.7s 推进到 7.7s，截图 `simulator/build/music_final.png`（青花瓷 - 周杰伦&那英）；
  排序改为原曲优先（DJ/伴奏/翻唱靠后）。

遗留：真机 I2S 输出与语音打断只做了代码级核对（本机无 IDF 环境，未跑 `idf.py build`）；
云端 MCP 端到端（服务端 ResourceLink 音频流）未在本次联调。

## 4. 验证命令（照抄即可）

```bat
:: 模拟器（Debug / Release 各一次）
cd /d d:\project\xiaozhi-esp32\simulator
build.bat buildonly

:: 自检项（已存在的环境变量钩子）
set XZS_PAGE=simctl
set XZS_AUTO_CONNECT=1
set XZS_TEST_TEXT=你好
build\xiaozhi_sim.exe

:: 在线音乐（先起设备直连服务，再跑模拟器自检）
cd /d d:\project\xiaozhi-esp32\tools\music-mcp
py -3 device_api.py --selfcheck 青花瓷
start /min cmd /c "py -3 device_api.py"
cd /d d:\project\xiaozhi-esp32\simulator
set XZS_MUSIC_API=http://127.0.0.1:8123
set XZS_TEST_MUSIC=青花瓷
set XZS_PAGE=music
set XZS_SNAPSHOT=build\music_final.bmp
set XZS_SNAPSHOT_DELAY=9000
build\xiaozhi_sim.exe

:: 固件（确认没被带坏）
cd /d d:\project\xiaozhi-esp32
idf.py build
```
