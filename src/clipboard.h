#pragma once
#include <windows.h>

#include <memory>
#include <string>

#include "image.h"

namespace picv {

// Ctrl+C：把图片（PNG、带 alpha 的位图）和文件本身放到剪贴板。
// 图片数据使用"延迟渲染"：粘贴时才编码（大图的 PNG 编码要好几百毫秒），复制本身是瞬间完成的。
// 所属窗口需把 WM_RENDERFORMAT / WM_RENDERALLFORMATS / WM_DESTROYCLIPBOARD 转给下面的函数。
class ClipboardSource {
public:
    bool Copy(HWND owner, std::shared_ptr<const Image> image, const std::wstring& path);
    void RenderFormat(UINT format);
    void RenderAllFormats(HWND owner);
    void Release() { image_.reset(); }

private:
    HGLOBAL MakeDibV5();
    HGLOBAL MakePng();
    const std::shared_ptr<const Image>& Oriented();

    std::shared_ptr<const Image> image_;     // 复制时的图片（可能未转正）
    std::shared_ptr<const Image> oriented_;  // 转正后的（第一次需要时生成）
    UINT pngFormat_ = 0;
};

}  // namespace picv
