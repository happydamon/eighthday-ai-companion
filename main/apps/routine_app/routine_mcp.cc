/* 日常提醒语音工具（self.routine）。固件与 PC 模拟器共用同一份定义。 */
#include <cstdio>
#include <string>

#ifdef ESP_PLATFORM
#include <esp_lvgl_port.h>
#include <lvgl.h>
#endif

#include "mcp_tools.h"
#include "routine_app.h"
#include "ui_manager.h"

namespace mcp {
namespace {

routine::RoutineApp& R() { return routine::RoutineApp::GetInstance(); }

void FocusRoutinePage() {
    auto& ui = UiManager::GetInstance();
    if (!ui.IsInitialized() || ui.CurrentPageId() == "routine") {
        return;
    }
#ifdef ESP_PLATFORM
    if (lvgl_port_lock(1000)) {
        lv_async_call(
            [](void*) {
                auto& mgr = UiManager::GetInstance();
                if (mgr.IsInitialized() && mgr.CurrentPageId() != "routine") {
                    mgr.ShowPage("routine", true);
                }
            },
            nullptr);
        lvgl_port_unlock();
    }
#else
    ui.ShowPage("routine", true);
#endif
}

bool ParseClock(const std::string& text, int& hour, int& minute) {
    if (text.empty()) {
        return false;
    }
    int h = -1;
    int m = 0;
    if (std::sscanf(text.c_str(), "%d:%d", &h, &m) == 2 ||
        std::sscanf(text.c_str(), "%d点%d", &h, &m) == 2 ||
        std::sscanf(text.c_str(), "%d.%d", &h, &m) == 2) {
        if (h >= 0 && h <= 23 && m >= 0 && m <= 59) {
            hour = h;
            minute = m;
            return true;
        }
        return false;
    }
    if (std::sscanf(text.c_str(), "%d", &h) == 1 && h >= 0 && h <= 23) {
        hour = h;
        minute = 0;
        return true;
    }
    return false;
}

uint8_t ParseRepeatMask(const std::string& rep) {
    if (rep.empty() || rep == "daily" || rep == "每天") {
        return routine::kMaskDaily;
    }
    if (rep == "weekday" || rep == "工作日" || rep == "周一到周五") {
        return routine::kMaskWeekday;
    }
    if (rep == "weekend" || rep == "周末") {
        return routine::kMaskWeekend;
    }
    if (rep == "once" || rep == "单次" || rep == "明天" || rep == "一次") {
        return routine::kMaskOnce;
    }
    uint8_t mask = 0;
    if (rep.find("日") != std::string::npos || rep.find("天") != std::string::npos ||
        rep.find("sun") != std::string::npos) {
        mask |= (1u << 0);
    }
    if (rep.find("一") != std::string::npos || rep.find("mon") != std::string::npos) {
        mask |= (1u << 1);
    }
    if (rep.find("二") != std::string::npos || rep.find("tue") != std::string::npos) {
        mask |= (1u << 2);
    }
    if (rep.find("三") != std::string::npos || rep.find("wed") != std::string::npos) {
        mask |= (1u << 3);
    }
    if (rep.find("四") != std::string::npos || rep.find("thu") != std::string::npos) {
        mask |= (1u << 4);
    }
    if (rep.find("五") != std::string::npos || rep.find("fri") != std::string::npos) {
        mask |= (1u << 5);
    }
    if (rep.find("六") != std::string::npos || rep.find("sat") != std::string::npos) {
        mask |= (1u << 6);
    }
    return mask != 0 ? mask : routine::kMaskDaily;
}

std::string FormatTime(int h, int m) {
    char buf[8];
    std::snprintf(buf, sizeof(buf), "%02d:%02d", h, m);
    return buf;
}

}  // namespace

void RegisterRoutineTools(Registry& registry) {
    registry.Add(Tool{
        "self.routine",
        "儿童日常提醒、上学准备流程与喝水提醒管理工具（支持离线本地触发与断电持久化）。"
        "重要规则：1）创建提醒前若事项名(name)或时间(time)"
        "不明确，不要猜，请先反问用户确认后再调用；"
        "2）收到「日常提醒到了」事件时，立刻调用 action=status "
        "获取当前提醒详情，用温柔不催促的语气提醒孩子；"
        "3）收到「查看日常提醒」调用 action=list 简短温柔播报今日提醒与进度并问是否需要添加或打卡；"
        "收到「查看上学准备」调用 action=school 温柔播报当前上学准备步骤；"
        "收到「查看喝水提醒」调用 action=water 播报喝水提醒状态并温柔提醒喝水；"
        "4）action：add（创建提醒，需 name 和 24小时制 time，repeat 可选 "
        "daily/weekday/weekend/once/周几，advance_min 可选）、"
        "update（修改已有提醒）、remove（取消删除提醒，用 name）、list（查询全部日常提醒与进度）、"
        "status（查询正在触发的提醒）、respond（回应提醒：note 填 ack/snooze/done/skip）、"
        "water（设置喝水间隔 interval_min 或 note=drank 记录「喝好了」）、"
        "school（查询或推进上学准备步骤：note 可选 done/skip/snooze 推进当前步骤）。",
        {StringParam("action", true, 16), StringParam("name", false, 36, ""),
         StringParam("time", false, 16, ""), StringParam("repeat", false, 24, ""),
         IntParam("advance_min", 0, 30, false, 0), IntParam("interval_min", 0, 240, false, 0),
         StringParam("note", false, 24, "")},
        [](const Args& args) -> Result {
            R().Initialize();
            const std::string action = args.Str("action");

            if (action == "status" || action == "状态") {
                if (R().HasActivePrompt()) {
                    const auto p = R().CurrentPrompt();
                    std::string out = "【日常提醒正在提示】" + p.title + "（" + p.detail + "）。";
                    if (p.kind == routine::TriggerKind::kWater) {
                        out += "请用温柔轻松的语气提醒孩子喝口水，问问喝好了吗。";
                    } else {
                        out +=
                            "请用温柔鼓励的语气提醒孩子，不要催促，问问是「知道啦」「完成了」还是「"
                            "稍后提醒」。";
                    }
                    return Result::Ok(out);
                }
                return Result::Ok("当前没有正在弹出的日常提醒。");
            }

            if (action == "respond" || action == "回应") {
                const std::string n = args.Str("note");
                if (!R().HasActivePrompt()) {
                    return Result::Ok("当前没有待回应的日常提醒。");
                }
                if (n == "done" || n == "完成了" || n == "drank" || n == "喝好了") {
                    R().RespondDone();
                    return Result::Ok("太棒啦，已经记下完成啦！");
                }
                if (n == "snooze" || n == "稍后" || n == "稍后提醒") {
                    R().RespondSnooze(5);
                    return Result::Ok("好的，5 分钟后再温柔提醒你。");
                }
                if (n == "skip" || n == "跳过" || n == "今天跳过") {
                    R().RespondSkipToday();
                    return Result::Ok("好的，今天先跳过这一项。");
                }
                R().RespondAck();
                return Result::Ok("知道啦，已经收到。");
            }

            if (action == "add" || action == "添加" || action == "创建") {
                const std::string name = args.Str("name");
                const std::string time_str = args.Str("time");
                if (name.empty()) {
                    return Result::Error("事项名称还不明确，请先询问用户要提醒什么事情。");
                }
                int hour = 0;
                int minute = 0;
                if (!ParseClock(time_str, hour, minute)) {
                    return Result::Error(
                        "提醒时间还不明确（需要 24 小时制如 17:00），请先向用户确认具体时间。");
                }
                const uint8_t mask = ParseRepeatMask(args.Str("repeat"));
                const int adv = args.Int("advance_min", 0);
                const int rep_int = args.Int("interval_min", 0);
                const uint64_t id = R().AddItem(name, hour, minute, mask, adv, rep_int);
                if (id == 0) {
                    return Result::Error("创建失败：日常提醒数量已达上限（12 条）或参数无效。");
                }
                FocusRoutinePage();
                return Result::Ok("已真实保存日常提醒：「" + name + "」，时间 " +
                                  FormatTime(hour, minute) + "，重复：" +
                                  routine::RoutineApp::RepeatText(mask) + "。");
            }

            if (action == "update" || action == "修改") {
                const std::string name = args.Str("name");
                routine::RoutineItem target;
                if (!R().FindItemByName(name, target)) {
                    return Result::Error("没有找到名为「" + name +
                                         "」的日常提醒，请先查询已有列表。");
                }
                int hour = target.hour;
                int minute = target.minute;
                const std::string time_str = args.Str("time");
                if (!time_str.empty() && !ParseClock(time_str, hour, minute)) {
                    return Result::Error("新时间格式无效（应为 HH:MM，如 17:30）。");
                }
                const std::string rep = args.Str("repeat");
                const uint8_t mask = rep.empty() ? target.weekday_mask : ParseRepeatMask(rep);
                const int adv = args.Has("advance_min")
                                    ? args.Int("advance_min", target.advance_min)
                                    : target.advance_min;
                if (!R().UpdateItem(target.id, target.name, hour, minute, mask, adv,
                                    target.repeat_interval_min)) {
                    return Result::Error("修改失败，请重试。");
                }
                return Result::Ok("已修改提醒「" + target.name + "」为 " +
                                  FormatTime(hour, minute) + "（" +
                                  routine::RoutineApp::RepeatText(mask) + "）。");
            }

            if (action == "remove" || action == "取消" || action == "删除") {
                const std::string name = args.Str("name");
                routine::RoutineItem target;
                if (!R().FindItemByName(name, target)) {
                    return Result::Error("没有找到名为「" + name + "」的日常提醒。");
                }
                if (!R().RemoveItem(target.id)) {
                    return Result::Error("删除提醒失败。");
                }
                return Result::Ok("已取消并删除提醒「" + target.name + "」。");
            }

            if (action == "water" || action == "喝水") {
                const std::string n = args.Str("note");
                if (n == "drank" || n == "喝好了" || n == "done") {
                    const int cnt = R().ConfirmWaterDrank();
                    return Result::Ok("真棒！已记录本次「喝好了」确认（今天累计确认 " +
                                      std::to_string(cnt) + " 次，仅记录确认行为）。");
                }
                const int iv = args.Int("interval_min", 0);
                auto w = R().GetWaterConfig();
                if (iv >= 15) {
                    R().SetWaterConfig(true, iv, w.start_hour, w.start_minute, w.end_hour,
                                       w.end_minute, false);
                    return Result::Ok("已开启喝水提醒：每 " + std::to_string(iv) +
                                      " 分钟温柔提醒一次（时段 " +
                                      FormatTime(w.start_hour, w.start_minute) + "~" +
                                      FormatTime(w.end_hour, w.end_minute) + "）。");
                }
                return Result::Ok("喝水提醒当前" + std::string(w.enabled ? "已开启" : "已关闭") +
                                  "，间隔 " + std::to_string(w.interval_min) +
                                  " 分钟，今日确认喝水 " + std::to_string(w.confirm_times.size()) +
                                  " 次。");
            }

            if (action == "school" || action == "上学准备") {
                const std::string n = args.Str("note");
                const int active_idx = R().ActiveSchoolStepIndex();
                if (!n.empty() && active_idx >= 0) {
                    const auto before = R().GetSchoolPlan();
                    const std::string step_name =
                        (active_idx < static_cast<int>(before.steps.size()))
                            ? before.steps[active_idx].name
                            : "";
                    if (n == "done" || n == "完成了" || n == "完成") {
                        R().MarkSchoolStep(active_idx, routine::StepState::kDone);
                        const int next_idx = R().ActiveSchoolStepIndex();
                        const auto after = R().GetSchoolPlan();
                        if (next_idx >= 0 && next_idx < static_cast<int>(after.steps.size())) {
                            return Result::Ok("太棒啦！「" + step_name + "」已完成！下一步是 " +
                                              FormatTime(after.steps[next_idx].hour,
                                                         after.steps[next_idx].minute) +
                                              " 的「" + after.steps[next_idx].name + "」。");
                        }
                        return Result::Ok("哇塞！今天的上学准备全部完成啦，真棒！");
                    }
                    if (n == "skip" || n == "跳过") {
                        R().MarkSchoolStep(active_idx, routine::StepState::kSkipped);
                        return Result::Ok("好的，今天先跳过「" + step_name + "」。");
                    }
                    if (n == "snooze" || n == "稍后" || n == "稍后提醒") {
                        R().SnoozeSchoolStep(active_idx, 5);
                        return Result::Ok("好的，5 分钟后再温柔提醒你「" + step_name + "」。");
                    }
                }
                const auto sp = R().GetSchoolPlan();
                std::string text = "上学准备流程（" +
                                   routine::RoutineApp::RepeatText(sp.weekday_mask) +
                                   (sp.auto_pause_weekend ? "，周末自动暂停" : "") + "，已完成 " +
                                   std::to_string(R().SchoolDoneCount()) + "/" +
                                   std::to_string(sp.steps.size()) + " 步）：";
                for (size_t i = 0; i < sp.steps.size(); ++i) {
                    const auto& st = sp.steps[i];
                    const char* s_txt =
                        (st.today_state == routine::StepState::kDone)
                            ? "已完成"
                            : (st.today_state == routine::StepState::kSkipped ? "已跳过"
                                                                              : "待完成");
                    text += "\n" + std::to_string(i + 1) + ". " + FormatTime(st.hour, st.minute) +
                            " " + st.name + " [" + s_txt + "]";
                }
                if (active_idx >= 0 && active_idx < static_cast<int>(sp.steps.size())) {
                    text += "\n当前进行到第 " + std::to_string(active_idx + 1) + " 步「" +
                            sp.steps[active_idx].name +
                            "」。请用温柔简短的话告诉孩子当前步骤，做好了可以说「完成了」「稍后提醒"
                            "」或「跳过」。";
                }
                return Result::Ok(text);
            }

            if (action == "list" || action == "列表" || action == "查询") {
                const auto items = R().ListItems();
                const auto w = R().GetWaterConfig();
                const auto q = R().GetQuietHours();
                std::string out;
                if (items.empty()) {
                    out = "当前还没有自定义日常提醒。";
                } else {
                    out = "共有 " + std::to_string(items.size()) + " 条日常提醒：";
                    for (size_t i = 0; i < items.size(); ++i) {
                        out += "\n" + std::to_string(i + 1) + ". " +
                               FormatTime(items[i].hour, items[i].minute) + " " + items[i].name +
                               "（" + routine::RoutineApp::RepeatText(items[i].weekday_mask) +
                               (items[i].enabled ? "）" : "，已关闭）");
                    }
                }
                out += "\n上学准备今日已完成 " + std::to_string(R().SchoolDoneCount()) + "/" +
                       std::to_string(R().GetSchoolPlan().steps.size()) + " 步；";
                out += "喝水提醒" + std::string(w.enabled ? "已开启" : "已关闭") + "（每 " +
                       std::to_string(w.interval_min) + " 分钟，今日确认 " +
                       std::to_string(w.confirm_times.size()) + " 次）；";
                out += "安静时段：" +
                       (q.enabled ? (FormatTime(q.start_hour, q.start_minute) + "~" +
                                     FormatTime(q.end_hour, q.end_minute))
                                  : "关闭") +
                       "。";
                return Result::Ok(out);
            }

            return Result::Error("不支持的 action：" + action +
                                 "（可用：add/update/remove/list/status/respond/water/school）");
        }});
}

}  // namespace mcp
