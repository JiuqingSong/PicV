#pragma once
#include <vector>

namespace picv {

// 按扩展名判断是否为要浏览的图片文件。
bool IsSupportedImageFile(const wchar_t* fileName);

// 支持的全部扩展名（不含点，小写），用于注册文件关联。
std::vector<const wchar_t*> SupportedExtensions();

}  // namespace picv
