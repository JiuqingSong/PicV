#pragma once
#include <string>
#include <vector>

namespace picv {

// 测试用：逐个解码文件，结果存为 PNG 并记录日志。返回进程退出码。
int RunProbe(const std::wstring& outDir, const std::vector<std::wstring>& files);

}  // namespace picv
