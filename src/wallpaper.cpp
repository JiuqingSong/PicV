#include "wallpaper.h"

#include <filesystem>

#include "export.h"

using Microsoft::WRL::ComPtr;

namespace picv {
namespace {

ComPtr<IDesktopWallpaper> OpenDesktopWallpaper() {
    ComPtr<IDesktopWallpaper> dw;
    CoCreateInstance(__uuidof(DesktopWallpaper), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dw));
    return dw;
}

// 删除目录中除 keep 之外的文件（清理以前留下的壁纸文件和备份）
void CleanDirectory(const std::wstring& dir, const std::vector<std::wstring>& keep) {
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        const std::wstring p = entry.path().wstring();
        bool kept = false;
        for (const auto& k : keep) kept = kept || _wcsicmp(k.c_str(), p.c_str()) == 0;
        if (!kept) std::filesystem::remove(entry.path(), ec);
    }
}

}  // namespace

bool WallpaperManager::Set(const std::wstring& jpegPath, std::wstring& error) {
    ComPtr<IDesktopWallpaper> dw = OpenDesktopWallpaper();
    if (!dw) {
        error = L"无法访问桌面壁纸设置";
        return false;
    }
    // 保存当前状态以便撤消
    State state;
    dw->GetPosition(&state.position);
    dw->GetBackgroundColor(&state.background);
    DESKTOP_SLIDESHOW_STATE ss{};
    if (SUCCEEDED(dw->GetStatus(&ss)) && (ss & DSS_SLIDESHOW)) {  // DSS_ENABLED 只表示启用了壁纸
        state.slideshow = SUCCEEDED(dw->GetSlideshow(&state.slideshowItems));
        dw->GetSlideshowOptions(&state.slideshowOptions, &state.slideshowTick);
    }
    const std::wstring undoDir = AppDataDir(L"undo");
    const ULONGLONG stamp = GetTickCount64();
    UINT count = 0;
    dw->GetMonitorDevicePathCount(&count);
    std::vector<std::wstring> keepBackups;
    for (UINT i = 0; i < count; ++i) {
        LPWSTR id = nullptr;
        if (FAILED(dw->GetMonitorDevicePathAt(i, &id)) || !id) continue;
        MonitorWallpaper m;
        m.monitorId = id;
        CoTaskMemFree(id);
        LPWSTR current = nullptr;
        if (SUCCEEDED(dw->GetWallpaper(m.monitorId.c_str(), &current)) && current && *current) {
            m.original = current;
            GetFileAttributesExW(current, GetFileExInfoStandard, &m.originalAttr);
            const std::filesystem::path src(current);
            const std::wstring backup = undoDir + L"\\" + std::to_wstring(stamp) + L"_" + std::to_wstring(i) +
                                        src.extension().wstring();
            if (CopyFileW(current, backup.c_str(), FALSE)) {
                m.backupFile = backup;
                keepBackups.push_back(backup);
            }
        }
        CoTaskMemFree(current);
        state.monitors.push_back(std::move(m));
    }

    if (FAILED(dw->SetWallpaper(nullptr, jpegPath.c_str())) || FAILED(dw->SetPosition(DWPOS_FILL))) {
        // 失败：删掉这次的备份，保留上一次撤消所需的
        std::vector<std::wstring> previous;
        if (undo_) {
            for (const auto& m : undo_->monitors) {
                if (!m.backupFile.empty()) previous.push_back(m.backupFile);
            }
        }
        CleanDirectory(undoDir, previous);
        error = L"设置桌面壁纸失败";
        return false;
    }
    undo_ = std::move(state);  // 只保留最近一次，所以只能撤消一次
    // 清理：旧的壁纸文件和不再需要的备份
    CleanDirectory(AppDataDir(L"wallpaper"), {jpegPath});
    CleanDirectory(undoDir, keepBackups);
    return true;
}

bool WallpaperManager::Undo(std::wstring& error) {
    if (!undo_) {
        error = L"没有可撤消的桌面设置";
        return false;
    }
    ComPtr<IDesktopWallpaper> dw = OpenDesktopWallpaper();
    if (!dw) {
        error = L"无法访问桌面壁纸设置";
        return false;
    }
    const State& s = *undo_;
    dw->SetBackgroundColor(s.background);
    for (const auto& m : s.monitors) {
        // 原文件还在且没变：恢复原路径（保持原样）；否则用备份副本
        WIN32_FILE_ATTRIBUTE_DATA now{};
        const bool unchanged = !m.original.empty() &&
                               GetFileAttributesExW(m.original.c_str(), GetFileExInfoStandard, &now) &&
                               now.nFileSizeLow == m.originalAttr.nFileSizeLow &&
                               now.nFileSizeHigh == m.originalAttr.nFileSizeHigh &&
                               CompareFileTime(&now.ftLastWriteTime, &m.originalAttr.ftLastWriteTime) == 0;
        dw->SetWallpaper(m.monitorId.c_str(), unchanged ? m.original.c_str() : m.backupFile.c_str());
    }
    dw->SetPosition(s.position);
    if (s.slideshow && s.slideshowItems) {
        dw->SetSlideshow(s.slideshowItems.Get());
        dw->SetSlideshowOptions(s.slideshowOptions, s.slideshowTick);
    }
    undo_.reset();
    return true;
}

}  // namespace picv
