#include "main_window.h"

#include <dwmapi.h>
#include <timeapi.h>

#include <commctrl.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

#include "decode/decoder.h"
#include "decode/pixel_ops.h"
#include "encode/encoder.h"
#include "export.h"
#include "folder.h"
#include "print.h"
#include "register.h"
#include "resource.h"
#include "save_dialog.h"
#include "gdi_painter.h"
#include "shell_ops.h"
#include "timeline.h"

namespace picv {
namespace {

constexpr wchar_t kClassName[] = L"picv.MainWindow";
constexpr wchar_t kAppName[] = L"picv";
constexpr wchar_t kSettingsKey[] = L"Software\\picv";
constexpr wchar_t kPlacementValue[] = L"WindowPlacement";
constexpr wchar_t kGithubUrl[] = L"https://github.com/JiuqingSong/PicV";
#define PICV_WIDEN2(s) L##s
#define PICV_WIDEN(s) PICV_WIDEN2(s)
#define PICV_VERSION_W PICV_WIDEN(PICV_VERSION)  // PICV_VERSION 由 CMakeLists.txt 的 project(VERSION) 定义

constexpr UINT WM_APP_FOLDER_LISTED = WM_APP + 1;  // lParam: std::vector<std::wstring>*
constexpr UINT WM_APP_IMAGE_DECODED = WM_APP + 2;
constexpr UINT WM_APP_STARTUP_READY = WM_APP + 3;
constexpr UINT WM_APP_ANIM_FRAME = WM_APP + 4;  // 动画解码线程：有新帧了（或出错了）
constexpr UINT WM_APP_VECTOR_RENDERED = WM_APP + 5;  // wParam：代次；lParam：Image*
constexpr UINT WM_APP_INFO_READY = WM_APP + 6;       // wParam：代次；lParam：std::wstring*（面板文字）
constexpr UINT WM_APP_WALLPAPER_READY = WM_APP + 7;  // lParam：std::wstring*（壁纸 JPEG 路径，失败为空）
constexpr UINT WM_APP_PRINT_READY = WM_APP + 8;      // lParam：std::wstring*（要打印的文件，失败为空）
constexpr UINT WM_APP_OPEN_RESULT = WM_APP + 9;      // wParam：代次；lParam：OpenResult*（拖放打开的解码结果）
constexpr UINT WM_APP_SAVE_DONE = WM_APP + 10;       // lParam：SaveResult*

struct SaveResult {
    std::wstring path;
    bool ok = false;
    std::wstring error;
};
constexpr UINT_PTR kErrorBarTimer = 5;
constexpr UINT kErrorBarMs = 8000;  // 错误信息条自动消失的时间

struct OpenResult {
    std::wstring path;
    DecodedImage decoded;
};
constexpr UINT_PTR kNavBenchTimer = 1;
constexpr UINT_PTR kAnimTimer = 2;
constexpr UINT_PTR kVectorTimer = 3;
constexpr UINT_PTR kToastTimer = 4;
constexpr UINT kToastMs = 1500;

// WM_COMMAND 命令（与快捷键等价；测试时也可直接发送）
enum Command : WORD {
    kCmdCopy = 1001,
    kCmdWallpaper,
    kCmdUndoWallpaper,
    kCmdPrint,
    kCmdInfo,
    kCmdPrev,
    kCmdNext,
    kCmdZoomIn,
    kCmdZoomOut,
    kCmdFitActual,
    kCmdFullscreen,
    kCmdDelete,
    kCmdSaveAs,
    kCmdRegister,
    kCmdUnregister,
    kCmdRegisteredInfo,  // 子菜单中显示注册状态的灰色说明行
    kCmdFirst,
    kCmdLast,
    kCmdAbout,
};

std::wstring FileNameOf(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

std::wstring FormatFileSize(uint64_t bytes) {
    wchar_t buf[64];
    if (bytes >= (1ull << 20)) {
        swprintf_s(buf, L"%.1f MB", double(bytes) / (1 << 20));
    } else if (bytes >= 1024) {
        swprintf_s(buf, L"%.1f KB", double(bytes) / 1024);
    } else {
        swprintf_s(buf, L"%llu 字节", bytes);
    }
    return buf;
}

// 信息面板的文字（在后台线程中生成）：文件信息 + EXIF
std::wstring BuildInfoText(const std::wstring& path) {
    std::wstring text;
    auto add = [&](const std::wstring& label, const std::wstring& value) {
        if (value.empty()) return;
        if (!text.empty()) text += L'\n';
        text += label + L'\t' + value;
    };
    add(L"文件名", FileNameOf(path));
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa)) {
        add(L"文件大小", FormatFileSize((uint64_t(fa.nFileSizeHigh) << 32) | fa.nFileSizeLow));
        FILETIME local;
        SYSTEMTIME st;
        if (FileTimeToLocalFileTime(&fa.ftLastWriteTime, &local) && FileTimeToSystemTime(&local, &st)) {
            wchar_t buf[64];
            swprintf_s(buf, L"%04u-%02u-%02u %02u:%02u:%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
                       st.wSecond);
            add(L"修改时间", buf);
        }
    }
    std::wstring error;
    if (auto decoder = ImageDecoder::Open(path, error)) {
        const ImageInfo& info = decoder->Info();
        wchar_t dims[64];
        swprintf_s(dims, L"%u × %u", info.width, info.height);
        add(L"格式", std::wstring(FormatName(info.format)) + (info.animated ? L"（动画）" : L""));
        add(L"尺寸", dims);
        const std::vector<MetaField> fields = decoder->Metadata();
        if (!fields.empty()) text += L'\n';  // 空一行再列 EXIF
        for (const auto& f : fields) add(f.label, f.value);
    } else {
        add(L"错误", error);
    }
    return text;
}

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
// 预读内存上限：1 GB 与物理内存的 1/4 取较小者（至少 256 MB），内存小的机器不会被占满
size_t CacheBudget() {
    MEMORYSTATUSEX ms{sizeof(ms)};
    const uint64_t total = GlobalMemoryStatusEx(&ms) ? ms.ullTotalPhys : (uint64_t(4) << 30);
    return size_t(std::clamp<uint64_t>(total / 4, uint64_t(256) << 20, uint64_t(1) << 30));
}
constexpr ULONGLONG kTouchpadCooldownMs = 250;          // 触摸板切换一张后的冷却时间
constexpr ULONGLONG kWheelResetMs = 500;                // 超过这个间隔，累计的滚动量清零
constexpr int kNavBenchSteps = 15;

void SetCloaked(HWND hwnd, bool cloaked) {
    BOOL value = cloaked ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd, DWMWA_CLOAK, &value, sizeof(value));
}

