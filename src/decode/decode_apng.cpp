// APNG 动画：用 libpng（带 APNG 补丁）逐帧读取，按 fcTL 的混合/处置方式合成到画布。
// 静态 PNG 和 APNG 的第一帧由更快的 libspng 解码（decode_png.cpp）。
#include <png.h>

#include <csetjmp>
#include <cstring>
#include <vector>

#include "decoders.h"
#include "pixel_ops.h"

// C4611：setjmp 与 C++ 析构的交互。下面调用 setjmp 的函数在其后只操作成员变量和平凡类型的局部变量。
#pragma warning(disable : 4611)

namespace picv {
namespace {

struct PngReader {
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t pos = 0;
};

void ReadFromMemory(png_structp png, png_bytep out, size_t n) {
    auto* r = static_cast<PngReader*>(png_get_io_ptr(png));
    if (n > r->size - r->pos) png_error(png, "unexpected end of file");
    std::memcpy(out, r->data + r->pos, n);
    r->pos += n;
}

void IgnoreWarning(png_structp, png_const_charp) {}

// 注意：libpng 出错时用 longjmp 跳回 setjmp 处，所以 setjmp 之后的代码只使用成员变量，
// 不在栈上创建需要析构的 C++ 对象。
class ApngAnimation : public AnimationDecoder {
public:
    explicit ApngAnimation(std::shared_ptr<FileBytes> file) : file_(std::move(file)) {}
    ~ApngAnimation() override { Close(); }

    bool NextFrame(Image& out, uint32_t& delayMs, std::wstring& error) override {
        for (int guard = 0; guard < 2048; ++guard) {  // 跳过隐藏的默认图像，或到末尾后重新开始
            if (!png_ && !Open()) {
                Close();
                break;
            }
            if (frameIndex_ >= frameCount_) {
                Close();
                continue;
            }
            if (!ReadFrame()) break;
            if (frameIndex_ <= hiddenFrames_) continue;  // 默认图像不属于动画
            Composite();
            if (!EnsureImage(out, width_, height_)) break;
            std::memcpy(out.pixels.get(), canvas_.pixels.get(), size_t(canvas_.stride) * canvas_.height);
            out.hasAlpha = true;
            out.orientation = 1;
            delayMs = NormalizeFrameDelay(fc_.delayDen ? uint32_t(uint64_t(fc_.delayNum) * 1000 / fc_.delayDen)
                                                       : uint32_t(fc_.delayNum) * 10);
            Dispose();
            return true;
        }
        Close();
        error = L"APNG 解码失败";
        return false;
    }

private:
    struct FrameControl {
        png_uint_32 w = 0, h = 0, x = 0, y = 0;
        png_uint_16 delayNum = 0, delayDen = 0;
        png_byte dispose = PNG_DISPOSE_OP_NONE, blend = PNG_BLEND_OP_SOURCE;
    };

    bool Open() {
        reader_ = {file_->data.get(), file_->size, 0};
        png_ = png_create_read_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, IgnoreWarning);
        if (!png_) return false;
        info_ = png_create_info_struct(png_);
        if (!info_) return false;
        if (setjmp(png_jmpbuf(png_))) return false;
        png_set_read_fn(png_, &reader_, ReadFromMemory);
        png_read_info(png_, info_);
        // 统一输出 8 位 BGRA
        png_set_expand(png_);
        png_set_strip_16(png_);
        png_set_gray_to_rgb(png_);
        png_set_add_alpha(png_, 0xFF, PNG_FILLER_AFTER);
        png_set_bgr(png_);
        png_set_interlace_handling(png_);
        png_read_update_info(png_, info_);

        width_ = png_get_image_width(png_, info_);
        height_ = png_get_image_height(png_, info_);
        png_uint_32 frames = 0, plays = 0;
        png_get_acTL(png_, info_, &frames, &plays);
        hiddenFrames_ = png_get_first_frame_is_hidden(png_, info_) ? 1u : 0u;
        frameCount_ = frames + hiddenFrames_;  // acTL 的帧数不含隐藏的默认图像
        png_charp name = nullptr;
        int compression = 0;
        png_bytep profile = nullptr;
        png_uint_32 profileLen = 0;
        icc_.clear();
        if (png_get_iCCP(png_, info_, &name, &compression, &profile, &profileLen) && profile) {
            icc_.assign(profile, profile + profileLen);
        }
        if (!EnsureImage(canvas_, width_, height_)) return false;
        std::memset(canvas_.pixels.get(), 0, size_t(canvas_.stride) * canvas_.height);
        frameIndex_ = 0;
        displayed_ = 0;
        return frameCount_ > 0;
    }

