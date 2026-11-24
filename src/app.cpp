#include "app.h"

#include <shellapi.h>
#include <shobjidl.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <imm.h>

#include <d2d1effects.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>
#include <thread>

#include "clipboard.h"
#include "res/resource.h"
#include "svgicon.h"
#include "trace.h"

namespace kt {
namespace {

constexpr UINT WM_APP_DECODED = WM_APP + 1;
constexpr UINT WM_APP_FOLDER = WM_APP + 2;
constexpr UINT WM_APP_THUMB = WM_APP + 3;
constexpr UINT_PTR kTimerIdle = 1;     // 鼠标停住多久后底部条淡出
constexpr UINT kIdleMs = 2000;
constexpr UINT_PTR kTimerTopLeave = 2;  // 鼠标离开顶部后多久顶部一行淡出
constexpr UINT kTopLeaveMs = 700;
constexpr UINT_PTR kTimerAnim = 3;  // GIF 动画逐帧
// 缩略图因主图优先而暂停的兜底时长：当前图迟迟出不来（网络断了、文件坏了）也别让胶片条一直空着
constexpr UINT_PTR kTimerThumbResume = 4;
constexpr UINT kThumbResumeMs = 5000;
// 鼠标在胶片条某张缩略图上停留这么久，就当"可能要点它"，后台先读先解（扫过去的不算）
constexpr UINT_PTR kTimerHoverPrefetch = 5;
constexpr UINT kHoverPrefetchMs = 120;
constexpr int kDecodeThreads = 2;
const wchar_t kClass[] = L"FlickViewer";
const wchar_t kAppName[] = L"Flick";
// 工具条删除按钮的红色（深色毛玻璃上也醒目）
const char kDeleteRedHex[] = "#FF5A52";
constexpr UINT32 kDeleteRed = 0xFF5A52;

RECT monitorRect(HMONITOR m) {
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(m, &mi);
    return mi.rcMonitor;
}

RECT monitorRectAtCursor() {
    POINT pt;
    GetCursorPos(&pt);
    return monitorRect(MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY));
}

PointF toPoint(LPARAM lp) { return {float(GET_X_LPARAM(lp)), float(GET_Y_LPARAM(lp))}; }

D2D1_RECT_F inflate(D2D1_RECT_F r, float d) { return {r.left - d, r.top - d, r.right + d, r.bottom + d}; }
bool inRect(const D2D1_RECT_F& r, PointF p) { return p.x >= r.left && p.x < r.right && p.y >= r.top && p.y < r.bottom; }

// ---- 工具条图标：Segoe MDL2 Assets（Win10 自带的系统图标字体，和系统应用同款）----
constexpr wchar_t kGlyphPrev = 0xE76B;    // ChevronLeft
constexpr wchar_t kGlyphNext = 0xE76C;    // ChevronRight
constexpr wchar_t kGlyphRotate = 0xE7AD;  // Rotate（顺时针；逆时针用水平镜像）
constexpr wchar_t kGlyphFit = 0xE9A6;     // FitPage
// 窗口按钮用 Win10 标题栏自己的 MDL2 字形，和系统标题栏一模一样
constexpr wchar_t kGlyphCapMin = 0xE921;      // ChromeMinimize
constexpr wchar_t kGlyphCapRestore = 0xE923;  // ChromeRestore
constexpr wchar_t kGlyphCapClose = 0xE8BB;    // ChromeClose

}  // namespace

// ============================================================================
// 启动 / 窗口
// ============================================================================

int App::run(HINSTANCE inst, const std::wstring& initialPath) {
    {  // 上次选的透明图画布底
        DWORD v = 0, sz = sizeof(v);
        if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Flick", L"TransparentBackdrop", RRF_RT_REG_DWORD, nullptr, &v,
                         &sz) == ERROR_SUCCESS)
            backdrop_ = int(v % 4);
    }
    if (!createWindow(inst)) return 1;
    decoder_.start(hwnd_, WM_APP_DECODED, kDecodeThreads);
    // 4 个线程：缩略图现在只读文件头 256 KB / 读本地缓存，瓶颈是网络往返延迟而不是带宽，多几个并行填得快
    thumbLoader_.start(hwnd_, WM_APP_THUMB, 4);

    // 首图预览先排进解码线程，和下面的 D3D/D2D 初始化并行。
    SizeF vp = viewportSize();
    if (!initialPath.empty()) decoder_.setQueue({{initialPath, Level::Preview, UINT(vp.w), UINT(vp.h), 16384}});

    HRESULT hr = renderer_.init(hwnd_, UINT(vp.w), UINT(vp.h));
    if (FAILED(hr)) {
        wchar_t msg[128];
        swprintf(msg, 128, L"无法初始化 Direct3D / Direct2D (0x%08lX)", static_cast<unsigned long>(hr));
        MessageBoxW(nullptr, msg, kAppName, MB_ICONERROR);
        DestroyWindow(hwnd_);
        return 1;
    }
    decoder_.setDevice(renderer_.d3d(), renderer_.deviceGen());
    ShowWindow(hwnd_, SW_SHOW);
    SetForegroundWindow(hwnd_);
    render();  // 先出半透明背景
    trace(L"window shown at %.1f ms", msSinceProcessStart());

    if (!initialPath.empty())
        openFile(initialPath);
    else
        openDialog();

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return int(msg.wParam);
}

bool App::createWindow(HINSTANCE inst) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = wndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_APP));
    wc.hIconSm = static_cast<HICON>(LoadImageW(inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON,
                                                GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
    wc.lpszClassName = kClass;
    if (!RegisterClassExW(&wc)) return false;

    RECT r = monitorRectAtCursor();
    // WS_EX_NOREDIRECTIONBITMAP：内容完全由 DirectComposition 提供，背景才能是半透明。
    hwnd_ = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_APPWINDOW, kClass, kAppName, WS_POPUP, r.left, r.top,
                            r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, this);
    if (!hwnd_) return false;
    dpi_ = GetDpiForWindow(hwnd_);
    // 窗口模式下的标题栏用深色（Win10 1809 起属性号 19，20H1 起 20）
    BOOL dark = TRUE;
    if (FAILED(DwmSetWindowAttribute(hwnd_, 20, &dark, sizeof(dark))))
        DwmSetWindowAttribute(hwnd_, 19, &dark, sizeof(dark));
    DragAcceptFiles(hwnd_, TRUE);
    // 看图不需要输入文字：关掉输入法，否则中文输入法会吞掉 [ ] B I 等快捷键
    ImmAssociateContextEx(hwnd_, nullptr, 0);
    return true;
}

LRESULT CALLBACK App::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    App* self;
    if (msg == WM_NCCREATE) {
        self = static_cast<App*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        self->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->handle(msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

SizeF App::clientSize() const {
    RECT rc;
    GetClientRect(hwnd_, &rc);
    return {float(rc.right - rc.left), float(rc.bottom - rc.top)};
}

float App::panelWidth() const { return std::round(320 * dpiScale()); }

SizeF App::viewportSize() const { return clientSize(); }

bool App::overPanel(PointF p) const {
    return infoOpen_ && p.x >= panelRect_.left && p.x < panelRect_.right && p.y >= panelRect_.top &&
           p.y < panelRect_.bottom;
}

namespace {
// 让右键菜单跟随深色主题（uxtheme 未公开的序号 135/136，Win10 1903+ 才有；记事本++ 等都这么用）
void enableDarkMenus() {
    static bool done = false;
    if (done) return;
    done = true;
    HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!ux) return;
    using SetMode = int(WINAPI*)(int);
    using Flush = void(WINAPI*)();
    auto set = reinterpret_cast<SetMode>(reinterpret_cast<void*>(GetProcAddress(ux, MAKEINTRESOURCEA(135))));
    auto flush = reinterpret_cast<Flush>(reinterpret_cast<void*>(GetProcAddress(ux, MAKEINTRESOURCEA(136))));
    OSVERSIONINFOW v{};
    v.dwOSVersionInfoSize = sizeof(v);
    using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
    auto rtl = reinterpret_cast<RtlGetVersionFn>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion")));
    if (!rtl || rtl(&v) != 0 || v.dwBuildNumber < 18362) return;
    if (set) set(2);  // ForceDark
    if (flush) flush();
}
}  // namespace

void App::copyImage() {
    if (shown_.path.empty() || FAILED(shown_.error) || !renderer_.ready()) return;
    ID2D1Bitmap1* bmp = shown_.full.Get();
    if (auto a = anims_.find(shown_.path); a != anims_.end() && !a->second->frames.empty())
        bmp = a->second->frames[a->second->index % a->second->frames.size()].Get();  // GIF：复制当前这一帧
    trace(L"copy image: full=%d", bmp ? 1 : 0);
    if (!bmp) {  // 原图还在解码（只有缩小的预览）：不拿预览凑数
        showToast(L"原图还在加载，稍后再复制");
        return;
    }
    SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    double t0 = nowMs();
    HRESULT hr = copyImageToClipboard(hwnd_, renderer_.dc(), bmp, view_.turns());
    trace(L"copy image hr=0x%08lX %.0fms", (unsigned long)hr, nowMs() - t0);
    updateCursor();
    if (SUCCEEDED(hr)) {
        D2D1_SIZE_U s = bmp->GetPixelSize();
        if (view_.turns() & 1) std::swap(s.width, s.height);
        showToast(L"已复制图片（" + std::to_wstring(s.width) + L" × " + std::to_wstring(s.height) + L"）");
    } else {
        showToast(L"复制失败");
    }
}

void App::showContextMenu(POINT pt) {
    if (shown_.path.empty()) return;
    enableDarkMenus();
    enum { CmdCopyImage = 1, CmdCopyFile, CmdCopyPath, CmdShowInFolder };
    HMENU m = CreatePopupMenu();
    bool img = !FAILED(shown_.error);
    AppendMenuW(m, img ? MF_STRING : MF_GRAYED, CmdCopyImage, L"复制图片\tCtrl+C");
    AppendMenuW(m, MF_STRING, CmdCopyFile, L"复制文件");
    AppendMenuW(m, MF_STRING, CmdCopyPath, L"复制文件路径\tCtrl+Shift+C");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, CmdShowInFolder, L"在文件夹中显示");
    std::wstring path = shown_.path;
    UINT cmd = UINT(TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, pt.x, pt.y, 0, hwnd_, nullptr));
    DestroyMenu(m);
    switch (cmd) {
        case CmdCopyImage: copyImage(); break;
        case CmdCopyFile: showToast(copyFileToClipboard(hwnd_, path) ? L"已复制文件" : L"复制失败"); break;
        case CmdCopyPath: showToast(copyTextToClipboard(hwnd_, path) ? L"已复制路径" : L"复制失败"); break;
        case CmdShowInFolder: showInExplorer(path); break;
    }
    refreshCursorIfInside();
}

void App::deleteCurrent(bool permanent) {
    if (files_.empty()) return;
    std::wstring path = currentPath();
    // 刚翻页、新图还没出来时屏幕上仍是上一张：不能删一张用户还没看到的图
    if (shown_.path != path) {
        showToast(L"图片还在加载，稍后再删除");
        return;
    }
    // 网络盘没有回收站，"移到回收站"实际也是永久删除
    bool forever = permanent || network_;
    size_t idx = files_.size();
    for (size_t i = 0; i < files_.size(); ++i)
        if (files_.path(i) == path) { idx = i; break; }
    if (idx == files_.size()) return;

    bool ok;
    if (permanent) {
        ok = DeleteFileW(path.c_str()) != 0;
    } else {
        std::wstring from = path;
        from.push_back(L'\0');  // SHFileOperation 要双 \0 结尾
        SHFILEOPSTRUCTW op{};
        op.hwnd = hwnd_;
        op.wFunc = FO_DELETE;
        op.pFrom = from.c_str();
        op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
        ok = SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted;
    }
    ok = ok && GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES;
    trace(L"delete %ls (%ls): %ls", path.c_str(), permanent ? L"permanent" : L"recycle", ok ? L"ok" : L"failed");
    if (!ok) {
        showToast(L"删除失败（文件可能被占用或没有权限）");
        return;
    }

    // 清掉这张图的所有缓存
    cache_.erase({path, Level::Preview});
    cache_.erase({path, Level::Full});
    failed_.erase(path);
    imageSize_.erase(path);
    anims_.erase(path);
    info_.erase(path);
    thumbs_.erase(path);
    thumbFailed_.erase(path);
    if (svgDocPath_ == path) { svgDoc_.Reset(); svgDocPath_.clear(); }
    if (svgSharpPath_ == path) { svgSharp_.Reset(); svgSharpPath_.clear(); svgSharpValid_ = false; }
    if (transPendingPath_ == path) transPendingPath_.clear();
    deleted_.insert(path);

    files_.remove(idx);
    if (files_.empty()) {
        if (folderPending_) {  // 同目录还没枚举完：清空画面，等结果回来再显示下一张
            shown_ = Shown{};
            invalidate();
        } else {
            PostMessageW(hwnd_, WM_CLOSE, 0, 0);  // 删完了最后一张
        }
        return;
    }
    // 落到被删那张后面的一张（删的是最后一张则回到第一张，和翻页一样首尾循环）
    lastDir_ = 1;
    goTo(idx < files_.size() ? idx : 0);
    clampFilm();
    showToast(forever ? L"已永久删除" : L"已移到回收站");
}

void App::toggleInfo() {
    infoOpen_ = !infoOpen_;
    invalidate();
}


void App::invalidate() { InvalidateRect(hwnd_, nullptr, FALSE); }

