/**
 * XiaoZhi ESP32-S3 AMOLED 2.16 —— LVGL PC Simulator 入口。
 *
 * 仅负责 PC 运行环境（SDL2 显示 + 鼠标模拟触摸 + 电脑音频设备），
 * 页面 UI 直接复用当前二开项目的源码：main/apps/app_ui.cc、main/apps/ui_manager/ui_manager.cc。
 *
 * 模拟器专属功能（音频、麦克风、控制台页面）全部放在 simulator/ 下，
 * ESP 固件不引用这些文件。
 */
#include <lvgl.h>
#include <SDL.h>

#include "src/draw/snapshot/lv_snapshot.h"
#include "src/drivers/sdl/lv_sdl_keyboard.h"
#include "src/drivers/sdl/lv_sdl_mouse.h"
#include "src/drivers/sdl/lv_sdl_window.h"
#include "src/libs/tiny_ttf/lv_tiny_ttf.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include "alarm_app.h"
#include "app_ui.h"
#include "hanzi_lesson.h"
#include "music_app.h"
#include "mcp/sim_mcp.h"
#include "timer_app.h"
#include "audio_manager.h"
#include "mic_capture.h"
#include "net/http_client.h"
#include "net/xz_client.h"
#include "sim_control_page.h"
#include "sim_entry.h"
#include "sim_log.h"
#include "timer_app.h"
#include "ui_manager.h"
#include "weather_app.h"

