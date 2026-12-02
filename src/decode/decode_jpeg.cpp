#include <turbojpeg.h>

#include <cstring>
#include <new>

#include "color.h"
#include "decoders.h"
#include "exif.h"
#include "pixel_ops.h"

namespace picv {
namespace {

// Adobe APP14 段存在时，CMYK 数据是反相存储的
bool HasAdobeMarker(const uint8_t* d, size_t n) {
    size_t pos = 2;
    while (pos + 4 <= n && d[pos] == 0xFF) {
        const uint8_t marker = d[pos + 1];
        if (marker == 0xDA || marker == 0xD9) break;
        const size_t len = (size_t(d[pos + 2]) << 8) | d[pos + 3];
        if (marker == 0xEE && len >= 7 && pos + 9 <= n && std::memcmp(d + pos + 4, "Adobe", 5) == 0) {
            return true;
        }
        pos += 2 + len;
    }
    return false;
}

class JpegDecoder : public ImageDecoder {
public:
    ~JpegDecoder() override {
        if (tj_) tj3Destroy(tj_);
    }
    bool HasFastScaledDecode() const override { return true; }

protected:
    std::vector<uint8_t> ExifData() override {
        size_t n = 0;
        const uint8_t* p = FindJpegExif(file_->data.get(), file_->size, n);
        return p ? std::vector<uint8_t>(p, p + n) : std::vector<uint8_t>();
    }

protected:
    bool ReadHeader(std::wstring& error) override {
        tj_ = tj3Init(TJINIT_DECOMPRESS);
        if (!tj_ || tj3DecompressHeader(tj_, file_->data.get(), file_->size) != 0) {
            error = L"JPEG 文件头无效";
            return false;
        }
        width_ = tj3Get(tj_, TJPARAM_JPEGWIDTH);
        height_ = tj3Get(tj_, TJPARAM_JPEGHEIGHT);
        const int cs = tj3Get(tj_, TJPARAM_COLORSPACE);
        cmyk_ = cs == TJCS_CMYK || cs == TJCS_YCCK;
        size_t exifSize = 0;
        if (const uint8_t* exif = FindJpegExif(file_->data.get(), file_->size, exifSize)) {
            orientation_ = ExifOrientationFromTiff(exif, exifSize);
        }
        SetStoredSize(uint32_t(width_), uint32_t(height_));
        info_.hasAlpha = false;
        return true;
    }

    bool DecodeFrame(uint32_t boxW, uint32_t boxH, RawFrame& out, std::wstring& error) override {
        // 选能覆盖目标尺寸的最小 DCT 缩放比例。只用 1/2、1/4、1/8：
        // 它们有专门的快速 IDCT；3/4、5/8 之类反而比完整解码还慢（4K 图实测）。
        double need = 1.0;
        if (boxW) need = std::min(need, double(boxW) / width_);
        if (boxH) need = std::min(need, double(boxH) / height_);
        tjscalingfactor best = {1, 1};
        for (int denom = 2; denom <= 8; denom *= 2) {
            if (1.0 / denom >= need) best = {1, denom};
        }
        tj3SetScalingFactor(tj_, best);
        tj3Set(tj_, TJPARAM_FASTDCT, need < 1.0 ? 1 : 0);  // 预览图用快速 IDCT
        const int w = TJSCALED(width_, best);
        const int h = TJSCALED(height_, best);

        unsigned char* icc = nullptr;
        size_t iccSize = 0;
        if (tj3GetICCProfile(tj_, &icc, &iccSize) == 0 && icc) {
            out.icc.assign(icc, icc + iccSize);
            tj3Free(icc);
        }

        const uint8_t* data = file_->data.get();
        if (cmyk_) {
            std::unique_ptr<uint8_t[]> buf(new (std::nothrow) uint8_t[size_t(w) * h * 4]);
            if (!buf) {
                error = L"内存不足";
                return false;
            }
            if (!Decompress(buf.get(), w * 4, TJPF_CMYK, error)) return false;
            const bool inverted = HasAdobeMarker(data, file_->size);
            if (!CmykToBgra(buf.get(), size_t(w) * 4, uint32_t(w), uint32_t(h), inverted,
                            out.icc.data(), out.icc.size(), out.image)) {
                error = L"内存不足";
                return false;
            }
            out.icc.clear();  // 已在 CMYK 转换中用过
            return true;
        }
        if (!AllocateImage(out.image, uint32_t(w), uint32_t(h))) {
            error = L"内存不足";
            return false;
        }
        return Decompress(out.image.pixels.get(), int(out.image.stride), TJPF_BGRA, error);
    }

private:
    bool Decompress(uint8_t* dst, int pitch, int pixelFormat, std::wstring& error) {
        if (tj3Decompress8(tj_, file_->data.get(), file_->size, dst, pitch, pixelFormat) != 0 &&
            tj3GetErrorCode(tj_) != TJERR_WARNING) {  // 警告（如文件被截断）仍显示已解出的部分
            error = L"JPEG 解码失败";
            return false;
        }
        return true;
    }

    tjhandle tj_ = nullptr;
    int width_ = 0;
    int height_ = 0;
    bool cmyk_ = false;
};

}  // namespace

std::unique_ptr<ImageDecoder> NewJpegDecoder() {
    return std::make_unique<JpegDecoder>();
}

}  // namespace picv
