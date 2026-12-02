#include "color.h"

#include <lcms2.h>

#include <algorithm>
#include <cstring>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#include "pixel_ops.h"

namespace picv {
namespace {

std::mutex g_mutex;
// 键 → 变换；值为 nullptr 表示"无需转换"。变换用 cmsFLAGS_NOCACHE 创建，可多线程同时使用。
std::unordered_map<uint64_t, cmsHTRANSFORM> g_transforms;

uint64_t Fnv1a(const uint8_t* data, size_t size, uint64_t seed = 1469598103934665603ull) {
    uint64_t h = seed;
    for (size_t i = 0; i < size; ++i) h = (h ^ data[i]) * 1099511628211ull;
    return h;
}

cmsHPROFILE Srgb() {
    static cmsHPROFILE srgb = cmsCreate_sRGBProfile();
    return srgb;
}

bool IsSrgbProfile(cmsHPROFILE profile) {
    char desc[256] = {};
    cmsGetProfileInfoASCII(profile, cmsInfoDescription, "en", "US", desc, sizeof(desc));
    return std::strstr(desc, "sRGB") != nullptr;
}

// 对每一行执行变换；大图分给多个线程
void RunTransform(cmsHTRANSFORM t, const uint8_t* src, size_t srcStride, Image& dst) {
    auto rows = [&](uint32_t y0, uint32_t y1) {
        for (uint32_t y = y0; y < y1; ++y) {
            cmsDoTransform(t, src + size_t(y) * srcStride, dst.Row(y), dst.width);
        }
    };
    const uint64_t pixels = uint64_t(dst.width) * dst.height;
    const unsigned n = pixels < 2'000'000 ? 1 : std::clamp(std::thread::hardware_concurrency() / 2, 1u, 8u);
    if (n == 1) {
        rows(0, dst.height);
        return;
    }
    std::vector<std::thread> threads;
    const uint32_t chunk = (dst.height + n - 1) / n;
    for (unsigned i = 0; i < n; ++i) {
        const uint32_t y0 = i * chunk, y1 = std::min(dst.height, y0 + chunk);
        if (y0 < y1) threads.emplace_back(rows, y0, y1);
    }
    for (auto& th : threads) th.join();
}

// 已缓存则直接返回；否则用 make 创建并缓存
template <class Make>
cmsHTRANSFORM GetTransform(uint64_t key, Make make) {
    std::lock_guard lock(g_mutex);
    auto it = g_transforms.find(key);
    if (it != g_transforms.end()) return it->second;
    cmsHTRANSFORM t = make();
    if (g_transforms.size() > 32) {  // 防止无限增长：简单清空
        for (auto& [k, v] : g_transforms) {
            if (v) cmsDeleteTransform(v);
        }
        g_transforms.clear();
    }
    g_transforms.emplace(key, t);
    return t;
}

const cmsUInt32Number kTransformFlags = cmsFLAGS_NOCACHE | cmsFLAGS_COPY_ALPHA;

}  // namespace

void IccToSrgb(Image& bgra, const uint8_t* icc, size_t size) {
    if (!icc || size < 128) return;
    cmsHTRANSFORM t = GetTransform(Fnv1a(icc, size), [&]() -> cmsHTRANSFORM {
        cmsHPROFILE in = cmsOpenProfileFromMem(icc, cmsUInt32Number(size));
        if (!in) return nullptr;
        cmsHTRANSFORM result = nullptr;
        if (cmsGetColorSpace(in) == cmsSigRgbData && !IsSrgbProfile(in)) {
            result = cmsCreateTransform(in, TYPE_BGRA_8, Srgb(), TYPE_BGRA_8, INTENT_PERCEPTUAL,
                                        kTransformFlags);
        }
        cmsCloseProfile(in);
        return result;
    });
    if (t) RunTransform(t, bgra.pixels.get(), bgra.stride, bgra);
}

void CicpToSrgb(Image& bgra, uint16_t primaries, uint16_t transfer) {
    // 色域（CIE xy）
    struct Primaries {
        double rx, ry, gx, gy, bx, by, wx, wy;
    };
    Primaries p;
    switch (primaries) {
        case 9:  p = {0.708, 0.292, 0.170, 0.797, 0.131, 0.046, 0.3127, 0.3290}; break;  // BT.2020
        case 11: p = {0.680, 0.320, 0.265, 0.690, 0.150, 0.060, 0.314, 0.351}; break;    // DCI-P3
        case 12: p = {0.680, 0.320, 0.265, 0.690, 0.150, 0.060, 0.3127, 0.3290}; break;  // Display P3
        default: p = {0.640, 0.330, 0.300, 0.600, 0.150, 0.060, 0.3127, 0.3290}; break;  // BT.709 / sRGB
    }
    // 传递函数（参数化曲线，lcms 类型 4 为 sRGB 形式，类型 1 为纯幂函数）
    int curveType;
    double params[5];
    switch (transfer) {
        case 8: curveType = 1; params[0] = 1.0; break;  // 线性
        case 4: curveType = 1; params[0] = 2.2; break;
        case 5: curveType = 1; params[0] = 2.8; break;
        case 16:  // PQ
        case 18:  // HLG：HDR，暂不做色调映射
            return;
        default:  // sRGB 及 BT.709 系列：都按 sRGB 曲线处理
            curveType = 4;
            params[0] = 2.4;
            params[1] = 1.0 / 1.055;
            params[2] = 0.055 / 1.055;
            params[3] = 1.0 / 12.92;
            params[4] = 0.04045;
            break;
    }
    const bool srgbPrimaries = primaries != 9 && primaries != 11 && primaries != 12;
    if (srgbPrimaries && curveType == 4) return;  // 已是 sRGB

    const uint64_t key = (uint64_t(0xC1C9) << 32) | (uint64_t(primaries) << 16) | transfer;
    cmsHTRANSFORM t = GetTransform(key, [&]() -> cmsHTRANSFORM {
        cmsCIExyY white = {p.wx, p.wy, 1.0};
        cmsCIExyYTRIPLE prim = {{p.rx, p.ry, 1.0}, {p.gx, p.gy, 1.0}, {p.bx, p.by, 1.0}};
        cmsToneCurve* curve = cmsBuildParametricToneCurve(nullptr, curveType, params);
        cmsToneCurve* curves[3] = {curve, curve, curve};
        cmsHPROFILE in = cmsCreateRGBProfile(&white, &prim, curves);
        cmsFreeToneCurve(curve);
        if (!in) return nullptr;
        cmsHTRANSFORM result = cmsCreateTransform(in, TYPE_BGRA_8, Srgb(), TYPE_BGRA_8,
                                                  INTENT_PERCEPTUAL, kTransformFlags);
        cmsCloseProfile(in);
        return result;
    });
    if (t) RunTransform(t, bgra.pixels.get(), bgra.stride, bgra);
}

bool CmykToBgra(const uint8_t* cmyk, size_t cmykStride, uint32_t w, uint32_t h, bool inverted,
                const uint8_t* icc, size_t iccSize, Image& out) {
    if (!AllocateImage(out, w, h)) return false;
    cmsHTRANSFORM t = nullptr;
    if (icc && iccSize >= 128) {
        t = GetTransform(Fnv1a(icc, iccSize, inverted ? 7 : 3), [&]() -> cmsHTRANSFORM {
            cmsHPROFILE in = cmsOpenProfileFromMem(icc, cmsUInt32Number(iccSize));
            if (!in) return nullptr;
            cmsHTRANSFORM result = nullptr;
            if (cmsGetColorSpace(in) == cmsSigCmykData) {
                result = cmsCreateTransform(in, inverted ? TYPE_CMYK_8_REV : TYPE_CMYK_8, Srgb(),
                                            TYPE_BGRA_8, INTENT_PERCEPTUAL, cmsFLAGS_NOCACHE);
            }
            cmsCloseProfile(in);
            return result;
        });
    }
    if (t) {
        RunTransform(t, cmyk, cmykStride, out);
        for (uint32_t y = 0; y < h; ++y) {
            uint8_t* p = out.Row(y);
            for (uint32_t x = 0; x < w; ++x) p[x * 4 + 3] = 255;
        }
        return true;
    }
    // 没有配置文件：简单换算
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t* s = cmyk + size_t(y) * cmykStride;
        uint8_t* d = out.Row(y);
        for (uint32_t x = 0; x < w; ++x, s += 4, d += 4) {
            uint32_t c = s[0], m = s[1], yy = s[2], k = s[3];
            if (!inverted) {
                c = 255 - c;
                m = 255 - m;
                yy = 255 - yy;
                k = 255 - k;
            }
            d[2] = uint8_t(c * k / 255);
            d[1] = uint8_t(m * k / 255);
            d[0] = uint8_t(yy * k / 255);
            d[3] = 255;
        }
    }
    return true;
}

}  // namespace picv
