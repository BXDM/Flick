#include "app.h"

#include <shellapi.h>
#include <shobjidl.h>
#include <windowsx.h>

#include <cmath>
#include <cstdio>
#include <thread>

#include "trace.h"

namespace kt {
namespace {

constexpr UINT WM_APP_DECODED = WM_APP + 1;
constexpr UINT WM_APP_FOLDER = WM_APP + 2;
constexpr UINT_PTR kTimerChrome = 1;
constexpr UINT kChromeMs = 2000;
constexpr int kDecodeThreads = 2;
const wchar_t kClass[] = L"FlickViewer";
const wchar_t kAppName[] = L"Flick";

RECT monitorRect(HMONITOR m) {
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(m, &mi);
    return mi.rcMonitor;
}

RECT monitorRectAtCursor() {
    POINT pt;
    GetCursorPos(&pt);
    return monitorRect(MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY));
}

PointF toPoint(LPARAM lp) { return {float(GET_X_LPARAM(lp)), float(GET_Y_LPARAM(lp))}; }

D2D1_RECT_F inflate(D2D1_RECT_F r, float d) { return {r.left - d, r.top - d, r.right + d, r.bottom + d}; }
bool inRect(const D2D1_RECT_F& r, PointF p) { return p.x >= r.left && p.x < r.right && p.y >= r.top && p.y < r.bottom; }

// ---- 工具条图标：全部用几何路径画，不依赖图标字体 ----

void drawChevron(ID2D1DeviceContext* dc, ID2D1Brush* b, ID2D1StrokeStyle* st, D2D1_POINT_2F c, float a, bool left,
                 float w) {
    float dx = left ? a * 0.45f : -a * 0.45f;
    dc->DrawLine({c.x + dx, c.y - a}, {c.x - dx, c.y}, b, w, st);
    dc->DrawLine({c.x - dx, c.y}, {c.x + dx, c.y + a}, b, w, st);
}

// 顺时针旋转箭头；counter=true 时水平镜像成逆时针。
void drawRotate(ID2D1DeviceContext* dc, ID2D1Brush* b, ID2D1StrokeStyle* st, D2D1_POINT_2F c, float r, bool counter,
                float w) {
    ComPtr<ID2D1Factory> f;
    dc->GetFactory(&f);
    const float pi = 3.14159265f;
    float a0 = pi * 0.75f, a1 = a0 + pi * 1.5f;  // 从左下开始顺时针扫 270°
    auto at = [&](float t) { return D2D1::Point2F(c.x + r * std::cos(t), c.y + r * std::sin(t)); };

    D2D1_MATRIX_3X2_F old;
    dc->GetTransform(&old);
    if (counter) dc->SetTransform(D2D1::Matrix3x2F::Scale(-1, 1, c) * old);

    ComPtr<ID2D1PathGeometry> arc;
    ComPtr<ID2D1GeometrySink> sink;
    if (SUCCEEDED(f->CreatePathGeometry(&arc)) && SUCCEEDED(arc->Open(&sink))) {
        sink->BeginFigure(at(a0), D2D1_FIGURE_BEGIN_HOLLOW);
        sink->AddArc(D2D1::ArcSegment(at(a1), D2D1::SizeF(r, r), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE,
                                      D2D1_ARC_SIZE_LARGE));
        sink->EndFigure(D2D1_FIGURE_END_OPEN);
        sink->Close();
        dc->DrawGeometry(arc.Get(), b, w, st);
    }
    // 箭头：在终点沿顺时针切线方向
    D2D1_POINT_2F e = at(a1);
    float tx = -std::sin(a1), ty = std::cos(a1), nx = std::cos(a1), ny = std::sin(a1);
    float h = r * 0.75f, half = r * 0.5f;
    ComPtr<ID2D1PathGeometry> head;
    sink.Reset();
    if (SUCCEEDED(f->CreatePathGeometry(&head)) && SUCCEEDED(head->Open(&sink))) {
        sink->BeginFigure({e.x + tx * h, e.y + ty * h}, D2D1_FIGURE_BEGIN_FILLED);
        sink->AddLine({e.x + nx * half, e.y + ny * half});
        sink->AddLine({e.x - nx * half, e.y - ny * half});
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        sink->Close();
        dc->FillGeometry(head.Get(), b);
    }
    dc->SetTransform(old);
}

// "适应窗口"：四个角括号
void drawFit(ID2D1DeviceContext* dc, ID2D1Brush* b, ID2D1StrokeStyle* st, D2D1_POINT_2F c, float a, float w) {
    float l = a * 0.55f;
    for (int sx : {-1, 1})
        for (int sy : {-1, 1}) {
            D2D1_POINT_2F p{c.x + sx * a, c.y + sy * a};
            dc->DrawLine(p, {p.x - sx * l, p.y}, b, w, st);
            dc->DrawLine(p, {p.x, p.y - sy * l}, b, w, st);
        }
}

}  // namespace

