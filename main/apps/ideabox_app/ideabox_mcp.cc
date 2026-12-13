/* 灵感盲盒语音工具（self.idea_box）。固件与 PC 模拟器共用同一份定义。 */
#include <string>

#include "ideabox_app.h"
#include "mcp_tools.h"

namespace mcp {
namespace {

ideabox::IdeaBoxApp& Box() { return ideabox::IdeaBoxApp::GetInstance(); }

std::string FormatActivityForVoice(const ideabox::Activity& a, bool include_play_guide) {
    std::string out = "活动「" + std::string(a.title) + "」（" +
                      ideabox::IdeaBoxApp::CategoryName(a.category) + "，预计 " +
                      std::to_string(a.duration_min) + " 分钟，" +
                      ideabox::IdeaBoxApp::SceneName(a.scene) + "，" +
                      ideabox::IdeaBoxApp::PlayersName(a.players) + "，难度：" + a.difficulty +
                      "）。介绍：" + a.summary + "。材料：" + a.materials + "。";
    if (a.needs_parent) {
        out += "【需家长陪伴参与】。";
    }
    if (a.safety_note != nullptr && a.safety_note[0] != '\0') {
        out += "安全提示：" + std::string(a.safety_note);
    }
    if (Box().InChallenge() && a.step_count > 0) {
        const int idx = std::min(std::max(0, Box().ChallengeStep()), a.step_count - 1);
        out += "【当前正在挑战第 " + std::to_string(idx + 1) + "/" + std::to_string(a.step_count) +
               " 步】" + std::string(a.steps[idx]) + " ";
    }
    out += "步骤：";
    for (int i = 0; i < a.step_count; ++i) {
        out += std::to_string(i + 1) + "." + a.steps[i] + " ";
    }
    if (include_play_guide && a.ai_play_guide != nullptr && a.ai_play_guide[0] != '\0') {
        out += "\n【连续陪玩指令】" + std::string(a.ai_play_guide) +
               " 请不要只说一句话，立刻进入第一轮互动并等待孩子回答！";
    }
    return out;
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
        "儿童灵感盲盒与互动陪玩工具。孩子说「不知道玩什么」「推荐一个游戏」「再来一个」「小智陪我玩"
        "」「讲解这一步」时调用。"
        "重要：收到「小智陪我玩」事件时，必须立刻调用本工具（action="
        "play）获取当前活动与陪玩指令，并和孩子展开多轮连续互动（猜谜/故事接龙/脑筋急转弯/问答/"
        "反应挑战等），每次只说一题简短的话并等孩子回答；收到「讲解这一步」时，调用 action=play "
        "用小朋友听得懂的简短语气讲解当前步骤并鼓励孩子。"
        "action：recommend（按可选条件推荐新活动）、play（获取当前活动并开始连续陪玩）、complete（"
        "记录完成并鼓励孩子）、stats（查看完成记录）。",
        {StringParam("action", false, 16, "recommend"), IntParam("duration", 0, 30, false, 0),
         StringParam("scene", false, 16, ""), StringParam("players", false, 16, ""),
         StringParam("style", false, 16, "")},
        [](const Args& args) -> Result {
            Box().Initialize();
            const std::string action = args.Str("action", "recommend");

            if (action == "play" || action == "current" || action == "陪我玩") {
                return Result::Ok(FormatActivityForVoice(Box().Current(), true));
            }

            if (action == "complete" || action == "done" || action == "完成了") {
                const std::string title = Box().Current().title;
                const std::string msg = Box().MarkCurrentCompleted();
                const auto stats = Box().GetStats();
                return Result::Ok("已记录完成「" + title + "」（今天已完成 " +
                                  std::to_string(stats.today_completed) + " 次，累计 " +
                                  std::to_string(stats.total_completed) +
                                  " 次）。请温柔鼓励孩子：" + msg);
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

            /* recommend / next / 再来一个 */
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
                return Result::Ok(FormatActivityForVoice(Box().Current(), true));
            }
            bool fell_back = false;
            const auto& act = Box().RecommendNext(&fell_back);
            std::string prefix = fell_back ? "按条件没找到完全匹配的，已为你放宽条件推荐：" : "";
            return Result::Ok(prefix + FormatActivityForVoice(act, true));
        }});
}

}  // namespace mcp
