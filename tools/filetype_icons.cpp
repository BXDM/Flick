// 开发工具（只在 Windows 上运行，不随产物分发）：Flick 的图片文件类型图标。
//   filetype_icons preview <out.png>          两种设计方向的对比预览
//   filetype_icons ico <A|B> <outdir>         每种格式生成一个多尺寸 .ico（ft_jpg.ico ...）
// 编译：clang++ -std=c++20 -municode -DUNICODE -D_UNICODE -DNTDDI_VERSION=0x0A000006 -D_WIN32_WINNT=0x0A00
//       tools/filetype_icons.cpp -o build/host/filetype_icons.exe -ld2d1 -ldwrite -lwindowscodecs -lole32 -luuid
//
// 设计：和软件图标同一套画法（太阳 + 两座圆顶山），每类格式一个颜色，大尺寸标格式名，小尺寸只留图形。
//   A "纸张"：白色文档页 + 右上折角，上半是彩色小风景窗，下面写格式名 —— 一眼看出是"文件"而不是程序。
//   B "卡片"：和软件图标同形的横向彩色卡片，右下角白色标签写格式名 —— 更鲜艳，但和软件图标更像。
#include <d2d1_3.h>
#include <dwrite.h>
#include <wincodec.h>
#include <windows.h>
#include <wrl/client.h>

#include <cmath>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

struct Fmt {
    const wchar_t* label;  // 图标上写的字
    const wchar_t* file;   // 输出文件名后缀
    UINT32 top, bottom;    // 风景渐变（上 → 下）
    UINT32 ink;            // 文字颜色
    int glyph;             // 0 风景、1 风景+播放（动图）、2 贝塞尔节点（矢量）、3 风景+透明格（PNG）
};

// 色相彼此拉开，同一列表里一眼分得清；JPG 用软件图标的桃粉色
static const Fmt kFmts[] = {
    {L"JPG", L"jpg", 0xFFA98B, 0xFF5590, 0xE0457A, 0},
    {L"PNG", L"png", 0x7CCBFF, 0x3D7DFF, 0x2F6BE8, 3},
    {L"GIF", L"gif", 0xC79BFF, 0x7C4DFF, 0x6A3BE8, 1},
    {L"SVG", L"svg", 0x6FE3A8, 0x17B57A, 0x0E9A66, 2},
    {L"WEBP", L"webp", 0x67E0E0, 0x1597B0, 0x0F8199, 0},
    {L"HEIC", L"heic", 0xFFCB6B, 0xFF8A3D, 0xE8701F, 0},
    {L"AVIF", L"avif", 0xFF9BD2, 0xD9479B, 0xC23485, 0},
    {L"TIFF", L"tiff", 0x9DB4D6, 0x5B6F96, 0x4A5C80, 0},
    {L"BMP", L"bmp", 0xB9C2CC, 0x77838F, 0x5F6A75, 0},
    {L"ICO", L"ico", 0xFFE07A, 0xF2B21B, 0xC98E00, 0},
    {L"JXL", L"jxl", 0xA8E36F, 0x5BAE2A, 0x4A9420, 0},
    {L"JXR", L"jxr", 0x8FA9FF, 0x4B5FD6, 0x3E50C0, 0},
};

struct Ctx {
    ComPtr<ID2D1Factory1> f;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IDWriteFactory> dw;
};

static ComPtr<ID2D1LinearGradientBrush> grad(ID2D1DeviceContext* dc, UINT32 a, UINT32 b, D2D1_POINT_2F p0,
                                             D2D1_POINT_2F p1, float alpha = 1) {
    D2D1_GRADIENT_STOP st[] = {{0.0f, D2D1::ColorF(a, alpha)}, {1.0f, D2D1::ColorF(b, alpha)}};
    ComPtr<ID2D1GradientStopCollection> sc;
    dc->CreateGradientStopCollection(st, 2, &sc);
    ComPtr<ID2D1LinearGradientBrush> g;
    dc->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(p0, p1), sc.Get(), &g);
    return g;
}

