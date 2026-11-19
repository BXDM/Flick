#include "decoder.h"

#include <d2d1_3.h>
#include <shlwapi.h>
#include <wincodec.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>

#include "trace.h"

// mingw-w64 的 wincodec.h 没有声明 IWICBitmapSourceTransform，这里按 Windows SDK 公开的 ABI 补上。
// 若 IID 不匹配，QueryInterface 只会失败并回退到普通缩放路径。
struct kt_IWICBitmapSourceTransform : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE CopyPixels(const WICRect* prc, UINT width, UINT height,
                                                 WICPixelFormatGUID* dstFormat, WICBitmapTransformOptions transform,
                                                 UINT stride, UINT bufferSize, BYTE* buffer) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetClosestSize(UINT* width, UINT* height) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetClosestPixelFormat(WICPixelFormatGUID* dstFormat) = 0;
    virtual HRESULT STDMETHODCALLTYPE DoesSupportTransform(WICBitmapTransformOptions transform, BOOL* supported) = 0;
};
__CRT_UUID_DECL(kt_IWICBitmapSourceTransform, 0x3b16811b, 0x6a43, 0x4ec9, 0xb7, 0x13, 0x3d, 0x5a, 0x0c, 0x13, 0xb9,
                0x40)

namespace kt {
namespace {

// EXIF Orientation (tag 274)。读不到就当 1（正常）。
int readOrientation(IWICBitmapFrameDecode* frame) {
    ComPtr<IWICMetadataQueryReader> qr;
    if (FAILED(frame->GetMetadataQueryReader(&qr))) return 1;
    for (const wchar_t* q : {L"/app1/ifd/{ushort=274}", L"/ifd/{ushort=274}"}) {
        PROPVARIANT v;
        PropVariantInit(&v);
        int o = 0;
        if (SUCCEEDED(qr->GetMetadataByName(q, &v)) && v.vt == VT_UI2) o = v.uiVal;
        PropVariantClear(&v);
        if (o >= 1 && o <= 8) return o;
    }
    return 1;
}

// WIC 的旋转是顺时针、先转后翻。
WICBitmapTransformOptions orientationTransform(int o) {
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

UINT bitsPerPixel(IWICImagingFactory* f, REFWICPixelFormatGUID fmt) {
    ComPtr<IWICComponentInfo> ci;
    ComPtr<IWICPixelFormatInfo> pfi;
    UINT bpp = 0;
    if (SUCCEEDED(f->CreateComponentInfo(fmt, &ci)) && SUCCEEDED(ci.As(&pfi))) pfi->GetBitsPerPixel(&bpp);
    return bpp;
}

// 支持 IWICBitmapSourceTransform 的解码器（JPEG）可以在 DCT 域按 1/2、1/4、1/8 缩小：
// 跳过大部分反 DCT 和色彩转换，比全尺寸解码快得多。取满足 >= (minW, minH) 的最大缩小倍数；
// 缩不了（倍数为 1）或解码器不支持时返回 nullptr。
ComPtr<IWICBitmapSource> fastReduce(IWICImagingFactory* f, IWICBitmapFrameDecode* frame, UINT w, UINT h, UINT minW,
                                    UINT minH) {
    UINT d = 1;
    while (d < 8 && w / (d * 2) >= minW && h / (d * 2) >= minH) d *= 2;
    if (d == 1) return nullptr;
    ComPtr<kt_IWICBitmapSourceTransform> xf;
    if (FAILED(frame->QueryInterface(IID_PPV_ARGS(&xf)))) return nullptr;
    UINT rw = (w + d - 1) / d, rh = (h + d - 1) / d;
    if (FAILED(xf->GetClosestSize(&rw, &rh)) || rw >= w || rh >= h) return nullptr;

    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGR;
    if (FAILED(xf->GetClosestPixelFormat(&fmt))) return nullptr;
    UINT bpp = bitsPerPixel(f, fmt);
    if (!bpp) return nullptr;
    UINT stride = (rw * bpp + 31) / 32 * 4;
    size_t bytes = size_t(stride) * rh;
    if (bytes > UINT_MAX) return nullptr;
    std::unique_ptr<BYTE[]> buf(new (std::nothrow) BYTE[bytes]);
    if (!buf) return nullptr;
    if (FAILED(xf->CopyPixels(nullptr, rw, rh, &fmt, WICBitmapTransformRotate0, stride, UINT(bytes), buf.get())))
        return nullptr;
    ComPtr<IWICBitmap> bmp;  // CreateBitmapFromMemory 会复制一份
    if (FAILED(f->CreateBitmapFromMemory(rw, rh, fmt, stride, UINT(bytes), buf.get(), &bmp))) return nullptr;
    ComPtr<IWICBitmapSource> src;
    bmp.As(&src);
    return src;
}

bool isOpaqueFormat(IWICImagingFactory* f, IWICBitmapFrameDecode* frame) {
    WICPixelFormatGUID fmt;
    ComPtr<IWICComponentInfo> ci;
    ComPtr<IWICPixelFormatInfo2> pfi;
    BOOL transparent = TRUE;
    if (SUCCEEDED(frame->GetPixelFormat(&fmt)) && SUCCEEDED(f->CreateComponentInfo(fmt, &ci)) &&
        SUCCEEDED(ci.As(&pfi)))
        pfi->SupportsTransparency(&transparent);
    return !transparent;
}

std::wstring containerName(IWICBitmapDecoder* dec) {
    GUID g;
    if (SUCCEEDED(dec->GetContainerFormat(&g))) {
        struct {
            const GUID* g;
            const wchar_t* n;
        } known[] = {{&GUID_ContainerFormatJpeg, L"JPEG"}, {&GUID_ContainerFormatPng, L"PNG"},
                     {&GUID_ContainerFormatGif, L"GIF"},   {&GUID_ContainerFormatBmp, L"BMP"},
                     {&GUID_ContainerFormatTiff, L"TIFF"}, {&GUID_ContainerFormatIco, L"ICO"},
                     {&GUID_ContainerFormatWmp, L"JPEG XR"}};
        for (auto& k : known)
            if (IsEqualGUID(g, *k.g)) return k.n;
    }
    ComPtr<IWICBitmapDecoderInfo> di;  // 其它格式（HEIF/WebP 等扩展解码器）用解码器的友好名
    UINT n = 0;
    if (FAILED(dec->GetDecoderInfo(&di)) || FAILED(di->GetFriendlyName(0, nullptr, &n)) || !n) return {};
    std::wstring s(n, L'\0');
    di->GetFriendlyName(n, s.data(), &n);
    s.resize(wcslen(s.c_str()));
    for (const wchar_t* tail : {L" Decoder", L" decoder"})
        if (s.size() > wcslen(tail) && s.compare(s.size() - wcslen(tail), wcslen(tail), tail) == 0)
            s.resize(s.size() - wcslen(tail));
    return s;
}

// EXIF 拍摄参数。JPEG 在 /app1/ifd 下，TIFF 类直接在 /ifd 下。
void readExif(IWICBitmapFrameDecode* frame, ImageInfo& info) {
    ComPtr<IWICMetadataQueryReader> qr;
    if (FAILED(frame->GetMetadataQueryReader(&qr))) return;
    auto get = [&](const wchar_t* tag, bool exifSub, PROPVARIANT& v) {
        for (const wchar_t* root : {L"/app1/ifd", L"/ifd"}) {
            std::wstring q = std::wstring(root) + (exifSub ? L"/exif" : L"") + tag;
            PropVariantInit(&v);
            if (SUCCEEDED(qr->GetMetadataByName(q.c_str(), &v))) return true;
            PropVariantClear(&v);
        }
        return false;
    };
    auto str = [&](const wchar_t* tag, bool exifSub) {
        PROPVARIANT v;
        std::wstring s;
        if (get(tag, exifSub, v)) {
            if (v.vt == VT_LPWSTR && v.pwszVal) {
                s = v.pwszVal;
            } else if (v.vt == VT_LPSTR && v.pszVal) {
                UINT cp = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, v.pszVal, -1, nullptr, 0) ? CP_UTF8 : CP_ACP;
                int n = MultiByteToWideChar(cp, 0, v.pszVal, -1, nullptr, 0);
                if (n > 1) {
                    s.resize(size_t(n));
                    MultiByteToWideChar(cp, 0, v.pszVal, -1, s.data(), n);
                    s.resize(wcslen(s.c_str()));
                }
            }
            PropVariantClear(&v);
        }
        while (!s.empty() && (s.back() == L' ' || s.back() == L'\0')) s.pop_back();
        return s;
    };
    // WIC 把 RATIONAL 存成 VT_UI8（低 32 位分子、高 32 位分母），SRATIONAL 存成 VT_I8。
    auto rational = [&](const wchar_t* tag, double& out) {
        PROPVARIANT v;
        if (!get(tag, true, v)) return false;
        bool ok = false;
        if (v.vt == VT_UI8 && v.uhVal.HighPart) {
            out = double(v.uhVal.LowPart) / double(v.uhVal.HighPart);
            ok = true;
        } else if (v.vt == VT_I8 && v.hVal.HighPart) {
            out = double(int32_t(v.hVal.LowPart)) / double(int32_t(v.hVal.HighPart));
            ok = true;
        }
        PropVariantClear(&v);
        return ok;
    };
    std::wstring make = str(L"/{ushort=271}", false), model = str(L"/{ushort=272}", false);
    info.camera = model.empty() ? make : (make.empty() || model.rfind(make, 0) == 0) ? model : make + L" " + model;
    info.lens = str(L"/{ushort=42036}", true);
    info.dateTaken = str(L"/{ushort=36867}", true);  // "2026:06:07 14:22:10"
    if (info.dateTaken.size() >= 10 && info.dateTaken[4] == L':' && info.dateTaken[7] == L':')
        info.dateTaken[4] = info.dateTaken[7] = L'-';
    rational(L"/{ushort=33437}", info.fnumber);
    rational(L"/{ushort=33434}", info.exposure);
    rational(L"/{ushort=37386}", info.focal);
    info.hasBias = rational(L"/{ushort=37380}", info.bias);
    PROPVARIANT v;
    if (get(L"/{ushort=34855}", true, v)) {
        if (v.vt == VT_UI2) info.iso = v.uiVal;
        else if (v.vt == VT_UI4) info.iso = v.ulVal;
        else if (v.vt == (VT_VECTOR | VT_UI2) && v.caui.cElems) info.iso = v.caui.pElems[0];
        PropVariantClear(&v);
    }
}

// RGB + 亮度直方图。像素多时均匀抽样到约 200 万个，结果形状不变。
void computeHistogram(const uint8_t* px, UINT w, UINT h, UINT stride, bool opaque, ImageInfo& info) {
    size_t n = size_t(w) * h;
    UINT step = std::max(1u, UINT(std::ceil(std::sqrt(double(n) / 2.0e6))));
    for (UINT y = 0; y < h; y += step) {
        const uint8_t* row = px + size_t(y) * stride;
        for (UINT x = 0; x < w; x += step) {
            const uint8_t* p = row + size_t(x) * 4;
            uint32_t b = p[0], g = p[1], r = p[2];
            if (!opaque) {
                uint32_t a = p[3];
                if (a == 0) continue;  // 全透明像素不计
                if (a < 255) {         // 反预乘
                    r = std::min(255u, r * 255 / a);
                    g = std::min(255u, g * 255 / a);
                    b = std::min(255u, b * 255 / a);
                }
            }
            info.hist[0][r]++;
            info.hist[1][g]++;
            info.hist[2][b]++;
            info.hist[3][(r * 54 + g * 183 + b * 19) >> 8]++;  // Rec.709 亮度
        }
    }
    info.hasHist = true;
}

UINT metaUInt(IWICMetadataQueryReader* qr, const wchar_t* name, UINT def) {
    if (!qr) return def;
    PROPVARIANT v;
    PropVariantInit(&v);
    UINT r = def;
    if (SUCCEEDED(qr->GetMetadataByName(name, &v))) {
        if (v.vt == VT_UI1) r = v.bVal;
        else if (v.vt == VT_UI2) r = v.uiVal;
        else if (v.vt == VT_UI4) r = v.ulVal;
    }
    PropVariantClear(&v);
    return r;
}

// GIF 动画：按 GIF89a 规范把每帧合成到整张画布上。
//   每帧只存变化的矩形（/imgdesc/Left/Top + 帧尺寸），透明是二值的（alpha 非 0 才覆盖）；
//   画下一帧前先按上一帧的处置方式处理画布：2 = 那块清成透明，3 = 恢复成画上一帧之前的样子。
//   帧时长 /grctlext/Delay 单位 1/100 秒；0 或 1（=10ms）按浏览器惯例当 100ms，否则会快得离谱。
HRESULT decodeGif(IWICImagingFactory* f, IWICBitmapDecoder* dec, UINT count, DecodeResult& out, UINT maxCount) {
    ComPtr<IWICMetadataQueryReader> gq;
    dec->GetMetadataQueryReader(&gq);
    UINT cw = metaUInt(gq.Get(), L"/logscrdesc/Width", 0), ch = metaUInt(gq.Get(), L"/logscrdesc/Height", 0);
    if (!cw || !ch) {
        ComPtr<IWICBitmapFrameDecode> f0;
        if (SUCCEEDED(dec->GetFrame(0, &f0))) f0->GetSize(&cw, &ch);
    }
    if (!cw || !ch) return WINCODEC_ERR_BADIMAGE;
    size_t frameBytes = size_t(cw) * ch * 4;
    size_t maxFrames = std::max<size_t>(1, (size_t(512) << 20) / frameBytes);  // 一张动图最多 512 MB
    std::vector<uint8_t> canvas(frameBytes, 0), saved;
    UINT prevDisp = 0, pl = 0, pt = 0, pr = 0, pb = 0;
    for (UINT i = 0; i < count && i < maxFrames && i < maxCount; ++i) {
        ComPtr<IWICBitmapFrameDecode> fr;
        if (FAILED(dec->GetFrame(i, &fr))) break;
        ComPtr<IWICMetadataQueryReader> q;
        fr->GetMetadataQueryReader(&q);
        UINT fw = 0, fh = 0;
        fr->GetSize(&fw, &fh);
        UINT left = metaUInt(q.Get(), L"/imgdesc/Left", 0), top = metaUInt(q.Get(), L"/imgdesc/Top", 0);
        UINT delay = metaUInt(q.Get(), L"/grctlext/Delay", 10) * 10;
        if (delay < 20) delay = 100;
        UINT disp = metaUInt(q.Get(), L"/grctlext/Disposal", 0);

        if (prevDisp == 2) {
            for (UINT y = pt; y < pb; ++y) memset(&canvas[(size_t(y) * cw + pl) * 4], 0, size_t(pr - pl) * 4);
        } else if (prevDisp == 3 && !saved.empty()) {
            canvas = saved;
        }
        if (disp == 3) saved = canvas;

        ComPtr<IWICFormatConverter> conv;
        if (FAILED(f->CreateFormatConverter(&conv)) ||
            FAILED(conv->Initialize(fr.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                    WICBitmapPaletteTypeCustom)))
            break;
        std::vector<uint8_t> px(size_t(fw) * fh * 4);
        if (FAILED(conv->CopyPixels(nullptr, fw * 4, UINT(px.size()), px.data()))) break;
        for (UINT y = 0; y < fh && top + y < ch; ++y)
            for (UINT x = 0; x < fw && left + x < cw; ++x) {
                const uint8_t* src = &px[(size_t(y) * fw + x) * 4];
                if (src[3]) memcpy(&canvas[(size_t(top + y) * cw + left + x) * 4], src, 4);
            }
        // 和上一帧合成结果完全一样（GIF 常用重复帧来"多停一会儿"）：并进上一帧，只加时长
        if (!out.animPixels.empty() && memcmp(out.animPixels.back().get(), canvas.data(), frameBytes) == 0) {
            out.animDelays.back() += delay;
        } else {
            std::unique_ptr<uint8_t[]> frame(new (std::nothrow) uint8_t[frameBytes]);
            if (!frame) break;
            memcpy(frame.get(), canvas.data(), frameBytes);
            out.animPixels.push_back(std::move(frame));
            out.animDelays.push_back(delay);
        }
        prevDisp = disp;
        pl = std::min(left, cw);
        pt = std::min(top, ch);
        pr = std::min(left + fw, cw);
        pb = std::min(top + fh, ch);
    }
    if (out.animPixels.empty()) return WINCODEC_ERR_BADIMAGE;
    if (maxCount >= count && out.animPixels.size() < count) trace(L"gif: %zu of %u frames kept (memory cap)", out.animPixels.size(), count);
    out.w = out.imageW = cw;
    out.h = out.imageH = ch;
    out.stride = cw * 4;
    out.opaque = false;
    out.level = Level::Full;  // 动图不做缩小，第 0 帧就是原图
    out.pixels.reset(new (std::nothrow) uint8_t[frameBytes]);
    if (!out.pixels) return E_OUTOFMEMORY;
    memcpy(out.pixels.get(), out.animPixels[0].get(), frameBytes);
    if (out.info) {
        out.info->frames = UINT(out.animPixels.size());
        out.info->fileFrames = count;
        computeHistogram(out.pixels.get(), cw, ch, out.stride, false, *out.info);
    }
    if (out.animPixels.size() == 1) {  // 实际只有一帧：当普通图
        out.animPixels.clear();
        out.animDelays.clear();
    }
    return S_OK;
}

bool isSvgPath(const std::wstring& p) {
    return p.size() > 4 && CompareStringOrdinal(p.c_str() + p.size() - 4, 4, L".svg", 4, TRUE) == CSTR_EQUAL;
}

// SVG：用 Direct2D 的 SVG 渲染器（Win10 1703+）在解码线程上栅格化成位图，之后和普通图片一样显示。
// 尺寸取 SVG 自身的 width/height（没有就用 viewBox），按比例放大到长边约 1.5 倍屏幕（1024..4096）。
// 只支持 Direct2D 支持的 SVG 子集（滤镜等高级特性可能画不全）。
HRESULT decodeSvg(IWICImagingFactory* f, const FileBytes* file, const DecodeRequest& req, DecodeResult& out) {
    if (!file) return E_OUTOFMEMORY;
    ComPtr<ID2D1Factory1> d2d;
    D2D1_FACTORY_OPTIONS fo = {};
    HRESULT hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &fo,
                                   reinterpret_cast<void**>(d2d.GetAddressOf()));
    if (FAILED(hr)) return hr;
    auto makeTarget = [&](UINT w, UINT h, ComPtr<IWICBitmap>& bmp, ComPtr<ID2D1DeviceContext5>& dc) {
        HRESULT r = f->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bmp);
        if (FAILED(r)) return r;
        ComPtr<ID2D1RenderTarget> rt;
        auto rp = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                                               D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (FAILED(r = d2d->CreateWicBitmapRenderTarget(bmp.Get(), &rp, &rt))) return r;
        return rt.As(&dc);
    };
    auto loadDoc = [&](ID2D1DeviceContext5* dc, D2D1_SIZE_F vp, ComPtr<ID2D1SvgDocument>& doc) {
        ComPtr<IStream> st;
        st.Attach(SHCreateMemStream(file->data.get(), UINT(file->size)));
        return st ? dc->CreateSvgDocument(st.Get(), vp, &doc) : E_OUTOFMEMORY;
    };

