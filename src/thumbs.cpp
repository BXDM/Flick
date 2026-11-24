#include "thumbs.h"

#include <shobjidl.h>
#include <wincodec.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwctype>
#include <vector>

#include "decoder.h"
#include "filecache.h"
#include "svgicon.h"

namespace kt {
namespace {

// HBITMAP -> 32bpp 预乘 BGRA。外壳给的 JPEG 缩略图 alpha 常常全是 0，这种情况当成不透明。
bool bitmapPixels(HBITMAP hb, ThumbResult& out) {
    BITMAP bm{};
    if (!GetObjectW(hb, sizeof(bm), &bm) || bm.bmWidth <= 0 || bm.bmHeight == 0) return false;
    UINT w = UINT(bm.bmWidth), h = UINT(bm.bmHeight < 0 ? -bm.bmHeight : bm.bmHeight);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = LONG(w);
    bi.bmiHeader.biHeight = -LONG(h);  // 自上而下
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    out.pixels.reset(new (std::nothrow) uint8_t[size_t(w) * h * 4]);
    if (!out.pixels) return false;
    HDC dc = GetDC(nullptr);
    int lines = GetDIBits(dc, hb, 0, h, out.pixels.get(), &bi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, dc);
    if (lines != int(h)) return false;
    bool anyAlpha = false;
    size_t n = size_t(w) * h;
    for (size_t i = 0; i < n && !anyAlpha; ++i) anyAlpha = out.pixels[i * 4 + 3] != 0;
    if (!anyAlpha)
        for (size_t i = 0; i < n; ++i) out.pixels[i * 4 + 3] = 255;
    out.w = w;
    out.h = h;
    return true;
}

bool shellThumb(const std::wstring& path, UINT size, ThumbResult& out) {
    ComPtr<IShellItemImageFactory> f;
    if (FAILED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&f)))) return false;
    HBITMAP hb = nullptr;
    SIZE sz{LONG(size), LONG(size)};
    // 先只要缓存/内嵌的缩略图（快）；没有再让外壳现做一张（慢一些，但只做一次，之后进系统缓存）
    if (FAILED(f->GetImage(sz, SIIGBF_BIGGERSIZEOK | SIIGBF_THUMBNAILONLY, &hb)) &&
        FAILED(f->GetImage(sz, SIIGBF_BIGGERSIZEOK | SIIGBF_THUMBNAILONLY | SIIGBF_RESIZETOFIT, &hb)))
        return false;
    bool ok = bitmapPixels(hb, out);
    DeleteObject(hb);
    return ok;
}

// SVG：Windows 默认没有 SVG 缩略图提供程序，外壳给不出图。自己用 Direct2D 栅格化（同 decodeSvg，按长边 size 缩放）。
bool svgThumb(const std::wstring& path, UINT size, ThumbResult& out) {
    HANDLE fh = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                            OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (fh == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER fs{};
    std::vector<char> data;
    DWORD got = 0;
    bool read = GetFileSizeEx(fh, &fs) && fs.QuadPart > 0 && fs.QuadPart < (64ll << 20);
    if (read) {
        data.resize(size_t(fs.QuadPart));
        read = ReadFile(fh, data.data(), DWORD(data.size()), &got, nullptr) && got == data.size();
    }
    CloseHandle(fh);
    if (!read) return false;

    ComPtr<IWICImagingFactory> wic;
    ComPtr<ID2D1Factory1> d2d;
    D2D1_FACTORY_OPTIONS fo = {};
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) ||
        FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &fo,
                                 reinterpret_cast<void**>(d2d.GetAddressOf()))))
        return false;
    auto makeTarget = [&](UINT w, UINT h, ComPtr<IWICBitmap>& bmp, ComPtr<ID2D1DeviceContext5>& dc) {
        if (FAILED(wic->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bmp))) return false;
        ComPtr<ID2D1RenderTarget> rt;
        auto rp = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                                               D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        return SUCCEEDED(d2d->CreateWicBitmapRenderTarget(bmp.Get(), &rp, &rt)) && SUCCEEDED(rt.As(&dc));
    };
    ComPtr<IWICBitmap> probeBmp, bmp;
    ComPtr<ID2D1DeviceContext5> probe, dc;
    ComPtr<ID2D1SvgDocument> doc;
    D2D1_SIZE_F isz{};
    if (!makeTarget(1, 1, probeBmp, probe) || FAILED(loadSvgImage(probe.Get(), data.data(), data.size(), doc, isz)) ||
        isz.width <= 0 || isz.height <= 0)
        return false;
    float sc = float(std::max(1u, size)) / std::max(isz.width, isz.height);
    UINT w = std::max(1u, UINT(std::lround(isz.width * sc))), h = std::max(1u, UINT(std::lround(isz.height * sc)));
    doc.Reset();
    if (!makeTarget(w, h, bmp, dc) || FAILED(loadSvgImage(dc.Get(), data.data(), data.size(), doc, isz))) return false;
    dc->BeginDraw();
    dc->Clear(D2D1::ColorF(0, 0, 0, 0));
    dc->SetTransform(D2D1::Matrix3x2F::Scale(float(w) / isz.width, float(h) / isz.height));
    dc->DrawSvgDocument(doc.Get());
    if (FAILED(dc->EndDraw())) return false;
    dc.Reset();
    size_t bytes = size_t(w) * h * 4;
    out.pixels.reset(new (std::nothrow) uint8_t[bytes]);
    if (!out.pixels || FAILED(bmp->CopyPixels(nullptr, w * 4, UINT(bytes), out.pixels.get()))) return false;
    out.w = w;
    out.h = h;
    return true;
}

