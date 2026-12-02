#include "print.h"

#include <windows.h>
#include <shlobj.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

namespace picv {

bool ShowPrintWizard(const std::wstring& file) {
    // "打印图片"向导的拖放目标（Photo Printing Wizard）：把文件"拖放"给它即打开向导
    static const CLSID kPrintPhotosDropTarget = {
        0x60fd46de, 0xf830, 0x4894, {0xa6, 0x28, 0x6f, 0xa8, 0x1b, 0xc0, 0x19, 0x0d}};
    ComPtr<IDropTarget> target;
    ComPtr<IShellItem> item;
    ComPtr<IDataObject> data;
    if (FAILED(CoCreateInstance(kPrintPhotosDropTarget, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&target))) ||
        FAILED(SHCreateItemFromParsingName(file.c_str(), nullptr, IID_PPV_ARGS(&item))) ||
        FAILED(item->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&data)))) {
        return false;
    }
    DWORD effect = DROPEFFECT_COPY;
    const POINTL pt{};
    if (FAILED(target->DragEnter(data.Get(), MK_LBUTTON, pt, &effect))) return false;
    effect = DROPEFFECT_COPY;
    return SUCCEEDED(target->Drop(data.Get(), MK_LBUTTON, pt, &effect));
}

}  // namespace picv
