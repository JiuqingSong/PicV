#include "main_window.h"

#include <dwmapi.h>

#include <cstdio>

#include "gdi_painter.h"
#include "timeline.h"

namespace picv {
namespace {

constexpr wchar_t kClassName[] = L"picv.MainWindow";
constexpr wchar_t kAppName[] = L"picv";

void SetCloaked(HWND hwnd, bool cloaked) {
    BOOL value = cloaked ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd, DWMWA_CLOAK, &value, sizeof(value));
}

}  // namespace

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

void MainWindow::SetDocument(std::wstring path, uint32_t width, uint32_t height,
                             std::wstring error) {
    path_ = std::move(path);
    width_ = width;
    height_ = height;
    error_ = std::move(error);
    UpdateTitle();
}

void MainWindow::SetPreview(Image preview) {
    preview_ = std::move(preview);
}

void MainWindow::SetImage(Image image) {
    image_ = std::move(image);
    if (gpuReady_) {
        renderer_.SetImage(image_ ? &image_ : nullptr);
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
    renderer_.SetImage(image_ ? &image_ : nullptr);
    if (image_) preview_ = Image{};
    RenderGpu();
    ValidateRect(hwnd_, nullptr);
    timeline::Mark(L"GPU 画面已提交");
    if (!benchLog_.empty()) {
        DwmFlush();
        timeline::Mark(L"GPU 画面已显示");
        WriteBenchLog();
        PostMessageW(hwnd_, WM_CLOSE, 0, 0);
    }
    return true;
}

void MainWindow::UpdateTitle() {
    std::wstring title;
    if (!path_.empty()) {
        size_t slash = path_.find_last_of(L"\\/");
        title = slash == std::wstring::npos ? path_ : path_.substr(slash + 1);
        if (!error_.empty()) {
            title += L" - " + error_;
        } else {
            wchar_t dims[48];
            swprintf_s(dims, L" (%u × %u)", width_, height_);
            title += dims;
        }
        title += L" - ";
    }
    title += kAppName;
    SetWindowTextW(hwnd_, title.c_str());
}

Placement MainWindow::CurrentPlacement() const {
    SIZE cs = ClientSize();
    return FitToWindow(width_, height_, float(cs.cx), float(cs.cy));
}

void MainWindow::RenderGpu() {
    if (!image_) {
        renderer_.Render(Placement{});
        return;
    }
    renderer_.Render(CurrentPlacement());
}

void MainWindow::OnPaint() {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd_, &ps);
    if (gpuReady_) {
        RenderGpu();
    } else {
        const Image* img = image_ ? &image_ : (preview_ ? &preview_ : nullptr);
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
                if (gpuReady_) {
                    renderer_.Resize();
                    RenderGpu();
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
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) {
                PostMessageW(hwnd_, WM_CLOSE, 0, 0);
                return 0;
            }
            break;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

}  // namespace picv
