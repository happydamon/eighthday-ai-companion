#include "weather_app.h"

#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>

#include <esp_log.h>
#include <cJSON.h>

#ifdef ESP_PLATFORM
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "board.h"
#include "network_interface.h"
#include "settings.h"
#else
#include <thread>
#endif

namespace {

constexpr const char* kTag = "WeatherApp";
constexpr const char* kGeoUrl = "https://geocoding-api.open-meteo.com/v1/search";
constexpr const char* kForecastUrl = "https://api.open-meteo.com/v1/forecast";
constexpr const char* kAirUrl = "https://air-quality-api.open-meteo.com/v1/air-quality";
constexpr const char* kIpGeoUrl = "https://ipwho.is/";
constexpr int kHourlyCount = 7;
constexpr int kDayCount = 4;

std::string UrlEncode(const std::string& text) {
    static const char* kHex = "0123456789ABCDEF";
    std::string out;
    out.reserve(text.size() * 3);
    for (unsigned char ch : text) {
        const bool unreserved = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                                (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.' ||
                                ch == '~';
        if (unreserved) {
            out += static_cast<char>(ch);
        } else {
            out += '%';
            out += kHex[(ch >> 4) & 0x0F];
            out += kHex[ch & 0x0F];
        }
    }
    return out;
}

std::string FormatClock(std::time_t epoch) {
    struct tm tmv{};
#ifdef _WIN32
    if (localtime_s(&tmv, &epoch) != 0) {
        return std::string();
    }
#else
    if (localtime_r(&epoch, &tmv) == nullptr) {
        return std::string();
    }
#endif
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "%02d:%02d:%02d", tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
    return buffer;
}

/* 风向角度 -> 中文方位 */
const char* WindDirName(int deg) {
    static const char* kNames[8] = {"北风", "东北风", "东风", "东南风",
                                    "南风", "西南风", "西风", "西北风"};
    if (deg < 0) {
        return "";
    }
    const int index = ((deg + 22) / 45) % 8;
    return kNames[index];
}

/* US AQI -> 中文等级；-1 或未返回时由调用方留空 */
const char* AqiText(int aqi) {
    if (aqi < 0) {
        return "";
    }
    if (aqi <= 50) {
        return "空气质量 优";
    }
    if (aqi <= 100) {
        return "空气质量 良";
    }
    if (aqi <= 150) {
        return "空气质量 轻度污染";
    }
    if (aqi <= 200) {
        return "空气质量 中度污染";
    }
    if (aqi <= 300) {
        return "空气质量 重度污染";
    }
    return "空气质量 严重污染";
}

/* km/h -> 蒲福风级 */
int BeaufortLevel(double kmh) {
    static const double kLimit[12] = {1, 6, 12, 20, 29, 39, 50, 62, 75, 89, 103, 118};
    if (kmh < 0) {
        return -1;
    }
    int level = 0;
    for (int i = 0; i < 12; ++i) {
        if (kmh < kLimit[i]) {
            level = i;
            break;
        }
        level = i + 1;
    }
    return level;
}

/* "2026-12-08" -> 星期几 */
const char* WeekdayOfDate(const std::string& date) {
    int year = 0;
    int month = 0;
    int day = 0;
    if (std::sscanf(date.c_str(), "%d-%d-%d", &year, &month, &day) != 3) {
        return "";
    }
    struct tm tmv{};
    tmv.tm_year = year - 1900;
    tmv.tm_mon = month - 1;
    tmv.tm_mday = day;
    tmv.tm_hour = 12;
    if (mktime(&tmv) == static_cast<std::time_t>(-1)) {
        return "";
    }
    static const char* kNames[7] = {"周日", "周一", "周二", "周三", "周四", "周五", "周六"};
    return kNames[tmv.tm_wday % 7];
}

/* 只保留 "HH:MM" 部分：Open-Meteo 返回 "2026-12-06T10:00" */
std::string ShortTime(const std::string& iso) {
    const auto pos = iso.find('T');
    if (pos == std::string::npos || pos + 6 > iso.size()) {
        return iso;
    }
    return iso.substr(pos + 1, 5);
}

std::string JsonText(const cJSON* root, const char* key) {
    const cJSON* item = cJSON_GetObjectItem(root, key);
    if (cJSON_IsString(item) && item->valuestring != nullptr) {
        return item->valuestring;
    }
    return std::string();
}

double JsonNumber(const cJSON* root, const char* key, double fallback) {
    const cJSON* item = cJSON_GetObjectItem(root, key);
    if (cJSON_IsNumber(item)) {
        return item->valuedouble;
    }
    return fallback;
}

int JsonInt(const cJSON* root, const char* key, int fallback) {
    const cJSON* item = cJSON_GetObjectItem(root, key);
    if (cJSON_IsNumber(item)) {
        return item->valueint;
    }
    return fallback;
}

bool JsonBool(const cJSON* root, const char* key) {
    const cJSON* item = cJSON_GetObjectItem(root, key);
    return cJSON_IsTrue(item);
}

#ifdef ESP_PLATFORM
bool DefaultHttpGetOnce(const std::string& url, std::string& body, std::string& error) {
    constexpr size_t kMaxWeatherBodyBytes = 64 * 1024;
    auto& board = Board::GetInstance();
    auto network = board.GetNetwork();
    if (network == nullptr) {
        error = "网络未就绪";
        return false;
    }
    auto http = network->CreateHttp(0);
    if (http == nullptr) {
        error = "创建 HTTP 客户端失败";
        return false;
    }
    http->SetTimeout(8000);
    http->SetHeader("Accept", "application/json");
    http->SetHeader("User-Agent", "xiaozhi-weather/1.0");
    auto opened = http->Open("GET", url);
    if (!opened) {
        error = opened.error().ToString();
        return false;
    }
    auto status = http->GetStatusCode();
    if (!status) {
        error = "读取 HTTP 状态失败";
        http->Close();
        return false;
    }
    if (*status != 200) {
        error = "HTTP " + std::to_string(*status);
        http->Close();
        return false;
    }
    body.clear();
    char buf[1024];
    while (body.size() < kMaxWeatherBodyBytes) {
        const size_t want = (kMaxWeatherBodyBytes - body.size()) < sizeof(buf)
                                ? (kMaxWeatherBodyBytes - body.size())
                                : sizeof(buf);
        auto n = http->Read(buf, want);
        if (!n) {
            error = "读取天气响应失败";
            http->Close();
            return false;
        }
        if (*n == 0) {
            break;
        }
        body.append(buf, static_cast<size_t>(*n));
    }
    http->Close();
    if (body.empty()) {
        error = "响应为空";
        return false;
    }
    return true;
}

bool DefaultHttpGet(const std::string& url, std::string& body, std::string& error) {
    if (DefaultHttpGetOnce(url, body, error)) {
        return true;
    }
    ESP_LOGW(kTag, "天气 HTTP 请求失败（%s），250ms 后重试一次", error.c_str());
    vTaskDelay(pdMS_TO_TICKS(250));
    return DefaultHttpGetOnce(url, body, error);
}
#endif

}  // namespace

WeatherApp& WeatherApp::GetInstance() {
    static WeatherApp instance;
    return instance;
}

void WeatherApp::Initialize() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (initialized_) {
        return;
    }
    initialized_ = true;
#ifdef ESP_PLATFORM
    Settings settings("weather", false);
    const std::string city = settings.GetString("city", "");
    if (!city.empty()) {
        city_ = city;
        local_city_ = city;
        city_manual_ = true;
        city_history_.push_back(city);
    }
#endif
    ESP_LOGI(kTag, "weather ready, city=%s%s", city_.c_str(),
             city_manual_ ? "（手动指定）" : "（未指定，按 IP 自动定位）");
}