// ============================================================================
// 启动 / 窗口
// ============================================================================

int App::run(HINSTANCE inst, const std::wstring& initialPath) {
    if (!createWindow(inst)) return 1;
    decoder_.start(hwnd_, WM_APP_DECODED, kDecodeThreads);

    // 首图预览先排进解码线程，和下面的 D3D/D2D 初始化并行。
    SizeF vp = viewportSize();
    if (!initialPath.empty()) decoder_.setQueue({{initialPath, Level::Preview, UINT(vp.w), UINT(vp.h), 16384}});

    HRESULT hr = renderer_.init(hwnd_, UINT(vp.w), UINT(vp.h));
    if (FAILED(hr)) {
        wchar_t msg[128];
        swprintf(msg, 128, L"无法初始化 Direct3D / Direct2D (0x%08lX)", static_cast<unsigned long>(hr));
        MessageBoxW(nullptr, msg, kAppName, MB_ICONERROR);
        DestroyWindow(hwnd_);
        return 1;
    }
    decoder_.setDevice(renderer_.d3d(), renderer_.deviceGen());
    ShowWindow(hwnd_, SW_SHOW);
    SetForegroundWindow(hwnd_);
    render();  // 先出半透明背景
    trace(L"window shown at %.1f ms", msSinceProcessStart());

    if (!initialPath.empty())
        openFile(initialPath);
    else
        openDialog();

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return int(msg.wParam);
}

bool App::createWindow(HINSTANCE inst) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = wndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kClass;
    if (!RegisterClassExW(&wc)) return false;

    RECT r = monitorRectAtCursor();
    // WS_EX_NOREDIRECTIONBITMAP：内容完全由 DirectComposition 提供，背景才能是半透明。
    hwnd_ = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_APPWINDOW, kClass, kAppName, WS_POPUP, r.left, r.top,
                            r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, this);
    if (!hwnd_) return false;
    dpi_ = GetDpiForWindow(hwnd_);
    DragAcceptFiles(hwnd_, TRUE);
    return true;
}

