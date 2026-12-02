#include "exif.h"

#include <windows.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>

namespace picv {
namespace {

uint16_t Read16(const uint8_t* p, bool le) {
    return le ? uint16_t(p[0] | (p[1] << 8)) : uint16_t((p[0] << 8) | p[1]);
}

uint32_t Read32(const uint8_t* p, bool le) {
    return le ? uint32_t(p[0] | (p[1] << 8) | (p[2] << 16) | (uint32_t(p[3]) << 24))
              : uint32_t((uint32_t(p[0]) << 24) | (p[1] << 16) | (p[2] << 8) | p[3]);
}

bool TiffByteOrder(const uint8_t* tiff, size_t size, bool& le) {
    if (!tiff || size < 8) return false;
    if (tiff[0] == 'I' && tiff[1] == 'I' && tiff[2] == 42 && tiff[3] == 0) {
        le = true;
        return true;
    }
    if (tiff[0] == 'M' && tiff[1] == 'M' && tiff[2] == 0 && tiff[3] == 42) {
        le = false;
        return true;
    }
    return false;
}

// 一个 IFD 条目的原始信息
struct Entry {
    uint16_t type = 0;
    uint32_t count = 0;
    const uint8_t* data = nullptr;  // 指向值（≤4 字节时就在条目内）
};

// EXIF 文本按 UTF-8 解释（纯 ASCII 是其子集）；不是合法 UTF-8 时按 Latin-1 逐字节转换
std::wstring Utf8ToWide(const std::string& s) {
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), int(s.size()), nullptr, 0);
    if (n <= 0) return std::wstring(s.begin(), s.end());
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}

const int kTypeSize[] = {0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8};

// 读一个 IFD 的全部条目（数据越界的条目丢弃）
std::map<uint16_t, Entry> ReadIfd(const uint8_t* tiff, size_t size, bool le, uint32_t offset) {
    std::map<uint16_t, Entry> out;
    if (offset == 0 || offset > size - 2) return out;
    const uint16_t count = Read16(tiff + offset, le);
    for (uint32_t i = 0; i < count; ++i) {
        const size_t pos = size_t(offset) + 2 + size_t(i) * 12;
        if (pos + 12 > size) break;
        Entry e;
        const uint16_t tag = Read16(tiff + pos, le);
        e.type = Read16(tiff + pos + 2, le);
        e.count = Read32(tiff + pos + 4, le);
        if (e.type == 0 || e.type > 12 || e.count > (1u << 24)) continue;
        const uint64_t bytes = uint64_t(kTypeSize[e.type]) * e.count;
        if (bytes <= 4) {
            e.data = tiff + pos + 8;
        } else {
            const uint32_t off = Read32(tiff + pos + 8, le);
            if (off > size || bytes > size - off) continue;
            e.data = tiff + off;
        }
        out[tag] = e;
    }
    return out;
}

class ExifReader {
public:
    ExifReader(const uint8_t* tiff, size_t size, bool le) : le_(le) {
        ifd0_ = ReadIfd(tiff, size, le, Read32(tiff + 4, le));
        if (const Entry* e = Find(ifd0_, 0x8769)) exif_ = ReadIfd(tiff, size, le, uint32_t(Number(*e, 0)));
        if (const Entry* e = Find(ifd0_, 0x8825)) gps_ = ReadIfd(tiff, size, le, uint32_t(Number(*e, 0)));
    }

    const Entry* Ifd0(uint16_t tag) const { return Find(ifd0_, tag); }
    const Entry* Exif(uint16_t tag) const { return Find(exif_, tag); }
    const Entry* Gps(uint16_t tag) const { return Find(gps_, tag); }

    // 第 i 个值，转为 double（有理数相除）
    double Number(const Entry& e, uint32_t i) const {
        if (i >= e.count) return 0;
        const uint8_t* p = e.data + size_t(i) * kTypeSize[e.type];
        switch (e.type) {
            case 1: case 7: return p[0];
            case 6: return int8_t(p[0]);
            case 3: return Read16(p, le_);
            case 8: return int16_t(Read16(p, le_));
            case 4: return Read32(p, le_);
            case 9: return int32_t(Read32(p, le_));
            case 5: {
                const uint32_t d = Read32(p + 4, le_);
                return d ? double(Read32(p, le_)) / d : 0;
            }
            case 10: {
                const int32_t d = int32_t(Read32(p + 4, le_));
                return d ? double(int32_t(Read32(p, le_))) / d : 0;
            }
            default: return 0;
        }
    }

