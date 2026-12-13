/* 平台无关的 MCP 工具定义层（阶段 M1）。
 *
 * 目标：语音（MCP 工具调用）与屏幕触摸共用同一套业务对象，同时让工具定义
 * 在固件和 PC 模拟器上都能编译——这样 PC 上可以用 JSON-RPC 直接调用与真机
 * 完全相同的工具，做"等价语音"验收，而不必依赖麦克风或服务端。
 *
 *   固件：main/apps/mcp/mcp_server_adapter.cc 把 Tool 转成 McpServer::AddTool
 *   模拟器：simulator/mcp/sim_mcp.cc 自带 registry + JSON-RPC（stdio / 本地端口）
 *
 * 约定：
 *   - 工具回调必须在主任务/短时间返回，长耗时工作交给业务对象自己的线程；
 *   - 返回值用 Result{ok,text}：ok=false 时 text 作为错误文本回给大模型；
 *   - 参数一律以文本传入（Args），由业务侧按需转换，避免两套类型系统。
 */
#ifndef MCP_TOOLS_H
#define MCP_TOOLS_H

#include <cstddef>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace mcp {

enum class ParamType { kString, kInteger, kBoolean };

struct Param {
    std::string name;
    ParamType type = ParamType::kString;
    bool required = true;
    std::string default_value; /* 文本形式；整数/布尔也用文本 */
    int min_value = 0;         /* 仅整数 */
    int max_value = 0;         /* 仅整数 */
    size_t max_length = 0;     /* 仅字符串，0 表示不限 */
};

/* 工具入参（已按 Param 定义校验/填充默认值） */
struct Args {
    std::map<std::string, std::string> values;

    bool Has(const std::string& key) const;
    std::string Str(const std::string& key, const std::string& fallback = std::string()) const;
    int Int(const std::string& key, int fallback = 0) const;
    bool Bool(const std::string& key, bool fallback = false) const;
};

struct Result {
    bool ok = true;
    std::string text;

    static Result Ok(std::string text) {
        Result r;
        r.ok = true;
        r.text = std::move(text);
        return r;
    }
    static Result Error(std::string text) {
        Result r;
        r.ok = false;
        r.text = std::move(text);
        return r;
    }
};

using Handler = std::function<Result(const Args&)>;

struct Tool {
    std::string name;
    std::string description;
    std::vector<Param> params;
    Handler handler;
    bool run_async = false;
};

/* 平台实现：固件转 McpServer，模拟器存本地表 */
class Registry {
public:
    virtual ~Registry() = default;
    virtual void Add(Tool tool) = 0;
};

/* 参数构造助手 */
Param StringParam(std::string name, bool required = true, size_t max_length = 0,
                  std::string default_value = std::string());
Param IntParam(std::string name, int min_value, int max_value, bool required = true,
               int default_value = 0);
Param BoolParam(std::string name, bool default_value = true);

/* 校验并填充默认值；失败返回错误文本（空表示通过） */
std::string NormalizeArgs(const std::vector<Param>& params, Args& args);

/* 跨平台短暂等待（ESP: vTaskDelay，PC: std::this_thread）。
 * 仅用于工具里"等异步业务完成"的有限等待，不要用来做长任务。 */
void SleepMs(int ms);

/* 各业务模块的工具定义（固件与 PC 共用同一份） */
void RegisterTimerTools(Registry& registry);
void RegisterAlarmTools(Registry& registry);
void RegisterWeatherTools(Registry& registry);
void RegisterHanziTools(Registry& registry);
void RegisterMusicTools(Registry& registry);
void RegisterThemeTools(Registry& registry);
void RegisterIdeaBoxTools(Registry& registry);
void RegisterRoutineTools(Registry& registry);

/* 一次性注册全部应用工具 */
void RegisterAllTools(Registry& registry);

}  // namespace mcp

#endif  // MCP_TOOLS_H
