/* 汉字学习语音工具（self.hanzi.*）—— 纯实时在线笔顺 + 百度汉语实时字典，无内置字库。 */
#include "hanzi_mcp.h"

#include <string>

#include <esp_log.h>
#ifdef ESP_PLATFORM
#include <esp_lvgl_port.h>
#include <lvgl.h>
#endif

#include "hanzi_dict.h"
#include "hanzi_lesson.h"
#include "ui_manager.h"

namespace mcp {
namespace {

constexpr const char* kTag = "HanziMcp";

hanzi::Lesson& L() {
    auto& lesson = hanzi::Lesson::Get();
    lesson.Initialize();
    return lesson;
}

void FocusHanziPage() {
    auto& ui = UiManager::GetInstance();
    if (!ui.IsInitialized() || ui.CurrentPageId() == "hanzi") {
        return;
    }
#ifdef ESP_PLATFORM
    /* 通过 lv_async_call 把首次建页（含 212×212 画布分配与定时器创建）投递到 LVGL 主任务，
     * 避免在 mcp_async 后台工作线程栈上直接创建大量 LVGL 控件。 */
    if (lvgl_port_lock(1000)) {
        lv_async_call(
            [](void*) {
                auto& mgr = UiManager::GetInstance();
                if (mgr.IsInitialized() && mgr.CurrentPageId() != "hanzi") {
                    mgr.ShowPage("hanzi", true);
                }
            },
            nullptr);
        lvgl_port_unlock();
    }
#else
    ui.ShowPage("hanzi", true);
#endif
}

/* 串行 HTTPS 通道下在 mcp_async 后台任务中耐心等待笔顺与字典就绪（绝不阻塞主事件循环）。 */
bool WaitGlyphAndDict(hanzi::Lesson& lesson, char32_t code, int glyph_timeout_ms = 9000,
                      int dict_extra_ms = 4000) {
    int elapsed = 0;
    bool glyph_done = false;
    int dict_wait_after_glyph = 0;
    while (elapsed < glyph_timeout_ms) {
        lesson.RefreshOnline();
        const bool have_glyph = (lesson.Current() == code && lesson.GlyphSnapshot() != nullptr);
        const bool have_dict = (lesson.Current() == code && lesson.DictInfoSnapshot() != nullptr);
        const auto gs = hanzi::GetFetchState(code);
        const auto ds = hanzi::GetDictFetchState(code);

        if (have_glyph) {
            glyph_done = true;
            if (have_dict || ds == hanzi::DictFetchState::kFailed ||
                dict_wait_after_glyph >= dict_extra_ms) {
                return true;
            }
            dict_wait_after_glyph += 100;
        } else if (gs == hanzi::FetchState::kFailed) {
            return false;
        }
        SleepMs(100);
        elapsed += 100;
    }
    lesson.RefreshOnline();
    return glyph_done || (lesson.Current() == code && lesson.GlyphSnapshot() != nullptr);
}

bool WaitDict(hanzi::Lesson& lesson, char32_t code, int timeout_ms = 10000) {
    for (int elapsed = 0; elapsed < timeout_ms; elapsed += 100) {
        lesson.RefreshOnline();
        if (lesson.Current() == code && lesson.DictInfoSnapshot() != nullptr) {
            return true;
        }
        if (hanzi::GetDictFetchState(code) == hanzi::DictFetchState::kFailed) {
            return false;
        }
        SleepMs(100);
    }
    lesson.RefreshOnline();
    return lesson.Current() == code && lesson.DictInfoSnapshot() != nullptr;
}

bool ParseMode(const std::string& text, hanzi::Mode& mode) {
    if (text.empty() || text == "笔顺" || text == "演示" || text == "order") {
        mode = hanzi::Mode::kOrder;
    } else if (text == "描红" || text == "练习" || text == "跟写" || text == "trace") {
        mode = hanzi::Mode::kTrace;
    } else if (text == "写字" || text == "书写" || text == "自由写" || text == "自己写" ||
               text == "write") {
        mode = hanzi::Mode::kWrite;
    } else if (text == "字典" || text == "释义" || text == "dict") {
        mode = hanzi::Mode::kDict;
    } else {
        return false;
    }
    return true;
}

}  // namespace

void RegisterHanziTools(Registry& registry) {
    /* ---------- 汉字教学（核心入口：实时笔顺 + 实时字典） ---------- */
    registry.Add(
        Tool{"self.hanzi.teach",
             "打开学写字页面，实时在线获取任意汉字的笔顺动画与真实汉语字典数据，并开始教学。"
             "当用户说「教我写X字」「X字怎么写」「我想学X字」「换写X字」时调用。"
             "character 必填，传单个汉字。",
             {StringParam("character", true, 12)},
             [](const Args& args) -> Result {
                 auto& l = L();
                 const std::string text = args.Str("character");
                 const char32_t code = hanzi::FromUtf8(text);
                 if (!hanzi::IsCjkHanzi(code)) {
                     return Result::Error("请告诉我一个具体汉字，例如「永」或「曦」。");
                 }
                 l.Select(code);
                 l.SetMode(hanzi::Mode::kOrder);
                 l.RequestAutoPlay();
                 FocusHanziPage();

                 if (!WaitGlyphAndDict(l, code, 9000, 4000)) {
                     if (hanzi::GetFetchState(code) == hanzi::FetchState::kFetching) {
                         return Result::Ok("正在实时获取「" + hanzi::ToUtf8(code) +
                                           "」的笔顺和字典数据，稍后会自动开始演示。");
                     }
                     return Result::Error("「" + hanzi::ToUtf8(code) +
                                          "」实时获取笔顺失败，请检查网络后再试。");
                 }
                 l.PlayAll();
                 return Result::Ok(l.TeachText());
             },
             /* run_async = */ true});

    /* ---------- 笔顺动画、调速与清空控制 ---------- */
    registry.Add(Tool{
        "self.hanzi.play",
        "控制学写字页面的笔顺演示与画板。action："
        "play（播放笔顺，可传 character 指定新字）、pause（暂停）、resume（继续）、"
        "replay（从头重播）、next（下一笔）、prev（上一笔）、"
        "slower（0.5倍慢速）、faster（2倍快速）、normal（1倍正常）、clear（清空重写）。",
        {StringParam("action", false, 16, "play"), StringParam("character", false, 12)},
        [](const Args& args) -> Result {
            auto& l = L();
            const std::string action = args.Str("action", "play");
            const std::string character = args.Str("character");
            if (!character.empty()) {
                const char32_t code = hanzi::FromUtf8(character);
                if (!hanzi::IsCjkHanzi(code)) {
                    return Result::Error("请传入一个有效汉字。");
                }
                l.Select(code);
                FocusHanziPage();
                if (!WaitGlyphAndDict(l, code, 9000, 3000)) {
                    return Result::Error("「" + hanzi::ToUtf8(code) +
                                         "」在线获取笔顺失败，请检查网络。");
                }
            }
            if (l.Current() == 0) {
                return Result::Error("当前还没有选字，请先告诉我你想学写哪个汉字。");
            }
            if (action == "clear" || action == "清空" || action == "重写") {
                FocusHanziPage();
                l.ClearInk();
                return Result::Ok("已清空画板，可以重新写「" + hanzi::ToUtf8(l.Current()) + "」。");
            }
            if (action == "slower" || action == "慢一点" || action == "慢") {
                FocusHanziPage();
                l.SetSpeedPercent(50);
                return Result::Ok("已调慢到 0.5 倍速。");
            }
            if (action == "faster" || action == "快一点" || action == "快") {
                FocusHanziPage();
                l.SetSpeedPercent(200);
                return Result::Ok("已加快到 2 倍速。");
            }
            if (action == "normal" || action == "正常") {
                FocusHanziPage();
                l.SetSpeedPercent(100);
                return Result::Ok("已恢复 1 倍正常速度。");
            }
            if (action == "play" || action == "replay" || action == "重播" ||
                action == "再看一遍") {
                FocusHanziPage();
                l.SetMode(hanzi::Mode::kOrder);
                l.PlayAll();
                return Result::Ok("开始演示「" + hanzi::ToUtf8(l.Current()) + "」的笔顺，" +
                                  l.StrokeText() + "。");
            }
            if (action == "pause" || action == "暂停") {
                l.Pause();
                return Result::Ok("已暂停在" + l.StrokeText() + "。");
            }
            if (action == "resume" || action == "继续") {
                l.Resume();
                return Result::Ok("继续演示。");
            }
            if (action == "next" || action == "下一笔") {
                FocusHanziPage();
                l.SetMode(hanzi::Mode::kOrder);
                l.NextStroke();
                return Result::Ok(l.StrokeText());
            }
            if (action == "prev" || action == "previous" || action == "上一笔") {
                FocusHanziPage();
                l.SetMode(hanzi::Mode::kOrder);
                l.PrevStroke();
                return Result::Ok(l.StrokeText());
            }
            return Result::Error(
                "不支持的 action：" + action +
                "（play/pause/resume/replay/next/prev/slower/faster/normal/clear）");
        },
        /* run_async = */ true});

    /* ---------- 模式切换 ---------- */
    registry.Add(
        Tool{"self.hanzi.set_mode",
             "切换学写字模式：笔顺（动画演示）/描红（跟着红点逐笔写）/写字（米字格自由手写）/"
             "字典（查看真实汉语字典）。",
             {StringParam("mode", true, 16)},
             [](const Args& args) -> Result {
                 auto& l = L();
                 hanzi::Mode mode = hanzi::Mode::kOrder;
                 const std::string text = args.Str("mode");
                 if (!ParseMode(text, mode)) {
                     return Result::Error("模式只能是 笔顺/描红/写字/字典。");
                 }
                 if (l.Current() == 0 && mode != hanzi::Mode::kWrite) {
                     return Result::Error("当前还没有选字，请先告诉我你想学写哪个汉字。");
                 }
                 FocusHanziPage();
                 l.SetMode(mode);
                 if (mode == hanzi::Mode::kTrace) {
                     return Result::Ok("已切换到描红模式，请从屏幕红点起笔跟着写第 1 笔。");
                 }
                 if (mode == hanzi::Mode::kWrite) {
                     if (l.Current() == 0) {
                         return Result::Ok("已打开自由写字画板，可以直接在米字格上随意写字。");
                     }
                     return Result::Ok("已切换到自由写字模式，可以直接在米字格上随意练习写「" +
                                       hanzi::ToUtf8(l.Current()) + "」。");
                 }
                 if (mode == hanzi::Mode::kOrder) {
                     l.PlayAll();
                     return Result::Ok("已切换到笔顺演示模式，开始播放。");
                 }
                 l.EnsureCurrentFetched();
                 return Result::Ok("已切换到汉字字典页面，上下滑动可查看完整释义与例句。");
             }});

    /* ---------- 真实在线字典查询（百度汉语，绝不编造） ---------- */
    registry.Add(Tool{
        "self.hanzi.query",
        "实时查询真实汉语字典（百度汉语），返回读音、部首、笔画、结构、书写要点、释义、组词与例句，"
        "并自动切到屏幕「字典」卡片显示。character 省略时查当前屏幕上的字；"
        "field 可选 info/meaning/words/sentences/all。",
        {StringParam("character", false, 12), StringParam("field", false, 16, "all")},
        [](const Args& args) -> Result {
            auto& l = L();
            const std::string ch_arg = args.Str("character");
            char32_t code = l.Current();
            if (!ch_arg.empty()) {
                const char32_t parsed = hanzi::FromUtf8(ch_arg);
                if (!hanzi::IsCjkHanzi(parsed)) {
                    return Result::Error("请传入一个有效汉字。");
                }
                code = parsed;
                l.Select(code);
            }
            if (code == 0) {
                return Result::Error("请告诉我你要查哪个汉字。");
            }
            FocusHanziPage();
            l.SetMode(hanzi::Mode::kDict);
            l.EnsureCurrentFetched();
            if (!WaitDict(l, code, 10000)) {
                return Result::Error("实时获取「" + hanzi::ToUtf8(code) +
                                     "」的在线字典失败，请检查网络连接后再试。");
            }
            const auto info = l.DictInfoSnapshot();
            if (info == nullptr) {
                return Result::Error("暂未查到「" + hanzi::ToUtf8(code) + "」的字典条目。");
            }
            const std::string field = args.Str("field", "all");
            if (field == "words" || field == "组词") {
                const std::string w = hanzi::WordsSummary(*info);
                return Result::Ok(w.empty() ? "字典中暂未收录该字常用组词。" : w);
            }
            if (field == "sentences" || field == "例句") {
                const std::string s = hanzi::SentencesSummary(*info);
                return Result::Ok(s.empty() ? "字典中暂未收录该字例句。" : s);
            }
            std::string out = hanzi::DictSummary(*info);
            if (field == "all" || field == "全部" || field == "meaning" || field == "释义") {
                const std::string w = hanzi::WordsSummary(*info);
                if (!w.empty()) {
                    out += "\n" + w;
                }
                if (!info->tips.empty()) {
                    out += "\n书写要点：" + info->tips[0];
                }
                const std::string s = hanzi::SentencesSummary(*info);
                if (!s.empty()) {
                    out += "\n" + s;
                }
            }
            return Result::Ok(out);
        },
        /* run_async = */ true});

    /* ---------- 在线缓存管理 ---------- */
    registry.Add(Tool{
        "self.hanzi.online",
        "在线笔顺与字典缓存管理。action：status（查询当前字实时获取状态）、clear（清空内存缓存）。",
        {StringParam("action", false, 16, "status")},
        [](const Args& args) -> Result {
            auto& l = L();
            const std::string action = args.Str("action", "status");
            if (action == "clear" || action == "清除") {
                hanzi::ClearOnlineCache();
                hanzi::ClearDynamicDict();
                return Result::Ok("已清空实时笔顺与字典内存缓存。");
            }
            const char32_t code = l.Current();
            if (code == 0) {
                return Result::Ok("当前尚未选择汉字，请说「教我写某个字」。");
            }
            const std::string ch = hanzi::ToUtf8(code);
            std::string msg = "「" + ch + "」笔顺：";
            switch (hanzi::GetFetchState(code)) {
                case hanzi::FetchState::kReady:
                    msg += "已就绪；字典：";
                    break;
                case hanzi::FetchState::kFetching:
                    msg += "获取中；字典：";
                    break;
                case hanzi::FetchState::kFailed:
                    msg += "失败；字典：";
                    break;
                default:
                    msg += "未请求；字典：";
                    break;
            }
            switch (hanzi::GetDictFetchState(code)) {
                case hanzi::DictFetchState::kReady:
                    msg += "已就绪。";
                    break;
                case hanzi::DictFetchState::kFetching:
                    msg += "获取中。";
                    break;
                case hanzi::DictFetchState::kFailed:
                    msg += "失败。";
                    break;
                default:
                    msg += "未请求。";
                    break;
            }
            return Result::Ok(msg);
        }});

    ESP_LOGI(kTag, "Hanzi MCP tools registered (pure realtime strokes + Baidu Hanyu dict)");
}

}  // namespace mcp