// 回车 / F11：全屏无边框（半透明压暗桌面）<-> 带 Win10 标题栏的普通窗口。
void App::toggleWindowed() {
    HMONITOR mon = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
    windowed_ = !windowed_;
    if (windowed_) {
        RECT r = windowRect_;
        if (IsRectEmpty(&r)) {  // 第一次：工作区中央 70%
            MONITORINFO mi{};
            mi.cbSize = sizeof(mi);
            GetMonitorInfoW(mon, &mi);
            RECT wa = mi.rcWork;
            LONG w = (wa.right - wa.left) * 7 / 10, h = (wa.bottom - wa.top) * 7 / 10;
            r.left = wa.left + (wa.right - wa.left - w) / 2;
            r.top = wa.top + (wa.bottom - wa.top - h) / 2;
            r.right = r.left + w;
            r.bottom = r.top + h;
        }
        SetWindowLongPtrW(hwnd_, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
        SetWindowPos(hwnd_, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                     SWP_NOZORDER | SWP_FRAMECHANGED);
    } else {
        if (IsZoomed(hwnd_)) ShowWindow(hwnd_, SW_SHOWNORMAL);  // 记住还原后的大小，而不是最大化的
        GetWindowRect(hwnd_, &windowRect_);
        RECT m = monitorRect(mon);
        SetWindowLongPtrW(hwnd_, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        SetWindowPos(hwnd_, nullptr, m.left, m.top, m.right - m.left, m.bottom - m.top,
                     SWP_NOZORDER | SWP_FRAMECHANGED);
    }
    updateChromeZones();
    invalidate();
}

// ============================================================================
// 文件与导航
// ============================================================================

std::wstring App::currentPath() const { return files_.empty() ? std::wstring() : files_.path(cur_); }

// 先以"只有这一张"的列表显示首图，同目录枚举放到后台线程，不挡首帧（大目录/网络盘上很明显）。
void App::openFile(const std::wstring& path) {
    network_ = isNetworkPath(path);
    files_.setSingle(path);
    deleted_.clear();
    folderPending_ = true;
    goTo(0);
    uint64_t token = ++folderToken_;
    HWND hwnd = hwnd_;
    std::thread([hwnd, path, token] {
        auto r = std::make_unique<FolderLoad>();
        r->index = r->list.load(path);
        r->token = token;
        if (PostMessageW(hwnd, WM_APP_FOLDER, 0, reinterpret_cast<LPARAM>(r.get()))) r.release();
    }).detach();
}

void App::openDialog() {
    ComPtr<IFileOpenDialog> dlg;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) {
        COMDLG_FILTERSPEC spec[] = {
            {L"图片", L"*.jpg;*.jpeg;*.jpe;*.jfif;*.png;*.bmp;*.gif;*.tif;*.tiff;*.webp;*.heic;*.heif;*.avif;*.jxr;*.svg"},
            {L"所有文件", L"*.*"}};
        dlg->SetFileTypes(ARRAYSIZE(spec), spec);
        dlg->SetTitle(L"打开图片");
        ComPtr<IShellItem> item;
        PWSTR path = nullptr;
        if (SUCCEEDED(dlg->Show(hwnd_)) && SUCCEEDED(dlg->GetResult(&item)) &&
            SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
            std::wstring p = path;
            CoTaskMemFree(path);
            openFile(p);
            return;
        }
    }
    if (files_.empty()) PostMessageW(hwnd_, WM_CLOSE, 0, 0);
}

void App::goTo(size_t index) {
    if (files_.empty()) return;
    cur_ = index % files_.size();
    hoverWant_.clear();  // 点的就是它（已成当前图），或者换图了：悬停预取作废，等鼠标再停下来重新算
    ensureFilmVisible();
    navStart_ = nowMs();
    SetWindowTextW(hwnd_, (files_.name(cur_) + L" - " + kAppName).c_str());
    syncShown();
    planDecodes();
    pauseThumbsForCurrent();
    invalidate();
}

// 胶片条上悬停的那张变了：重新计时，停够 kHoverPrefetchMs 才去预取（见 WM_TIMER）
void App::onThumbHover() { SetTimer(hwnd_, kTimerHoverPrefetch, kHoverPrefetchMs, nullptr); }

// 主图优先：当前图的原图还没就绪时，缩略图线程不派发新任务（网络盘上带宽全给当前那张原片）。
void App::pauseThumbsForCurrent() {
    std::wstring p = currentPath();
    bool ready = p.empty() || failed_.count(p) || cache_.contains({p, Level::Full});
    thumbLoader_.setPaused(!ready);
    if (ready) KillTimer(hwnd_, kTimerThumbResume);
    else SetTimer(hwnd_, kTimerThumbResume, kThumbResumeMs, nullptr);
}

void App::navigate(int delta) {
    if (files_.size() < 2) return;
    lastDir_ = delta > 0 ? 1 : -1;
    long n = long(files_.size());
    goTo(size_t(((long(cur_) + delta) % n + n) % n));
}

// ============================================================================
// 解码调度 / 缓存
// ============================================================================

// 优先级（主图优先，不拿画质换速度）：
//   P0 前台：当前图的适应窗口版（完整原片在 DCT 域缩小，不小于显示尺寸）> 当前图原图
//   P1 后台：前进方向下一张 > 反方向一张（先适应窗口版、再原图）。前台还在解码时后台不开工，
//            网络盘上当前那张十几 MB 的原片独占带宽；翻过去时邻居多半已经就绪
// 缩略图（P2）另有线程，当前图原图出来之前暂停派发，见 pauseThumbsForCurrent()。
void App::planDecodes() {
    if (files_.empty() || !renderer_.ready()) return;
    SizeF vp = viewportSize();
    UINT pw = UINT(vp.w), ph = UINT(vp.h), fm = renderer_.maxBitmapSize();
    long n = long(files_.size());
    std::vector<DecodeRequest> reqs;

    auto wantPath = [&](const std::wstring& p, Level lv, bool background) {
        auto inf = info_.find(p);
        bool needAnim = lv == Level::Preview && inf != info_.end() && inf->second->frames > 1 && !anims_.count(p);
        if (failed_.count(p) || (cache_.contains({p, Level::Full}) && !needAnim)) return;
        if (lv == Level::Preview && cache_.contains({p, Level::Preview}) && !needAnim) return;
        for (const auto& r : reqs)
            if (r.level == lv && r.path == p) return;
        DecodeRequest r{p, lv, pw, ph, fm};
        r.background = background;
        reqs.push_back(std::move(r));
    };
    auto want = [&](long offset, Level lv, bool background) {
        wantPath(files_.path(size_t(((long(cur_) + offset) % n + n) % n)), lv, background);
    };
    want(0, Level::Preview, false);
    want(0, Level::Full, false);
    // 鼠标停在胶片条某张上：很可能马上要点它，排在邻居前面（仍是后台，当前图做完才开工）
    if (!hoverWant_.empty() && hoverWant_ != currentPath()) {
        wantPath(hoverWant_, Level::Preview, true);
        wantPath(hoverWant_, Level::Full, true);
    }
    if (n > 1) want(lastDir_, Level::Preview, true);
    if (n > 2) want(-lastDir_, Level::Preview, true);
    if (n > 1) want(lastDir_, Level::Full, true);
    if (n > 2) want(-lastDir_, Level::Full, true);
    decoder_.setQueue(std::move(reqs));

    // 网络盘：解码只做前后一两张（占显存），文件字节沿翻页方向多读几张（只占内存），翻到时不用再等网络。
    std::vector<std::wstring> pre;
    if (network_) {
        for (long off : {1L, 2L, 3L, 4L, 5L, -1L}) {
            long d = off * lastDir_;
            if (d >= n || -d >= n) continue;
            std::wstring p = files_.path(size_t(((long(cur_) + d) % n + n) % n));
            if (!failed_.count(p) && std::find(pre.begin(), pre.end(), p) == pre.end()) pre.push_back(p);
        }
    }
    decoder_.setPrefetch(std::move(pre));
}

void App::onDecoded(DecodeResult* raw) {
    std::unique_ptr<DecodeResult> r(raw);
    if (r->infoOnly) {  // 首图显示之后补来的直方图/EXIF
        if (r->info) {
            if (info_.size() > 2000) info_.clear();
            info_[r->path] = r->info;
            if (infoOpen_ && r->path == shown_.path) invalidate();
        }
        return;
    }
    const wchar_t* lv = r->level == Level::Full ? L"full" : L"preview";
    bool isCurrent = r->path == currentPath();

    if (FAILED(r->hr)) {
        trace(L"decode FAILED 0x%08lX %ls", static_cast<unsigned long>(r->hr), r->path.c_str());
        failed_[r->path] = r->hr;
        if (isCurrent) {
            syncShown();
            pauseThumbsForCurrent();
            invalidate();
        }
        return;
    }
    if (!renderer_.ready()) return;

    double t0 = nowMs();
    ComPtr<ID2D1Bitmap1> bmp;
    HRESULT hr;
    if (r->texture) {
        if (r->deviceGen != renderer_.deviceGen()) {  // 设备重建前建的纹理，作废重排
            planDecodes();
            return;
        }
        hr = renderer_.wrapTexture(r->texture.Get(), r->opaque, &bmp);
    } else {
        hr = renderer_.createBitmap(r->w, r->h, r->stride, r->pixels.get(), r->opaque, &bmp);
    }
    if (FAILED(hr)) {
        trace(L"upload FAILED 0x%08lX %ls (%ls)", static_cast<unsigned long>(hr), r->path.c_str(), lv);
        if (r->level == Level::Preview || !cache_.contains({r->path, Level::Preview})) failed_[r->path] = hr;
        if (isCurrent) {
            syncShown();
            invalidate();
        }
        return;
    }
    trace(L"%ls %ux%u decode %.1f ms (file %ls %.0f ms), upload %.1f ms (%ls), ui %.1f ms  %ls", lv, r->w, r->h,
          r->ms, r->readHow, r->readMs, r->texture ? r->uploadMs : nowMs() - t0, r->texture ? L"worker" : L"ui",
          nowMs() - t0, r->path.c_str());

    imageSize_[r->path] = {r->imageW, r->imageH};
    if (r->info) {
        if (info_.size() > 2000) info_.clear();
        info_[r->path] = r->info;
    }
    if (!r->animTex.empty() || !r->animPixels.empty()) {
        auto a = std::make_shared<Anim>();
        a->delays = r->animDelays;
        size_t n = std::max(r->animTex.size(), r->animPixels.size());
        for (size_t i = 0; i < n; ++i) {
            ComPtr<ID2D1Bitmap1> fb;
            HRESULT fh = i < r->animTex.size()
                             ? renderer_.wrapTexture(r->animTex[i].Get(), false, &fb)
                             : renderer_.createBitmap(r->w, r->h, r->stride, r->animPixels[i].get(), false, &fb);
            if (FAILED(fh)) break;
            a->frames.push_back(fb);
        }
        if (a->frames.size() > 1) {
            std::wstring cur = currentPath();
            if (anims_.size() >= 4)  // 只留少数几张，别的回头再解
                for (auto it = anims_.begin(); it != anims_.end();)
                    it = it->first == cur ? std::next(it) : anims_.erase(it);
            anims_[r->path] = a;
            trace(L"gif %ls: %zu frames", r->path.c_str(), a->frames.size());
            if (r->path == shown_.path) restartAnim();
        }
    }
    std::wstring cur = currentPath();
    cache_.put({r->path, r->level}, bmp, size_t(r->w) * r->h * 4, [&](const CacheKey& k) { return k.path == cur; });
    if (isCurrent) {
        syncShown();
        if (r->level == Level::Full) pauseThumbsForCurrent();  // 当前图原图到了：缩略图恢复
        invalidate();
    }
}

// 把缓存里当前图的最佳位图同步到 shown_；切到新图时重置视图。
void App::restartAnim() {
    KillTimer(hwnd_, kTimerAnim);
    auto it = anims_.find(shown_.path);
    if (it == anims_.end()) return;
    it->second->index = 0;
    SetTimer(hwnd_, kTimerAnim, it->second->delays.empty() ? 100 : it->second->delays[0], nullptr);
}

void App::syncShown() {
    if (files_.empty()) return;
    std::wstring path = currentPath();

    auto f = failed_.find(path);
    if (f != failed_.end()) {
        shown_ = Shown{path, nullptr, nullptr, f->second};
        return;
    }
    ComPtr<ID2D1Bitmap1> preview, full;
    if (auto* b = cache_.get({path, Level::Preview})) preview = *b;
    if (auto* b = cache_.get({path, Level::Full})) full = *b;
    if (!preview && !full) return;  // 还没解码好：继续显示上一张

    if (shown_.path != path || FAILED(shown_.error)) {
        auto sz = imageSize_[path];
        shown_ = Shown{path, preview, full, S_OK};
        zooming_ = false;
        zoomVel_ = 0;
        view_.reset({float(sz.first), float(sz.second)}, viewportSize());
        restartAnim();
        if (!openAnimated_) {
            openAnimated_ = true;
            startTrans(Trans::Open);
        } else if (!transPendingPath_.empty() && path == transPendingPath_) {
            transFrom_ = transPendingRect_;
            startTrans(Trans::FromThumb);
        }
        transPendingPath_.clear();
        if (navStart_ > 0) {
            trace(L"switch to %ls in %.1f ms (%ls)", files_.name(cur_).c_str(), nowMs() - navStart_,
                  full ? L"full" : L"preview");
            navStart_ = 0;
        }
    } else {
        if (preview) shown_.preview = preview;
        if (full) shown_.full = full;
    }
}

void App::recoverDevice() {
    trace(L"device lost, recreating");
    cache_.clear();
    shown_ = Shown{};
    brush_.Reset();
    for (auto& d : toolbarSvg_) d.Reset();
    thumbs_.clear();
    thumbAsked_.clear();
    anims_.clear();
    checkerBrush_.Reset();
    svgDoc_.Reset();
    svgDocPath_.clear();
    svgSharp_.Reset();
    svgSharpValid_ = false;
    blurFx_.Reset();
    stroke_.Reset();
    decoder_.setDevice(nullptr, 0);
    renderer_.release();
    SizeF vp = viewportSize();
    if (FAILED(renderer_.init(hwnd_, UINT(vp.w), UINT(vp.h)))) {
        MessageBoxW(hwnd_, L"显卡设备丢失且无法恢复", kAppName, MB_ICONERROR);
        PostMessageW(hwnd_, WM_CLOSE, 0, 0);
        return;
    }
    decoder_.setDevice(renderer_.d3d(), renderer_.deviceGen());
    planDecodes();
    invalidate();
}

// ============================================================================
// 绘制
// ============================================================================

void App::ensureResources() {
    auto* dc = renderer_.dc();
    if (!brush_) {
        dc->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), &brush_);
        if (SUCCEEDED(dc->CreateEffect(CLSID_D2D1GaussianBlur, &blurFx_))) {
            blurFx_->SetValue(D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, D2D1_BORDER_MODE_HARD);
            blurFx_->SetValue(D2D1_GAUSSIANBLUR_PROP_OPTIMIZATION, UINT32(0));  // D2D1_GAUSSIANBLUR_OPTIMIZATION_SPEED（mingw 头文件缺）
        }
        ComPtr<ID2D1DeviceContext5> dc5;
        if (SUCCEEDED(dc->QueryInterface(IID_PPV_ARGS(&dc5)))) {  // Win10 1703+；更老的系统退回 MDL2 字形
            const int ids[BtnCount] = {IDR_SVG_CARET_LEFT, IDR_SVG_CARET_RIGHT, IDR_SVG_ROTATE_CCW,
                                       IDR_SVG_FIT,        IDR_SVG_ROTATE_CW,   IDR_SVG_INFO,
                                       IDR_SVG_TRASH};
            for (int i = 0; i < BtnCount; ++i)
                toolbarSvg_[i] = loadSvg(dc5.Get(), resourceText(ids[i]), i == BtnDelete ? kDeleteRedHex : "#FFFFFF");
        }
        ComPtr<ID2D1Factory> f;
        dc->GetFactory(&f);
        f->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                                         D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND),
                             nullptr, 0, &stroke_);
    }
    if (textDpi_ == dpi_) return;
    textDpi_ = dpi_;
    float k = dpiScale();
    auto* dw = renderer_.dwrite();
    auto make = [&](float size, DWRITE_FONT_WEIGHT weight, ComPtr<IDWriteTextFormat>& out) {
        out.Reset();
        dw->CreateTextFormat(L"Segoe UI", nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                             size * k, L"zh-CN", &out);
    };
    make(14, DWRITE_FONT_WEIGHT_NORMAL, infoFont_);
    make(14, DWRITE_FONT_WEIGHT_SEMI_BOLD, labelFont_);
    make(18, DWRITE_FONT_WEIGHT_NORMAL, messageFont_);
    make(13, DWRITE_FONT_WEIGHT_NORMAL, panelFont_);
    make(15, DWRITE_FONT_WEIGHT_SEMI_BOLD, panelTitleFont_);
    if (panelTitleFont_) {
        panelTitleFont_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        DWRITE_TRIMMING trim = {DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        ComPtr<IDWriteInlineObject> ellipsis;
        dw->CreateEllipsisTrimmingSign(panelTitleFont_.Get(), &ellipsis);
        panelTitleFont_->SetTrimming(&trim, ellipsis.Get());
    }
    iconFont_.Reset();
    dw->CreateTextFormat(L"Segoe MDL2 Assets", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                         DWRITE_FONT_STRETCH_NORMAL, 16 * k, L"zh-CN", &iconFont_);
    captionFont_.Reset();
    dw->CreateTextFormat(L"Segoe MDL2 Assets", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                         DWRITE_FONT_STRETCH_NORMAL, 10 * k, L"zh-CN", &captionFont_);
    if (infoFont_) {  // 文件名过长时省略号截断，不换行
        infoFont_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        DWRITE_TRIMMING trim = {DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        ComPtr<IDWriteInlineObject> ellipsis;
        dw->CreateEllipsisTrimmingSign(infoFont_.Get(), &ellipsis);
        infoFont_->SetTrimming(&trim, ellipsis.Get());
    }
    for (auto* f : {labelFont_.Get(), messageFont_.Get(), iconFont_.Get(), captionFont_.Get()}) {
        if (!f) continue;
        f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }
}

void App::drawScene(ID2D1DeviceContext* dc, bool hasImage) {
    if (backdrop_ != 0 && hasImage && !FAILED(shown_.error) && shownHasAlpha()) {  // 透明图：整个窗口换成选的背景
        dc->Clear(D2D1::ColorF(0, 0, 0, 0));
        SizeF c = clientSize();
        drawBackdrop(dc, D2D1::RectF(0, 0, c.w, c.h), windowed_ ? 1.0f : transBgAlpha_);
    } else if (windowed_) {  // 窗口模式：Win10 深色主题的应用背景
        dc->Clear(D2D1::ColorF(0.125f, 0.125f, 0.125f, 1.0f));
    } else {
        dc->Clear(D2D1::ColorF(0.03f, 0.03f, 0.03f, (opaque_ ? 1.0f : 0.86f) * transBgAlpha_));
    }
    if (FAILED(shown_.error)) {
        wchar_t code[32];
        swprintf(code, 32, L"0x%08lX", static_cast<unsigned long>(shown_.error));
        size_t slash = shown_.path.find_last_of(L'\\');
        drawCenteredMessage(dc, L"无法打开 " + shown_.path.substr(slash + 1) + L"\n" + code);
    } else if (hasImage) {
        drawImage(dc);
    } else if (files_.empty()) {
        drawCenteredMessage(dc, L"把图片拖到这里，或按 Ctrl+O 打开");
    }
}

void App::render() {
    if (!renderer_.ready()) return;
    ensureResources();
    stepZoom();
    auto* dc = renderer_.dc();
    bool hasImage = shown_.preview || shown_.full;
    bool fading = stepFade();
    bool transAnim = transState(transExtra_, transImgAlpha_, transBgAlpha_);
    updateSvgSharp();  // 要在录制画面之前：它会临时切换绘制目标
    bool overlays = !files_.empty() && (bottomAlpha_ > 0 || topAlpha_ > 0 || infoOpen_);

    ComPtr<ID2D1CommandList> scene;
    if (overlays && blurFx_ && SUCCEEDED(dc->CreateCommandList(&scene))) {
        dc->SetTarget(scene.Get());
        dc->BeginDraw();
        dc->SetTransform(D2D1::Matrix3x2F::Identity());
        drawScene(dc, hasImage);
        HRESULT hr = dc->EndDraw();
        dc->SetTarget(renderer_.target());
        if (SUCCEEDED(hr) && SUCCEEDED(scene->Close())) {
            blurFx_->SetInput(0, scene.Get());
            blurFx_->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, 28.0f * dpiScale());
        } else {
            scene.Reset();
        }
    }

    renderer_.begin();
    if (scene) {
        dc->Clear(D2D1::ColorF(0, 0, 0, 0));
        dc->DrawImage(scene.Get());
    } else {
        drawScene(dc, hasImage);
    }
    if (!files_.empty()) {
        if (infoOpen_) drawInfoPanel(dc);
        drawChrome(dc);
    }
    if (!toastText_.empty()) {  // 提示：0.15 秒淡入，停 1 秒，0.4 秒淡出
        float t = float(nowMs() - toastStart_);
        float a = t < 150 ? t / 150 : t < 1150 ? 1.0f : 1.0f - (t - 1150) / 400;
        if (a <= 0) {
            toastText_.clear();
        } else if (labelFont_) {
            float k = dpiScale();
            ComPtr<IDWriteTextLayout> l;
            if (SUCCEEDED(renderer_.dwrite()->CreateTextLayout(toastText_.c_str(), UINT32(toastText_.size()),
                                                               labelFont_.Get(), 600 * k, 40 * k, &l))) {
                l->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
                l->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
                DWRITE_TEXT_METRICS m;
                l->GetMetrics(&m);
                float pw = m.width + 32 * k, ph = m.height + 16 * k;
                float x = std::round((clientSize().w - pw) / 2), y = std::round(56 * k);
                dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                                     D2D1::IdentityMatrix(), a),
                              nullptr);
                brush_->SetColor(D2D1::ColorF(0.10f, 0.10f, 0.11f, 0.82f));
                dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x, y, x + pw, y + ph), ph / 2, ph / 2),
                                         brush_.Get());
                brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.95f));
                dc->DrawTextLayout({x + 16 * k, y + 8 * k}, l.Get(), brush_.Get());
                dc->PopLayer();
            }
        }
    }
    if (blurFx_) blurFx_->SetInput(0, nullptr);

    if (!renderer_.endAndPresent()) {
        recoverDevice();
        return;
    }
    if (zooming_ || fading || transAnim || !toastText_.empty()) invalidate();
    refreshCursorIfInside();
    if (!firstFrameLogged_ && hasImage) {
        firstFrameLogged_ = true;
        trace(L"FIRST IMAGE FRAME presented at %.1f ms since process start", msSinceProcessStart());
    }
}

