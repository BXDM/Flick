#include "svgicon.h"

#include <shlwapi.h>
#include <wincodec.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>
#include <string>

namespace kt {

std::string_view resourceText(int id) {
    HRSRC r = FindResourceW(selfModule(), MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10) /* RT_RCDATA */);
    if (!r) return {};
    HGLOBAL g = LoadResource(selfModule(), r);
    const void* p = g ? LockResource(g) : nullptr;
    return p ? std::string_view(static_cast<const char*>(p), SizeofResource(selfModule(), r)) : std::string_view();
}

ComPtr<ID2D1SvgDocument> loadSvg(ID2D1DeviceContext5* dc, std::string_view svg, const char* color) {
    if (!dc || svg.empty()) return nullptr;
    std::string s(svg);
    for (size_t p; (p = s.find("currentColor")) != std::string::npos;) s.replace(p, 12, color);
    ComPtr<IStream> st;
    st.Attach(SHCreateMemStream(reinterpret_cast<const BYTE*>(s.data()), UINT(s.size())));
    ComPtr<ID2D1SvgDocument> doc;
    if (!st || FAILED(dc->CreateSvgDocument(st.Get(), D2D1::SizeF(256, 256), &doc))) return nullptr;
    return doc;
}

HRESULT loadSvgImage(ID2D1DeviceContext5* dc, const void* data, size_t size, ComPtr<ID2D1SvgDocument>& doc,
                     D2D1_SIZE_F& intrinsic) {
    doc.Reset();
    if (!dc || !data || size == 0 || size > UINT_MAX) return E_INVALIDARG;
    ComPtr<IStream> st;
    st.Attach(SHCreateMemStream(static_cast<const BYTE*>(data), UINT(size)));
    if (!st) return E_OUTOFMEMORY;
    HRESULT hr = dc->CreateSvgDocument(st.Get(), D2D1::SizeF(1, 1), &doc);
    if (FAILED(hr)) return hr;
    ComPtr<ID2D1SvgElement> root;
    doc->GetRoot(&root);
    D2D1_SVG_VIEWBOX vb{};
    bool hasVb = root &&
                 SUCCEEDED(root->GetAttributeValue(L"viewBox", D2D1_SVG_ATTRIBUTE_POD_TYPE_VIEWBOX, &vb, sizeof(vb))) &&
                 vb.width > 0 && vb.height > 0;
    float iw = hasVb ? vb.width : 512, ih = hasVb ? vb.height : 512;
    D2D1_SVG_LENGTH lw{}, lh{};
    if (root && SUCCEEDED(root->GetAttributeValue(L"width", D2D1_SVG_ATTRIBUTE_POD_TYPE_LENGTH, &lw, sizeof(lw))) &&
        SUCCEEDED(root->GetAttributeValue(L"height", D2D1_SVG_ATTRIBUTE_POD_TYPE_LENGTH, &lh, sizeof(lh))) &&
        lw.units == D2D1_SVG_LENGTH_UNITS_NUMBER && lh.units == D2D1_SVG_LENGTH_UNITS_NUMBER && lw.value > 0 &&
        lh.value > 0) {
        iw = lw.value;
        ih = lh.value;
    }
    if (FAILED(hr = doc->SetViewportSize(D2D1::SizeF(iw, ih)))) return hr;
    if (root && !hasVb) {  // 没有 viewBox：补一个，保证内容按声明尺寸铺满
        D2D1_SVG_VIEWBOX v{0, 0, iw, ih};
        root->SetAttributeValue(L"viewBox", D2D1_SVG_ATTRIBUTE_POD_TYPE_VIEWBOX, &v, sizeof(v));
    }
    intrinsic = D2D1::SizeF(iw, ih);
    return S_OK;
}

void drawSvg(ID2D1DeviceContext5* dc, ID2D1SvgDocument* doc, D2D1_RECT_F r) {
    if (!doc) return;
    D2D1_MATRIX_3X2_F old;
    dc->GetTransform(&old);
    float sx = (r.right - r.left) / 256.0f, sy = (r.bottom - r.top) / 256.0f;
    dc->SetTransform(D2D1::Matrix3x2F::Scale(sx, sy) * D2D1::Matrix3x2F::Translation(r.left, r.top) * old);
    dc->DrawSvgDocument(doc);
    dc->SetTransform(old);
}

