// 开发工具（只在 Windows 上运行，不随产物分发）：
//   icon_tool ico     <icons目录> <out.ico>   生成多尺寸软件图标 src/res/app.ico
//   icon_tool preview <icons目录> <out.png>   出一张预览图（光标 / 工具条 / 软件图标）
// 编译：clang++ -std=c++20 -municode -DUNICODE -D_UNICODE -DNTDDI_VERSION=0x0A000006 -D_WIN32_WINNT=0x0A00 -Isrc tools/icon_tool.cpp src/svgicon.cpp -ld2d1 -lwindowscodecs -lshlwapi -lole32 -luuid
#include <shlwapi.h>
#include <wincodec.h>

#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "svgicon.h"

using namespace kt;

static std::string readFile(const std::wstring& p) {
    std::ifstream f(p.c_str(), std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

struct Ctx {
    ComPtr<ID2D1Factory1> f;
    ComPtr<IWICImagingFactory> wic;
    std::wstring dir;
    std::string svg(const wchar_t* name) { return readFile(dir + L"\\" + name); }
};

static bool makeTarget(Ctx& c, UINT w, UINT h, ComPtr<IWICBitmap>& bmp, ComPtr<ID2D1DeviceContext5>& dc) {
    if (FAILED(c.wic->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bmp))) return false;
    ComPtr<ID2D1RenderTarget> rt;
    auto rp = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                                           D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    return SUCCEEDED(c.f->CreateWicBitmapRenderTarget(bmp.Get(), &rp, &rt)) && SUCCEEDED(rt.As(&dc));
}

// 软件图标：横向圆角卡片（桃色→粉色渐变）+ 太阳 + 两座圆顶山。
// 按用户选定的 Flaticon 图标重新矢量绘制：去掉了右下角的上传角标，改成横向（5:4）。
static void drawAppIcon(Ctx&, ID2D1DeviceContext5* dc, float x, float y, float s) {
    ComPtr<ID2D1Factory> f;
    dc->GetFactory(&f);
    float m = s * 0.01f, w = s - 2 * m, h = std::round(w * 0.80f);  // 尽量撑满方形画布，任务栏里不显小
    float x0 = x + m, y0 = y + std::round((s - h) / 2);
    float rad = w * 0.14f;
    D2D1_ROUNDED_RECT card = D2D1::RoundedRect(D2D1::RectF(x0, y0, x0 + w, y0 + h), rad, rad);
    auto grad = [&](UINT32 top, UINT32 bottom, float ya, float yb) {
        D2D1_GRADIENT_STOP st[] = {{0.0f, D2D1::ColorF(top)}, {1.0f, D2D1::ColorF(bottom)}};
        ComPtr<ID2D1GradientStopCollection> sc;
        dc->CreateGradientStopCollection(st, 2, &sc);
        ComPtr<ID2D1LinearGradientBrush> g;
        dc->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties({x0, ya}, {x0, yb}), sc.Get(), &g);
        return g;
    };
    auto P = [&](float u, float v) { return D2D1::Point2F(x0 + u * w, y0 + v * h); };

    dc->FillRoundedRectangle(card, grad(0xFFA98B, 0xFF5590, y0, y0 + h).Get());

    ComPtr<ID2D1RoundedRectangleGeometry> clip;  // 太阳和山都剪在卡片里
    f->CreateRoundedRectangleGeometry(card, &clip);
    dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), clip.Get()), nullptr);

    ComPtr<ID2D1SolidColorBrush> sun;
    dc->CreateSolidColorBrush(D2D1::ColorF(0xFFEAF0), &sun);
    dc->FillEllipse(D2D1::Ellipse(P(0.36f, 0.29f), h * 0.125f, h * 0.125f), sun.Get());

    // 两座山：左边矮、右边高，中间一个山坳；峰顶用同色圆角描边磨圆
    ComPtr<ID2D1PathGeometry> mtn;
    ComPtr<ID2D1GeometrySink> sink;
    f->CreatePathGeometry(&mtn);
    mtn->Open(&sink);
    sink->BeginFigure(P(-0.06f, 1.10f), D2D1_FIGURE_BEGIN_FILLED);
    for (auto pt : {P(-0.06f, 1.02f), P(0.30f, 0.55f), P(0.47f, 0.71f), P(0.73f, 0.38f), P(1.06f, 0.80f),
                    P(1.06f, 1.10f)})
        sink->AddLine(pt);
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    sink->Close();
    auto pale = grad(0xFFE4EB, 0xFFC0D0, y0 + 0.38f * h, y0 + h);
    ComPtr<ID2D1StrokeStyle> round;
    f->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                                     D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND),
                         nullptr, 0, &round);
    dc->FillGeometry(mtn.Get(), pale.Get());
    dc->DrawGeometry(mtn.Get(), pale.Get(), w * 0.06f, round.Get());
    dc->PopLayer();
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

