// 底部胶片条的缩略图，后台线程按顺序尝试：
//   1. SVG：自己用 Direct2D 栅格化（Windows 默认没有 SVG 缩略图提供程序）
//   2. JPEG：只读文件开头 256 KB，取相机内嵌的预览图（裁黑边、按 EXIF 转正）。网络盘上比外壳快一个数量级，
//      而且不会为了缩略图把整张十几 MB 的原片读下来、跟当前大图抢带宽
//   3. 其它：向 Windows 外壳要（IShellItemImageFactory，走资源管理器的缩略图缓存，HEIC 等装了扩展的格式也有）
// 网络盘上的缩略图另存一份到 %LOCALAPPDATA%\Flick\thumbs（按路径+大小+修改时间判断失效），下次直接读本地。
// 当前大图的原图还没就绪时，界面会 setPaused(true)：要走网络现做的先扣下（主图优先），缓存命中的照常出。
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
    // 暂停：当前大图还在读/解码时，网络带宽先给主图。暂停只扣下"网络盘上、本地缓存里还没有"的任务；
    // 本地缓存命中的、本地盘上的照常出（不占网络），所以点开一张图时胶片条不会空着干等。
    void setPaused(bool paused);

private:
    void worker();

    HWND hwnd_ = nullptr;
    UINT msg_ = 0;
    UINT size_ = 128;
    std::vector<std::thread> threads_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<std::wstring> queue_;
    std::vector<std::wstring> inflight_;
    std::vector<std::wstring> held_;  // 暂停期间扣下的"网络盘、本地没缓存"的任务，恢复时放回队首
    bool quit_ = false;
    bool paused_ = false;
};

}  // namespace kt