// ---------------------------------------------------------------------------
// JPEG 内嵌预览：相机原片在文件开头（EXIF / 厂商 APP 段）里自带小图，例如富士在前 120 KB 里放了
// 160×120 和 640×480 两张。胶片条只要两百来像素，读这一小段就够；外壳要的尺寸比 EXIF 缩略图大时会把
// 整张原片（十几 MB）读下来再缩，网络盘上一屏二三十张缩略图能把带宽占满，当前大图迟迟读不完、主画面就一直停在上一张。
// 内嵌图按传感器方向存、且常带黑边（4:3 的预览里放 3:2 的画面），所以要按主图比例裁掉黑边，再按 EXIF 方向转正。

constexpr size_t kHeadBytes = size_t(256) << 10;

bool isJpegPath(const std::wstring& p) {
    size_t dot = p.find_last_of(L'.');
    if (dot == std::wstring::npos) return false;
    std::wstring e = p.substr(dot + 1);
    for (auto& c : e) c = wchar_t(towlower(c));
    return e == L"jpg" || e == L"jpeg" || e == L"jpe" || e == L"jfif";
}

bool readHead(const std::wstring& path, size_t max, std::vector<uint8_t>& out) {
    HANDLE fh = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                            OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (fh == INVALID_HANDLE_VALUE) return false;
    out.resize(max);
    DWORD got = 0;
    bool ok = ReadFile(fh, out.data(), DWORD(max), &got, nullptr) != 0;
    CloseHandle(fh);
    out.resize(ok ? got : 0);
    return ok && got > 16;
}

// TIFF 头（EXIF 的 "Exif\0\0" 之后）里 IFD0 的 Orientation（tag 274）。读不到就当 1。
int exifOrientation(const uint8_t* t, size_t n) {
    if (n < 8) return 1;
    bool le = t[0] == 'I' && t[1] == 'I';
    if (!le && !(t[0] == 'M' && t[1] == 'M')) return 1;
    auto u16 = [&](size_t o) -> UINT { return o + 2 > n ? 0 : le ? t[o] | (t[o + 1] << 8) : (t[o] << 8) | t[o + 1]; };
    auto u32 = [&](size_t o) -> size_t {
        return o + 4 > n ? 0 : le ? t[o] | (t[o + 1] << 8) | (t[o + 2] << 16) | (size_t(t[o + 3]) << 24)
                                  : (size_t(t[o]) << 24) | (t[o + 1] << 16) | (t[o + 2] << 8) | t[o + 3];
    };
    size_t ifd = u32(4);
    UINT count = u16(ifd);
    for (UINT k = 0; k < count; ++k) {
        size_t e = ifd + 2 + size_t(k) * 12;
        if (e + 12 > n) break;
        if (u16(e) == 0x0112) {
            UINT v = u16(e + 8);
            return v >= 1 && v <= 8 ? int(v) : 1;
        }
    }
    return 1;
}

