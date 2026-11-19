// 核心逻辑单测：用宿主机 g++ 编译运行（./build.sh test），不需要 Windows / Wine。
#include <cmath>
#include <cstdio>
#include <string>

#include "../src/core/lru.h"
#include "../src/core/view.h"

static int g_fail = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
            ++g_fail;                                                  \
        }                                                              \
    } while (0)
static bool near(float a, float b, float eps = 1e-3f) { return std::fabs(a - b) < eps; }

using namespace kt;

static void testFit() {
    View v;
    v.reset({6000, 4000}, {3840, 2160});
    CHECK(near(v.scale(), 2160.0f / 4000));
    CHECK(v.isFit());
    RectF r = v.displayRect();
    CHECK(near(r.top, 0) && near(r.bottom, 2160));
    CHECK(near((r.left + r.right) / 2, 1920));

    // 小图不放大
    v.reset({400, 300}, {1920, 1080});
    CHECK(near(v.scale(), 1.0f));

    // 旋转 90° 后以竖图适应
    v.reset({6000, 4000}, {3840, 2160}, 1);
    CHECK(near(v.scale(), 2160.0f / 6000));
}

static void testZoomAnchor() {
    View v;
    v.reset({4000, 3000}, {1000, 1000});
    PointF anchor{700, 400};
    v.setScale(1.0f, anchor);
    // 锚点下的图像点应保持不动（在不触发 clamp 的区域内）
    View w;
    w.reset({4000, 3000}, {1000, 1000});
    float s0 = w.scale();
    PointF c0 = w.center();
    float ix = (anchor.x - c0.x) / s0, iy = (anchor.y - c0.y) / s0;
    PointF after{ix * v.scale() + v.center().x, iy * v.scale() + v.center().y};
    CHECK(near(after.x, anchor.x, 0.5f) && near(after.y, anchor.y, 0.5f));
    CHECK(!v.isFit());
}

static void testZoomStops() {
    View v;
    v.reset({4000, 3000}, {1000, 1000});  // fit = 0.25
    v.zoomAt(3.0f, {500, 500});           // 0.25 -> 0.75，不跨档
    CHECK(near(v.scale(), 0.75f));
    v.zoomAt(2.0f, {500, 500});  // 0.75 -> 1.5 跨过 1.0，停在 1.0
    CHECK(near(v.scale(), 1.0f));
    v.zoomAt(0.1f, {500, 500});  // 跨过适应档，停在 fit
    CHECK(near(v.scale(), 0.25f));
    CHECK(v.isFit());
    v.zoomAt(0.5f, {500, 500});  // 可以比 fit 更小
    CHECK(near(v.scale(), 0.125f));
    CHECK(!v.isFit());
    v.zoomAt(0.01f, {500, 500});  // 但不小于 fit 的 10%
    CHECK(near(v.scale(), 0.025f));
    v.setScale(1000.0f, {0, 0});
    CHECK(near(v.scale(), View::kMaxScale));
}

static void testPanClamp() {
    View v;
    v.reset({4000, 3000}, {1000, 1000});
    v.setScale(1.0f, {500, 500});
    v.panBy(1e6f, 1e6f);
    RectF r = v.displayRect();
    CHECK(near(r.left, 750) && near(r.top, 750));  // 可以拖出空边，但至少留 1/4 视口在屏幕上
    v.panBy(-1e7f, -1e7f);
    r = v.displayRect();
    CHECK(near(r.right, 250) && near(r.bottom, 250));

    // 比视口小的方向也能拖（Picasa 手感），至少留 1/4 图在视口里
    v.reset({4000, 500}, {1000, 1000});
    v.setScale(1.0f, {500, 500});
    v.panBy(0, 300);
    r = v.displayRect();
    CHECK(near((r.top + r.bottom) / 2, 800));
    v.panBy(0, 1e6f);
    r = v.displayRect();
    CHECK(near(r.top, 1000 - 125));
}

static void testRotationMapping() {
    View v;
    v.reset({200, 100}, {1000, 1000}, 1);  // 顺时针 90°，scale=1
    // 原图左上角 (0,0) 顺时针转 90° 后应位于显示矩形右上角
    PointF p = v.imageToViewport({0, 0});
    RectF r = v.displayRect();
    CHECK(near(p.x, r.right) && near(p.y, r.top));
    // 原图右上角 (200,0) -> 右下角
    p = v.imageToViewport({200, 0});
    CHECK(near(p.x, r.right) && near(p.y, r.bottom));
    CHECK(near(r.right - r.left, 100) && near(r.bottom - r.top, 200));
}

static void testViewportResize() {
    View v;
    v.reset({4000, 3000}, {1000, 1000});
    v.setViewport({2000, 1500});
    CHECK(v.isFit() && near(v.scale(), 0.5f));
}

static void testLru() {
    ByteLru<std::string, int> c(100);
    c.put("a", 1, 40);
    c.put("b", 2, 40);
    CHECK(c.get("a"));  // a 变成最近使用
    c.put("c", 3, 40);  // 超预算，淘汰最久未用的 b
    CHECK(c.contains("a") && !c.contains("b") && c.contains("c"));
    CHECK(c.used() == 80);

    auto pinA = [](const std::string& k) { return k == "a"; };
    c.put("d", 4, 90, pinA);  // a 被钉住；c 被淘汰；仍超预算也只能接受
    CHECK(c.contains("a") && c.contains("d") && !c.contains("c"));
    c.put("a", 5, 10, pinA);  // 替换同 key
    CHECK(*c.get("a") == 5 && c.used() == 100);
}

int main() {
    testFit();
    testZoomAnchor();
    testZoomStops();
    testPanClamp();
    testRotationMapping();
    testViewportResize();
    testLru();
    if (g_fail) {
        std::printf("%d check(s) failed\n", g_fail);
        return 1;
    }
    std::printf("all core tests passed\n");
    return 0;
}
