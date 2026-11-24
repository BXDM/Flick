#pragma once

#include <string>
#include <unordered_map>
#include <unordered_set>

#include "common.h"
#include "core/lru.h"
#include "core/view.h"
#include "decoder.h"
#include "folder.h"
#include "renderer.h"
#include "svgicon.h"
#include "thumbs.h"

namespace kt {

class App {
public:
    int run(HINSTANCE inst, const std::wstring& initialPath);

private:
    // BtnPrev..BtnDelete 是底部工具条（删除放最后、红色）；BtnCapMin.. 是全屏时右上角的窗口按钮（最小化 / 还原成窗口 / 关闭）
    enum Button { BtnNone = -1, BtnPrev, BtnNext, BtnRotL, BtnFit, BtnRotR, BtnInfo, BtnDelete, BtnCount,
                  BtnCapMin = BtnCount, BtnCapRestore, BtnCapClose };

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
    void pauseThumbsForCurrent();  // 当前图原图没就绪就暂停缩略图派发，就绪/失败后恢复
    void onThumbHover();           // 胶片条悬停对象变了：停留片刻后把它作为后台任务预取
    std::wstring hoverWant_;       // 正在为悬停预取的那张（空 = 没有）
    void onDecoded(DecodeResult* r);
    void syncShown();
    void restartAnim();  // 当前图是动图就从第 0 帧开始播
    void recoverDevice();

    void render();
    void drawImage(ID2D1DeviceContext* dc);
    D2D1_MATRIX_3X2_F imageMatrix() const;  // 图像逻辑坐标 → 视口（不含过渡动画）
    bool ensureSvgDoc();                    // 当前图是 SVG：在界面线程建好矢量文档（第一次放大时才读文件）
    void updateSvgSharp();                  // 静止且放大超过栅格分辨率时，按当前视图重画清晰层
    void drawBackdrop(ID2D1DeviceContext* dc, D2D1_RECT_F r, float alpha);
    void showToast(const std::wstring& text);  // 屏幕上方中间短暂浮出一句提示
    bool shownHasAlpha() const;
    void drawScene(ID2D1DeviceContext* dc, bool hasImage);
    void drawChrome(ID2D1DeviceContext* dc);
    void drawToolbar(ID2D1DeviceContext* dc);
    void drawGlass(ID2D1DeviceContext* dc, D2D1_RECT_F r, float tint = 0.24f, float radius = 0);
    void drawInfoPanel(ID2D1DeviceContext* dc);
    void drawHistogram(ID2D1DeviceContext* dc, const ImageInfo& in, D2D1_RECT_F r);
    void drawCenteredMessage(ID2D1DeviceContext* dc, const std::wstring& text);
    void ensureResources();
    void invalidate();
    void toggleWindowed();

    // 浮层显示/隐藏（Picasa 手感）：鼠标一动就淡入底部胶片条+工具条，停 2 秒（且不在条上）淡出；
    // 顶部一行在鼠标移到顶部时出现，离开后稍等再淡出。moved = 这次是鼠标真的移动了。
    void updateChromeZones(bool moved = false);
    bool stepFade();  // 推进淡入淡出，返回是否还在动画中
    void toggleInfo();
    void showContextMenu(POINT screenPt);  // 右键菜单：复制图片 / 复制文件 / 复制路径 / 在文件夹中显示
    void copyImage();
    // 删除当前图片（工具条红色按钮 / Delete 键），不弹确认，直接删本地文件并跳到下一张。
    // permanent = Shift+Delete 永久删除；否则移到回收站（网络盘没有回收站，只能永久删除）
    void deleteCurrent(bool permanent);
    // 底部胶片条（缩略图）
    float filmCell() const;
    float filmBarH() const;
    D2D1_RECT_F filmCellRect(long i) const;
    float filmFocus(long i) const;
    D2D1_COLOR_F accentColor() const;
    int hitThumb(PointF p) const;  // 胶片条上的第几张，-1 = 没有
    void drawFilmstrip(ID2D1DeviceContext* dc);
    bool overFilm(PointF p) const;
    void clampFilm();          // 不让胶片条滚出两端；一排放得下时整排居中
    void ensureFilmVisible();  // 当前张跑出可见范围时才滚动，刚好露出来
    float drawInfoContent(ID2D1DeviceContext* dc, float x, float y, float w, bool draw);  // 返回内容底部 y
    bool overPanel(PointF p) const;
    float panelWidth() const;
    void layoutToolbar(D2D1_RECT_F& bar, D2D1_RECT_F (&btn)[BtnCount]) const;
    Button hitButton(PointF p) const;
    bool overToolbar(PointF p) const;
    bool layoutCaption(D2D1_RECT_F (&cap)[3]) const;  // 全屏模式下才有，返回 false 表示不显示
    bool overImage(PointF p) const;
    void press(Button b);

