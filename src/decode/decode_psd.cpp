// PSD / PSB：只读取文件中保存的合成图（Photoshop 默认勾选"最大兼容"时会保存）。
// 不合成图层：图层样式、调整图层、智能对象等无法在 Photoshop 之外正确还原。
#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>
#include <vector>

#include "color.h"
#include "decoders.h"
#include "exif.h"
#include "pixel_ops.h"

namespace picv {
namespace {

// 大端序读取
struct Reader {
    const uint8_t* d;
    size_t n;
    size_t pos = 0;
    bool ok = true;

    bool Has(size_t k) {
        if (k > n - pos) ok = false;
        return ok;
    }
    uint8_t U8() { return Has(1) ? d[pos++] : 0; }
    uint16_t U16() {
        if (!Has(2)) return 0;
        uint16_t v = uint16_t((d[pos] << 8) | d[pos + 1]);
        pos += 2;
        return v;
    }
    uint32_t U32() {
        if (!Has(4)) return 0;
        uint32_t v = (uint32_t(d[pos]) << 24) | (d[pos + 1] << 16) | (d[pos + 2] << 8) | d[pos + 3];
        pos += 4;
        return v;
    }
    uint64_t U64() {
        const uint64_t hi = U32();
        return (hi << 32) | U32();
    }
    void Skip(uint64_t k) {
        if (k > n - pos) {
            ok = false;
            pos = n;
        } else {
            pos += size_t(k);
        }
    }
};

enum PsdMode { kBitmap = 0, kGray = 1, kIndexed = 2, kRgb = 3, kCmyk = 4 };

// PackBits 解压一行；返回 false 表示数据损坏
bool UnpackBits(const uint8_t* src, size_t srcLen, uint8_t* dst, size_t dstLen) {
    size_t i = 0, o = 0;
    while (o < dstLen && i < srcLen) {
        const int8_t h = int8_t(src[i++]);
        if (h >= 0) {
            const size_t count = size_t(h) + 1;
            if (i + count > srcLen || o + count > dstLen) return false;
            std::memcpy(dst + o, src + i, count);
            i += count;
            o += count;
        } else if (h != -128) {
            const size_t count = size_t(1 - h);
            if (i >= srcLen || o + count > dstLen) return false;
            std::memset(dst + o, src[i++], count);
            o += count;
        }
    }
    return o == dstLen;
}

class PsdDecoder : public ImageDecoder {
protected:
    bool ReadHeader(std::wstring& error) override {
        Reader r{file_->data.get(), file_->size};
        if (r.U32() != 0x38425053) {  // "8BPS"
            error = L"PSD 文件头无效";
            return false;
        }
        const uint16_t version = r.U16();
        psb_ = version == 2;
        r.Skip(6);
        channels_ = r.U16();
        height_ = r.U32();
        width_ = r.U32();
        depth_ = r.U16();
        mode_ = r.U16();
        if (!r.ok || (version != 1 && version != 2) || channels_ == 0 || width_ == 0 || height_ == 0) {
            error = L"PSD 文件头无效";
            return false;
        }
        const bool modeOk = (mode_ == kGray || mode_ == kRgb || mode_ == kCmyk || mode_ == kIndexed) &&
                            (depth_ == 8 || depth_ == 16 || depth_ == 32) && !(mode_ == kIndexed && depth_ != 8) &&
                            !(mode_ == kCmyk && depth_ == 32);
        if (!modeOk) {
            error = L"不支持的 PSD 颜色模式或位深";
            return false;
        }

        // 颜色模式数据（索引色的调色板）
        const uint32_t colorDataLen = r.U32();
        if (mode_ == kIndexed && colorDataLen >= 768 && r.Has(768)) {
            palette_.assign(r.d + r.pos, r.d + r.pos + 768);
        }
        r.Skip(colorDataLen);

        // 图像资源：ICC（1039）、"是否有真正的合成图"（1057）
        const uint32_t resLen = r.U32();
        const size_t resEnd = r.pos + resLen;
        bool hasMergedData = true;
        while (r.ok && r.pos + 12 <= resEnd) {
            if (r.U32() != 0x3842494D) break;  // "8BIM"
            const uint16_t id = r.U16();
            const uint8_t nameLen = r.U8();
            r.Skip((nameLen + 1) & 1 ? nameLen + 1 : nameLen);  // Pascal 字符串，含长度字节补齐到偶数
            const uint32_t size = r.U32();
            if (!r.Has(size)) break;
            if (id == 1039) {
                icc_.assign(r.d + r.pos, r.d + r.pos + size);
            } else if (id == 1058) {  // EXIF
                exif_ = NormalizeExif(r.d + r.pos, size);
            } else if (id == 1057 && size >= 5) {
                hasMergedData = r.d[r.pos + 4] != 0;
            }
            r.Skip(size + (size & 1));
        }
        r.pos = resEnd;
        if (!hasMergedData) {
            error = L"PSD 未保存合成图（需在 Photoshop 中勾选\"最大兼容\"后保存）";
            return false;
        }
        // 图层与蒙版信息：跳过
        r.Skip(psb_ ? r.U64() : r.U32());
        if (!r.ok || !r.Has(2)) {
            error = L"PSD 文件不完整";
            return false;
        }
        imageData_ = r.pos;

        const int colorChannels = mode_ == kRgb ? 3 : mode_ == kCmyk ? 4 : 1;
        info_.hasAlpha = mode_ != kIndexed && channels_ > colorChannels;
        readChannels_ = std::min<int>(channels_, colorChannels + (info_.hasAlpha ? 1 : 0));
        SetStoredSize(width_, height_);
        return true;
    }

