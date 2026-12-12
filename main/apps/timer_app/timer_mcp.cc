/* 计时器语音工具（self.timer.*）。
 * 工具定义与固件/PC 共用（mcp::Registry），业务对象只有 TimerApp 一个，
 * 屏幕触摸与语音走同一条路径。
 *
 * 自然语言由大模型解析成参数，例如：
 *   「我想玩半个小时植物大战僵尸，到时间提醒我」
 *     -> self.timer.create(task_name="玩植物大战僵尸", seconds=1800, remind=true)
 *   「再玩10分钟」-> self.timer.control(action="extend", seconds=600)
 *   「不玩了」   -> self.timer.acknowledge()
 */
#include "timer_mcp.h"

#include <algorithm>
#include <string>

#include "music_app.h"
#include "timer_app.h"

namespace mcp {
namespace {

TimerApp& T() { return TimerApp::GetInstance(); }

std::string StatusText(const TimerApp::Snapshot& snapshot) {
    if (!snapshot.active) {
        return "当前没有计时任务。";
    }
    const std::string task = snapshot.task_name.empty() ? "倒计时" : snapshot.task_name;
    if (snapshot.reminding) {
        const int overdue_min = std::max(0, snapshot.reminder_count - 1);
        if (overdue_min <= 0) {
            return "【实时状态】计时器「" + task +
                   "」刚刚已经结束（00:00），时间到了！请立刻明确语音提醒用户「" + task +
                   "」时间已到，并询问是要关闭计时器还是再延长时间。"
                   "严禁说继续玩或自己调用关闭/延长工具，说完等待用户回答。";
        }
        return "【实时状态】计时器「" + task + "」已经超时 " + std::to_string(overdue_min) +
               " 分钟了（第 " + std::to_string(snapshot.reminder_count) +
               " 次提醒）！请立刻语音提醒用户已经超时 " + std::to_string(overdue_min) +
               " 分钟，再次询问要关闭计时器还是延长时间。"
               "严禁说继续玩或自己调用关闭/延长工具，说完等待用户回答。";
    }
    if (snapshot.running && snapshot.warned) {
        return "【实时状态】计时器「" + task + "」快结束了，还剩 " +
               TimerApp::FormatSpokenDuration(snapshot.remaining_seconds) +
               "。请简短温和地语音提醒用户快结束了以及剩余时间，不要调用其他工具，也不要反问。";
    }
    std::string text = "任务「" + task + "」";
    if (snapshot.finished) {
        text += "已结束。";
    } else if (snapshot.running) {
        text += "进行中，还剩 " + TimerApp::FormatSpokenDuration(snapshot.remaining_seconds) + "。";
    } else {
        text += "已暂停，还剩 " + TimerApp::FormatSpokenDuration(snapshot.remaining_seconds) + "。";
    }
    text += " 总时长 " + TimerApp::FormatSpokenDuration(snapshot.total_seconds) + "。";
    return text;
}

}  // namespace

void RegisterTimerTools(Registry& registry) {
    /* 原 create / start 合并 */
    registry.Add(
        Tool{"self.timer.create",
             "创建并开始一个计时器。用户说「我想玩半个小时植物大战僵尸，到时间提醒我」时使用。"
             "task_name 填任务名称（去掉时长后的动作，如「玩植物大战僵尸」），"
             "seconds 填时长（半小时=1800 秒，一分钟=60 秒），remind 表示到期是否语音提醒。",
             {StringParam("task_name", false, 40), IntParam("seconds", 1, 86400, true, 300),
              BoolParam("remind", true)},
             [](const Args& args) -> Result {
                 const int seconds = args.Int("seconds", 300);
                 std::string task = args.Str("task_name");
                 if (task.empty()) {
                     task = "倒计时";
                 }
                 T().SetReminderEnabled(args.Bool("remind", true));
                 T().Start(seconds, task);
                 return Result::Ok(
                     "好的，" + task + "开始计时，" + TimerApp::FormatSpokenDuration(seconds) +
                     "后提醒你。提示：后续每次收到「计时器快到了」「计时器到了」「计时器超时了」"
                     "都是新的设备到点事件，必须再次调用 self.timer.status 获取最新状态并播报。");
             }});

    /* 原 pause / resume / stop / extend / rename 合并 */
    registry.Add(Tool{
        "self.timer.control",
        "控制当前计时任务。action：pause（暂停）、resume（继续）、stop（取消并复位）、"
        "extend（延长，seconds 填延长的秒数）、rename（改名，task_name 填新名字）。",
        {StringParam("action", true, 16), IntParam("seconds", 1, 86400, false, 300),
         StringParam("task_name", false, 40)},
        [](const Args& args) -> Result {
            const std::string action = args.Str("action");
            if (action == "pause" || action == "暂停") {
                const bool ok = T().Pause();
                return ok ? Result::Ok("计时已暂停。") : Result::Error("当前没有正在运行的计时。");
            }
            if (action == "resume" || action == "继续") {
                const bool ok = T().Resume();
                return ok ? Result::Ok("计时已继续。") : Result::Error("当前没有可继续的计时。");
            }
            if (action == "stop" || action == "取消" || action == "关闭") {
                T().Stop();
                music::MusicApp::Get().EndDuck();
                return Result::Ok("好的，计时器已关闭，不再提醒。");
            }
            if (action == "extend" || action == "延长") {
                const int seconds = args.Int("seconds", 300);
                if (!T().Extend(seconds)) {
                    return Result::Error("延长失败，请先创建一个计时任务。");
                }
                music::MusicApp::Get().EndDuck();
                return Result::Ok("好的，已延长 " + TimerApp::FormatSpokenDuration(seconds) +
                                  "，重新开始倒计时。提示：下次再收到「计时器快到了」「计时器到了」"
                                  "「计时器超时了」"
                                  "说明延长后的新倒计时又到期了，必须再次调用 self.timer.status "
                                  "并提醒时间已到。");
            }
            if (action == "rename" || action == "改名") {
                const std::string task = args.Str("task_name");
                if (!T().Rename(task)) {
                    return Result::Error("任务名称不能为空。");
                }
                return Result::Ok("任务名称已改为「" + task + "」。");
            }
            return Result::Error("不支持的 action：" + action +
                                 "（pause/resume/stop/extend/rename）");
        }});

    /* 原 get_status / query 合并 */
    registry.Add(
        Tool{"self.timer.status",
             "查询当前计时器最新实时状态（任务名、剩余时间、即将结束/已结束/已超时）。"
             "重要：「计时器快到了」「计时器到了」「计时器超时了」均是设备硬件自动发出的新事件，"
             "无论之前是否延长过，每次收到都必须重新调用本工具并严格按返回内容语音提醒用户。",
             {},
             [](const Args&) -> Result { return Result::Ok(StatusText(T().Get())); }});

    registry.Add(Tool{
        "self.timer.acknowledge",
        "关闭已结束的计时器并停止后续每分钟超时提醒。当小智问「要不要关闭计时器」后，"
        "用户回答「关闭」「关闭计时器」「要」「好」「知道了」「不用提醒了」「不玩了」「停止提醒」"
        "时必须调用本工具。",
        {},
        [](const Args&) -> Result {
            const TimerApp::Snapshot before = T().Get();
            if (!before.reminding && !before.active) {
                return Result::Ok("当前没有需要关闭的计时提醒。");
            }
            T().AcknowledgeReminder();
            music::MusicApp::Get().EndDuck();
            return Result::Ok("好的，已关闭「" + before.task_name + "」计时器，不再提醒。");
        }});
}

}  // namespace mcp
