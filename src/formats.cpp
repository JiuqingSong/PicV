#include "formats.h"

#include <cwchar>
#include <iterator>

namespace picv {
namespace {

constexpr const wchar_t* kExtensions[] = {
    L"jpg", L"jpeg", L"jpe", L"jfif", L"png", L"apng", L"gif", L"bmp", L"dib", L"tif", L"tiff",
    L"ico", L"cur", L"webp", L"avif", L"heic", L"heif", L"hif", L"jxl", L"jxr", L"wdp",
    L"psd", L"psb", L"svg", L"svgz",
    // RAW
    L"dng", L"cr2", L"cr3", L"crw", L"nef", L"nrw", L"arw", L"srf", L"sr2", L"orf", L"rw2", L"raf",
    L"pef", L"srw", L"rwl", L"x3f", L"3fr", L"erf", L"kdc", L"dcr", L"mrw", L"mos", L"iiq", L"mef",
};

}  // namespace

std::vector<const wchar_t*> SupportedExtensions() {
    return std::vector<const wchar_t*>(std::begin(kExtensions), std::end(kExtensions));
}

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