LRESULT CALLBACK App::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    App* self;
    if (msg == WM_NCCREATE) {
        self = static_cast<App*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        self->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->handle(msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

SizeF App::viewportSize() const {
    RECT rc;
    GetClientRect(hwnd_, &rc);
    return {float(rc.right - rc.left), float(rc.bottom - rc.top)};
}

void App::invalidate() { InvalidateRect(hwnd_, nullptr, FALSE); }

// ============================================================================
// 文件与导航
// ============================================================================

std::wstring App::currentPath() const { return files_.empty() ? std::wstring() : files_.path(cur_); }

// 先以"只有这一张"的列表显示首图，同目录枚举放到后台线程，不挡首帧（大目录/网络盘上很明显）。
void App::openFile(const std::wstring& path) {
    files_.setSingle(path);
    goTo(0);
    uint64_t token = ++folderToken_;
    HWND hwnd = hwnd_;
    std::thread([hwnd, path, token] {
        auto r = std::make_unique<FolderLoad>();
        r->index = r->list.load(path);
        r->token = token;
        if (PostMessageW(hwnd, WM_APP_FOLDER, 0, reinterpret_cast<LPARAM>(r.get()))) r.release();
    }).detach();
}

void App::openDialog() {
    ComPtr<IFileOpenDialog> dlg;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) {
        COMDLG_FILTERSPEC spec[] = {
            {L"图片", L"*.jpg;*.jpeg;*.jpe;*.jfif;*.png;*.bmp;*.gif;*.tif;*.tiff;*.webp;*.heic;*.heif;*.avif;*.jxr"},
            {L"所有文件", L"*.*"}};
        dlg->SetFileTypes(ARRAYSIZE(spec), spec);
        dlg->SetTitle(L"打开图片");
        ComPtr<IShellItem> item;
        PWSTR path = nullptr;
        if (SUCCEEDED(dlg->Show(hwnd_)) && SUCCEEDED(dlg->GetResult(&item)) &&
            SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
            std::wstring p = path;
            CoTaskMemFree(path);
            openFile(p);
            return;
        }
    }
    if (files_.empty()) PostMessageW(hwnd_, WM_CLOSE, 0, 0);
}

void App::goTo(size_t index) {
    if (files_.empty()) return;
    cur_ = index % files_.size();
    navStart_ = nowMs();
    SetWindowTextW(hwnd_, (files_.name(cur_) + L" - " + kAppName).c_str());
    syncShown();
    planDecodes();
    invalidate();
}

void App::navigate(int delta) {
    if (files_.size() < 2) return;
    lastDir_ = delta > 0 ? 1 : -1;
    long n = long(files_.size());
    goTo(size_t(((long(cur_) + delta) % n + n) % n));
}

// ============================================================================
// 解码调度 / 缓存
// ============================================================================

// 优先级：当前预览 > 前进方向下一张预览 > 反方向一张预览 > 当前原图 > 前进方向第二张预览。
// 原图排在邻居预览之后：适应窗口时预览就够清晰，翻页速度更重要。
void App::planDecodes() {
    if (files_.empty() || !renderer_.ready()) return;
    SizeF vp = viewportSize();
    UINT pw = UINT(vp.w), ph = UINT(vp.h), fm = renderer_.maxBitmapSize();
    long n = long(files_.size());
    std::vector<DecodeRequest> reqs;

    auto want = [&](long offset, Level lv) {
        std::wstring p = files_.path(size_t(((long(cur_) + offset) % n + n) % n));
        if (failed_.count(p) || cache_.contains({p, Level::Full})) return;
        if (lv == Level::Preview && cache_.contains({p, Level::Preview})) return;
        for (const auto& r : reqs)
            if (r.level == lv && r.path == p) return;
        reqs.push_back({p, lv, pw, ph, fm});
    };
    want(0, Level::Preview);
    if (n > 1) want(lastDir_, Level::Preview);
    if (n > 2) want(-lastDir_, Level::Preview);
    want(0, Level::Full);
    if (n > 3) want(2 * lastDir_, Level::Preview);
    decoder_.setQueue(std::move(reqs));
}

void App::onDecoded(DecodeResult* raw) {
    std::unique_ptr<DecodeResult> r(raw);
    const wchar_t* lv = r->level == Level::Full ? L"full" : L"preview";
    bool isCurrent = r->path == currentPath();

    if (FAILED(r->hr)) {
        trace(L"decode FAILED 0x%08lX %ls", static_cast<unsigned long>(r->hr), r->path.c_str());
        failed_[r->path] = r->hr;
        if (isCurrent) {
            syncShown();
            invalidate();
        }
        return;
    }
    if (!renderer_.ready()) return;

    double t0 = nowMs();
    ComPtr<ID2D1Bitmap1> bmp;
    HRESULT hr;
    if (r->texture) {
        if (r->deviceGen != renderer_.deviceGen()) {  // 设备重建前建的纹理，作废重排
            planDecodes();
            return;
        }
        hr = renderer_.wrapTexture(r->texture.Get(), r->opaque, &bmp);
    } else {
        hr = renderer_.createBitmap(r->w, r->h, r->stride, r->pixels.get(), r->opaque, &bmp);
    }
    if (FAILED(hr)) {
        trace(L"upload FAILED 0x%08lX %ls (%ls)", static_cast<unsigned long>(hr), r->path.c_str(), lv);
        if (r->level == Level::Preview || !cache_.contains({r->path, Level::Preview})) failed_[r->path] = hr;
        if (isCurrent) {
            syncShown();
            invalidate();
        }
        return;
    }
    trace(L"%ls %ux%u decode %.1f ms, upload %.1f ms (%ls), ui %.1f ms  %ls", lv, r->w, r->h, r->ms,
          r->texture ? r->uploadMs : nowMs() - t0, r->texture ? L"worker" : L"ui", nowMs() - t0, r->path.c_str());

    imageSize_[r->path] = {r->imageW, r->imageH};
    std::wstring cur = currentPath();
    cache_.put({r->path, r->level}, bmp, size_t(r->w) * r->h * 4, [&](const CacheKey& k) { return k.path == cur; });
    if (isCurrent) {
        syncShown();
        invalidate();
    }
}

// 把缓存里当前图的最佳位图同步到 shown_；切到新图时重置视图。
void App::syncShown() {
    if (files_.empty()) return;
    std::wstring path = currentPath();

    auto f = failed_.find(path);
    if (f != failed_.end()) {
        shown_ = Shown{path, nullptr, nullptr, f->second};
        return;
    }
    ComPtr<ID2D1Bitmap1> preview, full;
    if (auto* b = cache_.get({path, Level::Preview})) preview = *b;
    if (auto* b = cache_.get({path, Level::Full})) full = *b;
    if (!preview && !full) return;  // 还没解码好：继续显示上一张

    if (shown_.path != path || FAILED(shown_.error)) {
        auto sz = imageSize_[path];
        shown_ = Shown{path, preview, full, S_OK};
        view_.reset({float(sz.first), float(sz.second)}, viewportSize());
        if (navStart_ > 0) {
            trace(L"switch to %ls in %.1f ms (%ls)", files_.name(cur_).c_str(), nowMs() - navStart_,
                  full ? L"full" : L"preview");
            navStart_ = 0;
        }
    } else {
        if (preview) shown_.preview = preview;
        if (full) shown_.full = full;
    }
}

void App::recoverDevice() {
    trace(L"device lost, recreating");
    cache_.clear();
    shown_ = Shown{};
    brush_.Reset();
    stroke_.Reset();
    decoder_.setDevice(nullptr, 0);
    renderer_.release();
    SizeF vp = viewportSize();
    if (FAILED(renderer_.init(hwnd_, UINT(vp.w), UINT(vp.h)))) {
        MessageBoxW(hwnd_, L"显卡设备丢失且无法恢复", kAppName, MB_ICONERROR);
        PostMessageW(hwnd_, WM_CLOSE, 0, 0);
        return;
    }
    decoder_.setDevice(renderer_.d3d(), renderer_.deviceGen());
    planDecodes();
    invalidate();
}

// ============================================================================
// 绘制
// ============================================================================

void App::ensureResources() {
    auto* dc = renderer_.dc();
    if (!brush_) {
        dc->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), &brush_);
        ComPtr<ID2D1Factory> f;
        dc->GetFactory(&f);
        f->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                                         D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND),
                             nullptr, 0, &stroke_);
    }
    if (textDpi_ == dpi_) return;
    textDpi_ = dpi_;
    float k = dpiScale();
    auto* dw = renderer_.dwrite();
    auto make = [&](float size, DWRITE_FONT_WEIGHT weight, ComPtr<IDWriteTextFormat>& out) {
        out.Reset();
        dw->CreateTextFormat(L"Segoe UI", nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                             size * k, L"zh-CN", &out);
    };
    make(14, DWRITE_FONT_WEIGHT_NORMAL, infoFont_);
    make(14, DWRITE_FONT_WEIGHT_SEMI_BOLD, labelFont_);
    make(18, DWRITE_FONT_WEIGHT_NORMAL, messageFont_);
    if (infoFont_) {  // 文件名过长时省略号截断，不换行
        infoFont_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        DWRITE_TRIMMING trim = {DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        ComPtr<IDWriteInlineObject> ellipsis;
        dw->CreateEllipsisTrimmingSign(infoFont_.Get(), &ellipsis);
        infoFont_->SetTrimming(&trim, ellipsis.Get());
    }
    for (auto* f : {labelFont_.Get(), messageFont_.Get()}) {
        if (!f) continue;
        f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }
}