void WeatherApp::SetHttpGetter(HttpGetter getter) {
    std::lock_guard<std::mutex> lock(mutex_);
    getter_ = std::move(getter);
}

void WeatherApp::QueryCity(const std::string& city) {
    if (city.empty()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (local_city_.empty()) {
            local_city_ = city_ = city;
        }
        city_ = city;
        temporary_ = (city != local_city_);
        located_ = true;
        last_action_epoch_ = static_cast<long long>(std::time(nullptr));
        /* 只解析新城市：key 不一致时 Fetch 会重新 geocode */
        data_.valid = false;
        status_ = Status::kIdle;
        error_.clear();
        if (city_history_.empty() || city_history_.back() != city) {
            city_history_.push_back(city);
            if (city_history_.size() > 8) {
                city_history_.erase(city_history_.begin());
            }
        }
        ++revision_;
    }
    RequestRefresh(true);
}

/* 兼容旧调用：语音「查北京天气」按临时查询处理 */
void WeatherApp::SetCity(const std::string& city) { QueryCity(city); }

void WeatherApp::SetLocalCity(const std::string& city) {
    if (city.empty()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        local_city_ = city;
        city_ = city;
        city_manual_ = true;
        located_ = true;
        temporary_ = false;
        last_action_epoch_ = 0;
        has_coords_ = false;
        coords_city_key_.clear();
        resolved_city_.clear();
        resolved_region_.clear();
        if (city_history_.empty() || city_history_.back() != city) {
            city_history_.push_back(city);
            if (city_history_.size() > 8) {
                city_history_.erase(city_history_.begin());
            }
        }
        data_.valid = false;
        status_ = Status::kIdle;
        error_.clear();
        ++revision_;
    }
#ifdef ESP_PLATFORM
    Settings settings("weather", true);
    settings.SetString("city", city);
#endif
    RequestRefresh(true);
}