static ComPtr<ID2D1SolidColorBrush> solid(ID2D1DeviceContext* dc, UINT32 c, float a = 1) {
    ComPtr<ID2D1SolidColorBrush> b;
    dc->CreateSolidColorBrush(D2D1::ColorF(c, a), &b);
    return b;
}

// 在矩形 r（圆角 rad）里画彩色小风景：渐变底、太阳、两座圆顶山；按格式加点缀
// labelBR：右下角要放标签（方案 B），矢量曲线收到上半部，不被标签压住
static void drawScene(Ctx& c, ID2D1DeviceContext* dc, const Fmt& fm, D2D1_RECT_F r, float rad, bool small,
                      bool labelBR = false) {
    float w = r.right - r.left, h = r.bottom - r.top;
    auto P = [&](float u, float v) { return D2D1::Point2F(r.left + u * w, r.top + v * h); };
    // 曲线用：有标签时纵向压到 0.06..0.62
    auto Q = [&](float u, float v) { return labelBR ? P(u * 0.92f, 0.04f + v * 0.70f) : P(u, v); };
    D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(r, rad, rad);
    ComPtr<ID2D1RoundedRectangleGeometry> clip;
    c.f->CreateRoundedRectangleGeometry(rr, &clip);
    dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), clip.Get()), nullptr);

    if (fm.glyph == 3) {  // PNG：底色上铺一层淡淡的棋盘格，暗示透明
        dc->FillRectangle(r, grad(dc, fm.top, fm.bottom, P(0, 0), P(0, 1)).Get());
        float cell = std::max(1.0f, std::round(h / (small ? 3.0f : 6.0f)));
        auto wb = solid(dc, 0xFFFFFF, 0.22f);
        for (int y = 0; r.top + y * cell < r.bottom; ++y)
            for (int x = 0; r.left + x * cell < r.right; ++x)
                if ((x + y) & 1)
                    dc->FillRectangle(D2D1::RectF(r.left + x * cell, r.top + y * cell, r.left + (x + 1) * cell,
                                                  r.top + (y + 1) * cell),
                                      wb.Get());
    } else {
        dc->FillRectangle(r, grad(dc, fm.top, fm.bottom, P(0, 0), P(0, 1)).Get());
    }

    if (fm.glyph == 2) {  // SVG：一条贝塞尔曲线 + 两个方形节点和控制柄
        ComPtr<ID2D1PathGeometry> pg;
        ComPtr<ID2D1GeometrySink> s;
        c.f->CreatePathGeometry(&pg);
        pg->Open(&s);
        s->BeginFigure(Q(0.16f, 0.74f), D2D1_FIGURE_BEGIN_HOLLOW);
        s->AddBezier(D2D1::BezierSegment(Q(0.30f, 0.10f), Q(0.66f, 0.95f), Q(0.84f, 0.30f)));
        s->EndFigure(D2D1_FIGURE_END_OPEN);
        s->Close();
        auto wb = solid(dc, 0xFFFFFF);
        ComPtr<ID2D1StrokeStyle> round;
        c.f->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                                           D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND),
                               nullptr, 0, &round);
        float lw = std::max(1.0f, h * 0.075f);
        if (!small) {
            auto hb = solid(dc, 0xFFFFFF, 0.65f);
            dc->DrawLine(Q(0.16f, 0.74f), Q(0.30f, 0.22f), hb.Get(), lw * 0.45f, round.Get());
            dc->DrawLine(Q(0.84f, 0.30f), Q(0.68f, 0.74f), hb.Get(), lw * 0.45f, round.Get());
            for (auto q : {Q(0.30f, 0.22f), Q(0.68f, 0.74f)})
                dc->FillEllipse(D2D1::Ellipse(q, lw * 0.75f, lw * 0.75f), wb.Get());
        }
        dc->DrawGeometry(pg.Get(), wb.Get(), lw, round.Get());
        float k = small ? lw * 1.1f : lw * 1.3f;
        for (auto q : {Q(0.16f, 0.74f), Q(0.84f, 0.30f)}) {
            D2D1_RECT_F nr = D2D1::RectF(q.x - k, q.y - k, q.x + k, q.y + k);
            dc->FillRectangle(nr, wb.Get());
            if (!small) dc->DrawRectangle(nr, solid(dc, fm.ink).Get(), std::max(1.0f, lw * 0.35f));
        }
    } else {
        // 太阳
        dc->FillEllipse(D2D1::Ellipse(P(0.33f, 0.30f), h * 0.13f, h * 0.13f), solid(dc, 0xFFFFFF, 0.92f).Get());
        // 两座山（同软件图标）
        ComPtr<ID2D1PathGeometry> mtn;
        ComPtr<ID2D1GeometrySink> s;
        c.f->CreatePathGeometry(&mtn);
        mtn->Open(&s);
        s->BeginFigure(P(-0.06f, 1.10f), D2D1_FIGURE_BEGIN_FILLED);
        for (auto pt : {P(-0.06f, 1.02f), P(0.30f, 0.58f), P(0.47f, 0.73f), P(0.73f, 0.42f), P(1.06f, 0.82f),
                        P(1.06f, 1.10f)})
            s->AddLine(pt);
        s->EndFigure(D2D1_FIGURE_END_CLOSED);
        s->Close();
        auto pale = solid(dc, 0xFFFFFF, 0.78f);
        ComPtr<ID2D1StrokeStyle> round;
        c.f->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                                           D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND),
                               nullptr, 0, &round);
        dc->FillGeometry(mtn.Get(), pale.Get());
        dc->DrawGeometry(mtn.Get(), pale.Get(), w * 0.05f, round.Get());
        if (fm.glyph == 1) {  // GIF：右上角一个播放三角
            float cx = r.left + 0.76f * w, cy = r.top + 0.26f * h, k = h * 0.15f;
            ComPtr<ID2D1PathGeometry> tri;
            c.f->CreatePathGeometry(&tri);
            tri->Open(&s);
            s->BeginFigure({cx - k * 0.7f, cy - k}, D2D1_FIGURE_BEGIN_FILLED);
            s->AddLine({cx + k, cy});
            s->AddLine({cx - k * 0.7f, cy + k});
            s->EndFigure(D2D1_FIGURE_END_CLOSED);
            s->Close();
            auto wb = solid(dc, 0xFFFFFF);
            dc->FillGeometry(tri.Get(), wb.Get());
            dc->DrawGeometry(tri.Get(), wb.Get(), k * 0.35f, round.Get());
        }
    }
    dc->PopLayer();
}

