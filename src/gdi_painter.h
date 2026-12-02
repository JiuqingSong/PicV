#pragma once
#include <windows.h>

#include "image.h"
#include "layout.h"

namespace picv {

// 用 GDI 画一帧。只在 GPU 设备就绪之前使用：GDI 不需要加载显卡驱动，
// 可以让第一帧比 Direct2D 早约 100 ms 出现。
void PaintWithGdi(HDC hdc, int clientW, int clientH, const Image* image,
                  const Placement& place, UINT dpi);

}  // namespace picv
