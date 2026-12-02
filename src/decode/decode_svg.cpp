// SVG / SVGZ：用 lunasvg 按文档的固有尺寸栅格化（放大时重新栅格化在 M3 中实现）。
#include <lunasvg/lunasvg.h>
#include <zlib.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

#include "decoders.h"
#include "pixel_ops.h"

namespace picv {
namespace {

// gzip 解压（SVGZ）
bool Gunzip(const uint8_t* data, size_t size, std::string& out) {
    z_stream zs{};
    if (inflateInit2(&zs, 16 + MAX_WBITS) != Z_OK) return false;
    zs.next_in = const_cast<Bytef*>(data);
    zs.avail_in = uInt(size);
    char buf[64 * 1024];
    int rc;
    do {
        zs.next_out = reinterpret_cast<Bytef*>(buf);
        zs.avail_out = sizeof(buf);
        rc = inflate(&zs, Z_NO_FLUSH);
        if (rc != Z_OK && rc != Z_STREAM_END) break;
        out.append(buf, sizeof(buf) - zs.avail_out);
        if (out.size() > (256u << 20)) rc = Z_MEM_ERROR;  // 防止解压炸弹
    } while (rc == Z_OK);
    inflateEnd(&zs);
    return rc == Z_STREAM_END;
}

constexpr uint32_t kDefaultSvgSize = 1024;  // 没有指定尺寸的 SVG

class SvgDecoder : public ImageDecoder {
protected:
    bool ReadHeader(std::wstring& error) override {
        const uint8_t* d = file_->data.get();
        if (file_->size >= 2 && d[0] == 0x1F && d[1] == 0x8B) {
            if (!Gunzip(d, file_->size, text_)) {
                error = L"SVGZ 解压失败";
                return false;
            }
        } else {
            text_.assign(reinterpret_cast<const char*>(d), file_->size);
        }
        doc_ = lunasvg::Document::loadFromData(text_.data(), text_.size());
        if (!doc_) {
            error = L"SVG 解析失败";
            return false;
        }
        double w = doc_->width(), h = doc_->height();
        if (!(w > 0 && h > 0)) {
            w = h = kDefaultSvgSize;
        }
        const double s = std::min(1.0, double(kMaxRasterDim) / std::max(w, h));
        width_ = std::max(1u, uint32_t(std::lround(w * s)));
        height_ = std::max(1u, uint32_t(std::lround(h * s)));
        info_.hasAlpha = true;
        info_.vector = true;
        SetStoredSize(width_, height_);
        return true;
    }

    bool DecodeFrame(uint32_t, uint32_t, RawFrame& out, std::wstring& error) override {
        out.premultiplied = true;
        return Render(width_, height_, out.image, error);
    }

public:
    bool RenderVector(uint32_t w, uint32_t h, Image& out, std::wstring& error) override {
        if (!Render(std::min(w, kMaxRasterDim), std::min(h, kMaxRasterDim), out, error)) return false;
        out.hasAlpha = true;
        out.orientation = 1;
        return true;
    }

private:
    bool Render(uint32_t w, uint32_t h, Image& out, std::wstring& error) {
        lunasvg::Bitmap bmp = doc_->renderToBitmap(int(w), int(h), 0x00000000);
        if (bmp.isNull() || !AllocateImage(out, uint32_t(bmp.width()), uint32_t(bmp.height()))) {
            error = L"SVG 渲染失败";
            return false;
        }
        // lunasvg 输出预乘的 ARGB32（小端序内存中即 BGRA）
        for (uint32_t y = 0; y < out.height; ++y) {
            std::memcpy(out.Row(y), bmp.data() + size_t(y) * bmp.stride(), size_t(out.width) * 4);
        }
        return true;
    }

private:
    std::string text_;
    std::unique_ptr<lunasvg::Document> doc_;
    uint32_t width_ = 0, height_ = 0;
};

}  // namespace

std::unique_ptr<ImageDecoder> NewSvgDecoder() {
    return std::make_unique<SvgDecoder>();
}

}  // namespace picv