namespace {

/* SDL 事件监听只做标记，真正处理放在主循环（LVGL 非线程安全） */
std::atomic<bool> g_enter_pressed{false};

/* 加载 Windows 系统字体（中文完整、可任意字号）。
 * 路径规则见 lv_conf.h：'A:' 映射到 'C:'。优先微软雅黑，回退黑体。
 * 必须带字形缓存，否则 lv_tiny_ttf 每次取字形都会报 "cache not allocated" 并画出错误字形。 */
lv_font_t* CreateCjkFont(int32_t size) {
    constexpr size_t kGlyphCache = 2048;
    lv_font_t* font = lv_tiny_ttf_create_file_ex("A:/Windows/Fonts/simhei.ttf", size,
                                                 LV_FONT_KERNING_NONE, kGlyphCache);
    if (font == nullptr) {
        font = lv_tiny_ttf_create_file_ex("A:/Windows/Fonts/msyh.ttc", size,
                                          LV_FONT_KERNING_NONE, kGlyphCache);
    }
    return font;
}

/* Windows 环境变量是 UTF-16；中文必须转 UTF-8 再进 JSON，否则服务端解析失败直接断开。 */
std::string GetEnvUtf8(const wchar_t* name) {
    /* 直接问系统要 UTF-16 值：_wgetenv 在 "C" 区域下会把中文值转坏/转空。 */
    wchar_t buffer[1024] = {0};
    const DWORD length = GetEnvironmentVariableW(name, buffer, 1024);
    if (length == 0 || length >= 1024) {
        return std::string();
    }
    const wchar_t* value = buffer;
    if (value[0] == L'\0') {
        return std::string();
    }
    const int size = WideCharToMultiByte(CP_UTF8, 0, value, -1, nullptr, 0, nullptr, nullptr);
    if (size <= 1) {
        return std::string();
    }
    std::string utf8(static_cast<std::size_t>(size - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value, -1, utf8.data(), size, nullptr, nullptr);
    return utf8;
}

/* 倒计时到点：走 AudioManager 真实播放本地提示音（ESP 端仍走 Application::Alert）。 */
void InstallTimerAlarm() {
    TimerApp::GetInstance().SetFinishHandler([]() {
        SimLog::Add("倒计时结束，播放本地提示音");
        if (!AudioManager::Get().PlaySound("timer_alarm.wav")) {
            SimLog::Add("提示音播放失败：" + AudioManager::Get().LastError());
        }
    });
}

/* 闹钟到点：与倒计时同一套做法，PC 端真实播放 wav。 */
void InstallClockAlarm() {
    AlarmApp::GetInstance().SetFireHandler([](const AlarmApp::Alarm& alarm) {
        SimLog::Add("闹钟到点：" + AlarmApp::Format(alarm));
        if (!AudioManager::Get().PlaySound("timer_alarm.wav")) {
            SimLog::Add("闹钟提示音播放失败：" + AudioManager::Get().LastError());
        }
    });
}

/* 天气：PC 端没有 Board 网络栈，注入 WinHTTP 实现（ESP 端不经过这里）。 */
void InstallWeatherHttp() {
    WeatherApp::GetInstance().SetHttpGetter([](const std::string& url, std::string& body,
                                              std::string& error) {
        const HttpResult result = HttpGet(url, {{"Accept", "application/json"}});
        if (!result.error.empty()) {
            error = result.error;
            return false;
        }
        if (!result.ok()) {
            error = "HTTP " + std::to_string(result.status);
            return false;
        }
        body = result.body;
        return true;
    });
    const std::string city = GetEnvUtf8(L"XZS_WEATHER_CITY");
    if (!city.empty()) {
        WeatherApp::GetInstance().SetCity(city);
    }
    /* 验收专用：缩短临时城市自动返回本地的等待时间，默认仍为 5 分钟 */
    if (const char* seconds = std::getenv("XZS_WEATHER_RETURN_SECONDS");
        seconds != nullptr && std::atoi(seconds) > 0) {
        const int value = std::atoi(seconds);
        WeatherApp::GetInstance().SetTemporaryReturnSeconds(value);
        char buffer[96];
        std::snprintf(buffer, sizeof(buffer), "天气验收：临时查询 %d 秒后自动返回本地", value);
        SimLog::Add(buffer);
    }
}

/* 罕见字在线笔顺：PC 端用 WinHTTP 拉取 hanzi-writer-data，固件端在 hanzi_data.cc
 * 内用 Board 网络栈；缓存统一由 hanzi::FetchAsync 管理。 */
void InstallHanziHttp() {
    auto getter = [](const std::string& url, std::string& body, std::string& error) {
        const HttpResult result = HttpGet(url, {{"Accept", "application/json"}});
        if (!result.error.empty()) {
            error = result.error;
            return false;
        }
        if (!result.ok()) {
            error = "HTTP " + std::to_string(result.status);
            return false;
        }
        body = result.body;
        return true;
    };
    hanzi::SetHttpGetter(getter);
    hanzi::SetDictHttpGetter(getter);
}

/* 离屏截图：XZS_SNAPSHOT=<file.bmp> 时把当前屏幕存成 24 位 BMP 并退出。
 * 不依赖桌面截屏（锁屏/远程桌面下也能用），用于逐页核对布局。 */
bool g_quit = false;
std::string g_snapshot_path;

void WriteBmp24(const char* path, const uint8_t* data, int w, int h, int stride) {
    FILE* fp = nullptr;
    if (fopen_s(&fp, path, "wb") != 0 || fp == nullptr) {
        SimLog::Add(std::string("快照写入失败：") + path);
        return;
    }
    const int row_bytes = w * 3;
    const int padding = (4 - (row_bytes % 4)) % 4;
    const uint32_t image_size = static_cast<uint32_t>((row_bytes + padding) * h);
    const uint32_t file_size = 54 + image_size;
    uint8_t header[54] = {};
    header[0] = 'B';
    header[1] = 'M';
    std::memcpy(&header[2], &file_size, 4);
    const uint32_t offset = 54;
    std::memcpy(&header[10], &offset, 4);
    const uint32_t info_size = 40;
    std::memcpy(&header[14], &info_size, 4);
    std::memcpy(&header[18], &w, 4);
    std::memcpy(&header[22], &h, 4);
    const uint16_t planes = 1;
    std::memcpy(&header[26], &planes, 2);
    const uint16_t bits = 24;
    std::memcpy(&header[28], &bits, 2);
    std::memcpy(&header[34], &image_size, 4);
    fwrite(header, 1, 54, fp);

    std::vector<uint8_t> row(static_cast<size_t>(row_bytes + padding), 0);
    for (int y = h - 1; y >= 0; --y) {
        const uint8_t* src = data + static_cast<size_t>(y) * stride;
        for (int x = 0; x < w; ++x) {
            /* 源为 ARGB8888 小端：B G R A */
            row[x * 3 + 0] = src[x * 4 + 0];
            row[x * 3 + 1] = src[x * 4 + 1];
            row[x * 3 + 2] = src[x * 4 + 2];
        }
        fwrite(row.data(), 1, row.size(), fp);
    }
    fclose(fp);
    SimLog::Add(std::string("快照已保存：") + path);
}

void SnapshotTimer(lv_timer_t*) {
    lv_draw_buf_t* buf = lv_snapshot_take(lv_screen_active(), LV_COLOR_FORMAT_ARGB8888);
    if (buf == nullptr) {
        SimLog::Add("快照失败：lv_snapshot_take 返回空（检查 LV_USE_SNAPSHOT）");
    } else {
        WriteBmp24(g_snapshot_path.c_str(), buf->data, buf->header.w, buf->header.h,
                   buf->header.stride);
        lv_draw_buf_destroy(buf);
    }
    g_quit = true;
}

/* 音乐自检：每秒打印一次播放状态与进度，12 秒后停下（配合 XZS_TEST_MUSIC 用） */
void MusicSelfCheckTimer(lv_timer_t*) {
    static int ticks = 0;
    ++ticks;
    auto& app = music::MusicApp::Get();
    char buffer[192];
    std::snprintf(buffer, sizeof(buffer), "音乐自检 %ds：%s 位置 %d/%d ms", ticks,
                  app.status_text().c_str(), app.position_ms(), app.duration_ms());
    SimLog::Add(buffer);
    if (ticks >= 12) {
        app.Stop();
    }
}

}  // namespace

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;