void LogPlacementError(const wchar_t* operation, DWORD error) {
    wchar_t text[160];
    swprintf_s(text, L"picv: %s failed (error %lu).\n", operation, error);
    OutputDebugStringW(text);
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
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_APP));
    wc.hIconSm = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON,
                                               GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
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
    RestoreWindowPlacement();
    DragAcceptFiles(hwnd_, TRUE);  // 拖放打开文件
    timeline::Mark(L"窗口已创建");
    return true;
}

void MainWindow::RestoreWindowPlacement() {
    WINDOWPLACEMENT placement{};
    DWORD size = sizeof(placement);
    const LSTATUS status = RegGetValueW(HKEY_CURRENT_USER, kSettingsKey, kPlacementValue,
                                        RRF_RT_REG_BINARY, nullptr, &placement, &size);
    if (status == ERROR_FILE_NOT_FOUND) return;
    if (status != ERROR_SUCCESS) {
        LogPlacementError(L"Read window placement", status);
        return;
    }
    const RECT& r = placement.rcNormalPosition;
    const int64_t width = int64_t(r.right) - r.left;
    const int64_t height = int64_t(r.bottom) - r.top;
    if (size != sizeof(placement) || placement.length != sizeof(placement) ||
        width <= 0 || height <= 0 || width > INT_MAX || height > INT_MAX ||
        (placement.showCmd != SW_SHOWNORMAL && placement.showCmd != SW_SHOWMAXIMIZED)) {
        LogPlacementError(L"Validate window placement", ERROR_INVALID_DATA);
        return;
    }
    const bool maximized = placement.showCmd == SW_SHOWMAXIMIZED;
    placement.flags = 0;
    placement.ptMinPosition = {-1, -1};
    placement.ptMaxPosition = {-1, -1};
    // Keep startup hidden; SetWindowPlacement also brings off-screen windows back onto a monitor.
    placement.showCmd = SW_HIDE;
    if (!SetWindowPlacement(hwnd_, &placement)) {
        LogPlacementError(L"Restore window placement", GetLastError());
        return;
    }
    restoreMaximized_ = maximized;
}

