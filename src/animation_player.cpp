#include "animation_player.h"

#include "decode/decoder.h"

namespace picv {

AnimationPlayer::AnimationPlayer(std::wstring path, HWND notifyWindow, UINT notifyMessage)
    : path_(std::move(path)), notifyWindow_(notifyWindow), notifyMessage_(notifyMessage) {
    thread_ = std::thread(&AnimationPlayer::Run, this);
}

AnimationPlayer::~AnimationPlayer() {
    {
        std::lock_guard lock(mutex_);
        stop_ = true;
    }
    cv_.notify_all();
    thread_.join();
}

const Image* AnimationPlayer::Advance(uint32_t& delayMs) {
    const Image* frame;
    {
        std::lock_guard lock(mutex_);
        if (count_ - (showing_ ? 1 : 0) <= 0) return nullptr;  // 没有新帧：继续显示当前帧
        if (showing_) {  // 释放正在显示的帧
            head_ = (head_ + 1) % kSlots;
            --count_;
        }
        showing_ = true;
        delayMs = slots_[head_].delayMs;
        frame = &slots_[head_].image;
    }
    cv_.notify_all();
    return frame;
}

const Image* AnimationPlayer::Current() {
    std::lock_guard lock(mutex_);
    return showing_ ? &slots_[head_].image : nullptr;
}

void AnimationPlayer::Run() {
    std::wstring error;
    std::unique_ptr<AnimationDecoder> anim;
    if (auto decoder = ImageDecoder::Open(path_, error)) anim = decoder->OpenAnimation();
    if (!anim) {
        failed_ = true;
        PostMessageW(notifyWindow_, notifyMessage_, 0, 0);
        return;
    }
    for (;;) {
        Slot* slot;
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [this] { return stop_ || count_ < kSlots; });
            if (stop_) return;
            // 写入的槽不会被主线程读取：主线程只读 head_ 开始的 count_ 个槽
            slot = &slots_[(head_ + count_) % kSlots];
        }
        if (!anim->NextFrame(slot->image, slot->delayMs, error)) {
            failed_ = true;
            PostMessageW(notifyWindow_, notifyMessage_, 0, 0);
            return;
        }
        bool hadNoNewFrame;
        {
            std::lock_guard lock(mutex_);
            hadNoNewFrame = count_ - (showing_ ? 1 : 0) == 0;
            ++count_;
        }
        if (hadNoNewFrame) PostMessageW(notifyWindow_, notifyMessage_, 0, 0);
    }
}

}  // namespace picv
