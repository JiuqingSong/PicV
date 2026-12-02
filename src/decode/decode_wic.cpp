#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <mutex>

#include "decoders.h"
#include "pixel_ops.h"

using Microsoft::WRL::ComPtr;

namespace picv {
namespace {

// WIC 工厂是线程安全的，全进程共享一个。调用线程必须已初始化 COM。
IWICImagingFactory* Factory() {
    static ComPtr<IWICImagingFactory> factory;
    static std::once_flag once;
    std::call_once(once, [] {
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    });
    return factory.Get();
}

bool FormatHasAlpha(IWICImagingFactory* factory, const WICPixelFormatGUID& format) {
    ComPtr<IWICComponentInfo> info;
    ComPtr<IWICPixelFormatInfo2> pixelInfo;
    BOOL transparent = TRUE;
    if (FAILED(factory->CreateComponentInfo(format, &info)) || FAILED(info.As(&pixelInfo)) ||
        FAILED(pixelInfo->SupportsTransparency(&transparent))) {
        return true;
    }
    return transparent != FALSE;
}

// BMP、TIFF、ICO、JPEG XR 等交给系统 WIC；认不出的格式也交给它（系统可能装了相应的编解码器）。
class WicDecoder : public ImageDecoder {
protected:
    // TIFF 文件本身就是 EXIF 的格式（IFD0 中含相机信息等）
    std::vector<uint8_t> ExifData() override {
        if (info_.format != ImageFormat::Tiff) return {};
        return NormalizeExif(file_->data.get(), file_->size);
    }

    bool ReadHeader(std::wstring& error) override {
        IWICImagingFactory* factory = Factory();
        ComPtr<IWICStream> stream;
        if (!factory || FAILED(factory->CreateStream(&stream)) ||
            FAILED(stream->InitializeFromMemory(file_->data.get(), DWORD(file_->size))) ||
            FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand,
                                                    &decoder_))) {
            error = L"不支持的格式";
            return false;
        }
        // ICO/CUR 含多个尺寸：取最大的一帧；其他格式取第一帧
        UINT frames = 0;
        decoder_->GetFrameCount(&frames);
        const UINT candidates = info_.format == ImageFormat::Ico ? frames : std::min(frames, 1u);
        UINT bestArea = 0;
        for (UINT i = 0; i < candidates; ++i) {
            ComPtr<IWICBitmapFrameDecode> f;
            UINT w = 0, h = 0;
            if (SUCCEEDED(decoder_->GetFrame(i, &f)) && SUCCEEDED(f->GetSize(&w, &h)) && w * h > bestArea) {
                bestArea = w * h;
                frame_ = f;
            }
        }
        if (!frame_) {
            error = L"无法读取图像帧";
            return false;
        }
        UINT w = 0, h = 0;
        WICPixelFormatGUID format{};
        frame_->GetSize(&w, &h);
        frame_->GetPixelFormat(&format);
        info_.hasAlpha = FormatHasAlpha(factory, format);
        if (info_.format == ImageFormat::Tiff) orientation_ = ReadTiffOrientation();
        SetStoredSize(w, h);
        return true;
    }

    bool DecodeFrame(uint32_t, uint32_t, RawFrame& out, std::wstring& error) override {
        ReadColorProfile(out.icc);
        UINT w = 0, h = 0;
        frame_->GetSize(&w, &h);
        ComPtr<IWICFormatConverter> converter;
        if (FAILED(Factory()->CreateFormatConverter(&converter)) ||
            FAILED(converter->Initialize(frame_.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                                         nullptr, 0.0, WICBitmapPaletteTypeMedianCut))) {
            error = L"不支持的像素格式";
            return false;
        }
        if (!AllocateImage(out.image, w, h)) {
            error = L"内存不足";
            return false;
        }
        if (FAILED(converter->CopyPixels(nullptr, out.image.stride, out.image.stride * h, out.image.pixels.get()))) {
            error = L"解码失败";
            return false;
        }
        return true;
    }

private:
    uint8_t ReadTiffOrientation() {
        ComPtr<IWICMetadataQueryReader> reader;
        PROPVARIANT v;
        PropVariantInit(&v);
        uint8_t result = 1;
        if (SUCCEEDED(frame_->GetMetadataQueryReader(&reader)) &&
            SUCCEEDED(reader->GetMetadataByName(L"/ifd/{ushort=274}", &v)) && v.vt == VT_UI2 &&
            v.uiVal >= 1 && v.uiVal <= 8) {
            result = uint8_t(v.uiVal);
        }
        PropVariantClear(&v);
        return result;
    }

    void ReadColorProfile(std::vector<uint8_t>& icc) {
        UINT count = 0;
        if (FAILED(frame_->GetColorContexts(0, nullptr, &count)) || count == 0) return;
        std::vector<ComPtr<IWICColorContext>> contexts(count);
        std::vector<IWICColorContext*> raw(count);
        for (UINT i = 0; i < count; ++i) {
            if (FAILED(Factory()->CreateColorContext(&contexts[i]))) return;
            raw[i] = contexts[i].Get();
        }
        if (FAILED(frame_->GetColorContexts(count, raw.data(), &count))) return;
        for (UINT i = 0; i < count; ++i) {
            WICColorContextType type;
            UINT size = 0;
            if (SUCCEEDED(raw[i]->GetType(&type)) && type == WICColorContextProfile &&
                SUCCEEDED(raw[i]->GetProfileBytes(0, nullptr, &size)) && size) {
                icc.resize(size);
                if (FAILED(raw[i]->GetProfileBytes(size, icc.data(), &size))) icc.clear();
                return;
            }
        }
    }

    ComPtr<IWICBitmapDecoder> decoder_;
    ComPtr<IWICBitmapFrameDecode> frame_;
};

}  // namespace

std::unique_ptr<ImageDecoder> NewWicDecoder() {
    return std::make_unique<WicDecoder>();
}

}  // namespace picv
