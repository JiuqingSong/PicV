#include "exif.h"

#include <cstring>

namespace picv {
namespace {

uint16_t Read16(const uint8_t* p, bool le) {
    return le ? uint16_t(p[0] | (p[1] << 8)) : uint16_t((p[0] << 8) | p[1]);
}

uint32_t Read32(const uint8_t* p, bool le) {
    return le ? uint32_t(p[0] | (p[1] << 8) | (p[2] << 16) | (uint32_t(p[3]) << 24))
              : uint32_t((uint32_t(p[0]) << 24) | (p[1] << 16) | (p[2] << 8) | p[3]);
}

}  // namespace

uint8_t ExifOrientationFromTiff(const uint8_t* tiff, size_t size) {
    if (!tiff || size < 8) return 1;
    bool le;
    if (tiff[0] == 'I' && tiff[1] == 'I') {
        le = true;
    } else if (tiff[0] == 'M' && tiff[1] == 'M') {
        le = false;
    } else {
        return 1;
    }
    const uint32_t ifd = Read32(tiff + 4, le);
    if (ifd > size - 2) return 1;
    const uint16_t count = Read16(tiff + ifd, le);
    for (uint32_t i = 0; i < count; ++i) {
        const size_t entry = size_t(ifd) + 2 + size_t(i) * 12;
        if (entry + 12 > size) break;
        if (Read16(tiff + entry, le) == 0x0112) {
            const uint16_t v = Read16(tiff + entry + 8, le);
            return (v >= 1 && v <= 8) ? uint8_t(v) : 1;
        }
    }
    return 1;
}

uint8_t ExifOrientation(const uint8_t* exif, size_t size) {
    if (exif && size >= 6 && std::memcmp(exif, "Exif\0\0", 6) == 0) {
        exif += 6;
        size -= 6;
    }
    return ExifOrientationFromTiff(exif, size);
}

const uint8_t* FindJpegExif(const uint8_t* jpeg, size_t size, size_t& tiffSize) {
    size_t pos = 2;  // 跳过 SOI
    while (pos + 4 <= size) {
        if (jpeg[pos] != 0xFF) return nullptr;
        const uint8_t marker = jpeg[pos + 1];
        if (marker == 0xFF) {  // 填充字节
            ++pos;
            continue;
        }
        if (marker == 0xDA || marker == 0xD9) return nullptr;  // SOS / EOI：之后没有元数据了
        const size_t len = (size_t(jpeg[pos + 2]) << 8) | jpeg[pos + 3];
        if (len < 2 || pos + 2 + len > size) return nullptr;
        if (marker == 0xE1 && len >= 8 && std::memcmp(jpeg + pos + 4, "Exif\0\0", 6) == 0) {
            tiffSize = len - 8;
            return jpeg + pos + 10;
        }
        pos += 2 + len;
    }
    return nullptr;
}

}  // namespace picv
