// 测试用：picv --probe <输出目录> <文件...>
// 逐个解码（与正常显示相同的流程），把转正后的结果存为 PNG，并把格式、尺寸、方向、耗时等写入 probe.log。
#include "probe.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <cstdio>

#include "decode/decoder.h"
#include "decode/pixel_ops.h"

using Microsoft::WRL::ComPtr;

namespace picv {
namespace {

const wchar_t* FormatName(ImageFormat f) {
    switch (f) {
        case ImageFormat::Jpeg: return L"JPEG";
        case ImageFormat::Png:  return L"PNG";
        case ImageFormat::Gif:  return L"GIF";
        case ImageFormat::WebP: return L"WebP";
        case ImageFormat::Avif: return L"AVIF";
        case ImageFormat::Heif: return L"HEIF";
        case ImageFormat::Jxl:  return L"JXL";
        case ImageFormat::Bmp:  return L"BMP";
        case ImageFormat::Tiff: return L"TIFF";
        case ImageFormat::Ico:  return L"ICO";
        case ImageFormat::Jxr:  return L"JXR";
        case ImageFormat::Psd:  return L"PSD";
        case ImageFormat::Svg:  return L"SVG";
        case ImageFormat::Raw:  return L"RAW";
        default:                return L"?";
    }
}

bool SavePng(const Image& img, const std::wstring& path) {
    ComPtr<IWICImagingFactory> f;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> enc;
    ComPtr<IWICBitmapFrameEncode> frame;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f))) ||
        FAILED(f->CreateStream(&stream)) || FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) ||
        FAILED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) ||
        FAILED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache)) ||
        FAILED(enc->CreateNewFrame(&frame, nullptr)) || FAILED(frame->Initialize(nullptr)) ||
        FAILED(frame->SetSize(img.width, img.height))) {
        return false;
    }
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppPBGRA;
    frame->SetPixelFormat(&fmt);
    return SUCCEEDED(frame->WritePixels(img.height, img.stride, img.stride * img.height, img.pixels.get())) &&
           SUCCEEDED(frame->Commit()) && SUCCEEDED(enc->Commit());
}

}  // namespace

int RunProbe(const std::wstring& outDir, const std::vector<std::wstring>& files) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    CreateDirectoryW(outDir.c_str(), nullptr);
    FILE* log = nullptr;
    if (_wfopen_s(&log, (outDir + L"\\probe.log").c_str(), L"w, ccs=UTF-8") != 0 || !log) return 1;
    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);
    for (const auto& path : files) {
        const std::wstring name = path.substr(path.find_last_of(L"\\/") + 1);
        LARGE_INTEGER t0, t1;
        QueryPerformanceCounter(&t0);
        std::wstring error;
        Image img;
        auto dec = ImageDecoder::Open(path, error);
        const bool ok = dec && dec->Decode(0, 0, img, error);
        QueryPerformanceCounter(&t1);
        const double ms = double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(freq.QuadPart);
        if (!ok) {
            fwprintf(log, L"%-28s 失败：%s\n", name.c_str(), error.c_str());
            continue;
        }
        const ImageInfo& info = dec->Info();
        fwprintf(log, L"%-28s %-5s %5u×%-5u 方向=%u 透明=%d 动画=%d 位图=%u×%u %7.1f ms\n", name.c_str(),
                 FormatName(info.format), info.width, info.height, img.orientation, info.hasAlpha ? 1 : 0,
                 info.animated ? 1 : 0, img.width, img.height, ms);
        Image oriented;
        const Image* out = &img;
        if (img.orientation != 1 && OrientImage(img, oriented)) out = &oriented;
        SavePng(*out, outDir + L"\\" + name + L".png");
    }
    fclose(log);
    return 0;
}

}  // namespace picv
