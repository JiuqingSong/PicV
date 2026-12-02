#include "decoder.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>

#include "color.h"
#include "decoders.h"
#include "pixel_ops.h"

namespace picv {
namespace {

bool ReadWholeFile(const std::wstring& path, FileBytes& out, std::wstring& error) {
    // FILE_SHARE_DELETE：读取期间允许别的程序（或我们自己的 Delete）删除文件
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        error = GetLastError() == ERROR_FILE_NOT_FOUND ? L"文件不存在" : L"无法打开文件";
        return false;
    }
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(file, &size) != 0;
    if (ok && (size.QuadPart <= 0 || size.QuadPart > 0x7FFFFFFF)) {
        error = size.QuadPart <= 0 ? L"文件为空" : L"文件过大";
        ok = false;
    } else if (ok) {
        out.size = size_t(size.QuadPart);
        out.data.reset(new (std::nothrow) uint8_t[out.size]);
        if (!out.data) {
            error = L"内存不足";
            ok = false;
        }
        size_t done = 0;
        while (ok && done < out.size) {
            DWORD chunk = DWORD(std::min<size_t>(out.size - done, 64u << 20));
            DWORD read = 0;
            if (!ReadFile(file, out.data.get() + done, chunk, &read, nullptr) || read == 0) {
                error = L"读取文件失败";
                ok = false;
            }
            done += read;
        }
    }
    CloseHandle(file);
    return ok;
}

bool Starts(const uint8_t* d, size_t n, const char* sig, size_t len, size_t offset = 0) {
    return n >= offset + len && std::memcmp(d + offset, sig, len) == 0;
}

bool ExtensionIs(const std::wstring& path, std::initializer_list<const wchar_t*> exts) {
    const size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos) return false;
    const wchar_t* ext = path.c_str() + dot + 1;
    for (const wchar_t* e : exts) {
        if (_wcsicmp(ext, e) == 0) return true;
    }
    return false;
}

// ISO BMFF（AVIF/HEIF）：看 ftyp 的主品牌和兼容品牌
ImageFormat DetectBmff(const uint8_t* d, size_t n) {
    const size_t boxSize = std::min<size_t>(n, (size_t(d[0]) << 24) | (d[1] << 16) | (d[2] << 8) | d[3]);
    auto brandIs = [&](size_t off, const char* b) { return off + 4 <= boxSize && std::memcmp(d + off, b, 4) == 0; };
    if (brandIs(8, "avif") || brandIs(8, "avis")) return ImageFormat::Avif;
    for (size_t off = 16; off + 4 <= boxSize; off += 4) {
        if (brandIs(off, "avif") || brandIs(off, "avis")) return ImageFormat::Avif;
    }
    static const char* heif[] = {"heic", "heix", "hevc", "hevx", "heim", "heis", "hevm", "hevs", "mif1", "msf1"};
    for (const char* b : heif) {
        if (brandIs(8, b)) return ImageFormat::Heif;
    }
    return ImageFormat::Unknown;
}

ImageFormat DetectFormat(const uint8_t* d, size_t n, const std::wstring& path) {
    // RAW 大多是 TIFF 结构（或 ISO BMFF 等），只能靠扩展名区分，所以最先判断
    if (ExtensionIs(path, {L"dng", L"cr2", L"cr3", L"crw", L"nef", L"nrw", L"arw", L"srf", L"sr2", L"orf", L"rw2",
                           L"raf", L"pef", L"srw", L"rwl", L"x3f", L"3fr", L"erf", L"kdc", L"dcr", L"mrw", L"mos",
                           L"iiq", L"mef"})) {
        return ImageFormat::Raw;
    }
    if (Starts(d, n, "\xFF\xD8\xFF", 3)) return ImageFormat::Jpeg;
    if (Starts(d, n, "\x89PNG\r\n\x1A\n", 8)) return ImageFormat::Png;
    if (Starts(d, n, "GIF8", 4)) return ImageFormat::Gif;
    if (Starts(d, n, "RIFF", 4) && Starts(d, n, "WEBP", 4, 8)) return ImageFormat::WebP;
    if (Starts(d, n, "ftyp", 4, 4)) {
        ImageFormat f = DetectBmff(d, n);
        if (f != ImageFormat::Unknown) return f;
    }
    if (Starts(d, n, "\xFF\x0A", 2) || Starts(d, n, "\0\0\0\x0CJXL \x0D\x0A\x87\x0A", 12)) {
        return ImageFormat::Jxl;
    }
    if (Starts(d, n, "BM", 2)) return ImageFormat::Bmp;
    if (Starts(d, n, "II*\0", 4) || Starts(d, n, "MM\0*", 4)) return ImageFormat::Tiff;
    if (Starts(d, n, "\0\0\1\0", 4) || Starts(d, n, "\0\0\2\0", 4)) return ImageFormat::Ico;
    if (Starts(d, n, "II\xBC", 3)) return ImageFormat::Jxr;
    if (Starts(d, n, "8BPS", 4)) return ImageFormat::Psd;
    if (ExtensionIs(path, {L"svg", L"svgz"})) return ImageFormat::Svg;
    return ImageFormat::Unknown;
}

