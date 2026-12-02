#include <jxl/decode.h>
#include <jxl/encode.h>  // JxlColorEncodingSetToSRGB
#include <jxl/resizable_parallel_runner.h>

#include <algorithm>
#include <cstring>
#include <vector>

#include "decoders.h"
#include "pixel_ops.h"

namespace picv {
namespace {

bool IsSrgb(const JxlColorEncoding& e) {
    return e.color_space == JXL_COLOR_SPACE_RGB && e.white_point == JXL_WHITE_POINT_D65 &&
           e.primaries == JXL_PRIMARIES_SRGB && e.transfer_function == JXL_TRANSFER_FUNCTION_SRGB;
}

// 在 JXL_DEC_COLOR_ENCODING 事件时调用：XYB 编码的图请 libjxl 直接输出 sRGB，否则取出 ICC
void HandleColorEncoding(JxlDecoder* dec, std::vector<uint8_t>& icc) {
    JxlColorEncoding srgb;
    JxlColorEncodingSetToSRGB(&srgb, JXL_FALSE);
    JxlDecoderSetPreferredColorProfile(dec, &srgb);
    JxlColorEncoding enc;
    const bool encoded =
        JxlDecoderGetColorAsEncodedProfile(dec, JXL_COLOR_PROFILE_TARGET_DATA, &enc) == JXL_DEC_SUCCESS;
    size_t n = 0;
    icc.clear();
    if (!(encoded && IsSrgb(enc)) &&
        JxlDecoderGetICCProfileSize(dec, JXL_COLOR_PROFILE_TARGET_DATA, &n) == JXL_DEC_SUCCESS && n) {
        icc.resize(n);
        if (JxlDecoderGetColorAsICCProfile(dec, JXL_COLOR_PROFILE_TARGET_DATA, icc.data(), n) != JXL_DEC_SUCCESS) {
            icc.clear();
        }
    }
}

constexpr JxlPixelFormat kRgba8 = {4, JXL_TYPE_UINT8, JXL_NATIVE_ENDIAN, 0};

class JxlAnimation : public AnimationDecoder {
public:
    JxlAnimation(std::shared_ptr<FileBytes> file, const JxlBasicInfo& basic) : file_(std::move(file)), basic_(basic) {
        runner_ = JxlResizableParallelRunnerCreate(nullptr);
        if (runner_) {
            JxlResizableParallelRunnerSetThreads(
                runner_, JxlResizableParallelRunnerSuggestThreads(basic_.xsize, basic_.ysize));
        }
    }
    ~JxlAnimation() override {
        if (dec_) JxlDecoderDestroy(dec_);
        if (runner_) JxlResizableParallelRunnerDestroy(runner_);
    }

    bool NextFrame(Image& out, uint32_t& delayMs, std::wstring& error) override {
        uint64_t ticks = 0;
        for (int restarts = 0; restarts < 2;) {
            if (!dec_ && !Restart()) break;
            switch (JxlDecoderProcessInput(dec_)) {
                case JXL_DEC_COLOR_ENCODING:
                    HandleColorEncoding(dec_, icc_);
                    break;
                case JXL_DEC_FRAME: {
                    JxlFrameHeader fh;
                    if (JxlDecoderGetFrameHeader(dec_, &fh) == JXL_DEC_SUCCESS) ticks = fh.duration;
                    break;
                }
                case JXL_DEC_NEED_IMAGE_OUT_BUFFER: {
                    size_t size = 0;
                    if (JxlDecoderImageOutBufferSize(dec_, &kRgba8, &size) != JXL_DEC_SUCCESS ||
                        !EnsureImage(out, basic_.xsize, basic_.ysize) ||
                        size != size_t(out.stride) * out.height ||
                        JxlDecoderSetImageOutBuffer(dec_, &kRgba8, out.pixels.get(), size) != JXL_DEC_SUCCESS) {
                        error = L"JPEG XL 动画解码失败";
                        return false;
                    }
                    break;
                }
                case JXL_DEC_FULL_IMAGE: {
                    SwapRedBlue(out);
                    PrepareForDisplay(out, icc_, 0, 0, basic_.alpha_bits > 0);
                    out.hasAlpha = basic_.alpha_bits > 0;
                    out.orientation = uint8_t(basic_.orientation);
                    const auto& a = basic_.animation;
                    const uint64_t ms = a.tps_numerator ? ticks * 1000 * a.tps_denominator / a.tps_numerator : 100;
                    delayMs = NormalizeFrameDelay(uint32_t(std::min<uint64_t>(ms, 60000)));
                    return true;
                }
                case JXL_DEC_SUCCESS:  // 播完一轮，从头开始
                    JxlDecoderDestroy(dec_);
                    dec_ = nullptr;
                    ++restarts;
                    break;
                default:
                    restarts = 2;
                    break;
            }
        }
        error = L"JPEG XL 动画解码失败";
        return false;
    }

private:
    bool Restart() {
        dec_ = JxlDecoderCreate(nullptr);
        if (!dec_) return false;
        if ((runner_ && JxlDecoderSetParallelRunner(dec_, JxlResizableParallelRunner, runner_) != JXL_DEC_SUCCESS) ||
            JxlDecoderSetKeepOrientation(dec_, JXL_TRUE) != JXL_DEC_SUCCESS ||
            JxlDecoderSubscribeEvents(dec_, JXL_DEC_COLOR_ENCODING | JXL_DEC_FRAME | JXL_DEC_FULL_IMAGE) !=
                JXL_DEC_SUCCESS ||
            JxlDecoderSetInput(dec_, file_->data.get(), file_->size) != JXL_DEC_SUCCESS) {
            return false;
        }
        JxlDecoderCloseInput(dec_);
        return true;
    }

