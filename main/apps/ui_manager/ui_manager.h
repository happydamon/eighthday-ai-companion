#ifndef UI_MANAGER_H
#define UI_MANAGER_H

#include <lvgl.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

// 单个功能页的接口。页面在 Create() 中把 UI 构建到 parent 容器内。
// 页面对象由 UiManager 持有，生命周期与 UiManager 相同。
class UiPage {
public:
    virtual ~UiPage() = default;
    virtual const char* Id() const = 0;
    virtual const char* Title() const { return Id(); }
    virtual void Create(lv_obj_t* parent) = 0;
    virtual void OnShow() {}
    virtual void OnHide() {}
};

// 轻量页面：把「在 parent 下创建 UI」的函数包装成 UiPage，避免为每个页面都写一个类。
class LambdaUiPage : public UiPage {
public:
    LambdaUiPage(std::string id, std::string title, std::function<void(lv_obj_t*)> create_fn)
        : id_(std::move(id)), title_(std::move(title)), create_fn_(std::move(create_fn)) {}

    const char* Id() const override { return id_.c_str(); }
    const char* Title() const override { return title_.c_str(); }
    void Create(lv_obj_t* parent) override {
        if (create_fn_) {
            create_fn_(parent);
        }
    }

private:
    std::string id_;
    std::string title_;
    std::function<void(lv_obj_t*)> create_fn_;
};

// 极简 LVGL 页面路由。
//
// 设计原则（不侵入小智原有 UI）：
//   - 在 root（通常是 lv_screen_active()）上创建一个全屏覆盖层 pages_layer_，
//     平时隐藏；进入功能页时显示覆盖层，完全遮住原有表情/状态栏/字幕。
//   - 每个页面拥有一个独立容器，惰性创建、按需显隐，不修改原有 UI 对象。
//   - 所有导航接口内部加 LVGL 锁（esp_lvgl_port 使用递归锁，触摸回调内调用安全），
//     因此可从触摸事件、主任务或后台任务调用。
class UiManager {
public:
    static UiManager& GetInstance();

    // 在 root 上创建覆盖层。需在 LVGL 已初始化、并已持有 LVGL 锁时调用。
    void Initialize(lv_obj_t* root);

    // 注册页面（不创建 UI，首次显示时惰性创建）。需在 Initialize 后调用。
    void RegisterPage(std::unique_ptr<UiPage> page);
    void RegisterPage(const std::string& id, const std::string& title,
                      std::function<void(lv_obj_t*)> create_fn);

    // 导航。内部加 LVGL 锁，可从任意任务调用。
    // force=true 用于程序/MCP 主动切页，不受触摸防抖窗口拦截。
    void ShowPage(const std::string& id, bool force = false);
    void ShowLauncher();
    void ShowHome();
    void Back();

    // 右滑返回（原型交互）：由覆盖层的手势事件调用；主页左滑进入 AI 对话。
    void HandleGesture();

    // 全局隐藏钩子：任意页面隐藏（切换、返回、回主页）时调用，供 app_ui
    // 关闭 modal 等浮层。UiManager 自身不实现任何 modal 逻辑。
    // 内部加 LVGL 锁，可从任意任务注册；重复注册会覆盖旧回调。
    using GlobalHideCallback = std::function<void()>;
    void SetGlobalHideCallback(GlobalHideCallback callback);

    // 实时换肤重建：销毁所有已缓存页面容器，调用 before_rebuild 清理旧指针，
    // 更新底层背景色，并立即重建当前可见页面（须通过 lv_async_call 异步触发）。
    void RebuildAllPages(std::function<void()> before_rebuild, lv_color_t layer_bg);

    // 全局交互活跃钩子（如供真机板级代码唤醒 PowerSaveTimer）。
    using ActivityCallback = std::function<void()>;
    void SetActivityCallback(ActivityCallback callback);
    void NotifyUserActivity();

    bool IsInitialized() const { return initialized_.load(); }
    bool IsPageVisible() const;
    std::string CurrentPageId() const;
    lv_obj_t* OverlayLayer() const { return pages_layer_; }

    static constexpr const char* kLauncherPageId = "launcher";
    static constexpr const char* kHomePageId = "home";

private:
    UiManager() = default;
    UiManager(const UiManager&) = delete;
    UiManager& operator=(const UiManager&) = delete;

    struct PageEntry {
        std::unique_ptr<UiPage> page;
        lv_obj_t* container = nullptr;
        bool created = false;
    };

    // 导航防抖窗口：过滤触摸连点，覆盖 150ms 切页动画。
    static constexpr uint32_t kNavigationDebounceMs = 200;
    static constexpr size_t kMaxStackDepth = 16;

    PageEntry* Find(const std::string& id);
    void CreateContainer(PageEntry& entry);                       // 调用方需持有 LVGL 锁
    void ShowPageLocked(const std::string& id, bool push_stack);  // 调用方需持有 LVGL 锁
    void HideCurrentLocked();                                     // 调用方需持有 LVGL 锁
    bool CanNavigate();                                           // 调用方需持有 LVGL 锁
    void SetState(const std::string& page_id, bool visible);

    std::atomic<bool> initialized_{false};
    mutable std::mutex state_mutex_;
    lv_obj_t* root_ = nullptr;
    lv_obj_t* pages_layer_ = nullptr;
    int width_ = 0;
    int height_ = 0;
    std::vector<PageEntry> pages_;
    std::vector<std::string> stack_;
    std::string current_page_;
    bool page_visible_ = false;
    uint32_t last_navigation_time_ = 0;
    GlobalHideCallback global_hide_callback_;
    ActivityCallback activity_callback_;
};

#endif  // UI_MANAGER_H
