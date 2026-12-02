#pragma once
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

// GDI 和 Direct2D 两条绘制路径共用的颜色与尺寸，保证切换时画面一致。
namespace picv {

constexpr uint32_t kBackground = 0xFF202020;  // BGRA
constexpr uint32_t kCheckerLight = 0xFFFFFFFF;
constexpr uint32_t kCheckerDark = 0xFFCCCCCC;
constexpr float kCheckerCellDips = 8.f;

inline int CheckerCellPixels(UINT dpi) {
    return std::max(1, int(std::lround(kCheckerCellDips * dpi / 96.f)));
}

}  // namespace picv