// 毛玻璃底：模糊后的画面 + 半透明深色 + 一圈极淡的亮边（Win10 Acrylic 的做法）。
void App::drawGlass(ID2D1DeviceContext* dc, D2D1_RECT_F r, float tint, float radius) {
    ComPtr<ID2D1Image> in;
    if (blurFx_) blurFx_->GetInput(0, &in);
    D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(r, radius, radius);
    if (in) {
        if (radius > 0) {
            ComPtr<ID2D1Factory> f;
            dc->GetFactory(&f);
            ComPtr<ID2D1RoundedRectangleGeometry> g;
            f->CreateRoundedRectangleGeometry(rr, &g);
            dc->PushLayer(D2D1::LayerParameters1(r, g.Get()), nullptr);
            dc->DrawImage(blurFx_.Get());
            dc->PopLayer();
        } else {
            dc->PushAxisAlignedClip(r, D2D1_ANTIALIAS_MODE_ALIASED);
            dc->DrawImage(blurFx_.Get());
            dc->PopAxisAlignedClip();
        }
        brush_->SetColor(D2D1::ColorF(0.06f, 0.06f, 0.06f, tint));
    } else {
        brush_->SetColor(D2D1::ColorF(0.17f, 0.17f, 0.17f, 0.85f));
    }
    dc->FillRoundedRectangle(rr, brush_.Get());
    brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.10f));
    float t = std::max(1.0f, std::floor(dpiScale()));
    dc->DrawRoundedRectangle(
        D2D1::RoundedRect(D2D1::RectF(r.left + t / 2, r.top + t / 2, r.right - t / 2, r.bottom - t / 2),
                          std::max(0.0f, radius - t / 2), std::max(0.0f, radius - t / 2)),
        brush_.Get(), t);
}

void App::startTrans(Trans t) {
    trans_ = t;
    transStart_ = nowMs();
    invalidate();
}

bool App::transState(D2D1_MATRIX_3X2_F& extra, float& imgAlpha, float& bgAlpha) {
    extra = D2D1::Matrix3x2F::Identity();
    imgAlpha = bgAlpha = 1.0f;
    if (trans_ == Trans::None) return false;
    float dur = trans_ == Trans::Close ? 160.0f : trans_ == Trans::Open ? 220.0f : 260.0f;
    float t = std::clamp(float(nowMs() - transStart_) / dur, 0.0f, 1.0f);
    float e = 1.0f - std::pow(1.0f - t, 3.0f);  // ease-out cubic：起步快、收尾柔
    RectF d = view_.displayRect();
    D2D1_POINT_2F dc{(d.left + d.right) / 2, (d.top + d.bottom) / 2};
    auto about = [&](float sc, D2D1_POINT_2F to) {  // 以图像中心为原点缩放 sc，再把中心移到 to
        return D2D1::Matrix3x2F::Translation(-dc.x, -dc.y) * D2D1::Matrix3x2F::Scale(sc, sc) *
               D2D1::Matrix3x2F::Translation(to.x, to.y);
    };
    switch (trans_) {
        case Trans::Open:
            extra = about(0.90f + 0.10f * e, dc);
            imgAlpha = e;
            // 背景在图出来前就已经压暗显示了，这里只动图像，避免背景先闪一下
            break;
        case Trans::Close:
            extra = about(1.0f - 0.08f * e, dc);
            imgAlpha = 1.0f - e;
            bgAlpha = 1.0f - e;
            break;
        case Trans::FromThumb: {
            float dw = std::max(1.0f, d.right - d.left), dh = std::max(1.0f, d.bottom - d.top);
            float tw = transFrom_.right - transFrom_.left, th = transFrom_.bottom - transFrom_.top;
            float s0 = std::sqrt((tw * th) / (dw * dh));  // 起点面积和缩略图相当
            D2D1_POINT_2F c0{(transFrom_.left + transFrom_.right) / 2, (transFrom_.top + transFrom_.bottom) / 2};
            extra = about(s0 + (1.0f - s0) * e, {c0.x + (dc.x - c0.x) * e, c0.y + (dc.y - c0.y) * e});
            imgAlpha = 0.35f + 0.65f * e;
            break;
        }
        default: break;
    }
    if (t >= 1.0f) {
        Trans done = trans_;
        trans_ = Trans::None;
        if (done == Trans::Close) {
            closing_ = true;
            PostMessageW(hwnd_, WM_CLOSE, 0, 0);
        }
        return false;
    }
    return true;
}