void MainWindow::SaveWindowPlacement() {
    if (!benchLog_.empty() || !navBenchLog_.empty()) return;
    WINDOWPLACEMENT placement{sizeof(placement)};
    if (fullscreen_) {
        placement = savedPlacement_;
    } else if (!GetWindowPlacement(hwnd_, &placement)) {
        LogPlacementError(L"Get window placement", GetLastError());
        return;
    }
    const bool maximized = placement.showCmd == SW_SHOWMAXIMIZED ||
        ((placement.showCmd == SW_SHOWMINIMIZED || placement.showCmd == SW_MINIMIZE ||
          placement.showCmd == SW_SHOWMINNOACTIVE) && (placement.flags & WPF_RESTORETOMAXIMIZED));
    placement.showCmd = maximized ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL;
    placement.flags = 0;
    const LSTATUS status = RegSetKeyValueW(HKEY_CURRENT_USER, kSettingsKey, kPlacementValue,
                                          REG_BINARY, &placement, sizeof(placement));
    if (status != ERROR_SUCCESS) LogPlacementError(L"Save window placement", status);
}

SIZE MainWindow::ClientSize() const {
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    return {rc.right - rc.left, rc.bottom - rc.top};
}

// ---------------------------------------------------------------------------
// 启动

void MainWindow::SetDocument(std::wstring path, uint32_t width, uint32_t height,
                             std::wstring error, bool animated, bool vector, ImageFormat format) {
    path_ = std::move(path);
    shownWidth_ = width;
    shownHeight_ = height;
    error_ = std::move(error);
    animated_ = animated;
    vector_ = vector;
    format_ = format;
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
    ShowWindow(hwnd_, restoreMaximized_ ? SW_SHOWMAXIMIZED : showCommand);
    // STARTUPINFO can override the first ShowWindow command.
    if (restoreMaximized_ && !IsZoomed(hwnd_) && !IsIconic(hwnd_)) ShowWindow(hwnd_, SW_SHOWMAXIMIZED);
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
    if (benchLog_.empty() && !error_.empty() && !path_.empty()) {
        ShowErrorBar(L"无法打开“" + FileNameOf(path_) + L"”：" + error_);
    }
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
    cache_ = std::make_unique<ImageCache>(hwnd_, WM_APP_IMAGE_DECODED, CacheBudget());
    ListFolderAsync(path_);
}

void MainWindow::ListFolderAsync(const std::wstring& path) {
    // 目录可能很大或在网络上，放到后台线程枚举
    std::thread([hwnd = hwnd_, path] {
        auto files = std::make_unique<std::vector<std::wstring>>(ListImagesInFolder(path));
        if (PostMessageW(hwnd, WM_APP_FOLDER_LISTED, 0, reinterpret_cast<LPARAM>(files.get()))) {
            files.release();
        }
    }).detach();
}

void MainWindow::OpenDroppedFile(const std::wstring& path) {
    const DWORD attr = GetFileAttributesW(path.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) {
        ShowErrorBar(L"找不到文件“" + FileNameOf(path) + L"”");
        return;
    }
    if (attr & FILE_ATTRIBUTE_DIRECTORY) {
        ShowErrorBar(L"“" + FileNameOf(path) + L"”是文件夹，请拖入图片文件");
        return;
    }
    const uint32_t generation = ++openGeneration_;
    std::thread([hwnd = hwnd_, path, generation] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        auto result = std::make_unique<OpenResult>(OpenResult{path, DecodeImageFile(path)});
        if (PostMessageW(hwnd, WM_APP_OPEN_RESULT, generation, reinterpret_cast<LPARAM>(result.get()))) {
            result.release();
        }
        CoUninitialize();
    }).detach();
}

void MainWindow::OnOpenResult(const std::wstring& path, DecodedImage decoded) {
    if (!decoded.image) {  // 打不开：保留当前图片，只提示
        ShowErrorBar(L"无法打开“" + FileNameOf(path) + L"”：" +
                     (decoded.error.empty() ? std::wstring(L"未知错误") : decoded.error));
        return;
    }
    if (!gpuReady_) return;
    // 切换到新文件，并开始浏览它所在的目录
    if (!cache_) cache_ = std::make_unique<ImageCache>(hwnd_, WM_APP_IMAGE_DECODED, CacheBudget());
    files_ = {path};
    index_ = 0;
    direction_ = 1;
    path_ = path;
    cache_->Put(path, decoded);
    Display(decoded);
    UpdateWanted();
    ListFolderAsync(path);
}

void MainWindow::ShowErrorBar(const std::wstring& text) {
    renderer_.SetErrorBar(text);
    if (gpuReady_) RenderGpu();
    SetTimer(hwnd_, kErrorBarTimer, kErrorBarMs, nullptr);
}