void WeatherApp::ReturnToLocal() {
    bool already_local_ready = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string target = local_city_.empty() ? city_ : local_city_;
        const bool same_city = (city_ == target);
        if (!temporary_ && same_city && data_.valid && status_ != Status::kError) {
            already_local_ready = true;
        } else {
            city_ = target;
            temporary_ = false;
            last_action_epoch_ = 0;
            if (coords_city_key_ != target) {
                has_coords_ = false;
            }
            if (!same_city) {
                data_.valid = false;
                status_ = Status::kIdle;
            }
            ++revision_;
        }
    }
    RequestRefresh(!already_local_ready);
}

void WeatherApp::StepCity(int delta) {
    std::string target;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (city_history_.size() < 2) {
            return;
        }
        int current = 0;
        for (size_t i = 0; i < city_history_.size(); ++i) {
            if (city_history_[i] == city_) {
                current = static_cast<int>(i);
                break;
            }
        }
        int next = current + delta;
        if (next < 0) {
            next = static_cast<int>(city_history_.size()) - 1;
        }
        if (next >= static_cast<int>(city_history_.size())) {
            next = 0;
        }
        target = city_history_[static_cast<size_t>(next)];
    }
    QueryCity(target);
}

void WeatherApp::SetTemporaryReturnSeconds(int seconds) {
    std::lock_guard<std::mutex> lock(mutex_);
    temporary_return_seconds_ = seconds > 0 ? seconds : kTemporaryReturnSeconds;
}

void WeatherApp::Tick() {
    long long idle = 0;
    int limit = kTemporaryReturnSeconds;
    bool temporary = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        temporary = temporary_;
        limit = temporary_return_seconds_;
        if (temporary_ && last_action_epoch_ > 0) {
            idle = static_cast<long long>(std::time(nullptr)) - last_action_epoch_;
        }
    }
    if (temporary && idle >= limit) {
        ESP_LOGI(kTag, "temporary city idle %lld s, returning to local", idle);
        ReturnToLocal();
    }
}

int WeatherApp::SecondsUntilLocalReturn() const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!temporary_ || last_action_epoch_ <= 0) {
        return 0;
    }
    const long long idle = static_cast<long long>(std::time(nullptr)) - last_action_epoch_;
    const long long left = static_cast<long long>(temporary_return_seconds_) - idle;
    return left > 0 ? static_cast<int>(left) : 0;
}

std::string WeatherApp::City() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return city_;
}

std::string WeatherApp::LocalCity() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return local_city_.empty() ? city_ : local_city_;
}

bool WeatherApp::IsTemporary() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return temporary_;
}

std::vector<std::string> WeatherApp::CityHistory() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return city_history_;
}

bool WeatherApp::CityManual() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return city_manual_;
}

WeatherApp::Status WeatherApp::GetStatus() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return status_;
}

