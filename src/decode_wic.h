#pragma once
#include <wincodec.h>
#include <wrl/client.h>

#include <string>

#include "image.h"

namespace picv {

// D3D11 特性级别 11 的最大纹理边长；超过的图先缩小（M3 改为分块渲染）
constexpr uint32_t kMaxTextureDim = 16384;

// 用 Windows 自带的 WIC 解码（第一帧）。调用线程必须已初始化 COM。
class WicImageFile {
public:
    bool Open(const std::wstring& path, std::wstring& error);
    uint32_t Width() const { return width_; }
    uint32_t Height() const { return height_; }

    // 解码整幅图。宽或高超过 maxDim 时等比缩小（临时方案，M3 改为分块渲染）。
    bool Decode(uint32_t maxDim, Image& out, std::wstring& error);
    // 解码并缩放到指定尺寸，用于尽快显示第一帧。
    bool DecodeScaled(uint32_t w, uint32_t h, Image& out, std::wstring& error);

private:
    bool CopyOut(IWICBitmapSource* source, uint32_t w, uint32_t h, Image& out,
                 std::wstring& error);

    Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame_;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    bool hasAlpha_ = false;
};

}  // namespace picv