void App::render() {
    if (!renderer_.ready()) return;
    ensureResources();
    auto* dc = renderer_.dc();
    renderer_.begin();
    dc->Clear(D2D1::ColorF(0.03f, 0.03f, 0.03f, opaque_ ? 1.0f : 0.86f));

    bool hasImage = shown_.preview || shown_.full;
    if (FAILED(shown_.error)) {
        wchar_t code[32];
        swprintf(code, 32, L"0x%08lX", static_cast<unsigned long>(shown_.error));
        size_t slash = shown_.path.find_last_of(L'\\');
        drawCenteredMessage(dc, L"无法打开 " + shown_.path.substr(slash + 1) + L"\n" + code);
    } else if (hasImage) {
        drawImage(dc);
    } else if (files_.empty()) {
        drawCenteredMessage(dc, L"把图片拖到这里，或按 Ctrl+O 打开");
    }
    if (chromeVisible_ && !files_.empty()) drawChrome(dc);

    if (!renderer_.endAndPresent()) {
        recoverDevice();
        return;
    }
    if (!firstFrameLogged_ && hasImage) {
        firstFrameLogged_ = true;
        trace(L"FIRST IMAGE FRAME presented at %.1f ms since process start", msSinceProcessStart());
    }
}

void App::drawImage(ID2D1DeviceContext* dc) {
    SizeF img = view_.image();
    float s = view_.scale();
    // 预览像素够用（不需要放大）就画预览：比画全尺寸原图再缩小省 GPU。
    ID2D1Bitmap1* bmp = shown_.full.Get();
    if (shown_.preview && (!bmp || float(shown_.preview->GetPixelSize().width) + 0.5f >= img.w * s))
        bmp = shown_.preview.Get();
    float pixelZoom = img.w * s / float(bmp->GetPixelSize().width);
    // 放大到 4 倍以上切最近邻，方便看像素；其余用高质量三次插值。
    auto interp =
        pixelZoom >= 4.0f ? D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR : D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC;

    PointF c = view_.center();
    dc->SetTransform(D2D1::Matrix3x2F::Translation(-img.w / 2, -img.h / 2) *
                     D2D1::Matrix3x2F::Rotation(90.0f * float(view_.turns())) * D2D1::Matrix3x2F::Scale(s, s) *
                     D2D1::Matrix3x2F::Translation(c.x, c.y));
    D2D1_RECT_F dst = D2D1::RectF(0, 0, img.w, img.h);
    dc->DrawBitmap(bmp, &dst, 1.0f, interp, nullptr, nullptr);
    dc->SetTransform(D2D1::Matrix3x2F::Identity());
}