WeatherApp::Data WeatherApp::GetData() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return data_;
}

std::string WeatherApp::Error() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return error_;
}

WeatherApp::Snapshot WeatherApp::GetSnapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    Snapshot snapshot;
    snapshot.status = status_;
    snapshot.data = data_;
    snapshot.error = error_;
    return snapshot;
}

unsigned WeatherApp::Revision() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return revision_;
}

void WeatherApp::SetNetworkReadyChecker(std::function<bool()> checker) {
    std::lock_guard<std::mutex> lock(mutex_);
    network_ready_ = std::move(checker);
}

bool WeatherApp::RequestRefresh(bool force) {
    /* 网络就绪检查放在锁外调用：checker 可能查询 Application 状态。 */
    std::function<bool()> checker;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        checker = network_ready_;
    }
    if (checker && !checker()) {
        return false;
    }

    std::string city;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!initialized_) {
            initialized_ = true;  // 允许未显式 Initialize 时直接使用
        }
        if (fetching_) {
            if (!force) {
                return false;
            }
            /* 已有请求在跑：让它的结果作废，收尾时按最新城市自动补跑一次。
             * 否则切换城市后旧请求仍会写回旧城市数据。 */
            pending_refresh_ = true;
            ++request_epoch_;
            return false;
        }
        const std::time_t now = std::time(nullptr);
        const long long since = static_cast<long long>(now) - last_fetch_epoch_;
        // 有数据时按新鲜度节流；失败过则至少等 60 秒再重试，避免每秒重试打满请求
        const long long min_gap = data_.valid ? kFreshSeconds : 60;
        if (!force && last_fetch_epoch_ != 0 && since < min_gap) {
            return false;
        }
        fetching_ = true;
        pending_refresh_ = false;
        ++request_epoch_;
        status_ = Status::kLoading;
        error_.clear();
        ++revision_;
        city = city_;
    }
    ESP_LOGI(kTag, "refresh weather for %s", city.c_str());

    bool started = false;
#ifdef ESP_PLATFORM
    auto fetch_fn = [](void* arg) {
        static_cast<WeatherApp*>(arg)->Fetch();
        vTaskDelete(nullptr);
    };
    started = xTaskCreateWithCaps(fetch_fn, "weather_fetch", 8192, this, 4, nullptr,
                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
    if (!started) {
        started = xTaskCreate(fetch_fn, "weather_fetch", 8192, this, 4, nullptr) == pdPASS;
    }
#else
    std::thread([this]() { Fetch(); }).detach();
    started = true;
#endif
    if (!started) {
        std::lock_guard<std::mutex> lock(mutex_);
        fetching_ = false;
        status_ = Status::kError;
        error_ = "创建天气请求任务失败";
        ++revision_;
    }
    return started;
}

bool WeatherApp::FinishFetch(unsigned epoch, bool ok, const std::string& error, const Data* data) {
    bool rerun = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (epoch != request_epoch_) {
            /* 过期结果：不写回；若期间又请求过，立即补跑最新城市。 */
            fetching_ = false;
            rerun = pending_refresh_;
            pending_refresh_ = false;
        } else {
            fetching_ = false;
            pending_refresh_ = false;
            last_fetch_epoch_ = static_cast<long long>(std::time(nullptr));
            if (ok && data != nullptr) {
                data_ = *data;
                status_ = Status::kReady;
                error_.clear();
                ESP_LOGI(kTag, "weather ok: %s %.1fC %s", data_.city.c_str(), data_.temp_c,
                         data_.desc.c_str());
            } else if (data_.valid && (data_.city == city_ || data_.city == resolved_city_)) {
                /* 后台静默刷新失败但当前城市已有有效缓存：保留缓存可用，不误报「查不到」 */
                status_ = Status::kReady;
                error_.clear();
                ESP_LOGW(kTag, "weather refresh failed (%s), keeping cached %s", error.c_str(),
                         data_.city.c_str());
            } else {
                status_ = Status::kError;
                error_ = error;
                ESP_LOGW(kTag, "weather failed: %s", error.c_str());
            }
            ++revision_;
        }
    }
    return rerun;
}

