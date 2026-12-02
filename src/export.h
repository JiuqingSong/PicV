#pragma once
#include <windows.h>
#include <objidl.h>

#include <memory>
#include <string>

#include "image.h"

// 把解码后的图片交给外部（剪贴板、壁纸、打印）：转正、编码为 JPEG/PNG。用系统 WIC 编码器。
namespace picv {

enum class ExportFormat { Jpeg, Png };

// 转正后的副本（仍为预乘 alpha）
std::shared_ptr<const Image> OrientedCopy(const std::shared_ptr<const Image>& image);

// 编码写入流。JPEG：透明部分铺在黑色上（即直接使用预乘值）；PNG：保留透明。image 必须已转正。
bool EncodeImage(const std::shared_ptr<const Image>& image, ExportFormat format, float jpegQuality, IStream* stream);
bool SaveImage(const std::shared_ptr<const Image>& image, ExportFormat format, float jpegQuality,
               const std::wstring& path);

// %LOCALAPPDATA%\picv\<sub>（不存在则创建），末尾不带反斜杠
std::wstring AppDataDir(const wchar_t* sub = nullptr);

}  // namespace picv
