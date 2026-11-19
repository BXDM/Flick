#include "renderer.h"

#include <algorithm>

#include "trace.h"

namespace kt {

HRESULT Renderer::init(HWND hwnd, UINT w, UINT h) {
    hwnd_ = hwnd;
    double t0 = nowMs();
    HRESULT hr;

    if (!dwrite_) {
        hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                 reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf()));
        if (FAILED(hr)) return hr;
    }

    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                                        D3D_FEATURE_LEVEL_10_0};
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels, ARRAYSIZE(levels),
                           D3D11_SDK_VERSION, &d3d_, nullptr, nullptr);
    if (FAILED(hr))  // 没有可用 GPU（远程桌面/虚拟机等）时退回 WARP 软件光栅
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, levels, ARRAYSIZE(levels),
                               D3D11_SDK_VERSION, &d3d_, nullptr, nullptr);
    if (FAILED(hr)) return hr;

    ComPtr<IDXGIDevice> dxgiDevice;
    if (FAILED(hr = d3d_.As(&dxgiDevice))) return hr;

    D2D1_FACTORY_OPTIONS fo = {};
    hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &fo,
                           reinterpret_cast<void**>(d2d_.ReleaseAndGetAddressOf()));
    if (FAILED(hr)) return hr;
    if (FAILED(hr = d2d_->CreateDevice(dxgiDevice.Get(), &d2dDevice_))) return hr;
    if (FAILED(hr = d2dDevice_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &dc_))) return hr;
    dc_->SetUnitMode(D2D1_UNIT_MODE_PIXELS);  // 全程物理像素
    maxBitmap_ = dc_->GetMaximumBitmapSize();

    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(hr = dxgiDevice->GetAdapter(&adapter))) return hr;
    if (FAILED(hr = adapter->GetParent(IID_PPV_ARGS(&factory)))) return hr;

    DXGI_SWAP_CHAIN_DESC1 desc = {};
    desc.Width = std::max(1u, w);
    desc.Height = std::max(1u, h);
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    if (FAILED(hr = factory->CreateSwapChainForComposition(d3d_.Get(), &desc, nullptr, &swap_))) return hr;

    hr = DCompositionCreateDevice(dxgiDevice.Get(), __uuidof(IDCompositionDevice),
                                  reinterpret_cast<void**>(dcomp_.ReleaseAndGetAddressOf()));
    if (FAILED(hr)) return hr;
    if (FAILED(hr = dcomp_->CreateTargetForHwnd(hwnd, TRUE, &dcompTarget_))) return hr;
    if (FAILED(hr = dcomp_->CreateVisual(&visual_))) return hr;
    if (FAILED(hr = visual_->SetContent(swap_.Get()))) return hr;
    if (FAILED(hr = dcompTarget_->SetRoot(visual_.Get()))) return hr;
    if (FAILED(hr = dcomp_->Commit())) return hr;

    hr = createTarget();
    ++gen_;
    trace(L"renderer init %.1f ms, max bitmap %u", nowMs() - t0, maxBitmap_);
    return hr;
}

HRESULT Renderer::createTarget() {
    ComPtr<IDXGISurface> surface;
    HRESULT hr = swap_->GetBuffer(0, IID_PPV_ARGS(&surface));
    if (FAILED(hr)) return hr;
    D2D1_BITMAP_PROPERTIES1 p = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
    if (FAILED(hr = dc_->CreateBitmapFromDxgiSurface(surface.Get(), &p, &target_))) return hr;
    dc_->SetTarget(target_.Get());
    return S_OK;
}

void Renderer::release() {
    if (dc_) dc_->SetTarget(nullptr);
    target_.Reset();
    dc_.Reset();
    d2dDevice_.Reset();
    d2d_.Reset();
    visual_.Reset();
    dcompTarget_.Reset();
    dcomp_.Reset();
    swap_.Reset();
    d3d_.Reset();
}

HRESULT Renderer::resize(UINT w, UINT h) {
    if (!swap_) return E_UNEXPECTED;
    dc_->SetTarget(nullptr);
    target_.Reset();
    HRESULT hr = swap_->ResizeBuffers(0, std::max(1u, w), std::max(1u, h), DXGI_FORMAT_UNKNOWN, 0);
    if (FAILED(hr)) return hr;
    return createTarget();
}

void Renderer::begin() {
    dc_->BeginDraw();
    dc_->SetTransform(D2D1::Matrix3x2F::Identity());
}

bool Renderer::endAndPresent() {
    HRESULT hr = dc_->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) return false;
    hr = swap_->Present(1, 0);
    return !(hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET);
}

static D2D1_BITMAP_PROPERTIES1 imageProps(bool opaque) {
    return D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_NONE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, opaque ? D2D1_ALPHA_MODE_IGNORE : D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f);
}

HRESULT Renderer::createBitmap(UINT w, UINT h, UINT stride, const void* pixels, bool opaque, ID2D1Bitmap1** out) {
    D2D1_BITMAP_PROPERTIES1 p = imageProps(opaque);
    return dc_->CreateBitmap(D2D1::SizeU(w, h), pixels, stride, &p, out);
}

HRESULT Renderer::wrapTexture(ID3D11Texture2D* tex, bool opaque, ID2D1Bitmap1** out) {
    ComPtr<IDXGISurface> surface;
    HRESULT hr = tex->QueryInterface(IID_PPV_ARGS(&surface));
    if (FAILED(hr)) return hr;
    D2D1_BITMAP_PROPERTIES1 p = imageProps(opaque);
    return dc_->CreateBitmapFromDxgiSurface(surface.Get(), &p, out);
}

}  // namespace kt
