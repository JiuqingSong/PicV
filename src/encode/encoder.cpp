#include "encoder.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <avif/avif.h>
#include <jxl/encode.h>
#include <jxl/resizable_parallel_runner.h>
#include <spng.h>
#include <turbojpeg.h>
#include <webp/encode.h>
#include <webp/mux.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <thread>

#include "../decode/pixel_ops.h"
#include "../wic_source.h"

using Microsoft::WRL::ComPtr;

namespace picv {
namespace {

// ---------------------------------------------------------------------------
// 像素格式转换：预乘 BGRA → 各编码器需要的紧凑排列

enum class Layout { Bgra, Rgba, Rgb, Bgr, BgrxOnWhite };

std::vector<uint8_t> Pack(const Image& img, Layout layout) {
    const int channels = (layout == Layout::Rgb || layout == Layout::Bgr) ? 3 : 4;
    std::vector<uint8_t> out(size_t(img.width) * img.height * channels);
    uint8_t* d = out.data();
    for (uint32_t y = 0; y < img.height; ++y) {
        const uint8_t* s = img.Row(y);
        for (uint32_t x = 0; x < img.width; ++x, s += 4, d += channels) {
            const uint32_t a = img.hasAlpha ? s[3] : 255;
            if (layout == Layout::BgrxOnWhite) {  // 预乘值 + 白色背景 × (1 - alpha)
                d[0] = uint8_t(std::min(255u, s[0] + 255 - a));
                d[1] = uint8_t(std::min(255u, s[1] + 255 - a));
                d[2] = uint8_t(std::min(255u, s[2] + 255 - a));
                d[3] = 255;
                continue;
            }
            uint8_t b = s[0], g = s[1], r = s[2];
            if (a == 0) {
                b = g = r = 0;
            } else if (a < 255) {  // 去预乘
                b = uint8_t(std::min(255u, (b * 255 + a / 2) / a));
                g = uint8_t(std::min(255u, (g * 255 + a / 2) / a));
                r = uint8_t(std::min(255u, (r * 255 + a / 2) / a));
            }
            switch (layout) {
                case Layout::Bgra: d[0] = b, d[1] = g, d[2] = r, d[3] = uint8_t(a); break;
                case Layout::Rgba: d[0] = r, d[1] = g, d[2] = b, d[3] = uint8_t(a); break;
                case Layout::Rgb: d[0] = r, d[1] = g, d[2] = b; break;
                case Layout::Bgr: d[0] = b, d[1] = g, d[2] = r; break;
                default: break;
            }
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// 各格式

bool EncodeJpeg(const Image& img, const EncodeOptions& o, std::vector<uint8_t>& out) {
    tjhandle tj = tj3Init(TJINIT_COMPRESS);
    if (!tj) return false;
    tj3Set(tj, TJPARAM_QUALITY, o.quality);
    tj3Set(tj, TJPARAM_SUBSAMP, o.quality >= 90 ? TJSAMP_444 : TJSAMP_420);  // 高质量时不做色度抽样
    tj3Set(tj, TJPARAM_OPTIMIZE, 1);  // 优化 Huffman 表：文件更小，画质不变
    const std::vector<uint8_t> pixels = Pack(img, Layout::BgrxOnWhite);
    unsigned char* jpeg = nullptr;
    size_t size = 0;
    const bool ok = tj3Compress8(tj, pixels.data(), int(img.width), int(img.width) * 4, int(img.height), TJPF_BGRX,
                                 &jpeg, &size) == 0;
    if (ok) {
        // EXIF 放在 APP1 段，插在 SOI（以及 JFIF 的 APP0）之后
        size_t insertAt = 2;
        if (size > 6 && jpeg[2] == 0xFF && jpeg[3] == 0xE0) insertAt = 4 + ((size_t(jpeg[4]) << 8) | jpeg[5]);
        out.assign(jpeg, jpeg + insertAt);
        if (!o.exif.empty() && o.exif.size() + 8 <= 0xFFFF) {
            const size_t len = o.exif.size() + 8;  // 长度字段(2) + "Exif\0\0"(6) + 数据
            const uint8_t header[] = {0xFF, 0xE1, uint8_t(len >> 8), uint8_t(len), 'E', 'x', 'i', 'f', 0, 0};
            out.insert(out.end(), header, header + sizeof(header));
            out.insert(out.end(), o.exif.begin(), o.exif.end());
        }
        out.insert(out.end(), jpeg + insertAt, jpeg + size);
    }
    tj3Free(jpeg);
    tj3Destroy(tj);
    return ok;
}

bool EncodePng(const Image& img, const EncodeOptions& o, std::vector<uint8_t>& out) {
    spng_ctx* ctx = spng_ctx_new(SPNG_CTX_ENCODER);
    if (!ctx) return false;
    spng_set_option(ctx, SPNG_ENCODE_TO_BUFFER, 1);
    spng_set_option(ctx, SPNG_IMG_COMPRESSION_LEVEL, std::clamp(o.pngLevel, 0, 9));
    spng_ihdr ihdr{};
    ihdr.width = img.width;
    ihdr.height = img.height;
    ihdr.bit_depth = 8;
    ihdr.color_type = uint8_t(img.hasAlpha ? SPNG_COLOR_TYPE_TRUECOLOR_ALPHA : SPNG_COLOR_TYPE_TRUECOLOR);
    bool ok = spng_set_ihdr(ctx, &ihdr) == 0;
    std::vector<uint8_t> exif = o.exif;  // spng 不修改，但接口要求非 const
    if (ok && !exif.empty()) {
        spng_exif e{exif.size(), reinterpret_cast<char*>(exif.data())};
        spng_set_exif(ctx, &e);  // 失败（如数据不规范）就不写 EXIF
    }
    const std::vector<uint8_t> pixels = Pack(img, img.hasAlpha ? Layout::Rgba : Layout::Rgb);
    ok = ok && spng_encode_image(ctx, pixels.data(), pixels.size(), SPNG_FMT_PNG, SPNG_ENCODE_FINALIZE) == 0;
    if (ok) {
        size_t len = 0;
        int err = 0;
        void* buf = spng_get_png_buffer(ctx, &len, &err);
        ok = buf && err == 0;
        if (ok) out.assign(static_cast<uint8_t*>(buf), static_cast<uint8_t*>(buf) + len);
        free(buf);
    }
    spng_ctx_free(ctx);
    return ok;
}

bool EncodeWebP(const Image& img, const EncodeOptions& o, std::vector<uint8_t>& out) {
    WebPConfig cfg;
    WebPPicture pic;
    if (!WebPConfigInit(&cfg) || !WebPPictureInit(&pic)) return false;
    cfg.lossless = o.lossless ? 1 : 0;
    cfg.quality = o.lossless ? 75.f : float(o.quality);  // 无损时 quality 表示压缩力度
    cfg.method = 4;
    cfg.thread_level = 1;
    pic.use_argb = 1;
    pic.width = int(img.width);
    pic.height = int(img.height);
    const std::vector<uint8_t> pixels = Pack(img, Layout::Bgra);
    const int stride = int(img.width) * 4;
    if (!(img.hasAlpha ? WebPPictureImportBGRA(&pic, pixels.data(), stride)
                       : WebPPictureImportBGRX(&pic, pixels.data(), stride))) {
        WebPPictureFree(&pic);
        return false;
    }
    WebPMemoryWriter writer;
    WebPMemoryWriterInit(&writer);
    pic.writer = WebPMemoryWrite;
    pic.custom_ptr = &writer;
    const bool ok = WebPEncode(&cfg, &pic) != 0;
    WebPPictureFree(&pic);
    if (ok) {
        out.assign(writer.mem, writer.mem + writer.size);
        if (!o.exif.empty()) {  // 用 WebPMux 加上 EXIF 块
            const WebPData bitstream = {writer.mem, writer.size};
            const WebPData exif = {o.exif.data(), o.exif.size()};
            if (WebPMux* mux = WebPMuxCreate(&bitstream, 1)) {
                WebPData assembled{};
                if (WebPMuxSetChunk(mux, "EXIF", &exif, 1) == WEBP_MUX_OK &&
                    WebPMuxAssemble(mux, &assembled) == WEBP_MUX_OK) {
                    out.assign(assembled.bytes, assembled.bytes + assembled.size);
                }
                WebPDataClear(&assembled);
                WebPMuxDelete(mux);
            }
        }
    }
    WebPMemoryWriterClear(&writer);
    return ok;
}

bool EncodeAvif(const Image& img, const EncodeOptions& o, std::vector<uint8_t>& out) {
    avifImage* image = avifImageCreate(img.width, img.height, 8,
                                       o.quality >= 90 ? AVIF_PIXEL_FORMAT_YUV444 : AVIF_PIXEL_FORMAT_YUV420);
    if (!image) return false;
    image->colorPrimaries = AVIF_COLOR_PRIMARIES_BT709;
    image->transferCharacteristics = AVIF_TRANSFER_CHARACTERISTICS_SRGB;
    image->matrixCoefficients = AVIF_MATRIX_COEFFICIENTS_BT601;
    image->yuvRange = AVIF_RANGE_FULL;
    std::vector<uint8_t> pixels = Pack(img, Layout::Bgra);
    avifRGBImage rgb;
    avifRGBImageSetDefaults(&rgb, image);
    rgb.format = AVIF_RGB_FORMAT_BGRA;
    rgb.depth = 8;
    rgb.pixels = pixels.data();
    rgb.rowBytes = img.width * 4;
    rgb.ignoreAlpha = img.hasAlpha ? AVIF_FALSE : AVIF_TRUE;  // 不透明的图不写 alpha 平面
    bool ok = avifImageRGBToYUV(image, &rgb) == AVIF_RESULT_OK;
    if (ok && !o.exif.empty()) avifImageSetMetadataExif(image, o.exif.data(), o.exif.size());
    avifEncoder* enc = ok ? avifEncoderCreate() : nullptr;
    avifRWData output = AVIF_DATA_EMPTY;
    if (enc) {
        enc->quality = o.quality;
        enc->qualityAlpha = std::max(o.quality, 90);  // alpha 边缘对质量更敏感
        enc->speed = 6;                               // 速度与压缩率的折中（0 最慢 / 10 最快）
        enc->maxThreads = int(std::clamp(std::thread::hardware_concurrency(), 1u, 16u));
        ok = avifEncoderWrite(enc, image, &output) == AVIF_RESULT_OK;
        if (ok) out.assign(output.data, output.data + output.size);
        avifRWDataFree(&output);
        avifEncoderDestroy(enc);
    } else {
        ok = false;
    }
    avifImageDestroy(image);
    return ok;
}

bool EncodeJxl(const Image& img, const EncodeOptions& o, std::vector<uint8_t>& out) {
    JxlEncoder* enc = JxlEncoderCreate(nullptr);
    void* runner = JxlResizableParallelRunnerCreate(nullptr);
    bool ok = enc && runner;
    if (ok) {
        JxlResizableParallelRunnerSetThreads(runner, JxlResizableParallelRunnerSuggestThreads(img.width, img.height));
        ok = JxlEncoderSetParallelRunner(enc, JxlResizableParallelRunner, runner) == JXL_ENC_SUCCESS;
    }
    if (ok && !o.exif.empty()) {  // EXIF 需要容器格式和 "Exif" 盒
        ok = JxlEncoderUseContainer(enc, JXL_TRUE) == JXL_ENC_SUCCESS && JxlEncoderUseBoxes(enc) == JXL_ENC_SUCCESS;
    }
    JxlBasicInfo info;
    JxlEncoderInitBasicInfo(&info);
    info.xsize = img.width;
    info.ysize = img.height;
    info.bits_per_sample = 8;
    info.num_color_channels = 3;
    if (img.hasAlpha) {
        info.alpha_bits = 8;
        info.num_extra_channels = 1;
    }
    info.uses_original_profile = o.lossless ? JXL_TRUE : JXL_FALSE;
    JxlColorEncoding srgb;
    JxlColorEncodingSetToSRGB(&srgb, JXL_FALSE);
    ok = ok && JxlEncoderSetBasicInfo(enc, &info) == JXL_ENC_SUCCESS &&
         JxlEncoderSetColorEncoding(enc, &srgb) == JXL_ENC_SUCCESS;
    JxlEncoderFrameSettings* fs = ok ? JxlEncoderFrameSettingsCreate(enc, nullptr) : nullptr;
    ok = ok && fs;
    if (ok) {
        JxlEncoderFrameSettingsSetOption(fs, JXL_ENC_FRAME_SETTING_EFFORT, 6);
        ok = o.lossless ? JxlEncoderSetFrameLossless(fs, JXL_TRUE) == JXL_ENC_SUCCESS
                        : JxlEncoderSetFrameDistance(fs, JxlEncoderDistanceFromQuality(float(o.quality))) ==
                              JXL_ENC_SUCCESS;
    }
    if (ok && !o.exif.empty()) {
        std::vector<uint8_t> box(4, 0);  // 前 4 字节：到 TIFF 头的偏移（0）
        box.insert(box.end(), o.exif.begin(), o.exif.end());
        JxlEncoderAddBox(enc, "Exif", box.data(), box.size(), JXL_FALSE);
    }
    if (ok) {
        const std::vector<uint8_t> pixels = Pack(img, img.hasAlpha ? Layout::Rgba : Layout::Rgb);
        const JxlPixelFormat format = {img.hasAlpha ? 4u : 3u, JXL_TYPE_UINT8, JXL_NATIVE_ENDIAN, 0};
        ok = JxlEncoderAddImageFrame(fs, &format, pixels.data(), pixels.size()) == JXL_ENC_SUCCESS;
    }
    if (ok) {
        JxlEncoderCloseInput(enc);
        out.resize(1 << 16);
        uint8_t* next = out.data();
        size_t avail = out.size();
        JxlEncoderStatus st;
        while ((st = JxlEncoderProcessOutput(enc, &next, &avail)) == JXL_ENC_NEED_MORE_OUTPUT) {
            const size_t used = size_t(next - out.data());
            out.resize(out.size() * 2);
            next = out.data() + used;
            avail = out.size() - used;
        }
        out.resize(size_t(next - out.data()));
        ok = st == JXL_ENC_SUCCESS;
    }
    if (enc) JxlEncoderDestroy(enc);
    if (runner) JxlResizableParallelRunnerDestroy(runner);
    return ok;
}

// BMP / TIFF / GIF 用系统 WIC 编码器
bool EncodeWic(const Image& img, ImageFormat format, std::vector<uint8_t>& out) {
    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) {
        return false;
    }
    // 源：未预乘的 BGRA（不透明的图标记为 BGR，编码器就不写 alpha）
    auto straight = std::make_shared<Image>();
    if (!AllocateImage(*straight, img.width, img.height)) return false;
    std::vector<uint8_t> packed = Pack(img, Layout::Bgra);
    if (format == ImageFormat::Gif && img.hasAlpha) {
        // GIF 只有"全透明 / 不透明"：半透明像素先与白色混合后变为不透明，几乎看不见的（< 10%）才变为透明。
        // 否则 WIC 按 50% 一刀切，半透明的内容会整块消失。
        for (size_t i = 0; i < packed.size(); i += 4) {
            const uint32_t a = packed[i + 3];
            if (a == 255) continue;
            if (a < 26) {
                packed[i + 3] = 0;
                continue;
            }
            for (int c = 0; c < 3; ++c) packed[i + c] = uint8_t((packed[i + c] * a + 255 * (255 - a) + 127) / 255);
            packed[i + 3] = 255;
        }
    }
    for (uint32_t y = 0; y < img.height; ++y) {
        std::memcpy(straight->Row(y), packed.data() + size_t(y) * img.width * 4, size_t(img.width) * 4);
    }
    const WICPixelFormatGUID sourceFormat = img.hasAlpha ? GUID_WICPixelFormat32bppBGRA : GUID_WICPixelFormat32bppBGR;
    ComPtr<IWICBitmapSource> source;
    source.Attach(new ImageWicSource(straight, sourceFormat));

    const GUID container = format == ImageFormat::Bmp    ? GUID_ContainerFormatBmp
                           : format == ImageFormat::Tiff ? GUID_ContainerFormatTiff
                                                         : GUID_ContainerFormatGif;
    ComPtr<IStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> props;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) ||
        FAILED(factory->CreateEncoder(container, nullptr, &encoder)) ||
        FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) ||
        FAILED(encoder->CreateNewFrame(&frame, &props))) {
        return false;
    }
    auto setOption = [&](const wchar_t* name, VARIANT v) {
        PROPBAG2 opt{};
        opt.pstrName = const_cast<LPOLESTR>(name);
        props->Write(1, &opt, &v);
    };
    WICPixelFormatGUID target = img.hasAlpha ? GUID_WICPixelFormat32bppBGRA : GUID_WICPixelFormat24bppBGR;
    ComPtr<IWICPalette> palette;
    if (format == ImageFormat::Bmp && img.hasAlpha && props) {
        VARIANT v;
        v.vt = VT_BOOL;
        v.boolVal = VARIANT_TRUE;
        setOption(L"EnableV5Header32bppBGRA", v);  // 带 alpha 的 BMP
    } else if (format == ImageFormat::Tiff && props) {
        VARIANT v;
        v.vt = VT_UI1;
        v.bVal = WICTiffCompressionZIP;  // 无损压缩
        setOption(L"TiffCompressionMethod", v);
    } else if (format == ImageFormat::Gif) {  // 中位切分得到 256 色调色板（有透明时留一个透明色）
        target = GUID_WICPixelFormat8bppIndexed;
        if (FAILED(factory->CreatePalette(&palette)) ||
            FAILED(palette->InitializeFromBitmap(source.Get(), 256, img.hasAlpha ? TRUE : FALSE))) {
            return false;
        }
    }
    if (FAILED(frame->Initialize(props.Get())) || FAILED(frame->SetSize(img.width, img.height)) ||
        FAILED(frame->SetPixelFormat(&target)) || (palette && FAILED(frame->SetPalette(palette.Get())))) {
        return false;
    }
    ComPtr<IWICBitmapSource> input = source;
    if (target != sourceFormat) {
        ComPtr<IWICFormatConverter> converter;
        if (FAILED(factory->CreateFormatConverter(&converter)) ||
            FAILED(converter->Initialize(source.Get(), target,
                                         palette ? WICBitmapDitherTypeErrorDiffusion : WICBitmapDitherTypeNone,
                                         palette.Get(), img.hasAlpha ? 50.0 : 0.0,
                                         palette ? WICBitmapPaletteTypeCustom : WICBitmapPaletteTypeMedianCut))) {
            return false;
        }
        input = converter;
    }
    if (FAILED(frame->WriteSource(input.Get(), nullptr)) || FAILED(frame->Commit()) || FAILED(encoder->Commit())) {
        return false;
    }
    STATSTG stat{};
    HGLOBAL h = nullptr;
    if (FAILED(stream->Stat(&stat, STATFLAG_NONAME)) || FAILED(GetHGlobalFromStream(stream.Get(), &h))) return false;
    const void* p = GlobalLock(h);
    out.assign(static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + stat.cbSize.QuadPart);
    GlobalUnlock(h);
    return true;
}

bool WriteFileAtomically(const std::wstring& path, const std::vector<uint8_t>& data, std::wstring& error) {
    const std::wstring temp = path + L".picv-tmp";
    HANDLE f = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        error = L"无法写入（文件夹不存在或没有权限）";
        return false;
    }
    size_t done = 0;
    bool ok = true;
    while (ok && done < data.size()) {
        const DWORD chunk = DWORD(std::min<size_t>(data.size() - done, 64u << 20));
        DWORD written = 0;
        ok = WriteFile(f, data.data() + done, chunk, &written, nullptr) && written == chunk;
        done += written;
    }
    CloseHandle(f);
    // 写完再替换目标：中途失败不会损坏原文件（包括正在查看的原图）
    if (!ok || !MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temp.c_str());
        error = ok ? L"无法替换目标文件（可能被其他程序占用或为只读）" : L"写入失败（磁盘已满？）";
        return false;
    }
    return true;
}

}  // namespace

