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

const Image* AnimationPlayer::Front(uint32_t& delayMs) {
    std::lock_guard lock(mutex_);
    if (count_ == 0) return nullptr;
    delayMs = slots_[head_].delayMs;
    return &slots_[head_].image;
}

void AnimationPlayer::Pop() {
    {
        std::lock_guard lock(mutex_);
        if (count_ == 0) return;
        head_ = (head_ + 1) % kSlots;
        --count_;
    }
    cv_.notify_all();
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
        bool wasEmpty;
        {
            std::lock_guard lock(mutex_);
            wasEmpty = count_ == 0;
            ++count_;
        }
        if (wasEmpty) PostMessageW(notifyWindow_, notifyMessage_, 0, 0);
    }
}

}  // namespace picv
