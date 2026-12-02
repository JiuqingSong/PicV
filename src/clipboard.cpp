#include "clipboard.h"

#include <shlobj.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>

#include "export.h"

using Microsoft::WRL::ComPtr;

namespace picv {
namespace {

// CF_HDROP：粘贴到资源管理器时复制文件
HGLOBAL MakeHdrop(const std::wstring& path) {
    const size_t bytes = sizeof(DROPFILES) + (path.size() + 2) * sizeof(wchar_t);
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
    if (!h) return nullptr;
    auto* df = static_cast<DROPFILES*>(GlobalLock(h));
    df->pFiles = sizeof(DROPFILES);
    df->fWide = TRUE;
    std::memcpy(reinterpret_cast<uint8_t*>(df) + sizeof(DROPFILES), path.c_str(), path.size() * sizeof(wchar_t));
    GlobalUnlock(h);
    return h;
}

}  // namespace

bool ClipboardSource::Copy(HWND owner, std::shared_ptr<const Image> image, const std::wstring& path) {
    if (!image || !*image) return false;
    if (!pngFormat_) pngFormat_ = RegisterClipboardFormatW(L"PNG");
    if (!OpenClipboard(owner)) return false;
    EmptyClipboard();  // 若我们原本就是所有者，这里会收到 WM_DESTROYCLIPBOARD，所以之后再保存图片
    image_ = std::move(image);
    oriented_.reset();
    SetClipboardData(pngFormat_, nullptr);  // 延迟渲染
    SetClipboardData(CF_DIBV5, nullptr);
    if (!path.empty()) {
        if (HGLOBAL h = MakeHdrop(path)) {
            if (!SetClipboardData(CF_HDROP, h)) GlobalFree(h);
        }
    }
    CloseClipboard();
    return true;
}

void ClipboardSource::RenderFormat(UINT format) {
    if (!image_) return;
    HGLOBAL h = format == CF_DIBV5 ? MakeDibV5() : format == pngFormat_ ? MakePng() : nullptr;
    if (h && !SetClipboardData(format, h)) GlobalFree(h);
}

void ClipboardSource::RenderAllFormats(HWND owner) {
    // 程序退出时剪贴板仍由我们持有：把延迟的格式都生成出来，退出后仍可粘贴
    if (!image_ || !OpenClipboard(owner)) return;
    if (GetClipboardOwner() == owner) {
        RenderFormat(pngFormat_);
        RenderFormat(CF_DIBV5);
    }
    CloseClipboard();
}

const std::shared_ptr<const Image>& ClipboardSource::Oriented() {
    if (!oriented_) oriented_ = OrientedCopy(image_);
    return oriented_;
}

HGLOBAL ClipboardSource::MakeDibV5() {
    const auto& img = Oriented();
    if (!img) return nullptr;
    const size_t pixelBytes = size_t(img->width) * img->height * 4;
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPV5HEADER) + pixelBytes);
    if (!h) return nullptr;
    auto* hdr = static_cast<BITMAPV5HEADER*>(GlobalLock(h));
    std::memset(hdr, 0, sizeof(*hdr));
    hdr->bV5Size = sizeof(BITMAPV5HEADER);
    hdr->bV5Width = LONG(img->width);
    hdr->bV5Height = LONG(img->height);  // 正数：自下而上
    hdr->bV5Planes = 1;
    hdr->bV5BitCount = 32;
    hdr->bV5Compression = BI_BITFIELDS;
    hdr->bV5SizeImage = DWORD(pixelBytes);
    hdr->bV5RedMask = 0x00FF0000;
    hdr->bV5GreenMask = 0x0000FF00;
    hdr->bV5BlueMask = 0x000000FF;
    hdr->bV5AlphaMask = 0xFF000000;
    hdr->bV5CSType = LCS_sRGB;
    hdr->bV5Intent = LCS_GM_IMAGES;
    // 惯例上剪贴板位图的 alpha 是未预乘的
    uint8_t* dst = reinterpret_cast<uint8_t*>(hdr + 1);
    for (uint32_t y = 0; y < img->height; ++y) {
        const uint8_t* s = img->Row(img->height - 1 - y);
        uint8_t* d = dst + size_t(y) * img->width * 4;
        for (uint32_t x = 0; x < img->width; ++x, s += 4, d += 4) {
            const uint32_t a = img->hasAlpha ? s[3] : 255;
            if (a == 255) {
                d[0] = s[0], d[1] = s[1], d[2] = s[2];
            } else if (a == 0) {
                d[0] = d[1] = d[2] = 0;
            } else {
                d[0] = uint8_t(std::min(255u, (s[0] * 255 + a / 2) / a));
                d[1] = uint8_t(std::min(255u, (s[1] * 255 + a / 2) / a));
                d[2] = uint8_t(std::min(255u, (s[2] * 255 + a / 2) / a));
            }
            d[3] = uint8_t(a);
        }
    }
    GlobalUnlock(h);
    return h;
}

HGLOBAL ClipboardSource::MakePng() {
    const auto& img = Oriented();
    ComPtr<IStream> stream;
    if (!img || FAILED(CreateStreamOnHGlobal(nullptr, FALSE, &stream))) return nullptr;
    HGLOBAL h = nullptr;
    GetHGlobalFromStream(stream.Get(), &h);
    if (!EncodeImage(img, ExportFormat::Png, 0, stream.Get())) {
        stream.Reset();
        if (h) GlobalFree(h);
        return nullptr;
    }
    return h;
}

}  // namespace picv