    // ASCII（或 UTF-8）文本，去掉末尾的空字符和空格
    std::wstring Text(const Entry& e) const {
        if (e.type != 2 && e.type != 7 && e.type != 1) return {};
        std::string s(reinterpret_cast<const char*>(e.data), e.count);
        while (!s.empty() && (s.back() == '\0' || s.back() == ' ')) s.pop_back();
        if (s.find('\0') != std::string::npos) s.resize(s.find('\0'));
        if (s.empty()) return {};
        return Utf8ToWide(s);
    }

private:
    static const Entry* Find(const std::map<uint16_t, Entry>& ifd, uint16_t tag) {
        auto it = ifd.find(tag);
        return it == ifd.end() ? nullptr : &it->second;
    }

    bool le_;
    std::map<uint16_t, Entry> ifd0_, exif_, gps_;
};

std::wstring Format(const wchar_t* fmt, double v) {
    wchar_t buf[64];
    swprintf_s(buf, fmt, v);
    return buf;
}

// 去掉多余的小数：2.80 → 2.8，50.0 → 50
std::wstring Trim(double v, int decimals) {
    wchar_t buf[64];
    swprintf_s(buf, L"%.*f", decimals, v);
    std::wstring s = buf;
    if (s.find(L'.') != std::wstring::npos) {
        while (s.back() == L'0') s.pop_back();
        if (s.back() == L'.') s.pop_back();
    }
    return s;
}

std::wstring ExposureTime(double t) {
    if (t <= 0) return {};
    if (t < 1.0) return L"1/" + Trim(std::round(1.0 / t), 0) + L" 秒";
    return Trim(t, 1) + L" 秒";
}

std::wstring GpsCoordinate(const ExifReader& r, const Entry& e, const Entry* ref, bool latitude) {
    if (e.count < 3) return {};
    const double v = r.Number(e, 0) + r.Number(e, 1) / 60.0 + r.Number(e, 2) / 3600.0;
    wchar_t hemi = latitude ? L'N' : L'E';
    if (ref && ref->count >= 1 && ref->data[0]) hemi = wchar_t(ref->data[0]);
    return Trim(v, 6) + L"° " + hemi;
}

const wchar_t* Lookup(int v, std::initializer_list<std::pair<int, const wchar_t*>> table) {
    for (const auto& [k, s] : table) {
        if (k == v) return s;
    }
    return nullptr;
}

}  // namespace

