// 底部胶片条的缩略图：后台线程向 Windows 外壳要缩略图（IShellItemImageFactory，
// 走资源管理器自己的缩略图缓存，本地和网络盘都快，HEIC 等装了扩展的格式也有）。
// UI 线程每次用 setQueue() 整体替换待办（只要看得见的那几张，近的优先），
// 结果以 PostMessage(hwnd, msg, 0, ThumbResult*) 送回，UI 线程负责 delete。
#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "common.h"

namespace kt {

struct ThumbResult {
    std::wstring path;
    UINT w = 0, h = 0;
    std::unique_ptr<uint8_t[]> pixels;  // 32bpp 预乘 BGRA，自上而下，stride = w*4
    bool ok = false;
};

class ThumbLoader {
public:
    ~ThumbLoader() { stop(); }
    void start(HWND notify, UINT msg, int threads);
    void stop();
    void setQueue(std::vector<std::wstring> paths, UINT size);

private:
    void worker();

    HWND hwnd_ = nullptr;
    // 暂停：不再派发新任务（已在做的做完）。当前大图还在读/解码时暂停，网络带宽先给主图。
    void setPaused(bool paused);
    UINT msg_ = 0;
    UINT size_ = 128;
    std::vector<std::thread> threads_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<std::wstring> queue_;
    std::vector<std::wstring> inflight_;
    bool quit_ = false;
};

}  // namespace kt
    bool paused_ = false;
