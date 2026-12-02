#pragma once
#include <cstdint>
#include <memory>

namespace picv {

// 解码后的位图：32 位 BGRA。除解码过程中的中间结果外，一律为预乘 alpha（Direct2D 直接可用）。
struct Image {
    uint32_t width = 0;   // 位图（未转正）尺寸
    uint32_t height = 0;
    uint32_t stride = 0;
    // 用 unique_ptr<uint8_t[]> 而不是 vector：避免对几百 MB 的缓冲区做无用的清零
    std::unique_ptr<uint8_t[]> pixels;
    bool hasAlpha = false;
    // EXIF 方向（1–8）。像素按文件中的方向存放，显示时由渲染器转正，省去 CPU 旋转。
    uint8_t orientation = 1;

    explicit operator bool() const { return pixels != nullptr; }
    bool SwapsAxes() const { return orientation >= 5 && orientation <= 8; }
    // 转正后的尺寸
    uint32_t DisplayWidth() const { return SwapsAxes() ? height : width; }
    uint32_t DisplayHeight() const { return SwapsAxes() ? width : height; }
    uint8_t* Row(uint32_t y) { return pixels.get() + size_t(y) * stride; }
    const uint8_t* Row(uint32_t y) const { return pixels.get() + size_t(y) * stride; }
};

}  // namespace picv