    // 先读出 SVG 自己声明的尺寸
    ComPtr<IWICBitmap> probeBmp;
    ComPtr<ID2D1DeviceContext5> probe;
    ComPtr<ID2D1SvgDocument> doc;
    if (FAILED(hr = makeTarget(1, 1, probeBmp, probe)) || FAILED(hr = loadDoc(probe.Get(), {1, 1}, doc))) return hr;
    ComPtr<ID2D1SvgElement> root;
    doc->GetRoot(&root);
    D2D1_SVG_VIEWBOX vb{};
    bool hasVb = root && SUCCEEDED(root->GetAttributeValue(L"viewBox", D2D1_SVG_ATTRIBUTE_POD_TYPE_VIEWBOX, &vb,
                                                           sizeof(vb))) &&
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
    float target = std::clamp(float(std::max(req.fitW, req.fitH)) * 1.5f, 1024.0f, 4096.0f);
    target = std::min(target, float(std::max(1u, req.maxDim)));
    float sc = target / std::max(iw, ih);
    UINT ow = std::max(1u, UINT(std::lround(iw * sc))), oh = std::max(1u, UINT(std::lround(ih * sc)));

    ComPtr<IWICBitmap> bmp;
    ComPtr<ID2D1DeviceContext5> dc;
    doc.Reset();
    // 按 SVG 自己的尺寸建文档，再用变换整体放大到目标尺寸（改根元素宽高的办法 D2D 不认）
    if (FAILED(hr = makeTarget(ow, oh, bmp, dc)) || FAILED(hr = loadDoc(dc.Get(), {iw, ih}, doc))) return hr;
    doc->GetRoot(&root);
    if (root && !hasVb) {  // 没有 viewBox：补一个，保证内容按声明尺寸铺满
        D2D1_SVG_VIEWBOX v{0, 0, iw, ih};
        root->SetAttributeValue(L"viewBox", D2D1_SVG_ATTRIBUTE_POD_TYPE_VIEWBOX, &v, sizeof(v));
    }
    dc->BeginDraw();
    dc->Clear(D2D1::ColorF(0, 0, 0, 0));
    dc->SetTransform(D2D1::Matrix3x2F::Scale(float(ow) / iw, float(oh) / ih));
    dc->DrawSvgDocument(doc.Get());
    if (FAILED(hr = dc->EndDraw())) return hr;
    dc.Reset();

