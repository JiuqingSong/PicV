#pragma once
#include <windows.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <optional>
#include <string>
#include <vector>

namespace picv {

// 设为桌面壁纸，并支持撤消一次（只在本次运行期间有效）。在主线程（STA）中使用。
class WallpaperManager {
public:
    // jpegPath：已转正、已转为 JPEG 的图片。所有显示器，"填充"方式。
    bool Set(const std::wstring& jpegPath, std::wstring& error);
    bool CanUndo() const { return undo_.has_value(); }
    // 恢复到上一次 Set 之前的状态
    bool Undo(std::wstring& error);

private:
    struct MonitorWallpaper {
        std::wstring monitorId;
        std::wstring original;    // 原壁纸文件路径；空 = 无壁纸
        WIN32_FILE_ATTRIBUTE_DATA originalAttr{};
        std::wstring backupFile;  // 原壁纸的备份副本（原文件可能被覆盖或删除，如系统的转码文件）
    };
    struct State {
        std::vector<MonitorWallpaper> monitors;
        DESKTOP_WALLPAPER_POSITION position = DWPOS_FILL;
        COLORREF background = 0;
        bool slideshow = false;
        Microsoft::WRL::ComPtr<IShellItemArray> slideshowItems;
        DESKTOP_SLIDESHOW_OPTIONS slideshowOptions{};
        UINT slideshowTick = 0;
    };

    std::optional<State> undo_;
};

}  // namespace picv