std::unique_ptr<ImageDecoder> CreateDecoder(ImageFormat format) {
    switch (format) {
        case ImageFormat::Jpeg: return NewJpegDecoder();
        case ImageFormat::Png:  return NewPngDecoder();
        case ImageFormat::Gif:  return NewGifDecoder();
        case ImageFormat::WebP: return NewWebPDecoder();
        case ImageFormat::Avif: return NewAvifDecoder();
        case ImageFormat::Heif: return NewHeifDecoder();
        case ImageFormat::Jxl:  return NewJxlDecoder();
        case ImageFormat::Raw:  return NewRawDecoder();
        case ImageFormat::Psd:  return NewPsdDecoder();
        case ImageFormat::Svg:  return NewSvgDecoder();
        default:                return NewWicDecoder();
    }
}

}  // namespace

const wchar_t* FormatName(ImageFormat f) {
    switch (f) {
        case ImageFormat::Jpeg: return L"JPEG";
        case ImageFormat::Png:  return L"PNG";
        case ImageFormat::Gif:  return L"GIF";
        case ImageFormat::WebP: return L"WebP";
        case ImageFormat::Avif: return L"AVIF";
        case ImageFormat::Heif: return L"HEIF";
        case ImageFormat::Jxl:  return L"JPEG XL";
        case ImageFormat::Bmp:  return L"BMP";
        case ImageFormat::Tiff: return L"TIFF";
        case ImageFormat::Ico:  return L"ICO";
        case ImageFormat::Jxr:  return L"JPEG XR";
        case ImageFormat::Psd:  return L"PSD";
        case ImageFormat::Svg:  return L"SVG";
        case ImageFormat::Raw:  return L"RAW";
        default:                return L"其他";
    }
}

std::vector<MetaField> ImageDecoder::Metadata() {
    const std::vector<uint8_t> exif = ExifData();
    return ParseExifFields(exif.data(), exif.size());
}

bool EnsureImage(Image& image, uint32_t w, uint32_t h) {
    if (image && image.width == w && image.height == h) return true;
    return AllocateImage(image, w, h);
}

void PrepareForDisplay(Image& image, const std::vector<uint8_t>& icc, uint16_t cicpPrimaries,
                       uint16_t cicpTransfer, bool hasAlpha) {
    if (!icc.empty()) {
        IccToSrgb(image, icc.data(), icc.size());
    } else if (cicpPrimaries || cicpTransfer) {
        CicpToSrgb(image, cicpPrimaries, cicpTransfer);
    }
    if (hasAlpha) Premultiply(image);
}

std::unique_ptr<ImageDecoder> ImageDecoder::Open(const std::wstring& path, std::wstring& error) {
    auto file = std::make_shared<FileBytes>();
    if (!ReadWholeFile(path, *file, error)) return nullptr;
    return OpenBytes(std::move(file), path, error);
}

std::unique_ptr<ImageDecoder> ImageDecoder::OpenBytes(std::shared_ptr<FileBytes> file, const std::wstring& path,
                                                      std::wstring& error) {
    const ImageFormat format = DetectFormat(file->data.get(), file->size, path);
    std::unique_ptr<ImageDecoder> decoder = CreateDecoder(format);
    decoder->path_ = path;
    decoder->file_ = std::move(file);
    decoder->info_.format = format;
    if (!decoder->ReadHeader(error)) return nullptr;
    if (decoder->info_.width == 0 || decoder->info_.height == 0) {
        error = L"图像尺寸为 0";
        return nullptr;
    }
    return decoder;
}

void ImageDecoder::SetStoredSize(uint32_t w, uint32_t h) {
    const bool swap = orientation_ >= 5 && orientation_ <= 8;
    info_.width = swap ? h : w;
    info_.height = swap ? w : h;
}

bool ImageDecoder::Decode(uint32_t boxW, uint32_t boxH, Image& out, std::wstring& error,
                          bool fastResize) {
    const bool swap = orientation_ >= 5 && orientation_ <= 8;
    uint32_t storedBoxW = swap ? boxH : boxW;
    uint32_t storedBoxH = swap ? boxW : boxH;
    // 像素数超过上限的巨图按比例缩小解码（大图本身由渲染器分块显示，不受显卡纹理尺寸限制）
    const uint64_t pixels = uint64_t(info_.width) * info_.height;
    if (pixels > kMaxDecodePixels) {
        const double s = std::sqrt(double(kMaxDecodePixels) / double(pixels));
        const uint32_t sw = uint32_t((swap ? info_.height : info_.width) * s);
        const uint32_t sh = uint32_t((swap ? info_.width : info_.height) * s);
        storedBoxW = storedBoxW ? std::min(storedBoxW, sw) : sw;
        storedBoxH = storedBoxH ? std::min(storedBoxH, sh) : sh;
    }

    RawFrame frame;
    if (!DecodeFrame(storedBoxW, storedBoxH, frame, error)) return false;
    Image& img = frame.image;
    if (!frame.premultiplied) {
        PrepareForDisplay(img, frame.icc, frame.cicpPrimaries, frame.cicpTransfer, info_.hasAlpha);
    }

    uint32_t w, h;
    FitInBox(img.width, img.height, storedBoxW, storedBoxH, w, h);
    if (w < img.width || h < img.height) {
        Image small;
        if (!ResizeImage(img, w, h, small, fastResize)) {
            error = L"内存不足";
            return false;
        }
        img = std::move(small);
    }
    img.hasAlpha = info_.hasAlpha;
    img.orientation = orientation_;
    out = std::move(img);
    return true;
}

}  // namespace picv
