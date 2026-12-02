#include <windows.h>
#include <objbase.h>
#include <shellapi.h>

#include <condition_variable>
#include <future>
#include <mutex>
#include <string>
#include <thread>

#include "decode/decoder.h"
#include "decode/pixel_ops.h"
#include "layout.h"
#include "main_window.h"
#include "probe.h"
#include "register.h"
#include "renderer.h"
#include "timeline.h"

using namespace picv;
using Microsoft::WRL::ComPtr;

namespace {

struct Options {
    std::wstring file;
    std::wstring benchLog;     // --bench <log>：启动计时
    std::wstring navBenchLog;  // --bench-nav <log> [--bench-nav-interval <ms>]：切换图片计时
    UINT navBenchInterval = 400;
    bool registerApp = false;    // --register：登记文件关联
    bool unregisterApp = false;  // --unregister：取消文件关联
    bool quiet = false;          // --quiet：注册/注销时不显示提示
    std::wstring probeDir;  // --probe <dir> <files...>：测试解码
    std::vector<std::wstring> probeFiles;
};

Options ParseCommandLine() {
    Options opt;
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        if (arg == L"--bench" && i + 1 < argc) {
            opt.benchLog = argv[++i];
        } else if (arg == L"--bench-nav" && i + 1 < argc) {
            opt.navBenchLog = argv[++i];
        } else if (arg == L"--bench-nav-interval" && i + 1 < argc) {
            opt.navBenchInterval = UINT(_wtoi(argv[++i]));
        } else if (arg == L"--register") {
            opt.registerApp = true;
        } else if (arg == L"--unregister") {
            opt.unregisterApp = true;
        } else if (arg == L"--quiet") {
            opt.quiet = true;
        } else if (arg == L"--probe" && i + 1 < argc) {
            opt.probeDir = argv[++i];
            while (++i < argc) opt.probeFiles.push_back(argv[i]);
        } else if (opt.file.empty()) {
            opt.file = arg;
        }
    }
    LocalFree(argv);

    if (!opt.file.empty()) {
        wchar_t full[MAX_PATH * 4];
        DWORD n = GetFullPathNameW(opt.file.c_str(), ARRAYSIZE(full), full, nullptr);
        if (n > 0 && n < ARRAYSIZE(full)) opt.file = full;
    }
    return opt;
}

// 启动时第一张图的解码结果，在解码线程和主线程之间传递。
struct StartupDecode {
    std::mutex mutex;
    std::condition_variable cv;
    bool previewDone = false;  // 预览图已就绪（或无需预览）
    bool fullDone = false;
    uint32_t width = 0;
    uint32_t height = 0;
    bool animated = false;
    bool vector = false;
    ImageFormat format = ImageFormat::Unknown;
    std::wstring error;
    Image preview;
    Image full;

    void WaitPreview() {
        std::unique_lock lock(mutex);
        cv.wait(lock, [this] { return previewDone; });
    }
};

// GDI 画第一帧用的图：缩小到显示尺寸并转正（GDI 不能旋转）。不需要时返回 false。
bool MakeGdiPreview(const Image& full, const Placement& p, Image& out) {
    Image scaled;
    const Image* src = &full;
    const uint32_t w = uint32_t(full.SwapsAxes() ? p.h : p.w);
    const uint32_t h = uint32_t(full.SwapsAxes() ? p.w : p.h);
    if (w < full.width && ResizeImage(full, w, h, scaled, /*fast=*/true)) src = &scaled;
    if (src->orientation != 1) return OrientImage(*src, out);
    if (src == &scaled) {
        out = std::move(scaled);
        return true;
    }
    return false;
}

// 先按窗口大小解码一张预览图（供 GDI 尽快显示；只对能快速缩小解码的格式），再解码完整图。
void DecodeStartupImage(const std::wstring& path, std::shared_future<SIZE> clientSize,
                        StartupDecode& out) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    std::wstring error;
    auto decoder = ImageDecoder::Open(path, error);
    if (!decoder) {
        std::lock_guard lock(out.mutex);
        out.error = std::move(error);
        out.previewDone = out.fullDone = true;
    } else {
        const ImageInfo info = decoder->Info();
        {
            std::lock_guard lock(out.mutex);
            out.width = info.width;
            out.height = info.height;
            out.animated = info.animated;
            out.vector = info.vector;
            out.format = info.format;
        }
        const SIZE cs = clientSize.get();
        const Placement p = FitToWindow(info.width, info.height, float(cs.cx), float(cs.cy));
        // 缩小到一半以下时，DCT 缩放解码比完整解码快得多；否则直接完整解码再缩小
        if (p.scale <= 0.5f && decoder->HasFastScaledDecode()) {
            Image preview, oriented;
            std::wstring ignored;
            decoder->Decode(uint32_t(p.w), uint32_t(p.h), preview, ignored, /*fastResize=*/true);
            if (preview && preview.orientation != 1 && OrientImage(preview, oriented)) {
                preview = std::move(oriented);
            }
            timeline::Mark(L"预览图解码完成（后台线程）");
            std::lock_guard lock(out.mutex);
            out.preview = std::move(preview);
            out.previewDone = true;
        }
        out.cv.notify_all();

        Image full;
        bool ok = decoder->Decode(0, 0, full, error);
        timeline::Mark(L"完整解码完成（后台线程）");
        Image preview;
        bool needPreview;
        {
            std::lock_guard lock(out.mutex);
            needPreview = !out.previewDone;
        }
        if (ok && needPreview && MakeGdiPreview(full, p, preview)) {
            timeline::Mark(L"预览图生成完成（后台线程）");
        }
        std::lock_guard lock(out.mutex);
        out.full = std::move(full);
        if (preview) out.preview = std::move(preview);
        if (!ok) out.error = std::move(error);
        out.previewDone = out.fullDone = true;
    }
    out.cv.notify_all();
    CoUninitialize();
}

