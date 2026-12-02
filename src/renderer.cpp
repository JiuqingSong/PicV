#include "renderer.h"

#include <algorithm>

#include "theme.h"

namespace picv {
namespace {

D2D1_COLOR_F ToColorF(uint32_t bgra) {
    return {((bgra >> 16) & 0xFF) / 255.f, ((bgra >> 8) & 0xFF) / 255.f, (bgra & 0xFF) / 255.f,
            1.f};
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
    checker_.Reset();
    target_.Reset();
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
    GetBitmap(image);
    // 保持当前图片在缓存最前面
    if (image_) GetBitmap(image_);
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

ID2D1Bitmap1* Renderer::GetBitmap(const std::shared_ptr<const Image>& image) {
    constexpr size_t kGpuCacheSize = 3;  // 当前 + 前后各一张
    if (!dc_ || !image || !*image) return nullptr;
    for (size_t i = 0; i < gpuCache_.size(); ++i) {
        if (gpuCache_[i].image == image) {
            std::rotate(gpuCache_.begin(), gpuCache_.begin() + i, gpuCache_.begin() + i + 1);
            return gpuCache_.front().bitmap.Get();
        }
    }
    const auto props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_NONE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    ComPtr<ID2D1Bitmap1> bitmap;
    if (FAILED(dc_->CreateBitmap(D2D1::SizeU(image->width, image->height), image->pixels.get(),
                                 image->stride, props, &bitmap))) {
        return nullptr;
    }
    gpuCache_.insert(gpuCache_.begin(), {image, bitmap});
    if (gpuCache_.size() > kGpuCacheSize) gpuCache_.pop_back();
    return bitmap.Get();
}

void Renderer::Render(const Placement& place) {
    if (!dc_ && !CreateDevice()) return;
    if (!target_ && !CreateTarget()) return;

    dc_->BeginDraw();
    dc_->SetTransform(D2D1::Matrix3x2F::Identity());
    dc_->Clear(ToColorF(kBackground));
    // 动画播放中显示当前帧（专用位图），否则显示静态图片
    const Image* src = animBitmap_ ? &animMeta_ : image_.get();
    ID2D1Bitmap1* bitmap = place.w <= 0 ? nullptr : animBitmap_ ? animBitmap_.Get() : GetBitmap(image_);
    if (bitmap) {
        const D2D1_RECT_F dest = D2D1::RectF(place.x, place.y, place.x + place.w, place.y + place.h);
        if (src->hasAlpha) dc_->FillRectangle(dest, checker_.Get());
        // 位图按文件中的方向存放，用变换转正：先画到 (0,0)-(w0,h0)，再旋转/翻转并平移到 place
        const float w0 = src->SwapsAxes() ? place.h : place.w;
        const float h0 = src->SwapsAxes() ? place.w : place.h;
        D2D1::Matrix3x2F orient;
        switch (src->orientation) {
            case 2: orient = D2D1::Matrix3x2F(-1, 0, 0, 1, w0, 0); break;
            case 3: orient = D2D1::Matrix3x2F(-1, 0, 0, -1, w0, h0); break;
            case 4: orient = D2D1::Matrix3x2F(1, 0, 0, -1, 0, h0); break;
            case 5: orient = D2D1::Matrix3x2F(0, 1, 1, 0, 0, 0); break;
            case 6: orient = D2D1::Matrix3x2F(0, 1, -1, 0, h0, 0); break;
            case 7: orient = D2D1::Matrix3x2F(0, -1, -1, 0, h0, w0); break;
            case 8: orient = D2D1::Matrix3x2F(0, -1, 1, 0, 0, w0); break;
            default: orient = D2D1::Matrix3x2F::Identity(); break;
        }
        dc_->SetTransform(orient * D2D1::Matrix3x2F::Translation(place.x, place.y));
        const D2D1_RECT_F local = D2D1::RectF(0, 0, w0, h0);
        // 相对于位图的缩放比例（位图可能因超大而被预先缩小过）
        const float scale = w0 / float(src->width);
        D2D1_INTERPOLATION_MODE mode;
        if (scale >= 2.f || scale == 1.f) {
            mode = D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR;  // 放大时看清像素；100% 时逐像素对应
        } else if (scale < 1.f) {
            mode = D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC;
        } else {
            mode = D2D1_INTERPOLATION_MODE_LINEAR;
        }
        dc_->DrawBitmap(bitmap, local, 1.f, mode, nullptr, nullptr);
        dc_->SetTransform(D2D1::Matrix3x2F::Identity());
    }
    HRESULT hr = dc_->EndDraw();
    if (SUCCEEDED(hr)) hr = swapChain_->Present(1, 0);
    if (hr == D2DERR_RECREATE_TARGET || hr == DXGI_ERROR_DEVICE_REMOVED ||
        hr == DXGI_ERROR_DEVICE_RESET) {
        DiscardDevice();
        InvalidateRect(hwnd_, nullptr, FALSE);  // 下次 WM_PAINT 时重建设备
    }
}

}  // namespace picv