static void drawLabel(Ctx& c, ID2D1DeviceContext* dc, const wchar_t* text, D2D1_RECT_F box, float size, UINT32 color,
                      float alpha = 1) {
    ComPtr<IDWriteTextFormat> tf;
    c.dw->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL,
                           DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &tf);
    tf->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    tf->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    tf->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    dc->DrawTextW(text, UINT32(wcslen(text)), tf.Get(), box, solid(dc, color, alpha).Get());
}

// A：纸张。画布 s×s。
static void drawA(Ctx& c, ID2D1DeviceContext* dc, const Fmt& fm, float x, float y, float s) {
    bool tiny = s < 28, small = s < 44;
    float pw = std::round(s * (tiny ? 0.80f : 0.72f)), ph = std::round(s * (tiny ? 0.94f : 0.90f));
    float l = x + std::round((s - pw) / 2), t = y + std::round((s - ph) / 2), rgt = l + pw, b = t + ph;
    float rad = std::max(1.0f, s * 0.05f), fold = std::round(s * (tiny ? 0.24f : 0.20f));
    float hl = s >= 32 ? 0.5f : 0.0f;  // 描边对齐半像素

    ComPtr<ID2D1PathGeometry> page;
    ComPtr<ID2D1GeometrySink> sk;
    c.f->CreatePathGeometry(&page);
    page->Open(&sk);
    auto arc = [&](D2D1_POINT_2F to) {
        sk->AddArc(D2D1::ArcSegment(to, D2D1::SizeF(rad, rad), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
    };
    sk->BeginFigure({l + hl + rad, t + hl}, D2D1_FIGURE_BEGIN_FILLED);
    sk->AddLine({rgt - hl - fold, t + hl});
    sk->AddLine({rgt - hl, t + hl + fold});
    sk->AddLine({rgt - hl, b - hl - rad});
    arc({rgt - hl - rad, b - hl});
    sk->AddLine({l + hl + rad, b - hl});
    arc({l + hl, b - hl - rad});
    sk->AddLine({l + hl, t + hl + rad});
    arc({l + hl + rad, t + hl});
    sk->EndFigure(D2D1_FIGURE_END_CLOSED);
    sk->Close();
    // 投影（大尺寸才有）
    if (!small) {
        D2D1_MATRIX_3X2_F m;
        dc->GetTransform(&m);
        dc->SetTransform(D2D1::Matrix3x2F::Translation(0, s * 0.012f) * m);
        dc->FillGeometry(page.Get(), solid(dc, 0x000000, 0.10f).Get());
        dc->SetTransform(m);
    }
    dc->FillGeometry(page.Get(), grad(dc, 0xFFFFFF, 0xF1F3F6, {0, t}, {0, b}).Get());
    dc->DrawGeometry(page.Get(), solid(dc, 0x000000, 0.22f).Get(), 1.0f);

    // 折角
    ComPtr<ID2D1PathGeometry> fg;
    c.f->CreatePathGeometry(&fg);
    fg->Open(&sk);
    sk->BeginFigure({rgt - hl - fold, t + hl}, D2D1_FIGURE_BEGIN_FILLED);
    sk->AddLine({rgt - hl - fold, t + hl + fold - rad});
    sk->AddArc(D2D1::ArcSegment({rgt - hl - fold + rad, t + hl + fold}, D2D1::SizeF(rad, rad), 0,
                                D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
    sk->AddLine({rgt - hl, t + hl + fold});
    sk->EndFigure(D2D1_FIGURE_END_CLOSED);
    sk->Close();
    dc->FillGeometry(fg.Get(), solid(dc, 0xDCE0E6).Get());
    dc->DrawGeometry(fg.Get(), solid(dc, 0x000000, 0.22f).Get(), 1.0f);

    // 彩色风景窗：大尺寸放在上半，下面写字；小尺寸占满纸张下半，不写字
    float m = std::round(s * (tiny ? 0.10f : 0.09f));
    D2D1_RECT_F win;
    if (small)
        win = D2D1::RectF(l + m, t + std::round(ph * 0.36f), rgt - m, b - m);
    else
        win = D2D1::RectF(l + m, t + std::round(ph * 0.25f), rgt - m, t + std::round(ph * 0.66f));
    drawScene(c, dc, fm, win, std::max(1.0f, s * 0.035f), small);
    if (!small) {
        float fs = s * (wcslen(fm.label) > 3 ? 0.135f : 0.155f);
        drawLabel(c, dc, fm.label, D2D1::RectF(l, t + ph * 0.68f, rgt, b - s * 0.04f), fs, fm.ink);
    }
}

// B：横向彩色卡片 + 白色标签
static void drawB(Ctx& c, ID2D1DeviceContext* dc, const Fmt& fm, float x, float y, float s) {
    bool small = s < 44;
    float m = std::round(s * 0.04f), w = s - 2 * m, h = std::round(w * 0.80f);
    float x0 = x + m, y0 = y + std::round((s - h) / 2);
    if (!small) {  // 投影
        D2D1_ROUNDED_RECT sh = D2D1::RoundedRect(D2D1::RectF(x0, y0 + s * 0.015f, x0 + w, y0 + h + s * 0.015f),
                                                 w * 0.12f, w * 0.12f);
        dc->FillRoundedRectangle(sh, solid(dc, 0x000000, 0.12f).Get());
    }
    drawScene(c, dc, fm, D2D1::RectF(x0, y0, x0 + w, y0 + h), w * 0.12f, small, !small);
    if (!small) {
        float lw = std::round(w * (wcslen(fm.label) > 3 ? 0.52f : 0.44f)), lh = std::round(h * 0.30f);
        float lx = x0 + w - lw - std::round(w * 0.05f), ly = y0 + h - lh - std::round(h * 0.07f);
        D2D1_ROUNDED_RECT pill = D2D1::RoundedRect(D2D1::RectF(lx, ly, lx + lw, ly + lh), lh * 0.28f, lh * 0.28f);
        dc->FillRoundedRectangle(pill, solid(dc, 0xFFFFFF).Get());
        drawLabel(c, dc, fm.label, pill.rect, lh * 0.62f, fm.ink);
    }
}

static bool makeTarget(Ctx& c, UINT w, UINT h, ComPtr<IWICBitmap>& bmp, ComPtr<ID2D1DeviceContext>& dc) {
    if (FAILED(c.wic->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bmp))) return false;
    ComPtr<ID2D1RenderTarget> rt;
    auto rp = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                                           D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    return SUCCEEDED(c.f->CreateWicBitmapRenderTarget(bmp.Get(), &rp, &rt)) && SUCCEEDED(rt.As(&dc));
}

static bool encodePng(Ctx& c, IWICBitmap* bmp, std::vector<BYTE>& out) {
    ComPtr<IStream> st;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &st))) return false;
    ComPtr<IWICBitmapEncoder> enc;
    ComPtr<IWICBitmapFrameEncode> fr;
    if (FAILED(c.wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) ||
        FAILED(enc->Initialize(st.Get(), WICBitmapEncoderNoCache)) || FAILED(enc->CreateNewFrame(&fr, nullptr)) ||
        FAILED(fr->Initialize(nullptr)) || FAILED(fr->WriteSource(bmp, nullptr)) || FAILED(fr->Commit()) ||
        FAILED(enc->Commit()))
        return false;
    STATSTG ss;
    st->Stat(&ss, STATFLAG_NONAME);
    out.resize(size_t(ss.cbSize.QuadPart));
    LARGE_INTEGER zero{};
    st->Seek(zero, STREAM_SEEK_SET, nullptr);
    ULONG rd = 0;
    st->Read(out.data(), ULONG(out.size()), &rd);
    return rd == out.size();
}

