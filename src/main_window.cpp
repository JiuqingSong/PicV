#include "main_window.h"

#include <dwmapi.h>
#include <timeapi.h>

#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <thread>

#include "decode/decoder.h"
#include "folder.h"
#include "gdi_painter.h"
#include "shell_ops.h"
#include "timeline.h"

namespace picv {
namespace {

constexpr wchar_t kClassName[] = L"picv.MainWindow";
constexpr wchar_t kAppName[] = L"picv";

constexpr UINT WM_APP_FOLDER_LISTED = WM_APP + 1;  // lParam: std::vector<std::wstring>*
constexpr UINT WM_APP_IMAGE_DECODED = WM_APP + 2;
constexpr UINT WM_APP_STARTUP_READY = WM_APP + 3;
constexpr UINT WM_APP_ANIM_FRAME = WM_APP + 4;  // 动画解码线程：有新帧了（或出错了）
constexpr UINT WM_APP_VECTOR_RENDERED = WM_APP + 5;  // wParam：代次；lParam：Image*
constexpr UINT_PTR kNavBenchTimer = 1;
constexpr UINT_PTR kAnimTimer = 2;
constexpr UINT_PTR kVectorTimer = 3;

// 缩放档位（显示尺寸 / 原图尺寸）
constexpr float kZoomSteps[] = {1 / 64.f, 1 / 48.f, 1 / 32.f, 1 / 24.f, 1 / 16.f, 1 / 12.f, 1 / 8.f,
                                1 / 6.f,  1 / 4.f,  1 / 3.f,  1 / 2.f,  2 / 3.f,  1.f,      1.5f,
                                2.f,      3.f,      4.f,      6.f,      8.f,      12.f,     16.f,
                                24.f,     32.f,     48.f,     64.f};
constexpr UINT kVectorRenderDelayMs = 150;            // 缩放停下来多久后重新栅格化 SVG
constexpr double kMaxVectorPixels = 64'000'000;      // 重新栅格化的像素上限

// 一个方向上的位置：图比窗口小就居中，否则限制在不露出空白的范围内；对齐到整像素
float PanAxis(float pos, float size, float client) {
    if (size <= client) return std::floor((client - size) / 2);
    return std::round(std::clamp(pos, client - size, 0.f));
}

constexpr int kPrefetchCount = 3;                       // 前后各预读 3 张
constexpr size_t kCacheBudget = size_t(1) << 30;        // 预读内存上限 1 GB
constexpr ULONGLONG kTouchpadCooldownMs = 250;          // 触摸板切换一张后的冷却时间
constexpr ULONGLONG kWheelResetMs = 500;                // 超过这个间隔，累计的滚动量清零
constexpr int kNavBenchSteps = 15;

void SetCloaked(HWND hwnd, bool cloaked) {
    BOOL value = cloaked ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd, DWMWA_CLOAK, &value, sizeof(value));
}

double MsSince(const LARGE_INTEGER& start) {
    LARGE_INTEGER now, freq;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    return double(now.QuadPart - start.QuadPart) * 1000.0 / double(freq.QuadPart);
}

double NowMs() {
    LARGE_INTEGER now, freq;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    return double(now.QuadPart) * 1000.0 / double(freq.QuadPart);
}

}  // namespace

MainWindow::MainWindow() = default;
MainWindow::~MainWindow() = default;

bool MainWindow::Create(HINSTANCE instance) {
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);  // 不设背景画刷：背景全部自己画

    // 初始窗口：鼠标所在显示器工作区的 80%，居中
    POINT cursor{};
    GetCursorPos(&cursor);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY), &mi);
    const RECT& wa = mi.rcWork;
    int w = (wa.right - wa.left) * 4 / 5;
    int h = (wa.bottom - wa.top) * 4 / 5;
    int x = wa.left + ((wa.right - wa.left) - w) / 2;
    int y = wa.top + ((wa.bottom - wa.top) - h) / 2;

    hwnd_ = CreateWindowExW(0, kClassName, kAppName, WS_OVERLAPPEDWINDOW, x, y, w, h, nullptr,
                            nullptr, instance, this);
    if (!hwnd_) return false;
    SetCloaked(hwnd_, true);
    timeline::Mark(L"窗口已创建");
    return true;
}

SIZE MainWindow::ClientSize() const {
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    return {rc.right - rc.left, rc.bottom - rc.top};
}

// ---------------------------------------------------------------------------
// 启动

