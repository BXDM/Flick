// 右键菜单里的"复制"类操作：把当前图片 / 文件 / 路径放进剪贴板，以及在资源管理器里定位文件。
#pragma once

#include <d2d1_1.h>

#include <string>

#include "common.h"

namespace kt {

// 把显卡上的位图读回内存，按 turns（顺时针 90° 的次数）转正后放进剪贴板。
// 总是放 CF_DIBV5（系统会自动派生 CF_DIB/CF_BITMAP，画图、微信、QQ 等都能粘贴）；
// 带透明的图另外放一份 PNG，Word / Chrome / Photoshop 粘贴时能保留透明。
HRESULT copyImageToClipboard(HWND hwnd, ID2D1DeviceContext* dc, ID2D1Bitmap1* bmp, int turns);

// 复制文件本身（在资源管理器里 Ctrl+V 会粘贴出一份文件，聊天软件里粘贴是发文件）
bool copyFileToClipboard(HWND hwnd, const std::wstring& path);
bool copyTextToClipboard(HWND hwnd, const std::wstring& text);
// 打开所在文件夹并选中该文件
void showInExplorer(const std::wstring& path);

}  // namespace kt