    size_t bytes = size_t(ow) * oh * 4;
    out.pixels.reset(new (std::nothrow) uint8_t[bytes]);
    if (!out.pixels) return E_OUTOFMEMORY;
    if (FAILED(hr = bmp->CopyPixels(nullptr, ow * 4, UINT(bytes), out.pixels.get()))) return hr;
    out.w = out.imageW = ow;
    out.h = out.imageH = oh;
    out.stride = ow * 4;
    out.opaque = false;
    out.level = Level::Full;
    if (req.level == Level::Preview) {
        out.info = std::make_shared<ImageInfo>();
        out.info->format = L"SVG";
        computeHistogram(out.pixels.get(), ow, oh, out.stride, false, *out.info);
    }
    return S_OK;
}

HRESULT decode(IWICImagingFactory* f, FileCache& files, const DecodeRequest& req, DecodeResult& out,
               const std::atomic<bool>* cancel) {
    // 先把整个文件读进内存（或从缓存拿），再让 WIC 在内存里解码。file 要活过 dec/stream，所以先声明。
    FileCache::Stats st;
    HRESULT hr;
    std::shared_ptr<const FileBytes> file = files.load(req.path, &hr, &st, cancel);
    out.readMs = st.ms;
    out.readHow = file ? (st.hit ? L"cache" : st.waited ? L"wait" : L"read") : L"stream";
    if (FAILED(hr)) return hr;
    if (isSvgPath(req.path)) return decodeSvg(f, file.get(), req, out);
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> dec;
    if (file) {
        if (FAILED(hr = f->CreateStream(&stream))) return hr;
        if (FAILED(hr = stream->InitializeFromMemory(const_cast<BYTE*>(file->data.get()), DWORD(file->size))))
            return hr;
        hr = f->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &dec);
    } else {  // 超大文件：交给 WIC 按文件流式读
        hr = f->CreateDecoderFromFilename(req.path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand,
                                          &dec);
    }
    if (FAILED(hr)) return hr;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(hr = dec->GetFrame(0, &frame))) return hr;
    UINT w = 0, h = 0;
    if (FAILED(hr = frame->GetSize(&w, &h))) return hr;
    if (!w || !h) return WINCODEC_ERR_BADIMAGE;

    int orient = readOrientation(frame.Get());
    bool swap = orient >= 5;
    out.imageW = swap ? h : w;
    out.imageH = swap ? w : h;
    out.opaque = isOpaqueFormat(f, frame.Get());
    if (req.level == Level::Preview) {
        UINT fc = 0;
        GUID cf{};
        if (SUCCEEDED(dec->GetFrameCount(&fc)) && fc > 1 && SUCCEEDED(dec->GetContainerFormat(&cf)) &&
            IsEqualGUID(cf, GUID_ContainerFormatGif)) {
            if (!req.gifAll) {  // 第一遍：只合成第 0 帧，马上显示；全部帧由第二遍补上
                out.moreFrames = true;
                return decodeGif(f, dec.Get(), fc, out, 1);
            }
            out.info = std::make_shared<ImageInfo>();
            out.info->format = containerName(dec.Get());
            readExif(frame.Get(), *out.info);
            return decodeGif(f, dec.Get(), fc, out, UINT_MAX);
        }
        out.needInfo = true;  // 直方图/EXIF 不挡首图：显示之后再算
    }

    // 尺寸都在"原始方向"下计算，旋转放到缩小之后做（处理的像素更少）。
    UINT fitW = std::max(1u, req.fitW), fitH = std::max(1u, req.fitH), maxDim = std::max(1u, req.maxDim);
    if (swap) std::swap(fitW, fitH);

    ComPtr<IWICBitmapSource> src;
    frame.As(&src);
    UINT sw = w, sh = h;
    bool reduced = false;

    // 预览只用 DCT 域缩小（几乎免费），不做 CPU 重采样：允许比"适应窗口"尺寸小 15%，
    // 差的部分由 GPU 高质量插值补上，原图随后会替换它。缩不了就直接出原图，不再解两遍。
    if (req.level == Level::Preview) {
        double s = std::min({1.0, double(fitW) / w, double(fitH) / h});
        UINT minW = std::max(1u, UINT(w * s * 0.85)), minH = std::max(1u, UINT(h * s * 0.85));
        if (auto r = fastReduce(f, frame.Get(), w, h, minW, minH)) {
            src = r;
            src->GetSize(&sw, &sh);
            reduced = true;
        }
    }
    // 超过 GPU 纹理上限（罕见的超大图）才在 CPU 上缩放。
    if (sw > maxDim || sh > maxDim) {
        double s = std::min(double(maxDim) / sw, double(maxDim) / sh);
        UINT tw = std::clamp(UINT(sw * s), 1u, maxDim), th = std::clamp(UINT(sh * s), 1u, maxDim);
        if (!reduced) {
            if (auto r = fastReduce(f, frame.Get(), w, h, tw, th)) {
                src = r;
                src->GetSize(&sw, &sh);
            }
        }
        if (sw != tw || sh != th) {
            ComPtr<IWICBitmapScaler> scaler;
            if (FAILED(hr = f->CreateBitmapScaler(&scaler))) return hr;
            if (FAILED(hr = scaler->Initialize(src.Get(), tw, th, WICBitmapInterpolationModeFant))) return hr;
            scaler.As(&src);
        }
    }
    out.level = (req.level == Level::Full || !reduced) ? Level::Full : Level::Preview;

    if (orient > 1) {
        ComPtr<IWICBitmapFlipRotator> rot;
        if (FAILED(hr = f->CreateBitmapFlipRotator(&rot))) return hr;
        if (FAILED(hr = rot->Initialize(src.Get(), orientationTransform(orient)))) return hr;
        rot.As(&src);
    }
    // 不透明图（JPEG 等）转 32bppBGR，省掉逐像素预乘；D2D 端按"忽略 alpha"使用。
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(hr = f->CreateFormatConverter(&conv))) return hr;
    hr = conv->Initialize(src.Get(), out.opaque ? GUID_WICPixelFormat32bppBGR : GUID_WICPixelFormat32bppPBGRA,
                          WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeMedianCut);
    if (FAILED(hr)) return hr;

    UINT ow = 0, oh = 0;
    conv->GetSize(&ow, &oh);
    size_t bytes = size_t(ow) * 4 * oh;
    if (bytes > UINT_MAX) return E_OUTOFMEMORY;
    out.pixels.reset(new (std::nothrow) uint8_t[bytes]);  // 不清零，省掉几十毫秒
    if (!out.pixels) return E_OUTOFMEMORY;
    out.w = ow;
    out.h = oh;
    out.stride = ow * 4;
    hr = conv->CopyPixels(nullptr, out.stride, UINT(bytes), out.pixels.get());
    if (SUCCEEDED(hr) && out.info) computeHistogram(out.pixels.get(), ow, oh, out.stride, out.opaque, *out.info);
    return hr;
}

