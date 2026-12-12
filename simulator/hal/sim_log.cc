#include "sim_log.h"

#include <cstdio>
#include <deque>
#include <mutex>

namespace {

constexpr std::size_t kMaxEntries = 64;

std::mutex g_mutex;
std::deque<std::string> g_entries;
std::string g_cloud = "未连接";
std::string g_activation = "未激活";

}  // namespace

namespace SimLog {

void Add(const std::string& text) {
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_entries.push_back(text);
        while (g_entries.size() > kMaxEntries) {
            g_entries.pop_front();
        }
    }
    std::fprintf(stderr, "[SIM] %s\n", text.c_str());
}

std::vector<std::string> Recent(std::size_t count) {
    std::lock_guard<std::mutex> lock(g_mutex);
    std::vector<std::string> result;
    const std::size_t begin = g_entries.size() > count ? g_entries.size() - count : 0;
    for (std::size_t i = begin; i < g_entries.size(); ++i) {
        result.push_back(g_entries[i]);
    }
    return result;
}

std::string Cloud() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_cloud;
}

void SetCloud(const std::string& state) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_cloud = state;
}

std::string Activation() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_activation;
}

void SetActivation(const std::string& state) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_activation = state;
}

}  // namespace SimLog
