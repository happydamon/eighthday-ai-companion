#include "mcp_tools.h"

#include <algorithm>
#include <cstdlib>
#include <utility>

#ifdef ESP_PLATFORM
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#else
#include <chrono>
#include <thread>
#endif

namespace mcp {
namespace {

bool ParseInt(const std::string& text, int& out) {
    if (text.empty()) {
        return false;
    }
    char* end = nullptr;
    const long value = std::strtol(text.c_str(), &end, 10);
    if (end == text.c_str()) {
        return false;
    }
    out = static_cast<int>(value);
    return true;
}

bool ParseBool(const std::string& text, bool& out) {
    if (text == "1" || text == "true" || text == "True" || text == "yes" || text == "on") {
        out = true;
        return true;
    }
    if (text == "0" || text == "false" || text == "False" || text == "no" || text == "off") {
        out = false;
        return true;
    }
    return false;
}

}  // namespace

bool Args::Has(const std::string& key) const { return values.find(key) != values.end(); }

std::string Args::Str(const std::string& key, const std::string& fallback) const {
    const auto it = values.find(key);
    return it == values.end() ? fallback : it->second;
}

int Args::Int(const std::string& key, int fallback) const {
    const auto it = values.find(key);
    int value = fallback;
    if (it == values.end() || !ParseInt(it->second, value)) {
        return fallback;
    }
    return value;
}

bool Args::Bool(const std::string& key, bool fallback) const {
    const auto it = values.find(key);
    bool value = fallback;
    if (it == values.end() || !ParseBool(it->second, value)) {
        return fallback;
    }
    return value;
}

Param StringParam(std::string name, bool required, size_t max_length, std::string default_value) {
    Param p;
    p.name = std::move(name);
    p.type = ParamType::kString;
    p.required = required;
    p.max_length = max_length;
    p.default_value = std::move(default_value);
    return p;
}

Param IntParam(std::string name, int min_value, int max_value, bool required, int default_value) {
    Param p;
    p.name = std::move(name);
    p.type = ParamType::kInteger;
    p.required = required;
    p.min_value = min_value;
    p.max_value = max_value;
    p.default_value = std::to_string(default_value);
    return p;
}

Param BoolParam(std::string name, bool default_value) {
    Param p;
    p.name = std::move(name);
    p.type = ParamType::kBoolean;
    p.required = false;
    p.default_value = default_value ? "true" : "false";
    return p;
}

std::string NormalizeArgs(const std::vector<Param>& params, Args& args) {
    for (const Param& param : params) {
        auto it = args.values.find(param.name);
        if (it == args.values.end() || it->second.empty()) {
            if (!param.default_value.empty()) {
                args.values[param.name] = param.default_value;
                it = args.values.find(param.name);
            } else if (param.required) {
                return "缺少必填参数：" + param.name;
            } else {
                continue;
            }
        }

        const std::string& value = it->second;
        if (param.type == ParamType::kInteger) {
            int number = 0;
            if (!ParseInt(value, number)) {
                return "参数 " + param.name + " 需要整数，收到：" + value;
            }
            if (param.max_value > param.min_value) {
                number = std::clamp(number, param.min_value, param.max_value);
                it->second = std::to_string(number);
            }
        } else if (param.type == ParamType::kBoolean) {
            bool flag = false;
            if (!ParseBool(value, flag)) {
                return "参数 " + param.name + " 需要布尔值，收到：" + value;
            }
            it->second = flag ? "true" : "false";
        } else if (param.max_length > 0 && value.size() > param.max_length) {
            it->second = value.substr(0, param.max_length);
        }
    }
    return std::string();
}

void RegisterAllTools(Registry& registry) {
    RegisterTimerTools(registry);
    RegisterAlarmTools(registry);
    RegisterWeatherTools(registry);
    RegisterHanziTools(registry);
    RegisterMusicTools(registry);
    RegisterThemeTools(registry);
    RegisterIdeaBoxTools(registry);
    RegisterRoutineTools(registry);
}

void SleepMs(int ms) {
    if (ms <= 0) {
        return;
    }
#ifdef ESP_PLATFORM
    vTaskDelay(pdMS_TO_TICKS(ms));
#else
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
#endif
}

}  // namespace mcp
