#include "decode_wic.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <mutex>
#include <new>

using Microsoft::WRL::ComPtr;

namespace picv {
namespace {

// WIC 工厂是线程安全的，全进程共享一个。
IWICImagingFactory* Factory() {
    static ComPtr<IWICImagingFactory> factory;
    static std::once_flag once;
    std::call_once(once, [] {
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                         IID_PPV_ARGS(&factory));
    });
    return factory.Get();
}

std::wstring HrText(const wchar_t* what, HRESULT hr) {
    wchar_t buf[128];
    swprintf_s(buf, L"%s失败 (0x%08X)", what, static_cast<unsigned>(hr));
    return buf;
}

bool FormatHasAlpha(IWICImagingFactory* factory, const WICPixelFormatGUID& format) {
    ComPtr<IWICComponentInfo> info;
    ComPtr<IWICPixelFormatInfo2> pixelInfo;
    BOOL transparent = TRUE;
    if (FAILED(factory->CreateComponentInfo(format, &info)) || FAILED(info.As(&pixelInfo)) ||
        FAILED(pixelInfo->SupportsTransparency(&transparent))) {
        return true;  // 不确定时按有透明处理，最多多画一块棋盘格
    }
    return transparent != FALSE;
}

}  // namespace

bool WicImageFile::Open(const std::wstring& path, std::wstring& error) {
    IWICImagingFactory* factory = Factory();
    if (!factory) {
        error = L"WIC 不可用";
        return false;
    }
    ComPtr<IWICBitmapDecoder> decoder;
    HRESULT hr = factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                                    WICDecodeMetadataCacheOnDemand, &decoder);
    if (FAILED(hr)) {
        error = HrText(L"打开或识别文件", hr);
        return false;
    }
    WICPixelFormatGUID format{};
    UINT w = 0, h = 0;
    if (FAILED(hr = decoder->GetFrame(0, &frame_)) || FAILED(hr = frame_->GetSize(&w, &h)) ||
        FAILED(hr = frame_->GetPixelFormat(&format))) {
        error = HrText(L"读取图像帧", hr);
        return false;
    }
    if (w == 0 || h == 0) {
        error = L"图像尺寸为 0";
        return false;
    }
    width_ = w;
    height_ = h;
    hasAlpha_ = FormatHasAlpha(factory, format);
    return true;
}

bool WicImageFile::Decode(uint32_t maxDim, Image& out, std::wstring& error) {
    if (width_ <= maxDim && height_ <= maxDim) {
        return CopyOut(frame_.Get(), width_, height_, out, error);
    }
    double s = std::min(double(maxDim) / width_, double(maxDim) / height_);
    return DecodeScaled(std::max(1u, uint32_t(width_ * s)), std::max(1u, uint32_t(height_ * s)),
                        out, error);
}

bool WicImageFile::DecodeScaled(uint32_t w, uint32_t h, Image& out, std::wstring& error) {
    ComPtr<IWICBitmapScaler> scaler;
    HRESULT hr;
    if (FAILED(hr = Factory()->CreateBitmapScaler(&scaler)) ||
        FAILED(hr = scaler->Initialize(frame_.Get(), w, h, WICBitmapInterpolationModeFant))) {
        error = HrText(L"缩放", hr);
        return false;
    }
    return CopyOut(scaler.Get(), w, h, out, error);
}

bool WicImageFile::CopyOut(IWICBitmapSource* source, uint32_t w, uint32_t h, Image& out,
                           std::wstring& error) {
    ComPtr<IWICFormatConverter> converter;
    HRESULT hr;
    if (FAILED(hr = Factory()->CreateFormatConverter(&converter)) ||
        FAILED(hr = converter->Initialize(source, GUID_WICPixelFormat32bppPBGRA,
                                          WICBitmapDitherTypeNone, nullptr, 0.0,
                                          WICBitmapPaletteTypeMedianCut))) {
        error = HrText(L"转换像素格式", hr);
        return false;
    }

    const UINT64 stride = UINT64(w) * 4;
    const UINT64 size = stride * h;
    if (size > 0xFFFFFFFFull) {
        error = L"图像过大";
        return false;
    }
    std::unique_ptr<uint8_t[]> pixels(new (std::nothrow) uint8_t[size_t(size)]);
    if (!pixels) {
        error = L"内存不足";
        return false;
    }
    if (FAILED(hr = converter->CopyPixels(nullptr, UINT(stride), UINT(size), pixels.get()))) {
        error = HrText(L"解码", hr);
        return false;
    }
    out.width = w;
    out.height = h;
    out.stride = UINT(stride);
    out.pixels = std::move(pixels);
    out.hasAlpha = hasAlpha_;
    return true;
}

}  // namespace picv
