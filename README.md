# picv

自用的 Windows 看图软件，目标是替代 ACDSee：启动快（约 60 ms，ACDSee 约 250 ms）、格式全、功能少而精。
需求与设计见 [docs/design.md](docs/design.md)。

## 编译

需要 Visual Studio 2022 的 C++ 生成工具，以及克隆在本项目旁边的 vcpkg（`..\vcpkg`，或设置环境变量 `VCPKG_ROOT`）。

```
build.bat            # 生成 build\release\picv.exe
build.bat debug
```

第一次编译时 vcpkg 会编译第三方库（约 10 分钟），之后有缓存。
显式设置的 `VCPKG_ROOT` 会优先于 VS 开发环境自带的路径，并用于更新 CMake 中缓存的 toolchain 路径，可与其它项目共用一份 vcpkg。

## 安装

1. 把 `build\release\picv.exe` 复制到一个固定的位置（例如 `D:\Tools\picv\picv.exe`）。它是单个 exe，不需要其他文件。
2. 在 picv 的右键菜单"文件关联 → 注册为默认看图程序…"，在随后打开的"默认应用 → picv"页面中点击"设为默认值"。
   静默安装可运行 `picv.exe --register`：不弹框、不打开设置页，结果输出到命令行窗口，退出码 0 表示成功（`--quiet` 不输出）。在 cmd 中直接输入时 cmd 不等待窗口程序结束，用 `start /wait picv.exe --register` 可拿到退出码。
3. 以后双击图片即用 picv 打开。移动了 exe 需要重新注册（右键菜单会提示"已注册的是另一个位置"）；`--unregister` 或菜单中的"取消注册"取消关联。

## 操作

| 操作 | 按键 |
|---|---|
| 上一张 / 下一张 | 滚轮、← →、PageUp / PageDown |
| 第一张 / 最后一张 | Home / End |
| 放大 / 缩小 | + / -、Ctrl+滚轮 |
| 适合窗口 ↔ 原始大小 | *、鼠标中键 |
| 拖动图片 | 左键拖动（图片大于窗口时） |
| 全屏 | F；Esc 退出全屏 / 关闭 |
| 删除到回收站 | Delete |
| 复制 | Ctrl+C |
| 另存为 | Ctrl+S |
| 打印 | Ctrl+P |
| 图片信息（EXIF） | I |
| 设为桌面 / 撤消 | 右键菜单 |
| 注册 / 取消文件关联 | 右键菜单 → 文件关联 |
| 版本、生成日期、GitHub 链接 | 右键菜单 → 关于 |
| 打开文件 | 拖进窗口 |

右键菜单里列出了全部操作和对应的快捷键。

关闭时会记住窗口的位置、大小和最大化状态，下次打开时恢复。最小化关闭不会导致下次最小化启动；
全屏关闭时保存的是进入全屏前的窗口状态。原显示器不可用时，Windows 会把窗口调整回可见屏幕。
设置保存在当前用户注册表 `HKCU\Software\picv` 的 `WindowPlacement` 值中，不需要管理员权限。
多个窗口以最后关闭的窗口为准；基准测试不会覆盖保存的状态。

## 开发用的命令行参数

- `--bench <log> <图片>`：记录启动各阶段耗时后退出；`tools\bench.ps1` 与 ACDSee 对比启动速度。
- `--bench-nav <log> [--bench-nav-interval <ms>] <图片>`：自动连续切换，记录每次切换耗时。
- `--probe <输出目录> <文件...>`：逐个解码，结果存为 PNG 并记录格式、尺寸、方向、耗时等。