    void zoomBy(float factor, PointF anchor);
    void toggleFitActual(PointF anchor);
    bool animateToFit();

    // 苹果式过渡动画：打开时放大淡入、点缩略图时从缩略图位置长出来、关闭时缩小淡出
    enum class Trans { None, Open, FromThumb, Close };
    void startTrans(Trans t);
    // 当前帧的过渡：图像额外变换（在视图变换之后）、图像不透明度、背景压暗系数；返回是否还在动画中
    bool transState(D2D1_MATRIX_3X2_F& extra, float& imgAlpha, float& bgAlpha);
    void stepZoom();
    void updateCursor();
    void refreshCursorIfInside();
    SizeF clientSize() const;
    SizeF viewportSize() const;  // 看图区域 = 客户区减去右侧信息面板
    float dpiScale() const { return float(dpi_) / 96.0f; }

    HWND hwnd_ = nullptr;
    UINT dpi_ = 96;
    Renderer renderer_;
    Decoder decoder_;
    FolderList files_;
    size_t cur_ = 0;
    int lastDir_ = 1;
    bool network_ = false;  // 当前目录在网络盘上：多预读几张的文件字节

    ByteLru<CacheKey, ComPtr<ID2D1Bitmap1>, CacheKeyHash> cache_{size_t(640) << 20};
    std::unordered_map<std::wstring, HRESULT> failed_;
    std::unordered_map<std::wstring, std::pair<UINT, UINT>> imageSize_;
    Shown shown_;
    struct Anim {  // 已上传到显卡的 GIF 帧
        std::vector<ComPtr<ID2D1Bitmap1>> frames;
        std::vector<UINT> delays;
        size_t index = 0;
    };
    std::unordered_map<std::wstring, std::shared_ptr<Anim>> anims_;  // 只留当前和附近几张
    View view_;

    // 文字与画刷（随 DPI 重建）
    ComPtr<IDWriteTextFormat> infoFont_, labelFont_, messageFont_, iconFont_, captionFont_, panelFont_,
        panelTitleFont_;
    ComPtr<ID2D1Effect> blurFx_;  // 毛玻璃：把画面模糊后垫在工具条/面板下面
    ComPtr<ID2D1SolidColorBrush> brush_;
    ComPtr<ID2D1StrokeStyle> stroke_;
    UINT textDpi_ = 0;

