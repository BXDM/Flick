// 视图几何：缩放 / 平移 / 90° 旋转。纯数学，不依赖 Windows，可在 Linux 上单测。
//
// 约定：
//   - 所有坐标都是视口物理像素（窗口按 Per-Monitor DPI 感知运行，D2D 的 DPI 固定 96）。
//   - "图像尺寸" 是逻辑尺寸：已按 EXIF 方向摆正后的原图像素尺寸。预览位图分辨率可以更低，
//     绘制时拉伸到逻辑尺寸即可，所以预览 → 原图切换时视图不跳。
//   - center_ 是图像（旋转后）中心在视口中的位置。
#pragma once

#include <algorithm>
#include <cmath>

namespace kt {

struct SizeF {
    float w = 0, h = 0;
};
struct PointF {
    float x = 0, y = 0;
};
struct RectF {
    float left = 0, top = 0, right = 0, bottom = 0;
    bool contains(PointF p) const { return p.x >= left && p.x < right && p.y >= top && p.y < bottom; }
};

class View {
public:
    static constexpr float kMaxScale = 32.0f;

    void reset(SizeF image, SizeF viewport, int quarterTurns = 0) {
        image_ = image;
        viewport_ = viewport;
        turns_ = ((quarterTurns % 4) + 4) % 4;
        toFit();
    }

    void setViewport(SizeF vp) {
        if (fit_) {
            viewport_ = vp;
            toFit();
            return;
        }
        // 非适应模式：保持视口中心对应的图像点不动。
        center_.x += (vp.w - viewport_.w) / 2;
        center_.y += (vp.h - viewport_.h) / 2;
        viewport_ = vp;
        clamp();
    }

    void rotate(int deltaTurns) {
        turns_ = (((turns_ + deltaTurns) % 4) + 4) % 4;
        toFit();
    }

    // 适应窗口；小图不放大（与 Picasa 一致，小图按 1:1 居中）。
    float fitScale() const {
        SizeF r = rotated();
        if (r.w <= 0 || r.h <= 0 || viewport_.w <= 0 || viewport_.h <= 0) return 1.0f;
        return std::min({viewport_.w / r.w, viewport_.h / r.h, 1.0f});
    }
    float minScale() const { return fitScale() * 0.1f; }  // 可以缩到比"适应窗口"更小（最小为它的 10%）

    void toFit() {
        fit_ = true;
        scale_ = fitScale();
        center_ = {viewport_.w / 2, viewport_.h / 2};
    }

    // 以 anchor 为不动点设置缩放。
    void setScale(float s, PointF anchor) {
        s = std::clamp(s, minScale(), kMaxScale);
        if (scale_ > 0) {
            float k = s / scale_;
            center_.x = anchor.x - (anchor.x - center_.x) * k;
            center_.y = anchor.y - (anchor.y - center_.y) * k;
        }
        scale_ = s;
        fit_ = std::fabs(scale_ - fitScale()) < 1e-6f;
        if (fit_) center_ = {viewport_.w / 2, viewport_.h / 2};
        clamp();
    }

    // 动画中间帧用：夹在上下限内，但不判定/吸附"适应"状态（最后一帧再用 setScale 精确落点）。
    void setScaleFree(float s, PointF anchor) {
        s = std::clamp(s, minScale(), kMaxScale);
        if (scale_ > 0) {
            float k = s / scale_;
            center_.x = anchor.x - (anchor.x - center_.x) * k;
            center_.y = anchor.y - (anchor.y - center_.y) * k;
        }
        scale_ = s;
        fit_ = false;
        clamp();
    }

    // 滚轮缩放：跨过 100% 或"适应"档位时先停在该档位，方便精确落点。
    void zoomAt(float factor, PointF anchor) {
        float target = scale_ * factor;
        for (float stop : {1.0f, fitScale()}) {
            bool crossesUp = scale_ < stop - 1e-6f && target > stop + 1e-6f;
            bool crossesDown = scale_ > stop + 1e-6f && target < stop - 1e-6f;
            if (crossesUp || crossesDown) target = stop;
        }
        setScale(target, anchor);
    }

    void panBy(float dx, float dy) {
        center_.x += dx;
        center_.y += dy;
        clamp();
    }

    // 图像（旋转后）在视口中的外接矩形。
    RectF displayRect() const {
        SizeF r = rotated();
        float hw = r.w * scale_ / 2, hh = r.h * scale_ / 2;
        return {center_.x - hw, center_.y - hh, center_.x + hw, center_.y + hh};
    }

    // 未旋转图像坐标 → 视口坐标，与渲染器使用的矩阵一致：
    //   T(-w/2,-h/2) · R(90°·turns, 顺时针) · S(scale) · T(center)
    PointF imageToViewport(PointF p) const {
        float x = p.x - image_.w / 2, y = p.y - image_.h / 2;
        for (int i = 0; i < turns_; ++i) {  // 屏幕坐标系 y 向下，顺时针 90°: (x,y)->(-y,x)
            float t = x;
            x = -y;
            y = t;
        }
        return {x * scale_ + center_.x, y * scale_ + center_.y};
    }

    bool canPan() const {
        SizeF r = rotated();
        return r.w * scale_ > viewport_.w + 0.5f || r.h * scale_ > viewport_.h + 0.5f;
    }

    SizeF image() const { return image_; }
    SizeF viewport() const { return viewport_; }
    SizeF rotated() const { return (turns_ & 1) ? SizeF{image_.h, image_.w} : image_; }
    float scale() const { return scale_; }
    bool isFit() const { return fit_; }
    int turns() const { return turns_; }
    PointF center() const { return center_; }

private:
    // 可以自由拖动（拖出去露出后面的桌面，Picasa 手感），但每个方向上至少留 1/4 在视口里，不会整张拖丢。
    void clamp() {
        SizeF r = rotated();
        float dw = r.w * scale_, dh = r.h * scale_;
        float ox = 0.25f * std::min(dw, viewport_.w), oy = 0.25f * std::min(dh, viewport_.h);
        center_.x = std::clamp(center_.x, ox - dw / 2, viewport_.w + dw / 2 - ox);
        center_.y = std::clamp(center_.y, oy - dh / 2, viewport_.h + dh / 2 - oy);
    }

    SizeF image_{}, viewport_{};
    PointF center_{};
    float scale_ = 1.0f;
    int turns_ = 0;
    bool fit_ = true;
};

}  // namespace kt