bool HasOtherVisibleWindows() {
    bool found = false;
    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            DWORD pid = 0;
            GetWindowThreadProcessId(hwnd, &pid);
            if (pid == GetCurrentProcessId() && IsWindowVisible(hwnd)) {
                *reinterpret_cast<bool*>(lp) = true;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&found));
    return found;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int showCommand) {
    timeline::Mark(L"进入 wWinMain");
    const Options opt = ParseCommandLine();
    if (!opt.probeDir.empty()) return RunProbe(opt.probeDir, opt.probeFiles);
    if (opt.registerApp || opt.unregisterApp) {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);  // ShellExecute 打开设置页需要
        return RegisterFileAssociations(opt.unregisterApp, opt.quiet);
    }

    // 三件事并行：GPU 设备创建（最慢，约 100 ms）、解码、窗口创建
    ComPtr<ID3D11Device> device;
    std::thread gpuThread([&] {
        device = Renderer::CreateD3DDevice();
        timeline::Mark(L"D3D11 设备已创建（后台线程）");
    });

    std::promise<SIZE> clientSize;
    StartupDecode decode;
    std::thread decodeThread;
    if (!opt.file.empty()) {
        decodeThread = std::thread(DecodeStartupImage, std::cref(opt.file),
                                   clientSize.get_future().share(), std::ref(decode));
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    MainWindow window;
    if (!window.Create(instance)) {
        clientSize.set_value({1, 1});
        if (decodeThread.joinable()) decodeThread.join();
        gpuThread.join();
        return 1;
    }
    // 以最大化方式启动时 ShowWindow 会改变尺寸，预览图会被拉伸，影响不大
    clientSize.set_value(window.ClientSize());
    window.SetBenchLog(opt.benchLog);
    window.SetNavBenchLog(opt.navBenchLog, opt.navBenchInterval);
    window.ShowCloaked(showCommand);

    // 第一阶段：GDI 显示预览图
    if (decodeThread.joinable()) {
        decode.WaitPreview();
        std::lock_guard lock(decode.mutex);
        window.SetDocument(opt.file, decode.width, decode.height, decode.error, decode.animated, decode.vector, decode.format);
        window.SetPreview(std::move(decode.preview));
        if (decode.fullDone) window.SetImage(std::move(decode.full));
    }
    window.Reveal();

    // 第二阶段：完整图 + GPU 都就绪后切换到 Direct2D。
    // 主线程不阻塞等待，立即进入消息循环，窗口从第一帧起就能响应。
    window.SetStartupContinuation([&] {
        if (decode.full) {
            window.SetDocument(opt.file, decode.width, decode.height, decode.error, decode.animated, decode.vector, decode.format);
            window.SetImage(std::move(decode.full));
        }
        if (!window.InitGpu(std::move(device))) {
            MessageBoxW(nullptr, L"无法初始化图形设备。", L"picv", MB_ICONERROR);
            PostQuitMessage(1);
            return;
        }
        window.StartBrowsing();
    });
    std::thread waiter([&] {
        if (decodeThread.joinable()) decodeThread.join();
        gpuThread.join();
        window.NotifyStartupReady();
    });

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    waiter.join();
    // "打印图片"向导等窗口在本进程中打开：等它们都关闭后再退出，否则会被一并结束
    while (HasOtherVisibleWindows()) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 200, QS_ALLINPUT);
    }
    // 没有需要保存的状态。正常返回会触发显卡驱动等 DLL 的卸载清理，
    // 进程要多停留约 2 秒；直接结束进程即可。
    TerminateProcess(GetCurrentProcess(), UINT(msg.wParam));
    return int(msg.wParam);
}