    void Close() {
        if (png_) png_destroy_read_struct(&png_, info_ ? &info_ : nullptr, nullptr);
        png_ = nullptr;
        info_ = nullptr;
    }

    bool ReadFrame() {
        if (setjmp(png_jmpbuf(png_))) return false;
        png_read_frame_head(png_, info_);
        fc_ = FrameControl{};
        fc_.w = width_;
        fc_.h = height_;
        if (png_get_valid(png_, info_, PNG_INFO_fcTL)) {
            png_get_next_frame_fcTL(png_, info_, &fc_.w, &fc_.h, &fc_.x, &fc_.y, &fc_.delayNum, &fc_.delayDen,
                                    &fc_.dispose, &fc_.blend);
        }
        if (fc_.w == 0 || fc_.h == 0 || fc_.x + fc_.w > width_ || fc_.y + fc_.h > height_) return false;
        if (!EnsureImage(frame_, fc_.w, fc_.h)) return false;
        rows_.resize(fc_.h);
        for (png_uint_32 y = 0; y < fc_.h; ++y) rows_[y] = frame_.Row(y);
        png_read_image(png_, rows_.data());
        ++frameIndex_;
        return true;
    }

    void Composite() {
        PrepareForDisplay(frame_, icc_, 0, 0, true);  // 颜色管理并预乘
        if (displayed_++ == 0) {
            fc_.blend = PNG_BLEND_OP_SOURCE;  // 第一帧直接覆盖
            if (fc_.dispose == PNG_DISPOSE_OP_PREVIOUS) fc_.dispose = PNG_DISPOSE_OP_BACKGROUND;
        }
        if (fc_.dispose == PNG_DISPOSE_OP_PREVIOUS) {
            backup_.assign(canvas_.pixels.get(), canvas_.pixels.get() + size_t(canvas_.stride) * canvas_.height);
        }
        for (png_uint_32 y = 0; y < fc_.h; ++y) {
            const uint8_t* s = frame_.Row(y);
            uint8_t* d = canvas_.Row(fc_.y + y) + size_t(fc_.x) * 4;
            if (fc_.blend == PNG_BLEND_OP_SOURCE) {
                std::memcpy(d, s, size_t(fc_.w) * 4);
                continue;
            }
            for (png_uint_32 x = 0; x < fc_.w; ++x, s += 4, d += 4) {  // 预乘空间中的 OVER
                const uint32_t inv = 255 - s[3];
                for (int c = 0; c < 4; ++c) d[c] = uint8_t(s[c] + (d[c] * inv + 127) / 255);
            }
        }
    }

    void Dispose() {
        if (fc_.dispose == PNG_DISPOSE_OP_BACKGROUND) {
            for (png_uint_32 y = 0; y < fc_.h; ++y) {
                std::memset(canvas_.Row(fc_.y + y) + size_t(fc_.x) * 4, 0, size_t(fc_.w) * 4);
            }
        } else if (fc_.dispose == PNG_DISPOSE_OP_PREVIOUS && !backup_.empty()) {
            std::memcpy(canvas_.pixels.get(), backup_.data(), backup_.size());
        }
    }

    std::shared_ptr<FileBytes> file_;
    PngReader reader_;
    png_structp png_ = nullptr;
    png_infop info_ = nullptr;
    png_uint_32 width_ = 0, height_ = 0;
    png_uint_32 frameCount_ = 0, hiddenFrames_ = 0, frameIndex_ = 0, displayed_ = 0;
    std::vector<uint8_t> icc_;
    FrameControl fc_;
    Image frame_;
    Image canvas_;
    std::vector<uint8_t> backup_;
    std::vector<png_bytep> rows_;
};

}  // namespace

std::unique_ptr<AnimationDecoder> NewApngAnimation(std::shared_ptr<FileBytes> file) {
    return std::make_unique<ApngAnimation>(std::move(file));
}

}  // namespace picv
