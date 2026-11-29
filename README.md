# Flick

单用途 Windows 原生看图器：**打开快、缩放顺、切图快**。C++20 + Win32 + Direct2D + WIC，
在 Ubuntu 上交叉编译，产物是一个不依赖额外 DLL 的 `Flick.exe`（约 1 MB，其中约 300 KB 是图片文件类型图标）。

完整功能介绍见 [docs/FEATURES.md](docs/FEATURES.md)。

源码只在 Ubuntu 上开发；Windows 只用来运行和验收。**不用 Wine。**

## 构建（Ubuntu，免 root）

工具链装在用户目录，不碰系统：

```bash
# llvm-mingw 便携工具链（clang + mingw-w64 头文件/导入库）
curl -LO https://github.com/mstorsjo/llvm-mingw/releases/download/20261117/llvm-mingw-20261117-ucrt-ubuntu-22.04-x86_64.tar.xz
tar -xJf llvm-mingw-*.tar.xz -C ~/.local/opt
ln -sfn ~/.local/opt/llvm-mingw-20261117-ucrt-ubuntu-22.04-x86_64 ~/.local/opt/llvm-mingw
uv tool install cmake && uv tool install ninja
```

```bash
./build.sh          # → build/win-release/Flick.exe，并列出 DLL 依赖
./build.sh debug    # 带符号
./build.sh test     # 宿主机编译运行核心逻辑单测（视图几何、LRU），不需要 Windows
```

## 架构

| 文件 | 职责 |
|---|---|
| `src/core/view.h` | 缩放/平移/旋转的纯数学（平台无关，有单测） |
| `src/core/lru.h` | 按字节预算淘汰的 GPU 位图缓存，当前图钉住不淘汰 |
| `src/decoder.*` | 2 个后台线程做 WIC 解码；队列整体替换，过期请求直接丢弃 |
| `src/renderer.*` | D3D11 → DXGI 合成交换链（预乘 alpha）→ DirectComposition → D2D 设备上下文 |
| `src/folder.*` | 同目录图片枚举，资源管理器同款自然排序（StrCmpLogicalW） |
| `src/app.*` | 窗口、交互、解码调度、绘制 |
| `src/svgicon.*` | Phosphor SVG 图标渲染（工具条、手形光标），Direct2D SVG，任意 DPI 矢量 |
| `src/entry.*` | exe 与 dll 共用入口；`src/main.cpp` = exe，`src/dllmain.cpp` = Python 版导出函数 |
| `python/flick.pyw` | Python 启动器（ctypes 加载 Flick.dll） |
| `src/register.*` | `--register` / `--unregister`：文件关联（只写 HKCU） |
| `src/res/icons/` | Phosphor Icons 2.1.1 原始 SVG（MIT） |
| `tools/icon_tool.cpp` | 开发工具：生成 `src/res/app.ico`、出图标预览图（仅 Windows） |
| `tools/filetype_icons.cpp` | 开发工具：生成 `src/res/filetypes/ft_*.ico` 图片文件类型图标（仅 Windows） |

速度策略：

- **首帧**：首图预览在创建 D3D 设备之前就排进解码线程，两者并行。同目录枚举放到后台线程，不挡首帧。
- **一张图只解一次**：预览只用 JPEG 的 DCT 域缩小（1/2·1/4·1/8，几乎免费），允许比"适应窗口"小 15%，
  差的部分由 GPU 插值补上；缩不了（如 4K 屏看 1200 万像素照片）就直接解原图，不再"先预览再原图"解两遍。
  CPU 重采样只在图超过 GPU 纹理上限时才用。
- **不透明图不做预乘**：JPEG 解成 32bppBGR，D2D 端按忽略 alpha 使用。
- **上传不占界面线程**：解码线程直接建 D3D11 纹理，UI 线程零拷贝包装成 D2D 位图，大图到达时拖动不卡。
- **缩放不重解码**：滚轮缩放、拖动、旋转只改变换矩阵，GPU 采样（高质量三次插值，放大 ≥4 倍切最近邻看像素）。
- **翻页预取**：优先级 = 当前预览 > 前进方向下一张 > 反方向一张 > 当前原图 > 前进方向第二张。
  位图缓存 640 MB 预算。新图未就绪时继续显示旧图，不黑屏。
- **EXIF 方向**自动摆正。

## 操作（Picasa 习惯）

