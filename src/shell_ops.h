#pragma once
#include <windows.h>

#include <string>

namespace picv {

// 删除到回收站。文件无法进回收站时（网络盘等），由系统弹出"将永久删除"的确认框。
// 返回文件是否确实已被删除。
bool RecycleFile(HWND owner, const std::wstring& path);

}  // namespace picv
