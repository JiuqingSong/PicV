#include <webp/decode.h>
#include <webp/demux.h>

#include <algorithm>
#include <cstring>
#include <vector>

#include "decoders.h"
#include "exif.h"
#include "pixel_ops.h"

namespace picv {
namespace {

std::vector<uint8_t> ReadIccChunk(const WebPData& data) {
    std::vector<uint8_t> icc;
    if (WebPDemuxer* demux = WebPDemux(&data)) {
        WebPChunkIterator it;
        if (WebPDemuxGetChunk(demux, "ICCP", 1, &it)) {
            icc.assign(it.chunk.bytes, it.chunk.bytes + it.chunk.size);
            WebPDemuxReleaseChunkIterator(&it);
        }
        WebPDemuxDelete(demux);
    }
    return icc;
}

class WebPAnimation : public AnimationDecoder {
public:
    WebPAnimation(std::shared_ptr<FileBytes> file, bool hasAlpha) : file_(std::move(file)), hasAlpha_(hasAlpha) {
        const WebPData data = {file_->data.get(), file_->size};
        icc_ = ReadIccChunk(data);
        WebPAnimDecoderOptions opts;
        WebPAnimDecoderOptionsInit(&opts);
        opts.color_mode = MODE_BGRA;  // 未预乘：先做颜色管理再预乘
        opts.use_threads = 1;
        dec_ = WebPAnimDecoderNew(&data, &opts);
        if (dec_) WebPAnimDecoderGetInfo(dec_, &info_);
    }
    ~WebPAnimation() override {
        if (dec_) WebPAnimDecoderDelete(dec_);
    }

    bool NextFrame(Image& out, uint32_t& delayMs, std::wstring& error) override {
        if (dec_ && !WebPAnimDecoderHasMoreFrames(dec_)) {
            WebPAnimDecoderReset(dec_);
            lastTimestamp_ = 0;
        }
        uint8_t* buf = nullptr;
        int timestamp = 0;  // 本帧结束的时刻（毫秒）
        if (!dec_ || !WebPAnimDecoderGetNext(dec_, &buf, &timestamp) ||
            !EnsureImage(out, info_.canvas_width, info_.canvas_height)) {
            error = L"WebP 动画解码失败";
            return false;
        }
        std::memcpy(out.pixels.get(), buf, size_t(out.stride) * out.height);
        PrepareForDisplay(out, icc_, 0, 0, hasAlpha_);
        out.hasAlpha = hasAlpha_;
        out.orientation = 1;
        delayMs = NormalizeFrameDelay(uint32_t(std::max(0, timestamp - lastTimestamp_)));
        lastTimestamp_ = timestamp;
        return true;
    }

private:
    std::shared_ptr<FileBytes> file_;
    bool hasAlpha_;
    std::vector<uint8_t> icc_;
    WebPAnimDecoder* dec_ = nullptr;
    WebPAnimInfo info_{};
    int lastTimestamp_ = 0;
};

class WebPDecoder : public ImageDecoder {
public:
    std::unique_ptr<AnimationDecoder> OpenAnimation() override {
        return info_.animated ? std::make_unique<WebPAnimation>(file_, info_.hasAlpha) : nullptr;
    }

protected:
    std::vector<uint8_t> ExifData() override {
        std::vector<uint8_t> exif;
        const WebPData data = {file_->data.get(), file_->size};
        if (WebPDemuxer* demux = WebPDemux(&data)) {
            WebPChunkIterator it;
            if (WebPDemuxGetChunk(demux, "EXIF", 1, &it)) {
                exif = NormalizeExif(it.chunk.bytes, it.chunk.size);
                WebPDemuxReleaseChunkIterator(&it);
            }
            WebPDemuxDelete(demux);
        }
        return exif;
    }
protected:
    bool ReadHeader(std::wstring& error) override {
        WebPBitstreamFeatures f{};
        if (WebPGetFeatures(file_->data.get(), file_->size, &f) != VP8_STATUS_OK) {
            error = L"WebP 文件头无效";
            return false;
        }
        info_.hasAlpha = f.has_alpha != 0;
        info_.animated = f.has_animation != 0;
        // 动画 WebP 的画布尺寸来自 VP8X 头；WebPGetFeatures 已给出
        SetStoredSize(uint32_t(f.width), uint32_t(f.height));
        return true;
    }

    bool DecodeFrame(uint32_t, uint32_t, RawFrame& out, std::wstring& error) override {
        const WebPData data = {file_->data.get(), file_->size};
        out.icc = ReadIccChunk(data);

        if (info_.animated) {
            // 第一帧（由 libwebp 合成到画布）
            WebPAnimDecoderOptions opts;
            WebPAnimDecoderOptionsInit(&opts);
            opts.color_mode = MODE_BGRA;
            opts.use_threads = 1;
            WebPAnimDecoder* dec = WebPAnimDecoderNew(&data, &opts);
            WebPAnimInfo ai{};
            uint8_t* buf = nullptr;
            int timestamp = 0;
            bool ok = dec && WebPAnimDecoderGetInfo(dec, &ai) && WebPAnimDecoderGetNext(dec, &buf, &timestamp) &&
                      AllocateImage(out.image, ai.canvas_width, ai.canvas_height);
            if (ok) std::memcpy(out.image.pixels.get(), buf, size_t(out.image.stride) * out.image.height);
            if (dec) WebPAnimDecoderDelete(dec);
            if (!ok) error = L"WebP 解码失败";
            return ok;
        }

        WebPDecoderConfig cfg;
        WebPInitDecoderConfig(&cfg);
        if (WebPGetFeatures(file_->data.get(), file_->size, &cfg.input) != VP8_STATUS_OK ||
            !AllocateImage(out.image, uint32_t(cfg.input.width), uint32_t(cfg.input.height))) {
            error = L"内存不足";
            return false;
        }
        cfg.options.use_threads = 1;
        cfg.output.colorspace = MODE_BGRA;
        cfg.output.is_external_memory = 1;
        cfg.output.u.RGBA.rgba = out.image.pixels.get();
        cfg.output.u.RGBA.stride = int(out.image.stride);
        cfg.output.u.RGBA.size = size_t(out.image.stride) * out.image.height;
        if (WebPDecode(file_->data.get(), file_->size, &cfg) != VP8_STATUS_OK) {
            error = L"WebP 解码失败";
            return false;
        }
        return true;
    }
};

}  // namespace

std::unique_ptr<ImageDecoder> NewWebPDecoder() {
    return std::make_unique<WebPDecoder>();
}

}  // namespace picv