void App::drawCenteredMessage(ID2D1DeviceContext* dc, const std::wstring& text) {
    if (!messageFont_) return;
    SizeF vp = viewportSize();
    brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.8f));
    dc->DrawTextW(text.c_str(), UINT32(text.size()), messageFont_.Get(), D2D1::RectF(0, 0, vp.w, vp.h),
                  brush_.Get());
}

void App::layoutToolbar(D2D1_RECT_F& bar, D2D1_RECT_F (&btn)[BtnCount]) const {
    float k = dpiScale();
    float bs = 44 * k, gap = 6 * k, pad = 8 * k;
    constexpr float n = BtnCount;
    float w = n * bs + (n - 1) * gap + 2 * pad, h = bs + 2 * pad;
    SizeF vp = viewportSize();
    float x0 = std::floor((vp.w - w) / 2), y0 = std::floor(vp.h - h - 32 * k);
    bar = {x0, y0, x0 + w, y0 + h};
    for (int i = 0; i < BtnCount; ++i) {
        float x = x0 + pad + float(i) * (bs + gap);
        btn[i] = {x, y0 + pad, x + bs, y0 + pad + bs};
    }
}

void App::drawChrome(ID2D1DeviceContext* dc) {
    float k = dpiScale();
    SizeF vp = viewportSize();

    // 左上角信息：文件名 · 序号 · 尺寸 · 缩放
    if (infoFont_ && !shown_.path.empty()) {
        std::wstring info = files_.name(cur_) + L"    " + std::to_wstring(cur_ + 1) + L" / " +
                            std::to_wstring(files_.size());
        if (shown_.preview || shown_.full) {
            SizeF img = view_.image();
            info += L"    " + std::to_wstring(int(img.w)) + L" × " + std::to_wstring(int(img.h)) + L"    " +
                    std::to_wstring(int(std::lround(view_.scale() * 100))) + L"%";
        }
        ComPtr<IDWriteTextLayout> layout;
        if (SUCCEEDED(renderer_.dwrite()->CreateTextLayout(info.c_str(), UINT32(info.size()), infoFont_.Get(),
                                                           vp.w * 0.7f, 64 * k, &layout))) {
            DWRITE_TEXT_METRICS tm;
            layout->GetMetrics(&tm);
            float x = 20 * k, y = 18 * k, px = 12 * k, py = 7 * k;
            brush_->SetColor(D2D1::ColorF(0.08f, 0.08f, 0.08f, 0.78f));
            dc->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(x, y, x + tm.width + 2 * px, y + tm.height + 2 * py), 8 * k, 8 * k),
                brush_.Get());
            brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.92f));
            dc->DrawTextLayout(D2D1::Point2F(x + px, y + py), layout.Get(), brush_.Get());
        }
    }

    // 底部工具条
    D2D1_RECT_F bar, btn[BtnCount];
    layoutToolbar(bar, btn);
    brush_->SetColor(D2D1::ColorF(0.10f, 0.10f, 0.10f, 0.82f));
    dc->FillRoundedRectangle(D2D1::RoundedRect(bar, 14 * k, 14 * k), brush_.Get());

    float sw = 2.0f * k;
    for (int i = 0; i < BtnCount; ++i) {
        const D2D1_RECT_F& r = btn[i];
        if (i == hover_) {
            brush_->SetColor(D2D1::ColorF(1, 1, 1, i == pressed_ ? 0.24f : 0.14f));
            dc->FillRoundedRectangle(D2D1::RoundedRect(r, 10 * k, 10 * k), brush_.Get());
        }
        brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.92f));
        D2D1_POINT_2F c{(r.left + r.right) / 2, (r.top + r.bottom) / 2};
        switch (i) {
            case BtnPrev: drawChevron(dc, brush_.Get(), stroke_.Get(), c, 8 * k, true, sw); break;
            case BtnNext: drawChevron(dc, brush_.Get(), stroke_.Get(), c, 8 * k, false, sw); break;
            case BtnRotL: drawRotate(dc, brush_.Get(), stroke_.Get(), c, 8 * k, true, sw); break;
            case BtnRotR: drawRotate(dc, brush_.Get(), stroke_.Get(), c, 8 * k, false, sw); break;
            case BtnFit:
                if (view_.isFit() && view_.fitScale() < 1.0f) {  // 当前是适应 → 按钮切到 1:1
                    if (labelFont_) dc->DrawTextW(L"1:1", 3, labelFont_.Get(), r, brush_.Get());
                } else {
                    drawFit(dc, brush_.Get(), stroke_.Get(), c, 8 * k, sw);
                }
                break;
        }
    }
}

