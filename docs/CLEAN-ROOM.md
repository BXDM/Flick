# 来源规则（避免版权纠纷）

## 原则

**借鉴的是思路，不是代码。** 本仓库的每一行代码都是对照 Microsoft Learn 上的公开 API 文档
（Win32、Direct2D、DirectComposition、DXGI、WIC、DirectWrite）从零写的。

## 可以做

- 看其他看图软件的**用户可见行为**（操作手感、界面布局、按键习惯），自己重新实现。
  Picasa 照片查看器的交互习惯就是这样借鉴的。
- 参考文章、博客里描述的**通用技术思路**，例如"先出适应屏幕的预览再补原图"、
  "缩放只改矩阵不重新解码"、"预取前后图片"、"JPEG 用 DCT 域缩小"。这些属于思想和方法，不受著作权保护。
- 使用 Windows 系统 API、系统组件和系统字体。
- 依赖许可宽松（MIT/BSD/Apache/zlib）的第三方库：作为独立依赖引入，保留其许可证文件，
  并在本文件下方登记。
- 使用许可宽松（MIT/ISC/Apache）的开源图标库的原始 SVG 文件：原样放进 `src/res/icons/`，
  附带其许可证文件，固定版本，并在本文件下方登记。只用一套图标库，保持风格统一。

## 不要做

- 不复制、不改写、不逐段"翻译" GPL/LGPL/AGPL 项目的源码（例如 FlyPhotos、Minimal Image Viewer），
  也不要开着它们的源码对照着写。
- 不复制 MIT 等宽松许可项目的代码片段进本仓库。要用就整库作为依赖引入，按上一节登记。
- 不使用其他**软件**的图标、图片、界面资源文件（从别的程序里提取的图标、截图等）。
  图标只来自上面登记的开源图标库，或自己绘制（如 `tools/icon_tool.cpp` 生成的软件图标、`tools/filetype_icons.cpp` 生成的文件类型图标）。
- 不使用 "Picasa" 等商标作为产品名或界面文字。

## 补缺的系统声明

`src/decoder.cpp` 里的 `kt_IWICBitmapSourceTransform` 是 Windows SDK 公开接口
`IWICBitmapSourceTransform` 的 ABI 声明（方法顺序和 IID 见 Microsoft Learn）。
补它是因为 mingw-w64 头文件里没有。接口声明属于互操作所需的事实信息，不是从任何项目复制的代码。

## 构建工具

- llvm-mingw（Apache-2.0 WITH LLVM-exception / mingw-w64 运行时为 ZPL 与公有领域）：只用于编译，
  不随产物分发源码；libc++/libunwind 静态链接进 exe，其许可允许二进制分发且无需附带源码。

## 第三方依赖登记

| 名称 | 版本 | 许可 | 用途 | 位置 |
|---|---|---|---|---|
| [Phosphor Icons](https://github.com/phosphor-icons/core) | 2.1.1（npm `@phosphor-icons/core`） | MIT | 光标（张开手 / 握拳 / 指向手）、工具条图标、软件图标中的图片图形 | `src/res/icons/*.svg`，许可证 `src/res/icons/LICENSE-phosphor.txt` |

SVG 以 RCDATA 资源嵌进 exe，运行时用 Direct2D SVG 渲染（`src/svgicon.cpp`）。
软件图标 `src/res/app.ico` 由 `tools/icon_tool.cpp` 矢量绘制生成：造型和配色参考用户在 Flaticon 上选定的一枚
"图片上传"图标，去掉了上传角标、改成横向卡片后重新绘制（不含原图文件）。
Flaticon 免费图标要求署名，**待补：原图标链接与作者**，补齐后写进本表和程序"关于"信息。

文件类型图标不自带：`--register` 时沿用系统给各扩展名配的图标（`imageres.dll` 里的系统资源，按引用使用，不复制）。
