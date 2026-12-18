/* 天气语音工具（self.weather.*）。定义与固件/PC 共用（mcp::Registry）。
 * 所有工具都直接操作 WeatherApp，触摸页面与语音走同一个状态源。 */
#include "weather_mcp.h"

#include <cmath>
#include <cstdio>
#include <string>

#include "weather_app.h"

namespace mcp {
namespace {

std::string Place(const WeatherApp::Data& data) {
    std::string place = data.city;
    if (!data.region.empty()) {
        place += "·" + data.region;
    }
    return place;
}

std::string FormatTemp(double celsius) {
    /* 语音播报统一四舍五入到整数度并写明「零下」，避免 TTS 把 "-1.8°C" 吞掉小数点读成"零下1 8度"。
     */
    const int deg = static_cast<int>(std::lround(celsius));
    if (deg < 0) {
        return "零下" + std::to_string(-deg) + "度";
    }
    return std::to_string(deg) + "度";
}

std::string Describe(const WeatherApp::Data& data) {
    char buffer[384];
    std::snprintf(buffer, sizeof(buffer),
                  "%s：%s，当前%s（体感%s），今日%s到%s，湿度 "
                  "%d%%，%s，%s，观测时间 %s。",
                  Place(data).c_str(), data.desc.c_str(), FormatTemp(data.temp_c).c_str(),
                  FormatTemp(data.feels_like_c).c_str(), FormatTemp(data.temp_min_c).c_str(),
                  FormatTemp(data.temp_max_c).c_str(), data.humidity,
                  data.wind_text.empty() ? "无风数据" : data.wind_text.c_str(),
                  data.aqi_text.empty() ? "暂无空气质量数据" : data.aqi_text.c_str(),
                  data.observed.c_str());
    return buffer;
}

Result WaitReady(WeatherApp& app, int timeout_ms = 12000) {
    for (int i = 0; i < timeout_ms / 100; ++i) {
        const WeatherApp::Status status = app.GetStatus();
        if (status == WeatherApp::Status::kReady && app.GetData().valid) {
            return Result::Ok(std::string());
        }
        if (status == WeatherApp::Status::kError) {
            return Result::Error("天气获取失败：" + app.Error());
        }
        SleepMs(100);
    }
    if (app.GetData().valid && app.GetStatus() == WeatherApp::Status::kReady) {
        return Result::Ok(std::string());
    }
    return Result::Error("天气数据获取超时，请稍后再试。");
}

Result ReadyData(WeatherApp& app, WeatherApp::Data& data) {
    Result ready = WaitReady(app);
    if (!ready.ok) {
        return ready;
    }
    data = app.GetData();
    if (!data.valid) {
        return Result::Error("天气数据尚未就绪，请稍后再试。");
    }
    return Result::Ok(std::string());
}

std::string DescribeDay(const WeatherApp::Day& day) {
    char buffer[128];
    std::snprintf(buffer, sizeof(buffer), "%s%s到%s，%s", day.label.c_str(),
                  FormatTemp(day.min_c).c_str(), FormatTemp(day.max_c).c_str(),
                  WeatherApp::DescribeCode(day.code));
    return buffer;
}

std::string DescribeForecast(const WeatherApp::Data& data, const std::string& day) {
    if (data.days.empty()) {
        return std::string();
    }
    if (day == "today" || day == "今天" || day == "明天" || day == "tomorrow") {
        const size_t index = (day == "today" || day == "今天") ? 0 : 1;
        if (index >= data.days.size()) {
            return std::string();
        }
        return Place(data) + "，" + DescribeDay(data.days[index]) + "。";
    }
    std::string text = Place(data) + "未来天气：";
    for (size_t i = 0; i < data.days.size(); ++i) {
        if (i > 0) {
            text += "；";
        }
        text += DescribeDay(data.days[i]);
    }
    text += "。";
    return text;
}

}  // namespace

void RegisterWeatherTools(Registry& registry) {
    /* 原 get / get_local / query_city 合并 */
    registry.Add(
        Tool{"self.weather.get",
             "查询天气。city 省略时查询设备当前显示城市（常驻城市）；指定城市时临时查询该城市，"
             "5 分钟无天气操作会自动返回常驻城市。返回后由你播报给用户。",
             {StringParam("city", false, 24)},
             [](const Args& args) -> Result {
                 WeatherApp& app = WeatherApp::GetInstance();
                 const std::string city = args.Str("city");
                 const bool temporary = !city.empty();
                 if (temporary) {
                     app.QueryCity(city);
                 } else {
                     // 先检查本地已有缓存，避免误清有效缓存造成主任务 2.5s 无谓等待。
                     if (!app.IsTemporary()) {
                         const WeatherApp::Snapshot snap = app.GetSnapshot();
                         if (snap.data.valid && snap.status != WeatherApp::Status::kError) {
                             app.RequestRefresh(false);
                             return Result::Ok(Describe(snap.data));
                         }
                     }
                     app.ReturnToLocal();
                     const WeatherApp::Snapshot snap = app.GetSnapshot();
                     if (snap.data.valid && snap.status != WeatherApp::Status::kError) {
                         app.RequestRefresh(false);
                         return Result::Ok(Describe(snap.data));
                     }
                     app.RequestRefresh(true);
                 }
                 WeatherApp::Data data;
                 Result ready = ReadyData(app, data);
                 if (!ready.ok) {
                     return ready;
                 }
                 std::string text = Describe(data);
                 if (temporary) {
                     const int left = app.SecondsUntilLocalReturn();
                     if (left > 0) {
                         char tail[64];
                         std::snprintf(tail, sizeof(tail), "这是临时查询，%d 秒后自动返回%s。",
                                       left, app.LocalCity().c_str());
                         text += tail;
                     }
                 }
                 return Result::Ok(text);
             },
             /* run_async = */ true});

    /* 原 set_local_city / return_local / switch_city 合并 */
    registry.Add(
        Tool{"self.weather.config",
             "调整天气城市。action：set_local（把 city 设为常驻城市并写入设备，重启后仍有效）、"
             "return_local（立即返回常驻城市）、switch（在历史城市间切换，delta 填 -1 上一个 / 1 "
             "下一个）。",
             {StringParam("action", true, 16), StringParam("city", false, 24),
              IntParam("delta", -1, 1, false, 1)},
             [](const Args& args) -> Result {
                 WeatherApp& app = WeatherApp::GetInstance();
                 const std::string action = args.Str("action");
                 if (action == "set_local" || action == "常驻") {
                     const std::string city = args.Str("city");
                     if (city.empty()) {
                         return Result::Error("请告诉我城市名。");
                     }
                     app.SetLocalCity(city);
                     WeatherApp::Data data;
                     Result ready = ReadyData(app, data);
                     if (!ready.ok) {
                         return ready;
                     }
                     return Result::Ok(std::string("已把常驻城市设为") + app.LocalCity() + "。" +
                                       Describe(data));
                 }
                 if (action == "return_local" || action == "返回") {
                     app.ReturnToLocal();
                     WeatherApp::Data data;
                     Result ready = ReadyData(app, data);
                     if (!ready.ok) {
                         return ready;
                     }
                     return Result::Ok(std::string("已返回常驻城市。") + Describe(data));
                 }
                 if (action == "switch" || action == "切换") {
                     if (app.CityHistory().size() < 2) {
                         return Result::Error("还没有多个历史城市，请先查询另一个城市。");
                     }
                     app.StepCity(args.Int("delta", 1));
                     WeatherApp::Data data;
                     Result ready = ReadyData(app, data);
                     if (!ready.ok) {
                         return ready;
                     }
                     return Result::Ok(Describe(data));
                 }
                 return Result::Error("不支持的 action：" + action +
                                      "（set_local/return_local/switch）");
             },
             /* run_async = */ true});

    registry.Add(Tool{"self.weather.forecast",
                      "查询天气预报。day 可填 today / tomorrow / days（默认 days）。",
                      {StringParam("day", false, 16, "days")},
                      [](const Args& args) -> Result {
                          WeatherApp& app = WeatherApp::GetInstance();
                          const WeatherApp::Snapshot snap = app.GetSnapshot();
                          if (!snap.data.valid || snap.status == WeatherApp::Status::kError) {
                              app.RequestRefresh(true);
                          } else {
                              app.RequestRefresh(false);
                          }
                          WeatherApp::Data data;
                          Result ready = ReadyData(app, data);
                          if (!ready.ok) {
                              return ready;
                          }
                          const std::string text = DescribeForecast(data, args.Str("day", "days"));
                          if (text.empty()) {
                              return Result::Error("暂时没有可用的天气预报数据。");
                          }
                          return Result::Ok(text);
                      },
                      /* run_async = */ true});
}

}  // namespace mcp
