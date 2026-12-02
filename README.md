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

## 安装

1. 把 `build\release\picv.exe` 复制到一个固定的位置（例如 `D:\Tools\picv\picv.exe`）。它是单个 exe，不需要其他文件。
2. 运行 `picv.exe --register`（或在 picv 的右键菜单"文件关联 → 注册为默认看图程序…"），在随后打开的"默认应用 → picv"页面中点击"设为默认值"。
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
| 打开文件 | 拖进窗口 |

右键菜单里列出了全部操作和对应的快捷键。

## 开发用的命令行参数

- `--bench <log> <图片>`：记录启动各阶段耗时后退出；`tools\bench.ps1` 与 ACDSee 对比启动速度。
- `--bench-nav <log> [--bench-nav-interval <ms>] <图片>`：自动连续切换，记录每次切换耗时。
- `--probe <输出目录> <文件...>`：逐个解码，结果存为 PNG 并记录格式、尺寸、方向、耗时等。