// ============================================================================
// 交互
// ============================================================================

void App::showChrome() {
    SetTimer(hwnd_, kTimerChrome, kChromeMs, nullptr);
    if (!chromeVisible_) {
        chromeVisible_ = true;
        invalidate();
    }
}

App::Button App::hitButton(PointF p) const {
    D2D1_RECT_F bar, btn[BtnCount];
    layoutToolbar(bar, btn);
    for (int i = 0; i < BtnCount; ++i)
        if (inRect(btn[i], p)) return Button(i);
    return BtnNone;
}

bool App::overToolbar(PointF p) const {
    D2D1_RECT_F bar, btn[BtnCount];
    layoutToolbar(bar, btn);
    return inRect(inflate(bar, 8 * dpiScale()), p);
}

bool App::overImage(PointF p) const {
    return (shown_.preview || shown_.full) && view_.displayRect().contains(p);
}

void App::press(Button b) {
    switch (b) {
        case BtnPrev: navigate(-1); return;
        case BtnNext: navigate(1); return;
        case BtnRotL: view_.rotate(-1); break;
        case BtnRotR: view_.rotate(1); break;
        case BtnFit: {
            SizeF vp = viewportSize();
            toggleFitActual({vp.w / 2, vp.h / 2});
            return;
        }
        default: return;
    }
    invalidate();
}

