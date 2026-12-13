/* 在线音乐语音工具（self.music.*）。定义与固件/PC 共用（mcp::Registry）。
 * 屏幕触摸与语音都只调用 music::MusicApp，两路状态一致。 */
#include "music_mcp.h"

#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include <esp_log.h>

#include "mcp_tools.h"
#include "music_app.h"
#include "ui_manager.h"
#ifdef ESP_PLATFORM
#include <esp_lvgl_port.h>
#include <lvgl.h>

#include "application.h"
#include "board.h"
#include "display.h"
#endif

namespace mcp {
namespace {

constexpr const char* kTag = "MusicMcp";

music::MusicApp& M() {
    auto& app = music::MusicApp::Get();
    app.EnsureReady();
    return app;
}

/* 语音点歌时通过 lv_async_call 安全切到音乐页，避免在非 LVGL 线程直接建页 */
void FocusMusicPage() {
    auto& ui = UiManager::GetInstance();
    if (!ui.IsInitialized() || ui.CurrentPageId() == "music") {
        return;
    }
#ifdef ESP_PLATFORM
    if (lvgl_port_lock(1000)) {
        lv_async_call(
            [](void*) {
                auto& mgr = UiManager::GetInstance();
                if (mgr.IsInitialized() && mgr.CurrentPageId() != "music") {
                    mgr.ShowPage("music", true);
                }
            },
            nullptr);
        lvgl_port_unlock();
    }
#else
    ui.ShowPage("music", true);
#endif
}

std::string ListText(const std::vector<music::Track>& tracks, int limit) {
    if (tracks.empty()) {
        return "曲目列表还是空的，先说「播放 xxx」搜一下吧。";
    }
    std::string text = "共 " + std::to_string(tracks.size()) + " 首：";
    const int count = limit > 0 && static_cast<int>(tracks.size()) > limit
                          ? limit
                          : static_cast<int>(tracks.size());
    for (int i = 0; i < count; ++i) {
        const auto& track = tracks[static_cast<size_t>(i)];
        text += "\n" + std::to_string(i + 1) + ". " + track.title;
        if (!track.artist.empty()) {
            text += " - " + track.artist;
        }
    }
    return text;
}

enum class SettleKind { kGeneric, kSearch };

void PublishSettledText(const std::string& text) {
    ESP_LOGI(kTag, "音乐工具结果: %s", text.c_str());
#ifdef ESP_PLATFORM
    Application::GetInstance().Schedule(
        [text]() { Board::GetInstance().GetDisplay()->SetChatMessage("assistant", text.c_str()); });
#endif
}

/* 由 MusicApp 工作线程在任务到达终态时直接回调，不再额外创建 detached 线程。 */
void SettleAsync(SettleKind kind) {
    auto& app = music::MusicApp::Get();
    app.SetSettleCallback(PublishSettledText);
    app.RequestSettleNotice(kind == SettleKind::kSearch);
}

}  // namespace

void RegisterMusicTools(Registry& registry) {
    /* 直链播放工具（仅接收 http/https 音频直链，绝不抢占云端音乐 MCP 的搜歌功能） */
    registry.Add(Tool{
        "self.music.play_url",
        "在设备本地扬声器上直接播放音频直链 URL（仅接收 http/https 直链，不支持按歌名搜索）。"
        "当用户要听歌时，请先调用云端音乐 MCP（如 get_play_url 或 play_song）获取真实音频直链，"
        "再调用本工具传入 url、title 和 artist 在设备端流畅播放并显示歌名/进度。"
        "若要重播设备当前列表中的第 N 首，可省略 url 只传 index（从 1 开始）。",
        {StringParam("url", false, 1024), StringParam("title", false, 120),
         StringParam("artist", false, 80), IntParam("duration_s", 0, 7200, false, 0),
         IntParam("index", 0, 20, false, 0)},
        [](const Args& args) -> Result {
            auto& app = M();
            const std::string url = args.Str("url");
            if (!url.empty()) {
                const std::string title = args.Str("title");
                const std::string artist = args.Str("artist");
                const int duration_s = args.Int("duration_s", 0);
                if (!app.PlayUrl(url, title, artist, duration_s)) {
                    return Result::Error("音频地址无效，需要完整的 http:// 或 https:// 播放直链。");
                }
                FocusMusicPage();
                SettleAsync(SettleKind::kGeneric);
                std::string label = title.empty() ? "歌曲" : title;
                if (!artist.empty()) {
                    label += " - " + artist;
                }
                return Result::Ok("已开始在设备端播放「" + label +
                                  "」，可随时说暂停、继续或调整音量。");
            }

            const int index = args.Int("index", 0);
            if (index > 0) {
                if (!app.PlayIndex(index - 1)) {
                    return Result::Error("序号超出当前播放列表范围。");
                }
                FocusMusicPage();
                SettleAsync(SettleKind::kGeneric);
                return Result::Ok("正在播放列表第 " + std::to_string(index) + " 首。");
            }

            return Result::Error(
                "本工具不支持按歌名搜索。请先调用云端音乐 MCP（get_play_url）获取歌曲的 "
                "http/https 直链，再将 url、title、artist 传给 self.music.play_url。");
        }});

    registry.Add(
        Tool{"self.music.control",
             "音乐播放控制。action：play（继续/开始）、pause、resume、stop、next、previous。",
             {StringParam("action", true, 16)},
             [](const Args& args) -> Result {
                 const std::string action = args.Str("action");
                 auto& app = M();
                 if (action == "play" || action == "resume") {
                     if (app.status() == music::Status::kPaused) {
                         app.Resume();
                     } else {
                         app.Toggle();
                     }
                     FocusMusicPage();
                     return Result::Ok(app.status_text());
                 }
                 if (action == "pause") {
                     app.Pause();
                     return Result::Ok(app.status_text());
                 }
                 if (action == "stop") {
                     app.Stop();
                     return Result::Ok("音乐已停止。");
                 }
                 if (action == "next") {
                     app.Next();
                     FocusMusicPage();
                     return Result::Ok(app.status_text());
                 }
                 if (action == "previous") {
                     app.Previous();
                     FocusMusicPage();
                     return Result::Ok(app.status_text());
                 }
                 return Result::Error("不支持的 action：" + action +
                                      "（play/pause/resume/stop/next/previous）");
             }});

    /* 原 status / list / list_candidates / get_volume 合并 */
    registry.Add(Tool{
        "self.music.info",
        "查询音乐信息。what：status（播放状态、进度、音量）、list（当前曲目列表）、"
        "candidates（待确认的同名候选）、volume（当前音量）。",
        {StringParam("what", false, 16, "status")},
        [](const Args& args) -> Result {
            auto& app = M();
            const std::string what = args.Str("what", "status");
            if (what == "list" || what == "曲目列表") {
                return Result::Ok(ListText(app.tracks(), 5));
            }
            if (what == "candidates" || what == "候选") {
                if (!app.NeedConfirm()) {
                    return Result::Error("当前没有待确认的同名歌曲。");
                }
                return Result::Ok(ListText(app.candidates(), 5));
            }
            if (what == "volume" || what == "音量") {
                return Result::Ok("当前音量 " + std::to_string(app.Volume()) + "%");
            }
            if (what == "status" || what == "状态") {
                std::string text = app.status_text();
                if (app.duration_ms() > 0) {
                    text += "（" + music::MusicApp::FormatTime(app.position_ms()) + " / " +
                            music::MusicApp::FormatTime(app.duration_ms()) + "）";
                }
                text += "，音量 " + std::to_string(app.Volume()) + "%";
                return Result::Ok(text);
            }
            return Result::Error("不支持的 what：" + what + "（status/list/candidates/volume）");
        }});

    /* 音量调节（云端 MCP 直链模式不再需要配置固定局域网服务器地址） */
    registry.Add(Tool{"self.music.config",
                      "设置设备音乐播放音量。action 填 volume，value 填 0-100 的整数。",
                      {StringParam("action", true, 16), StringParam("value", true, 128)},
                      [](const Args& args) -> Result {
                          const std::string action = args.Str("action");
                          const std::string value = args.Str("value");
                          auto& app = M();
                          if (action == "volume" || action == "音量") {
                              char* end = nullptr;
                              const long parsed = std::strtol(value.c_str(), &end, 10);
                              if (end == value.c_str() || *end != '\0' || parsed < 0 ||
                                  parsed > 100) {
                                  return Result::Error("volume 需要 0 到 100 的整数。");
                              }
                              app.SetVolume(static_cast<int>(parsed));
                              return Result::Ok("音量已设为 " + std::to_string(app.Volume()) + "%");
                          }
                          return Result::Error("不支持的 action：" + action + "（仅支持 volume）");
                      }});
}

}  // namespace mcp