void WeatherApp::Fetch() {
    std::string city;
    HttpGetter getter;
    unsigned epoch = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        city = city_;
        getter = getter_;
        epoch = request_epoch_;
    }
    /* 统一收尾：代次过期不写回结果，需要时自动补跑最新请求。 */
    auto finish = [&](bool ok, const std::string& err, const Data* data) {
        if (FinishFetch(epoch, ok, err, data)) {
            RequestRefresh(true);
        }
    };
#ifdef ESP_PLATFORM
    if (!getter) {
        getter = DefaultHttpGet;
    }
#endif
    if (!getter) {
        finish(false, "未配置 HTTP 请求实现", nullptr);
        return;
    }

    std::string error;
    Data data;
    bool ok = false;

    double lat = 0;
    double lon = 0;
    bool have_coords = false;
    std::string display_city = city;
    std::string display_region;
    bool manual = false;
    bool located = false;
    bool stale = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stale = (epoch != request_epoch_);
        if (!stale) {
            manual = city_manual_;
            located = located_;
            /* 按城市名缓存坐标：切换城市时必须重新 geocode，不能复用上一城市的坐标 */
            if (has_coords_ && coords_city_key_ == city) {
                lat = lat_;
                lon = lon_;
                have_coords = true;
                display_city = resolved_city_.empty() ? city_ : resolved_city_;
                display_region = resolved_region_;
            }
        }
    }
    if (stale) {
        finish(false, std::string(), nullptr);
        return;
    }

    if (!have_coords) {
        std::string name;
        std::string region;
        bool resolved = false;
        bool from_ip = false;
        /* 未手动指定城市时先按 IP 定位；失败不永久锁死 located_，网络恢复后仍可再定位 */
        if (!manual && !located) {
            resolved = LocateByIp(lat, lon, name, region, error);
            from_ip = resolved;
            if (resolved) {
                std::lock_guard<std::mutex> lock(mutex_);
                located_ = true;
            } else {
                ESP_LOGW(kTag, "ip locate failed: %s（回退默认城市）", error.c_str());
                error.clear();
            }
        }
        if (!resolved) {
            resolved = ResolveCity(city, lat, lon, name, region, error);
        }
        if (!resolved) {
            finish(false, error, nullptr);
            ESP_LOGW(kTag, "geocode failed: %s", error.c_str());
            return;
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (epoch != request_epoch_) {
                stale = true;
            } else {
                lat_ = lat;
                lon_ = lon;
                has_coords_ = true;
                coords_city_key_ = city;
                resolved_city_ = name;
                resolved_region_ = region;
                if (!manual) {
                    city_ = name; /* 中文名回写当前城市 */
                }
                /* 只有 IP 自动定位、首次设置或常驻城市仍是原始别名时才改常驻城市；
                 * 显式查询其它城市时绝不能把常驻城市也改掉。 */
                if (from_ip || local_city_.empty() || local_city_ == city) {
                    local_city_ = name;
                }
                display_city = name;
                display_region = region;
            }
        }
        if (stale) {
            finish(false, std::string(), nullptr);
            return;
        }
        ESP_LOGI(kTag, "location: %s %s (%.3f, %.3f)%s", name.c_str(), region.c_str(), lat, lon,
                 from_ip ? " [ip]" : (manual ? "" : " [city]"));
    }

    ok = FetchForecast(lat, lon, display_city, display_region, data, error);
    if (ok) {
        /* 主天气一回来立刻置为 kReady，让小智语音查询秒级拿到完整天气，
         * 不被可选的空气质量第二次 HTTPS 请求阻塞 2~8 秒；空气质量稍后静默补全。 */
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (epoch == request_epoch_) {
                data_ = data;
                status_ = Status::kReady;
                error_.clear();
                ++revision_;
            }
        }
        FetchAirQuality(lat, lon, data);
    }
    finish(ok, error, &data);
}

bool WeatherApp::ResolveCity(const std::string& city, double& lat, double& lon, std::string& name,
                             std::string& region, std::string& error) {
    HttpGetter getter;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        getter = getter_;
    }
#ifdef ESP_PLATFORM
    if (!getter) {
        getter = DefaultHttpGet;
    }
