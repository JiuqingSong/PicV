#include "renderer.h"

#include <wincodec.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "theme.h"
#include "wic_source.h"

namespace picv {
namespace {

D2D1_COLOR_F ToColorF(uint32_t bgra) {
    return {((bgra >> 16) & 0xFF) / 255.f, ((bgra >> 8) & 0xFF) / 255.f, (bgra & 0xFF) / 255.f,
            1.f};
}

// EXIF 方向的变换：把 (0,0)-(w0,h0) 中按文件方向存放的图转正
D2D1::Matrix3x2F OrientationTransform(uint8_t orientation, float w0, float h0) {
    switch (orientation) {
        case 2: return D2D1::Matrix3x2F(-1, 0, 0, 1, w0, 0);
        case 3: return D2D1::Matrix3x2F(-1, 0, 0, -1, w0, h0);
        case 4: return D2D1::Matrix3x2F(1, 0, 0, -1, 0, h0);
        case 5: return D2D1::Matrix3x2F(0, 1, 1, 0, 0, 0);
        case 6: return D2D1::Matrix3x2F(0, 1, -1, 0, h0, 0);
        case 7: return D2D1::Matrix3x2F(0, -1, -1, 0, h0, w0);
        case 8: return D2D1::Matrix3x2F(0, -1, 1, 0, 0, w0);
        default: return D2D1::Matrix3x2F::Identity();
    }
}

}  // namespace

Microsoft::WRL::ComPtr<ID3D11Device> Renderer::CreateD3DDevice() {
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
                                        D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    ComPtr<ID3D11Device> device;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels,
                                   ARRAYSIZE(levels), D3D11_SDK_VERSION, &device, nullptr, nullptr);
    if (FAILED(hr)) {
        D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, levels, ARRAYSIZE(levels),
                          D3D11_SDK_VERSION, &device, nullptr, nullptr);
    }
    return device;
}

bool Renderer::Init(HWND hwnd, ComPtr<ID3D11Device> device) {
    hwnd_ = hwnd;
    dpi_ = GetDpiForWindow(hwnd);
    d3d_ = std::move(device);
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory_.GetAddressOf()))) {
        return false;
    }
    return CreateDevice();
}

bool Renderer::CreateDevice() {
    if (!d3d_) d3d_ = CreateD3DDevice();
    if (!d3d_) return false;

    ComPtr<IDXGIDevice1> dxgiDevice;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> dxgiFactory;
    if (FAILED(d3d_.As(&dxgiDevice)) || FAILED(dxgiDevice->GetAdapter(&adapter)) ||
        FAILED(adapter->GetParent(IID_PPV_ARGS(&dxgiFactory)))) {
        DiscardDevice();
        return false;
    }
    dxgiDevice->SetMaximumFrameLatency(1);

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.Scaling = DXGI_SCALING_NONE;  // 拖动改变窗口大小时不拉伸旧画面
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    if (FAILED(dxgiFactory->CreateSwapChainForHwnd(d3d_.Get(), hwnd_, &desc, nullptr, nullptr,
                                                   &swapChain_))) {
        DiscardDevice();
        return false;
    }
    dxgiFactory->MakeWindowAssociation(hwnd_, DXGI_MWA_NO_ALT_ENTER);

    if (FAILED(factory_->CreateDevice(dxgiDevice.Get(), &d2dDevice_)) ||
        FAILED(d2dDevice_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &dc_))) {
        DiscardDevice();
        return false;
    }
    dc_->SetUnitMode(D2D1_UNIT_MODE_PIXELS);
    dc_.As(&dc2_);
    maxBitmapSize_ = dc_->GetMaximumBitmapSize();

    // 2x2 的棋盘格位图，用画刷变换放大成格子，平铺填充
    const uint32_t cells[4] = {kCheckerLight, kCheckerDark, kCheckerDark, kCheckerLight};
    ComPtr<ID2D1Bitmap1> checkerBitmap;
    const auto bmpProps = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_NONE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    if (FAILED(dc_->CreateBitmap(D2D1::SizeU(2, 2), cells, 8, bmpProps, &checkerBitmap)) ||
        FAILED(dc_->CreateBitmapBrush(
            checkerBitmap.Get(),
            D2D1::BitmapBrushProperties1(D2D1_EXTEND_MODE_WRAP, D2D1_EXTEND_MODE_WRAP,
                                         D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR),
            &checker_))) {
        DiscardDevice();
        return false;
    }
    SetDpi(dpi_);

    if (!CreateTarget()) {
        DiscardDevice();
        return false;
    }
    return true;
}

