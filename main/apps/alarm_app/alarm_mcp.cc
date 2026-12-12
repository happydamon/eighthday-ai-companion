/* 闹钟语音工具（self.alarm.*）。定义与固件/PC 共用（mcp::Registry）。 */
#include "alarm_mcp.h"

#include <cstdio>
#include <string>

#include "alarm_app.h"

namespace mcp {
namespace {

AlarmApp& A() { return AlarmApp::GetInstance(); }

/* 解析 "HH:MM" / "7:30" / "7点30" */
bool ParseClock(const std::string& text, int& hour, int& minute) {
    int h = 0;
    int m = 0;
    if (std::sscanf(text.c_str(), "%d:%d", &h, &m) == 2 ||
        std::sscanf(text.c_str(), "%d点%d", &h, &m) == 2 ||
        std::sscanf(text.c_str(), "%d.%d", &h, &m) == 2) {
        hour = h;
        minute = m;
        return hour >= AlarmApp::kMinHour && hour <= AlarmApp::kMaxHour && minute >= 0 &&
               minute <= 59;
    }
    if (std::sscanf(text.c_str(), "%d", &h) == 1) {
        hour = h;
        minute = 0;
        return hour >= AlarmApp::kMinHour && hour <= AlarmApp::kMaxHour;
    }
    return false;
}

}  // namespace

void RegisterAlarmTools(Registry& registry) {
    registry.Add(
        Tool{"self.alarm.add",
             "添加一个每日闹钟。time 为 24 小时制（如 07:00 或 7点30），note 是备注（如「起床」）。"
             "用户说「明天早上7点叫我起床」时使用。",
             {StringParam("time", true, 16), StringParam("note", false, 40)},
             [](const Args& args) -> Result {
                 int hour = 0;
                 int minute = 0;
                 if (!ParseClock(args.Str("time"), hour, minute)) {
                     return Result::Error("时间格式应为 HH:MM，例如 07:30。");
                 }
                 const std::string note = args.Str("note");
                 const int index = A().Add(hour, minute, note);
                 if (index < 0) {
                     return Result::Error("闹钟数量已达上限或时间无效。");
                 }
                 char buffer[96];
                 std::snprintf(buffer, sizeof(buffer), "已添加 %02d:%02d 的闹钟", hour, minute);
                 return Result::Ok(std::string(buffer) + (note.empty() ? "" : "（" + note + "）") +
                                   "。提示：后续收到「闹钟响了」是设备闹钟到点事件，必须调用 "
                                   "self.alarm.manage(action=status) "
                                   "获取当前响铃时间与备注并语音提醒用户。");
             }});

    /* 原 remove / set_enabled / list 合并，并支持响铃查询/关闭/贪睡 */
    registry.Add(Tool{
        "self.alarm.manage",
        "管理闹钟与处理闹钟响铃。重要：每次收到「闹钟响了」都是设备硬件自动发出的新闹钟到点事件，"
        "必须立刻调用本工具（action=status）获取当前响铃的时间与备注，并立刻语音提醒用户，"
        "然后询问是否关闭闹钟或 5 分钟后再提醒。"
        "action：status（查询当前响铃状态）、dismiss（关闭当前响铃，用户说关闭/知道了/"
        "停掉时调用）、"
        "snooze（贪睡延迟，minutes 默认 5 分钟）、list（列出全部）、remove（删除，用 index 序号或 "
        "time 时间匹配）、"
        "enable（启用，index 序号）、disable（关闭，index 序号）。序号从 0 开始。",
        {StringParam("action", true, 16), IntParam("index", -1, 15, false, -1),
         StringParam("time", false, 16), IntParam("minutes", 1, 60, false, 5)},
        [](const Args& args) -> Result {
            const std::string action = args.Str("action");
            int index = args.Int("index", -1);

            if (action == "status" || action == "状态" || action == "ringing") {
                if (A().IsRinging()) {
                    const auto a = A().RingingAlarm();
                    const int count = A().RingingRemindCount();
                    char tbuf[16];
                    std::snprintf(tbuf, sizeof(tbuf), "%02d:%02d", a.hour, a.minute);
                    std::string detail = std::string("【闹钟正在响铃】时间：") + tbuf;
                    if (!a.label.empty()) {
                        detail += "，备注：" + a.label;
                    }
                    if (count > 1) {
                        detail += "（第 " + std::to_string(count) + " 次提醒）";
                    }
                    detail +=
                        "。请立刻用亲切清晰的语音提醒用户这个闹钟到了（报出时间和备注），"
                        "并询问用户要关闭闹钟还是 5 分钟后再提醒（贪睡）。";
                    return Result::Ok(detail);
                }
                const int next_min = A().MinutesToNext();
                if (next_min >= 0) {
                    return Result::Ok("当前没有正在响铃的闹钟，距离下一个闹钟还有 " +
                                      std::to_string(next_min) + " 分钟。");
                }
                return Result::Ok("当前没有正在响铃的闹钟。");
            }

            if (action == "dismiss" || action == "关闭响铃" || action == "停止" ||
                action == "ack") {
                if (!A().IsRinging()) {
                    return Result::Ok("当前没有正在响铃的闹钟。");
                }
                A().DismissRinging();
                return Result::Ok("已关闭当前闹钟响铃。");
            }

            if (action == "snooze" || action == "贪睡" || action == "稍后") {
                if (!A().IsRinging()) {
                    return Result::Error("当前没有正在响铃的闹钟，无法设置贪睡。");
                }
                const int minutes = args.Int("minutes", 5);
                A().SnoozeRinging(minutes);
                return Result::Ok("好的，已关闭当前响铃，将在 " + std::to_string(minutes) +
                                  " 分钟后再提醒你。");
            }

            if (action == "list" || action == "列表") {
                std::string prefix;
                if (A().IsRinging()) {
                    prefix = "【当前正在响铃】" + AlarmApp::Format(A().RingingAlarm()) +
                             "（请先语音提醒用户闹钟到了，并询问是否关闭或 5 分钟后贪睡）\n";
                }
                const auto alarms = A().List();
                if (alarms.empty()) {
                    return Result::Ok(prefix.empty() ? "还没有闹钟。" : prefix);
                }
                std::string text = prefix + "共 " + std::to_string(alarms.size()) + " 个闹钟：";
                for (size_t i = 0; i < alarms.size(); ++i) {
                    text += "\n" + std::to_string(i) + ". " + AlarmApp::Format(alarms[i]);
                    if (!alarms[i].enabled) {
                        text += " [已关闭]";
                    }
                }
                return Result::Ok(text);
            }

            if (action == "remove" || action == "删除") {
                if (index < 0) {
                    const std::string time = args.Str("time");
                    int hour = 0;
                    int minute = 0;
                    if (!ParseClock(time, hour, minute)) {
                        return Result::Error("请给出闹钟序号或时间（HH:MM）。");
                    }
                    index = -1;
                    const auto alarms = A().List();
                    for (size_t i = 0; i < alarms.size(); ++i) {
                        if (alarms[i].hour == hour && alarms[i].minute == minute) {
                            index = static_cast<int>(i);
                            break;
                        }
                    }
                    if (index < 0) {
                        return Result::Error("没有找到 " + time + " 的闹钟。");
                    }
                }
                if (!A().Remove(index)) {
                    return Result::Error("闹钟序号不存在。");
                }
                return Result::Ok("已删除闹钟。");
            }

            if (action == "enable" || action == "启用" || action == "disable" || action == "关闭") {
                const bool enabled = action == "enable" || action == "启用";
                if (!enabled && index < 0 && A().IsRinging()) {
                    A().DismissRinging();
                    return Result::Ok("已关闭当前闹钟响铃。");
                }
                if (index < 0) {
                    return Result::Error("请给出闹钟序号（从 0 开始）。");
                }
                if (!A().SetEnabled(index, enabled)) {
                    return Result::Error("闹钟序号不存在。");
                }
                return Result::Ok(enabled ? "闹钟已启用。" : "闹钟已关闭。");
            }

            return Result::Error("不支持的 action：" + action +
                                 "（status/dismiss/snooze/list/remove/enable/disable）");
        }});
}

}  // namespace mcp
