// D3D11 设备 + DXGI 合成交换链（预乘 alpha）+ DirectComposition + Direct2D 设备上下文。
// 用合成交换链是为了让背景半透明（像 Picasa 那样压暗桌面），图片本身保持不透明。
#pragma once

#include <d2d1_1.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dwrite.h>
#include <dxgi1_2.h>

#include <cstdint>

#include "common.h"

namespace kt {

class Renderer {
public:
    HRESULT init(HWND hwnd, UINT w, UINT h);
    void release();
    HRESULT resize(UINT w, UINT h);

    // 返回 false 表示设备丢失，调用方需要 release()+init() 并清空位图缓存。
    void begin();
    bool endAndPresent();

    HRESULT createBitmap(UINT w, UINT h, UINT stride, const void* pixels, bool opaque, ID2D1Bitmap1** out);
    HRESULT wrapTexture(ID3D11Texture2D* tex, bool opaque, ID2D1Bitmap1** out);  // 零拷贝

    ID2D1DeviceContext* dc() const { return dc_.Get(); }
    ID2D1Bitmap1* target() const { return target_.Get(); }  // 交换链后台缓冲（录完命令列表后切回来）
    IDWriteFactory* dwrite() const { return dwrite_.Get(); }
    UINT maxBitmapSize() const { return maxBitmap_; }
    bool ready() const { return dc_ != nullptr; }
    ID3D11Device* d3d() const { return d3d_.Get(); }
    uint64_t deviceGen() const { return gen_; }  // 每次 init 递增，用来丢弃旧设备上建的纹理

private:
    HRESULT createTarget();

    HWND hwnd_ = nullptr;
    ComPtr<ID3D11Device> d3d_;
    ComPtr<IDXGISwapChain1> swap_;
    ComPtr<IDCompositionDevice> dcomp_;
    ComPtr<IDCompositionTarget> dcompTarget_;
    ComPtr<IDCompositionVisual> visual_;
    ComPtr<ID2D1Factory1> d2d_;
    ComPtr<ID2D1Device> d2dDevice_;
    ComPtr<ID2D1DeviceContext> dc_;
    ComPtr<ID2D1Bitmap1> target_;
    ComPtr<IDWriteFactory> dwrite_;
    UINT maxBitmap_ = 4096;
    uint64_t gen_ = 0;
};

}  // namespace kt
