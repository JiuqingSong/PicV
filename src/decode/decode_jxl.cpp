#include <jxl/decode.h>
#include <jxl/encode.h>  // JxlColorEncodingSetToSRGB
#include <jxl/resizable_parallel_runner.h>

#include "decoders.h"
#include "pixel_ops.h"

namespace picv {
namespace {

bool IsSrgb(const JxlColorEncoding& e) {
    return e.color_space == JXL_COLOR_SPACE_RGB && e.white_point == JXL_WHITE_POINT_D65 &&
           e.primaries == JXL_PRIMARIES_SRGB && e.transfer_function == JXL_TRANSFER_FUNCTION_SRGB;
}

class JxlImageDecoder : public ImageDecoder {
protected:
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

        const JxlPixelFormat format = {4, JXL_TYPE_UINT8, JXL_NATIVE_ENDIAN, 0};
        bool done = false;
        while (ok && !done) {
            switch (JxlDecoderProcessInput(dec)) {
                case JXL_DEC_COLOR_ENCODING: {
                    // XYB 编码的图可由 libjxl 直接输出 sRGB；否则取原始 ICC 交给 lcms
                    JxlColorEncoding srgb;
                    JxlColorEncodingSetToSRGB(&srgb, JXL_FALSE);
                    JxlDecoderSetPreferredColorProfile(dec, &srgb);
                    JxlColorEncoding enc;
                    const bool encoded = JxlDecoderGetColorAsEncodedProfile(
                                             dec, JXL_COLOR_PROFILE_TARGET_DATA, &enc) == JXL_DEC_SUCCESS;
                    size_t n = 0;
                    if (!(encoded && IsSrgb(enc)) &&
                        JxlDecoderGetICCProfileSize(dec, JXL_COLOR_PROFILE_TARGET_DATA, &n) == JXL_DEC_SUCCESS &&
                        n) {
                        out.icc.resize(n);
                        if (JxlDecoderGetColorAsICCProfile(dec, JXL_COLOR_PROFILE_TARGET_DATA, out.icc.data(),
                                                           n) != JXL_DEC_SUCCESS) {
                            out.icc.clear();
                        }
                    }
                    break;
                }
                case JXL_DEC_NEED_IMAGE_OUT_BUFFER: {
                    size_t size = 0;
                    ok = JxlDecoderImageOutBufferSize(dec, &format, &size) == JXL_DEC_SUCCESS &&
                         AllocateImage(out.image, basic_.xsize, basic_.ysize) &&
                         size == size_t(out.image.stride) * out.image.height &&
                         JxlDecoderSetImageOutBuffer(dec, &format, out.image.pixels.get(), size) ==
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
