#pragma once
#include <cstdint>

#include "../image.h"

// 像素处理的公共函数。
namespace picv {

// 分配 w×h 的 32 位位图（不清零）。失败（内存不足或过大）返回 false。
bool AllocateImage(Image& image, uint32_t w, uint32_t h);
// RGBA ↔ BGRA
void SwapRedBlue(Image& image);
// 未预乘 → 预乘
void Premultiply(Image& image);
// 预乘 → 未预乘
void Unpremultiply(Image& image);
// 缩放预乘 BGRA 位图。默认用高质量滤镜；fast 用盒式滤镜（快约 3 倍，用于很快会被替换的预览图）。
bool ResizeImage(const Image& src, uint32_t w, uint32_t h, Image& dst, bool fast = false);
// 按 orientation 旋转/翻转像素，得到 orientation 为 1 的新位图。
bool OrientImage(const Image& src, Image& dst);
// 等比缩小到能放进 boxW×boxH（0 表示该方向不限），不放大。
void FitInBox(uint32_t w, uint32_t h, uint32_t boxW, uint32_t boxH, uint32_t& outW,
              uint32_t& outH);

}  // namespace picv
