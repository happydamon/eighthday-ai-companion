#include "ui_manager.h"

#include <esp_log.h>
#include <esp_lvgl_port.h>

namespace {
constexpr const char* kTag = "UiManager";
constexpr uint32_t kLockTimeoutMs = 3000;

/* 轻量页面滑入动画：只改 X 坐标，不做全屏容器透明度混合（避免 LVGL 9 分配 480×480
 * 离屏图层缓冲区导致 QSPI 帧率骤降与内存峰值飙升）。 */
constexpr int kEnterOffsetX = 28;
constexpr int kAnimInMs = 150;

class LvglLockGuard {
public:
    explicit LvglLockGuard(uint32_t timeout_ms = kLockTimeoutMs)
        : locked_(lvgl_port_lock(timeout_ms)) {
        if (!locked_) {
            ESP_LOGW(kTag, "Failed to acquire LVGL lock within %lu ms",
                     static_cast<unsigned long>(timeout_ms));
        }
    }

    ~LvglLockGuard() {
        if (locked_) {
            lvgl_port_unlock();
        }
    }

    explicit operator bool() const { return locked_; }

    LvglLockGuard(const LvglLockGuard&) = delete;
    LvglLockGuard& operator=(const LvglLockGuard&) = delete;

private:
    bool locked_ = false;
};

void AnimSetX(void* obj, int32_t value) {
    auto* target = static_cast<lv_obj_t*>(obj);
    if (target != nullptr && lv_obj_is_valid(target)) {
        lv_obj_set_x(target, value);
    }
}

void AnimateIn(lv_obj_t* obj) {
    if (obj == nullptr || !lv_obj_is_valid(obj)) {
        return;
    }
    lv_anim_delete(obj, nullptr);
    lv_obj_set_x(obj, kEnterOffsetX);

    lv_anim_t slide;
    lv_anim_init(&slide);
    lv_anim_set_var(&slide, obj);
    lv_anim_set_exec_cb(&slide, AnimSetX);
    lv_anim_set_values(&slide, kEnterOffsetX, 0);
    lv_anim_set_duration(&slide, kAnimInMs);
    lv_anim_set_path_cb(&slide, lv_anim_path_ease_out);
    lv_anim_start(&slide);
}

void HideContainerImmediately(lv_obj_t* obj) {
    if (obj == nullptr || !lv_obj_is_valid(obj)) {
        return;
    }
    lv_anim_delete(obj, nullptr);
    lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_x(obj, 0);
}
}  // namespace

UiManager& UiManager::GetInstance() {
    static UiManager instance;
    return instance;
}

bool UiManager::IsPageVisible() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return page_visible_;
}

std::string UiManager::CurrentPageId() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return current_page_;
}

void UiManager::SetState(const std::string& page_id, bool visible) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    current_page_ = page_id;
    page_visible_ = visible;
}

void UiManager::SetActivityCallback(ActivityCallback callback) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    activity_callback_ = std::move(callback);
}

void UiManager::NotifyUserActivity() {
    ActivityCallback cb;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        cb = activity_callback_;
    }
    if (cb) {
        cb();
    }
}

