// RAW：优先使用相机内嵌的 JPEG 预览（几乎所有相机都嵌入全尺寸或接近全尺寸的预览，
// 解码速度与普通 JPEG 相同，也能用 DCT 缩放快速出预览图）；没有足够大的预览时才完整解码（去马赛克，慢）。
#include <libraw/libraw.h>

#include <algorithm>
#include <cstring>
#include <ctime>

#include "exif.h"

#include "decoders.h"
#include "pixel_ops.h"

namespace picv {
namespace {

// LibRaw 的 flip（0/3/5/6）→ EXIF 方向
uint8_t OrientationFromFlip(int flip) {
    switch (flip) {
        case 3: return 3;
        case 5: return 8;  // 逆时针 90°
        case 6: return 6;  // 顺时针 90°
        default: return 1;
    }
}

class RawDecoder : public ImageDecoder {
public:
    bool HasFastScaledDecode() const override { return preview_ && preview_->HasFastScaledDecode(); }

    bool Decode(uint32_t boxW, uint32_t boxH, Image& out, std::wstring& error, bool fastResize) override {
        if (!preview_) return ImageDecoder::Decode(boxW, boxH, out, error, fastResize);
        // 用内嵌预览：它自身的方向按 previewOrientation_ 换算，最终方向用 orientation_
        const bool swap = (orientation_ >= 5) != (preview_->Orientation() >= 5);
        if (!preview_->Decode(swap ? boxH : boxW, swap ? boxW : boxH, out, error, fastResize)) return false;
        out.orientation = orientation_;
        return true;
    }

protected:
    bool ReadHeader(std::wstring& error) override {
        raw_ = std::make_unique<LibRaw>();
        if (raw_->open_buffer(file_->data.get(), file_->size) != LIBRAW_SUCCESS) {
            error = L"无法识别的 RAW 文件";
            return false;
        }
        CaptureMetadata();
        const libraw_image_sizes_t& sizes = raw_->imgdata.sizes;
        const uint8_t flipOrientation = OrientationFromFlip(sizes.flip);
        const uint32_t rawLong = std::max<uint32_t>(sizes.width, sizes.height);

        // 找最大的 JPEG 预览
        const libraw_thumbnail_list_t& list = raw_->imgdata.thumbs_list;
        int best = -1;
        uint64_t bestArea = 0;
        for (int i = 0; i < list.thumbcount && i < LIBRAW_THUMBNAIL_MAXCOUNT; ++i) {
            const libraw_thumbnail_item_t& t = list.thumblist[i];
            const uint64_t area = uint64_t(t.twidth) * t.theight;
            if (t.tformat == LIBRAW_INTERNAL_THUMBNAIL_JPEG && area > bestArea) {
                best = i;
                bestArea = area;
            }
        }
        if (best >= 0) {
            const libraw_thumbnail_item_t& t = list.thumblist[best];
            const uint32_t thumbLong = std::max<uint32_t>(t.twidth, t.theight);
            // 预览至少有原图一半大（或长边 ≥ 2000）才用，否则完整解码
            if ((thumbLong * 2 >= rawLong || thumbLong >= 2000) && raw_->unpack_thumb_ex(best) == LIBRAW_SUCCESS &&
                raw_->imgdata.thumbnail.tformat == LIBRAW_THUMBNAIL_JPEG && raw_->imgdata.thumbnail.thumb) {
                auto bytes = std::make_shared<FileBytes>();
                bytes->size = raw_->imgdata.thumbnail.tlength;
                bytes->data.reset(new (std::nothrow) uint8_t[bytes->size]);
                if (bytes->data) {
                    std::memcpy(bytes->data.get(), raw_->imgdata.thumbnail.thumb, bytes->size);
                    std::wstring ignored;
                    preview_ = OpenBytes(std::move(bytes), L"preview.jpg", ignored);
                }
            }
        }
        info_.hasAlpha = false;
        if (preview_) {
            // 预览自带方向时以它为准，否则用 RAW 的方向
            const uint8_t own = preview_->Orientation();
            const bool ownSwaps = own >= 5;
            const uint32_t storedW = ownSwaps ? preview_->Info().height : preview_->Info().width;
            const uint32_t storedH = ownSwaps ? preview_->Info().width : preview_->Info().height;
            orientation_ = own != 1 ? own : flipOrientation;
            SetStoredSize(storedW, storedH);
            raw_.reset();  // 不再需要，释放 LibRaw 的大块内存
            return true;
        }
        // 完整解码时 LibRaw 输出的图已转正
        orientation_ = 1;
        const bool swap = flipOrientation >= 5;
        SetStoredSize(swap ? sizes.height : sizes.width, swap ? sizes.width : sizes.height);
        return true;
    }

