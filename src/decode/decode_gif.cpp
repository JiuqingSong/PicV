#include <gif_lib.h>

#include <algorithm>
#include <cstring>
#include <vector>

#include "decoders.h"
#include "pixel_ops.h"

namespace picv {
namespace {

// 不解码，只扫描块结构，数出帧数（最多数到 limit）
int CountGifFrames(const uint8_t* d, size_t n, int limit) {
    if (n < 13) return 0;
    size_t pos = 13;
    if (d[10] & 0x80) pos += size_t(3) << ((d[10] & 7) + 1);  // 全局颜色表
    auto skipSubBlocks = [&] {
        while (pos < n) {
            const uint8_t len = d[pos++];
            if (len == 0) return true;
            pos += len;
        }
        return false;
    };
    int frames = 0;
    while (pos < n && frames < limit) {
        const uint8_t block = d[pos++];
        if (block == 0x21) {  // 扩展
            ++pos;
            if (!skipSubBlocks()) break;
        } else if (block == 0x2C) {  // 图像
            if (pos + 9 > n) break;
            const uint8_t flags = d[pos + 8];
            pos += 9;
            if (flags & 0x80) pos += size_t(3) << ((flags & 7) + 1);
            ++pos;  // LZW 最小码长
            if (!skipSubBlocks()) break;
            ++frames;
        } else {
            break;  // 0x3B 结束，或数据损坏
        }
    }
    return frames;
}

struct MemoryReader {
    const uint8_t* data;
    size_t size;
    size_t pos;
};

int ReadFromMemory(GifFileType* gif, GifByteType* buf, int len) {
    auto* r = static_cast<MemoryReader*>(gif->UserData);
    const size_t n = std::min<size_t>(size_t(len), r->size - r->pos);
    std::memcpy(buf, r->data + r->pos, n);
    r->pos += n;
    return int(n);
}

}  // namespace

// GIF 帧合成器：逐帧解码并按处置方式合成到画布上（M2b 的动画播放也用它）。
class GifCompositor {
public:
    ~GifCompositor() { Close(); }

    bool Open(const uint8_t* data, size_t size) {
        Close();
        reader_ = {data, size, 0};
        int err = 0;
        gif_ = DGifOpen(&reader_, ReadFromMemory, &err);
        if (!gif_ || gif_->SWidth <= 0 || gif_->SHeight <= 0) return false;
        if (!AllocateImage(canvas_, uint32_t(gif_->SWidth), uint32_t(gif_->SHeight))) return false;
        std::memset(canvas_.pixels.get(), 0, size_t(canvas_.stride) * canvas_.height);
        pendingDisposal_ = DISPOSAL_UNSPECIFIED;
        return true;
    }

    uint32_t Width() const { return canvas_.width; }
    uint32_t Height() const { return canvas_.height; }

    // 解码下一帧并合成；返回 false 表示已到末尾或出错。canvas 为合成结果（预乘 BGRA）。
    bool Next(const Image*& canvas, uint32_t& delayMs) {
        ApplyPendingDisposal();
        GraphicsControlBlock gcb{DISPOSAL_UNSPECIFIED, false, 0, NO_TRANSPARENT_COLOR};
        for (;;) {
            GifRecordType type;
            if (DGifGetRecordType(gif_, &type) == GIF_ERROR) return false;
            if (type == TERMINATE_RECORD_TYPE) return false;
            if (type == EXTENSION_RECORD_TYPE) {
                int code = 0;
                GifByteType* ext = nullptr;
                if (DGifGetExtension(gif_, &code, &ext) == GIF_ERROR) return false;
                if (code == GRAPHICS_EXT_FUNC_CODE && ext && ext[0] >= 4) {
                    DGifExtensionToGCB(ext[0], ext + 1, &gcb);
                }
                while (ext) {
                    if (DGifGetExtensionNext(gif_, &ext) == GIF_ERROR) return false;
                }
                continue;
            }
            if (type != IMAGE_DESC_RECORD_TYPE) continue;
            if (DGifGetImageDesc(gif_) == GIF_ERROR) return false;
            if (!DrawFrame(gcb)) return false;
            canvas = &canvas_;
            delayMs = NormalizeFrameDelay(uint32_t(std::max(gcb.DelayTime, 0)) * 10);
            return true;
        }
    }

private:
    void Close() {
        if (gif_) {
            int err;
            DGifCloseFile(gif_, &err);
            gif_ = nullptr;
        }
    }