void MainWindow::HideErrorBar() {
    if (!renderer_.HasErrorBar()) return;
    KillTimer(hwnd_, kErrorBarTimer);
    renderer_.SetErrorBar(L"");
    if (gpuReady_) RenderGpu();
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
        current.format = format_;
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

void MainWindow::GoTo(size_t index, int direction) {
    if (files_.empty()) return;
    index = std::min(index, files_.size() - 1);
    if (index == index_) return;
    index_ = index;
    direction_ = direction;  // 预读方向：跳到第一张后往后看，跳到最后一张后往前看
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
    format_ = decoded.format;
    ++vectorGeneration_;  // 丢弃上一张图尚未完成的重新栅格化
    fitMode_ = true;      // 每张图都从"适合窗口"开始
    dragging_ = false;
    error_ = decoded.error;
    renderer_.SetImage(shown_);
    RenderGpu();
    UpdateTitle();
    if (error_.empty()) {
        HideErrorBar();
    } else {
        ShowErrorBar(L"无法打开“" + FileNameOf(path_) + L"”：" + error_);
    }
    StartAnimation();
    if (infoVisible_) RequestInfo();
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
        ++infoGeneration_;
        renderer_.SetInfoText(L"");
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
    const Image* frame = player_->Advance(delay);
    if (!frame) return;  // 还没解码好：解码线程会投递 WM_APP_ANIM_FRAME
    renderer_.SetAnimationFrame(*frame);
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
    ZoomTo(s1, anchor);
}

void MainWindow::ZoomTo(float scale, POINT anchor) {
    const Placement cur = CurrentPlacement();
    if (cur.w <= 0) return;
    // 让 anchor 下的那一点在缩放前后保持不动
    const float k = scale / cur.scale;
    panX_ = anchor.x - (anchor.x - cur.x) * k;
    panY_ = anchor.y - (anchor.y - cur.y) * k;
    zoom_ = scale;
    fitMode_ = false;
    ClampPan();
    RenderGpu();
    UpdateTitle();
    ScheduleVectorRender();
}

void MainWindow::ToggleFitActualSize(POINT anchor) {
    if (!shown_ || !gpuReady_) return;
    if (fitMode_) {
        if (CurrentPlacement().scale != 1.f) ZoomTo(1.f, anchor);  // 小图"适合窗口"本来就是 100%
    } else {
        fitMode_ = true;
        dragging_ = false;
        RenderGpu();
        UpdateTitle();
    }
}

void MainWindow::ShowContextMenu(POINT screenPt) {
    // 菜单项文字中 \t 后面是快捷键（右对齐显示）
    auto state = [](bool enabled, bool checked = false) {
        return UINT(MF_STRING | (enabled ? MF_ENABLED : MF_GRAYED) | (checked ? MF_CHECKED : MF_UNCHECKED));
    };
    const bool hasImage = shown_ && !loading_ && !path_.empty();
    const bool canPrev = !files_.empty() && index_ > 0;
    const bool canNext = !files_.empty() && index_ + 1 < files_.size();
    const float scale = CurrentPlacement().scale;
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, state(canPrev), kCmdPrev, L"上一张\t← / PageUp / 滚轮上");
    AppendMenuW(menu, state(canNext), kCmdNext, L"下一张\t→ / PageDown / 滚轮下");
    AppendMenuW(menu, state(canPrev), kCmdFirst, L"第一张\tHome");
    AppendMenuW(menu, state(canNext), kCmdLast, L"最后一张\tEnd");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, state(hasImage && scale < kZoomSteps[std::size(kZoomSteps) - 1]), kCmdZoomIn,
                L"放大\t+ / Ctrl+滚轮上");
    AppendMenuW(menu, state(hasImage && scale > kZoomSteps[0]), kCmdZoomOut, L"缩小\t- / Ctrl+滚轮下");
    AppendMenuW(menu, state(hasImage && !(fitMode_ && scale == 1.f)), kCmdFitActual,
                fitMode_ ? L"原始大小 (100%)\t* / 鼠标中键" : L"适合窗口\t* / 鼠标中键");
    AppendMenuW(menu, state(true, fullscreen_), kCmdFullscreen, L"全屏\tF");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, state(hasImage), kCmdCopy, L"复制\tCtrl+C");
    AppendMenuW(menu, state(hasImage), kCmdSaveAs, L"另存为…\tCtrl+S");
    AppendMenuW(menu, state(hasImage), kCmdPrint, L"打印…\tCtrl+P");
    AppendMenuW(menu, state(!path_.empty(), infoVisible_), kCmdInfo, L"图片信息\tI");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, state(hasImage), kCmdWallpaper, L"设为桌面");
    AppendMenuW(menu, state(wallpaper_.CanUndo()), kCmdUndoWallpaper, L"撤消设为桌面");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, state(!files_.empty()), kCmdDelete, L"删除（移到回收站）\tDelete");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    // 文件关联：显示当前注册状态，可注册（或更新为当前位置）/ 取消注册
    HMENU assoc = CreatePopupMenu();
    const std::wstring registered = RegisteredExePath();
    wchar_t self[MAX_PATH * 4];
    GetModuleFileNameW(nullptr, self, ARRAYSIZE(self));
    std::wstring status;
    if (registered.empty()) {
        status = L"当前：未注册";
    } else if (_wcsicmp(registered.c_str(), self) == 0) {
        status = L"当前：已注册（" + registered + L"）";
    } else {
        status = L"当前：已注册的是另一个位置（" + registered + L"）";
    }
    AppendMenuW(assoc, MF_STRING | MF_GRAYED, kCmdRegisteredInfo, status.c_str());
    AppendMenuW(assoc, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(assoc, state(true), kCmdRegister,
                registered.empty() || _wcsicmp(registered.c_str(), self) == 0
                    ? L"注册为默认看图程序…"
                    : L"改为注册当前这个 picv…");
    AppendMenuW(assoc, state(!registered.empty()), kCmdUnregister, L"取消注册");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(assoc), L"文件关联");
    AppendMenuW(menu, state(true), kCmdAbout, L"关于");
    // 用键盘菜单键打开时（坐标为 -1,-1）显示在窗口中心
    if (screenPt.x == -1 && screenPt.y == -1) {
        const SIZE cs = ClientSize();
        screenPt = {cs.cx / 2, cs.cy / 2};
        ClientToScreen(hwnd_, &screenPt);
    }
    const UINT cmd = UINT(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPt.x, screenPt.y, 0, hwnd_,
                                         nullptr));
    DestroyMenu(menu);
    if (cmd) PostMessageW(hwnd_, WM_COMMAND, cmd, 0);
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