    /* 使用 SDL_MAIN_HANDLED：自行提供 main，不依赖 SDL2main 的 WinMain 包装 */
    SDL_SetMainReady();

    lv_init();

    /* 与真机一致的 480x480 分辨率；内部会完成 SDL_Init 与事件定时器注册 */
    lv_display_t* disp = lv_sdl_window_create(480, 480);
    if (disp == nullptr) {
        SDL_Log("Failed to create SDL window");
        return 1;
    }
    lv_sdl_window_set_title(disp, "XiaoZhi ESP32-S3 AMOLED 2.16 Simulator");

    /* 鼠标/触摸输入设备：鼠标按下拖动即触摸滑动 */
    lv_sdl_mouse_create();

    /* 物理键盘输入设备：文本弹层里可直接用电脑键盘打字（回车发送） */
    if (lv_indev_t* sim_keyboard = lv_sdl_keyboard_create(); sim_keyboard != nullptr) {
        lv_group_t* group = lv_group_create();
        lv_group_set_default(group);
        lv_indev_set_group(sim_keyboard, group);
    }

    /* 回车兜底：不依赖 LVGL 键盘驱动对 Enter 的处理，弹层打开时按回车即发送 */
    SDL_AddEventWatch(
        [](void*, SDL_Event* event) {
            if (event->type == SDL_KEYDOWN &&
                (event->key.keysym.sym == SDLK_RETURN || event->key.keysym.sym == SDLK_KP_ENTER)) {
                g_enter_pressed.store(true);
            }
            return 0;
        },
        nullptr);

    /* 电脑音频设备（真实的 SDL2 设备，失败会打印明确错误，不静默降级） */
    const bool audio_ok = AudioManager::Get().Initialize();
    const bool mic_ok = MicCapture::Get().Initialize();
    SimLog::Add(std::string("模拟器启动：音频输出 ") + (audio_ok ? "就绪" : "失败") +
                "，麦克风 " + (mic_ok ? "就绪" : "失败"));

    /* 设备身份 + 官方服务客户端（未连接时不发任何请求，点「连接云端」才开始激活） */
    XzClient::Get().Initialize();

    /* 中文界面字体（30px 标题 / 18px 细节）；加载失败则回退默认字体 */
    lv_font_t* cjk_font = CreateCjkFont(30);
    lv_font_t* cjk_small = CreateCjkFont(18);
    const lv_font_t* ui_font = (cjk_font != nullptr) ? cjk_font : &lv_font_montserrat_14;

    /* PC 端主页适配：深色背景 + 居中占位。
     * 真机主界面（表情/状态栏/字幕）依赖 ESP 显示栈，PC 端不加载；
     * 这里只做视觉占位，页面逻辑仍由 AppUi::Initialize 构建。 */
    lv_obj_t* screen = lv_screen_active();
    lv_obj_set_style_bg_color(screen, lv_color_hex(0xFFFBF6), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);

