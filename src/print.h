#pragma once
#include <string>

namespace picv {

// 用 Windows 自带的"打印图片"向导打印文件（与资源管理器右键"打印"相同）。
// 向导窗口在本进程中打开，不阻塞调用者。
bool ShowPrintWizard(const std::wstring& file);

}  // namespace picv