// ---------------------------------------------------------------------------
// 信息面板、提示、复制、壁纸、打印

void MainWindow::ToggleInfo() {
    infoVisible_ = !infoVisible_;
    if (infoVisible_) {
        RequestInfo();
    } else {
        ++infoGeneration_;  // 丢弃还在路上的结果
        renderer_.SetInfoText(L"");
        RenderGpu();
    }
}

void MainWindow::RequestInfo() {
    if (path_.empty()) return;
    const uint32_t generation = ++infoGeneration_;
    // 读文件、解析 EXIF 放到后台线程
    std::thread([hwnd = hwnd_, path = path_, generation] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);  // TIFF 等经由 WIC
        auto text = std::make_unique<std::wstring>(BuildInfoText(path));
        if (PostMessageW(hwnd, WM_APP_INFO_READY, generation, reinterpret_cast<LPARAM>(text.get()))) {
            text.release();
        }
        CoUninitialize();
    }).detach();
}

void MainWindow::ShowToast(const std::wstring& text) {
    renderer_.SetToast(text);
    if (gpuReady_) RenderGpu();
    SetTimer(hwnd_, kToastTimer, kToastMs, nullptr);
}

std::shared_ptr<const Image> MainWindow::CurrentFrameImage() {
    // 动画播放中取当前帧（复制一份：解码线程会复用它的缓冲区）
    if (player_) {
        if (const Image* f = player_->Current()) {
            auto copy = std::make_shared<Image>();
            if (AllocateImage(*copy, f->width, f->height)) {
                for (uint32_t y = 0; y < f->height; ++y) std::memcpy(copy->Row(y), f->Row(y), size_t(f->width) * 4);
                copy->hasAlpha = f->hasAlpha;
                copy->orientation = f->orientation;
                return copy;
            }
        }
    }
    return shown_;
}

void MainWindow::CopyToClipboard() {
    if (loading_ || path_.empty()) return;
    if (clipboard_.Copy(hwnd_, CurrentFrameImage(), path_)) ShowToast(L"已复制到剪贴板");
}

void MainWindow::SetAsWallpaper() {
    if (loading_) return;
    std::shared_ptr<const Image> image = CurrentFrameImage();
    if (!image) return;
    ShowToast(L"正在设为桌面…");
    // 转正并编码为 JPEG（系统壁纸不支持 WebP/AVIF 等，也不一定按 EXIF 方向转正）
    std::thread([hwnd = hwnd_, image] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const std::wstring path =
            AppDataDir(L"wallpaper") + L"\\wallpaper_" + std::to_wstring(GetTickCount64()) + L".jpg";
        auto oriented = OrientedCopy(image);
        auto result = oriented && SaveImage(oriented, ExportFormat::Jpeg, 0.95f, path)
                          ? std::make_unique<std::wstring>(path)
                          : nullptr;
        if (PostMessageW(hwnd, WM_APP_WALLPAPER_READY, 0, reinterpret_cast<LPARAM>(result.get()))) result.release();
        CoUninitialize();
    }).detach();
}