    lv_obj_t* title = lv_label_create(screen);
    lv_label_set_text(title, "小智");
    lv_obj_set_style_text_font(title, ui_font, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(0xE6E6E6), 0);
    lv_obj_align(title, LV_ALIGN_CENTER, 0, -28);

    lv_obj_t* subtitle = lv_label_create(screen);
    lv_label_set_text(subtitle, "PC Simulator");
    lv_obj_set_style_text_font(subtitle, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(subtitle, lv_color_hex(0x8D7F73), 0);
    lv_obj_align(subtitle, LV_ALIGN_CENTER, 0, 16);

    /* 闹钟到点提示 + 天气 HTTP 注入：必须在 AppUi::Initialize 之前完成，
     * 因为初始化里会挂业务心跳定时器并读取持久化数据。 */
    InstallClockAlarm();
    InstallWeatherHttp();
    InstallHanziHttp();

    /* 真实字号解析器：小字不再做位图缩放（模糊根源），按需生成并缓存 */
    AppUi::SetFontResolver([](int px) -> const lv_font_t* {
        static std::map<int, lv_font_t*> cache;
        auto it = cache.find(px);
        if (it != cache.end()) {
            return it->second;
        }
        lv_font_t* font = CreateCjkFont(px);
        cache.emplace(px, font);
        return font;
    });

    /* 页面入口（与 ESP 端同一套源码） */
    AppUi::Initialize(lv_screen_active(), ui_font);

    /* 计时器到期提醒（PC）：日志 + 本地提示音，等价于固件的 Alert + TTS 链路 */
    TimerApp::GetInstance().SetFinishHandler([]() {
        SimLog::Add("计时到点：开始重复提醒");
        music::MusicApp::Get().DuckForAlert(5000);
        AudioManager::Get().PlaySound("timer_alarm.wav");
    });
    TimerApp::GetInstance().SetReminderHandler([](const std::string& text, int count) {
        char buffer[192];
        std::snprintf(buffer, sizeof(buffer), "语音提醒 #%d：%s", count, text.c_str());
        SimLog::Add(buffer);
        music::MusicApp::Get().DuckForAlert(5000);
        AudioManager::Get().PlaySound("timer_alarm.wav");
    });

    /* MCP 工具层：注册与固件相同的工具，供 XZS_MCP_SCRIPT / XZS_MCP_PORT / XZS_MCP_CALL 调用 */
    sim::McpHub::Get().Initialize();
    {
        /* 用宽字符环境变量读取：窄字符 getenv 在中文参数上会乱码 */
        const std::string call = GetEnvUtf8(L"XZS_MCP_CALL");
        if (!call.empty()) {
            const std::string args = GetEnvUtf8(L"XZS_MCP_ARGS");
            sim::McpHub::Get().Submit(call, args.empty() ? "{}" : args);
        }
    }

    /* 调试便利：XZS_AUTO_CONNECT=1 启动即发起真实激活/连接（不上报假状态，失败会打日志） */
    if (const char* auto_connect = std::getenv("XZS_AUTO_CONNECT");
        auto_connect != nullptr && auto_connect[0] != '\0') {
        XzClient::Get().Connect();
    }

    /* 调试便利：XZS_TEST_TEXT=你好 在连接建立后自动发送一次文本，验证文本对话链路 */
    const std::string test_text = GetEnvUtf8(L"XZS_TEST_TEXT");
    if (!test_text.empty()) {
        std::thread([test_text]() {
            for (int i = 0; i < 150; ++i) {
                if (XzClient::Get().IsConnected()) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(800));
                    XzClient::Get().SendText(test_text);
                    return;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
            }
            SimLog::Add("测试文本发送失败：30 秒内未连接");
        }).detach();
    }

