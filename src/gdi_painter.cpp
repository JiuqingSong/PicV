#include "gdi_painter.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "theme.h"

namespace picv {
namespace {

COLORREF ToColorRef(uint32_t bgra) {
    return RGB((bgra >> 16) & 0xFF, (bgra >> 8) & 0xFF, bgra & 0xFF);
}

HBRUSH CreateCheckerBrush(HDC hdc, int cell) {
    HDC dc = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, cell * 2, cell * 2);
    HGDIOBJ old = SelectObject(dc, bmp);
    HBRUSH light = CreateSolidBrush(ToColorRef(kCheckerLight));
    HBRUSH dark = CreateSolidBrush(ToColorRef(kCheckerDark));
    RECT r{0, 0, cell * 2, cell * 2};
    FillRect(dc, &r, light);
    r = {cell, 0, cell * 2, cell};
    FillRect(dc, &r, dark);
    r = {0, cell, cell, cell * 2};
    FillRect(dc, &r, dark);
    DeleteObject(light);
    DeleteObject(dark);
    SelectObject(dc, old);
    DeleteDC(dc);
    HBRUSH brush = CreatePatternBrush(bmp);
    DeleteObject(bmp);
    return brush;
}

BITMAPINFO MakeBitmapInfo(const Image& image) {
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = LONG(image.width);
    bi.bmiHeader.biHeight = -LONG(image.height);  // 自上而下
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    return bi;
}

void DrawImage(HDC dc, const Image& image, const RECT& dest) {
    const int dw = dest.right - dest.left;
    const int dh = dest.bottom - dest.top;
    BITMAPINFO bi = MakeBitmapInfo(image);
    if (!image.hasAlpha) {
        if (std::abs(dw - int(image.width)) <= 2 && std::abs(dh - int(image.height)) <= 2) {
            // 尺寸一致（预览图如此，最多因取整差 1–2 像素）：直接复制像素，比缩放快得多
            SetDIBitsToDevice(dc, dest.left, dest.top, std::min<DWORD>(dw, image.width),
                              std::min<DWORD>(dh, image.height), 0, 0, 0, image.height,
                              image.pixels.get(), &bi, DIB_RGB_COLORS);
            return;
        }
        SetStretchBltMode(dc, HALFTONE);
        SetBrushOrgEx(dc, 0, 0, nullptr);
        StretchDIBits(dc, dest.left, dest.top, dw, dh, 0, 0, int(image.width), int(image.height),
                      image.pixels.get(), &bi, DIB_RGB_COLORS, SRCCOPY);
        return;
    }
    // 预乘 alpha 的图用 AlphaBlend 叠加在棋盘格上
    void* bits = nullptr;
    HBITMAP section = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!section) return;
    for (uint32_t y = 0; y < image.height; ++y) {
        std::memcpy(static_cast<uint8_t*>(bits) + size_t(y) * image.width * 4,
                    image.pixels.get() + size_t(y) * image.stride, size_t(image.width) * 4);
    }
    HDC src = CreateCompatibleDC(dc);
    HGDIOBJ old = SelectObject(src, section);
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    AlphaBlend(dc, dest.left, dest.top, dw, dh, src, 0, 0, int(image.width), int(image.height),
               blend);
    SelectObject(src, old);
    DeleteDC(src);
    DeleteObject(section);
}

}  // namespace

void PaintWithGdi(HDC hdc, int clientW, int clientH, const Image* image,
                  const Placement& place, UINT dpi) {
    if (clientW <= 0 || clientH <= 0) return;
    // 直接画到窗口上，不用双缓冲：第一帧时窗口还处于隐藏（cloak）状态不会闪烁，
    // 背景只画图片四周，与图片不重叠。省去整窗口大小的缓冲区分配、填充和复制（大窗口约 5 ms）。
    HBRUSH bg = CreateSolidBrush(ToColorRef(kBackground));
    const bool hasImage = image && *image && place.w > 0;
    if (!hasImage) {
        RECT all{0, 0, clientW, clientH};
        FillRect(hdc, &all, bg);
        DeleteObject(bg);
        return;
    }
    const RECT dest{LONG(place.x), LONG(place.y), LONG(place.x + place.w), LONG(place.y + place.h)};
    const RECT bands[4] = {{0, 0, clientW, dest.top},
                           {0, dest.bottom, clientW, clientH},
                           {0, dest.top, dest.left, dest.bottom},
                           {dest.right, dest.top, clientW, dest.bottom}};
    for (const RECT& r : bands) {
        if (r.right > r.left && r.bottom > r.top) FillRect(hdc, &r, bg);
    }
    DeleteObject(bg);

    if (image->hasAlpha) {
        HBRUSH checker = CreateCheckerBrush(hdc, CheckerCellPixels(dpi));
        SetBrushOrgEx(hdc, 0, 0, nullptr);  // 棋盘格固定在窗口坐标上
        FillRect(hdc, &dest, checker);
        DeleteObject(checker);
    }
    DrawImage(hdc, *image, dest);
}

}  // namespace picv
