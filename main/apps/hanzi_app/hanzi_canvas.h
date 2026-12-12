/* 汉字书写画布：针对 ESP32-S3 + LVGL 9 深度优化的 RGB565 增量光栅化引擎。
 *
 * 性能优化要点：
 *   1. 画布直接采用原生 LV_COLOR_FORMAT_RGB565（200×200 仅 80KB），零格式转换/零软件 Alpha 混合；
 *   2. 每笔首次渲染时一次性光栅化并按中心线进度 frac(0..255) 做 O(N) 计数排序（StrokeRaster）；
 *   3. 30fps 笔顺动画推进期间零 memcpy、零扫描线、零浮点投影，仅增量写入新增的 ~80
 * 个像素并局部刷新；
 *   4. 换笔时直接对上一笔像素表重涂墨色，零整图重绘；
 *   5. 手写描红采用整数步进 + 预计算圆形笔刷印章，零浮点计算，手指跟手无拖影；
 *   6. 描红模式下在当前笔起笔位置绘制醒目红点提示。
 */
#ifndef HANZI_CANVAS_H
#define HANZI_CANVAS_H

#include <lvgl.h>

#include <cstdint>
#include <memory>
#include <vector>

#include "hanzi_data.h"

namespace hanzi {

class Canvas {
public:
    enum class AttachError {
        kNone = 0,
        kInvalidArgument,
        kBufferAllocationFailed,
        kCanvasCreateFailed,
    };

    ~Canvas();

    bool Attach(lv_obj_t* parent, int size);
    void Detach();
    AttachError last_error() const { return last_error_; }
    const char* last_error_text() const;
    bool ready() const { return canvas_ != nullptr && buffer_ != nullptr; }

    void SetGlyph(std::shared_ptr<const Glyph> glyph);
    void SetGlyph(const Glyph* glyph);

    void SetReferenceVisible(bool visible);
    void SetShowStartDot(bool show);
    void SetActiveStroke(int index);        /* -1 表示无 */
    void SetStrokeProgress(float progress); /* 0..1，仅作用于 active stroke */

    void ClearInk();
    void InkBegin(int16_t x, int16_t y);
    void InkAdd(int16_t x, int16_t y);
    void InkEnd();
    void SetInk(const std::vector<std::vector<Point>>& ink);
    const std::vector<std::vector<Point>>& Ink() const { return ink_; }

    void Render();

    lv_obj_t* widget() const { return canvas_; }
    int size() const { return size_; }

    Point ToData(int16_t x, int16_t y) const;

private:
    struct RasterPixel {
        uint8_t x = 0;
        uint8_t y = 0;
        uint8_t frac = 0; /* 沿中心线归一化进度 0..255 */
    };

    struct StrokeRaster {
        std::vector<RasterPixel> pixels; /* 按 frac 升序排列 */
        int16_t min_x = 0;
        int16_t min_y = 0;
        int16_t max_x = 0;
        int16_t max_y = 0;
        int16_t start_x = 0;
        int16_t start_y = 0;
        bool has_start = false;
        bool built = false;
    };

    void ClearSurface();
    void DrawGrid();
    void EnsureStrokeRaster(size_t index);
    void PaintStrokeFull(size_t index, uint16_t color565, bool to_base);
    void DrawStartDot(const StrokeRaster& raster);
    void RebuildBaseLayer();
    void DrawInkDisk(int cx, int cy, uint16_t color565);
    void DrawInkSegment(const Point& a, const Point& b, uint16_t color565);
    void DrawInkLive(const Point& from, const Point& to);
    void InvalidateBox(int x1, int y1, int x2, int y2);

    lv_obj_t* canvas_ = nullptr;
    uint16_t* buffer_ = nullptr;
    uint16_t* base_buffer_ = nullptr;
    AttachError last_error_ = AttachError::kNone;
    int size_ = 0;
    std::shared_ptr<const Glyph> glyph_;
    bool reference_visible_ = true;
    bool show_start_dot_ = false;
    int active_stroke_ = -1;
    float progress_ = 0.0f;

    /* 增量动画游标：记录当前已画到哪一笔、哪一个像素索引 */
    int rendered_active_stroke_ = -1;
    size_t rendered_cursor_ = 0;
    uint8_t rendered_frac_ = 0;
    bool stroke_step_only_ = false;

    std::vector<StrokeRaster> rasters_;
    std::vector<float> intersections_;
    std::vector<RasterPixel> scratch_pixels_;
    uint16_t bucket_offsets_[256] = {};
    std::vector<std::vector<Point>> ink_;
    bool ink_active_ = false;
    bool ink_dirty_ = true;
    bool base_dirty_ = true;
    bool dirty_ = true;
};

}  // namespace hanzi

#endif  // HANZI_CANVAS_H