    bool DrawFrame(const GraphicsControlBlock& gcb) {
        const GifImageDesc& desc = gif_->Image;
        const ColorMapObject* map = desc.ColorMap ? desc.ColorMap : gif_->SColorMap;
        const int w = desc.Width, h = desc.Height;
        if (w <= 0 || h <= 0) return true;
        std::vector<GifPixelType> pixels(size_t(w) * h);
        if (desc.Interlace) {
            static const int offsets[] = {0, 4, 2, 1}, steps[] = {8, 8, 4, 2};
            for (int pass = 0; pass < 4; ++pass) {
                for (int y = offsets[pass]; y < h; y += steps[pass]) {
                    if (DGifGetLine(gif_, &pixels[size_t(y) * w], w) == GIF_ERROR) return false;
                }
            }
        } else {
            for (int y = 0; y < h; ++y) {
                if (DGifGetLine(gif_, &pixels[size_t(y) * w], w) == GIF_ERROR) return false;
            }
        }

        frameRect_ = {desc.Left, desc.Top, w, h};
        pendingDisposal_ = gcb.DisposalMode;
        if (pendingDisposal_ == DISPOSE_PREVIOUS) {
            backup_.assign(canvas_.pixels.get(), canvas_.pixels.get() + size_t(canvas_.stride) * canvas_.height);
        }
        if (!map) return true;
        for (int y = 0; y < h; ++y) {
            const int cy = desc.Top + y;
            if (cy < 0 || cy >= int(canvas_.height)) continue;
            uint8_t* dst = canvas_.Row(uint32_t(cy));
            for (int x = 0; x < w; ++x) {
                const int cx = desc.Left + x;
                if (cx < 0 || cx >= int(canvas_.width)) continue;
                const GifPixelType idx = pixels[size_t(y) * w + x];
                if (idx == gcb.TransparentColor || idx >= map->ColorCount) continue;
                const GifColorType& c = map->Colors[idx];
                uint8_t* p = dst + size_t(cx) * 4;
                p[0] = c.Blue;
                p[1] = c.Green;
                p[2] = c.Red;
                p[3] = 255;
            }
        }
        return true;
    }

    void ApplyPendingDisposal() {
        if (pendingDisposal_ == DISPOSE_BACKGROUND) {
            for (int y = 0; y < frameRect_.h; ++y) {
                const int cy = frameRect_.y + y;
                if (cy < 0 || cy >= int(canvas_.height)) continue;
                const int x0 = std::max(0, frameRect_.x);
                const int x1 = std::min(int(canvas_.width), frameRect_.x + frameRect_.w);
                if (x1 > x0) std::memset(canvas_.Row(uint32_t(cy)) + size_t(x0) * 4, 0, size_t(x1 - x0) * 4);
            }
        } else if (pendingDisposal_ == DISPOSE_PREVIOUS && !backup_.empty()) {
            std::memcpy(canvas_.pixels.get(), backup_.data(), backup_.size());
        }
        pendingDisposal_ = DISPOSAL_UNSPECIFIED;
    }

    struct Rect {
        int x, y, w, h;
    };
    MemoryReader reader_{};
    GifFileType* gif_ = nullptr;
    Image canvas_;
    std::vector<uint8_t> backup_;
    Rect frameRect_{};
    int pendingDisposal_ = DISPOSAL_UNSPECIFIED;
};

namespace {

class GifAnimation : public AnimationDecoder {
public:
    explicit GifAnimation(std::shared_ptr<FileBytes> file) : file_(std::move(file)) {}

    bool NextFrame(Image& out, uint32_t& delayMs, std::wstring& error) override {
        const Image* canvas = nullptr;
        for (int attempt = 0; attempt < 2 && !canvas; ++attempt) {
            if (!open_ && !(open_ = gif_.Open(file_->data.get(), file_->size))) break;
            if (!gif_.Next(canvas, delayMs)) open_ = false;  // 到末尾：下一轮从头开始
        }
        if (!canvas || !EnsureImage(out, canvas->width, canvas->height)) {
            error = L"GIF 解码失败";
            return false;
        }
        std::memcpy(out.pixels.get(), canvas->pixels.get(), size_t(canvas->stride) * canvas->height);
        out.hasAlpha = true;
        out.orientation = 1;
        return true;
    }

private:
    std::shared_ptr<FileBytes> file_;
    GifCompositor gif_;
    bool open_ = false;
};

class GifDecoder : public ImageDecoder {
public:
    std::unique_ptr<AnimationDecoder> OpenAnimation() override {
        return info_.animated ? std::make_unique<GifAnimation>(file_) : nullptr;
    }

protected:
    bool ReadHeader(std::wstring& error) override {
        const uint8_t* d = file_->data.get();
        if (file_->size < 13) {
            error = L"GIF 文件头无效";
            return false;
        }
        SetStoredSize(uint32_t(d[6] | (d[7] << 8)), uint32_t(d[8] | (d[9] << 8)));
        info_.hasAlpha = true;  // GIF 是否透明要解码后才知道；不透明时多画一块被盖住的棋盘格而已
        info_.animated = CountGifFrames(d, file_->size, 2) > 1;
        return true;
    }

    bool DecodeFrame(uint32_t, uint32_t, RawFrame& out, std::wstring& error) override {
        GifCompositor gif;
        const Image* canvas = nullptr;
        uint32_t delay = 0;
        if (!gif.Open(file_->data.get(), file_->size) || !gif.Next(canvas, delay)) {
            error = L"GIF 解码失败";
            return false;
        }
        if (!AllocateImage(out.image, canvas->width, canvas->height)) {
            error = L"内存不足";
            return false;
        }
        std::memcpy(out.image.pixels.get(), canvas->pixels.get(), size_t(canvas->stride) * canvas->height);
        out.premultiplied = true;  // GIF 像素要么不透明要么全透明，预乘与否结果相同
        return true;
    }
};

}  // namespace

std::unique_ptr<ImageDecoder> NewGifDecoder() {
    return std::make_unique<GifDecoder>();
}

}  // namespace picv
