// SVG 图标（Phosphor，256×256 viewBox）：用 Direct2D 的 SVG 渲染（Win10 1703+），矢量、抗锯齿、任意 DPI。
#pragma once

#include <d2d1_3.h>

#include <cstdint>
#include <string_view>
#include <vector>

#include "common.h"

namespace kt {

// 读取嵌在 exe 里的 RCDATA 资源（SVG 文本）。
std::string_view resourceText(int id);

// 把 SVG 里的 currentColor 换成 color（如 "#FFFFFF"）后建文档。
ComPtr<ID2D1SvgDocument> loadSvg(ID2D1DeviceContext5* dc, std::string_view svg, const char* color);

// 把 256×256 的图标画进矩形 r。
void drawSvg(ID2D1DeviceContext5* dc, ID2D1SvgDocument* doc, D2D1_RECT_F r);

// 看图用：从内存里的 SVG 文件建文档，量出固有尺寸（数字 width/height；没有就用 viewBox；再没有按 512），
// 把文档视口设成这个尺寸、缺 viewBox 的补上。之后在 [0,w]×[0,h] 的用户坐标里绘制，用变换整体缩放。
HRESULT loadSvgImage(ID2D1DeviceContext5* dc, const void* data, size_t size, ComPtr<ID2D1SvgDocument>& doc,
                     D2D1_SIZE_F& intrinsic);

// 光标位图：白色实心剪影（fill）+ 深色细线稿（line），size×size，预乘 BGRA。
// glyph = 256 的图标框占光标边长的比例。
bool renderCursorPixels(std::string_view fill, std::string_view line, int size, float glyph,
                        std::vector<uint32_t>& out);

// hotX/hotY 是 256 图标坐标里的热点。
HCURSOR makeSvgCursor(std::string_view fill, std::string_view line, int size, float glyph, float hotX, float hotY);

}  // namespace kt