void Renderer::DiscardDevice() {
    if (dc_) dc_->SetTarget(nullptr);
    gpuCache_.clear();
    animBitmap_.Reset();  // 下一帧到来时重建
    textBrush_.Reset();
    panelBrush_.Reset();
    errorBrush_.Reset();
    checker_.Reset();
    target_.Reset();
    dc2_.Reset();
    dc_.Reset();
    d2dDevice_.Reset();
    swapChain_.Reset();
    d3d_.Reset();
}

bool Renderer::CreateTarget() {
    ComPtr<IDXGISurface> surface;
    if (FAILED(swapChain_->GetBuffer(0, IID_PPV_ARGS(&surface)))) return false;
    const auto props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
    if (FAILED(dc_->CreateBitmapFromDxgiSurface(surface.Get(), &props, &target_))) return false;
    dc_->SetTarget(target_.Get());
    return true;
}

void Renderer::Resize() {
    if (!swapChain_) return;
    dc_->SetTarget(nullptr);
    target_.Reset();
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    UINT w = std::max<LONG>(1, rc.right - rc.left);
    UINT h = std::max<LONG>(1, rc.bottom - rc.top);
    HRESULT hr = swapChain_->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, 0);
    if (FAILED(hr) || !CreateTarget()) DiscardDevice();
}

void Renderer::SetDpi(UINT dpi) {
    dpi_ = dpi;
    if (checker_) {
        float cell = float(CheckerCellPixels(dpi));
        checker_->SetTransform(D2D1::Matrix3x2F::Scale(cell, cell));
    }
}

void Renderer::SetImage(std::shared_ptr<const Image> image) {
    image_ = std::move(image);
}

void Renderer::Preload(const std::shared_ptr<const Image>& image) {
    if (!dc_) return;
    GetGpuImage(image);
    // 保持当前图片在缓存最前面
    if (image_) GetGpuImage(image_);
}

void Renderer::SetAnimationFrame(const Image& frame) {
    if (!dc_ || !frame) return;
    // 同一动画的帧尺寸相同：复用位图，只更新像素
    if (!animBitmap_ || animMeta_.width != frame.width || animMeta_.height != frame.height) {
        animBitmap_.Reset();
        const auto props = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (FAILED(dc_->CreateBitmap(D2D1::SizeU(frame.width, frame.height), frame.pixels.get(),
                                     frame.stride, props, &animBitmap_))) {
            return;
        }
    } else if (FAILED(animBitmap_->CopyFromMemory(nullptr, frame.pixels.get(), frame.stride))) {
        return;
    }
    animMeta_.width = frame.width;
    animMeta_.height = frame.height;
    animMeta_.orientation = frame.orientation;
    animMeta_.hasAlpha = frame.hasAlpha;
}

void Renderer::ClearAnimationFrame() {
    animBitmap_.Reset();
}

const Renderer::GpuImage* Renderer::GetGpuImage(const std::shared_ptr<const Image>& image) {
    constexpr size_t kGpuCacheSize = 3;  // 当前 + 前后各一张
    if (!dc_ || !image || !*image) return nullptr;
    for (size_t i = 0; i < gpuCache_.size(); ++i) {
        if (gpuCache_[i].image == image) {
            std::rotate(gpuCache_.begin(), gpuCache_.begin() + i, gpuCache_.begin() + i + 1);
            return &gpuCache_.front();
        }
    }
    GpuImage entry{image, nullptr, nullptr};
    if (image->width <= maxBitmapSize_ && image->height <= maxBitmapSize_) {
        const auto props = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (FAILED(dc_->CreateBitmap(D2D1::SizeU(image->width, image->height), image->pixels.get(),
                                     image->stride, props, &entry.bitmap))) {
            return nullptr;
        }
    } else {
        // 超过显卡纹理上限：交给 D2D 的图像源分块处理
        if (!dc2_) return nullptr;
        ComPtr<IWICBitmapSource> source;
        source.Attach(new ImageWicSource(image, GUID_WICPixelFormat32bppPBGRA));
        if (FAILED(dc2_->CreateImageSourceFromWic(source.Get(), D2D1_IMAGE_SOURCE_LOADING_OPTIONS_CACHE_ON_DEMAND,
                                                  D2D1_ALPHA_MODE_PREMULTIPLIED, &entry.tiled))) {
            return nullptr;
        }
    }
    gpuCache_.insert(gpuCache_.begin(), std::move(entry));
    if (gpuCache_.size() > kGpuCacheSize) gpuCache_.pop_back();
    return &gpuCache_.front();
}