void App::drawImage(ID2D1DeviceContext* dc) {
    SizeF img = view_.image();
    float s = view_.scale();
    // 预览像素够用（不需要放大）就画预览：比画全尺寸原图再缩小省 GPU。
    ID2D1Bitmap1* bmp = shown_.full.Get();
    if (shown_.preview && (!bmp || float(shown_.preview->GetPixelSize().width) + 0.5f >= img.w * s))
        bmp = shown_.preview.Get();
    if (auto a = anims_.find(shown_.path); a != anims_.end() && !a->second->frames.empty())
        bmp = a->second->frames[a->second->index % a->second->frames.size()].Get();  // GIF：当前帧
    float pixelZoom = img.w * s / float(bmp->GetPixelSize().width);
    bool svg = isSvgPath(shown_.path);
    // 放大到 4 倍以上切最近邻，方便看像素；其余用高质量三次插值。SVG 不看像素：一直平滑，停下后换成矢量清晰层。
    auto interp = pixelZoom >= 4.0f && !svg ? D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR
                                            : D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC;
    D2D1_MATRIX_3X2_F m = imageMatrix();
    D2D1_RECT_F dst = D2D1::RectF(0, 0, img.w, img.h);
    auto drawRaster = [&] {
        dc->SetTransform(m * transExtra_);
        dc->DrawBitmap(bmp, &dst, transImgAlpha_, interp, nullptr, nullptr);
        dc->SetTransform(D2D1::Matrix3x2F::Identity());
    };

    // 清晰层可用：同一张图、无过渡、缩放和旋转都没变（只差平移）
    const D2D1_MATRIX_3X2_F& q = svgSharpM_;
    auto same = [](float a, float b) { return std::fabs(a - b) <= 1e-4f * std::max(1.0f, std::fabs(b)); };
    if (svg && svgSharpValid_ && svgSharp_ && svgSharpPath_ == shown_.path && trans_ == Trans::None &&
        same(m._11, q._11) && same(m._12, q._12) && same(m._21, q._21) && same(m._22, q._22)) {
        float dx = std::round(m._31 - q._31), dy = std::round(m._32 - q._32);
        D2D1_SIZE_F ss = svgSharp_->GetSize();
        D2D1_RECT_F sr = D2D1::RectF(dx, dy, dx + ss.width, dy + ss.height);
        if (dx != 0 || dy != 0) {  // 拖动中：清晰层外新露出的条带先用位图补上
            SizeF cs = clientSize();
            const D2D1_RECT_F strips[4] = {
                D2D1::RectF(0, 0, cs.w, std::max(0.0f, sr.top)),
                D2D1::RectF(0, std::min(cs.h, sr.bottom), cs.w, cs.h),
                D2D1::RectF(0, std::max(0.0f, sr.top), std::max(0.0f, sr.left), std::min(cs.h, sr.bottom)),
                D2D1::RectF(std::min(cs.w, sr.right), std::max(0.0f, sr.top), cs.w, std::min(cs.h, sr.bottom)),
            };
            for (const auto& r : strips) {
                if (r.right <= r.left || r.bottom <= r.top) continue;
                dc->PushAxisAlignedClip(r, D2D1_ANTIALIAS_MODE_ALIASED);
                drawRaster();
                dc->PopAxisAlignedClip();
            }
        }
        dc->DrawBitmap(svgSharp_.Get(), &sr, transImgAlpha_, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR, nullptr, nullptr);
        return;
    }
    drawRaster();
}

D2D1_MATRIX_3X2_F App::imageMatrix() const {
    SizeF img = view_.image();
    float s = view_.scale();
    PointF c = view_.center();
    return D2D1::Matrix3x2F::Translation(-img.w / 2, -img.h / 2) *
           D2D1::Matrix3x2F::Rotation(90.0f * float(view_.turns())) * D2D1::Matrix3x2F::Scale(s, s) *
           D2D1::Matrix3x2F::Translation(c.x, c.y);
}

bool App::ensureSvgDoc() {
    if (svgDocPath_ == shown_.path) return svgDoc_ != nullptr;
    svgDoc_.Reset();
    svgDocPath_ = shown_.path;
    ComPtr<ID2D1DeviceContext5> dc5;
    if (FAILED(renderer_.dc()->QueryInterface(IID_PPV_ARGS(&dc5)))) return false;
    double t0 = nowMs();
    HANDLE h = CreateFileW(shown_.path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    std::vector<uint8_t> data;
    bool ok = GetFileSizeEx(h, &sz) && sz.QuadPart > 0 && sz.QuadPart < (LONGLONG(256) << 20);
    if (ok) {
        data.resize(size_t(sz.QuadPart));
        DWORD got = 0;
        ok = ReadFile(h, data.data(), DWORD(data.size()), &got, nullptr) && got == data.size();
    }
    CloseHandle(h);
    if (!ok) return false;
    HRESULT hr = loadSvgImage(dc5.Get(), data.data(), data.size(), svgDoc_, svgSize_);
    if (FAILED(hr)) svgDoc_.Reset();
    trace(L"svg vector doc %ls in %.1f ms (0x%08lX)", shown_.path.c_str(), nowMs() - t0, static_cast<unsigned long>(hr));
    return svgDoc_ != nullptr;
}

void App::updateSvgSharp() {
    bool hasImage = shown_.preview || shown_.full;
    // 位图像素已经够用（没放大）就不需要矢量；动起来时先用位图，停下再画
    if (!hasImage || FAILED(shown_.error) || !isSvgPath(shown_.path) || view_.scale() <= 1.01f) {
        svgSharpValid_ = false;
        if (!isSvgPath(shown_.path)) {  // 换到别的格式：释放显存和文档
            svgSharp_.Reset();
            svgDoc_.Reset();
            svgDocPath_.clear();
        }
        return;
    }
    if (zooming_ || dragging_ || trans_ != Trans::None) return;
    D2D1_MATRIX_3X2_F m = imageMatrix();
    SizeF cs = clientSize();
    UINT w = UINT(std::max(1.0f, cs.w)), h = UINT(std::max(1.0f, cs.h));
    if (svgSharpValid_ && svgSharpPath_ == shown_.path && memcmp(&m, &svgSharpM_, sizeof(m)) == 0 && svgSharp_ &&
        svgSharp_->GetPixelSize().width == w && svgSharp_->GetPixelSize().height == h)
        return;
    svgSharpValid_ = false;
    if (!ensureSvgDoc()) return;
    auto* dc = renderer_.dc();
    ComPtr<ID2D1DeviceContext5> dc5;
    if (FAILED(dc->QueryInterface(IID_PPV_ARGS(&dc5)))) return;
    if (!svgSharp_ || svgSharp_->GetPixelSize().width != w || svgSharp_->GetPixelSize().height != h) {
        svgSharp_.Reset();
        auto props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
                                             D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (FAILED(dc->CreateBitmap(D2D1::SizeU(w, h), nullptr, 0, props, &svgSharp_))) return;
    }
    double t0 = nowMs();
    SizeF img = view_.image();
    dc->SetTarget(svgSharp_.Get());
    dc->BeginDraw();
    dc->Clear(D2D1::ColorF(0, 0, 0, 0));
    dc->SetTransform(m);
    dc->PushAxisAlignedClip(D2D1::RectF(0, 0, img.w, img.h), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);  // 不画出图像框外
    dc->SetTransform(D2D1::Matrix3x2F::Scale(img.w / svgSize_.width, img.h / svgSize_.height) * m);
    dc5->DrawSvgDocument(svgDoc_.Get());
    dc->PopAxisAlignedClip();
    dc->SetTransform(D2D1::Matrix3x2F::Identity());
    HRESULT hr = dc->EndDraw();
    dc->SetTarget(renderer_.target());
    if (FAILED(hr)) {
        trace(L"svg sharp layer FAILED 0x%08lX", static_cast<unsigned long>(hr));
        return;
    }
    svgSharpValid_ = true;
    svgSharpPath_ = shown_.path;
    svgSharpM_ = m;
    trace(L"svg sharp layer %ux%u at %.0f%% (svg %.0fx%.0f, image %.0fx%.0f, m %.3f %.3f / %.1f %.1f) in %.1f ms", w, h,
          view_.scale() * 100, svgSize_.width, svgSize_.height, img.w, img.h, m._11, m._12, m._31, m._32,
          nowMs() - t0);
}

bool App::shownHasAlpha() const {
    ID2D1Bitmap1* b = shown_.full ? shown_.full.Get() : shown_.preview.Get();
    return b && b->GetPixelFormat().alphaMode != D2D1_ALPHA_MODE_IGNORE;
}

// 透明图的整窗背景：灰底 #808080、白底、或棋盘格（白 #FFFFFF / 浅灰 #CCCCCC，8 像素一格，按屏幕像素对齐，不随缩放变）
void App::drawBackdrop(ID2D1DeviceContext* dc, D2D1_RECT_F r, float alpha) {
    if (backdrop_ == 3) {
        if (!checkerBrush_) {  // 2×2 格的小位图平铺
            UINT c = UINT(std::round(8 * dpiScale())), n = c * 2;
            std::vector<uint32_t> px(size_t(n) * n);
            for (UINT y = 0; y < n; ++y)
                for (UINT x = 0; x < n; ++x) px[size_t(y) * n + x] = ((x / c + y / c) & 1) ? 0xFFCCCCCCu : 0xFFFFFFFFu;
            ComPtr<ID2D1Bitmap1> tile;
            D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
                D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
            if (SUCCEEDED(dc->CreateBitmap(D2D1::SizeU(n, n), px.data(), n * 4, &bp, &tile)))
                dc->CreateBitmapBrush(tile.Get(),
                                      D2D1::BitmapBrushProperties1(D2D1_EXTEND_MODE_WRAP, D2D1_EXTEND_MODE_WRAP,
                                                                   D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR),
                                      &checkerBrush_);
        }
        if (checkerBrush_) {
            checkerBrush_->SetOpacity(alpha);
            dc->FillRectangle(r, checkerBrush_.Get());
            return;
        }
    }
    brush_->SetColor(backdrop_ == 2 ? D2D1::ColorF(0xFFFFFF, alpha) : D2D1::ColorF(0x808080, alpha));
    dc->FillRectangle(r, brush_.Get());
}

void App::showToast(const std::wstring& text) {
    toastText_ = text;
    toastStart_ = nowMs();
    invalidate();
}

void App::drawCenteredMessage(ID2D1DeviceContext* dc, const std::wstring& text) {
    if (!messageFont_) return;
    SizeF vp = viewportSize();
    brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.8f));
    dc->DrawTextW(text.c_str(), UINT32(text.size()), messageFont_.Get(), D2D1::RectF(0, 0, vp.w, vp.h),
                  brush_.Get());
}

namespace {
std::wstring fmtNum(const wchar_t* f, double v) {
    wchar_t b[64];
    swprintf(b, 64, f, v);
    return b;
}
std::wstring fileTimeText(const FILETIME& ft) {
    FILETIME local;
    SYSTEMTIME st;
    if (!FileTimeToLocalFileTime(&ft, &local) || !FileTimeToSystemTime(&local, &st)) return {};
    wchar_t b[64];
    swprintf(b, 64, L"%04u-%02u-%02u %02u:%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
    return b;
}
std::wstring bytesText(uint64_t n) {
    if (n >= (uint64_t(1) << 30)) return fmtNum(L"%.2f GB", double(n) / double(1 << 30));
    if (n >= (uint64_t(1) << 20)) return fmtNum(L"%.2f MB", double(n) / double(1 << 20));
    if (n >= 1024) return fmtNum(L"%.1f KB", double(n) / 1024.0);
    return std::to_wstring(n) + L" 字节";
}
}  // namespace

// 直方图（Lightroom 式）：R/G/B 三个通道先在一个透明图层里"相加"，两两重叠成黄/青/品红，三者重叠是浅灰；
// 再把这个图层正常叠到毛玻璃上。这样重叠处有上限、不会加成一片白，也不需要黑底，任何照片上颜色都一样。
// 曲线先做一次平滑，竖向四等分细网格线。没有单独的亮度层。
void App::drawHistogram(ID2D1DeviceContext* dc, const ImageInfo& in, D2D1_RECT_F r) {
    float sm[3][256];
    const float kern[5] = {1, 4, 6, 4, 1};  // 二项式平滑，去掉 JPEG 量化带来的锯齿
    float peak = 1;
    for (int c = 0; c < 3; ++c)
        for (int i = 0; i < 256; ++i) {
            float acc = 0, wsum = 0;
            for (int t = -2; t <= 2; ++t) {
                int j = i + t;
                if (j < 0 || j > 255) continue;
                acc += kern[t + 2] * float(in.hist[c][j]);
                wsum += kern[t + 2];
            }
            sm[c][i] = acc / wsum;
            if (i >= 2 && i <= 253) peak = std::max(peak, sm[c][i]);  // 两端截断尖峰不参与定高，顶到头即可
        }
    ComPtr<ID2D1Factory> f;
    dc->GetFactory(&f);
    float w = r.right - r.left, h = r.bottom - r.top;
    auto shape = [&](int c) {
        ComPtr<ID2D1PathGeometry> g;
        ComPtr<ID2D1GeometrySink> sink;
        if (FAILED(f->CreatePathGeometry(&g)) || FAILED(g->Open(&sink))) return g;
        sink->BeginFigure({r.left, r.bottom}, D2D1_FIGURE_BEGIN_FILLED);
        for (int i = 0; i < 256; ++i) {
            float v = std::min(1.0f, sm[c][i] / peak * 0.95f);
            sink->AddLine({r.left + float(i) * w / 255.0f, r.bottom - v * h});
        }
        sink->AddLine({r.right, r.bottom});
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        sink->Close();
        return g;
    };
    dc->PushAxisAlignedClip(r, D2D1_ANTIALIAS_MODE_ALIASED);
    float t = std::max(1.0f, std::floor(dpiScale()));
    brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.07f));
    for (int q = 1; q < 4; ++q) {
        float x = std::round(r.left + w * float(q) / 4.0f);
        dc->FillRectangle(D2D1::RectF(x, r.top, x + t, r.bottom), brush_.Get());
    }
    // 图层内容从全透明开始；在里面相加。每个通道是 55% 不透明的柔和原色：
    // 单独一个通道 = 半透明彩色；两个重叠 = 不透明的黄/青/品红；三个重叠 = 不透明浅灰 (≈0.67)。
    dc->PushLayer(D2D1::LayerParameters1(r), nullptr);
    dc->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_ADD);
    const D2D1_COLOR_F col[3] = {D2D1::ColorF(0.95f, 0.16f, 0.16f, 0.55f), D2D1::ColorF(0.16f, 0.90f, 0.20f, 0.55f),
                                 D2D1::ColorF(0.18f, 0.32f, 1.00f, 0.55f)};
    for (int c = 0; c < 3; ++c) {
        brush_->SetColor(col[c]);
        dc->FillGeometry(shape(c).Get(), brush_.Get());
    }
    dc->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
    dc->PopLayer();
    dc->PopAxisAlignedClip();
}