void MainWindow::UndoWallpaper() {
    std::wstring error;
    ShowToast(wallpaper_.Undo(error) ? L"已撤消桌面设置" : error);
}

void MainWindow::PrintCurrent() {
    if (loading_ || path_.empty() || !shown_) return;
    // "打印图片"向导只认系统能解码的格式；其他格式或需要转正的 JPEG 先导出成临时文件
    const bool direct = format_ == ImageFormat::Png || format_ == ImageFormat::Bmp || format_ == ImageFormat::Gif ||
                        format_ == ImageFormat::Tiff || (format_ == ImageFormat::Jpeg && shown_->orientation == 1);
    if (direct) {
        if (!ShowPrintWizard(path_)) ShowToast(L"无法打开打印向导");
        return;
    }
    ShowToast(L"正在准备打印…");
    std::wstring stem = FileNameOf(path_);
    stem = stem.substr(0, stem.find_last_of(L'.'));
    std::thread([hwnd = hwnd_, image = shown_, stem] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        wchar_t temp[MAX_PATH];
        GetTempPathW(MAX_PATH, temp);
        const std::wstring dir = std::wstring(temp) + L"picv-print";
        CreateDirectoryW(dir.c_str(), nullptr);
        const bool png = image->hasAlpha;
        const std::wstring path = dir + L"\\" + stem + (png ? L".png" : L".jpg");
        auto oriented = OrientedCopy(image);
        auto result = oriented && SaveImage(oriented, png ? ExportFormat::Png : ExportFormat::Jpeg, 0.95f, path)
                          ? std::make_unique<std::wstring>(path)
                          : nullptr;
        if (PostMessageW(hwnd, WM_APP_PRINT_READY, 0, reinterpret_cast<LPARAM>(result.get()))) result.release();
        CoUninitialize();
    }).detach();
}

void MainWindow::ShowAbout() {
    // 生成日期取 exe 文件头中链接器写入的时间戳：每次链接都会更新，不依赖哪个源文件被重新编译
    const auto* base = reinterpret_cast<const BYTE*>(GetModuleHandleW(nullptr));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    // 秒数（自 1970-01-01 UTC）→ FILETIME（100 ns，自 1601-01-01）→ 本地日期
    const ULONGLONG ticks = (ULONGLONG(nt->FileHeader.TimeDateStamp) + 11644473600ULL) * 10000000ULL;
    FILETIME utc{DWORD(ticks), DWORD(ticks >> 32)}, local;
    SYSTEMTIME st{};
    FileTimeToLocalFileTime(&utc, &local);
    FileTimeToSystemTime(&local, &st);
    wchar_t content[256];
    swprintf_s(content, L"版本：%s\n生成日期：%04u-%02u-%02u\nGitHub：<a href=\"%s\">%s</a>", PICV_VERSION_W,
               st.wYear, st.wMonth, st.wDay, kGithubUrl, kGithubUrl);

    TASKDIALOGCONFIG config{sizeof(config)};
    config.hwndParent = hwnd_;
    config.hInstance = GetModuleHandleW(nullptr);
    config.dwFlags = TDF_ENABLE_HYPERLINKS | TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    config.dwCommonButtons = TDCBF_OK_BUTTON;
    config.pszWindowTitle = L"关于 PicV";
    config.pszMainIcon = MAKEINTRESOURCEW(IDI_APP);
    config.pszMainInstruction = L"PicV";
    config.pszContent = content;
    config.pfCallback = [](HWND, UINT msg, WPARAM, LPARAM lp, LONG_PTR) -> HRESULT {
        if (msg == TDN_HYPERLINK_CLICKED) {
            ShellExecuteW(nullptr, L"open", reinterpret_cast<const wchar_t*>(lp), nullptr, nullptr, SW_SHOWNORMAL);
        }
        return S_OK;
    };
    TaskDialogIndirect(&config, nullptr, nullptr, nullptr);
}