// 顺着主图的段链走到 SOF：拿主图尺寸（传感器方向）和 EXIF 方向。段链会跳过 APP 段，不会误读内嵌小图。
bool jpegHead(const uint8_t* p, size_t n, UINT& w, UINT& h, int& orient) {
    if (n < 4 || p[0] != 0xFF || p[1] != 0xD8) return false;
    orient = 1;
    for (size_t i = 2; i + 4 <= n;) {
        if (p[i] != 0xFF) return false;
        uint8_t m = p[i + 1];
        if (m == 0xFF) {
            ++i;
            continue;
        }
        size_t len = (size_t(p[i + 2]) << 8) | p[i + 3];
        if (len < 2 || m == 0xDA) return false;  // 还没见到 SOF 就开始扫描数据了：不正常
        const uint8_t* seg = p + i + 4;
        size_t avail = std::min(len - 2, n - (i + 4));
        if (m == 0xE1 && avail > 14 && memcmp(seg, "Exif\0\0", 6) == 0) orient = exifOrientation(seg + 6, avail - 6);
        if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {
            if (avail < 5) return false;
            h = (UINT(seg[1]) << 8) | seg[2];
            w = (UINT(seg[3]) << 8) | seg[4];
            return w > 0 && h > 0;
        }
        i += 2 + len;
    }
    return false;
}

WICBitmapTransformOptions thumbTransform(int o) {
    switch (o) {
        case 2: return WICBitmapTransformFlipHorizontal;
        case 3: return WICBitmapTransformRotate180;
        case 4: return WICBitmapTransformFlipVertical;
        case 5: return WICBitmapTransformOptions(WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal);
        case 6: return WICBitmapTransformRotate90;
        case 7: return WICBitmapTransformOptions(WICBitmapTransformRotate270 | WICBitmapTransformFlipHorizontal);
        case 8: return WICBitmapTransformRotate270;
        default: return WICBitmapTransformRotate0;
    }
}