void Renderer::DrawImage(const Image& meta, ID2D1Bitmap1* bitmap, ID2D1ImageSourceFromWic* tiled,
                         const Placement& place) {
    const D2D1_RECT_F dest = D2D1::RectF(place.x, place.y, place.x + place.w, place.y + place.h);
    if (meta.hasAlpha) dc_->FillRectangle(dest, checker_.Get());
    // 位图按文件中的方向存放：先画到 (0,0)-(w0,h0)，再旋转/翻转并平移到 place
    const float w0 = meta.SwapsAxes() ? place.h : place.w;
    const float h0 = meta.SwapsAxes() ? place.w : place.h;
    const D2D1::Matrix3x2F toPlace =
        OrientationTransform(meta.orientation, w0, h0) * D2D1::Matrix3x2F::Translation(place.x, place.y);
    // 相对于位图的缩放比例（位图分辨率可能与原图不同，如重新栅格化的 SVG）
    const float scale = w0 / float(meta.width);
    D2D1_INTERPOLATION_MODE mode;
    if (scale >= 2.f || scale == 1.f) {
        mode = D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR;  // 放大时看清像素；100% 时逐像素对应
    } else if (scale < 1.f) {
        mode = D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC;
    } else {
        mode = D2D1_INTERPOLATION_MODE_LINEAR;
    }
    if (bitmap) {
        dc_->SetTransform(toPlace);
        dc_->DrawBitmap(bitmap, D2D1::RectF(0, 0, w0, h0), 1.f, mode, nullptr, nullptr);
    } else {
        dc_->SetTransform(D2D1::Matrix3x2F::Scale(w0 / meta.width, h0 / meta.height) * toPlace);
        dc2_->DrawImage(tiled, nullptr, nullptr, mode, D2D1_COMPOSITE_MODE_SOURCE_OVER);
    }
    dc_->SetTransform(D2D1::Matrix3x2F::Identity());
}

void Renderer::SetInfoText(std::wstring text) {
    if (text != infoText_) {
        infoText_ = std::move(text);
        infoLayout_.Reset();
    }
}

void Renderer::SetToast(std::wstring text) {
    toastText_ = std::move(text);
}

void Renderer::SetErrorBar(std::wstring text) {
    errorText_ = std::move(text);
    if (errorText_.empty()) errorBarHeight_ = 0;
}

bool Renderer::EnsureTextResources() {
    if (!dwrite_ && FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                               reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf())))) {
        return false;
    }
    if (textDpi_ != dpi_ || !infoFormat_ || !toastFormat_) {
        const float s = dpi_ / 96.f;
        infoFormat_.Reset();
        toastFormat_.Reset();
        infoLayout_.Reset();
        if (FAILED(dwrite_->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                             DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 14.f * s,
                                             L"zh-CN", &infoFormat_)) ||
            FAILED(dwrite_->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                             DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 16.f * s,
                                             L"zh-CN", &toastFormat_))) {
            return false;
        }
        infoFormat_->SetIncrementalTabStop(84.f * s);  // 标签列宽：4 个汉字 + 间距
        toastFormat_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        textDpi_ = dpi_;
    }
    if (!textBrush_) dc_->CreateSolidColorBrush(D2D1::ColorF(1.f, 1.f, 1.f, 1.f), &textBrush_);
    if (!panelBrush_) dc_->CreateSolidColorBrush(D2D1::ColorF(0.f, 0.f, 0.f, 0.7f), &panelBrush_);
    if (!errorBrush_) dc_->CreateSolidColorBrush(D2D1::ColorF(0.62f, 0.12f, 0.12f, 0.95f), &errorBrush_);
    return textBrush_ && panelBrush_ && errorBrush_;
}

