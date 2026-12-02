#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "../decode/decoder.h"
#include "../image.h"

namespace picv {

// 另存为支持的格式
bool CanEncode(ImageFormat format);
bool FormatSupportsAlpha(ImageFormat format);
bool FormatSupportsExif(ImageFormat format);
bool FormatHasQuality(ImageFormat format);    // 有"质量"参数（有损）
bool FormatSupportsLossless(ImageFormat format);
const wchar_t* FormatExtension(ImageFormat format);  // 不含点，如 L"jpg"

struct EncodeOptions {
    ImageFormat format = ImageFormat::Jpeg;
    int quality = 90;        // 1–100（JPEG/WebP/AVIF/JXL）
    int pngLevel = 6;        // 0–9（PNG）
    bool lossless = false;   // WebP / JPEG XL
    std::vector<uint8_t> exif;  // 要写入的 EXIF（从 TIFF 头开始，方向已改为 1）；空则不写
};

// 编码已转正、预乘 alpha 的图片，写入 path（先写临时文件再替换，覆盖正在查看的原图也安全）。
// 不支持透明的格式（JPEG）把透明部分铺在白色上。
bool EncodeToFile(const Image& image, const EncodeOptions& options, const std::wstring& path, std::wstring& error);

}  // namespace picv
