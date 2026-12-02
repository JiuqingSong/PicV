#pragma once
#include <windows.h>

#include <string>

#include "image.h"
#include "layout.h"
#include "renderer.h"

namespace picv {

// 启动分两步：
//   1. GPU 未就绪时用 GDI 画第一帧（可以是按窗口大小缩小的预览图）并显示窗口；
//   2. GPU 设备就绪后（InitGpu）切换为 Direct2D 渲染完整图片。
class MainWindow {
public:
    // 创建隐藏（cloak）的窗口。
    bool Create(HINSTANCE instance);
    SIZE ClientSize() const;

    // 当前文件信息；width/height 为原图尺寸。
    void SetDocument(std::wstring path, uint32_t width, uint32_t height, std::wstring error);
    void SetPreview(Image preview);
    void SetImage(Image image);

    // ShowWindow 本身约 10 ms，所以在窗口仍隐藏时先执行，与解码并行。
    void ShowCloaked(int showCommand);
    // 用 GDI 画第一帧，然后真正显示窗口。
    void Reveal();
    // 切换到 GPU 渲染；device 可为空（内部创建）。
    bool InitGpu(Microsoft::WRL::ComPtr<ID3D11Device> device);

    // 基准测试模式：画面切到 GPU 后把计时写入 logPath 并退出。
    void SetBenchLog(std::wstring logPath) { benchLog_ = std::move(logPath); }

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT HandleMessage(UINT msg, WPARAM wp, LPARAM lp);
    void OnPaint();
    void RenderGpu();
    void UpdateTitle();
    Placement CurrentPlacement() const;
    void WriteBenchLog();

    HWND hwnd_ = nullptr;
    Renderer renderer_;
    bool gpuReady_ = false;

    std::wstring path_;
    std::wstring error_;
    uint32_t width_ = 0;   // 原图尺寸
    uint32_t height_ = 0;
    Image preview_;        // GPU 就绪前用于 GDI 绘制，之后释放
    Image image_;

    std::wstring benchLog_;
};

}  // namespace picv
