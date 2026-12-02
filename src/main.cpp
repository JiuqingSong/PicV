#include <windows.h>
#include <objbase.h>
#include <shellapi.h>

#include <condition_variable>
#include <future>
#include <mutex>
#include <string>
#include <thread>

#include "decode_wic.h"
#include "layout.h"
#include "main_window.h"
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
    std::wstring error;
    Image preview;
    Image full;

    void WaitPreview() {
        std::unique_lock lock(mutex);
        cv.wait(lock, [this] { return previewDone; });
    }
};

// 先按窗口大小解码一张预览图（供 GDI 尽快显示），再解码完整图。
void DecodeStartupImage(const std::wstring& path, std::shared_future<SIZE> clientSize,
                        StartupDecode& out) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    WicImageFile file;
    std::wstring error;
    if (!file.Open(path, error)) {
        std::lock_guard lock(out.mutex);
        out.error = std::move(error);
        out.previewDone = out.fullDone = true;
    } else {
        {
            std::lock_guard lock(out.mutex);
            out.width = file.Width();
            out.height = file.Height();
        }
        const SIZE cs = clientSize.get();
        const Placement p = FitToWindow(file.Width(), file.Height(), float(cs.cx), float(cs.cy));
        if (p.scale < 1.f) {
            Image preview;
            std::wstring ignored;
            file.DecodeScaled(uint32_t(p.w), uint32_t(p.h), preview, ignored);
            timeline::Mark(L"预览图解码完成（后台线程）");
            std::lock_guard lock(out.mutex);
            out.preview = std::move(preview);
            out.previewDone = true;
        }
        out.cv.notify_all();

        Image full;
        bool ok = file.Decode(kMaxTextureDim, full, error);
        timeline::Mark(L"完整解码完成（后台线程）");
        std::lock_guard lock(out.mutex);
        out.full = std::move(full);
        if (!ok) out.error = std::move(error);
        out.previewDone = out.fullDone = true;
    }
    out.cv.notify_all();
    CoUninitialize();
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int showCommand) {
    timeline::Mark(L"进入 wWinMain");
    const Options opt = ParseCommandLine();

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
        window.SetDocument(opt.file, decode.width, decode.height, decode.error);
        window.SetPreview(std::move(decode.preview));
        if (decode.fullDone) window.SetImage(std::move(decode.full));
    }
    window.Reveal();

    // 第二阶段：完整图 + GPU 都就绪后切换到 Direct2D。
    // 主线程不阻塞等待，立即进入消息循环，窗口从第一帧起就能响应。
    window.SetStartupContinuation([&] {
        if (decode.full) {
            window.SetDocument(opt.file, decode.width, decode.height, decode.error);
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
    // 没有需要保存的状态。正常返回会触发显卡驱动等 DLL 的卸载清理，
    // 进程要多停留约 2 秒；直接结束进程即可。
    TerminateProcess(GetCurrentProcess(), UINT(msg.wParam));
    return int(msg.wParam);
}