#endif
    if (!getter) {
        error = "未配置 HTTP 请求实现";
        return false;
    }

    const std::string url =
        std::string(kGeoUrl) + "?name=" + UrlEncode(city) + "&count=1&language=zh&format=json";
    std::string body;
    if (!getter(url, body, error)) {
        error = "城市解析请求失败：" + error;
        return false;
    }
    cJSON* root = cJSON_Parse(body.c_str());
    if (root == nullptr) {
        error = "城市解析响应不是合法 JSON";
        return false;
    }
    const cJSON* results = cJSON_GetObjectItem(root, "results");
    const cJSON* first = cJSON_IsArray(results) ? cJSON_GetArrayItem(results, 0) : nullptr;
    if (first == nullptr) {
        cJSON_Delete(root);
        error = "未找到城市：" + city;
        return false;
    }
    lat = JsonNumber(first, "latitude", 0);
    lon = JsonNumber(first, "longitude", 0);
    name = JsonText(first, "name");
    /* 优先取更细的行政区（admin3 = 区县），与原型「深圳·南山区」一致；
     * 与城市名重复的（例如 郑州 / 郑州市）直接跳过。 */
    region.clear();
    for (const char* key : {"admin3", "admin2", "admin1"}) {
        const std::string value = JsonText(first, key);
        if (value.empty() || value == name) {
            continue;
        }
        if (value.find(name) != std::string::npos || name.find(value) != std::string::npos) {
            continue;
        }
        region = value;
        break;
    }
    cJSON_Delete(root);
    if (lat == 0 && lon == 0) {
        error = "城市坐标无效：" + city;
        return false;
    }
    return true;
}

bool WeatherApp::LocateByIp(double& lat, double& lon, std::string& name, std::string& region,
                            std::string& error) {
    HttpGetter getter;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        getter = getter_;
    }
#ifdef ESP_PLATFORM
    if (!getter) {
        getter = DefaultHttpGet;
    }
#endif
    if (!getter) {
        error = "未配置 HTTP 请求实现";
        return false;
    }

    std::string body;
    if (!getter(kIpGeoUrl, body, error)) {
        error = "IP 定位请求失败：" + error;
        return false;
    }
    cJSON* root = cJSON_Parse(body.c_str());
    if (root == nullptr) {
        error = "IP 定位响应不是合法 JSON";
        return false;
    }
    const bool success = JsonBool(root, "success");
    const std::string city = JsonText(root, "city");
    const double ip_lat = JsonNumber(root, "latitude", 0);
    const double ip_lon = JsonNumber(root, "longitude", 0);
    cJSON_Delete(root);
    if (!success || city.empty() || ip_lat == 0) {
        error = "IP 定位没有返回城市";
        return false;
    }

    /* 定位接口给的是英文城市名，再用 geocoding 换中文名 + 区县，并取更准的坐标 */
    double geo_lat = 0;
    double geo_lon = 0;
    std::string geo_name;
    std::string geo_region;
    std::string geo_error;
    if (ResolveCity(city, geo_lat, geo_lon, geo_name, geo_region, geo_error)) {
        lat = geo_lat;
        lon = geo_lon;
        name = geo_name;
        region = geo_region;
        return true;
    }
    /* geocoding 失败就退回 IP 给的坐标和英文名 */
    lat = ip_lat;
    lon = ip_lon;
    name = city;
    region.clear();
    return true;
}

bool WeatherApp::FetchForecast(double lat, double lon, const std::string& city,
                               const std::string& region, Data& out, std::string& error) {
    HttpGetter getter;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        getter = getter_;
    }
#ifdef ESP_PLATFORM
    if (!getter) {
        getter = DefaultHttpGet;
    }
