#include "decoder.h"

#include <wincodec.h>

#include <algorithm>
#include <climits>
#include <cmath>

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

HRESULT decode(IWICImagingFactory* f, const DecodeRequest& req, DecodeResult& out) {
    ComPtr<IWICBitmapDecoder> dec;
    HRESULT hr = f->CreateDecoderFromFilename(req.path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand,
                                              &dec);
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
    return conv->CopyPixels(nullptr, out.stride, UINT(bytes), out.pixels.get());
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
        r.pixels.reset();  // 失败时保留像素，由 UI 线程走 CPU 上传
        r.deviceGen = gen;
        r.uploadMs = nowMs() - t0;
    }
}

}  // namespace

void Decoder::start(HWND notify, UINT msg, int threads) {
    hwnd_ = notify;
    msg_ = msg;
    quit_ = false;
    for (int i = 0; i < threads; ++i) threads_.emplace_back([this] { worker(); });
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
}

bool Decoder::isInflightLocked(const DecodeRequest& r) const {
    return std::any_of(inflight_.begin(), inflight_.end(),
                       [&](const Inflight& i) { return i.level == r.level && i.path == r.path; });
}

void Decoder::setQueue(std::vector<DecodeRequest> reqs) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        queue_.clear();
        for (auto& r : reqs)
            if (!isInflightLocked(r)) queue_.push_back(std::move(r));
    }
    cv_.notify_all();
}

void Decoder::worker() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ComPtr<IWICImagingFactory> factory;
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));

    for (;;) {
        DecodeRequest req;
        {
            std::unique_lock<std::mutex> lk(mu_);
            cv_.wait(lk, [&] { return quit_ || !queue_.empty(); });
            if (quit_) break;
            req = std::move(queue_.front());
            queue_.pop_front();
            inflight_.push_back({req.path, req.level});
        }

        auto res = std::make_unique<DecodeResult>();
        res->path = req.path;
        res->requested = req.level;
        double t0 = nowMs();
        res->hr = factory ? decode(factory.Get(), req, *res) : E_FAIL;
        res->ms = nowMs() - t0;
        if (SUCCEEDED(res->hr)) {
            ComPtr<ID3D11Device> dev;
            uint64_t gen;
            {
                std::lock_guard<std::mutex> lk(mu_);
                dev = device_;
                gen = deviceGen_;
            }
            if (dev) uploadOnWorker(dev.Get(), gen, *res);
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
        if (quit) break;
        if (PostMessageW(hwnd_, msg_, 0, reinterpret_cast<LPARAM>(res.get()))) res.release();
    }
    factory.Reset();
    CoUninitialize();
}

}  // namespace kt