| 操作 | 效果 |
|---|---|
| ← → / PgUp PgDn / 空格 / 退格 / 鼠标侧键 | 上一张 / 下一张（首尾循环） |
| Home / End | 第一张 / 最后一张 |
| 滚轮、↑ ↓、+ − | 以光标（键盘以屏幕中心）为中心缩放；经过 100% 和"适应"时停一下 |
| 双击图片 | 适应 ↔ 100% |
| 0 / 1 | 适应 / 100% |
| 拖动 | 平移（图比屏幕大时） |
| Ctrl+R / Ctrl+Shift+R / [ ] | 顺时针 / 逆时针旋转（只改显示，不写文件） |
| Esc | 先关信息卡片；全屏时回到窗口模式；窗口模式下关闭 |
| 点背景（全屏）/ Ctrl+W | 关闭 |
| B | 透明图（PNG/GIF/SVG）：整窗背景 透明（默认）→ 灰底 → 白底 → 棋盘格；普通图：背景半透明 ↔ 不透明 |
| 回车 / F11 | 全屏无边框 ↔ 带标题栏的普通窗口 |
| Ctrl+O / 拖入文件 | 打开 |
| Delete / 工具条红色垃圾桶 | 立即把当前图移到回收站（不弹确认）并跳到下一张；Shift+Delete 永久删除 |
| 右键 / Ctrl+C | 右键菜单：复制图片、复制文件、复制路径（Ctrl+Shift+C）、在文件夹中显示；Ctrl+C 直接复制图片（转正后的原图，透明图保留透明，动图复制当前帧） |

鼠标一动就显示左上角信息（文件名、序号、尺寸、缩放比）和底部工具条（上一张、左转、适应/1:1、右转、下一张、信息、删除），
2 秒不动自动隐藏。没有编辑、管理类按钮。

## Python 版（不运行 exe、不要管理员）

`Flick.dll` 和 `Flick.exe` 编自同一份 C++ 代码（`src/main.cpp` 和 `src/dllmain.cpp` 都只调用 `src/entry.cpp`），
`python/flick.pyw` 只用标准库 `ctypes` 把 DLL 加载进 `pythonw.exe`。所以界面、交互、速度都和 exe 一模一样，
适合不让运行陌生 exe 的电脑。不需要 PySide 或其他 pip 包，Python 3.8+ 即可。

```bat
:: Flick.dll 和 flick.pyw 放在同一个文件夹
pythonw flick.pyw 图片.jpg
python  flick.pyw --register      :: 文件关联，命令为 pythonw -I -S flick.pyw "%1"，只写 HKCU
python  flick.pyw --unregister
```

和 exe 版的差别：

- DLL 没有自己的清单，每显示器 DPI v2 和任务栏分组 ID 由 `flick_run` 在建窗口前用 API 设置，效果相同。
- 启动多一次 Python 解释器：热启动首帧约慢 15 ms（实测 153 ms 对 140 ms），冷启动视磁盘缓存而定。
- 固定到任务栏会固定成 pythonw，建议用文件关联或快捷方式启动。
- 若 IT 策略开了 AppLocker 的 **DLL 规则**（少见），未签名 DLL 一样会被拦。

## Windows 上验收

1. 把 `build/win-release/Flick.exe` 拷到 Windows 10/11，任意目录即可，无需安装。
2. 打开图片：`Flick.exe D:\photos\IMG_0001.jpg`，或在资源管理器里"打开方式"选它。
3. 计时：先设环境变量再启动，打点写到 `%TEMP%\flick-trace.log`：

   ```bat
   set FLICK_TRACE=1
   Flick.exe D:\photos\IMG_0001.jpg
   ```

   关键行：`FIRST IMAGE FRAME presented at … ms since process start`（含进程加载）、
   `switch to … in … ms`（翻页延迟）、每张图的 `decode … ms, upload … ms (worker|ui)`、`renderer init … ms`、
   `folder: N images, … ms`。

### v0.1 验收目标（需实机测）

| 指标 | 目标 |
|---|---|
| 本地 JPEG 热启动首帧（从进程创建算起） | ≤ 200 ms |
| 已预取图片切换 | ≤ 50 ms |
| 缩放、拖动 | 60 FPS 无掉帧 |

还要逐项看：125%/150%/200% 缩放的显示器、多显示器之间、竖拍 EXIF 照片、中文长文件名、
PNG 透明图、核显/独显/远程桌面（WARP 回退）。

## v0.1 已知限制

- 无色彩管理（ICC 配置文件不生效，广色域屏上照片会偏艳）。
- 超过 GPU 最大纹理尺寸（通常 16384）的图按上限缩小显示，暂不分块。
- GIF 动画按帧时长循环播放；单张动图的帧最多占 512 MB 内存，超长的只播前面部分。
- SVG 用 Direct2D 栅格化后显示（长边 1024–4096 像素），放大超过位图分辨率时停下来按矢量重画；只支持 Direct2D 的 SVG 子集，`<text>` 文字、滤镜等画不出来。
- HEIC/AVIF/WebP/JXL 依赖系统是否装了对应的 Windows 编解码扩展。
- 文件关联需运行一次 `Flick.exe --register`（只写当前用户注册表）；
  Win10 不允许程序自己设为默认，最后要在"设置 → 默认应用"里选 Flick。`--unregister` 撤销；后面加 `--quiet` 不弹对话框。
  注册后，以 Flick 为默认程序的图片文件显示 Flick 自带的文件类型图标。

## 来源与许可

全部代码按微软公开文档从零编写，见 [docs/CLEAN-ROOM.md](docs/CLEAN-ROOM.md)。