void MainWindow::SaveAs() {
    if (loading_ || path_.empty() || !shown_) return;
    SaveDialogInput input;
    input.sourcePath = path_;
    input.sourceFormat = format_;
    input.width = shownWidth_;
    input.height = shownHeight_;
    input.hasAlpha = shown_->hasAlpha;
    SaveRequest request;
    if (!ShowSaveDialog(hwnd_, input, request)) return;

    ShowToast(L"正在保存…");
    // 缩放、编码（AVIF 大图要几秒）放到后台线程
    std::thread([hwnd = hwnd_, request, image = CurrentFrameImage(), source = path_, vector = vector_] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        auto result = std::make_unique<SaveResult>();
        result->path = request.path;
        std::unique_ptr<ImageDecoder> decoder;
        if (vector || request.keepExif) decoder = ImageDecoder::Open(source, result->error);

        Image rendered;
        std::shared_ptr<const Image> pixels;
        if (vector && decoder && decoder->RenderVector(request.width, request.height, rendered, result->error)) {
            pixels = std::make_shared<const Image>(std::move(rendered));  // SVG：按目标尺寸重新栅格化
        } else if (auto oriented = OrientedCopy(image)) {
            if (oriented->width == request.width && oriented->height == request.height) {
                pixels = oriented;
            } else {
                auto resized = std::make_shared<Image>();
                if (ResizeImage(*oriented, request.width, request.height, *resized)) pixels = resized;
            }
        }
        if (!pixels) {
            result->error = L"内存不足";
        } else {
            EncodeOptions options;
            options.format = request.format;
            options.quality = request.quality;
            options.pngLevel = request.pngLevel;
            options.lossless = request.lossless;
            if (request.keepExif && decoder) {
                options.exif = decoder->RawExif();
                ResetExifOrientation(options.exif);  // 像素已转正
            }
            result->error.clear();
            result->ok = EncodeToFile(*pixels, options, request.path, result->error);
        }
        if (PostMessageW(hwnd, WM_APP_SAVE_DONE, 0, reinterpret_cast<LPARAM>(result.get()))) result.release();
        CoUninitialize();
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
            if (renderer_.HasErrorBar() && GET_Y_LPARAM(lp) < renderer_.ErrorBarHeight()) {  // 点信息条：关闭
                HideErrorBar();
                return 0;
            }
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
        case WM_MBUTTONDOWN:  // 中键：以鼠标位置为中心在"适合窗口"和 100% 之间切换
            ToggleFitActualSize(POINT{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
            return 0;
        case WM_CONTEXTMENU:
            ShowContextMenu(POINT{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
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
        case WM_COMMAND:
            // 别的线程/进程同步发来的命令：处理期间不能调用进程外的 COM（如壁纸设置），改为投递给自己再处理
            if ((InSendMessageEx(nullptr) & (ISMEX_SEND | ISMEX_REPLIED)) == ISMEX_SEND) {
                PostMessageW(hwnd_, WM_COMMAND, wp, lp);
                return 0;
            }
            switch (LOWORD(wp)) {
                case kCmdCopy: CopyToClipboard(); return 0;
                case kCmdWallpaper: SetAsWallpaper(); return 0;
                case kCmdUndoWallpaper: UndoWallpaper(); return 0;
                case kCmdPrint: PrintCurrent(); return 0;
                case kCmdInfo: ToggleInfo(); return 0;
                case kCmdPrev: Navigate(-1); return 0;
                case kCmdNext: Navigate(1); return 0;
                case kCmdFirst: GoTo(0, 1); return 0;
                case kCmdLast: GoTo(files_.empty() ? 0 : files_.size() - 1, -1); return 0;
                case kCmdFullscreen: ToggleFullscreen(); return 0;
                case kCmdDelete: DeleteCurrent(); return 0;
                case kCmdSaveAs: SaveAs(); return 0;
                case kCmdRegister: RegisterFileAssociations(false, hwnd_); return 0;
                case kCmdUnregister: RegisterFileAssociations(true, hwnd_); return 0;
                case kCmdAbout: ShowAbout(); return 0;
                case kCmdZoomIn:
                case kCmdZoomOut:
                case kCmdFitActual: {
                    const SIZE cs = ClientSize();
                    const POINT center{cs.cx / 2, cs.cy / 2};
                    if (LOWORD(wp) == kCmdFitActual) {
                        ToggleFitActualSize(center);
                    } else {
                        ZoomStep(LOWORD(wp) == kCmdZoomIn ? 1 : -1, center);
                    }
                    return 0;
                }
            }
            break;
        case WM_KEYDOWN: {
            const bool ctrl = GetKeyState(VK_CONTROL) < 0;
            const bool shift = GetKeyState(VK_SHIFT) < 0;
            if (ctrl) {
                switch (wp) {
                    case 'C': CopyToClipboard(); return 0;
                    case 'P': PrintCurrent(); return 0;
                    case 'S': SaveAs(); return 0;
                }
                break;
            }
            if (wp == 'I') {
                ToggleInfo();
                return 0;
            }
            if (wp == VK_MULTIPLY || (wp == '8' && shift)) {  // 小键盘 * 或 Shift+8
                const SIZE cs = ClientSize();
                ToggleFitActualSize(POINT{cs.cx / 2, cs.cy / 2});
                return 0;
            }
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
                case VK_HOME:
                    GoTo(0, 1);
                    return 0;
                case VK_END:
                    GoTo(files_.empty() ? 0 : files_.size() - 1, -1);
                    return 0;
                case VK_DELETE:
                    DeleteCurrent();
                    return 0;
            }
            break;
        }
        case WM_TIMER:
            if (wp == kNavBenchTimer) NavBenchStep();
            if (wp == kToastTimer) {
                KillTimer(hwnd_, kToastTimer);
                renderer_.SetToast(L"");
                RenderGpu();
            }
            if (wp == kErrorBarTimer) HideErrorBar();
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
        case WM_APP_INFO_READY: {
            std::unique_ptr<std::wstring> text(reinterpret_cast<std::wstring*>(lp));
            if (UINT(wp) == infoGeneration_ && infoVisible_) {
                renderer_.SetInfoText(std::move(*text));
                RenderGpu();
            }
            return 0;
        }
        case WM_APP_WALLPAPER_READY: {
            std::unique_ptr<std::wstring> path(reinterpret_cast<std::wstring*>(lp));
            std::wstring error;
            if (!path) {
                ShowToast(L"无法生成壁纸图片");
            } else if (wallpaper_.Set(*path, error)) {
                ShowToast(L"已设为桌面（Ctrl+Shift+W 撤消）");
            } else {
                ShowToast(error);
            }
            return 0;
        }
        case WM_APP_PRINT_READY: {
            std::unique_ptr<std::wstring> path(reinterpret_cast<std::wstring*>(lp));
            if (!path || !ShowPrintWizard(*path)) {
                ShowToast(L"无法打开打印向导");
            } else {
                renderer_.SetToast(L"");
                RenderGpu();
            }
            return 0;
        }
        case WM_DROPFILES: {  // 拖放打开：只取第一个文件
            HDROP drop = reinterpret_cast<HDROP>(wp);
            if (DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0) > 0) {
                const UINT len = DragQueryFileW(drop, 0, nullptr, 0);
                std::wstring path(len, L'\0');
                DragQueryFileW(drop, 0, path.data(), len + 1);
                OpenDroppedFile(path);
            }
            DragFinish(drop);
            return 0;
        }
        case WM_COPYDATA: {  // 测试用：另一个进程发来文件路径，走与拖放相同的打开流程
            const auto* cds = reinterpret_cast<const COPYDATASTRUCT*>(lp);
            if (cds && cds->dwData == 0x4E45504F /* 'OPEN' */ && cds->cbData >= sizeof(wchar_t)) {
                std::wstring path(static_cast<const wchar_t*>(cds->lpData), cds->cbData / sizeof(wchar_t));
                while (!path.empty() && path.back() == L'\0') path.pop_back();
                PostMessageW(hwnd_, WM_NULL, 0, 0);
                OpenDroppedFile(path);
                return TRUE;
            }
            break;
        }
        case WM_APP_SAVE_DONE: {
            std::unique_ptr<SaveResult> result(reinterpret_cast<SaveResult*>(lp));
            if (!result->ok) {
                ShowErrorBar(L"保存失败：" + result->error);
                return 0;
            }
            ShowToast(L"已保存“" + FileNameOf(result->path) + L"”");
            if (_wcsicmp(result->path.c_str(), path_.c_str()) == 0 && cache_ && !files_.empty()) {
                cache_->Remove(path_);  // 覆盖了正在查看的图片：重新读取
                ShowCurrent();
            }
            // 保存到当前文件夹时刷新列表，新文件可以直接浏览到
            if (!path_.empty() && cache_ &&
                _wcsicmp(result->path.substr(0, result->path.find_last_of(L"\\/")).c_str(),
                         path_.substr(0, path_.find_last_of(L"\\/")).c_str()) == 0) {
                ListFolderAsync(path_);
            }
            return 0;
        }
        case WM_APP_OPEN_RESULT: {
            std::unique_ptr<OpenResult> result(reinterpret_cast<OpenResult*>(lp));
            if (UINT(wp) == openGeneration_) OnOpenResult(result->path, std::move(result->decoded));
            return 0;
        }
        // 剪贴板延迟渲染
        case WM_RENDERFORMAT:
            clipboard_.RenderFormat(UINT(wp));
            return 0;
        case WM_RENDERALLFORMATS:
            clipboard_.RenderAllFormats(hwnd_);
            return 0;
        case WM_DESTROYCLIPBOARD:
            clipboard_.Release();
            return 0;
        case WM_CLOSE:
            SaveWindowPlacement();
            break;
        case WM_DESTROY:
            StopAnimation();
            cache_.reset();  // 先停掉解码线程
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

}  // namespace picv