// 首图显示之后补算：格式名、EXIF（重新从缓存的文件字节打开，不走网络）、直方图（用刚解出的像素）。
void buildInfo(IWICImagingFactory* f, FileCache& files, const std::wstring& path, const uint8_t* px, UINT w, UINT h,
               UINT stride, bool opaque, ImageInfo& info) {
    HRESULT hr;
    auto file = files.load(path, &hr);
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> dec;
    if (file && SUCCEEDED(f->CreateStream(&stream)) &&
        SUCCEEDED(stream->InitializeFromMemory(const_cast<BYTE*>(file->data.get()), DWORD(file->size))))
        f->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &dec);
    else if (!file)
        f->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec);
    ComPtr<IWICBitmapFrameDecode> frame;
    if (dec && SUCCEEDED(dec->GetFrame(0, &frame))) {
        info.format = containerName(dec.Get());
        readExif(frame.Get(), info);
    }
    if (px) computeHistogram(px, w, h, stride, opaque, info);
}

// 在解码线程上直接建 GPU 纹理，UI 线程只做零拷贝包装。
void uploadOnWorker(ID3D11Device* dev, uint64_t gen, DecodeResult& r) {
    D3D11_TEXTURE2D_DESC d = {};
    d.Width = r.w;
    d.Height = r.h;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init = {r.pixels.get(), r.stride, 0};
    double t0 = nowMs();
    if (SUCCEEDED(dev->CreateTexture2D(&d, &init, &r.texture))) {
        if (!r.keepPixels) r.pixels.reset();  // 失败时保留像素，由 UI 线程走 CPU 上传
        r.deviceGen = gen;
        r.uploadMs = nowMs() - t0;
    }
    // 动图每帧也在这里建好纹理；全部成功才释放 CPU 像素，否则 UI 线程照旧从像素建位图
    if (!r.animPixels.empty() && r.texture) {
        std::vector<ComPtr<ID3D11Texture2D>> tex;
        for (auto& p : r.animPixels) {
            D3D11_SUBRESOURCE_DATA fi = {p.get(), r.stride, 0};
            ComPtr<ID3D11Texture2D> t;
            if (FAILED(dev->CreateTexture2D(&d, &fi, &t))) break;
            tex.push_back(t);
        }
        if (tex.size() == r.animPixels.size()) {
            r.animTex = std::move(tex);
            r.animPixels.clear();
        }
    }
}

}  // namespace