#endif
    if (!getter) {
        error = "未配置 HTTP 请求实现";
        return false;
    }

    char url[768];
    std::snprintf(url, sizeof(url),
                  "%s?latitude=%.4f&longitude=%.4f"
                  "&current=temperature_2m,apparent_temperature,relative_humidity_2m,"
                  "weather_code,wind_speed_10m,wind_direction_10m"
                  "&hourly=temperature_2m,weather_code"
                  "&daily=temperature_2m_max,temperature_2m_min,weather_code"
                  "&timezone=auto&forecast_days=%d",
                  kForecastUrl, lat, lon, kDayCount);

    std::string body;
    if (!getter(url, body, error)) {
        error = "天气请求失败：" + error;
        return false;
    }
    cJSON* root = cJSON_Parse(body.c_str());
    if (root == nullptr) {
        error = "天气响应不是合法 JSON";
        return false;
    }

    const cJSON* current = cJSON_GetObjectItem(root, "current");
    if (!cJSON_IsObject(current)) {
        cJSON_Delete(root);
        error = "天气响应缺少 current 字段";
        return false;
    }
    out = Data();
    out.valid = true;
    out.city = city;
    out.region = region;
    out.temp_c = JsonNumber(current, "temperature_2m", 0);
    out.feels_like_c = JsonNumber(current, "apparent_temperature", out.temp_c);
    out.humidity = JsonInt(current, "relative_humidity_2m", -1);
    out.code = JsonInt(current, "weather_code", -1);
    out.desc = DescribeCode(out.code);
    out.observed = ShortTime(JsonText(current, "time"));
    out.fetched = FormatClock(std::time(nullptr));
    out.wind_kmh = JsonNumber(current, "wind_speed_10m", -1);
    out.wind_dir_deg = JsonInt(current, "wind_direction_10m", -1);
    if (out.wind_kmh >= 0) {
        const int level = BeaufortLevel(out.wind_kmh);
        const char* dir = WindDirName(out.wind_dir_deg);
        char wind[48];
        std::snprintf(wind, sizeof(wind), "%s %d 级", dir != nullptr ? dir : "", level);
        out.wind_text = wind;
    }

    /* 逐小时：从 current.time 对应的那一小时开始取 7 条 */
    const cJSON* hourly = cJSON_GetObjectItem(root, "hourly");
    if (cJSON_IsObject(hourly)) {
        const cJSON* times = cJSON_GetObjectItem(hourly, "time");
        const cJSON* temps = cJSON_GetObjectItem(hourly, "temperature_2m");
        const cJSON* codes = cJSON_GetObjectItem(hourly, "weather_code");
        const int count = cJSON_IsArray(times) ? cJSON_GetArraySize(times) : 0;
        const std::string now_iso = JsonText(current, "time");
        int start = -1;
        for (int i = 0; i < count; ++i) {
            const cJSON* item = cJSON_GetArrayItem(times, i);
            if (cJSON_IsString(item) && item->valuestring != nullptr &&
                now_iso == item->valuestring) {
                start = i;
                break;
            }
        }
        if (start < 0) {
            /* current.time 可能是 15 分钟粒度，退化成按小时前缀匹配 */
            const std::string prefix = now_iso.size() >= 13 ? now_iso.substr(0, 13) : now_iso;
            for (int i = 0; i < count; ++i) {
                const cJSON* item = cJSON_GetArrayItem(times, i);
                if (cJSON_IsString(item) && item->valuestring != nullptr &&
                    std::string(item->valuestring).compare(0, prefix.size(), prefix) == 0) {
                    start = i;
                    break;
                }
            }
        }
        if (start >= 0) {
            for (int i = start; i < count && static_cast<int>(out.hourly.size()) < kHourlyCount;
                 ++i) {
                const cJSON* time_item = cJSON_GetArrayItem(times, i);
                const cJSON* temp_item = cJSON_GetArrayItem(temps, i);
                const cJSON* code_item = cJSON_GetArrayItem(codes, i);
                if (!cJSON_IsString(time_item) || !cJSON_IsNumber(temp_item)) {
                    continue;
                }
                Hourly entry;
                entry.temp_c = temp_item->valuedouble;
                entry.code = cJSON_IsNumber(code_item) ? code_item->valueint : -1;
                if (out.hourly.empty()) {
                    entry.label = "现在";
                } else {
                    const std::string hhmm = ShortTime(time_item->valuestring);
                    entry.label = (hhmm.size() >= 2 ? hhmm.substr(0, 2) : hhmm) + "时";
                }
                out.hourly.push_back(entry);
            }
        }
    }

    /* 未来四天 */
    const cJSON* daily = cJSON_GetObjectItem(root, "daily");
    if (cJSON_IsObject(daily)) {
        const cJSON* dates = cJSON_GetObjectItem(daily, "time");
        const cJSON* maxs = cJSON_GetObjectItem(daily, "temperature_2m_max");
        const cJSON* mins = cJSON_GetObjectItem(daily, "temperature_2m_min");
        const cJSON* codes = cJSON_GetObjectItem(daily, "weather_code");
        const int count = cJSON_IsArray(dates) ? cJSON_GetArraySize(dates) : 0;
        static const char* kLabels[3] = {"今天", "明天", "后天"};
        for (int i = 0; i < count && static_cast<int>(out.days.size()) < kDayCount; ++i) {
            const cJSON* max_item = cJSON_GetArrayItem(maxs, i);
            const cJSON* min_item = cJSON_GetArrayItem(mins, i);
            const cJSON* code_item = cJSON_GetArrayItem(codes, i);
            const cJSON* date_item = cJSON_GetArrayItem(dates, i);
            if (!cJSON_IsNumber(max_item) || !cJSON_IsNumber(min_item)) {
                continue;
            }
            Day day;
            day.max_c = max_item->valuedouble;
            day.min_c = min_item->valuedouble;
            day.code = cJSON_IsNumber(code_item) ? code_item->valueint : -1;
            if (i < 3) {
                day.label = kLabels[i];
            } else {
                const char* weekday =
                    cJSON_IsString(date_item) ? WeekdayOfDate(date_item->valuestring) : "";
                day.label = weekday != nullptr && weekday[0] != '\0' ? weekday : "周?";
            }
            out.days.push_back(day);
            if (i == 0) {
                out.temp_max_c = day.max_c;
                out.temp_min_c = day.min_c;
            }
        }
    }
    cJSON_Delete(root);
    return true;
}

