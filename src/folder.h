#pragma once
#include <string>
#include <vector>

namespace picv {

// 列出 filePath 所在目录中的图片（完整路径），按资源管理器的"名称"自然排序。
// filePath 本身总会包含在内（即使扩展名不认识或是隐藏文件）。
std::vector<std::wstring> ListImagesInFolder(const std::wstring& filePath);

// 不区分大小写地查找；找不到返回 -1。
long long FindPath(const std::vector<std::wstring>& files, const std::wstring& path);

}  // namespace picv