void Decoder::start(HWND notify, UINT msg, int threads) {
    hwnd_ = notify;
    msg_ = msg;
    quit_ = false;
    for (int i = 0; i < threads; ++i) threads_.emplace_back([this] { worker(); });
    reader_ = std::thread([this] { reader(); });
}

void Decoder::setPrefetch(std::vector<std::wstring> paths) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        prefetch_.assign(paths.begin(), paths.end());
        cancelStaleLocked();
    }
    cv_.notify_all();
}

// 解码线程或预读线程正在读的文件，如果新的待办（解码队列、预读列表）里已经没有它了，就让它中途放弃，
// 把网络带宽让给用户现在要看的那张。
void Decoder::cancelStaleLocked() {
    auto wanted = [&](const std::wstring& p) {
        for (const auto& q : wanted_)  // 注意：已在解码中的请求不会再进 queue_，所以按完整的新待办判断
            if (q == p) return true;
        for (const auto& q : queue_)
            if (q.path == p) return true;
        for (const auto& q : prefetch_)
            if (q == p) return true;
        return false;
    };
    for (auto& i : inflight_)
        if (i.cancel && !i.cancel->load() && !wanted(i.path)) {
            i.cancel->store(true);
            trace(L"cancel stale read %ls", i.path.c_str());
        }
    if (prefetchCancel_ && !prefetchCancel_->load() && !wanted(prefetchNow_)) {
        bool decoding = std::any_of(inflight_.begin(), inflight_.end(),
                                    [&](const Inflight& i) { return i.path == prefetchNow_ && !i.cancel->load(); });
        if (!decoding) {
            prefetchCancel_->store(true);
            trace(L"cancel prefetch %ls", prefetchNow_.c_str());
        }
    }
}