    /* 调试便利：XZS_TEST_CLOCK_ALARM=07:30 启动即添加一个闹钟，用来验证到点链路
     * （真的等到该分钟，会打印 "alarm fired" 并播放提示音，不伪造结果） */
    if (const char* clock_alarm = std::getenv("XZS_TEST_CLOCK_ALARM");
        clock_alarm != nullptr && clock_alarm[0] != '\0') {
        int hour = 0;
        int minute = 0;
        if (std::sscanf(clock_alarm, "%d:%d", &hour, &minute) == 2) {
            const int index = AlarmApp::GetInstance().Add(hour, minute, "自检闹钟");
            if (index >= 0) {
                SimLog::Add("自检：已添加闹钟 " + AlarmApp::GetInstance().Format(
                                                    AlarmApp::GetInstance().List()[index]));
            } else {
                SimLog::Add("自检：添加闹钟失败（时间非法或已达上限）");
            }
        }
    }

    /* 汉字学习自检：用中心线采样点模拟「标准书写」，验证几何评分链路
     * （这是算法测试，不代表真人书写体验；真人书写仍需在屏幕上测） */
    if (const char* selftest = std::getenv("XZS_TEST_HANZI"); selftest != nullptr) {
        auto& lesson = hanzi::Lesson::Get();
        lesson.Initialize();
        /* 优先用码点（cmd 下避免中文编码问题），如 XZS_HANZI_CP=5929 是「天」 */
        if (const char* cp = std::getenv("XZS_HANZI_CP"); cp != nullptr) {
            lesson.Select(static_cast<char32_t>(std::strtoul(cp, nullptr, 16)));
        } else if (const char* ch = std::getenv("XZS_HANZI_CHAR"); ch != nullptr) {
            lesson.SelectText(ch);
        }
        const hanzi::Glyph* glyph = lesson.GlyphData();
        if (glyph == nullptr) {
            SimLog::Add("汉字自检：没有笔顺数据");
        } else {
            SimLog::Add("汉字自检：字=" + hanzi::ToUtf8(lesson.Current()) + "，笔画=" +
                        std::to_string(glyph->strokes.size()));
            for (size_t i = 0; i < glyph->strokes.size(); ++i) {
                const auto& median = glyph->strokes[i].median;
                const hanzi::StrokeScore score = hanzi::ScoreStroke(median, median);
                SimLog::Add("  第 " + std::to_string(i + 1) + " 笔：得分 " +
                            std::to_string(score.score) + (score.pass ? " 通过" : " 未通过") +
                            " · " + score.reason);
            }
            /* 描红链路自检：把第 1 笔的中心线当作一次「书写」，走一遍
             * BeginInk→AddInk→EndInk→评分→进入下一笔，并留在画布上供截图核对。
             * 这是算法链路测试，不代表真人书写手感。 */
            lesson.SetMode(hanzi::Mode::kTrace);
            lesson.ClearInk();
            const auto& first = glyph->strokes.front().median;
            if (!first.empty()) {
                lesson.BeginInk(first.front().x, first.front().y);
                for (const auto& p : first) {
                    lesson.AddInk(p.x, p.y);
                }
                const hanzi::StrokeScore scored = lesson.EndInk();
                SimLog::Add("描红自检：第 1 笔得分 " + std::to_string(scored.score) +
                            (scored.pass ? " 通过" : " 未通过") + " · " + scored.reason +
                            " → 当前进度 " + lesson.StrokeText());
            }

            /* 播放控制自检：播放 → 推进 → 暂停 → 继续 → 逐笔 → 重播 */
            lesson.SetMode(hanzi::Mode::kOrder);
            lesson.PlayAll();
            lesson.Tick(400);
            lesson.Tick(400);
            SimLog::Add("播放自检：推进后 " + lesson.StrokeText() +
                        (lesson.Playing() ? " 播放中" : " 已停"));
            lesson.Pause();
            SimLog::Add(std::string("暂停自检：") + (lesson.Playing() ? "仍在播放(异常)" : "已暂停") +
                        " · 进度 " + std::to_string(lesson.StrokeIndex() + 1));
            lesson.Resume();
            SimLog::Add(std::string("继续自检：") + (lesson.Playing() ? "已继续" : "未继续(异常)"));
            lesson.NextStroke();
            SimLog::Add("逐笔自检：下一笔 → " + lesson.StrokeText());
            lesson.PrevStroke();
            SimLog::Add("逐笔自检：上一笔 → " + lesson.StrokeText());
            lesson.Replay();
            SimLog::Add(std::string("重播自检：") + (lesson.Playing() && lesson.StrokeIndex() == 0
                                                         ? "已从头播放"
                                                         : "未重置(异常)"));

            /* 字典查询自检（对应语音 query_character* 工具返回的内容） */
            SimLog::Add("字典自检（释义）：" + lesson.MeaningText());
            SimLog::Add("字典自检（组词）：" + lesson.WordsText());
            SimLog::Add("字典自检（例句）：" + lesson.SentenceText());
        }
    }

