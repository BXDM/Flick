#pragma once

#include <string>
#include <unordered_map>

#include "common.h"
#include "core/lru.h"
#include "core/view.h"
#include "decoder.h"
#include "folder.h"
#include "renderer.h"

namespace kt {

class App {
public:
    int run(HINSTANCE inst, const std::wstring& initialPath);

private:
    enum Button { BtnNone = -1, BtnPrev, BtnRotL, BtnFit, BtnRotR, BtnNext, BtnCount };

    struct CacheKey {
        std::wstring path;
        Level level;
        bool operator==(const CacheKey&) const = default;
    };
    struct CacheKeyHash {
        size_t operator()(const CacheKey& k) const {
            return std::hash<std::wstring>{}(k.path) * 31 + size_t(k.level);
        }
    };

    // 当前显示中的图。导航后新图还没解码好时，继续显示旧图，避免黑屏闪烁。
    struct Shown {
        std::wstring path;
        ComPtr<ID2D1Bitmap1> preview, full;
        HRESULT error = S_OK;
    };

    static LRESULT CALLBACK wndProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT handle(UINT msg, WPARAM wp, LPARAM lp);

    bool createWindow(HINSTANCE inst);
    void openFile(const std::wstring& path);
    void openDialog();
    void goTo(size_t index);
    void navigate(int delta);
    std::wstring currentPath() const;

    void planDecodes();
    void onDecoded(DecodeResult* r);
    void syncShown();
    void recoverDevice();

    void render();
    void drawImage(ID2D1DeviceContext* dc);
    void drawChrome(ID2D1DeviceContext* dc);
    void drawCenteredMessage(ID2D1DeviceContext* dc, const std::wstring& text);
    void ensureResources();
    void invalidate();

    void showChrome();
    void layoutToolbar(D2D1_RECT_F& bar, D2D1_RECT_F (&btn)[BtnCount]) const;
    Button hitButton(PointF p) const;
    bool overToolbar(PointF p) const;
    bool overImage(PointF p) const;
    void press(Button b);

    void zoomBy(float factor, PointF anchor);
    void toggleFitActual(PointF anchor);
    SizeF viewportSize() const;
    float dpiScale() const { return float(dpi_) / 96.0f; }

    HWND hwnd_ = nullptr;
    UINT dpi_ = 96;
    Renderer renderer_;
    Decoder decoder_;
    FolderList files_;
    size_t cur_ = 0;
    int lastDir_ = 1;

    ByteLru<CacheKey, ComPtr<ID2D1Bitmap1>, CacheKeyHash> cache_{size_t(640) << 20};
    std::unordered_map<std::wstring, HRESULT> failed_;
    std::unordered_map<std::wstring, std::pair<UINT, UINT>> imageSize_;
    Shown shown_;
    View view_;

    // 文字与画刷（随 DPI 重建）
    ComPtr<IDWriteTextFormat> infoFont_, labelFont_, messageFont_;
    ComPtr<ID2D1SolidColorBrush> brush_;
    ComPtr<ID2D1StrokeStyle> stroke_;
    UINT textDpi_ = 0;

    // 交互状态
    bool chromeVisible_ = false;
    bool opaque_ = false;
    Button hover_ = BtnNone, pressed_ = BtnNone;
    bool mouseDown_ = false, dragging_ = false;
    POINT downPt_{}, lastPt_{}, lastMove_{-1, -1};

    uint64_t folderToken_ = 0;

    // 计时
    double navStart_ = 0;
    bool firstFrameLogged_ = false;
};

}  // namespace kt
