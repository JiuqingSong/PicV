#pragma once
#include <windows.h>

#include <cstdint>
#include <string>

#include "decode/decoder.h"

namespace picv {

struct SaveDialogInput {
    std::wstring sourcePath;
    ImageFormat sourceFormat = ImageFormat::Unknown;
    uint32_t width = 0;   // 原图尺寸（已转正）
    uint32_t height = 0;
    bool hasAlpha = false;
};

struct SaveRequest {
    std::wstring path;
    ImageFormat format = ImageFormat::Jpeg;
    uint32_t width = 0;
    uint32_t height = 0;
    int quality = 90;
    int pngLevel = 6;
    bool lossless = false;
    bool keepExif = true;
};

// 显示"另存为"对话框（模态）。用户点"保存"返回 true。本次运行中会记住上次的选择。
bool ShowSaveDialog(HWND owner, const SaveDialogInput& input, SaveRequest& out);

}  // namespace picv