void WeatherApp::FetchAirQuality(double lat, double lon, Data& out) {
    HttpGetter getter;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        getter = getter_;
    }
#ifdef ESP_PLATFORM
    if (!getter) {
        getter = DefaultHttpGet;
    }
#endif
    if (!getter) {
        return;
    }

    char url[512];
    std::snprintf(url, sizeof(url), "%s?latitude=%.4f&longitude=%.4f&current=us_aqi", kAirUrl, lat,
                  lon);
    std::string body;
    std::string error;
    if (!getter(url, body, error) || body.empty()) {
        ESP_LOGW(kTag, "air quality skipped: %s", error.c_str());
        return;
    }
    cJSON* root = cJSON_Parse(body.c_str());
    if (root == nullptr) {
        ESP_LOGW(kTag, "air quality response is not valid JSON");
        return;
    }
    const cJSON* current = cJSON_GetObjectItem(root, "current");
    const int aqi = cJSON_IsObject(current) ? JsonInt(current, "us_aqi", -1) : -1;
    cJSON_Delete(root);
    if (aqi < 0) {
        return;
    }
    const char* text = AqiText(aqi);
    out.aqi = aqi;
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%s（%d）", text, aqi);
    out.aqi_text = buffer;
}

int WeatherApp::Beaufort(double kmh) { return BeaufortLevel(kmh); }

const char* WeatherApp::DescribeCode(int code) {
    // WMO Weather interpretation codes
    switch (code) {
        case 0:
            return "晴";
        case 1:
            return "晴间多云";
        case 2:
            return "多云";
        case 3:
            return "阴";
        case 45:
        case 48:
            return "雾";
        case 51:
        case 53:
        case 55:
            return "毛毛雨";
        case 56:
        case 57:
            return "冻毛毛雨";
        case 61:
            return "小雨";
        case 63:
            return "中雨";
        case 65:
            return "大雨";
        case 66:
        case 67:
            return "冻雨";
        case 71:
            return "小雪";
        case 73:
            return "中雪";
        case 75:
            return "大雪";
        case 77:
            return "米雪";
        case 80:
            return "阵雨";
        case 81:
            return "强阵雨";
        case 82:
            return "暴雨";
        case 85:
            return "阵雪";
        case 86:
            return "强阵雪";
        case 95:
            return "雷阵雨";
        case 96:
        case 99:
            return "雷阵雨伴冰雹";
        default:
            return "未知";
    }
}
