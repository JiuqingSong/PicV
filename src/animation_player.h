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

    // 主线程：最早解码好的一帧；没有则返回 nullptr。指针在 Pop 之前有效。
    const Image* Front(uint32_t& delayMs);
    void Pop();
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
    int head_ = 0;   // 下一个要显示的槽
    int count_ = 0;  // 已解码、待显示的帧数
    bool stop_ = false;
    std::atomic<bool> failed_{false};
    std::thread thread_;
};

}  // namespace picv