void App::zoomBy(float factor, PointF anchor) {
    if (!(shown_.preview || shown_.full)) return;
    view_.zoomAt(factor, anchor);
    showChrome();
    invalidate();
}

void App::toggleFitActual(PointF anchor) {
    if (!(shown_.preview || shown_.full)) return;
    if (view_.isFit())
        view_.setScale(1.0f, anchor);
    else
        view_.toFit();
    showChrome();
    invalidate();
}

LRESULT App::handle(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_APP_DECODED:
            onDecoded(reinterpret_cast<DecodeResult*>(lp));
            return 0;
        case WM_APP_FOLDER: {
            std::unique_ptr<FolderLoad> r(reinterpret_cast<FolderLoad*>(lp));
            if (r->token != folderToken_) return 0;  // 期间又打开了别的文件
            files_ = std::move(r->list);
            cur_ = r->index;
            planDecodes();  // 现在知道邻居了，开始预取
            invalidate();
            return 0;
        }

        case WM_PAINT:
            ValidateRect(hwnd_, nullptr);
            render();
            return 0;
        case WM_ERASEBKGND:
            return 1;

        case WM_SIZE: {
            UINT w = LOWORD(lp), h = HIWORD(lp);
            if (renderer_.ready() && FAILED(renderer_.resize(w, h))) recoverDevice();
            view_.setViewport({float(w), float(h)});
            invalidate();
            return 0;
        }
        case WM_DPICHANGED:
        case WM_DISPLAYCHANGE: {
            if (msg == WM_DPICHANGED) dpi_ = HIWORD(wp);
            RECT r = monitorRect(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST));
            SetWindowPos(hwnd_, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            invalidate();
            return 0;
        }

        case WM_MOUSEMOVE: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            PointF p = toPoint(lp);
            if (pt.x != lastMove_.x || pt.y != lastMove_.y) {  // 过滤系统发的"假"移动消息
                lastMove_ = pt;
                showChrome();
            }
            if (mouseDown_ && pressed_ == BtnNone) {
                int th = GetSystemMetrics(SM_CXDRAG);
                if (!dragging_ && (std::abs(pt.x - downPt_.x) > th || std::abs(pt.y - downPt_.y) > th)) dragging_ = true;
                if (dragging_ && view_.canPan()) {
                    view_.panBy(float(pt.x - lastPt_.x), float(pt.y - lastPt_.y));
                    invalidate();
                }
                lastPt_ = pt;
            }
            Button h = chromeVisible_ ? hitButton(p) : BtnNone;
            if (h != hover_) {
                hover_ = h;
                invalidate();
            }
            return 0;
        }
        case WM_LBUTTONDOWN: {
            SetCapture(hwnd_);
            mouseDown_ = true;
            dragging_ = false;
            downPt_ = lastPt_ = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            pressed_ = chromeVisible_ ? hitButton(toPoint(lp)) : BtnNone;
            if (pressed_ != BtnNone) invalidate();
            return 0;
        }
        case WM_LBUTTONUP: {
            if (!mouseDown_) return 0;
            mouseDown_ = false;
            ReleaseCapture();
            PointF p = toPoint(lp);
            if (pressed_ != BtnNone) {
                Button b = pressed_;
                pressed_ = BtnNone;
                if (hitButton(p) == b) press(b);
                invalidate();
            } else if (!dragging_ && !overImage(p) && !(chromeVisible_ && overToolbar(p))) {
                PostMessageW(hwnd_, WM_CLOSE, 0, 0);  // 点背景关闭（Picasa 习惯）
            }
            dragging_ = false;
            return 0;
        }
        case WM_LBUTTONDBLCLK: {
            PointF p = toPoint(lp);
            Button b = chromeVisible_ ? hitButton(p) : BtnNone;
            if (b != BtnNone)
                press(b);  // 连点工具条按钮时第二下是双击消息，照样当一次点击
            else if (overImage(p))
                toggleFitActual(p);
            return 0;
        }
        case WM_CAPTURECHANGED:
            mouseDown_ = dragging_ = false;
            pressed_ = BtnNone;
            return 0;
        case WM_MOUSEWHEEL: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(hwnd_, &pt);
            float notches = float(GET_WHEEL_DELTA_WPARAM(wp)) / WHEEL_DELTA;
            zoomBy(std::pow(2.0f, notches / 3.0f), {float(pt.x), float(pt.y)});
            return 0;
        }
        case WM_XBUTTONUP:
            navigate(GET_XBUTTON_WPARAM(wp) == XBUTTON1 ? -1 : 1);
            return TRUE;
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT) {
                POINT pt;
                GetCursorPos(&pt);
                ScreenToClient(hwnd_, &pt);
                bool pan = view_.canPan() && overImage({float(pt.x), float(pt.y)});
                SetCursor(LoadCursorW(nullptr, pan ? IDC_SIZEALL : IDC_ARROW));
                return TRUE;
            }
            break;
        case WM_TIMER:
            if (wp == kTimerChrome) {
                POINT pt;
                GetCursorPos(&pt);
                ScreenToClient(hwnd_, &pt);
                if (overToolbar({float(pt.x), float(pt.y)})) return 0;  // 鼠标停在工具条上就不隐藏
                KillTimer(hwnd_, kTimerChrome);
                chromeVisible_ = false;
                hover_ = BtnNone;
                invalidate();
            }
            return 0;

        case WM_KEYDOWN: {
            bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
            SizeF vp = viewportSize();
            PointF mid{vp.w / 2, vp.h / 2};
            switch (wp) {
                case VK_ESCAPE: PostMessageW(hwnd_, WM_CLOSE, 0, 0); break;
                case VK_LEFT: case VK_PRIOR: case VK_BACK: navigate(-1); break;
                case VK_RIGHT: case VK_NEXT: case VK_SPACE: navigate(1); break;
                case VK_HOME: goTo(0); break;
                case VK_END: if (!files_.empty()) goTo(files_.size() - 1); break;
                case VK_UP: case VK_OEM_PLUS: case VK_ADD: zoomBy(1.25f, mid); break;
                case VK_DOWN: case VK_OEM_MINUS: case VK_SUBTRACT: zoomBy(0.8f, mid); break;
                case '0': case VK_NUMPAD0: view_.toFit(); showChrome(); invalidate(); break;
                case '1': case VK_NUMPAD1: if (shown_.preview || shown_.full) { view_.setScale(1.0f, mid); showChrome(); invalidate(); } break;
                case VK_OEM_4: press(BtnRotL); break;  // [
                case VK_OEM_6: press(BtnRotR); break;  // ]
                case 'R': if (ctrl) press(shift ? BtnRotL : BtnRotR); break;
                case 'O': if (ctrl) openDialog(); break;
                case 'W': if (ctrl) PostMessageW(hwnd_, WM_CLOSE, 0, 0); break;
                case 'B': opaque_ = !opaque_; invalidate(); break;
            }
            return 0;
        }

        case WM_DROPFILES: {
            HDROP drop = reinterpret_cast<HDROP>(wp);
            UINT len = DragQueryFileW(drop, 0, nullptr, 0);
            std::wstring path(len, L'\0');
            DragQueryFileW(drop, 0, path.data(), len + 1);
            DragFinish(drop);
            if (!path.empty()) openFile(path);
            return 0;
        }

        case WM_CLOSE:
            ShowWindow(hwnd_, SW_HIDE);  // 先隐藏，关闭手感是即时的；解码线程退出在后面
            DestroyWindow(hwnd_);
            return 0;
        case WM_DESTROY:
            KillTimer(hwnd_, kTimerChrome);
            decoder_.stop();
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

}  // namespace kt
