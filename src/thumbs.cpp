#include "thumbs.h"

#include <shobjidl.h>

#include <algorithm>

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

}  // namespace

void ThumbLoader::start(HWND notify, UINT msg, int threads) {
    hwnd_ = notify;
    msg_ = msg;
    quit_ = false;
    for (int i = 0; i < threads; ++i) threads_.emplace_back([this] { worker(); });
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
        for (auto& p : paths)
            if (std::find(inflight_.begin(), inflight_.end(), p) == inflight_.end()) queue_.push_back(std::move(p));
    }
    cv_.notify_all();
}

void ThumbLoader::worker() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    for (;;) {
        std::wstring path;
        UINT size;
        {
            std::unique_lock<std::mutex> lk(mu_);
            cv_.wait(lk, [&] { return quit_ || (!paused_ && !queue_.empty()); });
            if (quit_) break;
            path = std::move(queue_.front());
            queue_.pop_front();
            inflight_.push_back(path);
            size = size_;
        }
        auto r = std::make_unique<ThumbResult>();
        r->path = path;
        r->ok = shellThumb(path, size, *r);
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
void ThumbLoader::setPaused(bool paused) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (paused_ == paused) return;
        paused_ = paused;
    }
    cv_.notify_all();
}