void Renderer::DrawOverlays() {
    if ((infoText_.empty() && toastText_.empty() && errorText_.empty()) || !EnsureTextResources()) return;
    const float s = dpi_ / 96.f;
    const float pad = 12.f * s, radius = 6.f * s;
    float margin = 16.f * s;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    if (!errorText_.empty()) {  // 顶部通栏的错误信息条，右侧有关闭标记
        const std::wstring text = errorText_ + L"\t✕";
        ComPtr<IDWriteTextLayout> layout;
        DWRITE_TEXT_METRICS m{};
        const float width = std::max(1.f, float(rc.right) - 2 * pad);
        if (SUCCEEDED(dwrite_->CreateTextLayout(text.c_str(), UINT32(text.size()), toastFormat_.Get(), width,
                                                1000.f, &layout)) &&
            SUCCEEDED(layout->GetMetrics(&m))) {
            // 关闭标记靠右：用一个位于行尾的制表位
            layout->SetIncrementalTabStop(std::max(1.f, width - 16.f * s));
            layout->GetMetrics(&m);
            errorBarHeight_ = m.height + 2 * pad * 0.75f;
            dc_->FillRectangle(D2D1::RectF(0, 0, float(rc.right), errorBarHeight_), errorBrush_.Get());
            dc_->DrawTextLayout(D2D1::Point2F(pad, pad * 0.75f), layout.Get(), textBrush_.Get());
            margin += errorBarHeight_;  // 信息面板放在信息条下方
        }
    }
    if (!infoText_.empty()) {
        if (!infoLayout_) {
            dwrite_->CreateTextLayout(infoText_.c_str(), UINT32(infoText_.size()), infoFormat_.Get(), 560.f * s,
                                      100000.f, &infoLayout_);
        }
        DWRITE_TEXT_METRICS m{};
        if (infoLayout_ && SUCCEEDED(infoLayout_->GetMetrics(&m))) {
            const D2D1_RECT_F box = D2D1::RectF(margin, margin, margin + m.widthIncludingTrailingWhitespace + 2 * pad,
                                                margin + m.height + 2 * pad);
            dc_->FillRoundedRectangle(D2D1::RoundedRect(box, radius, radius), panelBrush_.Get());
            dc_->DrawTextLayout(D2D1::Point2F(margin + pad, margin + pad), infoLayout_.Get(), textBrush_.Get());
        }
    }
    if (!toastText_.empty()) {  // 底部居中的简短提示
        ComPtr<IDWriteTextLayout> layout;
        DWRITE_TEXT_METRICS m{};
        if (SUCCEEDED(dwrite_->CreateTextLayout(toastText_.c_str(), UINT32(toastText_.size()), toastFormat_.Get(),
                                                float(rc.right), 1000.f, &layout)) &&
            SUCCEEDED(layout->GetMetrics(&m))) {
            const float w = m.width + 4 * pad, h = m.height + 2 * pad;
            const float x = std::floor((rc.right - w) / 2), y = rc.bottom - h - 48.f * s;
            dc_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x, y, x + w, y + h), radius, radius),
                                      panelBrush_.Get());
            dc_->DrawTextLayout(D2D1::Point2F(x + 2 * pad - m.left, y + pad), layout.Get(), textBrush_.Get());
        }
    }
}

void Renderer::Render(const Placement& place) {
    if (!dc_ && !CreateDevice()) return;
    if (!target_ && !CreateTarget()) return;

    dc_->BeginDraw();
    dc_->SetTransform(D2D1::Matrix3x2F::Identity());
    dc_->Clear(ToColorF(kBackground));
    if (place.w > 0) {
        if (animBitmap_) {  // 动画播放中显示当前帧
            DrawImage(animMeta_, animBitmap_.Get(), nullptr, place);
        } else if (const GpuImage* gpu = GetGpuImage(image_)) {
            DrawImage(*image_, gpu->bitmap.Get(), gpu->tiled.Get(), place);
        }
    }
    DrawOverlays();
    HRESULT hr = dc_->EndDraw();
    if (SUCCEEDED(hr)) hr = swapChain_->Present(1, 0);
    if (hr == D2DERR_RECREATE_TARGET || hr == DXGI_ERROR_DEVICE_REMOVED ||
        hr == DXGI_ERROR_DEVICE_RESET) {
        DiscardDevice();
        InvalidateRect(hwnd_, nullptr, FALSE);  // 下次 WM_PAINT 时重建设备
    }
}

}  // namespace picv
