#pragma once
#include <cstdint>
#include <memory>

namespace picv {

// 解码后的位图：32 位预乘 BGRA（Direct2D 可直接使用的格式）。
struct Image {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride = 0;
    // 用 unique_ptr<uint8_t[]> 而不是 vector：避免对几百 MB 的缓冲区做无用的清零
    std::unique_ptr<uint8_t[]> pixels;
    bool hasAlpha = false;

    explicit operator bool() const { return pixels != nullptr; }
};

}  // namespace picv