// 右上角浮动卡片：固定宽度，绑定窗口（全屏时不动，窗口模式随窗口），字号只跟 DPI，不随图缩放。
void App::drawInfoPanel(ID2D1DeviceContext* dc) {
    if (!panelFont_ || !panelTitleFont_) return;
    float k = dpiScale(), pw = panelWidth(), pad = 18 * k, margin = 12 * k;
    SizeF c = clientSize();
    float top = std::round(32 * k) + margin;  // 让出顶部一行
    float x0 = c.w - pw - margin;
    float bottom = drawInfoContent(dc, x0 + pad, top + pad, pw - 2 * pad, false) + pad;
    bottom = std::min(bottom, c.h - margin);
    panelRect_ = D2D1::RectF(x0, top, x0 + pw, bottom);
    drawGlass(dc, panelRect_, 0.36f, std::round(5 * k));  // 字多：叠色比工具条深一点，亮图上也看得清
    dc->PushAxisAlignedClip(panelRect_, D2D1_ANTIALIAS_MODE_ALIASED);
    drawInfoContent(dc, x0 + pad, top + pad, pw - 2 * pad, true);
    dc->PopAxisAlignedClip();
}

float App::drawInfoContent(ID2D1DeviceContext* dc, float x, float y, float w, bool draw) {
    float k = dpiScale();
    std::wstring path = shown_.path.empty() ? currentPath() : shown_.path;
    if (path.empty()) return y;
    auto* dw = renderer_.dwrite();
    auto text = [&](const std::wstring& t, IDWriteTextFormat* fmt, float tx, float tw, D2D1_COLOR_F color,
                    DWRITE_WORD_WRAPPING wrap = DWRITE_WORD_WRAPPING_WRAP) {
        ComPtr<IDWriteTextLayout> l;
        if (FAILED(dw->CreateTextLayout(t.c_str(), UINT32(t.size()), fmt, tw, 1000 * k, &l))) return 0.0f;
        l->SetWordWrapping(wrap);
        DWRITE_TEXT_METRICS m;
        l->GetMetrics(&m);
        if (draw) {
            brush_->SetColor(color);
            dc->DrawTextLayout({tx, y}, l.Get(), brush_.Get());
        }
        return m.height;
    };
    const D2D1_COLOR_F white = D2D1::ColorF(1, 1, 1, 0.95f), gray = D2D1::ColorF(1, 1, 1, 0.55f);

    size_t slash = path.find_last_of(L'\\');
    y += text(path.substr(slash + 1), panelTitleFont_.Get(), x, w, white) + 14 * k;

    auto it = info_.find(path);
    const ImageInfo* in = it == info_.end() ? nullptr : it->second.get();
    auto anim = anims_.find(path);
    if (anim != anims_.end() && anim->second->frames.size() > 1) {
        // 动图：不画直方图，改成"帧一览"——每帧一个小图排成网格，正在播的那帧加蓝框。
        // 帧多时增加列数、缩小每格，网格高度不超过窗口的 45%。
        const Anim& a = *anim->second;
        size_t n = a.frames.size();
        D2D1_SIZE_U fs = a.frames[0]->GetPixelSize();
        float aspect = fs.width ? float(fs.height) / float(fs.width) : 1.0f;
        float gap = std::round(4 * k), maxH = clientSize().h * 0.45f;
        size_t cols = 5;
        auto cellW = [&](size_t c) { return std::floor((w - gap * float(c - 1)) / float(c)); };
        auto gridH = [&](size_t c) {
            size_t rows = (n + c - 1) / c;
            return float(rows) * std::round(cellW(c) * aspect) + gap * float(rows - 1);
        };
        while (gridH(cols) > maxH && cols < 24) ++cols;
        float cw = cellW(cols), ch = std::round(cw * aspect), rad = std::round(3 * k);
        if (draw) {
            for (size_t i = 0; i < n; ++i) {
                float fx = x + float(i % cols) * (cw + gap), fy = y + float(i / cols) * (ch + gap);
                D2D1_RECT_F r = D2D1::RectF(fx, fy, fx + cw, fy + ch);
                if (backdrop_ != 0) {  // 和大图一致：选了背景才垫
                    D2D1_MATRIX_3X2_F old;
                    dc->GetTransform(&old);
                    drawBackdrop(dc, r, 1.0f);
                    dc->SetTransform(old);
                }
                dc->DrawBitmap(a.frames[i].Get(), &r, 1.0f, D2D1_INTERPOLATION_MODE_LINEAR, nullptr, nullptr);
                if (i == a.index % n) {
                    float t = std::round(2 * k);
                    brush_->SetColor(accentColor());
                    dc->DrawRoundedRectangle(
                        D2D1::RoundedRect(D2D1::RectF(r.left - t / 2, r.top - t / 2, r.right + t / 2, r.bottom + t / 2),
                                          rad + t / 2, rad + t / 2),
                        brush_.Get(), t);
                }
            }
        }
        y += gridH(cols) + 18 * k;
    } else {
        D2D1_RECT_F hr = D2D1::RectF(x, y, x + w, y + std::round(110 * k));
        if (draw) {
            brush_->SetColor(D2D1::ColorF(0, 0, 0, 0.16f));  // 只压暗一点点，仍是毛玻璃
            float hrad = std::round(4 * k);
            dc->FillRoundedRectangle(D2D1::RoundedRect(hr, hrad, hrad), brush_.Get());
            if (in && in->hasHist) drawHistogram(dc, *in, hr);
        }
        y = hr.bottom + 18 * k;
    }

    float lw = 76 * k;
    auto row = [&](const wchar_t* label, const std::wstring& value,
                   DWRITE_WORD_WRAPPING wrap = DWRITE_WORD_WRAPPING_WRAP) {
        if (value.empty()) return;
        float h1 = text(label, panelFont_.Get(), x, lw, gray);
        float h2 = text(value, panelFont_.Get(), x + lw, w - lw, white, wrap);
        y += std::max(h1, h2) + 7 * k;
    };
    auto rule = [&]() {
        y += 4 * k;
        if (draw) {
            brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.14f));
            dc->FillRectangle(D2D1::RectF(x, y, x + w, y + std::max(1.0f, std::floor(k))), brush_.Get());
        }
        y += 11 * k;
    };

    auto sz = imageSize_.find(path);
    if (sz != imageSize_.end() && sz->second.first) {
        double mp = double(sz->second.first) * sz->second.second / 1e6;
        row(L"尺寸", std::to_wstring(sz->second.first) + L" × " + std::to_wstring(sz->second.second) +
                         fmtNum(L"（%.1f MP）", mp));
    }
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa)) {
        row(L"大小", bytesText((uint64_t(fa.nFileSizeHigh) << 32) | fa.nFileSizeLow));
        if (in) {
            std::wstring fmt = in->format;
            if (in->frames > 1) {
                fmt += L" 动画，" + std::to_wstring(in->frames) + L" 帧";
                if (in->fileFrames > in->frames)
                    fmt += L"（文件里 " + std::to_wstring(in->fileFrames) + L" 帧，相同的已合并）";
            }
            row(L"格式", fmt);
        }
        if (anim != anims_.end() && anim->second->frames.size() > 1) {  // 播一遍的时长
            double total = 0;
            for (UINT d : anim->second->delays) total += d;
            row(L"时长", fmtNum(L"%.2f 秒（循环）", total / 1000.0));
        }
        row(L"修改时间", fileTimeText(fa.ftLastWriteTime));
    } else if (in) {
        row(L"格式", in->format);
    }

    if (in && (!in->camera.empty() || in->fnumber > 0 || in->exposure > 0 || in->iso)) {
        rule();
        row(L"拍摄时间", in->dateTaken);
        row(L"相机", in->camera);
        row(L"镜头", in->lens);
        if (in->fnumber > 0) row(L"光圈", fmtNum(L"f/%.3g", in->fnumber));
        if (in->exposure > 0)
            row(L"快门", in->exposure >= 0.3 ? fmtNum(L"%.3g 秒", in->exposure)
                                            : L"1/" + std::to_wstring(std::lround(1.0 / in->exposure)) + L" 秒");
        if (in->iso) row(L"ISO", std::to_wstring(in->iso));
        if (in->focal > 0) row(L"焦距", fmtNum(L"%.3g mm", in->focal));
        if (in->hasBias)
            row(L"曝光补偿", std::fabs(in->bias) < 0.05 ? std::wstring(L"0 EV") : fmtNum(L"%+.1f EV", in->bias));
    }
    rule();
    row(L"路径", path, DWRITE_WORD_WRAPPING(4) /* CHARACTER：长路径任意位置折行 */);
    return y - 7 * k;
}

void App::layoutToolbar(D2D1_RECT_F& bar, D2D1_RECT_F (&btn)[BtnCount]) const {
    float k = dpiScale();
    float bw = std::round(48 * k), bh = std::round(40 * k);
    float w = float(BtnCount) * bw, h = bh;
    SizeF vp = viewportSize();
    // 工具条放在胶片条上方，并让出缩略图放大（Dock 效果，最多高出约 0.65 格）的空间，放大时不会被挡住
    float x0 = std::floor((vp.w - w) / 2), y0 = std::floor(vp.h - filmBarH() - 0.65f * filmCell() - h - 8 * k);
    bar = {x0, y0, x0 + w, y0 + h};
    for (int i = 0; i < BtnCount; ++i) {
        float x = x0 + float(i) * bw;
        btn[i] = {x, y0, x + bw, y0 + bh};
    }
}

void App::drawChrome(ID2D1DeviceContext* dc) {
    float k = dpiScale();
    SizeF vp = viewportSize();

    // 顶部一行（贴屏幕顶边，像标题栏）：左边 文件名 · 序号 · 尺寸 · 缩放，右边全屏时的窗口按钮
    float barH = std::round(32 * k);
    auto fadeLayer = [&](float a) {
        dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                             D2D1::IdentityMatrix(), a),
                      nullptr);
    };
    bool drawTop = topAlpha_ > 0.001f;
    if (drawTop) fadeLayer(topAlpha_);
    if (drawTop && !shown_.path.empty()) {
        drawGlass(dc, D2D1::RectF(-2, -2, clientSize().w + 2, barH));  // 左/上/右边框画到屏外，只留底边亮线
        std::wstring info = files_.name(cur_) + L"    " + std::to_wstring(cur_ + 1) + L" / " +
                            std::to_wstring(files_.size());
        if (shown_.preview || shown_.full) {
            SizeF img = view_.image();
            info += L"    " + std::to_wstring(int(img.w)) + L" × " + std::to_wstring(int(img.h)) + L"    " +
                    std::to_wstring(int(std::lround(view_.scale() * 100))) + L"%";
        }
        ComPtr<IDWriteTextLayout> layout;
        if (infoFont_ && SUCCEEDED(renderer_.dwrite()->CreateTextLayout(info.c_str(), UINT32(info.size()),
                                                                        infoFont_.Get(), vp.w * 0.7f, barH, &layout))) {
            DWRITE_TEXT_METRICS tm;
            layout->GetMetrics(&tm);
            brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.92f));
            dc->DrawTextLayout(D2D1::Point2F(14 * k, std::round((barH - tm.height) / 2)), layout.Get(), brush_.Get());
        }
    }

    if (drawTop) dc->PopLayer();  // 顶部一行（左边信息）画完

    if (bottomAlpha_ > 0.001f) {
        fadeLayer(bottomAlpha_);
        drawFilmstrip(dc);
        drawToolbar(dc);
        dc->PopLayer();
    }

    // 全屏时右上角的窗口按钮（Win10 标题栏尺寸 46×32，关闭键悬停变红）
    D2D1_RECT_F cap[3];
    bool capOn = drawTop && layoutCaption(cap);
    if (capOn) fadeLayer(topAlpha_);
    if (capOn) {
        const wchar_t glyphs[3] = {kGlyphCapMin, kGlyphCapRestore, kGlyphCapClose};
        for (int i = 0; i < 3; ++i) {
            Button b = Button(BtnCapMin + i);
            bool isClose = b == BtnCapClose;
            if (hover_ == b) {
                bool down = pressed_ == b;
                if (isClose)
                    brush_->SetColor(down ? D2D1::ColorF(0xF1707A) : D2D1::ColorF(0xE81123));
                else
                    brush_->SetColor(D2D1::ColorF(1, 1, 1, down ? 0.20f : 0.10f));
                dc->FillRectangle(cap[i], brush_.Get());
            }
            brush_->SetColor(D2D1::ColorF(1, 1, 1, 1));
            if (captionFont_) dc->DrawTextW(&glyphs[i], 1, captionFont_.Get(), cap[i], brush_.Get());
        }
    }
    if (capOn) dc->PopLayer();
}

void App::drawToolbar(ID2D1DeviceContext* dc) {
    float k = dpiScale();
    // 底部工具条
    D2D1_RECT_F bar, btn[BtnCount];
    layoutToolbar(bar, btn);
    float rad = std::round(5 * k);
    drawGlass(dc, bar, 0.24f, rad);
    auto highlight = [&](const D2D1_RECT_F& r, float a) {  // 按钮高亮：内缩一点的小圆角块
        float in = std::round(3 * k);
        brush_->SetColor(D2D1::ColorF(1, 1, 1, a));
        dc->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(r.left + in, r.top + in, r.right - in, r.bottom - in), rad - 1, rad - 1),
            brush_.Get());
    };

    for (int i = 0; i < BtnCount; ++i) {
        const D2D1_RECT_F& r = btn[i];
        if (i == BtnInfo && infoOpen_) highlight(r, 0.16f);  // 面板开着：按钮保持按下的样子
        if (i == BtnDelete && i == hover_) {  // 删除键悬停：红底提示这是危险操作
            float in = std::round(3 * k);
            brush_->SetColor(D2D1::ColorF(kDeleteRed, i == pressed_ ? 0.36f : 0.22f));
            dc->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(r.left + in, r.top + in, r.right - in, r.bottom - in), rad - 1, rad - 1),
                brush_.Get());
        } else if (i == hover_) {
            highlight(r, i == pressed_ ? 0.20f : 0.10f);
        }
        brush_->SetColor(i == BtnDelete ? D2D1::ColorF(kDeleteRed) : D2D1::ColorF(1, 1, 1, 1));
        if (i == BtnFit && view_.isFit() && view_.fitScale() < 1.0f) {  // 当前是适应 -> 按钮切到 1:1
            if (labelFont_) dc->DrawTextW(L"1:1", 3, labelFont_.Get(), r, brush_.Get());
            continue;
        }
        D2D1_POINT_2F c{(r.left + r.right) / 2, (r.top + r.bottom) / 2};
        ID2D1SvgDocument* svg = toolbarSvg_[i].Get();
        if (svg) {
            ComPtr<ID2D1DeviceContext5> dc5;
            dc->QueryInterface(IID_PPV_ARGS(&dc5));
            float h = 10 * k;  // 图标 20×20（逻辑像素）
            drawSvg(dc5.Get(), svg, D2D1::RectF(c.x - h, c.y - h, c.x + h, c.y + h));
            continue;
        }
        wchar_t g = i == BtnPrev   ? kGlyphPrev
                    : i == BtnNext ? kGlyphNext
                    : i == BtnFit  ? kGlyphFit
                    : i == BtnInfo ? wchar_t(0xE946)    // MDL2 Info
                    : i == BtnDelete ? wchar_t(0xE74D)  // MDL2 Delete
                                     : kGlyphRotate;
        if (i == BtnRotL) dc->SetTransform(D2D1::Matrix3x2F::Scale(-1, 1, c));
        if (iconFont_) dc->DrawTextW(&g, 1, iconFont_.Get(), r, brush_.Get());
        dc->SetTransform(D2D1::Matrix3x2F::Identity());
    }

}