bool embeddedThumb(const std::wstring& path, UINT size, ThumbResult& out) {
    if (!isJpegPath(path)) return false;
    std::vector<uint8_t> head;
    UINT mw = 0, mh = 0;
    int orient = 1;
    if (!readHead(path, kHeadBytes, head) || !jpegHead(head.data(), head.size(), mw, mh, orient)) return false;

    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return false;

    // 文件头里所有能解出来的内嵌 JPEG（主图自己的 SOI 在 0，不算）
    struct Cand {
        ComPtr<IWICBitmapFrameDecode> frame;
        UINT w, h;
    };
    std::vector<Cand> cands;
    for (size_t i = 2; i + 3 < head.size(); ++i) {
        if (head[i] != 0xFF || head[i + 1] != 0xD8 || head[i + 2] != 0xFF) continue;
        ComPtr<IWICStream> s;
        ComPtr<IWICBitmapDecoder> d;
        ComPtr<IWICBitmapFrameDecode> f;
        UINT w = 0, h = 0;
        if (SUCCEEDED(wic->CreateStream(&s)) && SUCCEEDED(s->InitializeFromMemory(head.data() + i, DWORD(head.size() - i))) &&
            SUCCEEDED(wic->CreateDecoderFromStream(s.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &d)) &&
            SUCCEEDED(d->GetFrame(0, &f)) && SUCCEEDED(f->GetSize(&w, &h)) && w >= 32 && h >= 32 && w < mw)
            cands.push_back({f, w, h});
    }
    if (cands.empty()) return false;
    std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return std::max(a.w, a.h) < std::max(b.w, b.h); });
    // 够大的里面挑最小的；都不够大时：网络盘上宁可略糊也别去读整张原片，本地盘差得不多才用
    const Cand* pick = nullptr;
    for (const auto& c : cands)
        if (std::max(c.w, c.h) >= size) {
            pick = &c;
            break;
        }
    if (!pick) {
        UINT big = std::max(cands.back().w, cands.back().h);
        if (big >= (isNetworkPath(path) ? std::min(size, 96u) : size * 3 / 4)) pick = &cands.back();
    }
    if (!pick) return false;

    // 裁掉黑边：把内嵌图裁成主图的宽高比（两者都是传感器方向）
    double A = double(mw) / mh, a = double(pick->w) / pick->h;
    WICRect crop{0, 0, INT(pick->w), INT(pick->h)};
    if (a < A * 0.98) {
        crop.Height = std::max(1, INT(std::lround(pick->w / A)));
        crop.Y = (INT(pick->h) - crop.Height) / 2;
    } else if (a > A * 1.02) {
        crop.Width = std::max(1, INT(std::lround(pick->h * A)));
        crop.X = (INT(pick->w) - crop.Width) / 2;
    }
    ComPtr<IWICBitmapClipper> clip;
    if (FAILED(wic->CreateBitmapClipper(&clip)) || FAILED(clip->Initialize(pick->frame.Get(), &crop))) return false;
    ComPtr<IWICBitmapSource> src = clip;
    UINT cw = UINT(crop.Width), ch = UINT(crop.Height), longSide = std::max(cw, ch);
    if (longSide > size) {
        ComPtr<IWICBitmapScaler> sc;
        UINT sw = std::max(1u, UINT(std::lround(double(cw) * size / longSide)));
        UINT sh = std::max(1u, UINT(std::lround(double(ch) * size / longSide)));
        if (FAILED(wic->CreateBitmapScaler(&sc)) || FAILED(sc->Initialize(src.Get(), sw, sh, WICBitmapInterpolationModeFant)))
            return false;
        src = sc;
    }
    ComPtr<IWICFormatConverter> conv;
    ComPtr<IWICBitmapFlipRotator> rot;
    if (FAILED(wic->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(src.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                                WICBitmapPaletteTypeCustom)) ||
        FAILED(wic->CreateBitmapFlipRotator(&rot)) || FAILED(rot->Initialize(conv.Get(), thumbTransform(orient))))
        return false;
    UINT w = 0, h = 0;
    if (FAILED(rot->GetSize(&w, &h)) || !w || !h) return false;
    size_t bytes = size_t(w) * h * 4;
    out.pixels.reset(new (std::nothrow) uint8_t[bytes]);
    if (!out.pixels || FAILED(rot->CopyPixels(nullptr, w * 4, UINT(bytes), out.pixels.get()))) return false;
    out.w = w;
    out.h = h;
    return true;
}

// ---------------------------------------------------------------------------
// 网络盘缩略图的本地缓存：%LOCALAPPDATA%\Flick\thumbs\<哈希>.png。
// 键 = 路径（不分大小写）+ 文件大小 + 修改时间 + 缩略图尺寸：原图被改过，键就变了，旧缓存自然作废。
// 查缓存只取一次文件属性（SMB 客户端会缓存属性，几乎不走网络）。总量超过上限时按最久没用的删。

constexpr uint64_t kThumbCacheMax = uint64_t(256) << 20, kThumbCacheTrimTo = uint64_t(192) << 20;

const std::wstring& thumbCacheDir() {
    static const std::wstring dir = [] {
        wchar_t b[MAX_PATH];
        DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", b, MAX_PATH);
        if (n == 0 || n >= MAX_PATH) return std::wstring();
        std::wstring d = std::wstring(b) + L"\\Flick";
        CreateDirectoryW(d.c_str(), nullptr);
        d += L"\\thumbs";
        CreateDirectoryW(d.c_str(), nullptr);
        return d;
    }();
    return dir;
}

bool thumbCacheFile(const std::wstring& path, UINT size, std::wstring& file) {
    const std::wstring& dir = thumbCacheDir();
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (dir.empty() || !GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa)) return false;
    uint64_t h = 1469598103934665603ull;  // FNV-1a 64
    auto mix = [&](const void* p, size_t n) {
        for (size_t i = 0; i < n; ++i) {
            h ^= static_cast<const uint8_t*>(p)[i];
            h *= 1099511628211ull;
        }
    };
    std::wstring lp = path;
    for (auto& c : lp) c = wchar_t(towlower(c));
    mix(lp.data(), lp.size() * sizeof(wchar_t));
    mix(&fa.nFileSizeHigh, sizeof(fa.nFileSizeHigh));
    mix(&fa.nFileSizeLow, sizeof(fa.nFileSizeLow));
    mix(&fa.ftLastWriteTime, sizeof(fa.ftLastWriteTime));
    mix(&size, sizeof(size));
    wchar_t name[32];
    swprintf(name, 32, L"\\%016llx.png", static_cast<unsigned long long>(h));
    file = dir + name;
    return true;
}

