#pragma once
#include <windows.h>
#include <d2d1_3.h>
#include <d3d11.h>
#include <dwrite.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <memory>
#include <string>
#include <vector>

#include "image.h"
#include "layout.h"

namespace picv {

// Direct2D 渲染器：D3D11 设备 + flip 模型交换链。坐标单位一律为物理像素。
class Renderer {
public:
    // 创建 D3D11 设备（加载显卡驱动，约 100 ms）。线程安全，可在后台线程预先调用。
    static Microsoft::WRL::ComPtr<ID3D11Device> CreateD3DDevice();

    // device 可为空，此时内部自行创建。
    bool Init(HWND hwnd, Microsoft::WRL::ComPtr<ID3D11Device> device);
    void Resize();
    void SetDpi(UINT dpi);
    // 设置要显示的图片；nullptr 表示清空。
    void SetImage(std::shared_ptr<const Image> image);
    // 提前上传到显存（例如下一张），切换时省去上传时间。
    void Preload(const std::shared_ptr<const Image>& image);
    // 动画：显示这一帧（代替静态图片），直到 ClearAnimationFrame。
    void SetAnimationFrame(const Image& frame);
    void ClearAnimationFrame();
    // 叠加在图片上的文字：信息面板（左上角，每行 "标签\t值"）和底部的简短提示。空字符串表示不显示。
    void SetInfoText(std::wstring text);
    void SetToast(std::wstring text);
    // 顶部的错误信息条（空字符串表示隐藏）。ErrorBarHeight 为上次绘制时的高度，供点击判断。
    void SetErrorBar(std::wstring text);
    bool HasErrorBar() const { return !errorText_.empty(); }
    float ErrorBarHeight() const { return errorBarHeight_; }
    // place：整张图（转正后）在客户区中的位置；place.w 为 0 表示没有图片。
    void Render(const Placement& place);

private:
    template <class T>
    using ComPtr = Microsoft::WRL::ComPtr<T>;

    // 显存中的一张图：普通位图，或超过显卡纹理上限的大图（由 D2D 分块、按需上传、自动生成 mipmap）
    struct GpuImage {
        std::shared_ptr<const Image> image;
        ComPtr<ID2D1Bitmap1> bitmap;
        ComPtr<ID2D1ImageSourceFromWic> tiled;
    };

    bool CreateDevice();
    void DiscardDevice();
    bool CreateTarget();
    const GpuImage* GetGpuImage(const std::shared_ptr<const Image>& image);
    void DrawImage(const Image& meta, ID2D1Bitmap1* bitmap, ID2D1ImageSourceFromWic* tiled,
                   const Placement& place);
    void DrawOverlays();
    bool EnsureTextResources();

    HWND hwnd_ = nullptr;
    UINT dpi_ = 96;
    std::shared_ptr<const Image> image_;
    std::vector<GpuImage> gpuCache_;  // 最近使用的在前

    // 动画当前帧（animMeta_ 只用尺寸、方向、透明这几个字段，不含像素）
    ComPtr<ID2D1Bitmap1> animBitmap_;
    Image animMeta_;

    ComPtr<ID2D1Factory1> factory_;
    ComPtr<ID3D11Device> d3d_;
    ComPtr<IDXGISwapChain1> swapChain_;
    ComPtr<ID2D1Device> d2dDevice_;
    ComPtr<ID2D1DeviceContext> dc_;
    ComPtr<ID2D1DeviceContext2> dc2_;  // 大图分块需要（Windows 10 1607+）
    ComPtr<ID2D1Bitmap1> target_;
    ComPtr<ID2D1BitmapBrush1> checker_;
    UINT32 maxBitmapSize_ = 16384;

    // 文字叠加层（DirectWrite 在第一次需要时才加载）
    std::wstring infoText_;
    std::wstring toastText_;
    std::wstring errorText_;
    float errorBarHeight_ = 0;
    ComPtr<ID2D1SolidColorBrush> errorBrush_;
    ComPtr<IDWriteFactory> dwrite_;
    ComPtr<IDWriteTextFormat> infoFormat_;
    ComPtr<IDWriteTextFormat> toastFormat_;
    ComPtr<IDWriteTextLayout> infoLayout_;
    ComPtr<ID2D1SolidColorBrush> textBrush_;
    ComPtr<ID2D1SolidColorBrush> panelBrush_;
    UINT textDpi_ = 0;  // 文字资源按此 DPI 创建
};

}  // namespace picv
