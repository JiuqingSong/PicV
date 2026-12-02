using System;
using System.Diagnostics;
using System.Runtime.InteropServices;

// 外部计时：启动进程 → 屏幕上该进程窗口中心像素接近目标颜色，即视为图片已显示。
public static class Harness {
    [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc cb, IntPtr p);
    delegate bool EnumProc(IntPtr h, IntPtr p);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] static extern IntPtr GetDC(IntPtr h);
    [DllImport("gdi32.dll")] static extern uint GetPixel(IntPtr dc, int x, int y);
    [DllImport("user32.dll")] static extern bool SetProcessDpiAwarenessContext(IntPtr ctx);
    // Per-monitor aware, so screen pixels can be read on monitors with a different scale factor
    // (picv opens on the monitor under the mouse cursor).
    public static bool SetProcessDPIAware() { return SetProcessDpiAwarenessContext(new IntPtr(-4)); }
    [DllImport("user32.dll")] static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int cx, int cy, uint flags);
    static readonly IntPtr HWND_TOPMOST = new IntPtr(-1);
    const uint SWP_NOMOVE = 0x2, SWP_NOSIZE = 0x1, SWP_NOACTIVATE = 0x10;
    struct RECT { public int L, T, R, B; }

    static IntPtr FindWindowOf(int pid) {
        IntPtr found = IntPtr.Zero;
        EnumWindows((h, p) => {
            uint wp; GetWindowThreadProcessId(h, out wp);
            RECT r;
            if (wp == pid && IsWindowVisible(h) && GetWindowRect(h, out r) && r.R - r.L > 400) { found = h; return false; }
            return true;
        }, IntPtr.Zero);
        return found;
    }

    // 返回毫秒；超时返回 -1
    public static double Measure(string exe, string args, int r, int g, int b, int tol) {
        var sw = Stopwatch.StartNew();
        var proc = Process.Start(new ProcessStartInfo(exe, args) { UseShellExecute = false });
        IntPtr screen = GetDC(IntPtr.Zero);
        double result = -1;
        IntPtr raised = IntPtr.Zero;
        while (sw.ElapsedMilliseconds < 5000) {
            IntPtr h = FindWindowOf(proc.Id);
            if (h != IntPtr.Zero) {
                // While someone is using the PC, Windows' focus-stealing prevention may keep
                // the new window behind others; force it on top (same for every app tested).
                if (h != raised) { SetWindowPos(h, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE); raised = h; }
                RECT rc; GetWindowRect(h, out rc);
                uint c = GetPixel(screen, (rc.L + rc.R) / 2, (rc.T + rc.B) / 2 + 15);
                int cr = (int)(c & 0xFF), cg = (int)((c >> 8) & 0xFF), cb = (int)((c >> 16) & 0xFF);
                if (Math.Abs(cr - r) <= tol && Math.Abs(cg - g) <= tol && Math.Abs(cb - b) <= tol) {
                    result = sw.Elapsed.TotalMilliseconds; break;
                }
            }
        }
        try { proc.Kill(); proc.WaitForExit(3000); } catch { }
        return result;
    }
}