    /* 调试便利：XZS_HANZI_CHAR=永 / XZS_HANZI_MODE=order|trace|write|dict / XZS_HANZI_PLAY=1 */
    if (const char* cp = std::getenv("XZS_HANZI_CP"); cp != nullptr) {
        hanzi::Lesson::Get().Select(static_cast<char32_t>(std::strtoul(cp, nullptr, 16)));
    }
    if (const char* ch = std::getenv("XZS_HANZI_CHAR"); ch != nullptr) {
        hanzi::Lesson::Get().SelectText(GetEnvUtf8(L"XZS_HANZI_CHAR"));
    }
    if (const char* mode = std::getenv("XZS_HANZI_MODE"); mode != nullptr) {
        hanzi::Mode m = hanzi::Mode::kOrder;
        std::string text(mode);
        while (!text.empty() && (text.back() == ' ' || text.back() == '\r')) {
            text.pop_back();
        }
        if (text == "trace") m = hanzi::Mode::kTrace;
        else if (text == "write") m = hanzi::Mode::kWrite;
        else if (text == "dict") m = hanzi::Mode::kDict;
        hanzi::Lesson::Get().SetMode(m);
    }
    if (const char* play = std::getenv("XZS_HANZI_PLAY"); play != nullptr && play[0] != '\0') {
        hanzi::Lesson::Get().PlayAll();
    }

    /* 模拟器专属页面：控制台（ESP 端不注册，也不会编译这个文件） */
    SetSimUiFonts(ui_font, (cjk_small != nullptr) ? cjk_small : &lv_font_montserrat_14);
    UiManager::GetInstance().RegisterPage("simctl", "模拟器", CreateSimControlPage);

    InstallTimerAlarm();
    CreateSimEntry();

    /* 自检：XZS_TEST_ALARM=1 启动即播放提示音，用于验证"能出声"而不是空实现 */
    const char* test_alarm = std::getenv("XZS_TEST_ALARM");
    if (test_alarm != nullptr && test_alarm[0] != '\0') {
        SimLog::Add("自检：播放 timer_alarm.wav");
        if (!AudioManager::Get().PlaySound("timer_alarm.wav")) {
            SimLog::Add("自检失败：" + AudioManager::Get().LastError());
        }
    }

    /* 自检：XZS_TEST_MUSIC="青花瓷" 启动即搜索并播放，日志打印进度（验证真的出声） */
    const std::string test_music = GetEnvUtf8(L"XZS_TEST_MUSIC");
    if (!test_music.empty()) {
        SimLog::Add("自检：搜索并播放「" + test_music + "」");
        music::MusicApp::Get().SearchAndPlayAsync(test_music);
        lv_timer_create(MusicSelfCheckTimer, 1000, nullptr);
    }

    /* 调试便利：XZS_PAGE=timer 之类可指定启动页，方便逐页截图核对 */
    const char* start_page = std::getenv("XZS_PAGE");
    if (start_page != nullptr && start_page[0] != '\0') {
        UiManager::GetInstance().ShowPage(start_page);
    }

    /* 离屏截图：XZS_SNAPSHOT=xxx.bmp，延迟 XZS_SNAPSHOT_DELAY 毫秒（默认 1500）后存图并退出 */
    g_snapshot_path = GetEnvUtf8(L"XZS_SNAPSHOT");
    if (!g_snapshot_path.empty()) {
        int delay_ms = 1500;
        if (const char* delay = std::getenv("XZS_SNAPSHOT_DELAY"); delay != nullptr) {
            delay_ms = std::atoi(delay);
        }
        lv_timer_create(SnapshotTimer, delay_ms, nullptr);
    }

    while (!g_quit) {
        if (g_enter_pressed.exchange(false)) {
            SimUiHandleEnterKey();
        }
        uint32_t idle_ms = lv_timer_handler();
        SDL_Delay(idle_ms < 5 ? 5 : idle_ms);
    }

    return 0;
}