using DrawFn = void (*)(Ctx&, ID2D1DeviceContext*, const Fmt&, float, float, float);

static int preview(Ctx& c, const wchar_t* out) {
    const UINT W = 1700, H = 1180;
    ComPtr<IWICBitmap> bmp;
    ComPtr<ID2D1DeviceContext> dc;
    if (!makeTarget(c, W, H, bmp, dc)) return 1;
    dc->BeginDraw();
    dc->Clear(D2D1::ColorF(0xF3F3F3));
    DrawFn fns[2] = {drawA, drawB};
    const wchar_t* names[2] = {L"方案 A：纸张", L"方案 B：卡片"};
    for (int k = 0; k < 2; ++k) {
        float oy = float(k) * 590;
        drawLabel(c, dc.Get(), names[k], D2D1::RectF(20, oy + 8, 400, oy + 44), 26, 0x202020);
        // 大图：前 6 种 128px
        for (int i = 0; i < 6; ++i) fns[k](c, dc.Get(), kFmts[i], 20 + float(i) * 140, oy + 50, 128);
        // 其余 6 种 64px
        for (int i = 6; i < 12; ++i) fns[k](c, dc.Get(), kFmts[i], 20 + float(i - 6) * 80, oy + 196, 64);
        // 资源管理器常见尺寸：48 / 32 / 24 / 16，浅色与深色底
        for (int bg = 0; bg < 2; ++bg) {
            float bx = 870, by = oy + 50 + float(bg) * 260;
            dc->FillRectangle(D2D1::RectF(bx, by, bx + 810, by + 245), solid(dc.Get(), bg ? 0x202020 : 0xFFFFFF).Get());
            float yy = by + 12;
            for (int sz : {48, 32, 24, 16}) {
                for (int i = 0; i < 12; ++i) fns[k](c, dc.Get(), kFmts[i], bx + 12 + float(i) * (sz + 14), yy, float(sz));
                yy += float(sz) + 12;
            }
        }
        // 256 大图一张
        fns[k](c, dc.Get(), kFmts[0], 20, oy + 290, 256);
        fns[k](c, dc.Get(), kFmts[3], 300, oy + 290, 256);
        fns[k](c, dc.Get(), kFmts[2], 580, oy + 290, 256);
    }
    if (FAILED(dc->EndDraw())) return 2;
    dc.Reset();
    std::vector<BYTE> png;
    if (!encodePng(c, bmp.Get(), png)) return 3;
    std::ofstream(out, std::ios::binary).write(reinterpret_cast<const char*>(png.data()), std::streamsize(png.size()));
    return 0;
}

