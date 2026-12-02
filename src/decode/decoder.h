#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "../image.h"
#include "exif.h"

namespace picv {

// 单张图解码的像素上限（4 亿像素 ≈ 1.6 GB）；超过的按比例缩小解码
constexpr uint64_t kMaxDecodePixels = 400'000'000;
// SVG 等矢量图栅格化的最大边长
constexpr uint32_t kMaxRasterDim = 16384;

enum class ImageFormat { Unknown, Jpeg, Png, Gif, WebP, Avif, Heif, Jxl, Bmp, Tiff, Ico, Jxr, Psd, Svg, Raw };

// 格式名称（显示用），如 "JPEG"
const wchar_t* FormatName(ImageFormat format);

struct ImageInfo {
    ImageFormat format = ImageFormat::Unknown;
    uint32_t width = 0;  // 原图尺寸（已按方向转正）
    uint32_t height = 0;
    bool hasAlpha = false;
    bool animated = false;
    bool vector = false;  // 矢量图（SVG），放大时可重新栅格化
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

// 动画逐帧解码：每帧都已合成到整个画布、做过颜色管理并预乘 alpha；播放到末尾后自动从头开始。
class AnimationDecoder {
public:
    virtual ~AnimationDecoder() = default;
    // 解码下一帧到 out（尺寸相同时复用 out 的缓冲区）。delayMs 为本帧的显示时长。
    virtual bool NextFrame(Image& out, uint32_t& delayMs, std::wstring& error) = 0;
};

// 浏览器惯例：时长 ≤ 10 ms 的帧按 100 ms 播放（否则有些动图会快得离谱）
inline uint32_t NormalizeFrameDelay(uint32_t ms) { return ms <= 10 ? 100 : ms; }

// 确保 image 是 w×h 的位图（尺寸不同时重新分配）
bool EnsureImage(Image& image, uint32_t w, uint32_t h);

// 颜色管理 + 预乘（就地）：image 为未预乘的 BGRA
void PrepareForDisplay(Image& image, const std::vector<uint8_t>& icc, uint16_t cicpPrimaries,
                       uint16_t cicpTransfer, bool hasAlpha);

// 一个文件的解码器。Open 读入文件、识别格式并解析文件头；Decode 解码第一帧。
class ImageDecoder {
public:
    static std::unique_ptr<ImageDecoder> Open(const std::wstring& path, std::wstring& error);
    // 从内存打开（如 RAW 内嵌的 JPEG 预览）。name 只用来看扩展名。
    static std::unique_ptr<ImageDecoder> OpenBytes(std::shared_ptr<FileBytes> bytes, const std::wstring& name,
                                                   std::wstring& error);
    virtual ~ImageDecoder() = default;

    const ImageInfo& Info() const { return info_; }
    uint8_t Orientation() const { return orientation_; }
    // 能否快速解码出缩小到 1/2 及以下的图（如 JPEG 的 DCT 缩放），决定启动时是否先出预览图。
    virtual bool HasFastScaledDecode() const { return false; }

    // 解码第一帧：已做颜色管理、预乘 alpha，等比缩小到能放进 boxW×boxH（转正后的方向；
    // 0 表示不限），像素数不超过 kMaxDecodePixels。像素未转正，方向记在 Image::orientation。
    // fastResize：缩小时用快速滤镜（启动预览图用）。
    virtual bool Decode(uint32_t boxW, uint32_t boxH, Image& out, std::wstring& error, bool fastResize = false);

    // 动画：返回逐帧解码器（独立于本对象，可在其他线程使用）；不是动画或不支持时返回空。
    virtual std::unique_ptr<AnimationDecoder> OpenAnimation() { return nullptr; }

    // 元数据（信息面板用）：默认解析 ExifData() 返回的 EXIF 块
    virtual std::vector<MetaField> Metadata();
    // 原始 EXIF 数据（从 TIFF 头开始），另存为时写入新文件
    std::vector<uint8_t> RawExif() { return ExifData(); }

    // 矢量图（SVG）：按指定尺寸重新栅格化，放大时保持清晰。非矢量图返回 false。
    virtual bool RenderVector(uint32_t w, uint32_t h, Image& out, std::wstring& error) {
        (void)w, (void)h, (void)out, (void)error;
        return false;
    }

protected:
    // 解析文件头，填写 info_（转正后的尺寸）和 orientation_。
    virtual bool ReadHeader(std::wstring& error) = 0;
    // 解码第一帧。boxW/boxH 是未转正方向上的尺寸提示（0 = 不限），可以返回更大的图。
    virtual bool DecodeFrame(uint32_t boxW, uint32_t boxH, RawFrame& out, std::wstring& error) = 0;

    // 文件中的 EXIF 数据（从 TIFF 头开始）；没有则为空。
    virtual std::vector<uint8_t> ExifData() { return {}; }

    // 在子类中设置未转正的尺寸，自动按 orientation_ 换算 info_ 的宽高。
    void SetStoredSize(uint32_t w, uint32_t h);

    std::wstring path_;
    std::shared_ptr<FileBytes> file_;
    ImageInfo info_;
    uint8_t orientation_ = 1;
};

}  // namespace picv
