/* 灵感盲盒语音工具（self.idea_box）。固件与 PC 模拟器共用同一份定义。 */
#include <algorithm>
#include <string>

#ifdef ESP_PLATFORM
#include <esp_lvgl_port.h>
#include <lvgl.h>
#endif

#include "ideabox_app.h"
#include "mcp_tools.h"
#include "ui_manager.h"

namespace mcp {
namespace {

ideabox::IdeaBoxApp& Box() { return ideabox::IdeaBoxApp::GetInstance(); }

void FocusIdeaBoxPage() {
    auto& ui = UiManager::GetInstance();
    if (!ui.IsInitialized() || ui.CurrentPageId() == "ideabox") {
        return;
    }
#ifdef ESP_PLATFORM
    if (lvgl_port_lock(1000)) {
        lv_async_call(
            [](void*) {
                auto& mgr = UiManager::GetInstance();
                if (mgr.IsInitialized() && mgr.CurrentPageId() != "ideabox") {
                    mgr.ShowPage("ideabox", true);
                }
            },
            nullptr);
        lvgl_port_unlock();
    }
#else
    ui.ShowPage("ideabox", true);
#endif
}

/* 按屏幕当前所处阶段返回最自然、不啰嗦的儿童语音引导话术 */
std::string FormatForCurrentStage(const ideabox::Activity& a, ideabox::Stage stage) {
    if (stage == ideabox::Stage::kRecommend) {
        std::string out = "【当前屏幕：灵感盲盒推荐首页】\n活动名称：「" + std::string(a.title) +
                          "」（预计 " + std::to_string(a.duration_min) + " 分钟，" +
                          ideabox::IdeaBoxApp::SceneName(a.scene) + "，" +
                          ideabox::IdeaBoxApp::StyleName(a.style) + "）。\n一句介绍：" + a.summary;
        if (a.needs_parent) {
            out += "\n提示：这个活动需要爸爸妈妈一起陪着玩。";
        }
        out +=
            "\n【自然互动要求】请用活泼温暖、像好朋友一样的口吻（2~3 句简短的话），"
            "开心地给小朋友介绍刚抽到的「" +
            std::string(a.title) +
            "」有多好玩，然后自然地问小朋友：想点「开始挑战」、换一个，还是让小智陪你玩？"
            "注意：不要把材料清单和全部步骤一口气全念出来！";
        return out;
    }

    if (stage == ideabox::Stage::kChallenge) {
        const int total = std::max(1, a.step_count);
        const int idx = std::clamp(Box().ChallengeStep(), 0, total - 1);
        const char* step_text = (idx < a.step_count && a.steps[idx] != nullptr) ? a.steps[idx] : "";
        std::string out = "【当前屏幕：分步挑战 · 第 " + std::to_string(idx + 1) + "/" +
                          std::to_string(total) + " 步】\n活动：「" + std::string(a.title) +
                          "」。\n本步内容：" + std::string(step_text);
        if (idx == 0) {
            out += "\n准备材料：" + std::string(a.materials) + "。";
            if (a.needs_parent) {
                out += "需要家长陪伴。";
            }
            if (a.safety_note != nullptr && a.safety_note[0] != '\0') {
                out += "安全提醒：" + std::string(a.safety_note);
            }
            out +=
                "\n【自然互动要求】现在刚开始挑战！用亲切轻快的语气先一句话带过需要的材料和"
                "安全提醒，再清晰有趣地讲出第 1 步怎么玩，最后告诉小朋友做好了可以说「下一步」"
                "或点屏幕上的「下一步」。只讲这一步，不要剧透后面步骤！";
        } else {
            out +=
                "\n【自然互动要求】先开心地夸奖小朋友完成了上一步，再用简短清晰的童趣语气讲出"
                "第 " +
                std::to_string(idx + 1) + " 步怎么操作，鼓励小朋友动手试试。";
            if (idx + 1 == total) {
                out += "这是最后一步，做好了就可以说「我完成了」！";
            } else {
                out += "做好了可以说「下一步」哦！";
            }
        }
        return out;
    }

    if (stage == ideabox::Stage::kPlay) {
        std::string out = "【当前屏幕：小智陪我玩互动模式】\n活动：「" + std::string(a.title) +
                          "」（" + a.summary + "）。";
        if (a.ai_play_guide != nullptr && a.ai_play_guide[0] != '\0') {
            out += "\n陪玩玩法：" + std::string(a.ai_play_guide);
        }
        out +=
            "\n【自然互动要求】立刻和小朋友开启轻松好玩的多轮语音互动（猜谜/故事接龙/脑筋急转弯/"
            "记忆挑战/问答等）！每次只说 1~2 句简短的话或只出 1 道题，然后停下来温柔等小朋友回答。";
        return out;
    }

    /* kCelebrate */
    const auto stats = Box().GetStats();
    std::string praise = Box().LastPraise();
    if (praise.empty()) {
        praise = "完成得真棒，为你鼓掌！";
    }
    return "【当前屏幕：挑战完成庆祝页】\n小朋友刚刚完成了「" + std::string(a.title) +
           "」（今天已完成 " + std::to_string(stats.today_completed) + " 次）。\n鼓励参考：" +
           praise +
           "\n【自然互动要求】用超级开心、真诚温暖的语气大力夸奖小朋友（绝不提积分或排名），"
           "再自然问一句：想「再玩一次」还是「换个挑战」呀？";
}

ideabox::Scene ParseScene(const std::string& s) {
    if (s == "indoor" || s == "室内") {
        return ideabox::Scene::kIndoor;
    }
    if (s == "outdoor" || s == "户外") {
        return ideabox::Scene::kOutdoor;
    }
    return ideabox::Scene::kAny;
}

ideabox::Players ParsePlayers(const std::string& s) {
    if (s == "solo" || s == "独自" || s == "自己") {
        return ideabox::Players::kSolo;
    }
    if (s == "parent" || s == "parent_child" || s == "亲子" || s == "家长") {
        return ideabox::Players::kParentChild;
    }
    return ideabox::Players::kAny;
}

ideabox::Style ParseStyle(const std::string& s) {
    if (s == "quiet" || s == "安静") {
        return ideabox::Style::kQuiet;
    }
    if (s == "active" || s == "sport" || s == "运动") {
        return ideabox::Style::kActive;
    }
    if (s == "brain" || s == "动脑") {
        return ideabox::Style::kBrain;
    }
    if (s == "hands" || s == "hands_on" || s == "动手") {
        return ideabox::Style::kHandsOn;
    }
    return ideabox::Style::kAny;
}

}  // namespace

void RegisterIdeaBoxTools(Registry& registry) {
    registry.Add(Tool{
        "self.idea_box",
        "儿童灵感盲盒语音交互与分步引导工具。"
        "关键触发规则（必须立刻调用本工具，绝不要自己瞎编活动）："
        "1) 收到「介绍灵感盲盒」「打开灵感盲盒」「讲解当前步骤」「讲解这一步」「挑战完成了」时，"
        "立刻调用 action=current 获取屏幕当前真实活动与阶段，并按返回的互动要求自然说话；"
        "2) 收到「小智陪我玩」「陪我玩」时调用 action=play；"
        "3) 孩子说「换一个」「再来一个」「不知道玩什么」「推荐一个游戏」时调用 action=recommend；"
        "4) 孩子说「开始挑战」调用 action=start_challenge；说「下一步」「好了」调用 "
        "action=next_step；说「上一步」调用 action=prev_step；说「我完成了」「做完了」调用 "
        "action=complete；查看记录调用 action=stats。",
        {StringParam("action", false, 20, "current"), IntParam("duration", 0, 30, false, 0),
         StringParam("scene", false, 16, ""), StringParam("players", false, 16, ""),
         StringParam("style", false, 16, "")},
        [](const Args& args) -> Result {
            Box().Initialize();
            const std::string action = args.Str("action", "current");

            if (action == "current" || action == "intro" || action == "介绍" || action == "step" ||
                action == "explain") {
                const auto& act = Box().Current();
                return Result::Ok(FormatForCurrentStage(act, Box().CurrentStage()));
            }

            if (action == "start_challenge" || action == "start" || action == "开始挑战") {
                Box().Current();
                Box().StartChallenge();
                FocusIdeaBoxPage();
                return Result::Ok(
                    FormatForCurrentStage(Box().Current(), ideabox::Stage::kChallenge));
            }

            if (action == "next_step" || action == "next" || action == "下一步") {
                const auto& act = Box().Current();
                if (Box().CurrentStage() != ideabox::Stage::kChallenge) {
                    Box().StartChallenge();
                } else if (Box().ChallengeStep() + 1 >= act.step_count) {
                    Box().MarkCurrentCompleted();
                    FocusIdeaBoxPage();
                    return Result::Ok(
                        FormatForCurrentStage(Box().Current(), ideabox::Stage::kCelebrate));
                } else {
                    Box().NextStep();
                }
                FocusIdeaBoxPage();
                return Result::Ok(
                    FormatForCurrentStage(Box().Current(), ideabox::Stage::kChallenge));
            }

            if (action == "prev_step" || action == "prev" || action == "上一步") {
                Box().Current();
                Box().PrevStep();
                FocusIdeaBoxPage();
                return Result::Ok(
                    FormatForCurrentStage(Box().Current(), ideabox::Stage::kChallenge));
            }

            if (action == "play" || action == "陪我玩") {
                Box().Current();
                Box().EnterPlay();
                FocusIdeaBoxPage();
                return Result::Ok(FormatForCurrentStage(Box().Current(), ideabox::Stage::kPlay));
            }

            if (action == "complete" || action == "done" || action == "完成了") {
                Box().Current();
                Box().MarkCurrentCompleted();
                FocusIdeaBoxPage();
                return Result::Ok(
                    FormatForCurrentStage(Box().Current(), ideabox::Stage::kCelebrate));
            }

            if (action == "stats" || action == "记录") {
                const auto stats = Box().GetStats();
                std::string text = "今天已完成 " + std::to_string(stats.today_completed) +
                                   " 个灵感活动，累计完成 " +
                                   std::to_string(stats.total_completed) + " 次。";
                if (!stats.recent.empty()) {
                    text += "最近玩过：";
                    for (size_t i = 0; i < stats.recent.size() && i < 4; ++i) {
                        if (i > 0) {
                            text += "、";
                        }
                        text += stats.recent[i].title;
                    }
                    text += "。";
                }
                return Result::Ok(text);
            }

            /* recommend / 换一个 / 再来一个 */
            const int dur = args.Int("duration", 0);
            const std::string sc = args.Str("scene");
            const std::string pl = args.Str("players");
            const std::string st = args.Str("style");
            if (dur > 0 || !sc.empty() || !pl.empty() || !st.empty()) {
                ideabox::Filter f;
                if (dur == 5 || dur == 10 || dur == 15 || dur == 30) {
                    f.duration_min = dur;
                }
                f.scene = ParseScene(sc);
                f.players = ParsePlayers(pl);
                f.style = ParseStyle(st);
                Box().SetFilter(f);
                FocusIdeaBoxPage();
                return Result::Ok(
                    FormatForCurrentStage(Box().Current(), ideabox::Stage::kRecommend));
            }
            bool fell_back = false;
            const auto& act = Box().RecommendNext(&fell_back);
            FocusIdeaBoxPage();
            std::string prefix =
                fell_back ? "按条件没找到完全匹配的，已为你放宽范围抽了新活动：\n" : "";
            return Result::Ok(prefix + FormatForCurrentStage(act, ideabox::Stage::kRecommend));
        }});
}

}  // namespace mcp