static int makeIcos(Ctx& c, DrawFn fn, const std::wstring& dir) {
    const int sizes[] = {16, 20, 24, 32, 40, 48, 64, 96, 128, 256};
    for (const Fmt& fm : kFmts) {
        std::vector<std::vector<BYTE>> pngs;
        for (int s : sizes) {
            ComPtr<IWICBitmap> bmp;
            ComPtr<ID2D1DeviceContext> dc;
            if (!makeTarget(c, UINT(s), UINT(s), bmp, dc)) return 1;
            dc->BeginDraw();
            dc->Clear(D2D1::ColorF(0, 0, 0, 0));
            fn(c, dc.Get(), fm, 0, 0, float(s));
            if (FAILED(dc->EndDraw())) return 1;
            dc.Reset();
            pngs.emplace_back();
            if (!encodePng(c, bmp.Get(), pngs.back())) return 1;
        }
        std::ofstream f((dir + L"\\ft_" + fm.file + L".ico").c_str(), std::ios::binary);
        auto u16 = [&](uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); };
        auto u32 = [&](uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); };
        size_t n = pngs.size();
        u16(0); u16(1); u16(uint16_t(n));
        uint32_t off = uint32_t(6 + 16 * n);
        for (size_t i = 0; i < n; ++i) {
            int s = sizes[i];
            f.put(char(s >= 256 ? 0 : s)); f.put(char(s >= 256 ? 0 : s)); f.put(0); f.put(0);
            u16(1); u16(32); u32(uint32_t(pngs[i].size())); u32(off);
            off += uint32_t(pngs[i].size());
        }
        for (auto& p : pngs) f.write(reinterpret_cast<const char*>(p.data()), std::streamsize(p.size()));
        if (!f) return 2;
    }
    return 0;
}

int wmain(int argc, wchar_t** argv) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    Ctx c;
    D2D1_FACTORY_OPTIONS fo = {};
    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &fo,
                      reinterpret_cast<void**>(c.f.GetAddressOf()));
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&c.wic));
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                        reinterpret_cast<IUnknown**>(c.dw.GetAddressOf()));
    std::wstring mode = argc > 1 ? argv[1] : L"";
    int rc = 9;
    if (mode == L"preview" && argc == 3) rc = preview(c, argv[2]);
    else if (mode == L"ico" && argc == 4) rc = makeIcos(c, std::wstring(argv[2]) == L"B" ? drawB : drawA, argv[3]);
    else fwprintf(stderr, L"usage: filetype_icons preview <out.png> | ico <A|B> <outdir>\n");
    if (rc) fwprintf(stderr, L"failed: %d\n", rc);
    return rc;
}
