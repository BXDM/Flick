// 后台 WIC 解码。UI 线程每次导航后用 setQueue() 整体替换待办队列（过期请求直接丢弃），
// 结果以 PostMessage(hwnd, msg, 0, DecodeResult*) 送回，UI 线程负责 delete。
//
// 设置了 D3D 设备后，解码线程直接把像素建成 GPU 纹理（ID3D11Device 的资源创建是线程安全的），
// UI 线程只需零拷贝地包成 D2D 位图，大图上传不再卡界面。
#pragma once

#include <d3d11.h>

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

enum class Level : int {
    Preview = 0,  // JPEG 在 DCT 域 1/2·1/4·1/8 缩小到接近屏幕尺寸；做不到就直接出原图
    Full = 1,     // 原始分辨率（受 GPU 最大纹理尺寸限制）
};

struct DecodeRequest {
    std::wstring path;
    Level level = Level::Preview;
    UINT fitW = 0, fitH = 0;  // 屏幕尺寸（已摆正方向下）
    UINT maxDim = 16384;      // GPU 最大纹理边长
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
};

class Decoder {
public:
    ~Decoder() { stop(); }
    void start(HWND notify, UINT msg, int threads);
    void stop();
    void setQueue(std::vector<DecodeRequest> reqs);
    void setDevice(ID3D11Device* device, uint64_t gen);

private:
    struct Inflight {
        std::wstring path;
        Level level;
    };
    void worker();
    bool isInflightLocked(const DecodeRequest& r) const;

    HWND hwnd_ = nullptr;
    UINT msg_ = 0;
    std::vector<std::thread> threads_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<DecodeRequest> queue_;
    std::vector<Inflight> inflight_;
    ComPtr<ID3D11Device> device_;
    uint64_t deviceGen_ = 0;
    bool quit_ = false;
};

}  // namespace kt
