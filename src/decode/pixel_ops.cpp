#include "pixel_ops.h"

#include <algorithm>
#include <cmath>
#include <new>
#include <thread>
#include <vector>

#define STB_IMAGE_RESIZE_IMPLEMENTATION
#define STB_IMAGE_RESIZE_STATIC
#include <stb_image_resize2.h>

namespace picv {

bool AllocateImage(Image& image, uint32_t w, uint32_t h) {
    const uint64_t stride = uint64_t(w) * 4;
    const uint64_t size = stride * h;
    if (w == 0 || h == 0 || size > (uint64_t(1) << 32)) return false;
    image.pixels.reset(new (std::nothrow) uint8_t[size_t(size)]);
    if (!image.pixels) return false;
    image.width = w;
    image.height = h;
    image.stride = uint32_t(stride);
    return true;
}

void SwapRedBlue(Image& image) {
    for (uint32_t y = 0; y < image.height; ++y) {
        uint8_t* p = image.Row(y);
        for (uint32_t x = 0; x < image.width; ++x, p += 4) std::swap(p[0], p[2]);
    }
}

void Premultiply(Image& image) {
    for (uint32_t y = 0; y < image.height; ++y) {
        uint8_t* p = image.Row(y);
        for (uint32_t x = 0; x < image.width; ++x, p += 4) {
            const uint32_t a = p[3];
            if (a == 255) continue;
            p[0] = uint8_t((p[0] * a + 127) / 255);
            p[1] = uint8_t((p[1] * a + 127) / 255);
            p[2] = uint8_t((p[2] * a + 127) / 255);
        }
    }
}

void Unpremultiply(Image& image) {
    for (uint32_t y = 0; y < image.height; ++y) {
        uint8_t* p = image.Row(y);
        for (uint32_t x = 0; x < image.width; ++x, p += 4) {
            const uint32_t a = p[3];
            if (a == 255) continue;
            if (a == 0) {
                p[0] = p[1] = p[2] = 0;
                continue;
            }
            p[0] = uint8_t(std::min(255u, (p[0] * 255 + a / 2) / a));
            p[1] = uint8_t(std::min(255u, (p[1] * 255 + a / 2) / a));
            p[2] = uint8_t(std::min(255u, (p[2] * 255 + a / 2) / a));
        }
    }
}

bool ResizeImage(const Image& src, uint32_t w, uint32_t h, Image& dst, bool fast) {
    Image out;
    if (!AllocateImage(out, w, h)) return false;
    STBIR_RESIZE r;
    stbir_resize_init(&r, src.pixels.get(), int(src.width), int(src.height), int(src.stride),
                      out.pixels.get(), int(w), int(h), int(out.stride), STBIR_BGRA_PM,
                      STBIR_TYPE_UINT8);
    stbir_set_edgemodes(&r, STBIR_EDGE_CLAMP, STBIR_EDGE_CLAMP);
    const stbir_filter filter = fast ? STBIR_FILTER_BOX : STBIR_FILTER_DEFAULT;
    stbir_set_filters(&r, filter, filter);
    // 大图分给多个线程（按输出行切分）
    const uint64_t work = uint64_t(src.width) * src.height + uint64_t(w) * h;
    const int wanted = work < 2'000'000 ? 1 : int(std::clamp(std::thread::hardware_concurrency() / 2, 1u, 8u));
    const int splits = stbir_build_samplers_with_splits(&r, wanted);
    if (splits <= 0) return false;
    bool ok = true;
    if (splits == 1) {
        ok = stbir_resize_extended_split(&r, 0, 1) != 0;
    } else {
        std::vector<std::thread> threads;
        std::vector<char> results(size_t(splits), 1);
        for (int i = 0; i < splits; ++i) {
            threads.emplace_back([&, i] { results[size_t(i)] = char(stbir_resize_extended_split(&r, i, 1) != 0); });
        }
        for (auto& t : threads) t.join();
        for (char c : results) ok = ok && c;
    }
    stbir_free_samplers(&r);
    if (!ok) return false;
    out.hasAlpha = src.hasAlpha;
    out.orientation = src.orientation;
    dst = std::move(out);
    return true;
}

bool OrientImage(const Image& src, Image& dst) {
    const uint32_t w = src.width, h = src.height;
    const uint32_t ow = src.DisplayWidth(), oh = src.DisplayHeight();
    Image out;
    if (!AllocateImage(out, ow, oh)) return false;
    // 对每个源像素 (u, v) 计算目标位置 (x, y)，与渲染器中的变换一致
    for (uint32_t v = 0; v < h; ++v) {
        const uint32_t* row = reinterpret_cast<const uint32_t*>(src.Row(v));
        for (uint32_t u = 0; u < w; ++u) {
            uint32_t x, y;
            switch (src.orientation) {
                case 2: x = w - 1 - u; y = v; break;
                case 3: x = w - 1 - u; y = h - 1 - v; break;
                case 4: x = u; y = h - 1 - v; break;
                case 5: x = v; y = u; break;
                case 6: x = h - 1 - v; y = u; break;
                case 7: x = h - 1 - v; y = w - 1 - u; break;
                case 8: x = v; y = w - 1 - u; break;
                default: x = u; y = v; break;
            }
            reinterpret_cast<uint32_t*>(out.Row(y))[x] = row[u];
        }
    }
    out.hasAlpha = src.hasAlpha;
    out.orientation = 1;
    dst = std::move(out);
    return true;
}

void FitInBox(uint32_t w, uint32_t h, uint32_t boxW, uint32_t boxH, uint32_t& outW,
              uint32_t& outH) {
    double s = 1.0;
    if (boxW) s = std::min(s, double(boxW) / w);
    if (boxH) s = std::min(s, double(boxH) / h);
    outW = std::max(1u, uint32_t(std::lround(w * s)));
    outH = std::max(1u, uint32_t(std::lround(h * s)));
}

}  // namespace picv
