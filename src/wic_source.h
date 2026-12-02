#pragma once
#include <windows.h>
#include <wincodec.h>

#include <cstring>
#include <memory>

#include "image.h"

namespace picv {

// 把我们的位图包装成 WIC 位图源（不复制像素）：供 D2D 分块显示大图，以及 WIC 编码器写文件。
// format 指明像素含义：GUID_WICPixelFormat32bppPBGRA（预乘）、32bppBGRA（未预乘）或 32bppBGR（忽略 alpha）。
class ImageWicSource : public IWICBitmapSource {
public:
    ImageWicSource(std::shared_ptr<const Image> image, const WICPixelFormatGUID& format)
        : image_(std::move(image)), format_(format) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IWICBitmapSource)) {
            *out = static_cast<IWICBitmapSource*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&ref_); }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG n = InterlockedDecrement(&ref_);
        if (n == 0) delete this;
        return n;
    }
    HRESULT STDMETHODCALLTYPE GetSize(UINT* w, UINT* h) override {
        *w = image_->width;
        *h = image_->height;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPixelFormat(WICPixelFormatGUID* format) override {
        *format = format_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetResolution(double* x, double* y) override {
        *x = *y = 96.0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CopyPalette(IWICPalette*) override { return WINCODEC_ERR_PALETTEUNAVAILABLE; }
    HRESULT STDMETHODCALLTYPE CopyPixels(const WICRect* rc, UINT stride, UINT size, BYTE* buffer) override {
        const WICRect r = rc ? *rc : WICRect{0, 0, INT(image_->width), INT(image_->height)};
        if (r.X < 0 || r.Y < 0 || r.Width < 0 || r.Height < 0 || UINT(r.X + r.Width) > image_->width ||
            UINT(r.Y + r.Height) > image_->height) {
            return E_INVALIDARG;
        }
        const size_t rowBytes = size_t(r.Width) * 4;
        if (r.Height > 0 && (stride < rowBytes || size_t(stride) * (r.Height - 1) + rowBytes > size)) {
            return E_INVALIDARG;
        }
        for (INT y = 0; y < r.Height; ++y) {
            std::memcpy(buffer + size_t(y) * stride, image_->Row(UINT(r.Y + y)) + size_t(r.X) * 4, rowBytes);
        }
        return S_OK;
    }

private:
    virtual ~ImageWicSource() = default;
    LONG ref_ = 1;
    std::shared_ptr<const Image> image_;
    WICPixelFormatGUID format_;
};

}  // namespace picv
