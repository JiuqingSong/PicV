#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "../image.h"

namespace picv {

// D3D11 特性级别 11 的最大纹理边长；超过的图先缩小（M3 改为分块渲染）
constexpr uint32_t kMaxTextureDim = 16384;

enum class ImageFormat { Unknown, Jpeg, Png, Gif, WebP, Avif, Heif, Jxl, Bmp, Tiff, Ico, Jxr, Psd, Svg, Raw };

struct ImageInfo {
    ImageFormat format = ImageFormat::Unknown;
    uint32_t width = 0;  // 原图尺寸（已按方向转正）
    uint32_t height = 0;
    bool hasAlpha = false;
    bool animated = false;
};

// 整个文件的内容（一次读入内存）
struct FileBytes {
    std::unique_ptr<uint8_t[]> data;
    size_t size = 0;
};

// 子类解码出的一帧（未转正）
struct RawFrame {
    Image image;                // BGRA
    bool premultiplied = false;  // 子类已预乘（此时不再做颜色管理）
    std::vector<uint8_t> icc;   // 嵌入的 ICC 配置文件
    uint16_t cicpPrimaries = 0;  // CICP 色彩信息（0 = 无）
    uint16_t cicpTransfer = 0;
};

// 一个文件的解码器。Open 读入文件、识别格式并解析文件头；Decode 解码第一帧。
class ImageDecoder {
public:
    static std::unique_ptr<ImageDecoder> Open(const std::wstring& path, std::wstring& error);
    virtual ~ImageDecoder() = default;

    const ImageInfo& Info() const { return info_; }
    // 能否快速解码出缩小到 1/2 及以下的图（如 JPEG 的 DCT 缩放），决定启动时是否先出预览图。
    virtual bool HasFastScaledDecode() const { return false; }

    // 解码第一帧：已做颜色管理、预乘 alpha，等比缩小到能放进 boxW×boxH（转正后的方向；
    // 0 表示不限）且不超过 kMaxTextureDim。像素未转正，方向记在 Image::orientation。
    // fastResize：缩小时用快速滤镜（启动预览图用）。
    bool Decode(uint32_t boxW, uint32_t boxH, Image& out, std::wstring& error, bool fastResize = false);

protected:
    // 解析文件头，填写 info_（转正后的尺寸）和 orientation_。
    virtual bool ReadHeader(std::wstring& error) = 0;
    // 解码第一帧。boxW/boxH 是未转正方向上的尺寸提示（0 = 不限），可以返回更大的图。
    virtual bool DecodeFrame(uint32_t boxW, uint32_t boxH, RawFrame& out, std::wstring& error) = 0;

    // 在子类中设置未转正的尺寸，自动按 orientation_ 换算 info_ 的宽高。
    void SetStoredSize(uint32_t w, uint32_t h);

    std::wstring path_;
    std::shared_ptr<FileBytes> file_;
    ImageInfo info_;
    uint8_t orientation_ = 1;
};

}  // namespace picv
