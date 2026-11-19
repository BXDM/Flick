#include "clipboard.h"

#include <shlobj.h>
#include <wincodec.h>

#include <algorithm>
#include <cstring>
#include <vector>

namespace kt {

namespace {

// 剪贴板偶尔被别的程序占着：稍等重试几次
bool openClipboard(HWND hwnd) {
    for (int i = 0; i < 10; ++i) {
        if (OpenClipboard(hwnd)) return true;
        Sleep(20);
    }
    return false;
}

HGLOBAL globalFrom(const void* data, size_t size) {
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, size);
    if (!g) return nullptr;
    void* p = GlobalLock(g);
    std::memcpy(p, data, size);
    GlobalUnlock(g);
    return g;
}

// 读回位图像素（BGRA，直通 alpha，非预乘），并转正
HRESULT readPixels(ID2D1DeviceContext* dc, ID2D1Bitmap1* bmp, int turns, std::vector<uint32_t>& out, UINT& w,
                   UINT& h, bool& hasAlpha) {
    D2D1_SIZE_U sz = bmp->GetPixelSize();
    D2D1_PIXEL_FORMAT pf = bmp->GetPixelFormat();
    hasAlpha = pf.alphaMode != D2D1_ALPHA_MODE_IGNORE;
    ComPtr<ID2D1Bitmap1> cpu;
    D2D1_BITMAP_PROPERTIES1 bp =
        D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW, pf);
    HRESULT hr = dc->CreateBitmap(sz, nullptr, 0, &bp, &cpu);
    if (FAILED(hr)) return hr;
    if (FAILED(hr = cpu->CopyFromBitmap(nullptr, bmp, nullptr))) return hr;
    D2D1_MAPPED_RECT m;
    if (FAILED(hr = cpu->Map(D2D1_MAP_OPTIONS_READ, &m))) return hr;

    UINT sw = sz.width, sh = sz.height;
    turns &= 3;
    w = (turns & 1) ? sh : sw;
    h = (turns & 1) ? sw : sh;
    out.resize(size_t(w) * h);
    bool anyTransparent = false;
    for (UINT y = 0; y < sh; ++y) {
        const uint32_t* row = reinterpret_cast<const uint32_t*>(m.bits + size_t(y) * m.pitch);
        for (UINT x = 0; x < sw; ++x) {
            uint32_t px = row[x];
            if (!hasAlpha) {
                px |= 0xFF000000u;
            } else {
                uint32_t a = px >> 24;
                if (a != 255) {
                    anyTransparent = true;
                    if (a == 0) {
                        px = 0;
                    } else {  // 预乘 → 直通
                        auto un = [a](uint32_t c) { return std::min<uint32_t>(255, (c * 255 + a / 2) / a); };
                        px = (a << 24) | (un((px >> 16) & 255) << 16) | (un((px >> 8) & 255) << 8) | un(px & 255);
                    }
                }
            }
            UINT dx, dy;  // 顺时针转 turns 次后的位置
            switch (turns) {
                case 1: dx = sh - 1 - y; dy = x; break;
                case 2: dx = sw - 1 - x; dy = sh - 1 - y; break;
                case 3: dx = y; dy = sw - 1 - x; break;
                default: dx = x; dy = y; break;
            }
            out[size_t(dy) * w + dx] = px;
        }
    }
    cpu->Unmap();
    hasAlpha = hasAlpha && anyTransparent;  // 像素全不透明就当普通图，不必多放 PNG
    return S_OK;
}

HGLOBAL makeDibV5(const std::vector<uint32_t>& px, UINT w, UINT h) {
    size_t bytes = size_t(w) * h * 4;
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPV5HEADER) + bytes);
    if (!g) return nullptr;
    auto* p = static_cast<uint8_t*>(GlobalLock(g));
    BITMAPV5HEADER bh{};
    bh.bV5Size = sizeof(bh);
    bh.bV5Width = LONG(w);
    bh.bV5Height = LONG(h);  // 自下而上：兼容性最好
    bh.bV5Planes = 1;
    bh.bV5BitCount = 32;
    bh.bV5Compression = BI_BITFIELDS;
    bh.bV5SizeImage = DWORD(bytes);
    bh.bV5RedMask = 0x00FF0000;
    bh.bV5GreenMask = 0x0000FF00;
    bh.bV5BlueMask = 0x000000FF;
    bh.bV5AlphaMask = 0xFF000000;
    bh.bV5CSType = LCS_sRGB;
    bh.bV5Intent = LCS_GM_IMAGES;
    std::memcpy(p, &bh, sizeof(bh));
    uint8_t* dst = p + sizeof(bh);
    for (UINT y = 0; y < h; ++y) std::memcpy(dst + size_t(h - 1 - y) * w * 4, &px[size_t(y) * w], size_t(w) * 4);
    GlobalUnlock(g);
    return g;
}