// ---- 底部胶片条：一排方形缩略图（居中裁切），当前张居中、白框高亮；点击跳转，滚轮左右翻看 ----
float App::filmCell() const { return std::round(56 * dpiScale()); }
float App::filmBarH() const { return filmCell() + 2 * std::round(8 * dpiScale()); }

// 第 i 格离指针有多"近"：0..1（已乘上放大程度）。蒙版明暗按它走，越近越亮。
float App::filmFocus(long i) const {
    if (filmMag_ <= 0.001f) return 0.0f;
    float step = filmCell() + std::round(4 * dpiScale());
    float base = viewportSize().w / 2 + (float(i) - filmCenter_) * step;
    float d = std::fabs(base - filmMouseX_), radius = 1.5f * step;  // 和放大用同一半径
    float f = d < radius ? (std::cos(3.14159265f * d / radius) + 1) / 2 : 0.0f;
    return f * filmMag_;
}

// 第 i 格在屏幕上的位置（macOS 程序坞式放大）。
// 把放大看成对横坐标做局部拉伸：拉伸率 = 1 + (峰值-1)·放大程度·f(距指针的距离)，f 是半径 R 内的余弦钟形。
// 积分得到映射 X(x) = x + sign(x-m)·(峰值-1)·放大程度·F(|x-m|)，F(d) = d/2 + R/(2π)·sin(πd/R)（d≥R 时为 R/2）。
// 每格两条边各自映射过去就是它放大后的位置：指针下那一点不动；R 以外的格子只整体让开固定距离，
// 鼠标怎么移它们都不动 —— 只有指针附近两三格在变形，整排不会跟着鼠标来回晃。
D2D1_RECT_F App::filmCellRect(long i) const {
    float k = dpiScale(), cell = filmCell(), step = cell + std::round(4 * k);
    SizeF vp = viewportSize();
    float bottom = vp.h - filmBarH() + std::round(8 * k) + cell;
    float bc = vp.w / 2 + (float(i) - filmCenter_) * step;  // 基础中心
    float l = bc - cell / 2, r = bc + cell / 2;
    if (filmMag_ > 0.001f) {
        const float peak = 1.9f, radius = 1.5f * step, pi = 3.14159265f;
        float amp = (peak - 1) * filmMag_;
        auto X = [&](float x) {
            float d = x - filmMouseX_, ad = std::fabs(d);
            float F = ad < radius ? ad / 2 + radius / (2 * pi) * std::sin(pi * ad / radius) : radius / 2;
            return x + (d < 0 ? -amp * F : amp * F);
        };
        l = X(l);
        r = X(r);
    }
    l = std::round(l);
    r = std::round(r);  // 对齐整像素，边缘不闪
    return D2D1::RectF(l, bottom - (r - l), r, bottom);
}

// 胶片条范围：条本身，加上放大后往上长出去的缩略图（点那一截也要算点缩略图，不能漏到底下的大图上）
bool App::overFilm(PointF p) const {
    if (!chromeVisible_ || files_.empty()) return false;
    return p.y >= viewportSize().h - filmBarH() || hitThumb(p) >= 0;
}

void App::clampFilm() {
    float step = filmCell() + std::round(4 * dpiScale()), n = float(files_.size());
    float half = viewportSize().w / 2 / step - 0.5f;  // 视口一半能放几格（中心到边）
    if (n <= 2 * half + 1)
        filmCenter_ = (n - 1) / 2;  // 一排放得下：整排居中，不滚
    else
        filmCenter_ = std::clamp(filmCenter_, half, n - 1 - half);
}

void App::ensureFilmVisible() {
    float step = filmCell() + std::round(4 * dpiScale());
    float half = viewportSize().w / 2 / step - 1.0f;  // 留一格余量，当前张不贴边
    float c = float(cur_);
    if (c < filmCenter_ - half) filmCenter_ = c + half;
    if (c > filmCenter_ + half) filmCenter_ = c - half;
    clampFilm();
}

int App::hitThumb(PointF p) const {
    float above = filmMag_ > 0.001f ? filmCell() : 0.0f;  // 放大的格子往上长出胶片条
    if (!chromeVisible_ || files_.empty() || p.y < viewportSize().h - filmBarH() - above) return -1;
    float step = filmCell() + std::round(4 * dpiScale());
    long guess = std::lround(filmCenter_ + (p.x - viewportSize().w / 2) / step);
    long best = -1;
    float bestD = 1e30f;
    for (long i = guess - 4; i <= guess + 4; ++i) {  // 放大后格子会被推开，附近几格都看一下
        if (i < 0 || i >= long(files_.size())) continue;
        D2D1_RECT_F r = filmCellRect(i);
        if (p.x >= r.left && p.x < r.right && p.y >= r.top && p.y < r.bottom) return int(i);
        // 落在缝里或格子上方的空白：取水平距离最近的那格（只在胶片条范围内）
        float d = p.x < r.left ? r.left - p.x : p.x >= r.right ? p.x - r.right : 0.0f;
        if (p.y >= viewportSize().h - filmBarH() && d < bestD) {
            bestD = d;
            best = i;
        }
    }
    return bestD <= std::round(4 * dpiScale()) ? int(best) : -1;
}

void App::drawFilmstrip(ID2D1DeviceContext* dc) {
    if (files_.empty()) return;
    float k = dpiScale(), cell = filmCell();
    SizeF vp = viewportSize();
    drawGlass(dc, D2D1::RectF(-2, vp.h - filmBarH(), vp.w + 2, vp.h + 2));

    clampFilm();  // 窗口大小可能变了
    float step = cell + std::round(4 * k);
    long half = long(vp.w / 2 / step) + 2, n = long(files_.size());
    long mid = std::lround(filmCenter_);
    long lo = std::max(0L, mid - half), hi = std::min(n - 1, mid + half);

    std::vector<std::wstring> want;  // 看得见的、还没有的缩略图，离中间近的先要
    for (long d = 0; d <= half; ++d)
        for (long i : {mid + d, mid - d}) {
            if (i < lo || i > hi || (d == 0 && i != mid)) continue;
            std::wstring p = files_.path(size_t(i));
            if (!thumbs_.count(p) && !thumbFailed_.count(p) && std::find(want.begin(), want.end(), p) == want.end())
                want.push_back(p);
        }
    if (want != thumbAsked_) {
        thumbAsked_ = want;
        thumbLoader_.setQueue(want, UINT(cell * 1.8f));  // 按放大后的尺寸要，放大了也清晰
    }

    float trad = std::round(5 * k);  // 缩略图圆角
    for (long i = lo; i <= hi; ++i) {
        D2D1_RECT_F r = filmCellRect(i);
        if (r.right < 0 || r.left > vp.w) continue;
        D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(r, trad, trad);
        auto it = thumbs_.find(files_.path(size_t(i)));
        ComPtr<ID2D1BitmapBrush1> bb;
        if (it != thumbs_.end() &&
            SUCCEEDED(dc->CreateBitmapBrush(it->second.Get(),
                                            D2D1::BitmapBrushProperties1(D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP,
                                                                         D2D1_INTERPOLATION_MODE_LINEAR),
                                            &bb))) {
            // 居中裁成正方形：把位图中间的 side×side 映射到格子 r
            D2D1_SIZE_U sz = it->second->GetPixelSize();
            float side = float(std::min(sz.width, sz.height));
            float sx = (float(sz.width) - side) / 2, sy = (float(sz.height) - side) / 2;
            float sc = (r.right - r.left) / side;
            bb->SetTransform(D2D1::Matrix3x2F::Translation(-sx, -sy) * D2D1::Matrix3x2F::Scale(sc, sc) *
                             D2D1::Matrix3x2F::Translation(r.left, r.top));
            dc->FillRoundedRectangle(rr, bb.Get());
        } else {
            brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.08f));
            dc->FillRoundedRectangle(rr, brush_.Get());
        }
        // 黑灰蒙版：只在鼠标在胶片条上时出现（随放大一起淡入淡出）；指针附近亮、远处暗；当前这张始终全亮
        if (size_t(i) != cur_) {
            float dim = 0.52f * (filmMag_ - filmFocus(i));  // filmMag_=0（鼠标不在条上）时完全不暗
            if (dim > 0.01f) {
                brush_->SetColor(D2D1::ColorF(0.04f, 0.04f, 0.05f, dim));
                dc->FillRoundedRectangle(rr, brush_.Get());
            }
        }
    }

    // 边框最后画，压在邻居之上。都画在缩略图外侧，不遮图。
    auto ring = [&](D2D1_RECT_F r, float out, float width, D2D1_COLOR_F c) {  // 外扩 out 处画宽 width 的框
        float o = out + width / 2;
        brush_->SetColor(c);
        dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left - o, r.top - o, r.right + o, r.bottom + o),
                                                   trad + o, trad + o),
                                 brush_.Get(), width);
    };
    float px = std::max(1.0f, std::floor(k));
    if (thumbHover_ >= 0 && size_t(thumbHover_) != cur_ && thumbHover_ >= lo && thumbHover_ <= hi) {
        D2D1_RECT_F r = filmCellRect(thumbHover_);
        for (int s = 4; s >= 1; --s)  // 柔和投影：几圈逐渐变淡的深色外框，像浮起来
            ring(r, float(s) * 2 * px, 2 * px, D2D1::ColorF(0, 0, 0, 0.10f));
        ring(r, 0, std::round(2 * k), D2D1::ColorF(1, 1, 1, 0.95f));  // 白框 = 鼠标指着的
    }
    if (long(cur_) >= lo && long(cur_) <= hi) {
        D2D1_RECT_F r = filmCellRect(long(cur_));
        float t = std::round(3 * k);
        ring(r, t, px, D2D1::ColorF(0, 0, 0, 0.55f));  // 外侧细深色描边：亮照片上也分得清
        ring(r, 0, t, accentColor());                 // 系统强调色粗框 = 当前这张
    }
}

// 当前张边框颜色：用 Windows 强调色（设置 → 个性化 → 颜色），但它要够鲜艳、够亮才用——
// 很多人的强调色是灰色/深色，压在深色胶片条上看不见，这时用 Windows 深色模式下的亮蓝 #4CC2FF。
D2D1_COLOR_F App::accentColor() const {
    DWORD argb = 0;
    BOOL opaque = FALSE;
    if (SUCCEEDED(DwmGetColorizationColor(&argb, &opaque))) {
        float r = float((argb >> 16) & 0xFF) / 255.0f, g = float((argb >> 8) & 0xFF) / 255.0f,
              b = float(argb & 0xFF) / 255.0f;
        float mx = std::max({r, g, b}), mn = std::min({r, g, b});
        float sat = mx > 0 ? (mx - mn) / mx : 0;
        if (sat > 0.4f && mx > 0.45f) return D2D1::ColorF(r, g, b, 1.0f);
    }
    return D2D1::ColorF(0x4CC2FF);
}

bool App::layoutCaption(D2D1_RECT_F (&cap)[3]) const {
    if (windowed_) return false;  // 窗口模式用系统标题栏
    float k = dpiScale();
    float w = std::round(46 * k), h = std::round(32 * k);
    float x0 = clientSize().w - 3 * w;
    for (int i = 0; i < 3; ++i) cap[i] = {x0 + float(i) * w, 0, x0 + float(i + 1) * w, h};
    return true;
}

// ============================================================================
// 交互
// ============================================================================

void App::updateChromeZones(bool moved) {
    POINT pt;
    GetCursorPos(&pt);
    bool inside = GetCapture() == hwnd_ || WindowFromPoint(pt) == hwnd_;
    ScreenToClient(hwnd_, &pt);
    bool bottom = chromeVisible_, top = topVisible_;
    if (!inside || dragging_) {  // 拖图片时、鼠标出了窗口：都收起
        bottom = top = false;
    } else {
        if (moved) {  // 鼠标一动：底部条出来，并重新开始 2 秒计时
            bottom = true;
            SetTimer(hwnd_, kTimerIdle, kIdleMs, nullptr);
        }
        bool inTop = float(pt.y) < 72 * dpiScale();
        if (inTop) {
            top = true;
            KillTimer(hwnd_, kTimerTopLeave);
        } else if (top && moved) {
            SetTimer(hwnd_, kTimerTopLeave, kTopLeaveMs, nullptr);  // 离开顶部：稍等再淡出
        }
    }
    if (bottom == chromeVisible_ && top == topVisible_) return;
    chromeVisible_ = bottom;
    topVisible_ = top;
    hover_ = hitButton({float(pt.x), float(pt.y)});
    thumbHover_ = hitThumb({float(pt.x), float(pt.y)});
    if (fadeLastT_ == 0) fadeLastT_ = nowMs();
    invalidate();
}