bool CanEncode(ImageFormat f) {
    switch (f) {
        case ImageFormat::Jpeg: case ImageFormat::Png: case ImageFormat::WebP: case ImageFormat::Avif:
        case ImageFormat::Jxl:  case ImageFormat::Bmp: case ImageFormat::Tiff: case ImageFormat::Gif:
            return true;
        default:
            return false;
    }
}

bool FormatSupportsAlpha(ImageFormat f) { return CanEncode(f) && f != ImageFormat::Jpeg; }
bool FormatSupportsExif(ImageFormat f) {
    return f == ImageFormat::Jpeg || f == ImageFormat::Png || f == ImageFormat::WebP || f == ImageFormat::Avif ||
           f == ImageFormat::Jxl;
}
bool FormatHasQuality(ImageFormat f) {
    return f == ImageFormat::Jpeg || f == ImageFormat::WebP || f == ImageFormat::Avif || f == ImageFormat::Jxl;
}
bool FormatSupportsLossless(ImageFormat f) { return f == ImageFormat::WebP || f == ImageFormat::Jxl; }

const wchar_t* FormatExtension(ImageFormat f) {
    switch (f) {
        case ImageFormat::Jpeg: return L"jpg";
        case ImageFormat::Png:  return L"png";
        case ImageFormat::WebP: return L"webp";
        case ImageFormat::Avif: return L"avif";
        case ImageFormat::Jxl:  return L"jxl";
        case ImageFormat::Bmp:  return L"bmp";
        case ImageFormat::Tiff: return L"tif";
        case ImageFormat::Gif:  return L"gif";
        default:                return L"";
    }
}

bool EncodeToFile(const Image& image, const EncodeOptions& options, const std::wstring& path, std::wstring& error) {
    std::vector<uint8_t> data;
    bool ok = false;
    try {
        switch (options.format) {
            case ImageFormat::Jpeg: ok = EncodeJpeg(image, options, data); break;
            case ImageFormat::Png:  ok = EncodePng(image, options, data); break;
            case ImageFormat::WebP: ok = EncodeWebP(image, options, data); break;
            case ImageFormat::Avif: ok = EncodeAvif(image, options, data); break;
            case ImageFormat::Jxl:  ok = EncodeJxl(image, options, data); break;
            case ImageFormat::Bmp:
            case ImageFormat::Tiff:
            case ImageFormat::Gif:  ok = EncodeWic(image, options.format, data); break;
            default: error = L"不支持保存为该格式"; return false;
        }
    } catch (const std::bad_alloc&) {
        error = L"内存不足";
        return false;
    }
    if (!ok || data.empty()) {
        error = std::wstring(FormatName(options.format)) + L" 编码失败";
        return false;
    }
    return WriteFileAtomically(path, data, error);
}

}  // namespace picv
