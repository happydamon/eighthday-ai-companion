/**
 * 模拟器侧 MCP 中心（阶段 M1）。
 *
 * 作用：让 PC 上能调用与固件**完全相同**的工具定义（main/apps 下各模块的 *_mcp.cc），
 * 从而在没有麦克风/服务端的情况下做"等价语音"验收：
 *   - 语音链路在固件上是「服务端 → MCP tools/call → 业务对象 → 屏幕刷新」，
 *     这里把中间两步换成 JSON-RPC 注入，业务对象与屏幕刷新完全一致；
 *   - 工具回调都在 LVGL 线程执行（与固件 Application::Schedule 一致），
 *     所以 UiManager 切页等操作是安全的。
 *
 * 入口：
 *   1) 环境变量 XZS_MCP_SCRIPT=脚本.json —— 启动后按 delay_ms 顺序执行
 *   2) 本地 TCP XZS_MCP_PORT=8765 —— 每行一个 JSON-RPC 请求，返回一行响应
 *   3) 代码里直接 McpHub::Get().CallNow("self.music.control", "{\"action\":\"pause\"}")
 */
#ifndef SIM_MCP_H
#define SIM_MCP_H

#include <condition_variable>
#include <deque>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "mcp_tools.h"

namespace sim {

class McpHub {
public:
    static McpHub& Get();

    /* 注册全部应用工具并启动队列定时器；可重复调用（幂等） */
    void Initialize();

    /* 线程安全：排队一次工具调用（由 LVGL 线程执行，结果写日志） */
    void Submit(const std::string& name, const std::string& arguments_json);

    /* 在当前线程同步执行（调用方需在 LVGL 线程）。返回工具文本；失败以 "ERROR: " 开头 */
    std::string CallNow(const std::string& name, const std::string& arguments_json);

    /* JSON-RPC：initialize / tools/list / tools/call。需在 LVGL 线程调用 */
    std::string HandleJsonRpc(const std::string& request);

    /* 任意线程入口：排队给 LVGL 线程执行，并等待响应（服务端下发 mcp 消息用） */
    std::string HandleJsonRpcAsync(const std::string& request);

    std::vector<mcp::Tool> Tools() const;

    /* 由 LVGL 定时器驱动：处理排队中的工具调用与同步 JSON-RPC 请求 */
    void Drain();

private:
    McpHub() = default;
    ~McpHub() = default;

    struct FireAndForget {
        std::string name;
        std::string arguments_json;
    };

    struct SyncRequest {
        std::string request;
        std::shared_ptr<std::promise<std::string>> promise;
    };

    class RegistryImpl;

    void StartTcpServer(int port);
    void TcpLoop(int port);
    void RunScript(const std::string& path);

    mutable std::mutex mutex_;
    std::vector<mcp::Tool> tools_;
    std::deque<FireAndForget> queue_;
    std::deque<SyncRequest> sync_queue_;
    bool initialized_ = false;
    bool stop_tcp_ = false;
    std::thread tcp_thread_;
    std::thread script_thread_;
};

}  // namespace sim

#endif  // SIM_MCP_H