    bool DecodeFrame(uint32_t boxW, uint32_t boxH, RawFrame& out, std::wstring& error) override {
        libraw_output_params_t& p = raw_->imgdata.params;
        p.output_bps = 8;
        p.output_color = 1;     // sRGB
        p.use_camera_wb = 1;
        // 只需要小图（启动预览）时用半尺寸模式，跳过去马赛克，快很多
        const libraw_image_sizes_t& s = raw_->imgdata.sizes;
        p.half_size = (boxW && boxH && boxW * 2 <= s.width && boxH * 2 <= s.height) ? 1 : 0;
        int err = 0;
        libraw_processed_image_t* img = nullptr;
        if (raw_->unpack() != LIBRAW_SUCCESS || raw_->dcraw_process() != LIBRAW_SUCCESS ||
            !(img = raw_->dcraw_make_mem_image(&err)) || img->type != LIBRAW_IMAGE_BITMAP || img->colors != 3 ||
            img->bits != 8) {
            if (img) LibRaw::dcraw_clear_mem(img);
            error = L"RAW 解码失败";
            return false;
        }
        const bool ok = AllocateImage(out.image, img->width, img->height);
        if (ok) {
            const uint8_t* src = img->data;
            for (uint32_t y = 0; y < out.image.height; ++y) {
                uint8_t* d = out.image.Row(y);
                for (uint32_t x = 0; x < out.image.width; ++x, src += 3, d += 4) {
                    d[0] = src[2];
                    d[1] = src[1];
                    d[2] = src[0];
                    d[3] = 255;
                }
            }
        }
        LibRaw::dcraw_clear_mem(img);
        if (!ok) error = L"内存不足";
        return ok;
    }

public:
    // 大多数 RAW（CR2/NEF/ARW/DNG…）本身是 TIFF 结构，直接解析；否则用 LibRaw 解析出的字段
    std::vector<MetaField> Metadata() override {
        std::vector<uint8_t> tiff = NormalizeExif(file_->data.get(), std::min<size_t>(file_->size, 64u << 20));
        std::vector<MetaField> fields = ParseExifFields(tiff.data(), tiff.size());
        return fields.size() >= 3 ? fields : librawFields_;
    }

private:
    void CaptureMetadata() {
        const auto& d = raw_->imgdata;
        auto add = [&](const wchar_t* label, std::wstring v) {
            if (!v.empty()) librawFields_.push_back({label, std::move(v)});
        };
        auto widen = [](const char* s) { return std::wstring(s, s + std::strlen(s)); };
        add(L"相机", widen(d.idata.make) + (d.idata.make[0] ? L" " : L"") + widen(d.idata.model));
        add(L"镜头", widen(d.lens.Lens));
        wchar_t buf[64];
        if (d.other.timestamp > 0) {
            tm t{};
            const time_t ts = d.other.timestamp;
            localtime_s(&t, &ts);
            wcsftime(buf, 64, L"%Y-%m-%d %H:%M:%S", &t);
            add(L"拍摄时间", buf);
        }
        if (d.other.shutter > 0) {
            if (d.other.shutter < 1) {
                swprintf_s(buf, L"1/%.0f 秒", 1.0 / d.other.shutter);
            } else {
                swprintf_s(buf, L"%.1f 秒", d.other.shutter);
            }
            add(L"快门", buf);
        }
        if (d.other.aperture > 0) {
            swprintf_s(buf, L"f/%.1f", d.other.aperture);
            add(L"光圈", buf);
        }
        if (d.other.iso_speed > 0) {
            swprintf_s(buf, L"%.0f", d.other.iso_speed);
            add(L"ISO", buf);
        }
        if (d.other.focal_len > 0) {
            swprintf_s(buf, L"%.0f mm", d.other.focal_len);
            add(L"焦距", buf);
        }
        add(L"作者", widen(d.other.artist));
    }

    std::unique_ptr<LibRaw> raw_;
    std::unique_ptr<ImageDecoder> preview_;
    std::vector<MetaField> librawFields_;
};

}  // namespace

std::unique_ptr<ImageDecoder> NewRawDecoder() {
    return std::make_unique<RawDecoder>();
}

}  // namespace picv
