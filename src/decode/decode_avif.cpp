#include <avif/avif.h>

#include <algorithm>
#include <thread>
#include <vector>

#include "decoders.h"
#include "pixel_ops.h"

namespace picv {
namespace {

// 2×2 整数矩阵：显示坐标 = M × 存储坐标（以图像中心为原点）
struct Mat {
    int a, b, c, d;
    Mat operator*(const Mat& o) const {
        return {a * o.a + b * o.c, a * o.b + b * o.d, c * o.a + d * o.c, c * o.b + d * o.d};
    }
    bool operator==(const Mat& o) const { return a == o.a && b == o.b && c == o.c && d == o.d; }
};

// EXIF 方向 1–8 对应的矩阵（与 OrientImage / 渲染器一致）
constexpr Mat kExif[9] = {{1, 0, 0, 1},  {1, 0, 0, 1},  {-1, 0, 0, 1}, {-1, 0, 0, -1}, {1, 0, 0, -1},
                          {0, 1, 1, 0},  {0, -1, 1, 0}, {0, -1, -1, 0}, {0, 1, -1, 0}};

// AVIF 的 irot（逆时针旋转 90°×angle）和 imir（镜像）先后作用，换算成 EXIF 方向
uint8_t OrientationFromTransforms(const avifImage* img) {
    Mat m = kExif[1];
    if (img->transformFlags & AVIF_TRANSFORM_IROT) {
        for (int i = 0; i < (img->irot.angle & 3); ++i) m = kExif[8] * m;  // 逆时针 90° = EXIF 8
    }
    if (img->transformFlags & AVIF_TRANSFORM_IMIR) {
        m = (img->imir.axis == 0 ? kExif[4] : kExif[2]) * m;  // 0：上下翻转；1：左右翻转
    }
    for (uint8_t i = 1; i <= 8; ++i) {
        if (kExif[i] == m) return i;
    }
    return 1;
}

avifDecoder* CreateAvifDecoder(const FileBytes& file) {
    avifDecoder* dec = avifDecoderCreate();
    if (!dec) return nullptr;
    dec->maxThreads = int(std::clamp(std::thread::hardware_concurrency(), 1u, 16u));
    dec->strictFlags = AVIF_STRICT_DISABLED;  // 尽量容忍不规范的文件
    if (avifDecoderSetIOMemory(dec, file.data.get(), file.size) != AVIF_RESULT_OK ||
        avifDecoderParse(dec) != AVIF_RESULT_OK) {
        avifDecoderDestroy(dec);
        return nullptr;
    }
    return dec;
}

// 把当前帧（YUV）转换成未预乘 BGRA，并取出色彩信息
bool ConvertAvifFrame(const avifImage* img, Image& out, std::vector<uint8_t>& icc, uint16_t& primaries,
                      uint16_t& transfer) {
    if (img->icc.size) {
        icc.assign(img->icc.data, img->icc.data + img->icc.size);
    } else {
        primaries = uint16_t(img->colorPrimaries);
        transfer = uint16_t(img->transferCharacteristics);
    }
    if (!EnsureImage(out, img->width, img->height)) return false;
    avifRGBImage rgb;
    avifRGBImageSetDefaults(&rgb, img);
    rgb.format = AVIF_RGB_FORMAT_BGRA;
    rgb.depth = 8;
    rgb.pixels = out.pixels.get();
    rgb.rowBytes = out.stride;
    return avifImageYUVToRGB(img, &rgb) == AVIF_RESULT_OK;
}

class AvifAnimation : public AnimationDecoder {
public:
    explicit AvifAnimation(std::shared_ptr<FileBytes> file) : file_(std::move(file)) {
        dec_ = CreateAvifDecoder(*file_);
        if (dec_) {
            orientation_ = OrientationFromTransforms(dec_->image);
            hasAlpha_ = dec_->alphaPresent != AVIF_FALSE;
        }
    }
    ~AvifAnimation() override {
        if (dec_) avifDecoderDestroy(dec_);
    }

    bool NextFrame(Image& out, uint32_t& delayMs, std::wstring& error) override {
        avifResult r = dec_ ? avifDecoderNextImage(dec_) : AVIF_RESULT_UNKNOWN_ERROR;
        if (r == AVIF_RESULT_NO_IMAGES_REMAINING) {  // 到末尾，从头开始
            r = avifDecoderReset(dec_);
            if (r == AVIF_RESULT_OK) r = avifDecoderNextImage(dec_);
        }
        std::vector<uint8_t> icc;
        uint16_t primaries = 0, transfer = 0;
        if (r != AVIF_RESULT_OK || !ConvertAvifFrame(dec_->image, out, icc, primaries, transfer)) {
            error = L"AVIF 动画解码失败";
            return false;
        }
        PrepareForDisplay(out, icc, primaries, transfer, hasAlpha_);
        out.hasAlpha = hasAlpha_;
        out.orientation = orientation_;
        delayMs = NormalizeFrameDelay(uint32_t(dec_->imageTiming.duration * 1000.0 + 0.5));
        return true;
    }

private:
    std::shared_ptr<FileBytes> file_;
    avifDecoder* dec_ = nullptr;
    uint8_t orientation_ = 1;
    bool hasAlpha_ = false;
};

class AvifDecoder : public ImageDecoder {
public:
    ~AvifDecoder() override {
        if (dec_) avifDecoderDestroy(dec_);
    }
    std::unique_ptr<AnimationDecoder> OpenAnimation() override {
        return info_.animated ? std::make_unique<AvifAnimation>(file_) : nullptr;
    }

protected:
    std::vector<uint8_t> ExifData() override {
        const avifRWData& exif = dec_->image->exif;
        return exif.size ? NormalizeExif(exif.data, exif.size) : std::vector<uint8_t>();
    }
protected:
    bool ReadHeader(std::wstring& error) override {
        dec_ = CreateAvifDecoder(*file_);
        if (!dec_) {
            error = L"AVIF 文件头无效";
            return false;
        }
        const avifImage* img = dec_->image;
        orientation_ = OrientationFromTransforms(img);
        info_.hasAlpha = dec_->alphaPresent != AVIF_FALSE;
        info_.animated = dec_->imageCount > 1;
        SetStoredSize(img->width, img->height);
        return true;
    }

    bool DecodeFrame(uint32_t, uint32_t, RawFrame& out, std::wstring& error) override {
        if (avifDecoderNthImage(dec_, 0) != AVIF_RESULT_OK ||
            !ConvertAvifFrame(dec_->image, out.image, out.icc, out.cicpPrimaries, out.cicpTransfer)) {
            error = L"AVIF 解码失败";
            return false;
        }
        return true;
    }

private:
    avifDecoder* dec_ = nullptr;
};

}  // namespace

std::unique_ptr<ImageDecoder> NewAvifDecoder() {
    return std::make_unique<AvifDecoder>();
}

}  // namespace picv
