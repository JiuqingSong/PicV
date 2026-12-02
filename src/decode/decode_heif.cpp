#include <libheif/heif.h>

#include <cstring>
#include <mutex>

#include "decoders.h"
#include "pixel_ops.h"

namespace picv {
namespace {

class HeifDecoder : public ImageDecoder {
public:
    ~HeifDecoder() override {
        if (handle_) heif_image_handle_release(handle_);
        if (ctx_) heif_context_free(ctx_);
    }

protected:
    std::vector<uint8_t> ExifData() override {
        heif_item_id id = 0;
        if (heif_image_handle_get_list_of_metadata_block_IDs(handle_, "Exif", &id, 1) < 1) return {};
        const size_t size = heif_image_handle_get_metadata_size(handle_, id);
        std::vector<uint8_t> raw(size);
        if (!size || heif_image_handle_get_metadata(handle_, id, raw.data()).code != heif_error_Ok) return {};
        return NormalizeExif(raw.data(), raw.size());
    }
protected:
    bool ReadHeader(std::wstring& error) override {
        static std::once_flag once;
        std::call_once(once, [] { heif_init(nullptr); });
        ctx_ = heif_context_alloc();
        if (!ctx_ ||
            heif_context_read_from_memory_without_copy(ctx_, file_->data.get(), file_->size, nullptr).code !=
                heif_error_Ok ||
            heif_context_get_primary_image_handle(ctx_, &handle_).code != heif_error_Ok) {
            error = L"HEIF 文件头无效";
            return false;
        }
        // libheif 解码时会自行应用旋转/镜像，这里拿到的就是转正后的尺寸
        SetStoredSize(uint32_t(heif_image_handle_get_width(handle_)),
                      uint32_t(heif_image_handle_get_height(handle_)));
        info_.hasAlpha = heif_image_handle_has_alpha_channel(handle_) != 0;
        return true;
    }

    bool DecodeFrame(uint32_t, uint32_t, RawFrame& out, std::wstring& error) override {
        switch (heif_image_handle_get_color_profile_type(handle_)) {
            case heif_color_profile_type_prof:
            case heif_color_profile_type_rICC: {
                const size_t n = heif_image_handle_get_raw_color_profile_size(handle_);
                out.icc.resize(n);
                if (n && heif_image_handle_get_raw_color_profile(handle_, out.icc.data()).code != heif_error_Ok) {
                    out.icc.clear();
                }
                break;
            }
            case heif_color_profile_type_nclx: {
                heif_color_profile_nclx* nclx = nullptr;
                if (heif_image_handle_get_nclx_color_profile(handle_, &nclx).code == heif_error_Ok && nclx) {
                    out.cicpPrimaries = uint16_t(nclx->color_primaries);
                    out.cicpTransfer = uint16_t(nclx->transfer_characteristics);
                    heif_nclx_color_profile_free(nclx);
                }
                break;
            }
            default:
                break;
        }

        heif_image* img = nullptr;
        if (heif_decode_image(handle_, &img, heif_colorspace_RGB, heif_chroma_interleaved_RGBA, nullptr)
                .code != heif_error_Ok) {
            error = L"HEIF 解码失败";
            return false;
        }
        size_t stride = 0;
        const uint8_t* src = heif_image_get_plane_readonly2(img, heif_channel_interleaved, &stride);
        const int w = heif_image_get_width(img, heif_channel_interleaved);
        const int h = heif_image_get_height(img, heif_channel_interleaved);
        const bool ok = src && w > 0 && h > 0 && AllocateImage(out.image, uint32_t(w), uint32_t(h));
        if (ok) {
            for (int y = 0; y < h; ++y) {
                const uint8_t* s = src + size_t(y) * stride;
                uint8_t* d = out.image.Row(uint32_t(y));
                for (int x = 0; x < w; ++x, s += 4, d += 4) {
                    d[0] = s[2];
                    d[1] = s[1];
                    d[2] = s[0];
                    d[3] = info_.hasAlpha ? s[3] : 255;
                }
            }
        }
        heif_image_release(img);
        if (!ok) error = L"内存不足";
        return ok;
    }

private:
    heif_context* ctx_ = nullptr;
    heif_image_handle* handle_ = nullptr;
};

}  // namespace

std::unique_ptr<ImageDecoder> NewHeifDecoder() {
    return std::make_unique<HeifDecoder>();
}

}  // namespace picv