bool renderCursorPixels(std::string_view fill, std::string_view line, int size, float glyph,
                        std::vector<uint32_t>& out) {
    ComPtr<ID2D1Factory1> f;
    D2D1_FACTORY_OPTIONS fo = {};
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &fo,
                                 reinterpret_cast<void**>(f.GetAddressOf()))))
        return false;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmap> bmp;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) ||
        FAILED(wic->CreateBitmap(UINT(size), UINT(size), GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bmp)))
        return false;
    ComPtr<ID2D1RenderTarget> rt;
    D2D1_RENDER_TARGET_PROPERTIES rp = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f);
    ComPtr<ID2D1DeviceContext5> dc;
    if (FAILED(f->CreateWicBitmapRenderTarget(bmp.Get(), &rp, &rt)) || FAILED(rt.As(&dc))) return false;

    // Phosphor 的 fill 剪影外缘与 regular 线稿外缘重合：白色剪影 + 黑色线稿 = 单层干净描边
    auto white = loadSvg(dc.Get(), fill, "#FFFFFF");
    auto ink = loadSvg(dc.Get(), line, "#000000");
    if (!white || !ink) return false;

    float box = float(size) * glyph, o = (float(size) - box) / 2;
    D2D1_RECT_F r = D2D1::RectF(o, o, o + box, o + box);
    dc->BeginDraw();
    dc->Clear(D2D1::ColorF(0, 0, 0, 0));
    drawSvg(dc.Get(), white.Get(), r);
    drawSvg(dc.Get(), ink.Get(), r);
    if (FAILED(dc->EndDraw())) return false;

    out.assign(size_t(size) * size, 0);
    return SUCCEEDED(bmp->CopyPixels(nullptr, UINT(size) * 4, UINT(out.size() * 4), reinterpret_cast<BYTE*>(out.data())));
}

HCURSOR makeSvgCursor(std::string_view fill, std::string_view line, int size, float glyph, float hotX, float hotY) {
    std::vector<uint32_t> px;
    if (!renderCursorPixels(fill, line, size, glyph, px)) return nullptr;
    // 光标位图要直通 alpha：反预乘
    for (auto& p : px) {
        uint32_t a = p >> 24;
        if (a == 0 || a == 255) continue;
        auto un = [&](int sh) { return std::min<uint32_t>(255, (((p >> sh) & 0xFF) * 255 + a / 2) / a) << sh; };
        p = (a << 24) | un(16) | un(8) | un(0);
    }
    BITMAPV5HEADER bh{};
    bh.bV5Size = sizeof(bh);
    bh.bV5Width = size;
    bh.bV5Height = -size;
    bh.bV5Planes = 1;
    bh.bV5BitCount = 32;
    bh.bV5Compression = BI_BITFIELDS;
    bh.bV5RedMask = 0x00FF0000;
    bh.bV5GreenMask = 0x0000FF00;
    bh.bV5BlueMask = 0x000000FF;
    bh.bV5AlphaMask = 0xFF000000;
    void* bits = nullptr;
    HDC screen = GetDC(nullptr);
    HBITMAP color = CreateDIBSection(screen, reinterpret_cast<BITMAPINFO*>(&bh), DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, screen);
    if (!color) return nullptr;
    memcpy(bits, px.data(), px.size() * 4);
    HBITMAP mask = CreateBitmap(size, size, 1, 1, nullptr);
    float box = float(size) * glyph, o = (float(size) - box) / 2;
    ICONINFO ii{};
    ii.fIcon = FALSE;
    ii.xHotspot = DWORD(std::clamp(o + hotX / 256.0f * box, 0.0f, float(size - 1)));
    ii.yHotspot = DWORD(std::clamp(o + hotY / 256.0f * box, 0.0f, float(size - 1)));
    ii.hbmMask = mask;
    ii.hbmColor = color;
    HCURSOR cur = reinterpret_cast<HCURSOR>(CreateIconIndirect(&ii));
    DeleteObject(mask);
    DeleteObject(color);
    return cur;
}

}  // namespace kt
