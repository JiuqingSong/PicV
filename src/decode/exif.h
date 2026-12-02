#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace picv {

// 从 TIFF 格式的 EXIF 数据块中读取方向（标签 0x0112）。没有或无效时返回 1。
uint8_t ExifOrientationFromTiff(const uint8_t* tiff, size_t size);

// 在 JPEG 文件中找到 APP1 "Exif" 段，返回其中 TIFF 数据的位置；没有则返回 nullptr。
const uint8_t* FindJpegExif(const uint8_t* jpeg, size_t size, size_t& tiffSize);

// EXIF 数据块（可能带 "Exif\0\0" 前缀）中的方向。
uint8_t ExifOrientation(const uint8_t* exif, size_t size);

// 各格式中的 EXIF 块前面可能有 "Exif\0\0" 或 4 字节偏移量：找到 TIFF 头，返回从它开始的数据。
std::vector<uint8_t> NormalizeExif(const uint8_t* data, size_t size);

// 把 EXIF 中的方向标签改为 1（另存为时像素已转正）。没有该标签时不变。
void ResetExifOrientation(std::vector<uint8_t>& tiff);

// 信息面板中的一行
struct MetaField {
    std::wstring label;
    std::wstring value;
};

// 解析常用的 EXIF 字段（相机、镜头、曝光参数、GPS 等），按显示顺序返回。
std::vector<MetaField> ParseExifFields(const uint8_t* tiff, size_t size);

}  // namespace picv