uint8_t ExifOrientationFromTiff(const uint8_t* tiff, size_t size) {
    bool le;
    if (!TiffByteOrder(tiff, size, le)) return 1;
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

void ResetExifOrientation(std::vector<uint8_t>& tiff) {
    bool le;
    if (!TiffByteOrder(tiff.data(), tiff.size(), le)) return;
    const size_t size = tiff.size();
    const uint32_t ifd = Read32(tiff.data() + 4, le);
    if (ifd > size - 2) return;
    const uint16_t count = Read16(tiff.data() + ifd, le);
    for (uint32_t i = 0; i < count; ++i) {
        const size_t entry = size_t(ifd) + 2 + size_t(i) * 12;
        if (entry + 12 > size) return;
        if (Read16(tiff.data() + entry, le) == 0x0112) {
            uint8_t* v = tiff.data() + entry + 8;  // SHORT 值就在条目内
            v[0] = le ? 1 : 0;
            v[1] = le ? 0 : 1;
            return;
        }
    }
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

std::vector<uint8_t> NormalizeExif(const uint8_t* data, size_t size) {
    for (size_t off = 0; off + 8 <= size && off <= 16; ++off) {
        bool le;
        if (TiffByteOrder(data + off, size - off, le)) return std::vector<uint8_t>(data + off, data + size);
    }
    return {};
}

std::vector<MetaField> ParseExifFields(const uint8_t* tiff, size_t size) {
    std::vector<MetaField> out;
    bool le;
    if (!TiffByteOrder(tiff, size, le)) return out;
    const ExifReader r(tiff, size, le);
    auto add = [&](const wchar_t* label, std::wstring value) {
        if (!value.empty()) out.push_back({label, std::move(value)});
    };
    auto text = [&](const Entry* e) { return e ? r.Text(*e) : std::wstring(); };

    // 相机
    std::wstring make = text(r.Ifd0(0x010F)), model = text(r.Ifd0(0x0110));
    // 型号里已含厂商名（如 "Canon" + "Canon EOS R5"，"NIKON CORPORATION" + "NIKON Z 6"）时只显示型号
    const std::wstring makeWord = make.substr(0, make.find(L' '));
    if (!makeWord.empty() && model.size() >= makeWord.size() &&
        _wcsnicmp(model.c_str(), makeWord.c_str(), makeWord.size()) == 0) {
        make.clear();
    }
    add(L"相机", make.empty() ? model : (model.empty() ? make : make + L" " + model));
    std::wstring lens = text(r.Exif(0xA434));
    if (lens.empty()) lens = text(r.Exif(0xA433));
    add(L"镜头", lens);
    std::wstring when = text(r.Exif(0x9003));
    if (when.empty()) when = text(r.Ifd0(0x0132));
    if (when.size() >= 10 && when[4] == L':' && when[7] == L':') {  // 2024:05:01 → 2024-05-01
        when[4] = when[7] = L'-';
    }
    add(L"拍摄时间", when);

    // 曝光参数
    if (const Entry* e = r.Exif(0x829A)) add(L"快门", ExposureTime(r.Number(*e, 0)));
    if (const Entry* e = r.Exif(0x829D)) {
        const double f = r.Number(*e, 0);
        if (f > 0) add(L"光圈", L"f/" + Trim(f, 1));
    }
    if (const Entry* e = r.Exif(0x8827)) add(L"ISO", Trim(r.Number(*e, 0), 0));
    if (const Entry* e = r.Exif(0x920A)) {
        const double f = r.Number(*e, 0);
        std::wstring v = f > 0 ? Trim(f, 1) + L" mm" : L"";
        if (const Entry* e35 = r.Exif(0xA405); e35 && r.Number(*e35, 0) > 0 && !v.empty()) {
            v += L"（等效 " + Trim(r.Number(*e35, 0), 0) + L" mm）";
        }
        add(L"焦距", v);
    }
    if (const Entry* e = r.Exif(0x9204)) {
        const double ev = r.Number(*e, 0);
        add(L"曝光补偿", (ev > 0 ? L"+" : L"") + Trim(ev, 2) + L" EV");
    }
    if (const Entry* e = r.Exif(0x8822)) {
        if (auto s = Lookup(int(r.Number(*e, 0)), {{1, L"手动"}, {2, L"程序自动"}, {3, L"光圈优先"}, {4, L"快门优先"},
                                                   {5, L"创意程序"}, {6, L"运动程序"}, {7, L"人像"}, {8, L"风景"}})) {
            add(L"曝光程序", s);
        }
    }
    if (const Entry* e = r.Exif(0x9207)) {
        if (auto s = Lookup(int(r.Number(*e, 0)), {{1, L"平均"}, {2, L"中央重点"}, {3, L"点测光"}, {4, L"多点"},
                                                   {5, L"评价/矩阵"}, {6, L"局部"}})) {
            add(L"测光", s);
        }
    }
    if (const Entry* e = r.Exif(0x9209)) add(L"闪光灯", (int(r.Number(*e, 0)) & 1) ? L"已闪光" : L"未闪光");
    if (const Entry* e = r.Exif(0xA403)) add(L"白平衡", r.Number(*e, 0) == 0 ? L"自动" : L"手动");

    // GPS
    if (const Entry* lat = r.Gps(2)) {
        std::wstring v = GpsCoordinate(r, *lat, r.Gps(1), true);
        if (const Entry* lon = r.Gps(4)) v += L", " + GpsCoordinate(r, *lon, r.Gps(3), false);
        add(L"GPS", v);
    }
    if (const Entry* alt = r.Gps(6)) {
        const Entry* ref = r.Gps(5);
        const double a = r.Number(*alt, 0) * ((ref && ref->data[0] == 1) ? -1 : 1);
        add(L"海拔", Trim(a, 1) + L" m");
    }

    // 其他
    if (const Entry* e = r.Ifd0(0x0112)) {
        if (auto s = Lookup(int(r.Number(*e, 0)), {{2, L"水平翻转"}, {3, L"旋转 180°"}, {4, L"垂直翻转"},
                                                   {5, L"转置"}, {6, L"顺时针旋转 90°"}, {7, L"反转置"},
                                                   {8, L"逆时针旋转 90°"}})) {
            add(L"方向", s);
        }
    }
    add(L"软件", text(r.Ifd0(0x0131)));
    add(L"作者", text(r.Ifd0(0x013B)));
    add(L"版权", text(r.Ifd0(0x8298)));
    return out;
}

}  // namespace picv
