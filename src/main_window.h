#pragma once
#include <windows.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "image.h"
#include "animation_player.h"
#include "clipboard.h"
#include "image_cache.h"
#include "layout.h"
#include "renderer.h"
#include "wallpaper.h"

namespace picv {

// 启动分两步：
//   1. GPU 未就绪时用 GDI 画第一帧（可以是按窗口大小缩小的预览图）并显示窗口；
//   2. GPU 设备就绪后（InitGpu）切换为 Direct2D 渲染完整图片，然后开始浏览目录（StartBrowsing）。
class MainWindow {
public:
    MainWindow();
    ~MainWindow();

    // 创建隐藏（cloak）的窗口。
    bool Create(HINSTANCE instance);
    SIZE ClientSize() const;

    // 启动时的第一张图：width/height 为原图尺寸（已转正）。
    void SetDocument(std::wstring path, uint32_t width, uint32_t height, std::wstring error,
                     bool animated, bool vector, ImageFormat format);
    void SetPreview(Image preview);
    void SetImage(Image image);

    // ShowWindow 本身约 10 ms，所以在窗口仍隐藏时先执行，与解码并行。
    void ShowCloaked(int showCommand);
    // 用 GDI 画第一帧，然后真正显示窗口。
    void Reveal();
    // 切换到 GPU 渲染；device 可为空（内部创建）。
    bool InitGpu(Microsoft::WRL::ComPtr<ID3D11Device> device);
    // 后台枚举当前目录，之后可以切换图片并开始预读。
    void StartBrowsing();

    // 第一帧显示后主线程立即进入消息循环；后台准备好（GPU + 完整解码）后，
    // 任意线程调用 NotifyStartupReady，主线程随即执行 continuation。
    void SetStartupContinuation(std::function<void()> fn) { startupContinuation_ = std::move(fn); }
    void NotifyStartupReady();

    // 基准测试：启动计时，画面切到 GPU 后写入日志并退出。
    void SetBenchLog(std::wstring logPath) { benchLog_ = std::move(logPath); }
    // 基准测试：自动连续切换图片，记录每次切换耗时，写入日志并退出。
    void SetNavBenchLog(std::wstring logPath, UINT intervalMs) {
        navBenchLog_ = std::move(logPath);
        navBenchInterval_ = intervalMs;
    }

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT HandleMessage(UINT msg, WPARAM wp, LPARAM lp);
    void OnPaint();
    void RenderGpu();
    void UpdateTitle();
    Placement CurrentPlacement() const;
    void WriteBenchLog();
    void RestoreWindowPlacement();
    void SaveWindowPlacement();

    void OnFolderListed(std::vector<std::wstring> files);
    void OnImageDecoded();
    void OnMouseWheel(int delta);
    void Navigate(int delta);
    void GoTo(size_t index, int direction);  // 跳到指定位置（Home / End）
    void ShowCurrent();
    void Display(const DecodedImage& decoded);
    void UpdateWanted();
    void PreloadNextToGpu();
    void DeleteCurrent();
    void NavBenchStep();
    void StartAnimation();
    void StopAnimation();
    void OnAnimationTick();

    // 缩放、平移、全屏
    void ZoomStep(int direction, POINT anchor);  // anchor：客户区坐标，缩放时保持不动的点
    void ZoomTo(float scale, POINT anchor);
    void ToggleFitActualSize(POINT anchor);      // 在"适合窗口"和 100% 之间切换（* 键、鼠标中键）

    // 拖放打开：先在后台试着解码，成功才切换过去；失败时保留当前图片，只在顶部信息条显示错误
    void OpenDroppedFile(const std::wstring& path);
    void OnOpenResult(const std::wstring& path, DecodedImage decoded);
    void ListFolderAsync(const std::wstring& path);
    void ShowErrorBar(const std::wstring& text);
    void HideErrorBar();
    void ShowContextMenu(POINT screenPt);        // 右键菜单：设为桌面 / 撤消
    void ClampPan();
    bool CanPan() const;
    void ToggleFullscreen();
    // 矢量图（SVG）放大后按新尺寸重新栅格化
    void ScheduleVectorRender();
    void StartVectorRender();

    // 信息面板、提示、复制、壁纸、打印（M4）
    void ToggleInfo();
    void RequestInfo();
    void ShowToast(const std::wstring& text);
    std::shared_ptr<const Image> CurrentFrameImage();
    void CopyToClipboard();
    void SetAsWallpaper();
    void UndoWallpaper();
    void PrintCurrent();
    void SaveAs();  // 另存为（M5）
    void ShowAbout();

    HWND hwnd_ = nullptr;
    bool restoreMaximized_ = false;
    Renderer renderer_;
    bool gpuReady_ = false;
    std::function<void()> startupContinuation_;

    // 当前文件（可能还在解码中）
    std::wstring path_;
    std::wstring error_;
    bool loading_ = false;
    bool animated_ = false;
    bool vector_ = false;
    ImageFormat format_ = ImageFormat::Unknown;

    // 信息面板（I 键）、剪贴板、壁纸
    uint32_t openGeneration_ = 0;  // 拖放打开：只处理最后一次拖入的结果
    bool infoVisible_ = false;
    uint32_t infoGeneration_ = 0;
    ClipboardSource clipboard_;
    WallpaperManager wallpaper_;    uint32_t vectorGeneration_ = 0;  // 用于丢弃过时的重新栅格化结果

    // 视图：适合窗口，或手动缩放（zoom_ 为显示尺寸/原图尺寸，pan 为图片左上角在客户区的位置）
    bool fitMode_ = true;
    float zoom_ = 1.f;
    float panX_ = 0.f;
    float panY_ = 0.f;
    bool dragging_ = false;
    POINT dragStart_{};
    float dragPanX_ = 0.f;
    float dragPanY_ = 0.f;

    // 全屏
    bool fullscreen_ = false;
    WINDOWPLACEMENT savedPlacement_{sizeof(WINDOWPLACEMENT)};
    LONG_PTR savedStyle_ = 0;

    // 正在显示的图片（解码完成前继续显示上一张，避免黑屏）
    std::shared_ptr<const Image> shown_;
    uint32_t shownWidth_ = 0;  // 原图尺寸，用于布局
    uint32_t shownHeight_ = 0;
    Image preview_;  // GPU 就绪前用于 GDI 绘制，之后释放

    // 目录浏览
    std::vector<std::wstring> files_;
    size_t index_ = 0;
    int direction_ = 1;
    std::unique_ptr<ImageCache> cache_;

    // 动画播放
    std::unique_ptr<AnimationPlayer> player_;
    double nextFrameDueMs_ = 0;  // 下一帧应显示的时刻（按理想时间轴累加，避免误差累积）
    bool timerPeriodRaised_ = false;

    // 滚轮（触摸板）
    int wheelAccum_ = 0;
    ULONGLONG lastWheelTick_ = 0;
    ULONGLONG wheelCooldownUntil_ = 0;

    // 基准测试
    std::wstring benchLog_;
    std::wstring navBenchLog_;
    UINT navBenchInterval_ = 400;
    LARGE_INTEGER navStart_{};
    bool navPending_ = false;
    bool navHit_ = false;
    std::wstring navReport_;
    int navSteps_ = 0;
};

}  // namespace picv
