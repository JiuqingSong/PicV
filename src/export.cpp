#include "export.h"

#include <shlobj.h>
#include <shlwapi.h>
#include <wincodec.h>
#include <wrl/client.h>

#include "decode/pixel_ops.h"
#include "wic_source.h"

using Microsoft::WRL::ComPtr;

namespace picv {

std::shared_ptr<const Image> OrientedCopy(const std::shared_ptr<const Image>& image) {
    if (!image || image->orientation == 1) return image;
    auto out = std::make_shared<Image>();
    if (!OrientImage(*image, *out)) return nullptr;
    return out;
}

bool EncodeImage(const std::shared_ptr<const Image>& image, ExportFormat format, float jpegQuality, IStream* stream) {
    ComPtr<IWICImagingFactory> factory;
    if (!image || FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                          IID_PPV_ARGS(&factory)))) {
        return false;
    }
    // PNG 需要未预乘的数据；JPEG 直接用预乘值（等于铺在黑色上），并忽略 alpha
    std::shared_ptr<const Image> pixels = image;
    WICPixelFormatGUID sourceFormat = GUID_WICPixelFormat32bppBGR;
    if (format == ExportFormat::Png) {
        sourceFormat = image->hasAlpha ? GUID_WICPixelFormat32bppBGRA : GUID_WICPixelFormat32bppBGR;
        if (image->hasAlpha) {
            auto copy = std::make_shared<Image>();
            if (!AllocateImage(*copy, image->width, image->height)) return false;
            for (uint32_t y = 0; y < image->height; ++y) {
                std::memcpy(copy->Row(y), image->Row(y), size_t(image->width) * 4);
            }
            Unpremultiply(*copy);
            copy->hasAlpha = true;
            pixels = copy;
        }
    }
    ComPtr<IWICBitmapSource> source;
    source.Attach(new ImageWicSource(pixels, sourceFormat));

    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> props;
    if (FAILED(factory->CreateEncoder(format == ExportFormat::Jpeg ? GUID_ContainerFormatJpeg : GUID_ContainerFormatPng,
                                      nullptr, &encoder)) ||
        FAILED(encoder->Initialize(stream, WICBitmapEncoderNoCache)) ||
        FAILED(encoder->CreateNewFrame(&frame, &props))) {
        return false;
    }
    if (format == ExportFormat::Jpeg && props) {
        PROPBAG2 option{};
        option.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
        VARIANT v;
        VariantInit(&v);
        v.vt = VT_R4;
        v.fltVal = jpegQuality;
        props->Write(1, &option, &v);
    }
    WICPixelFormatGUID target = format == ExportFormat::Jpeg ? GUID_WICPixelFormat24bppBGR : sourceFormat;
    if (FAILED(frame->Initialize(props.Get())) || FAILED(frame->SetSize(image->width, image->height)) ||
        FAILED(frame->SetPixelFormat(&target))) {
        return false;
    }
    // 编码器要求的像素格式与源不同时（如 JPEG 的 24 位）插入格式转换
    ComPtr<IWICBitmapSource> input = source;
    if (target != sourceFormat) {
        ComPtr<IWICFormatConverter> converter;
        if (FAILED(factory->CreateFormatConverter(&converter)) ||
            FAILED(converter->Initialize(source.Get(), target, WICBitmapDitherTypeNone, nullptr, 0.0,
                                         WICBitmapPaletteTypeCustom))) {
            return false;
        }
        input = converter;
    }
    return SUCCEEDED(frame->WriteSource(input.Get(), nullptr)) && SUCCEEDED(frame->Commit()) &&
           SUCCEEDED(encoder->Commit());
}

bool SaveImage(const std::shared_ptr<const Image>& image, ExportFormat format, float jpegQuality,
               const std::wstring& path) {
    ComPtr<IStream> stream;
    if (FAILED(SHCreateStreamOnFileEx(path.c_str(), STGM_CREATE | STGM_WRITE | STGM_SHARE_DENY_WRITE,
                                      FILE_ATTRIBUTE_NORMAL, TRUE, nullptr, &stream))) {
        return false;
    }
    const bool ok = EncodeImage(image, format, jpegQuality, stream.Get());
    stream.Reset();
    if (!ok) DeleteFileW(path.c_str());
    return ok;
}

std::wstring AppDataDir(const wchar_t* sub) {
    PWSTR base = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &base))) dir = base;
    CoTaskMemFree(base);
    dir += L"\\picv";
    CreateDirectoryW(dir.c_str(), nullptr);
    if (sub) {
        dir += L"\\";
        dir += sub;
        CreateDirectoryW(dir.c_str(), nullptr);
    }
    return dir;
}

}  // namespace picv