HGLOBAL makePng(const std::vector<uint32_t>& px, UINT w, UINT h) {
    ComPtr<IWICImagingFactory> f;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f))))
        return nullptr;
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, 0);
    if (!g) return nullptr;
    ComPtr<IStream> st;
    ComPtr<IWICBitmapEncoder> enc;
    ComPtr<IWICBitmapFrameEncode> fr;
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    bool ok = SUCCEEDED(CreateStreamOnHGlobal(g, FALSE, &st)) &&
              SUCCEEDED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
              SUCCEEDED(enc->Initialize(st.Get(), WICBitmapEncoderNoCache)) &&
              SUCCEEDED(enc->CreateNewFrame(&fr, nullptr)) && SUCCEEDED(fr->Initialize(nullptr)) &&
              SUCCEEDED(fr->SetSize(w, h)) && SUCCEEDED(fr->SetPixelFormat(&fmt)) &&
              IsEqualGUID(fmt, GUID_WICPixelFormat32bppBGRA) &&
              SUCCEEDED(fr->WritePixels(h, w * 4, UINT(px.size() * 4),
                                        reinterpret_cast<BYTE*>(const_cast<uint32_t*>(px.data())))) &&
              SUCCEEDED(fr->Commit()) && SUCCEEDED(enc->Commit());
    if (!ok) {
        GlobalFree(g);
        return nullptr;
    }
    // HGLOBAL 可能比实际内容大一点：PNG 解码器会忽略尾部，不必截断
    return g;
}

}  // namespace

HRESULT copyImageToClipboard(HWND hwnd, ID2D1DeviceContext* dc, ID2D1Bitmap1* bmp, int turns) {
    if (!dc || !bmp) return E_POINTER;
    std::vector<uint32_t> px;
    UINT w = 0, h = 0;
    bool alpha = false;
    HRESULT hr = readPixels(dc, bmp, turns, px, w, h, alpha);
    if (FAILED(hr)) return hr;
    HGLOBAL dib = makeDibV5(px, w, h);
    if (!dib) return E_OUTOFMEMORY;
    HGLOBAL png = alpha ? makePng(px, w, h) : nullptr;
    if (!openClipboard(hwnd)) {
        GlobalFree(dib);
        if (png) GlobalFree(png);
        return HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED);
    }
    EmptyClipboard();
    // 顺序即偏好：带透明时 PNG 在前
    if (png && !SetClipboardData(RegisterClipboardFormatW(L"PNG"), png)) GlobalFree(png);
    if (!SetClipboardData(CF_DIBV5, dib)) {
        GlobalFree(dib);
        hr = E_FAIL;
    }
    CloseClipboard();
    return hr;
}

bool copyFileToClipboard(HWND hwnd, const std::wstring& path) {
    size_t bytes = sizeof(DROPFILES) + (path.size() + 2) * sizeof(wchar_t);  // 路径 + 两个 0 结尾
    std::vector<uint8_t> buf(bytes, 0);
    auto* df = reinterpret_cast<DROPFILES*>(buf.data());
    df->pFiles = sizeof(DROPFILES);
    df->fWide = TRUE;
    std::memcpy(buf.data() + sizeof(DROPFILES), path.c_str(), path.size() * sizeof(wchar_t));
    HGLOBAL drop = globalFrom(buf.data(), bytes);
    DWORD effect = DROPEFFECT_COPY;
    HGLOBAL eff = globalFrom(&effect, sizeof(effect));
    if (!drop || !eff || !openClipboard(hwnd)) {
        if (drop) GlobalFree(drop);
        if (eff) GlobalFree(eff);
        return false;
    }
    EmptyClipboard();
    bool ok = SetClipboardData(CF_HDROP, drop) != nullptr;
    if (!ok) GlobalFree(drop);
    if (!SetClipboardData(RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT), eff)) GlobalFree(eff);
    CloseClipboard();
    return ok;
}

bool copyTextToClipboard(HWND hwnd, const std::wstring& text) {
    HGLOBAL g = globalFrom(text.c_str(), (text.size() + 1) * sizeof(wchar_t));
    if (!g || !openClipboard(hwnd)) {
        if (g) GlobalFree(g);
        return false;
    }
    EmptyClipboard();
    bool ok = SetClipboardData(CF_UNICODETEXT, g) != nullptr;
    if (!ok) GlobalFree(g);
    CloseClipboard();
    return ok;
}

void showInExplorer(const std::wstring& path) {
    PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(path.c_str());
    if (!pidl) return;
    SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
    ILFree(pidl);
}

}  // namespace kt
