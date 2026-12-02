#include <spng.h>

#include <cstring>

#include "decoders.h"
#include "exif.h"
#include "pixel_ops.h"

namespace picv {
namespace {

// APNG：IDAT 之前出现 acTL 块
bool IsAnimatedPng(const uint8_t* d, size_t n) {
    size_t pos = 8;
    while (pos + 8 <= n) {
        const uint32_t len = (uint32_t(d[pos]) << 24) | (d[pos + 1] << 16) | (d[pos + 2] << 8) | d[pos + 3];
        const uint8_t* type = d + pos + 4;
        if (std::memcmp(type, "acTL", 4) == 0) return true;
        if (std::memcmp(type, "IDAT", 4) == 0) return false;
        pos += size_t(len) + 12;
    }
    return false;
}

class PngDecoder : public ImageDecoder {
public:
    ~PngDecoder() override {
        if (ctx_) spng_ctx_free(ctx_);
    }
    std::unique_ptr<AnimationDecoder> OpenAnimation() override {
        return info_.animated ? NewApngAnimation(file_) : nullptr;
    }

protected:
    std::vector<uint8_t> ExifData() override {
        spng_exif exif{};
        if (spng_get_exif(ctx_, &exif) != 0 || !exif.data) return {};
        return NormalizeExif(reinterpret_cast<const uint8_t*>(exif.data), exif.length);
    }
protected:
    bool ReadHeader(std::wstring& error) override {
        ctx_ = spng_ctx_new(0);
        spng_ihdr ihdr{};
        if (!ctx_ || spng_set_crc_action(ctx_, SPNG_CRC_USE, SPNG_CRC_USE) != 0 ||
            spng_set_png_buffer(ctx_, file_->data.get(), file_->size) != 0 ||
            spng_get_ihdr(ctx_, &ihdr) != 0) {
            error = L"PNG 文件头无效";
            return false;
        }
        spng_exif exif{};
        if (spng_get_exif(ctx_, &exif) == 0 && exif.data) {
            orientation_ = ExifOrientation(reinterpret_cast<const uint8_t*>(exif.data), exif.length);
        }
        spng_trns trns{};
        info_.hasAlpha = ihdr.color_type == SPNG_COLOR_TYPE_TRUECOLOR_ALPHA ||
                         ihdr.color_type == SPNG_COLOR_TYPE_GRAYSCALE_ALPHA ||
                         spng_get_trns(ctx_, &trns) == 0;
        info_.animated = IsAnimatedPng(file_->data.get(), file_->size);
        SetStoredSize(ihdr.width, ihdr.height);
        width_ = ihdr.width;
        height_ = ihdr.height;
        return true;
    }

    bool DecodeFrame(uint32_t, uint32_t, RawFrame& out, std::wstring& error) override {
        spng_iccp iccp{};
        if (spng_get_iccp(ctx_, &iccp) == 0 && iccp.profile && iccp.profile_len) {
            const uint8_t* p = reinterpret_cast<const uint8_t*>(iccp.profile);
            out.icc.assign(p, p + iccp.profile_len);
        }
        size_t size = 0;
        if (spng_decoded_image_size(ctx_, SPNG_FMT_RGBA8, &size) != 0 ||
            !AllocateImage(out.image, width_, height_) ||
            size != size_t(out.image.stride) * height_) {
            error = L"内存不足";
            return false;
        }
        const int rc = spng_decode_image(ctx_, out.image.pixels.get(), size, SPNG_FMT_RGBA8,
                                         SPNG_DECODE_TRNS);
        if (rc != 0) {
            error = L"PNG 解码失败";
            return false;
        }
        SwapRedBlue(out.image);
        return true;
    }

private:
    spng_ctx* ctx_ = nullptr;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
};

}  // namespace

std::unique_ptr<ImageDecoder> NewPngDecoder() {
    return std::make_unique<PngDecoder>();
}

}  // namespace picv
