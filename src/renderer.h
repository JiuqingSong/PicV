#pragma once
#include <windows.h>
#include <d2d1_1.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <memory>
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
    // place：整张图在客户区中的位置；place.w 为 0 表示没有图片。
    void Render(const Placement& place);

private:
    bool CreateDevice();
    void DiscardDevice();
    bool CreateTarget();
    ID2D1Bitmap1* GetBitmap(const std::shared_ptr<const Image>& image);

    template <class T>
    using ComPtr = Microsoft::WRL::ComPtr<T>;

    HWND hwnd_ = nullptr;
    UINT dpi_ = 96;
    std::shared_ptr<const Image> image_;

    // 显存中的位图缓存（最近使用的在前）
    struct GpuBitmap {
        std::shared_ptr<const Image> image;
        Microsoft::WRL::ComPtr<ID2D1Bitmap1> bitmap;
    };
    std::vector<GpuBitmap> gpuCache_;

    // 动画当前帧（animMeta_ 只用尺寸、方向、透明这几个字段，不含像素）
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> animBitmap_;
    Image animMeta_;

    ComPtr<ID2D1Factory1> factory_;
    ComPtr<ID3D11Device> d3d_;
    ComPtr<IDXGISwapChain1> swapChain_;
    ComPtr<ID2D1Device> d2dDevice_;
    ComPtr<ID2D1DeviceContext> dc_;
    ComPtr<ID2D1Bitmap1> target_;
    ComPtr<ID2D1BitmapBrush1> checker_;
};

}  // namespace picv