    // 交互状态
    bool chromeVisible_ = false;  // 底部胶片条 + 工具条（目标状态，命中测试用它）
    bool topVisible_ = false;     // 顶部一行：文件信息、全屏时的窗口按钮（目标状态）
    float bottomAlpha_ = 0, topAlpha_ = 0;  // 实际画出来的不透明度（淡入淡出）
    double fadeLastT_ = 0;
    bool trackingLeave_ = false;
    bool infoOpen_ = false;       // 右上角浮动信息卡片（I 键 / 工具条按钮），绑定窗口，不随图缩放
    D2D1_RECT_F panelRect_{};     // 上一帧信息卡片的位置（命中测试用）
    bool panelDown_ = false;
    LONG fitClickTime_ = -100000;  // 上次"单击复原"的消息时间，用来吞掉紧随其后的双击      // 在信息卡片上按下了左键（松开时关卡片）
    ThumbLoader thumbLoader_;
    std::unordered_map<std::wstring, ComPtr<ID2D1Bitmap1>> thumbs_;
    std::unordered_map<std::wstring, bool> thumbFailed_;
    std::vector<std::wstring> thumbAsked_;  // 上次交给缩略图线程的待办（没变就不重发）
    float filmCenter_ = 0;  // 胶片条视口中央对着第几张（可为小数）。与当前张无关：换图时胶片条不动
    int thumbDown_ = -1, thumbHover_ = -1;
    bool filmDown_ = false, filmDragging_ = false;  // 在胶片条上按下 / 正在拖动胶片条
    float filmDownX_ = 0, filmLastX_ = 0;
    // Dock 式放大镜：鼠标在胶片条上时，指针下的缩略图放大、邻居按距离渐变
    float filmMag_ = 0;           // 当前放大程度 0..1（动画中）
    bool filmMagOn_ = false;      // 目标：鼠标在胶片条上
    float filmMouseX_ = 0;        // 放大中心（客户区 x）
    std::unordered_map<std::wstring, std::shared_ptr<ImageInfo>> info_;
    bool opaque_ = false;
    // 看透明图（PNG/GIF/SVG）时整个窗口的背景：0 透明（默认，照常压暗桌面）、1 灰底、2 白底、
    // 3 棋盘格（白/浅灰，和 Photoshop 等一致）。B 键循环，记住上次选择；看普通照片时不生效
    int backdrop_ = 0;
    std::wstring toastText_;
    double toastStart_ = 0;
    ComPtr<ID2D1BitmapBrush1> checkerBrush_;
    // SVG 矢量放大：平时显示解码线程栅格化的位图；放大到超过它的分辨率、且停下来（不在缩放动画/拖动/过渡中）时，
    // 按当前视图把矢量直接画进一张视口大小的"清晰层"盖上去。拖动时清晰层跟着平移，新露出来的边缘先用位图补，松手再重画。
    ComPtr<ID2D1SvgDocument> svgDoc_;
    std::wstring svgDocPath_;  // svgDoc_ 对应的文件（加载失败也记下，不反复读）
    D2D1_SIZE_F svgSize_{};    // SVG 固有尺寸（文档用户坐标）
    ComPtr<ID2D1Bitmap1> svgSharp_;
    std::wstring svgSharpPath_;
    D2D1_MATRIX_3X2_F svgSharpM_{};  // 画清晰层时的 imageMatrix()
    bool svgSharpValid_ = false;
    bool windowed_ = false;  // 回车切换：false=全屏无边框，true=带标题栏的普通窗口
    RECT windowRect_{};      // 上次窗口模式的位置大小
    Button hover_ = BtnNone, pressed_ = BtnNone;
    bool mouseDown_ = false, dragging_ = false;
    POINT downPt_{}, lastPt_{}, lastMove_{-1, -1};

    uint64_t folderToken_ = 0;
    bool folderPending_ = false;                // 同目录还在后台枚举
    std::unordered_set<std::wstring> deleted_;  // 本次打开后删掉的文件：后台枚举结果里要剔掉

    // 平滑缩放
    bool zooming_ = false;
    float zoomTarget_ = 1.0f;
    float zoomVel_ = 0;  // 对数倍率的速度（1/s）
    PointF zoomAnchor_{};
    double zoomLastT_ = 0;

    HCURSOR handOpen_ = nullptr, handClosed_ = nullptr, handPoint_ = nullptr;
    ComPtr<ID2D1SvgDocument> toolbarSvg_[BtnCount];  // 工具条图标（Phosphor），随设备重建
    UINT cursorDpi_ = 0;

    Trans trans_ = Trans::None;
    double transStart_ = 0;
    D2D1_RECT_F transFrom_{};     // FromThumb：起点（缩略图在屏幕上的位置）
    std::wstring transPendingPath_;  // 点了缩略图、等那张图出来再开始动画
    D2D1_RECT_F transPendingRect_{};
    bool closing_ = false;        // 关闭动画放完了，真的关
    bool openAnimated_ = false;   // 打开动画只放一次（第一张图出来时）
    D2D1_MATRIX_3X2_F transExtra_ = D2D1::Matrix3x2F::Identity();
    float transImgAlpha_ = 1, transBgAlpha_ = 1;

    // 计时
    double navStart_ = 0;
    bool firstFrameLogged_ = false;
};

}  // namespace kt