void Decoder::reader() {
    for (;;) {
        std::wstring path;
        {
            std::unique_lock<std::mutex> lk(mu_);
            // 解码优先：还有待解码或正在解码的就先不读，让当前图独占带宽
            cv_.wait(lk, [&] { return quit_ || (!prefetch_.empty() && queue_.empty() && inflight_.empty()); });
            if (quit_) break;
            path = std::move(prefetch_.front());
            prefetch_.pop_front();
            prefetchNow_ = path;
            prefetchCancel_ = std::make_shared<std::atomic<bool>>(false);
        }
        if (!files_.contains(path)) {
            HRESULT hr;
            FileCache::Stats st;
            auto b = files_.load(path, &hr, &st, prefetchCancel_.get());
            if (b) trace(L"prefetch %.1f MB in %.0f ms  %ls", double(b->size) / 1048576.0, st.ms, path.c_str());
        }
        std::lock_guard<std::mutex> lk(mu_);
        prefetchNow_.clear();
        prefetchCancel_.reset();
    }
}

void Decoder::setDevice(ID3D11Device* device, uint64_t gen) {
    std::lock_guard<std::mutex> lk(mu_);
    device_ = device;
    deviceGen_ = gen;
}

void Decoder::stop() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        quit_ = true;
        queue_.clear();
    }
    cv_.notify_all();
    for (auto& t : threads_) t.join();
    threads_.clear();
    if (reader_.joinable()) reader_.join();
}

