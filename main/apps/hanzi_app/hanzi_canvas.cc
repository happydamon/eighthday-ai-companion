#include "hanzi_canvas.h"

#include <esp_log.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <utility>
#include <vector>

#ifdef ESP_PLATFORM
#include <esp_heap_caps.h>
#endif

namespace hanzi {
namespace {

constexpr const char* kTag = "HanziCanvas";

/* 预混合调色板（底色纸张 #FFFDF9，编译期直接转为原生 RGB565，像素写入零除法/零混合）。 */
constexpr uint32_t BlendRgb(uint32_t fg, uint32_t bg, uint8_t alpha) {
    const uint32_t sa = alpha;
    const uint32_t ia = 255u - sa;
    const uint32_t r = (((fg >> 16) & 0xFFu) * sa + ((bg >> 16) & 0xFFu) * ia) / 255u;
    const uint32_t g = (((fg >> 8) & 0xFFu) * sa + ((bg >> 8) & 0xFFu) * ia) / 255u;
    const uint32_t b = ((fg & 0xFFu) * sa + (bg & 0xFFu) * ia) / 255u;
    return (r << 16) | (g << 8) | b;
}

constexpr uint16_t ToRgb565(uint32_t rgb) {
    const uint32_t r = (rgb >> 16) & 0xFFu;
    const uint32_t g = (rgb >> 8) & 0xFFu;
    const uint32_t b = rgb & 0xFFu;
    return static_cast<uint16_t>(((r & 0xF8u) << 8) | ((g & 0xFCu) << 3) | (b >> 3));
}

constexpr uint32_t kPaperRgb = 0xFFFDF9;
constexpr uint32_t kGridRgb = 0xE8DCCB;
constexpr uint32_t kInkRgb = 0x443A34;
constexpr uint32_t kInkBlueRgb = 0x4A7E9C;
constexpr uint32_t kAccentRgb = 0xC9775F;
constexpr uint32_t kStartDotRgb = 0xDF4842;

constexpr uint16_t kPaper565 = ToRgb565(kPaperRgb);
constexpr uint16_t kGridMain565 = ToRgb565(kGridRgb);
constexpr uint16_t kGridDiag565 = ToRgb565(BlendRgb(kGridRgb, kPaperRgb, 150));
constexpr uint16_t kRef565 = ToRgb565(BlendRgb(kInkRgb, kPaperRgb, 42));
constexpr uint16_t kDone565 = ToRgb565(BlendRgb(kInkRgb, kPaperRgb, 222));
constexpr uint16_t kActive565 = ToRgb565(BlendRgb(kAccentRgb, kPaperRgb, 240));
constexpr uint16_t kInkBlue565 = ToRgb565(BlendRgb(kInkBlueRgb, kPaperRgb, 238));
constexpr uint16_t kStartDot565 = ToRgb565(kStartDotRgb);
constexpr uint16_t kWhite565 = ToRgb565(0xFFFFFF);

constexpr int kInkRadius = 4;

inline int ClampRound(float v) { return static_cast<int>(v < 0.0f ? v - 0.5f : v + 0.5f); }

inline void ProjectOnSegment(float px, float py, float ax, float ay, float bx, float by, float& t,
                             float& dist2) {
    const float dx = bx - ax;
    const float dy = by - ay;
    const float len2 = dx * dx + dy * dy;
    t = len2 <= 1e-6f ? 0.0f : ((px - ax) * dx + (py - ay) * dy) / len2;
    if (t < 0.0f) {
        t = 0.0f;
    } else if (t > 1.0f) {
        t = 1.0f;
    }
    const float qx = ax + t * dx - px;
    const float qy = ay + t * dy - py;
    dist2 = qx * qx + qy * qy;
}

uint16_t* AllocateCanvasBuffer(size_t bytes) {
    if (bytes == 0) {
        return nullptr;
    }
#ifdef ESP_PLATFORM
    static const uint32_t kCaps[] = {MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_8BIT,
                                     MALLOC_CAP_INTERNAL};
    for (uint32_t cap : kCaps) {
        if (auto* p = static_cast<uint16_t*>(heap_caps_malloc(bytes, cap))) {
            return p;
        }
    }
    return nullptr;
#else
    return static_cast<uint16_t*>(malloc(bytes));
#endif
}

void FreeCanvasBuffer(uint16_t* buffer) {
    if (buffer == nullptr) {
        return;
    }
#ifdef ESP_PLATFORM
    heap_caps_free(buffer);
#else
    free(buffer);
#endif
}

}  // namespace

Canvas::~Canvas() { Detach(); }

const char* Canvas::last_error_text() const {
    switch (last_error_) {
        case AttachError::kInvalidArgument:
            return "画布参数无效";
        case AttachError::kBufferAllocationFailed:
            return "画布缓冲分配失败";
        case AttachError::kCanvasCreateFailed:
            return "LVGL 画布对象创建失败";
        case AttachError::kNone:
        default:
            return "";
    }
}

void Canvas::Detach() {
    if (canvas_ != nullptr) {
        if (lv_obj_is_valid(canvas_)) {
            lv_obj_delete(canvas_);
        }
        canvas_ = nullptr;
    }
    if (buffer_ != nullptr) {
        FreeCanvasBuffer(buffer_);
        buffer_ = nullptr;
    }
    if (base_buffer_ != nullptr) {
        FreeCanvasBuffer(base_buffer_);
        base_buffer_ = nullptr;
    }
    rasters_.clear();
    rendered_active_stroke_ = -1;
    rendered_cursor_ = 0;
    rendered_frac_ = 0;
    stroke_step_only_ = false;
    base_dirty_ = true;
    dirty_ = true;
}

bool Canvas::Attach(lv_obj_t* parent, int size) {
    Detach();
    last_error_ = AttachError::kNone;
    if (parent == nullptr || size <= 0 || size > 255) {
        last_error_ = AttachError::kInvalidArgument;
        return false;
    }
    const size_t side = static_cast<size_t>(size);
    const size_t bytes = side * side * sizeof(uint16_t);
    buffer_ = AllocateCanvasBuffer(bytes);
    if (buffer_ == nullptr) {
        ESP_LOGE(kTag, "画布缓冲分配失败（%d x %d RGB565）", size, size);
        last_error_ = AttachError::kBufferAllocationFailed;
        return false;
    }
    base_buffer_ = AllocateCanvasBuffer(bytes);
    canvas_ = lv_canvas_create(parent);
    if (canvas_ == nullptr) {
        ESP_LOGE(kTag, "LVGL 画布对象创建失败");
        FreeCanvasBuffer(buffer_);
        buffer_ = nullptr;
        FreeCanvasBuffer(base_buffer_);
        base_buffer_ = nullptr;
        last_error_ = AttachError::kCanvasCreateFailed;
        return false;
    }
    size_ = size;
    lv_obj_remove_style_all(canvas_);
    lv_obj_set_size(canvas_, size, size);
    lv_canvas_set_buffer(canvas_, buffer_, size, size, LV_COLOR_FORMAT_RGB565);
    lv_obj_remove_flag(canvas_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(canvas_, LV_OBJ_FLAG_GESTURE_BUBBLE);
    ClearSurface();
    DrawGrid();
    lv_obj_invalidate(canvas_);
    base_dirty_ = true;
    dirty_ = true;
    return true;
}

Point Canvas::ToData(int16_t x, int16_t y) const {
    const float scale = 1000.0f / (size_ > 0 ? static_cast<float>(size_) : 1.0f);
    float dx = static_cast<float>(x) * scale;
    float dy = static_cast<float>(y) * scale;
    if (!std::isfinite(dx)) {
        dx = 0.0f;
    }
    if (!std::isfinite(dy)) {
        dy = 0.0f;
    }
    dx = std::clamp(dx, 0.0f, 1000.0f);
    dy = std::clamp(dy, 0.0f, 1000.0f);
    return Point{static_cast<int16_t>(std::lround(dx)), static_cast<int16_t>(std::lround(dy))};
}

void Canvas::SetGlyph(std::shared_ptr<const Glyph> glyph) {
    if (glyph_.get() == glyph.get()) {
        return;
    }
    if (glyph_ != nullptr && glyph != nullptr && glyph_->code == glyph->code &&
        glyph_->strokes.size() == glyph->strokes.size()) {
        return;
    }
    glyph_ = std::move(glyph);
    rasters_.clear();
    if (glyph_ != nullptr) {
        rasters_.resize(glyph_->strokes.size());
    }
    active_stroke_ = -1;
    progress_ = 0.0f;
    rendered_active_stroke_ = -1;
    rendered_cursor_ = 0;
    rendered_frac_ = 0;
    stroke_step_only_ = false;
    base_dirty_ = true;
    dirty_ = true;
}

void Canvas::SetGlyph(const Glyph* glyph) {
    if (glyph == nullptr) {
        SetGlyph(std::shared_ptr<const Glyph>());
    } else {
        if (glyph_ != nullptr && glyph_->code == glyph->code &&
            glyph_->strokes.size() == glyph->strokes.size()) {
            return;
        }
        SetGlyph(std::make_shared<Glyph>(*glyph));
    }
}

void Canvas::SetReferenceVisible(bool visible) {
    if (reference_visible_ == visible) {
        return;
    }
    reference_visible_ = visible;
    stroke_step_only_ = false;
    base_dirty_ = true;
    dirty_ = true;
}

void Canvas::SetShowStartDot(bool show) {
    if (show_start_dot_ == show) {
        return;
    }
    show_start_dot_ = show;
    stroke_step_only_ = false;
    base_dirty_ = true;
    dirty_ = true;
}

void Canvas::SetActiveStroke(int index) {
    if (active_stroke_ == index) {
        return;
    }
    /* 连续播放时从第 k 笔切到第 k+1 笔，只需重涂第 k 笔像素表，无需整图重绘！ */
    const bool consecutive =
        (!base_dirty_ && !show_start_dot_ && ink_.empty() && base_buffer_ != nullptr &&
         rendered_active_stroke_ >= 0 && index == rendered_active_stroke_ + 1);
    active_stroke_ = index;
    if (consecutive) {
        stroke_step_only_ = true;
    } else {
        stroke_step_only_ = false;
        base_dirty_ = true;
    }
    dirty_ = true;
}

void Canvas::SetStrokeProgress(float progress) {
    const float clamped = progress < 0.0f ? 0.0f : (progress > 1.0f ? 1.0f : progress);
    if (std::fabs(progress_ - clamped) < 0.003f) {
        return;
    }
    progress_ = clamped;
    dirty_ = true;
}

void Canvas::ClearInk() {
    if (ink_.empty() && !ink_active_) {
        return;
    }
    ink_.clear();
    ink_active_ = false;
    ink_dirty_ = true;
    stroke_step_only_ = false;
    base_dirty_ = true;
    dirty_ = true;
}

void Canvas::InkBegin(int16_t x, int16_t y) {
    ink_.emplace_back();
    ink_.back().push_back(ToData(x, y));
    ink_active_ = true;
    ink_dirty_ = true;
    dirty_ = true;
    const Point& dot = ink_.back().back();
    DrawInkLive(dot, dot);
}

void Canvas::InkAdd(int16_t x, int16_t y) {
    if (!ink_active_ || ink_.empty()) {
        return;
    }
    auto& line = ink_.back();
    const Point p = ToData(x, y);
    if (!line.empty()) {
        const int dx = p.x - line.back().x;
        const int dy = p.y - line.back().y;
        if (dx * dx + dy * dy < 4) {
            return;
        }
    }
    const Point previous = line.empty() ? p : line.back();
    line.push_back(p);
    ink_dirty_ = true;
    dirty_ = true;
    DrawInkLive(previous, p);
}

void Canvas::InkEnd() {
    ink_active_ = false;
    dirty_ = true;
}

void Canvas::SetInk(const std::vector<std::vector<Point>>& ink) {
    if (ink_.empty() && ink.empty()) {
        return;
    }
    if (ink_.size() == ink.size()) {
        bool same = true;
        for (size_t i = 0; i < ink.size(); ++i) {
            if (ink_[i].size() != ink[i].size()) {
                same = false;
                break;
            }
            for (size_t j = 0; j < ink[i].size(); ++j) {
                if (ink_[i][j].x != ink[i][j].x || ink_[i][j].y != ink[i][j].y) {
                    same = false;
                    break;
                }
            }
            if (!same) {
                break;
            }
        }
        if (same) {
            return;
        }
    }
    ink_ = ink;
    ink_dirty_ = true;
    stroke_step_only_ = false;
    dirty_ = true;
}

void Canvas::ClearSurface() {
    if (buffer_ == nullptr || size_ <= 0) {
        return;
    }
    const size_t total = static_cast<size_t>(size_) * static_cast<size_t>(size_);
    std::fill_n(buffer_, total, kPaper565);
}

void Canvas::DrawGrid() {
    if (buffer_ == nullptr || size_ <= 0) {
        return;
    }
    const int mid = size_ / 2;
    for (int i = 0; i < size_; ++i) {
        if ((i & 3) == 0) {
            buffer_[static_cast<size_t>(i) * size_ + mid] = kGridMain565;
            buffer_[static_cast<size_t>(mid) * size_ + i] = kGridMain565;
            buffer_[static_cast<size_t>(i) * size_ + i] = kGridDiag565;
            buffer_[static_cast<size_t>(i) * size_ + (size_ - 1 - i)] = kGridDiag565;
        }
    }
}

void Canvas::EnsureStrokeRaster(size_t index) {
    if (glyph_ == nullptr || index >= glyph_->strokes.size() || index >= rasters_.size() ||
        size_ <= 0) {
        return;
    }
    StrokeRaster& raster = rasters_[index];
    if (raster.built) {
        return;
    }
    raster.built = true;
    raster.pixels.clear();

    const Stroke& stroke = glyph_->strokes[index];
    const auto& poly = stroke.outline;
    if (poly.size() < 3) {
        return;
    }

    const float scale = static_cast<float>(size_) / 1000.0f;
    const float inv_scale = 1000.0f / static_cast<float>(size_);

    /* 预计算中心线累计弧长（每笔一生仅算一次） */
    const auto& median = stroke.median;
    std::vector<float> cum(median.size(), 0.0f);
    for (size_t i = 1; i < median.size(); ++i) {
        const float dx = static_cast<float>(median[i].x - median[i - 1].x);
        const float dy = static_cast<float>(median[i].y - median[i - 1].y);
        cum[i] = cum[i - 1] + std::sqrt(dx * dx + dy * dy);
    }
    const float total_len = cum.empty() ? 0.0f : cum.back();
    const bool has_median = median.size() >= 2 && total_len > 1e-3f;
    if (!median.empty()) {
        raster.start_x =
            static_cast<int16_t>(std::clamp(ClampRound(median.front().x * scale), 0, size_ - 1));
        raster.start_y =
            static_cast<int16_t>(std::clamp(ClampRound(median.front().y * scale), 0, size_ - 1));
        raster.has_start = true;
    }

    int16_t miny = poly[0].y;
    int16_t maxy = poly[0].y;
    for (const auto& p : poly) {
        if (p.y < miny)
            miny = p.y;
        if (p.y > maxy)
            maxy = p.y;
    }
    int y0 = std::clamp(ClampRound(static_cast<float>(miny) * scale), 0, size_ - 1);
    int y1 = std::clamp(ClampRound(static_cast<float>(maxy) * scale), 0, size_ - 1);

    scratch_pixels_.clear();
    int pmin_x = size_;
    int pmin_y = size_;
    int pmax_x = -1;
    int pmax_y = -1;

    std::memset(bucket_offsets_, 0, sizeof(bucket_offsets_));
    for (int y = y0; y <= y1; ++y) {
        const float sy = (static_cast<float>(y) + 0.5f) * inv_scale;
        intersections_.clear();
        for (size_t i = 0, n = poly.size(); i < n; ++i) {
            const Point& a = poly[i];
            const Point& b = poly[(i + 1) % n];
            const float ay = static_cast<float>(a.y);
            const float by = static_cast<float>(b.y);
            if ((sy >= ay && sy < by) || (sy >= by && sy < ay)) {
                const float t = (sy - ay) / (by - ay);
                intersections_.push_back(static_cast<float>(a.x) +
                                         t * static_cast<float>(b.x - a.x));
            }
        }
        if (intersections_.size() < 2) {
            continue;
        }
        std::sort(intersections_.begin(), intersections_.end());
        for (size_t i = 0; i + 1 < intersections_.size(); i += 2) {
            const int xa = std::clamp(ClampRound(intersections_[i] * scale), 0, size_ - 1);
            const int xb = std::clamp(ClampRound(intersections_[i + 1] * scale), 0, size_ - 1);
            for (int x = xa; x <= xb; ++x) {
                uint8_t frac = 0;
                if (has_median) {
                    const float sx = (static_cast<float>(x) + 0.5f) * inv_scale;
                    float best = 1e18f;
                    float best_len = 0.0f;
                    for (size_t m = 1; m < median.size(); ++m) {
                        float t = 0.0f;
                        float d2 = 0.0f;
                        ProjectOnSegment(sx, sy, static_cast<float>(median[m - 1].x),
                                         static_cast<float>(median[m - 1].y),
                                         static_cast<float>(median[m].x),
                                         static_cast<float>(median[m].y), t, d2);
                        if (d2 < best) {
                            best = d2;
                            best_len = cum[m - 1] + t * (cum[m] - cum[m - 1]);
                        }
                    }
                    const float norm = std::clamp(best_len / total_len, 0.0f, 1.0f);
                    frac = static_cast<uint8_t>(std::lround(norm * 255.0f));
                }
                scratch_pixels_.push_back(
                    RasterPixel{static_cast<uint8_t>(x), static_cast<uint8_t>(y), frac});
                ++bucket_offsets_[frac];
                if (x < pmin_x)
                    pmin_x = x;
                if (x > pmax_x)
                    pmax_x = x;
                if (y < pmin_y)
                    pmin_y = y;
                if (y > pmax_y)
                    pmax_y = y;
            }
        }
    }

    if (scratch_pixels_.empty()) {
        return;
    }

    /* 原地 O(N) 计数排序（零大栈帧、零临时堆数组） */
    uint16_t acc = 0;
    for (size_t b = 0; b < 256; ++b) {
        const uint16_t c = bucket_offsets_[b];
        bucket_offsets_[b] = acc;
        acc = static_cast<uint16_t>(acc + c);
    }
    raster.pixels.resize(scratch_pixels_.size());
    for (const auto& px : scratch_pixels_) {
        raster.pixels[bucket_offsets_[px.frac]++] = px;
    }
    raster.min_x = static_cast<int16_t>(pmin_x);
    raster.min_y = static_cast<int16_t>(pmin_y);
    raster.max_x = static_cast<int16_t>(pmax_x);
    raster.max_y = static_cast<int16_t>(pmax_y);
}

void Canvas::PaintStrokeFull(size_t index, uint16_t color565, bool to_base) {
    EnsureStrokeRaster(index);
    if (index >= rasters_.size() || buffer_ == nullptr) {
        return;
    }
    const auto& pixels = rasters_[index].pixels;
    const size_t stride = static_cast<size_t>(size_);
    for (const auto& p : pixels) {
        const size_t pos = static_cast<size_t>(p.y) * stride + p.x;
        buffer_[pos] = color565;
        if (to_base && base_buffer_ != nullptr) {
            base_buffer_[pos] = color565;
        }
    }
}

void Canvas::DrawStartDot(const StrokeRaster& raster) {
    if (!raster.has_start || buffer_ == nullptr) {
        return;
    }
    const int cx = raster.start_x;
    const int cy = raster.start_y;
    constexpr int kOuterR = 7;
    constexpr int kInnerR = 5;
    for (int dy = -kOuterR; dy <= kOuterR; ++dy) {
        const int y = cy + dy;
        if (y < 0 || y >= size_) {
            continue;
        }
        const size_t row = static_cast<size_t>(y) * static_cast<size_t>(size_);
        for (int dx = -kOuterR; dx <= kOuterR; ++dx) {
            const int x = cx + dx;
            if (x < 0 || x >= size_) {
                continue;
            }
            const int d2 = dx * dx + dy * dy;
            if (d2 <= kInnerR * kInnerR) {
                buffer_[row + x] = kStartDot565;
            } else if (d2 <= kOuterR * kOuterR) {
                buffer_[row + x] = kWhite565;
            }
        }
    }
}

void Canvas::DrawInkDisk(int cx, int cy, uint16_t color565) {
    const int r2 = kInkRadius * kInkRadius;
    const int y0 = std::max(0, cy - kInkRadius);
    const int y1 = std::min(size_ - 1, cy + kInkRadius);
    const int x0 = std::max(0, cx - kInkRadius);
    const int x1 = std::min(size_ - 1, cx + kInkRadius);
    for (int y = y0; y <= y1; ++y) {
        const int dy = y - cy;
        const int dy2 = dy * dy;
        uint16_t* row = buffer_ + static_cast<size_t>(y) * static_cast<size_t>(size_);
        for (int x = x0; x <= x1; ++x) {
            const int dx = x - cx;
            if (dx * dx + dy2 <= r2) {
                row[x] = color565;
            }
        }
    }
}

void Canvas::DrawInkSegment(const Point& a, const Point& b, uint16_t color565) {
    if (buffer_ == nullptr || size_ <= 0) {
        return;
    }
    const float scale = static_cast<float>(size_) / 1000.0f;
    const int x0 = std::clamp(ClampRound(static_cast<float>(a.x) * scale), 0, size_ - 1);
    const int y0 = std::clamp(ClampRound(static_cast<float>(a.y) * scale), 0, size_ - 1);
    const int x1 = std::clamp(ClampRound(static_cast<float>(b.x) * scale), 0, size_ - 1);
    const int y1 = std::clamp(ClampRound(static_cast<float>(b.y) * scale), 0, size_ - 1);

    const int dx = std::abs(x1 - x0);
    const int dy = std::abs(y1 - y0);
    const int steps = std::max(dx, dy);
    if (steps == 0) {
        DrawInkDisk(x0, y0, color565);
        return;
    }
    /* 纯整数步进盖圆盘印章：每像素 1 步，零浮点运算，斜线和弧线同样丝滑实心。 */
    for (int s = 0; s <= steps; ++s) {
        const int px = x0 + (x1 - x0) * s / steps;
        const int py = y0 + (y1 - y0) * s / steps;
        DrawInkDisk(px, py, color565);
    }
}

void Canvas::DrawInkLive(const Point& from, const Point& to) {
    if (canvas_ == nullptr || buffer_ == nullptr || size_ <= 0) {
        return;
    }
    DrawInkSegment(from, to, kInkBlue565);
    const float scale = static_cast<float>(size_) / 1000.0f;
    constexpr int kPad = kInkRadius + 2;
    const int x0 = ClampRound(static_cast<float>(std::min(from.x, to.x)) * scale) - kPad;
    const int y0 = ClampRound(static_cast<float>(std::min(from.y, to.y)) * scale) - kPad;
    const int x1 = ClampRound(static_cast<float>(std::max(from.x, to.x)) * scale) + kPad;
    const int y1 = ClampRound(static_cast<float>(std::max(from.y, to.y)) * scale) + kPad;
    InvalidateBox(x0, y0, x1, y1);
}

void Canvas::InvalidateBox(int x1, int y1, int x2, int y2) {
    if (canvas_ == nullptr || !lv_obj_is_valid(canvas_) || size_ <= 0) {
        return;
    }
    x1 = std::clamp(x1, 0, size_ - 1);
    y1 = std::clamp(y1, 0, size_ - 1);
    x2 = std::clamp(x2, 0, size_ - 1);
    y2 = std::clamp(y2, 0, size_ - 1);
    if (x2 < x1 || y2 < y1) {
        return;
    }
    /* LVGL 9 的 lv_obj_invalidate_area 需要屏幕绝对坐标！ */
    lv_area_t coords;
    lv_obj_get_coords(canvas_, &coords);
    lv_area_t area;
    area.x1 = static_cast<lv_coord_t>(coords.x1 + x1);
    area.y1 = static_cast<lv_coord_t>(coords.y1 + y1);
    area.x2 = static_cast<lv_coord_t>(coords.x1 + x2);
    area.y2 = static_cast<lv_coord_t>(coords.y1 + y2);
    lv_obj_invalidate_area(canvas_, &area);
}

void Canvas::RebuildBaseLayer() {
    ClearSurface();
    DrawGrid();
    if (glyph_ != nullptr) {
        for (size_t i = 0; i < glyph_->strokes.size(); ++i) {
            const int idx = static_cast<int>(i);
            if (idx == active_stroke_) {
                if (reference_visible_) {
                    PaintStrokeFull(i, kRef565, false);
                }
            } else if (active_stroke_ >= 0 && idx < active_stroke_) {
                PaintStrokeFull(i, kDone565, false);
            } else if (reference_visible_) {
                PaintStrokeFull(i, kRef565, false);
            }
        }
    }
    if (base_buffer_ != nullptr) {
        std::memcpy(base_buffer_, buffer_,
                    static_cast<size_t>(size_) * static_cast<size_t>(size_) * sizeof(uint16_t));
    }
    base_dirty_ = false;
    stroke_step_only_ = false;
    rendered_active_stroke_ = -1;
    rendered_cursor_ = 0;
    rendered_frac_ = 0;
}

void Canvas::Render() {
    if (canvas_ == nullptr || buffer_ == nullptr || !dirty_) {
        return;
    }

    const uint8_t target_frac =
        static_cast<uint8_t>(std::clamp(std::lround(progress_ * 255.0f), 0L, 255L));

    /* 快速通道 A：连续换笔（k -> k+1，含最后一笔完成 ->
     * count），把上一笔像素表重涂深墨色，零整图重绘！ */
    if (stroke_step_only_ && glyph_ != nullptr && rendered_active_stroke_ >= 0 &&
        static_cast<size_t>(rendered_active_stroke_) < glyph_->strokes.size() &&
        active_stroke_ == rendered_active_stroke_ + 1 && !base_dirty_ && ink_.empty() &&
        !show_start_dot_) {
        const size_t prev_idx = static_cast<size_t>(rendered_active_stroke_);
        PaintStrokeFull(prev_idx, kDone565, true);
        if (prev_idx < rasters_.size() && !rasters_[prev_idx].pixels.empty()) {
            const auto& prev_r = rasters_[prev_idx];
            InvalidateBox(prev_r.min_x - 1, prev_r.min_y - 1, prev_r.max_x + 1, prev_r.max_y + 1);
        }
        rendered_active_stroke_ = active_stroke_;
        rendered_cursor_ = 0;
        rendered_frac_ = 0;
        stroke_step_only_ = false;
        if (static_cast<size_t>(active_stroke_) >= glyph_->strokes.size()) {
            dirty_ = false;
            return;
        }
    }

    /* 快速通道 B：同一笔进度单调推进（30fps 动画的 99% 帧走这里）——
     * 零 memcpy、零扫描线、零浮点运算，只写新增像素并局部刷新极小脏矩形！ */
    if (!base_dirty_ && !ink_dirty_ && ink_.empty() && !show_start_dot_ && glyph_ != nullptr &&
        active_stroke_ >= 0 && static_cast<size_t>(active_stroke_) < glyph_->strokes.size() &&
        rendered_active_stroke_ == active_stroke_ && target_frac >= rendered_frac_) {
        const size_t idx = static_cast<size_t>(active_stroke_);
        EnsureStrokeRaster(idx);
        const auto& pixels = rasters_[idx].pixels;
        const size_t stride = static_cast<size_t>(size_);
        int dx1 = size_;
        int dy1 = size_;
        int dx2 = -1;
        int dy2 = -1;
        while (rendered_cursor_ < pixels.size() && pixels[rendered_cursor_].frac <= target_frac) {
            const auto& p = pixels[rendered_cursor_++];
            buffer_[static_cast<size_t>(p.y) * stride + p.x] = kActive565;
            if (p.x < dx1)
                dx1 = p.x;
            if (p.x > dx2)
                dx2 = p.x;
            if (p.y < dy1)
                dy1 = p.y;
            if (p.y > dy2)
                dy2 = p.y;
        }
        rendered_frac_ = target_frac;
        dirty_ = false;
        if (dx2 >= dx1 && dy2 >= dy1) {
            InvalidateBox(dx1 - 1, dy1 - 1, dx2 + 1, dy2 + 1);
        }
        return;
    }

    /* 完整重建路径（切字、切模式、清墨、回退笔画等低频事件） */
    if (base_buffer_ == nullptr || base_dirty_) {
        RebuildBaseLayer();
    } else {
        std::memcpy(buffer_, base_buffer_,
                    static_cast<size_t>(size_) * static_cast<size_t>(size_) * sizeof(uint16_t));
    }

    rendered_active_stroke_ = active_stroke_;
    rendered_cursor_ = 0;
    rendered_frac_ = 0;
    stroke_step_only_ = false;

    if (glyph_ != nullptr && active_stroke_ >= 0 &&
        static_cast<size_t>(active_stroke_) < glyph_->strokes.size()) {
        const size_t idx = static_cast<size_t>(active_stroke_);
        EnsureStrokeRaster(idx);
        const auto& raster = rasters_[idx];
        const size_t stride = static_cast<size_t>(size_);
        while (rendered_cursor_ < raster.pixels.size() &&
               raster.pixels[rendered_cursor_].frac <= target_frac) {
            const auto& p = raster.pixels[rendered_cursor_++];
            buffer_[static_cast<size_t>(p.y) * stride + p.x] = kActive565;
        }
        rendered_frac_ = target_frac;
        if (show_start_dot_) {
            DrawStartDot(raster);
        }
    }

    for (const auto& line : ink_) {
        if (line.size() == 1) {
            DrawInkSegment(line[0], line[0], kInkBlue565);
        }
        for (size_t i = 1; i < line.size(); ++i) {
            DrawInkSegment(line[i - 1], line[i], kInkBlue565);
        }
    }

    ink_dirty_ = false;
    dirty_ = false;
    lv_obj_invalidate(canvas_);
}

}  // namespace hanzi
