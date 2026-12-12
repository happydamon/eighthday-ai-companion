#ifndef WEATHER_APP_H
#define WEATHER_APP_H

#include <functional>
#include <mutex>
#include <string>
#include <vector>

// 天气查询业务核心（与 UI 解耦）。
//
// 数据源：Open-Meteo（https://open-meteo.com），无需 API Key。
//   - geocoding：城市名 -> 经纬度（按城市缓存）；
//   - forecast：current（温度/体感/湿度/风）+ hourly + daily；
//   - air-quality：current=us_aqi（失败时为空，不影响主天气）。
//
// 状态模型：
//   - local_city_：默认所在地（IP 自动定位或用户手动设置的常驻城市）；
//   - current_city_：屏幕当前显示的城市；
//   - temporary_：当前是否为临时查询；
//   - last_action_epoch_：最近一次天气操作时间；临时查询超过 5 分钟自动返回本地。
//
// 线程模型：请求在后台线程执行，Tick() 由 UI 主循环每秒调用，绝不阻塞。
class WeatherApp {
public:
    enum class Status { kIdle, kLoading, kReady, kError };

    struct Hourly {
        std::string label;
        double temp_c = 0;
        int code = -1;
    };

    struct Day {
        std::string label;
        double min_c = 0;
        double max_c = 0;
        int code = -1;
    };

    struct Data {
        bool valid = false;
        std::string city;
        std::string region;
        double temp_c = 0;
        double feels_like_c = 0;   // 体感温度
        double temp_max_c = 0;
        double temp_min_c = 0;
        int humidity = -1;
        int code = -1;
        std::string desc;
        std::string aqi_text;      // "空气质量 优 / 良 / ..."
        int aqi = -1;              // US AQI，-1 表示暂未获取
        std::string observed;
        std::string fetched;
        double wind_kmh = -1;
        int wind_dir_deg = -1;
        std::string wind_text;
        std::string wind_direction;  // "东南风"
        std::vector<Hourly> hourly;
        std::vector<Day> days;
    };

    using HttpGetter = std::function<bool(const std::string& url, std::string& body,
                                          std::string& error)>;

    static WeatherApp& GetInstance();

    void Initialize();
    void SetHttpGetter(HttpGetter getter);

    /* 查询城市（临时状态）：语音「看看北京天气」/「上海今天天气怎么样」 */
    void QueryCity(const std::string& city);
    /* 兼容旧调用：按临时查询处理 */
    void SetCity(const std::string& city);
    /* 设置常驻城市（永久生效，写入 NVS）：语音「把常驻城市设为北京」 */
    void SetLocalCity(const std::string& city);
    /* 立即返回默认所在地 */
    void ReturnToLocal();
    /* 上一个/下一个历史城市 */
    void StepCity(int delta);

    std::string City() const;         /* 当前显示城市 */
    std::string LocalCity() const;    /* 默认所在地 */
    bool IsTemporary() const;
    bool CityManual() const;
    std::vector<std::string> CityHistory() const;
    int SecondsUntilLocalReturn() const; /* <=0 表示不处于临时状态 */

    /* 仅用于 PC 验收：缩短"临时城市自动返回本地"等待时间；固件端保持 5 分钟 */
    void SetTemporaryReturnSeconds(int seconds);

    /* 每秒调用：5 分钟无天气操作自动切回本地，不会阻塞其它功能 */
    void Tick();

    /* 一次性快照：status/data/error 在同一把锁内取出，避免渲染时三者互相矛盾。 */
    struct Snapshot {
        Status status = Status::kIdle;
        Data data;
        std::string error;
    };

    /* 返回本次是否真的发起了请求；网络未就绪/正在请求/被节流都会返回 false。 */
    bool RequestRefresh(bool force = false);
    /* 网络就绪检查：未就绪时 RequestRefresh 直接返回，绝不创建 HTTP 任务。
     * 解决冷启动 lwIP 未初始化就发请求触发 "Invalid mbox" 断言的问题。 */
    void SetNetworkReadyChecker(std::function<bool()> checker);

    Status GetStatus() const;
    Data GetData() const;
    std::string Error() const;
    Snapshot GetSnapshot() const;
    unsigned Revision() const;

    static const char* DescribeCode(int code);
    static int Beaufort(double kmh);

    static constexpr int kFreshSeconds = 10 * 60;
    static constexpr int kTemporaryReturnSeconds = 5 * 60;

private:
    WeatherApp() = default;
    ~WeatherApp() = default;
    WeatherApp(const WeatherApp&) = delete;
    WeatherApp& operator=(const WeatherApp&) = delete;

    void Fetch();
    /* 请求收尾：只有 epoch 仍是最新时才写回结果；返回 true 表示需要立即补跑一次。 */
    bool FinishFetch(unsigned epoch, bool ok, const std::string& error, const Data* data);
    bool ResolveCity(const std::string& city, double& lat, double& lon, std::string& name,
                     std::string& region, std::string& error);
    bool LocateByIp(double& lat, double& lon, std::string& name, std::string& region,
                    std::string& error);
    bool FetchForecast(double lat, double lon, const std::string& city, const std::string& region,
                       Data& out, std::string& error);
    void FetchAirQuality(double lat, double lon, Data& out);

    mutable std::mutex mutex_;
    Status status_ = Status::kIdle;
    Data data_;
    std::string error_;
    std::string city_ = "北京";       /* 当前显示城市 */
    std::string local_city_;          /* 默认所在地 */
    bool temporary_ = false;
    long long last_action_epoch_ = 0;
    int temporary_return_seconds_ = kTemporaryReturnSeconds;
    std::vector<std::string> city_history_;
    bool city_manual_ = false;
    bool located_ = false;
    std::string resolved_city_;
    std::string resolved_region_;
    double lat_ = 0;
    double lon_ = 0;
    bool has_coords_ = false;
    std::string coords_city_key_;
    bool initialized_ = false;
    bool fetching_ = false;
    /* 请求代次：切换城市/强制刷新会 +1，旧请求回来时代次不符就丢弃结果。 */
    unsigned request_epoch_ = 0;
    bool pending_refresh_ = false;
    std::function<bool()> network_ready_;
    long long last_fetch_epoch_ = 0;
    unsigned revision_ = 0;
    HttpGetter getter_;
};

#endif  // WEATHER_APP_H
