#pragma once

namespace picv {

// 按扩展名判断是否为要浏览的图片文件（M2 接入更多解码器时扩充）。
bool IsSupportedImageFile(const wchar_t* fileName);

}  // namespace picv