    bool DecodeFrame(uint32_t, uint32_t, RawFrame& out, std::wstring& error) override {
        Reader r{file_->data.get(), file_->size, imageData_};
        const uint16_t compression = r.U16();
        const size_t bytesPerSample = depth_ / 8;
        const size_t rowBytes = size_t(width_) * bytesPerSample;
        const size_t planeBytes = rowBytes * height_;
        std::vector<uint8_t> planes;
        try {
            planes.resize(planeBytes * readChannels_);
        } catch (const std::bad_alloc&) {
            error = L"内存不足";
            return false;
        }

        if (compression == 0) {  // 未压缩：各通道依次存放
            if (!r.Has(planes.size())) {
                error = L"PSD 文件不完整";
                return false;
            }
            std::memcpy(planes.data(), r.d + r.pos, planes.size());
        } else if (compression == 1) {  // RLE（PackBits）：先是所有通道所有行的字节数表
            const size_t rows = size_t(channels_) * height_;
            const size_t countSize = psb_ ? 4 : 2;
            if (!r.Has(rows * countSize)) {
                error = L"PSD 文件不完整";
                return false;
            }
            std::vector<uint32_t> counts(rows);
            for (size_t i = 0; i < rows; ++i) counts[i] = psb_ ? r.U32() : r.U16();
            const size_t needRows = size_t(readChannels_) * height_;
            for (size_t i = 0; i < needRows; ++i) {
                if (!r.Has(counts[i]) || !UnpackBits(r.d + r.pos, counts[i], planes.data() + i * rowBytes, rowBytes)) {
                    error = L"PSD 数据损坏";
                    return false;
                }
                r.pos += counts[i];
            }
        } else {
            error = L"不支持的 PSD 压缩方式";
            return false;
        }

        // 16 位取高字节（大端序的第一个字节）；32 位是线性的浮点数，颜色通道要做 sRGB 编码
        const int alphaChannel = mode_ == kRgb ? 3 : mode_ == kCmyk ? 4 : 1;
        auto sample = [&](int channel, size_t x, size_t y) -> uint8_t {
            const uint8_t* p = &planes[channel * planeBytes + y * rowBytes + x * bytesPerSample];
            if (depth_ != 32) return p[0];
            const uint32_t bits = (uint32_t(p[0]) << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
            float f;
            std::memcpy(&f, &bits, 4);
            f = std::clamp(f, 0.f, 1.f);  // NaN 也会落到范围内的某一端以外，下面再兜底
            if (!(f >= 0.f)) f = 0.f;
            if (channel != alphaChannel) {
                f = f <= 0.0031308f ? f * 12.92f : 1.055f * std::pow(f, 1.f / 2.4f) - 0.055f;
            }
            return uint8_t(std::lround(f * 255.f));
        };

        if (mode_ == kCmyk) {
            std::vector<uint8_t> cmyk(size_t(width_) * height_ * 4);
            for (size_t y = 0; y < height_; ++y) {
                for (size_t x = 0; x < width_; ++x) {
                    uint8_t* p = &cmyk[(y * width_ + x) * 4];
                    for (int c = 0; c < 4; ++c) p[c] = sample(c, x, y);
                }
            }
            // PSD 中的 CMYK 是反相存储的（255 = 无油墨）
            if (!CmykToBgra(cmyk.data(), size_t(width_) * 4, width_, height_, true, icc_.data(), icc_.size(),
                            out.image)) {
                error = L"内存不足";
                return false;
            }
            if (info_.hasAlpha) {
                for (uint32_t y = 0; y < height_; ++y) {
                    uint8_t* d = out.image.Row(y);
                    for (uint32_t x = 0; x < width_; ++x) d[x * 4 + 3] = sample(4, x, y);
                }
            }
            return true;
        }

        if (!AllocateImage(out.image, width_, height_)) {
            error = L"内存不足";
            return false;
        }
        for (uint32_t y = 0; y < height_; ++y) {
            uint8_t* d = out.image.Row(y);
            for (uint32_t x = 0; x < width_; ++x, d += 4) {
                if (mode_ == kRgb) {
                    d[2] = sample(0, x, y);
                    d[1] = sample(1, x, y);
                    d[0] = sample(2, x, y);
                    d[3] = info_.hasAlpha ? sample(3, x, y) : 255;
                } else if (mode_ == kGray) {
                    d[0] = d[1] = d[2] = sample(0, x, y);
                    d[3] = info_.hasAlpha ? sample(1, x, y) : 255;
                } else {  // 索引色：调色板为 256 个 R、256 个 G、256 个 B
                    const uint8_t i = sample(0, x, y);
                    const bool hasPalette = palette_.size() >= 768;
                    d[2] = hasPalette ? palette_[i] : i;
                    d[1] = hasPalette ? palette_[256 + i] : i;
                    d[0] = hasPalette ? palette_[512 + i] : i;
                    d[3] = 255;
                }
                // Photoshop 的合成图在半透明处混入了白色背景，去掉它（与 stb_image 的做法相同）
                if (info_.hasAlpha && d[3] != 0 && d[3] != 255) {
                    const int a = d[3];
                    for (int c = 0; c < 3; ++c) {
                        const int v = (int(d[c]) - 255 + a) * 255 / a;
                        d[c] = uint8_t(std::clamp(v, 0, 255));
                    }
                }
            }
        }
        if (mode_ == kRgb) out.icc = icc_;
        return true;
    }

private:
    bool psb_ = false;
    uint16_t channels_ = 0;
    uint32_t width_ = 0, height_ = 0;
    uint16_t depth_ = 0, mode_ = 0;
    int readChannels_ = 0;
    size_t imageData_ = 0;
    std::vector<uint8_t> palette_;
    std::vector<uint8_t> icc_;
    std::vector<uint8_t> exif_;

protected:
    std::vector<uint8_t> ExifData() override { return exif_; }
};

}  // namespace

std::unique_ptr<ImageDecoder> NewPsdDecoder() {
    return std::make_unique<PsdDecoder>();
}

}  // namespace picv
