// 后台 WIC 解码。UI 线程每次导航后用 setQueue() 整体替换待办队列（过期请求直接丢弃），
// 结果以 PostMessage(hwnd, msg, 0, DecodeResult*) 送回，UI 线程负责 delete。
//
// 设置了 D3D 设备后，解码线程直接把像素建成 GPU 纹理（ID3D11Device 的资源创建是线程安全的），
// UI 线程只需零拷贝地包成 D2D 位图，大图上传不再卡界面。
#pragma once

#include <d3d11.h>

#include <array>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "common.h"
#include "filecache.h"

namespace kt {

enum class Level : int {
    Preview = 0,  // JPEG 在 DCT 域 1/2·1/4·1/8 缩小到接近屏幕尺寸；做不到就直接出原图
    Full = 1,     // 原始分辨率（受 GPU 最大纹理尺寸限制）
};

struct DecodeRequest {
    std::wstring path;
    Level level = Level::Preview;
    UINT fitW = 0, fitH = 0;  // 屏幕尺寸（已摆正方向下）
    UINT maxDim = 16384;      // GPU 最大纹理边长
    bool gifAll = false;      // 内部用：GIF 第二遍，解出全部帧
    // 后台任务（邻居的预读）：只有在没有前台任务（当前图）正在解码时才开始，不跟当前图抢网络带宽和 CPU
    bool background = false;
};

// 信息面板用：在解码线程顺手算好，不占界面线程。
struct ImageInfo {
    std::array<uint32_t, 256> hist[4]{};  // R、G、B、亮度
    bool hasHist = false;
    std::wstring format, camera, lens, dateTaken;
    double fnumber = 0, exposure = 0, focal = 0, bias = 0;
    bool hasBias = false;
    UINT iso = 0;
    UINT frames = 1;      // GIF 动画实际不同的帧数（连续相同的帧已合并）
    UINT fileFrames = 1;  // 文件里写的帧数
};

struct DecodeResult {
    std::wstring path;
    Level requested = Level::Preview;
    Level level = Level::Preview;  // 实际级别：做不了快速缩小时直接就是 Full
    HRESULT hr = S_OK;
    UINT w = 0, h = 0, stride = 0;
    bool opaque = false;  // true: 32bppBGR（忽略 alpha）; false: 32bppPBGRA
    std::unique_ptr<uint8_t[]> pixels;  // 已建成纹理时为空
    ComPtr<ID3D11Texture2D> texture;
    uint64_t deviceGen = 0;
    UINT imageW = 0, imageH = 0;  // 摆正方向后的原图尺寸
    double ms = 0, uploadMs = 0;
    double readMs = 0;  // 其中读文件的耗时
    const wchar_t* readHow = L"";  // "read" / "cache" / "wait"（等预读线程读完）/ "stream"（太大，WIC 流式）
    std::shared_ptr<ImageInfo> info;  // 只有预览请求才算（每张图一次）
    // GIF 动画：合成好的每一帧（画布大小，预乘 BGRA，含第 0 帧）和每帧时长；解码线程上传后换成纹理
    std::vector<std::unique_ptr<uint8_t[]>> animPixels;
    std::vector<ComPtr<ID3D11Texture2D>> animTex;
    std::vector<UINT> animDelays;
    bool moreFrames = false;  // 第一遍只出了 GIF 第 0 帧，全部帧随后再送
    bool needInfo = false;    // 直方图/EXIF 还没算：首图先送去显示，随后单独补一份 infoOnly 结果
    bool infoOnly = false;    // 只带 info（直方图、EXIF、格式）的补充结果
    bool keepPixels = false;  // 上传成纹理后也别释放像素（还要拿来算直方图）
};

bool isSvgPath(const std::wstring& p);

class Decoder {
public:
    ~Decoder() { stop(); }
    void start(HWND notify, UINT msg, int threads);
    void stop();
    void setQueue(std::vector<DecodeRequest> reqs);
    void setDevice(ID3D11Device* device, uint64_t gen);
    // 只把文件字节读进内存（网络盘沿翻页方向预读），整体替换。解码队列空闲时才读，不跟当前图抢带宽。
    void setPrefetch(std::vector<std::wstring> paths);

private:
    struct Inflight {
        std::wstring path;
        Level level;
        std::shared_ptr<std::atomic<bool>> cancel;  // 翻走了、不再需要时置位，读文件中途放弃
        bool background = false;
    };
    void worker();
    bool canStartLocked() const;  // 队首能不能开工：后台任务要等前台任务全部做完
    void reader();
    bool isInflightLocked(const DecodeRequest& r) const;

    HWND hwnd_ = nullptr;
    UINT msg_ = 0;
    std::vector<std::thread> threads_;
    std::thread reader_;
    std::deque<std::wstring> prefetch_;
    std::vector<std::wstring> wanted_;                // 最新一次 setQueue 要的全部路径（含已在解码中的）
    std::wstring prefetchNow_;                        // 预读线程正在读的
    std::shared_ptr<std::atomic<bool>> prefetchCancel_;
    void cancelStaleLocked();  // 正在读、但已不在任何待办里的，通知它们放弃
    FileCache files_{size_t(384) << 20};
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<DecodeRequest> queue_;
    std::vector<Inflight> inflight_;
    ComPtr<ID3D11Device> device_;
    uint64_t deviceGen_ = 0;
    bool quit_ = false;
};

}  // namespace kt
