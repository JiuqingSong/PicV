#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace picv {

struct Placement {
    float x = 0, y = 0, w = 0, h = 0;  // 客户区像素坐标，已对齐到整像素
    float scale = 1;                   // 显示尺寸 / 原图尺寸
};

// 适合窗口：大图缩小，小图按原尺寸；居中。
inline Placement FitToWindow(uint32_t imageW, uint32_t imageH, float clientW, float clientH) {
    Placement p;
    if (imageW == 0 || imageH == 0 || clientW <= 0 || clientH <= 0) return p;
    p.scale = std::min({1.f, clientW / imageW, clientH / imageH});
    p.w = std::max(1.f, std::round(imageW * p.scale));
    p.h = std::max(1.f, std::round(imageH * p.scale));
    p.x = std::floor((clientW - p.w) / 2);
    p.y = std::floor((clientH - p.h) / 2);
    return p;
}

}  // namespace picv