void MainWindow::SetDocument(std::wstring path, uint32_t width, uint32_t height,
                             std::wstring error, bool animated, bool vector) {
    path_ = std::move(path);
    shownWidth_ = width;
    shownHeight_ = height;
    error_ = std::move(error);
    animated_ = animated;
    vector_ = vector;
    UpdateTitle();
}

void MainWindow::SetPreview(Image preview) {
    preview_ = std::move(preview);
}

void MainWindow::SetImage(Image image) {
    shown_ = image ? std::make_shared<const Image>(std::move(image)) : nullptr;
    if (gpuReady_) {
        renderer_.SetImage(shown_);
        preview_ = Image{};
        RenderGpu();
    } else {
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void MainWindow::ShowCloaked(int showCommand) {
    ShowWindow(hwnd_, showCommand);
    timeline::Mark(L"ShowWindow（仍隐藏）");
}

void MainWindow::Reveal() {
    UpdateWindow(hwnd_);  // 立即同步执行 WM_PAINT（GDI）
    SetCloaked(hwnd_, false);
    timeline::Mark(L"第一帧已提交（GDI）");
    if (!benchLog_.empty()) {
        DwmFlush();  // 等待 DWM 合成，使计时尽量接近真正显示到屏幕的时刻
        timeline::Mark(L"第一帧已显示（GDI）");
    }
}

bool MainWindow::InitGpu(Microsoft::WRL::ComPtr<ID3D11Device> device) {
    if (!renderer_.Init(hwnd_, std::move(device))) return false;
    gpuReady_ = true;
    renderer_.SetImage(shown_);
    if (shown_) preview_ = Image{};
    RenderGpu();
    ValidateRect(hwnd_, nullptr);
    timeline::Mark(L"GPU 画面已提交");
    if (benchLog_.empty()) StartAnimation();
    if (!benchLog_.empty()) {
        DwmFlush();
        timeline::Mark(L"GPU 画面已显示");
        WriteBenchLog();
        PostMessageW(hwnd_, WM_CLOSE, 0, 0);
    }
    return true;
}

void MainWindow::NotifyStartupReady() {
    PostMessageW(hwnd_, WM_APP_STARTUP_READY, 0, 0);
}

void MainWindow::StartBrowsing() {
    if (path_.empty() || !benchLog_.empty()) return;
    cache_ = std::make_unique<ImageCache>(hwnd_, WM_APP_IMAGE_DECODED, kCacheBudget);
    // 目录可能很大或在网络上，放到后台线程枚举
    std::thread([hwnd = hwnd_, path = path_] {
        auto files = std::make_unique<std::vector<std::wstring>>(ListImagesInFolder(path));
        if (PostMessageW(hwnd, WM_APP_FOLDER_LISTED, 0, reinterpret_cast<LPARAM>(files.get()))) {
            files.release();
        }
    }).detach();
}

// ---------------------------------------------------------------------------
// 浏览

void MainWindow::OnFolderListed(std::vector<std::wstring> files) {
    long long i = FindPath(files, path_);
    if (i < 0) return;  // 文件在枚举期间被删除了
    files_ = std::move(files);
    index_ = size_t(i);
    path_ = files_[index_];  // 采用目录中的实际大小写
    if (!loading_) {
        DecodedImage current;
        current.image = shown_;
        current.width = shownWidth_;
        current.height = shownHeight_;
        current.animated = animated_;
        current.vector = vector_;
        current.error = error_;
        cache_->Put(path_, std::move(current));
    }
    UpdateWanted();
    UpdateTitle();
    if (!navBenchLog_.empty()) SetTimer(hwnd_, kNavBenchTimer, navBenchInterval_, nullptr);
}

void MainWindow::Navigate(int delta) {
    if (files_.empty() || delta == 0) return;
    long long target = (long long)index_ + delta;
    target = std::clamp<long long>(target, 0, (long long)files_.size() - 1);  // 到头不循环
    if (size_t(target) == index_) return;
    direction_ = delta > 0 ? 1 : -1;
    index_ = size_t(target);
    ShowCurrent();
}

void MainWindow::ShowCurrent() {
    StopAnimation();
    path_ = files_[index_];
    if (auto decoded = cache_->Find(path_)) {
        Display(*decoded);
    } else {
        loading_ = true;  // 继续显示上一张，解码完成后由 OnImageDecoded 显示
        UpdateTitle();
    }
    UpdateWanted();
}

void MainWindow::Display(const DecodedImage& decoded) {
    StopAnimation();
    loading_ = false;
    shown_ = decoded.image;
    shownWidth_ = decoded.width;
    shownHeight_ = decoded.height;
    animated_ = decoded.animated;
    vector_ = decoded.vector;
    ++vectorGeneration_;  // 丢弃上一张图尚未完成的重新栅格化
    fitMode_ = true;      // 每张图都从"适合窗口"开始
    dragging_ = false;
    error_ = decoded.error;
    renderer_.SetImage(shown_);
    RenderGpu();
    UpdateTitle();
    StartAnimation();
    if (navPending_) {
        wchar_t line[64];
        swprintf_s(line, L"%-4s %7.1f ms\n", navHit_ ? L"命中" : L"未命中", MsSince(navStart_));
        navReport_ += line;
        navPending_ = false;
    }
    PreloadNextToGpu();
}

void MainWindow::OnImageDecoded() {
    if (files_.empty()) return;
    if (loading_) {
        if (auto decoded = cache_->Find(path_)) {
            Display(*decoded);
            return;
        }
    }
    PreloadNextToGpu();
}

void MainWindow::UpdateWanted() {
    // 优先级：当前 > 滚动方向上的 n 张 > 反方向的 n 张
    std::vector<std::wstring> wanted{files_[index_]};
    for (int pass = 0; pass < 2; ++pass) {
        const long long dir = pass == 0 ? direction_ : -direction_;
        for (int k = 1; k <= kPrefetchCount; ++k) {
            long long i = (long long)index_ + dir * k;
            if (i < 0 || i >= (long long)files_.size()) break;
            wanted.push_back(files_[size_t(i)]);
        }
    }
    cache_->SetWanted(std::move(wanted));
}

void MainWindow::PreloadNextToGpu() {
    long long next = (long long)index_ + direction_;
    if (loading_ || next < 0 || next >= (long long)files_.size()) return;
    if (auto decoded = cache_->Find(files_[size_t(next)]); decoded && decoded->image) {
        renderer_.Preload(decoded->image);
    }
}

void MainWindow::OnMouseWheel(int delta) {
    const ULONGLONG now = GetTickCount64();
    if (now - lastWheelTick_ > kWheelResetMs) wheelAccum_ = 0;
    lastWheelTick_ = now;

    // 普通鼠标：每一格（120）切一张，快速滚动时可连续切换
    if (wheelAccum_ == 0 && delta % WHEEL_DELTA == 0) {
        Navigate(-delta / WHEEL_DELTA);
        return;
    }
    // 触摸板 / 高精度滚轮：累计满一格才切一张，随后短暂冷却，避免惯性滚动一下跳过很多张
    if (now < wheelCooldownUntil_) {
        wheelAccum_ = 0;
        return;
    }
    wheelAccum_ += delta;
    if (std::abs(wheelAccum_) >= WHEEL_DELTA) {
        const int step = wheelAccum_ > 0 ? -1 : 1;
        wheelAccum_ = 0;
        wheelCooldownUntil_ = now + kTouchpadCooldownMs;
        Navigate(step);
    }
}

void MainWindow::DeleteCurrent() {
    if (files_.empty()) return;
    const std::wstring victim = files_[index_];
    StopAnimation();
    if (!RecycleFile(hwnd_, victim)) {
        StartAnimation();  // 没删掉（用户取消等）：继续播放
        return;
    }
    cache_->Remove(victim);
    files_.erase(files_.begin() + index_);
    if (files_.empty()) {
        path_.clear();
        error_.clear();
        loading_ = false;
        shown_ = nullptr;
        renderer_.SetImage(nullptr);
        RenderGpu();
        UpdateTitle();
        return;
    }
    if (index_ >= files_.size()) index_ = files_.size() - 1;  // 删的是最后一张：显示前一张
    ShowCurrent();
}

// ---------------------------------------------------------------------------
// 动画

void MainWindow::StartAnimation() {
    if (player_ || !gpuReady_ || !animated_ || loading_ || !error_.empty() || path_.empty()) return;
    // 默认的系统计时器精度约 15.6 ms，动画帧间隔常为 10–40 ms；播放期间提高到 1 ms
    timeBeginPeriod(1);
    timerPeriodRaised_ = true;
    player_ = std::make_unique<AnimationPlayer>(path_, hwnd_, WM_APP_ANIM_FRAME);
    nextFrameDueMs_ = NowMs();
}

void MainWindow::StopAnimation() {
    if (!player_) return;
    KillTimer(hwnd_, kAnimTimer);
    player_.reset();
    renderer_.ClearAnimationFrame();  // 恢复显示静态的第一帧
    if (timerPeriodRaised_) {
        timeEndPeriod(1);
        timerPeriodRaised_ = false;
    }
}

void MainWindow::OnAnimationTick() {
    if (!player_) return;
    if (player_->Failed()) {
        StopAnimation();
        RenderGpu();
        return;
    }
    const double now = NowMs();
    if (IsIconic(hwnd_)) {  // 最小化时暂停（不取帧，解码线程填满缓冲后自然停下）
        nextFrameDueMs_ = now + 200;
        SetTimer(hwnd_, kAnimTimer, 200, nullptr);
        return;
    }
    if (now < nextFrameDueMs_ - 0.5) {  // 还没到时间（新帧提前解码好了）
        SetTimer(hwnd_, kAnimTimer, UINT(nextFrameDueMs_ - now + 0.5), nullptr);
        return;
    }
    uint32_t delay = 0;
    const Image* frame = player_->Front(delay);
    if (!frame) return;  // 还没解码好：解码线程会投递 WM_APP_ANIM_FRAME
    renderer_.SetAnimationFrame(*frame);
    player_->Pop();
    RenderGpu();
    // 按理想时间轴排下一帧；落后太多（如窗口被拖动阻塞）就重新对齐，不追帧
    nextFrameDueMs_ = now - nextFrameDueMs_ > 250 ? now + delay : nextFrameDueMs_ + delay;
    const double wait = nextFrameDueMs_ - NowMs();
    SetTimer(hwnd_, kAnimTimer, UINT(std::max(1.0, wait + 0.5)), nullptr);
}

void MainWindow::NavBenchStep() {
    if (navSteps_ >= kNavBenchSteps || index_ + 1 >= files_.size()) {
        KillTimer(hwnd_, kNavBenchTimer);
        FILE* f = nullptr;
        if (_wfopen_s(&f, navBenchLog_.c_str(), L"a, ccs=UTF-8") == 0 && f) {
            fwprintf(f, L"=== 切换图片：%s\n%s", path_.c_str(), navReport_.c_str());
            fclose(f);
        }
        PostMessageW(hwnd_, WM_CLOSE, 0, 0);
        return;
    }
    if (navPending_) return;  // 上一次还没显示出来
    ++navSteps_;
    QueryPerformanceCounter(&navStart_);
    navHit_ = cache_->Find(files_[index_ + 1]) != nullptr;
    navPending_ = true;
    Navigate(1);
}

// ---------------------------------------------------------------------------
// 绘制

void MainWindow::UpdateTitle() {
    std::wstring title;
    if (!path_.empty()) {
        size_t slash = path_.find_last_of(L"\\/");
        title = slash == std::wstring::npos ? path_ : path_.substr(slash + 1);
        if (!files_.empty()) {
            wchar_t pos[48];
            swprintf_s(pos, L"  [%zu/%zu]", index_ + 1, files_.size());
            title += pos;
        }
        if (loading_) {
            title += L" - 加载中…";
        } else if (!error_.empty()) {
            title += L" - " + error_;
        } else {
            wchar_t dims[64];
            const float scale = CurrentPlacement().scale;
            swprintf_s(dims, L"  (%u × %u)  %g%%", shownWidth_, shownHeight_,
                       std::round(scale * 1000.f) / 10.f);  // 保留一位小数，如 33.3%
            title += dims;
        }
        title += L" - ";
    }
    title += kAppName;
    SetWindowTextW(hwnd_, title.c_str());
}

Placement MainWindow::CurrentPlacement() const {
    if (!shown_ && !preview_) return Placement{};
    SIZE cs = ClientSize();
    if (fitMode_) return FitToWindow(shownWidth_, shownHeight_, float(cs.cx), float(cs.cy));
    Placement p;
    p.scale = zoom_;
    p.w = std::max(1.f, std::round(shownWidth_ * zoom_));
    p.h = std::max(1.f, std::round(shownHeight_ * zoom_));
    p.x = PanAxis(panX_, p.w, float(cs.cx));
    p.y = PanAxis(panY_, p.h, float(cs.cy));
    return p;
}

// ---------------------------------------------------------------------------
// 缩放、平移、全屏

void MainWindow::ZoomStep(int direction, POINT anchor) {
    if (!shown_ || !gpuReady_) return;
    const Placement cur = CurrentPlacement();
    if (cur.w <= 0) return;
    const float s0 = cur.scale;
    float s1 = s0;
    if (direction > 0) {
        for (float s : kZoomSteps) {
            if (s > s0 * 1.001f) {
                s1 = s;
                break;
            }
        }
    } else {
        for (float s : kZoomSteps) {
            if (s < s0 * 0.999f) s1 = s;
        }
    }
    if (s1 == s0) return;
    // 让 anchor 下的那一点在缩放前后保持不动
    const float k = s1 / s0;
    panX_ = anchor.x - (anchor.x - cur.x) * k;
    panY_ = anchor.y - (anchor.y - cur.y) * k;
    zoom_ = s1;
    fitMode_ = false;
    ClampPan();
    RenderGpu();
    UpdateTitle();
    ScheduleVectorRender();
}

void MainWindow::ClampPan() {
    if (fitMode_) return;
    const Placement p = CurrentPlacement();
    panX_ = p.x;
    panY_ = p.y;
}

bool MainWindow::CanPan() const {
    if (fitMode_ || !shown_) return false;
    const Placement p = CurrentPlacement();
    const SIZE cs = ClientSize();
    return p.w > cs.cx || p.h > cs.cy;
}

void MainWindow::ToggleFullscreen() {
    if (!fullscreen_) {
        savedPlacement_.length = sizeof(savedPlacement_);
        GetWindowPlacement(hwnd_, &savedPlacement_);
        savedStyle_ = GetWindowLongPtrW(hwnd_, GWL_STYLE);
        MONITORINFO mi{sizeof(mi)};
        GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &mi);
        const RECT& r = mi.rcMonitor;
        fullscreen_ = true;
        SetWindowLongPtrW(hwnd_, GWL_STYLE, (savedStyle_ & ~WS_OVERLAPPEDWINDOW) | WS_POPUP);
        SetWindowPos(hwnd_, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top,
                     SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
    } else {
        fullscreen_ = false;
        SetWindowLongPtrW(hwnd_, GWL_STYLE, savedStyle_);
        SetWindowPlacement(hwnd_, &savedPlacement_);
        SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    }
}

void MainWindow::ScheduleVectorRender() {
    if (vector_ && shown_) SetTimer(hwnd_, kVectorTimer, kVectorRenderDelayMs, nullptr);
}

void MainWindow::StartVectorRender() {
    KillTimer(hwnd_, kVectorTimer);
    if (!vector_ || !shown_) return;
    const Placement p = CurrentPlacement();
    if (p.w <= float(shown_->width) * 1.02f) return;  // 现有位图已经够清晰（缩小时不必重画）
    double w = p.w, h = p.h;
    const double s = std::min({1.0, double(kMaxRasterDim) / std::max(w, h), std::sqrt(kMaxVectorPixels / (w * h))});
    const uint32_t rw = std::max(1u, uint32_t(w * s)), rh = std::max(1u, uint32_t(h * s));
    if (rw <= shown_->width) return;
    const uint32_t generation = ++vectorGeneration_;
    std::thread([hwnd = hwnd_, path = path_, rw, rh, generation] {
        std::wstring error;
        auto image = std::make_unique<Image>();
        auto decoder = ImageDecoder::Open(path, error);
        if (decoder && decoder->RenderVector(rw, rh, *image, error) &&
            PostMessageW(hwnd, WM_APP_VECTOR_RENDERED, generation, reinterpret_cast<LPARAM>(image.get()))) {
            image.release();
        }
    }).detach();
}

void MainWindow::RenderGpu() {
    renderer_.Render(CurrentPlacement());
}

void MainWindow::OnPaint() {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd_, &ps);
    if (gpuReady_) {
        RenderGpu();
    } else {
        // 预览图已缩小并转正，优先使用
        const Image* img = preview_ ? &preview_ : shown_.get();
        SIZE cs = ClientSize();
        PaintWithGdi(hdc, cs.cx, cs.cy, img, CurrentPlacement(), GetDpiForWindow(hwnd_));
    }
    EndPaint(hwnd_, &ps);
}

void MainWindow::WriteBenchLog() {
    FILE* f = nullptr;
    if (_wfopen_s(&f, benchLog_.c_str(), L"a, ccs=UTF-8") != 0 || !f) return;
    fwprintf(f, L"=== %s\n%s", path_.c_str(), timeline::Report().c_str());
    fclose(f);
}

// ---------------------------------------------------------------------------
// 消息

LRESULT CALLBACK MainWindow::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    MainWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        self = static_cast<MainWindow*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        self->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->HandleMessage(msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT MainWindow::HandleMessage(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            OnPaint();
            return 0;
        case WM_SIZE:
            if (wp != SIZE_MINIMIZED) {
                ClampPan();
                if (gpuReady_) {
                    renderer_.Resize();
                    RenderGpu();
                    UpdateTitle();  // 适合窗口时缩放比例随窗口变化
                } else {
                    InvalidateRect(hwnd_, nullptr, FALSE);
                }
            }
            return 0;
        case WM_DPICHANGED: {
            renderer_.SetDpi(HIWORD(wp));
            const RECT* r = reinterpret_cast<const RECT*>(lp);
            SetWindowPos(hwnd_, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_MOUSEWHEEL:
            if (GET_KEYSTATE_WPARAM(wp) & MK_CONTROL) {  // Ctrl+滚轮：以鼠标位置为中心缩放
                POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                ScreenToClient(hwnd_, &pt);
                ZoomStep(GET_WHEEL_DELTA_WPARAM(wp) > 0 ? 1 : -1, pt);
                return 0;
            }
            OnMouseWheel(GET_WHEEL_DELTA_WPARAM(wp));
            return 0;
        case WM_LBUTTONDOWN:
            if (CanPan()) {
                dragging_ = true;
                dragStart_ = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                dragPanX_ = panX_;
                dragPanY_ = panY_;
                SetCapture(hwnd_);
            }
            return 0;
        case WM_MOUSEMOVE:
            if (dragging_) {
                panX_ = dragPanX_ + float(GET_X_LPARAM(lp) - dragStart_.x);
                panY_ = dragPanY_ + float(GET_Y_LPARAM(lp) - dragStart_.y);
                ClampPan();
                RenderGpu();
            }
            return 0;
        case WM_LBUTTONUP:
            if (dragging_) ReleaseCapture();
            return 0;
        case WM_CAPTURECHANGED:
            dragging_ = false;
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT && CanPan()) {  // 可以拖动时显示四向箭头
                SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
                return TRUE;
            }
            break;
        case WM_KEYDOWN:
            switch (wp) {
                case VK_ESCAPE:
                    if (fullscreen_) {
                        ToggleFullscreen();
                    } else {
                        PostMessageW(hwnd_, WM_CLOSE, 0, 0);
                    }
                    return 0;
                case 'F':
                    ToggleFullscreen();
                    return 0;
                case VK_ADD:
                case VK_OEM_PLUS:  // 主键盘的 = / + 键
                case VK_SUBTRACT:
                case VK_OEM_MINUS: {
                    const SIZE cs = ClientSize();
                    ZoomStep(wp == VK_ADD || wp == VK_OEM_PLUS ? 1 : -1, POINT{cs.cx / 2, cs.cy / 2});
                    return 0;
                }
                case VK_LEFT:
                case VK_PRIOR:
                    Navigate(-1);
                    return 0;
                case VK_RIGHT:
                case VK_NEXT:
                    Navigate(1);
                    return 0;
                case VK_DELETE:
                    DeleteCurrent();
                    return 0;
            }
            break;
        case WM_TIMER:
            if (wp == kNavBenchTimer) NavBenchStep();
            if (wp == kAnimTimer) {
                KillTimer(hwnd_, kAnimTimer);
                OnAnimationTick();
            }
            if (wp == kVectorTimer) StartVectorRender();
            return 0;
        case WM_APP_VECTOR_RENDERED: {
            std::unique_ptr<Image> image(reinterpret_cast<Image*>(lp));
            if (UINT(wp) == vectorGeneration_ && vector_) {  // 仍是同一张图、同一次请求
                shown_ = std::make_shared<const Image>(std::move(*image));
                renderer_.SetImage(shown_);
                RenderGpu();
            }
            return 0;
        }
        case WM_APP_ANIM_FRAME:
            OnAnimationTick();
            return 0;
        case WM_APP_FOLDER_LISTED: {
            std::unique_ptr<std::vector<std::wstring>> files(
                reinterpret_cast<std::vector<std::wstring>*>(lp));
            OnFolderListed(std::move(*files));
            return 0;
        }
        case WM_APP_IMAGE_DECODED:
            OnImageDecoded();
            return 0;
        case WM_APP_STARTUP_READY:
            if (auto fn = std::move(startupContinuation_)) fn();
            return 0;
        case WM_DESTROY:
            StopAnimation();
            cache_.reset();  // 先停掉解码线程
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

}  // namespace picv
