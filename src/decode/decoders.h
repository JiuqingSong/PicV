#pragma once
#include <memory>

#include "decoder.h"

// 各格式解码器的工厂函数（实现在 decode_*.cpp）。
namespace picv {

std::unique_ptr<ImageDecoder> NewJpegDecoder();
std::unique_ptr<ImageDecoder> NewPngDecoder();
std::unique_ptr<ImageDecoder> NewGifDecoder();
std::unique_ptr<ImageDecoder> NewWebPDecoder();
std::unique_ptr<ImageDecoder> NewAvifDecoder();
std::unique_ptr<ImageDecoder> NewHeifDecoder();
std::unique_ptr<ImageDecoder> NewJxlDecoder();
std::unique_ptr<AnimationDecoder> NewApngAnimation(std::shared_ptr<FileBytes> file);
std::unique_ptr<ImageDecoder> NewRawDecoder();
std::unique_ptr<ImageDecoder> NewPsdDecoder();
std::unique_ptr<ImageDecoder> NewSvgDecoder();
// 系统 WIC：BMP、TIFF、ICO、JPEG XR，以及其他认不出的格式（交给系统已安装的编解码器试试）
std::unique_ptr<ImageDecoder> NewWicDecoder();

}  // namespace picv