static int makeIco(Ctx& c, const wchar_t* outPath) {
    const int sizes[] = {16, 20, 24, 32, 40, 48, 64, 96, 128, 256};
    std::vector<std::vector<BYTE>> pngs;
    for (int s : sizes) {
        ComPtr<IWICBitmap> bmp;
        ComPtr<ID2D1DeviceContext5> dc;
        if (!makeTarget(c, UINT(s), UINT(s), bmp, dc)) return 1;
        dc->BeginDraw();
        dc->Clear(D2D1::ColorF(0, 0, 0, 0));
        drawAppIcon(c, dc.Get(), 0, 0, float(s));
        if (FAILED(dc->EndDraw())) return 1;
        dc.Reset();
        pngs.emplace_back();
        if (!encodePng(c, bmp.Get(), pngs.back())) return 1;
    }
    std::ofstream f(outPath, std::ios::binary);
    auto u16 = [&](uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); };
    auto u32 = [&](uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); };
    size_t n = pngs.size();
    u16(0); u16(1); u16(uint16_t(n));
    uint32_t offset = uint32_t(6 + 16 * n);
    for (size_t i = 0; i < n; ++i) {
        int s = sizes[i];
        f.put(char(s >= 256 ? 0 : s)); f.put(char(s >= 256 ? 0 : s)); f.put(0); f.put(0);
        u16(1); u16(32); u32(uint32_t(pngs[i].size())); u32(offset);
        offset += uint32_t(pngs[i].size());
    }
    for (auto& p : pngs) f.write(reinterpret_cast<const char*>(p.data()), std::streamsize(p.size()));
    return f ? 0 : 1;
}

static int makePreview(Ctx& c, const wchar_t* outPath) {
    const UINT W = 1040, H = 560;
    ComPtr<IWICBitmap> bmp;
    ComPtr<ID2D1DeviceContext5> dc;
    if (!makeTarget(c, W, H, bmp, dc)) return 1;
    dc->BeginDraw();
    dc->Clear(D2D1::ColorF(0xC8CDD2));
    ComPtr<ID2D1SolidColorBrush> b;
    dc->CreateSolidColorBrush(D2D1::ColorF(0x202020), &b);
    dc->FillRectangle(D2D1::RectF(520, 0, float(W), 300), b.Get());

    // 1) 光标：64px（200% 缩放实际尺寸）和 4 倍放大，亮/暗背景各一组
    struct Cur { const wchar_t *fill, *line; } curs[] = {
        {L"hand-palm-fill.svg", L"hand-palm.svg"},
        {L"hand-grabbing-fill.svg", L"hand-grabbing.svg"},
        {L"hand-pointing-fill.svg", L"hand-pointing.svg"}};
    for (int bg = 0; bg < 2; ++bg)
        for (int i = 0; i < 3; ++i) {
            std::vector<uint32_t> px;
            if (!renderCursorPixels(c.svg(curs[i].fill), c.svg(curs[i].line), 64, 0.80f, px)) return 2;
            ComPtr<ID2D1Bitmap> cb;
            dc->CreateBitmap(D2D1::SizeU(64, 64), px.data(), 256,
                             D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)),
                             &cb);
            float x0 = float(bg * 520 + 20 + i * 165);
            dc->DrawBitmap(cb.Get(), D2D1::RectF(x0, 20, x0 + 64, 84));
            dc->DrawBitmap(cb.Get(), D2D1::RectF(x0, 100, x0 + 160, 260), 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        }

    // 2) 工具条（200% 缩放：按钮 96×80，图标 40px）
    const wchar_t* tb[] = {L"caret-left.svg", L"arrow-counter-clockwise.svg", L"frame-corners.svg",
                           L"arrow-clockwise.svg", L"caret-right.svg"};
    dc->CreateSolidColorBrush(D2D1::ColorF(0x2B2B2B), &b);
    float bx = 40, by = 330;
    dc->FillRectangle(D2D1::RectF(bx, by, bx + 5 * 96, by + 80), b.Get());
    b->SetColor(D2D1::ColorF(1, 1, 1, 0.10f));
    dc->FillRectangle(D2D1::RectF(bx + 96, by, bx + 192, by + 80), b.Get());  // 悬停效果
    for (int i = 0; i < 5; ++i) {
        auto d = loadSvg(dc.Get(), c.svg(tb[i]), "#FFFFFF");
        float cx = bx + 96 * float(i) + 48, cy = by + 40;
        drawSvg(dc.Get(), d.Get(), D2D1::RectF(cx - 20, cy - 20, cx + 20, cy + 20));
    }

    // 3) 软件图标各尺寸
    float x = 580;
    for (int s : {256, 64, 48, 32, 24, 16}) {
        drawAppIcon(c, dc.Get(), x, 300, float(s));
        x += float(s) + 16;
    }
    if (FAILED(dc->EndDraw())) return 3;
    dc.Reset();
    std::vector<BYTE> png;
    if (!encodePng(c, bmp.Get(), png)) return 4;
    std::ofstream(outPath, std::ios::binary).write(reinterpret_cast<const char*>(png.data()), std::streamsize(png.size()));
    return 0;
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 4) {
        fwprintf(stderr, L"usage: icon_tool ico|preview <icons dir> <out>\n");
        return 2;
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    Ctx c;
    c.dir = argv[2];
    D2D1_FACTORY_OPTIONS fo = {};
    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &fo,
                      reinterpret_cast<void**>(c.f.GetAddressOf()));
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&c.wic));
    std::wstring mode = argv[1];
    int rc = mode == L"ico" ? makeIco(c, argv[3]) : makePreview(c, argv[3]);
    if (rc) fwprintf(stderr, L"failed: %d\n", rc);
    return rc;
}
