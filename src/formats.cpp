#include "formats.h"

#include <cwchar>

namespace picv {
namespace {

constexpr const wchar_t* kExtensions[] = {
    L"jpg", L"jpeg", L"jpe", L"jfif", L"png", L"apng", L"gif", L"bmp", L"dib", L"tif", L"tiff",
    L"ico", L"cur", L"webp", L"avif", L"heic", L"heif", L"hif", L"jxl", L"jxr", L"wdp",
};

}  // namespace

bool IsSupportedImageFile(const wchar_t* fileName) {
    const wchar_t* dot = wcsrchr(fileName, L'.');
    if (!dot) return false;
    ++dot;
    for (const wchar_t* ext : kExtensions) {
        if (_wcsicmp(dot, ext) == 0) return true;
    }
    return false;
}

}  // namespace picv