bool loadCachedThumb(IWICImagingFactory* wic, const std::wstring& file, ThumbResult& out) {
    ComPtr<IWICBitmapDecoder> d;
    ComPtr<IWICBitmapFrameDecode> f;
    ComPtr<IWICFormatConverter> conv;
    UINT w = 0, h = 0;
    if (FAILED(wic->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &d)) ||
        FAILED(d->GetFrame(0, &f)) || FAILED(f->GetSize(&w, &h)) || !w || !h || FAILED(wic->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(f.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                                WICBitmapPaletteTypeCustom)))
        return false;
    size_t bytes = size_t(w) * h * 4;
    out.pixels.reset(new (std::nothrow) uint8_t[bytes]);
    if (!out.pixels || FAILED(conv->CopyPixels(nullptr, w * 4, UINT(bytes), out.pixels.get()))) return false;
    out.w = w;
    out.h = h;
    // 摸一下修改时间，清理时按"最久没用"淘汰
    HANDLE fh = CreateFileW(file.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, 0, nullptr);
    if (fh != INVALID_HANDLE_VALUE) {
        FILETIME now;
        GetSystemTimeAsFileTime(&now);
        SetFileTime(fh, nullptr, nullptr, &now);
        CloseHandle(fh);
    }
    return true;
}

void saveCachedThumb(IWICImagingFactory* wic, const std::wstring& file, const ThumbResult& r) {
    std::wstring tmp = file + L".tmp";
    ComPtr<IWICBitmap> bmp;
    ComPtr<IWICStream> s;
    ComPtr<IWICBitmapEncoder> enc;
    ComPtr<IWICBitmapFrameEncode> fr;
    bool ok = SUCCEEDED(wic->CreateBitmapFromMemory(r.w, r.h, GUID_WICPixelFormat32bppPBGRA, r.w * 4, r.w * r.h * 4,
                                                    r.pixels.get(), &bmp)) &&
              SUCCEEDED(wic->CreateStream(&s)) && SUCCEEDED(s->InitializeFromFilename(tmp.c_str(), GENERIC_WRITE)) &&
              SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
              SUCCEEDED(enc->Initialize(s.Get(), WICBitmapEncoderNoCache)) && SUCCEEDED(enc->CreateNewFrame(&fr, nullptr)) &&
              SUCCEEDED(fr->Initialize(nullptr)) && SUCCEEDED(fr->WriteSource(bmp.Get(), nullptr)) &&
              SUCCEEDED(fr->Commit()) && SUCCEEDED(enc->Commit());
    fr.Reset();  // 编码器和帧都还拿着流的引用：全部放掉文件才真正关闭，之后才能改名
    enc.Reset();
    s.Reset();
    if (!ok || !MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING)) DeleteFileW(tmp.c_str());
}

// 超过上限就按修改时间（= 最近一次用到）从旧到新删，删到 kThumbCacheTrimTo
void trimThumbCache() {
    const std::wstring& dir = thumbCacheDir();
    if (dir.empty()) return;
    struct Item {
        std::wstring name;
        uint64_t size, time;
    };
    std::vector<Item> items;
    uint64_t total = 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*.png").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        uint64_t sz = (uint64_t(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
        uint64_t t = (uint64_t(fd.ftLastWriteTime.dwHighDateTime) << 32) | fd.ftLastWriteTime.dwLowDateTime;
        items.push_back({fd.cFileName, sz, t});
        total += sz;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    if (total <= kThumbCacheMax) return;
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.time < b.time; });
    for (const auto& it : items) {
        if (total <= kThumbCacheTrimTo) break;
        if (DeleteFileW((dir + L"\\" + it.name).c_str())) total -= it.size;
    }
}

