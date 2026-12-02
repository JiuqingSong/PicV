#include <avif/avif.h>

#include <algorithm>
#include <thread>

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

class AvifDecoder : public ImageDecoder {
public:
    ~AvifDecoder() override {
        if (dec_) avifDecoderDestroy(dec_);
    }

protected:
    bool ReadHeader(std::wstring& error) override {
        dec_ = avifDecoderCreate();
        if (!dec_) {
            error = L"内存不足";
            return false;
        }
        dec_->maxThreads = int(std::clamp(std::thread::hardware_concurrency(), 1u, 16u));
        dec_->strictFlags = AVIF_STRICT_DISABLED;  // 尽量容忍不规范的文件
        if (avifDecoderSetIOMemory(dec_, file_->data.get(), file_->size) != AVIF_RESULT_OK ||
            avifDecoderParse(dec_) != AVIF_RESULT_OK) {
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
        if (avifDecoderNthImage(dec_, 0) != AVIF_RESULT_OK) {
            error = L"AVIF 解码失败";
            return false;
        }
        const avifImage* img = dec_->image;
        if (img->icc.size) {
            out.icc.assign(img->icc.data, img->icc.data + img->icc.size);
        } else {
            out.cicpPrimaries = uint16_t(img->colorPrimaries);
            out.cicpTransfer = uint16_t(img->transferCharacteristics);
        }
        if (!AllocateImage(out.image, img->width, img->height)) {
            error = L"内存不足";
            return false;
        }
        avifRGBImage rgb;
        avifRGBImageSetDefaults(&rgb, img);
        rgb.format = AVIF_RGB_FORMAT_BGRA;
        rgb.depth = 8;
        rgb.pixels = out.image.pixels.get();
        rgb.rowBytes = out.image.stride;
        if (avifImageYUVToRGB(img, &rgb) != AVIF_RESULT_OK) {
            error = L"AVIF 颜色转换失败";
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