bool Decoder::isInflightLocked(const DecodeRequest& r) const {
    return std::any_of(inflight_.begin(), inflight_.end(), [&](const Inflight& i) {
        return i.level == r.level && i.path == r.path && !i.cancel->load();
    });
}

void Decoder::setQueue(std::vector<DecodeRequest> reqs) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        queue_.clear();
        wanted_.clear();
        for (auto& r : reqs) {
            wanted_.push_back(r.path);
            if (!isInflightLocked(r)) queue_.push_back(std::move(r));
        }
        cancelStaleLocked();
    }
    cv_.notify_all();
}

void Decoder::worker() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ComPtr<IWICImagingFactory> factory;
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));

    for (;;) {
        DecodeRequest req;
        std::shared_ptr<std::atomic<bool>> cancel;
        {
            std::unique_lock<std::mutex> lk(mu_);
            cv_.wait(lk, [&] { return quit_ || !queue_.empty(); });
            if (quit_) break;
            req = std::move(queue_.front());
            queue_.pop_front();
            cancel = std::make_shared<std::atomic<bool>>(false);
            inflight_.push_back({req.path, req.level, cancel});
        }

        auto res = std::make_unique<DecodeResult>();
        res->path = req.path;
        res->requested = req.level;
        double t0 = nowMs();
        res->hr = factory ? decode(factory.Get(), files_, req, *res, cancel.get()) : E_FAIL;
        res->ms = nowMs() - t0;
        ComPtr<ID3D11Device> dev;
        uint64_t gen = 0;
        {
            std::lock_guard<std::mutex> lk(mu_);
            dev = device_;
            gen = deviceGen_;
        }
        if (SUCCEEDED(res->hr)) {
            res->keepPixels = res->needInfo;
            if (dev) uploadOnWorker(dev.Get(), gen, *res);
        }
        // 直方图要用的像素：已建成纹理就从结果里拿走（UI 不再需要）；没建成（UI 要用）就先算好再送
        std::unique_ptr<uint8_t[]> infoPx;
        UINT iw = res->w, ih = res->h, is = res->stride;
        bool iop = res->opaque;
        if (SUCCEEDED(res->hr) && res->needInfo) {
            if (res->texture) {
                infoPx = std::move(res->pixels);
            } else {
                res->info = std::make_shared<ImageInfo>();
                buildInfo(factory.Get(), files_, req.path, res->pixels.get(), iw, ih, is, iop, *res->info);
                res->needInfo = false;
            }
        }

        bool quit;
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = std::find_if(inflight_.begin(), inflight_.end(), [&](const Inflight& i) {
                return i.level == req.level && i.path == req.path;
            });
            if (it != inflight_.end()) inflight_.erase(it);
            // 预览已经是原图（小图），就不必再排一次原图解码。
            if (SUCCEEDED(res->hr) && res->level == Level::Full && req.level == Level::Preview) {
                queue_.erase(std::remove_if(queue_.begin(), queue_.end(),
                                            [&](const DecodeRequest& q) {
                                                return q.level == Level::Full && q.path == req.path;
                                            }),
                             queue_.end());
            }
            quit = quit_;
        }
        cv_.notify_all();  // 解码空闲了，预读线程可以接着读
        if (quit) break;
        if (res->hr == E_ABORT) {  // 读到一半被取消：用户已经翻走，什么都不送
            trace(L"read aborted after %.0f ms  %ls", res->ms, req.path.c_str());
            continue;
        }
        bool needInfo = SUCCEEDED(res->hr) && res->needInfo, moreFrames = SUCCEEDED(res->hr) && res->moreFrames;
        if (PostMessageW(hwnd_, msg_, 0, reinterpret_cast<LPARAM>(res.get()))) res.release();

        // 首图已经送走，再补：GIF 的全部帧，或普通图的直方图/EXIF
        if (moreFrames && factory) {
            DecodeRequest all = req;
            all.gifAll = true;
            auto r2 = std::make_unique<DecodeResult>();
            r2->path = req.path;
            r2->requested = req.level;
            double t1 = nowMs();
            r2->hr = decode(factory.Get(), files_, all, *r2, nullptr);
            r2->ms = nowMs() - t1;
            if (SUCCEEDED(r2->hr)) {
                if (dev) uploadOnWorker(dev.Get(), gen, *r2);
                if (PostMessageW(hwnd_, msg_, 0, reinterpret_cast<LPARAM>(r2.get()))) r2.release();
            }
        } else if (needInfo && factory) {
            auto r2 = std::make_unique<DecodeResult>();
            r2->path = req.path;
            r2->infoOnly = true;
            r2->info = std::make_shared<ImageInfo>();
            buildInfo(factory.Get(), files_, req.path, infoPx.get(), iw, ih, is, iop, *r2->info);
            if (PostMessageW(hwnd_, msg_, 0, reinterpret_cast<LPARAM>(r2.get()))) r2.release();
        }
    }
    factory.Reset();
    CoUninitialize();
}

}  // namespace kt