    std::shared_ptr<FileBytes> file_;
    JxlBasicInfo basic_;
    JxlDecoder* dec_ = nullptr;
    void* runner_ = nullptr;
    std::vector<uint8_t> icc_;
};

class JxlImageDecoder : public ImageDecoder {
public:
    std::unique_ptr<AnimationDecoder> OpenAnimation() override {
        return info_.animated ? std::make_unique<JxlAnimation>(file_, basic_) : nullptr;
    }

protected:
    // JXL 容器格式中的 "Exif" 盒（前 4 字节为到 TIFF 头的偏移）；裸码流没有 EXIF
    std::vector<uint8_t> ExifData() override {
        const uint8_t* d = file_->data.get();
        const size_t n = file_->size;
        size_t pos = 0;
        while (pos + 8 <= n) {
            uint64_t size = (uint64_t(d[pos]) << 24) | (d[pos + 1] << 16) | (d[pos + 2] << 8) | d[pos + 3];
            size_t header = 8;
            if (size == 1 && pos + 16 <= n) {  // 64 位长度
                size = 0;
                for (int i = 0; i < 8; ++i) size = (size << 8) | d[pos + 8 + i];
                header = 16;
            } else if (size == 0) {  // 到文件末尾
                size = n - pos;
            }
            if (size < header || size > n - pos) break;
            if (std::memcmp(d + pos + 4, "Exif", 4) == 0) return NormalizeExif(d + pos + header, size_t(size) - header);
            pos += size_t(size);
        }
        return {};
    }

    bool ReadHeader(std::wstring& error) override {
        JxlDecoder* dec = JxlDecoderCreate(nullptr);
        bool ok = dec && JxlDecoderSubscribeEvents(dec, JXL_DEC_BASIC_INFO) == JXL_DEC_SUCCESS &&
                  JxlDecoderSetInput(dec, file_->data.get(), file_->size) == JXL_DEC_SUCCESS;
        if (ok) {
            JxlDecoderCloseInput(dec);
            ok = JxlDecoderProcessInput(dec) == JXL_DEC_BASIC_INFO &&
                 JxlDecoderGetBasicInfo(dec, &basic_) == JXL_DEC_SUCCESS;
        }
        if (dec) JxlDecoderDestroy(dec);
        if (!ok) {
            error = L"JPEG XL 文件头无效";
            return false;
        }
        // 保留方向（渲染时转正），JxlOrientation 的取值与 EXIF 相同
        orientation_ = uint8_t(basic_.orientation);
        info_.hasAlpha = basic_.alpha_bits > 0;
        info_.animated = basic_.have_animation != 0;
        SetStoredSize(basic_.xsize, basic_.ysize);
        return true;
    }

    bool DecodeFrame(uint32_t, uint32_t, RawFrame& out, std::wstring& error) override {
        JxlDecoder* dec = JxlDecoderCreate(nullptr);
        void* runner = JxlResizableParallelRunnerCreate(nullptr);
        bool ok = dec && runner;
        if (ok) {
            JxlResizableParallelRunnerSetThreads(
                runner, JxlResizableParallelRunnerSuggestThreads(basic_.xsize, basic_.ysize));
            ok = JxlDecoderSetParallelRunner(dec, JxlResizableParallelRunner, runner) == JXL_DEC_SUCCESS &&
                 JxlDecoderSetKeepOrientation(dec, JXL_TRUE) == JXL_DEC_SUCCESS &&
                 JxlDecoderSubscribeEvents(dec, JXL_DEC_COLOR_ENCODING | JXL_DEC_FULL_IMAGE) == JXL_DEC_SUCCESS &&
                 JxlDecoderSetInput(dec, file_->data.get(), file_->size) == JXL_DEC_SUCCESS;
        }
        if (ok) JxlDecoderCloseInput(dec);

        bool done = false;
        while (ok && !done) {
            switch (JxlDecoderProcessInput(dec)) {
                case JXL_DEC_COLOR_ENCODING:
                    HandleColorEncoding(dec, out.icc);
                    break;
                case JXL_DEC_NEED_IMAGE_OUT_BUFFER: {
                    size_t size = 0;
                    ok = JxlDecoderImageOutBufferSize(dec, &kRgba8, &size) == JXL_DEC_SUCCESS &&
                         AllocateImage(out.image, basic_.xsize, basic_.ysize) &&
                         size == size_t(out.image.stride) * out.image.height &&
                         JxlDecoderSetImageOutBuffer(dec, &kRgba8, out.image.pixels.get(), size) ==
                             JXL_DEC_SUCCESS;
                    break;
                }
                case JXL_DEC_FULL_IMAGE:  // 第一帧完成
                case JXL_DEC_SUCCESS:
                    done = true;
                    break;
                default:
                    ok = false;
                    break;
            }
        }
        if (dec) JxlDecoderDestroy(dec);
        if (runner) JxlResizableParallelRunnerDestroy(runner);
        if (!ok || !out.image) {
            error = L"JPEG XL 解码失败";
            return false;
        }
        SwapRedBlue(out.image);
        return true;
    }

private:
    JxlBasicInfo basic_{};
};

}  // namespace

std::unique_ptr<ImageDecoder> NewJxlDecoder() {
    return std::make_unique<JxlImageDecoder>();
}

}  // namespace picv