// 暂停期间能不能做：本地盘的、或网络盘但本地已有缓存的，不占网络带宽，可以做
bool freeOfNetwork(const std::wstring& path, UINT size) {
    if (!isNetworkPath(path)) return true;
    std::wstring f;
    return thumbCacheFile(path, size, f) && GetFileAttributesW(f.c_str()) != INVALID_FILE_ATTRIBUTES;
}

// 网络盘：先查本地缓存，没有再现做（内嵌预览 / 外壳），做好写回缓存。本地盘不缓存（外壳自己有缓存，内嵌预览也够快）。
bool makeThumb(const std::wstring& path, UINT size, ThumbResult& out) {
    std::wstring cacheFile;
    ComPtr<IWICImagingFactory> wic;
    bool cacheable = isNetworkPath(path) && thumbCacheFile(path, size, cacheFile) &&
                     SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)));
    if (cacheable && loadCachedThumb(wic.Get(), cacheFile, out)) return true;
    // 顺序：SVG 自己画 → JPEG 读文件头里的内嵌预览（几十 KB）→ 都不行再找外壳（可能读整个文件）
    bool ok = (isSvgPath(path) && svgThumb(path, size, out)) || embeddedThumb(path, size, out) ||
              shellThumb(path, size, out);
    if (ok && cacheable) saveCachedThumb(wic.Get(), cacheFile, out);
    return ok;
}

}  // namespace

void ThumbLoader::start(HWND notify, UINT msg, int threads) {
    hwnd_ = notify;
    msg_ = msg;
    quit_ = false;
    for (int i = 0; i < threads; ++i) threads_.emplace_back([this] { worker(); });
    std::thread(trimThumbCache).detach();  // 启动时顺手清一下本地缩略图缓存，不挡界面
}

void ThumbLoader::stop() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        quit_ = true;
        queue_.clear();
    }
    cv_.notify_all();
    for (auto& t : threads_) t.join();
    threads_.clear();
}

void ThumbLoader::setQueue(std::vector<std::wstring> paths, UINT size) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        size_ = size;
        queue_.clear();
        held_.clear();  // 整张待办换新：还要的都在新表里
        for (auto& p : paths)
            if (std::find(inflight_.begin(), inflight_.end(), p) == inflight_.end()) queue_.push_back(std::move(p));
    }
    cv_.notify_all();
}

void ThumbLoader::setPaused(bool paused) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (paused_ == paused) return;
        paused_ = paused;
        if (!paused) {  // 扣下的放回队首（它们本来就排在前面）
            queue_.insert(queue_.begin(), held_.begin(), held_.end());
            held_.clear();
        }
    }
    cv_.notify_all();
}

void ThumbLoader::worker() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    for (;;) {
        std::wstring path;
        UINT size;
        bool paused;
        {
            std::unique_lock<std::mutex> lk(mu_);
            cv_.wait(lk, [&] { return quit_ || !queue_.empty(); });
            if (quit_) break;
            path = std::move(queue_.front());
            queue_.pop_front();
            inflight_.push_back(path);
            size = size_;
            paused = paused_;
        }
        // 主图优先期间：要走网络现做的先扣下，接着看下一张（缓存命中的、本地盘的照常做）
        if (paused && !freeOfNetwork(path, size)) {
            std::lock_guard<std::mutex> lk(mu_);
            inflight_.erase(std::find(inflight_.begin(), inflight_.end(), path));
            if (paused_) held_.push_back(std::move(path));
            else queue_.push_front(std::move(path));  // 检查的这一下已经恢复了
            continue;
        }
        auto r = std::make_unique<ThumbResult>();
        r->path = path;
        r->ok = makeThumb(path, size, *r);
        bool quit;
        {
            std::lock_guard<std::mutex> lk(mu_);
            inflight_.erase(std::find(inflight_.begin(), inflight_.end(), path));
            quit = quit_;
        }
        if (quit) break;
        if (PostMessageW(hwnd_, msg_, 0, reinterpret_cast<LPARAM>(r.get()))) r.release();
    }
    CoUninitialize();
}

}  // namespace kt
