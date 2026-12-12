/**
 * 模拟器运行状态与事件日志（线程安全）。
 *
 * 界面上的「云端连接 / 设备激活 / AI 对话日志」都从这里取真实状态，
 * 不做任何假的“已连接/已激活”显示。
 */
#ifndef SIM_SIM_LOG_H
#define SIM_SIM_LOG_H

#include <cstddef>
#include <string>
#include <vector>

namespace SimLog {

void Add(const std::string& text);

// 最近 count 条，按时间顺序返回（旧 → 新）。
std::vector<std::string> Recent(std::size_t count);

std::string Cloud();
void SetCloud(const std::string& state);

std::string Activation();
void SetActivation(const std::string& state);

}  // namespace SimLog

#endif  // SIM_SIM_LOG_H
