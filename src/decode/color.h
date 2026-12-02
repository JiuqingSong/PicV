#pragma once
#include <cstddef>
#include <cstdint>

#include "../image.h"

// 颜色管理（Little CMS 2）：把各种色彩空间的图片转换到 sRGB 显示。
// 输入输出都是未预乘的 BGRA，就地转换；大图按行分给多个线程。
namespace picv {

// 按嵌入的 ICC 配置文件转换。ICC 本身就是 sRGB、不是 RGB 配置文件或无效时不做处理。
void IccToSrgb(Image& bgra, const uint8_t* icc, size_t size);

// 按 CICP（ITU-T H.273，即 AVIF/HEIF 的 nclx）色彩信息转换。
// 已是 sRGB/BT.709 或不支持的组合（如 HDR 的 PQ/HLG）时不做处理。
void CicpToSrgb(Image& bgra, uint16_t primaries, uint16_t transfer);

// CMYK（每像素 4 字节）→ 未预乘 BGRA。inverted 表示 Adobe 风格的反相 CMYK。
bool CmykToBgra(const uint8_t* cmyk, size_t cmykStride, uint32_t w, uint32_t h, bool inverted,
                const uint8_t* icc, size_t iccSize, Image& out);

}  // namespace picv
