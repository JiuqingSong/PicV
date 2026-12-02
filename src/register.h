#pragma once
#include <windows.h>

#include <string>

namespace picv {

// 右键菜单"文件关联"：在当前用户的注册表（HKCU）中登记 picv 能打开的图片格式
// （unregister 时删除这些项），弹框提示结果；注册成功后打开 Windows "默认应用 → picv"
// 设置页，用户在那里点一次"设为默认值"即可。owner：提示框的所属窗口。
int RegisterFileAssociations(bool unregister, HWND owner);

// picv --register / --unregister：同上，但不弹框、不打开设置页，结果输出到命令行窗口，
// 用于静默安装。quiet（--quiet）时什么也不输出。返回进程退出码（0 成功）。
int RegisterFromCommandLine(bool unregister, bool quiet);

// 已注册时返回注册表中记录的 picv.exe 路径；未注册返回空字符串。
std::wstring RegisteredExePath();

}  // namespace picv
