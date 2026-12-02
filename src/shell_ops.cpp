#include "shell_ops.h"

#include <shellapi.h>
#include <shobjidl.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

namespace picv {

bool RecycleFile(HWND owner, const std::wstring& path) {
    ComPtr<IFileOperation> op;
    ComPtr<IShellItem> item;
    if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op))) ||
        FAILED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item)))) {
        return false;
    }
    op->SetOwnerWindow(owner);
    // FOF_NOCONFIRMATION：不问"确定要放入回收站吗"；
    // FOF_WANTNUKEWARNING：但如果要永久删除，仍然警告。
    op->SetOperationFlags(FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE | FOF_NOCONFIRMATION |
                          FOF_WANTNUKEWARNING | FOF_SILENT);
    if (FAILED(op->DeleteItem(item.Get(), nullptr))) return false;
    HRESULT hr = op->PerformOperations();
    BOOL aborted = FALSE;
    op->GetAnyOperationsAborted(&aborted);
    return SUCCEEDED(hr) && !aborted && GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES;
}

}  // namespace picv