bool App::stepFade() {
    double now = nowMs();
    float dt = fadeLastT_ > 0 ? float(now - fadeLastT_) : 16.0f;
    fadeLastT_ = now;
    auto step = [&](float& a, bool target) {
        float rate = target ? dt / 120.0f : dt / 280.0f;  // 淡入 0.12 秒，淡出 0.28 秒
        a = target ? std::min(1.0f, a + rate) : std::max(0.0f, a - rate);
        return a != (target ? 1.0f : 0.0f);
    };
    bool b = step(bottomAlpha_, chromeVisible_), t = step(topAlpha_, topVisible_);
    bool on = filmMagOn_ && chromeVisible_ && !filmDragging_;
    float mr = dt / 120.0f;  // 放大/缩回 0.12 秒
    float m0 = filmMag_;
    filmMag_ = on ? std::min(1.0f, filmMag_ + mr) : std::max(0.0f, filmMag_ - mr);
    bool m = filmMag_ != m0 || filmMag_ != (on ? 1.0f : 0.0f);
    // 边缘自动滚动：指针停在胶片条左/右两端附近，整排朝那边持续滑动，越靠边越快（放不满一排时 clampFilm 会让它不动）
    bool sc = false;
    if (on && !filmDown_) {
        float k = dpiScale(), st = filmCell() + std::round(4 * k), w = viewportSize().w;
        float zone = 1.5f * st;  // 两端各约一格半的感应区
        float depth = filmMouseX_ < zone ? (zone - filmMouseX_) / zone : filmMouseX_ > w - zone ? -(filmMouseX_ - (w - zone)) / zone : 0.0f;
        if (depth != 0) {
            float a = std::min(1.0f, std::fabs(depth));
            float speed = 2.0f + 14.0f * a * a;  // 格/秒：刚进边缘慢慢走，贴到边上快速翻
            float before = filmCenter_;
            filmCenter_ -= (depth > 0 ? 1.0f : -1.0f) * speed * dt / 1000.0f;
            clampFilm();
            sc = filmCenter_ != before;
            if (sc) {  // 指针不动但底下的缩略图在换：更新悬停
                POINT pt;
                GetCursorPos(&pt);
                ScreenToClient(hwnd_, &pt);
                thumbHover_ = hitThumb({float(pt.x), float(pt.y)});
            }
        }
    }
    if (!b && !t && !m && !sc) fadeLastT_ = 0;
    return b || t || m || sc;
}

App::Button App::hitButton(PointF p) const {
    D2D1_RECT_F cap[3];
    if (topVisible_ && layoutCaption(cap))
        for (int i = 0; i < 3; ++i)
            if (inRect(cap[i], p)) return Button(BtnCapMin + i);
    if (!chromeVisible_) return BtnNone;
    D2D1_RECT_F bar, btn[BtnCount];
    layoutToolbar(bar, btn);
    for (int i = 0; i < BtnCount; ++i)
        if (inRect(btn[i], p)) return Button(i);
    return BtnNone;
}

bool App::overToolbar(PointF p) const {
    D2D1_RECT_F bar, btn[BtnCount];
    layoutToolbar(bar, btn);
    D2D1_RECT_F cap[3];  // 右上角窗口按钮也算"工具条"：不触发点背景关闭
    if (topVisible_ && layoutCaption(cap) &&
        inRect(D2D1::RectF(cap[0].left, cap[0].top, cap[2].right, cap[2].bottom), p))
        return true;
    return chromeVisible_ && (inRect(inflate(bar, 8 * dpiScale()), p) || p.y >= viewportSize().h - filmBarH());
}

bool App::overImage(PointF p) const {
    return (shown_.preview || shown_.full) && view_.displayRect().contains(p);
}

void App::press(Button b) {
    switch (b) {
        case BtnPrev: navigate(-1); return;
        case BtnNext: navigate(1); return;
        case BtnRotL: zooming_ = false; view_.rotate(-1); break;
        case BtnRotR: zooming_ = false; view_.rotate(1); break;
        case BtnFit: {
            SizeF vp = viewportSize();
            toggleFitActual({vp.w / 2, vp.h / 2});
            return;
        }
        case BtnCapMin:
            hover_ = BtnNone;
            ShowWindow(hwnd_, SW_MINIMIZE);
            return;
        case BtnCapRestore: hover_ = BtnNone; toggleWindowed(); return;
        case BtnCapClose: PostMessageW(hwnd_, WM_CLOSE, 0, 0); return;
        case BtnInfo: toggleInfo(); return;
        case BtnDelete: deleteCurrent(GetKeyState(VK_SHIFT) < 0); return;
        default: return;
    }
    invalidate();
}

// ---- 手形光标：Phosphor 手形（白色剪影 + 黑色线稿），按当前 DPI 的系统光标尺寸矢量渲染 ----
void App::updateCursor() {
    if (cursorDpi_ != dpi_) {
        for (HCURSOR* h : {&handOpen_, &handClosed_, &handPoint_}) {
            if (*h) DestroyCursor(*h);
            *h = nullptr;
        }
        int size = GetSystemMetricsForDpi(SM_CXCURSOR, dpi_);
        if (size < 16) size = 32;
        handOpen_ = makeSvgCursor(resourceText(IDR_SVG_HAND_PALM_FILL), resourceText(IDR_SVG_HAND_PALM_LINE), size,
                                  0.8f, 128, 128);
        handClosed_ = makeSvgCursor(resourceText(IDR_SVG_HAND_GRAB_FILL), resourceText(IDR_SVG_HAND_GRAB_LINE), size,
                                    0.8f, 128, 150);
        handPoint_ = makeSvgCursor(resourceText(IDR_SVG_HAND_POINT_FILL), resourceText(IDR_SVG_HAND_POINT_LINE), size,
                                   0.8f, 112, 18);  // 热点在食指尖
        cursorDpi_ = dpi_;
    }
    POINT pt;
    GetCursorPos(&pt);
    ScreenToClient(hwnd_, &pt);
    PointF p{float(pt.x), float(pt.y)};
    HCURSOR c = LoadCursorW(nullptr, IDC_ARROW);
    bool onToolbar = overToolbar(p) || overPanel(p);
    if (filmDragging_ && handClosed_)
        c = handClosed_;
    else if (pressed_ != BtnNone || (!mouseDown_ && (hitButton(p) != BtnNone || overPanel(p) || hitThumb(p) >= 0)))
        c = handPoint_ ? handPoint_ : LoadCursorW(nullptr, IDC_HAND);  // 可点的按钮：指向手
    else if (mouseDown_ && (dragging_ || overImage(p)) && handClosed_)
        c = handClosed_;  // 拖动中：握拳
    else if (!mouseDown_ && !onToolbar && overImage(p) && handOpen_)
        c = handOpen_;  // 图比窗口大、可以拖：张开的手
    SetCursor(c);
}

// 视图或工具条变化后，鼠标没动也要立即换光标（系统只在鼠标移动时发 WM_SETCURSOR）。
void App::refreshCursorIfInside() {
    if (GetCapture() == hwnd_) return updateCursor();
    POINT pt;
    GetCursorPos(&pt);
    if (WindowFromPoint(pt) != hwnd_) return;
    ScreenToClient(hwnd_, &pt);
    RECT rc;
    GetClientRect(hwnd_, &rc);
    if (PtInRect(&rc, pt)) updateCursor();
}

// ---- 平滑缩放：滚轮只改目标倍率，画面用临界阻尼弹簧追目标（对数空间，放大缩小手感一致）。
//      临界阻尼 = 最快到位且不冲过头、不回弹；带速度连续，连续滚动时不会一顿一顿。
namespace {
constexpr float kSpringOmega = 28.0f;  // 固有角频率（rad/s），越大越快，约 0.2 秒到位
}  // namespace

void App::stepZoom() {
    if (!zooming_) return;
    double now = nowMs();
    float dt = std::min(float(now - zoomLastT_) / 1000.0f, 1.0f / 30.0f);
    zoomLastT_ = now;
    float x = std::log(view_.scale()), t = std::log(zoomTarget_), v = zoomVel_;
    int n = std::max(1, int(std::ceil(dt / 0.004f)));  // 小步长积分，稳定
    float h = dt / float(n);
    for (int i = 0; i < n; ++i) {
        float acc = kSpringOmega * kSpringOmega * (t - x) - 2.0f * kSpringOmega * v;
        v += acc * h;
        x += v * h;
    }
    zoomVel_ = v;
    if (std::fabs(t - x) < 0.0015f && std::fabs(v) < 0.02f) {
        zooming_ = false;
        zoomVel_ = 0;
        view_.setScale(zoomTarget_, zoomAnchor_);  // 精确落点（含"适应"判定）
        return;
    }
    view_.setScaleFree(std::exp(x), zoomAnchor_);
}

void App::zoomBy(float factor, PointF anchor) {
    if (!(shown_.preview || shown_.full)) return;
    float base = zooming_ ? zoomTarget_ : view_.scale();
    zoomTarget_ = std::clamp(base * factor, view_.minScale(), View::kMaxScale);
    zoomAnchor_ = anchor;
    if (!zooming_) zoomLastT_ = nowMs();
    zooming_ = true;
    updateChromeZones();
    invalidate();
}

// 平滑缩回"适应窗口"并回到正中。选一个固定锚点，使缩放到适应倍率时中心正好落在视口中央：
//   c1 = A - (A - c0)·k = V  =>  A = (V - c0·k) / (1 - k)，k = 适应倍率 / 当前倍率。
// 已经是适应窗口且居中返回 false（单击不做事）。
bool App::animateToFit() {
    if (!(shown_.preview || shown_.full)) return false;
    SizeF vp = viewportSize();
    PointF v{vp.w / 2, vp.h / 2}, c0 = view_.center();
    float s0 = zooming_ ? zoomTarget_ : view_.scale(), s1 = view_.fitScale();
    bool centered = std::fabs(c0.x - v.x) < 0.5f && std::fabs(c0.y - v.y) < 0.5f;
    if (std::fabs(s0 / s1 - 1.0f) < 1e-3f) {
        if (centered && !zooming_) return false;
        zooming_ = false;  // 只是拖偏了：直接回中
        view_.toFit();
        invalidate();
        return true;
    }
    float k = s1 / view_.scale();
    zoomAnchor_ = {(v.x - c0.x * k) / (1 - k), (v.y - c0.y * k) / (1 - k)};
    zoomTarget_ = s1;
    zoomVel_ = 0;
    if (!zooming_) zoomLastT_ = nowMs();
    zooming_ = true;
    invalidate();
    return true;
}

void App::toggleFitActual(PointF anchor) {
    if (!(shown_.preview || shown_.full)) return;
    zooming_ = false;
    if (view_.isFit())
        view_.setScale(1.0f, anchor);
    else
        view_.toFit();
    updateChromeZones();
    invalidate();
}

