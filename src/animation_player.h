#pragma once
#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

#include "image.h"

namespace picv {

// 动画播放的后台部分：在后台线程里提前解码最多 kSlots 帧（缓冲区循环复用，内存占用固定）。
// 每当队列从空变为非空时向 notifyWindow 投递 notifyMessage。主线程按时取帧显示。
class AnimationPlayer {
public:
    AnimationPlayer(std::wstring path, HWND notifyWindow, UINT notifyMessage);
    ~AnimationPlayer();
    AnimationPlayer(const AnimationPlayer&) = delete;
    AnimationPlayer& operator=(const AnimationPlayer&) = delete;

    // 主线程：换到下一帧并返回它（直到下一次 Advance 前一直有效）；还没解码好则返回 nullptr。
    const Image* Advance(uint32_t& delayMs);
    // 正在显示的帧（复制到剪贴板等用）；还没有则返回 nullptr
    const Image* Current();
    // 解码出错（第一帧就失败等），应停止播放
    bool Failed() const { return failed_; }

private:
    void Run();

    static constexpr int kSlots = 3;
    struct Slot {
        Image image;
        uint32_t delayMs = 0;
    };

    const std::wstring path_;
    const HWND notifyWindow_;
    const UINT notifyMessage_;

    std::mutex mutex_;
    std::condition_variable cv_;
    Slot slots_[kSlots];
    int head_ = 0;          // 正在显示的槽（showing_ 时），否则为下一个要显示的槽
    int count_ = 0;         // 占用的槽数（含正在显示的那一帧）
    bool showing_ = false;  // head_ 槽正在显示中，解码线程不能覆盖
    bool stop_ = false;
    std::atomic<bool> failed_{false};
    std::thread thread_;
};

}  // namespace picv
