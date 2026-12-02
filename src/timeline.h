#pragma once
#include <string>

// 启动计时：所有时间点都从进程创建时刻算起（包含 exe/DLL 加载时间）。
namespace picv::timeline {

void Mark(const wchar_t* name);  // name 必须是字符串常量
std::wstring Report();

}  // namespace picv::timeline
