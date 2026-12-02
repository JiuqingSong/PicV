#pragma once
#include <cstddef>
#include <cstdint>

namespace picv {

// 从 TIFF 格式的 EXIF 数据块中读取方向（标签 0x0112）。没有或无效时返回 1。
uint8_t ExifOrientationFromTiff(const uint8_t* tiff, size_t size);

// 在 JPEG 文件中找到 APP1 "Exif" 段，返回其中 TIFF 数据的位置；没有则返回 nullptr。
const uint8_t* FindJpegExif(const uint8_t* jpeg, size_t size, size_t& tiffSize);

// EXIF 数据块（可能带 "Exif\0\0" 前缀）中的方向。
uint8_t ExifOrientation(const uint8_t* exif, size_t size);

}  // namespace picv