LRESULT App::handle(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_APP_DECODED:
            onDecoded(reinterpret_cast<DecodeResult*>(lp));
            return 0;
        case WM_APP_THUMB: {
            std::unique_ptr<ThumbResult> r(reinterpret_cast<ThumbResult*>(lp));
            ComPtr<ID2D1Bitmap1> bmp;
            if (r->ok && renderer_.ready() &&
                SUCCEEDED(renderer_.createBitmap(r->w, r->h, r->w * 4, r->pixels.get(), false, &bmp))) {
                if (thumbs_.size() > 4000) thumbs_.clear();
                thumbs_[r->path] = bmp;
            } else {
                thumbFailed_[r->path] = true;
            }
            if (chromeVisible_) invalidate();
            return 0;
        }
        case WM_APP_FOLDER: {
            std::unique_ptr<FolderLoad> r(reinterpret_cast<FolderLoad*>(lp));
            if (r->token != folderToken_) return 0;  // 期间又打开了别的文件
            folderPending_ = false;
            files_ = std::move(r->list);
            cur_ = r->index;
            if (!deleted_.empty()) {  // 枚举期间删掉的文件剔掉；当前张被删了就落到它后面那张
                for (size_t i = files_.size(); i-- > 0;)
                    if (deleted_.count(files_.path(i))) {
                        files_.remove(i);
                        if (i < cur_) --cur_;
                    }
                if (files_.empty()) {
                    PostMessageW(hwnd_, WM_CLOSE, 0, 0);
                    return 0;
                }
                cur_ %= files_.size();
                filmCenter_ = float(cur_);
                clampFilm();
                goTo(cur_);
                return 0;
            }
            filmCenter_ = float(cur_);
            clampFilm();
            planDecodes();  // 现在知道邻居了，开始预取
            invalidate();
            return 0;
        }

        case WM_PAINT:
            ValidateRect(hwnd_, nullptr);
            render();
            return 0;
        case WM_ERASEBKGND:
            return 1;

        case WM_SIZE: {
            UINT w = LOWORD(lp), h = HIWORD(lp);
            if (renderer_.ready() && FAILED(renderer_.resize(w, h))) recoverDevice();
            view_.setViewport(viewportSize());
            invalidate();
            return 0;
        }
        case WM_DPICHANGED:
        case WM_DISPLAYCHANGE: {
            if (msg == WM_DPICHANGED) dpi_ = HIWORD(wp);
            if (windowed_) {
                if (msg == WM_DPICHANGED) {
                    const RECT* sr = reinterpret_cast<const RECT*>(lp);
                    SetWindowPos(hwnd_, nullptr, sr->left, sr->top, sr->right - sr->left, sr->bottom - sr->top,
                                 SWP_NOZORDER | SWP_NOACTIVATE);
                }
                invalidate();
                return 0;
            }
            RECT r = monitorRect(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST));
            SetWindowPos(hwnd_, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            invalidate();
            return 0;
        }

        case WM_GETMINMAXINFO: {
            float k = dpiScale();
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
            mmi->ptMinTrackSize = {LONG(480 * k), LONG(320 * k)};
            return 0;
        }

        case WM_MOUSEMOVE: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            PointF p = toPoint(lp);
            if (!trackingLeave_) {  // 鼠标离开窗口时收到 WM_MOUSELEAVE，把浮层都收起
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd_, 0};
                trackingLeave_ = TrackMouseEvent(&tme) != FALSE;
            }
            if (pt.x != lastMove_.x || pt.y != lastMove_.y) {  // 过滤系统发的"假"移动消息
                lastMove_ = pt;
                updateChromeZones(true);
            }
            if (mouseDown_ && pressed_ == BtnNone) {
                int th = GetSystemMetrics(SM_CXDRAG);
                if (!dragging_ && (std::abs(pt.x - downPt_.x) > th || std::abs(pt.y - downPt_.y) > th)) dragging_ = true;
                if (dragging_ && (shown_.preview || shown_.full)) {
                    view_.panBy(float(pt.x - lastPt_.x), float(pt.y - lastPt_.y));
                    invalidate();
                }
                lastPt_ = pt;
            }
            Button h = hitButton(p);
            if (h != hover_) {
                hover_ = h;
                invalidate();
            }
            if (filmDown_) {  // 拖胶片条
                if (!filmDragging_ && std::fabs(p.x - filmDownX_) > float(GetSystemMetrics(SM_CXDRAG)))
                    filmDragging_ = true;
                if (filmDragging_) {
                    filmCenter_ -= (p.x - filmLastX_) / (filmCell() + std::round(4 * dpiScale()));
                    clampFilm();
                    invalidate();
                }
                filmLastX_ = p.x;
                updateCursor();
            }
            {
                bool on = overFilm(p) || (filmMagOn_ && p.y >= viewportSize().h - filmBarH() - filmCell());  // 放大后格子更高，往上留一点
                if (on != filmMagOn_ || (on && p.x != filmMouseX_)) {
                    filmMagOn_ = on;
                    if (on) filmMouseX_ = p.x;
                    if (fadeLastT_ == 0) fadeLastT_ = nowMs();
                    invalidate();
                }
            }
            if (int th = filmDragging_ ? -1 : hitThumb(p); th != thumbHover_) {
                thumbHover_ = th;
                onThumbHover();
                invalidate();
            }
            if (mouseDown_) updateCursor();  // 按住时系统不发 WM_SETCURSOR
            return 0;
        }
        case WM_LBUTTONDOWN: {
            if (overFilm(toPoint(lp))) {  // 胶片条：按住左右拖动翻看；没拖动就是点缩略图（松开时跳过去）
                filmDown_ = true;
                filmDragging_ = false;
                thumbDown_ = hitThumb(toPoint(lp));
                filmDownX_ = filmLastX_ = toPoint(lp).x;
                SetCapture(hwnd_);
                return 0;
            }
            if (overPanel(toPoint(lp)) && hitButton(toPoint(lp)) == BtnNone) {  // 点信息卡片 = 关掉它（松开时生效）
                panelDown_ = true;
                SetCapture(hwnd_);
                return 0;
            }
            SetCapture(hwnd_);
            mouseDown_ = true;
            dragging_ = false;
            downPt_ = lastPt_ = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            pressed_ = hitButton(toPoint(lp));
            if (pressed_ != BtnNone) invalidate();
            updateCursor();
            return 0;
        }
        case WM_LBUTTONUP: {
            if (filmDown_) {
                int t = thumbDown_;
                bool dragged = filmDragging_;
                ReleaseCapture();
                filmDown_ = filmDragging_ = false;
                thumbDown_ = -1;
                if (!dragged && t >= 0 && hitThumb(toPoint(lp)) == t && size_t(t) != cur_) {
                    lastDir_ = size_t(t) > cur_ ? 1 : -1;
                    transPendingPath_ = files_.path(size_t(t));  // 那张图一出来就从缩略图位置长出来
                    transPendingRect_ = filmCellRect(t);
                    goTo(size_t(t));  // 点的那张本来就看得见，胶片条不会动
                }
                updateCursor();
                invalidate();
                return 0;
            }
            if (panelDown_) {
                panelDown_ = false;
                ReleaseCapture();
                if (overPanel(toPoint(lp))) toggleInfo();  // 按下后移出卡片再松开 = 取消
                updateCursor();
                return 0;
            }
            if (!mouseDown_) return 0;
            // 先取出状态再 ReleaseCapture：它会同步发 WM_CAPTURECHANGED，把这些状态清掉。
            Button b = pressed_;
            bool dragged = dragging_;
            ReleaseCapture();
            mouseDown_ = dragging_ = false;
            pressed_ = BtnNone;
            if (dragged) invalidate();  // 拖完重画一帧：SVG 要按新位置补画清晰层
            PointF p = toPoint(lp);
            if (b != BtnNone) {
                if (hitButton(p) == b) press(b);
                invalidate();
            } else if (!dragged && overImage(p) && animateToFit()) {
                fitClickTime_ = GetMessageTime();  // 单击放大（或拖偏）的图：平滑回到"适应窗口"
            } else if (!windowed_ && !dragged && !overImage(p) && !overToolbar(p) && !overPanel(p)) {
                PostMessageW(hwnd_, WM_CLOSE, 0, 0);  // 点背景关闭（Picasa 习惯）
            }
            updateCursor();
            updateChromeZones();  // 拖动结束，按鼠标位置恢复浮层
            return 0;
        }
        case WM_LBUTTONDBLCLK: {
            PointF p = toPoint(lp);
            if (hitThumb(p) >= 0) return 0;
            // 第一下刚把图复原成"适应窗口"：这第二下不再当双击（否则又被放大到 100%）
            if (UINT(GetMessageTime() - fitClickTime_) <= GetDoubleClickTime()) return 0;
            Button b = hitButton(p);
            if (b != BtnNone)
                press(b);  // 连点工具条按钮时第二下是双击消息，照样当一次点击
            else if (overImage(p))
                toggleFitActual(p);
            return 0;
        }
        case WM_CAPTURECHANGED:
            panelDown_ = false;
            thumbDown_ = -1;
            filmDown_ = filmDragging_ = false;
            if (mouseDown_ || pressed_ != BtnNone) invalidate();
            mouseDown_ = dragging_ = false;
            pressed_ = BtnNone;
            return 0;
        case WM_MOUSEWHEEL: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(hwnd_, &pt);
            if (overPanel({float(pt.x), float(pt.y)})) return 0;
            if (overFilm({float(pt.x), float(pt.y)})) {  // 胶片条上：左右翻看，不缩放
                filmCenter_ -= float(GET_WHEEL_DELTA_WPARAM(wp)) / WHEEL_DELTA * 3;
                clampFilm();
                thumbHover_ = hitThumb({float(pt.x), float(pt.y)});
                onThumbHover();
                invalidate();
                return 0;
            }
            float notches = float(GET_WHEEL_DELTA_WPARAM(wp)) / WHEEL_DELTA;
            zoomBy(std::pow(2.0f, notches / 3.0f), {float(pt.x), float(pt.y)});
            return 0;
        }
        case WM_CONTEXTMENU: {  // 右键松开（或菜单键 / Shift+F10）
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            if (pt.x == -1 && pt.y == -1) {  // 键盘触发：在窗口中间弹出
                SizeF c = clientSize();
                pt = {LONG(c.w / 2), LONG(c.h / 2)};
                ClientToScreen(hwnd_, &pt);
            }
            showContextMenu(pt);
            return 0;
        }
        case WM_XBUTTONUP:
            navigate(GET_XBUTTON_WPARAM(wp) == XBUTTON1 ? -1 : 1);
            return TRUE;
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT) {
                updateCursor();
                return TRUE;
            }
            break;
        case WM_TIMER: {
            if (wp == kTimerThumbResume) {
                KillTimer(hwnd_, kTimerThumbResume);
                thumbLoader_.setPaused(false);
                return 0;
            }
            if (wp == kTimerHoverPrefetch) {
                KillTimer(hwnd_, kTimerHoverPrefetch);
                std::wstring want;
                if (thumbHover_ >= 0 && size_t(thumbHover_) < files_.size() && size_t(thumbHover_) != cur_)
                    want = files_.path(size_t(thumbHover_));
                if (want != hoverWant_) {  // 移开了就撤掉，换了一张就换成新的
                    hoverWant_ = want;
                    planDecodes();
                }
                return 0;
            }
            if (wp == kTimerAnim) {
                auto it = anims_.find(shown_.path);
                if (it == anims_.end() || it->second->frames.size() < 2) {
                    KillTimer(hwnd_, kTimerAnim);
                    return 0;
                }
                Anim& a = *it->second;
                a.index = (a.index + 1) % a.frames.size();
                UINT d = a.index < a.delays.size() ? a.delays[a.index] : 100;
                SetTimer(hwnd_, kTimerAnim, d, nullptr);  // 同一个 id 重设 = 改成下一帧的时长
                invalidate();
                return 0;
            }
            POINT pt;
            GetCursorPos(&pt);
            ScreenToClient(hwnd_, &pt);
            PointF p{float(pt.x), float(pt.y)};
            if (wp == kTimerIdle) {
                KillTimer(hwnd_, kTimerIdle);
                if (filmDown_ || (chromeVisible_ && overToolbar(p) && p.y > viewportSize().h / 2)) {
                    SetTimer(hwnd_, kTimerIdle, kIdleMs, nullptr);  // 鼠标停在底部条上：不收
                } else if (chromeVisible_) {
                    chromeVisible_ = false;
                    hover_ = hitButton(p);
                    thumbHover_ = -1;
                    filmMagOn_ = false;
                    if (fadeLastT_ == 0) fadeLastT_ = nowMs();
                    invalidate();
                    refreshCursorIfInside();
                }
                return 0;
            }
            if (wp == kTimerTopLeave) {
                KillTimer(hwnd_, kTimerTopLeave);
                if (topVisible_ && p.y >= 72 * dpiScale()) {
                    topVisible_ = false;
                    hover_ = hitButton(p);
                    if (fadeLastT_ == 0) fadeLastT_ = nowMs();
                    invalidate();
                }
                return 0;
            }
            break;
        }
        case WM_MOUSELEAVE:
            trackingLeave_ = false;
            if (chromeVisible_ || topVisible_ || hover_ != BtnNone) {
                chromeVisible_ = topVisible_ = false;
                hover_ = BtnNone;
                thumbHover_ = -1;
                filmMagOn_ = false;
                invalidate();
            }
            return 0;

        case WM_KEYDOWN: {
            bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
            SizeF vp = viewportSize();
            PointF mid{vp.w / 2, vp.h / 2};
            switch (wp) {
                case VK_ESCAPE:  // 一层层退：先关信息卡片，全屏时回到窗口模式，窗口模式下才关程序
                    if (infoOpen_) toggleInfo();
                    else if (!windowed_) toggleWindowed();
                    else PostMessageW(hwnd_, WM_CLOSE, 0, 0);
                    break;
                case 'I': toggleInfo(); break;
                case VK_RETURN: case VK_F11: toggleWindowed(); break;
                case VK_LEFT: case VK_PRIOR: case VK_BACK: navigate(-1); break;
                case VK_RIGHT: case VK_NEXT: case VK_SPACE: navigate(1); break;
                case VK_HOME: goTo(0); break;
                case VK_END: if (!files_.empty()) goTo(files_.size() - 1); break;
                case VK_UP: case VK_OEM_PLUS: case VK_ADD: zoomBy(1.25f, mid); break;
                case VK_DOWN: case VK_OEM_MINUS: case VK_SUBTRACT: zoomBy(0.8f, mid); break;
                case '0': case VK_NUMPAD0: zooming_ = false; view_.toFit(); updateChromeZones(); invalidate(); break;
                case '1': case VK_NUMPAD1: if (shown_.preview || shown_.full) { zooming_ = false; view_.setScale(1.0f, mid); updateChromeZones(); invalidate(); } break;
                case VK_OEM_4: press(BtnRotL); break;  // [
                case VK_OEM_6: press(BtnRotR); break;  // ]
                case 'R': if (ctrl) press(shift ? BtnRotL : BtnRotR); break;
                case 'O': if (ctrl) openDialog(); break;
                case 'C':
                    if (ctrl && !shown_.path.empty()) {
                        if (shift) showToast(copyTextToClipboard(hwnd_, shown_.path) ? L"已复制路径" : L"复制失败");
                        else copyImage();
                    }
                    break;
                case 'W': if (ctrl) PostMessageW(hwnd_, WM_CLOSE, 0, 0); break;
                case VK_DELETE: deleteCurrent(shift); break;
                case 'B':
                    if (shownHasAlpha()) {  // 透明图：切换画布底（不垫 → 深灰 → 浅灰 → 棋盘格），记住
                        backdrop_ = (backdrop_ + 1) % 4;
                        DWORD v = DWORD(backdrop_);
                        RegSetKeyValueW(HKEY_CURRENT_USER, L"Software\\Flick", L"TransparentBackdrop", REG_DWORD, &v,
                                        sizeof(v));
                        const wchar_t* names[4] = {L"透明", L"灰底", L"白底", L"棋盘格"};
                        showToast(std::wstring(L"背景：") + names[backdrop_] + L"（B 切换）");
                    } else {  // 普通图：窗口背景 半透明 ↔ 不透明（原来的行为）
                        opaque_ = !opaque_;
                    }
                    invalidate();
                    break;
            }
            return 0;
        }

        case WM_DROPFILES: {
            HDROP drop = reinterpret_cast<HDROP>(wp);
            UINT len = DragQueryFileW(drop, 0, nullptr, 0);
            std::wstring path(len, L'\0');
            DragQueryFileW(drop, 0, path.data(), len + 1);
            DragFinish(drop);
            if (!path.empty()) openFile(path);
            return 0;
        }

        case WM_CLOSE:
            if (!closing_ && !windowed_ && (shown_.preview || shown_.full) && !IsIconic(hwnd_)) {
                if (trans_ != Trans::Close) {  // 先缩小淡出，放完（0.16 秒）再真的关
                    chromeVisible_ = topVisible_ = infoOpen_ = false;
                    startTrans(Trans::Close);
                }
                return 0;
            }
            ShowWindow(hwnd_, SW_HIDE);  // 先隐藏，关闭手感是即时的；解码线程退出在后面
            DestroyWindow(hwnd_);
            return 0;
        case WM_DESTROY:
            KillTimer(hwnd_, kTimerIdle);
            KillTimer(hwnd_, kTimerTopLeave);
            KillTimer(hwnd_, kTimerAnim);
            thumbLoader_.stop();
            decoder_.stop();
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

}  // namespace kt
