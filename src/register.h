#pragma once

namespace picv {

// picv --register：在当前用户的注册表（HKCU）中登记 picv 能打开的图片格式，
// 并打开 Windows "默认应用 → picv"设置页，用户在那里点一次"设为默认值"即可。
// picv --unregister：删除这些注册表项。quiet 时不显示提示、不打开设置页。返回进程退出码。
int RegisterFileAssociations(bool unregister, bool quiet);

}  // namespace picv