void UiManager::Initialize(lv_obj_t* root) {
    if (initialized_.load()) {
        ESP_LOGW(kTag, "Initialize() called twice, ignored");
        return;
    }
    if (root == nullptr) {
        ESP_LOGE(kTag, "Initialize() failed: root is null");
        return;
    }

    lv_display_t* disp = lv_display_get_default();
    if (disp == nullptr) {
        ESP_LOGE(kTag, "Initialize() failed: no default display");
        return;
    }
    width_ = lv_display_get_horizontal_resolution(disp);
    height_ = lv_display_get_vertical_resolution(disp);

    root_ = root;
    pages_layer_ = lv_obj_create(root);
    lv_obj_set_size(pages_layer_, width_, height_);
    lv_obj_set_style_radius(pages_layer_, 0, 0);
    lv_obj_set_style_pad_all(pages_layer_, 0, 0);
    lv_obj_set_style_border_width(pages_layer_, 0, 0);
    lv_obj_set_style_bg_color(pages_layer_, lv_color_hex(0xFBF2E8), 0);
    lv_obj_set_style_bg_opa(pages_layer_, LV_OPA_COVER, 0);
    lv_obj_set_scrollbar_mode(pages_layer_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_align(pages_layer_, LV_ALIGN_CENTER, 0, 0);
    // 覆盖层显示时拦截触摸，避免事件穿透到下方原 UI。
    lv_obj_add_flag(pages_layer_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(pages_layer_, LV_OBJ_FLAG_HIDDEN);
    // LVGL 9 默认带 LV_OBJ_FLAG_GESTURE_BUBBLE，手势会沿父链冒泡到 screen。
    // 清除标志后 LV_EVENT_GESTURE 停止投递到本覆盖层，避免 screen 上的原生手势抢占。
    lv_obj_clear_flag(pages_layer_, LV_OBJ_FLAG_GESTURE_BUBBLE);

    // 任意触摸按下即唤醒背光/休眠计时器（借助事件冒泡捕获）
    lv_obj_add_event_cb(
        pages_layer_, [](lv_event_t*) { UiManager::GetInstance().NotifyUserActivity(); },
        LV_EVENT_PRESSED, nullptr);

    // 右滑返回 / 主页左滑进入 AI 对话
    lv_obj_add_event_cb(
        pages_layer_, [](lv_event_t*) { UiManager::GetInstance().HandleGesture(); },
        LV_EVENT_GESTURE, nullptr);

    initialized_.store(true);
    ESP_LOGI(kTag, "Page layer initialized (%dx%d)", width_, height_);
}

void UiManager::RegisterPage(std::unique_ptr<UiPage> page) {
    if (page == nullptr) {
        return;
    }
    std::string id = page->Id();
    LvglLockGuard lock;
    if (!lock) {
        return;
    }
    bool replaced = false;
    for (auto& entry : pages_) {
        if (entry.page && id == entry.page->Id()) {
            ESP_LOGW(kTag, "Page '%s' already registered, replaced", id.c_str());
            if (entry.container != nullptr && lv_obj_is_valid(entry.container)) {
                lv_anim_delete(entry.container, nullptr);
                lv_obj_delete(entry.container);
            }
            entry.container = nullptr;
            entry.created = false;
            entry.page = std::move(page);
            replaced = true;
            break;
        }
    }
    if (!replaced) {
        PageEntry entry;
        entry.page = std::move(page);
        pages_.push_back(std::move(entry));
    }
}

void UiManager::RegisterPage(const std::string& id, const std::string& title,
                             std::function<void(lv_obj_t*)> create_fn) {
    RegisterPage(std::make_unique<LambdaUiPage>(id, title, std::move(create_fn)));
}

UiManager::PageEntry* UiManager::Find(const std::string& id) {
    for (auto& entry : pages_) {
        if (entry.page && id == entry.page->Id()) {
            return &entry;
        }
    }
    return nullptr;
}

void UiManager::CreateContainer(PageEntry& entry) {
    if (entry.container != nullptr && lv_obj_is_valid(entry.container)) {
        return;
    }
    entry.container = lv_obj_create(pages_layer_);
    lv_obj_set_size(entry.container, width_, height_);
    lv_obj_set_style_radius(entry.container, 0, 0);
    lv_obj_set_style_pad_all(entry.container, 0, 0);
    lv_obj_set_style_border_width(entry.container, 0, 0);
    lv_obj_set_style_bg_opa(entry.container, LV_OPA_TRANSP, 0);
    lv_obj_set_scrollbar_mode(entry.container, LV_SCROLLBAR_MODE_OFF);
    lv_obj_align(entry.container, LV_ALIGN_CENTER, 0, 0);
    lv_obj_add_flag(entry.container, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(entry.container, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(
        entry.container, [](lv_event_t*) { UiManager::GetInstance().NotifyUserActivity(); },
        LV_EVENT_PRESSED, nullptr);
    lv_obj_add_event_cb(
        entry.container, [](lv_event_t*) { UiManager::GetInstance().HandleGesture(); },
        LV_EVENT_GESTURE, nullptr);
    if (entry.page) {
        entry.page->Create(entry.container);
    }
    entry.created = true;
}

void UiManager::HideCurrentLocked() {
    const std::string cur = CurrentPageId();
    if (cur.empty()) {
        return;
    }
    PageEntry* current = Find(cur);
    if (current != nullptr && current->container != nullptr) {
        if (current->page) {
            current->page->OnHide();
        }
        HideContainerImmediately(current->container);
    }
    if (global_hide_callback_) {
        global_hide_callback_();
    }
}

void UiManager::ShowPageLocked(const std::string& id, bool push_stack) {
    const std::string prev = CurrentPageId();
    const bool visible = IsPageVisible();
    if (id == prev && visible) {
        return;
    }
    PageEntry* entry = Find(id);
    if (entry == nullptr) {
        ESP_LOGW(kTag, "ShowPage: unknown page '%s'", id.c_str());
        return;
    }
    CreateContainer(*entry);

    if (id == kHomePageId) {
        stack_.clear();
    } else if (push_stack && !prev.empty() && prev != id) {
        if (stack_.empty() || stack_.back() != prev) {
            stack_.push_back(prev);
            if (stack_.size() > kMaxStackDepth) {
                stack_.erase(stack_.begin());
            }
        }
    }

    HideCurrentLocked();

    lv_obj_clear_flag(entry->container, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(entry->container);
    if (visible && !prev.empty() && prev != id) {
        AnimateIn(entry->container);
    } else {
        lv_anim_delete(entry->container, nullptr);
        lv_obj_set_x(entry->container, 0);
    }

    /* 先更新路由状态再回调 OnShow：页面内部会检查 CurrentPageId()/IsPageVisible()。 */
    SetState(id, true);

    if (entry->page) {
        entry->page->OnShow();
    }

    if (pages_layer_ != nullptr && lv_obj_is_valid(pages_layer_)) {
        lv_obj_clear_flag(pages_layer_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(pages_layer_);
    }
}

bool UiManager::CanNavigate() {
    const uint32_t now = lv_tick_get();
    if (last_navigation_time_ != 0 && (now - last_navigation_time_) < kNavigationDebounceMs) {
        return false;
    }
    last_navigation_time_ = now;
    return true;
}

void UiManager::ShowPage(const std::string& id, bool force) {
    if (!initialized_.load()) {
        ESP_LOGW(kTag, "ShowPage('%s') before Initialize()", id.c_str());
        return;
    }
    LvglLockGuard lock;
    if (!lock) {
        return;
    }
    if (!force && !CanNavigate()) {
        return;
    }
    ShowPageLocked(id, true);
}

void UiManager::ShowLauncher() { ShowPage(kLauncherPageId, false); }

void UiManager::ShowHome() {
    if (!initialized_.load()) {
        return;
    }
    LvglLockGuard lock;
    if (!lock) {
        return;
    }
    HideCurrentLocked();
    if (pages_layer_ != nullptr && lv_obj_is_valid(pages_layer_)) {
        lv_obj_add_flag(pages_layer_, LV_OBJ_FLAG_HIDDEN);
    }
    stack_.clear();
    SetState("", false);
}

void UiManager::SetGlobalHideCallback(GlobalHideCallback callback) {
    if (!initialized_.load()) {
        global_hide_callback_ = std::move(callback);
        return;
    }
    LvglLockGuard lock;
    if (!lock) {
        return;
    }
    global_hide_callback_ = std::move(callback);
}

void UiManager::RebuildAllPages(std::function<void()> before_rebuild, lv_color_t layer_bg) {
    if (!initialized_.load()) {
        return;
    }
    LvglLockGuard lock;
    if (!lock) {
        return;
    }
    const std::string cur = CurrentPageId();
    const bool visible = IsPageVisible();

    if (visible && !cur.empty()) {
        PageEntry* current = Find(cur);
        if (current != nullptr && current->page) {
            current->page->OnHide();
        }
    }
    if (global_hide_callback_) {
        global_hide_callback_();
    }
    if (before_rebuild) {
        before_rebuild();
    }

    for (auto& entry : pages_) {
        if (entry.container != nullptr && lv_obj_is_valid(entry.container)) {
            lv_anim_delete(entry.container, nullptr);
            lv_obj_delete(entry.container);
        }
        entry.container = nullptr;
        entry.created = false;
    }

    if (pages_layer_ != nullptr && lv_obj_is_valid(pages_layer_)) {
        lv_obj_set_style_bg_color(pages_layer_, layer_bg, 0);
    }

    if (visible && !cur.empty()) {
        PageEntry* entry = Find(cur);
        if (entry != nullptr) {
            CreateContainer(*entry);
            lv_obj_clear_flag(entry->container, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_x(entry->container, 0);
            lv_obj_move_foreground(entry->container);
            SetState(cur, true);
            if (entry->page) {
                entry->page->OnShow();
            }
            if (pages_layer_ != nullptr && lv_obj_is_valid(pages_layer_)) {
                lv_obj_clear_flag(pages_layer_, LV_OBJ_FLAG_HIDDEN);
                lv_obj_move_foreground(pages_layer_);
            }
        }
    }
}

void UiManager::HandleGesture() {
    if (!initialized_.load() || !IsPageVisible()) {
        return;
    }
    NotifyUserActivity();
    lv_indev_t* indev = lv_indev_active();
    if (indev == nullptr) {
        return;
    }
    const lv_dir_t dir = lv_indev_get_gesture_dir(indev);
    const std::string cur = CurrentPageId();
    if (dir == LV_DIR_RIGHT) {
        if (cur == kHomePageId) {
            return; /* 首页右滑不再隐藏覆盖层进入无返回死胡同 */
        }
        ESP_LOGI(kTag, "gesture: right -> back");
        Back();
    } else if (dir == LV_DIR_LEFT && cur == kHomePageId) {
        ESP_LOGI(kTag, "gesture: left on home -> ai");
        ShowPage("ai");
    }
}

void UiManager::Back() {
    if (!initialized_.load()) {
        return;
    }
    LvglLockGuard lock;
    if (!lock) {
        return;
    }
    if (!CanNavigate()) {
        return;
    }
    const std::string cur = CurrentPageId();
    if (cur == kHomePageId && IsPageVisible()) {
        return;
    }
    while (!stack_.empty()) {
        std::string prev = stack_.back();
        stack_.pop_back();
        if (prev != cur && Find(prev) != nullptr) {
            ShowPageLocked(prev, false);
            return;
        }
    }
    // 栈空时安全回到桌面首页，不隐藏整个覆盖层导致用户丢失触摸入口。
    if (Find(kHomePageId) != nullptr) {
        ShowPageLocked(kHomePageId, false);
        return;
    }
    HideCurrentLocked();
    if (pages_layer_ != nullptr && lv_obj_is_valid(pages_layer_)) {
        lv_obj_add_flag(pages_layer_, LV_OBJ_FLAG_HIDDEN);
    }
    SetState("", false);
}
