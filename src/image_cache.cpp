#include "image_cache.h"

#include <objbase.h>

#include <algorithm>

#include "decode/decoder.h"

namespace picv {

DecodedImage DecodeImageFile(const std::wstring& path) {
    DecodedImage result;
    auto decoder = ImageDecoder::Open(path, result.error);
    if (!decoder) return result;
    result.width = decoder->Info().width;
    result.height = decoder->Info().height;
    result.animated = decoder->Info().animated;
    result.vector = decoder->Info().vector;
    result.format = decoder->Info().format;
    auto image = std::make_shared<Image>();
    if (decoder->Decode(0, 0, *image, result.error)) result.image = std::move(image);
    return result;
}

namespace {

size_t BytesOf(const DecodedImage& d) {
    return d.image ? size_t(d.image->stride) * d.image->height : 0;
}

}  // namespace

ImageCache::ImageCache(HWND notifyWindow, UINT notifyMessage, size_t budgetBytes)
    : notifyWindow_(notifyWindow), notifyMessage_(notifyMessage), budget_(budgetBytes) {}

ImageCache::~ImageCache() {
    {
        std::lock_guard lock(mutex_);
        stop_ = true;
    }
    cv_.notify_all();
    for (auto& t : workers_) t.join();
}

void ImageCache::Put(const std::wstring& path, DecodedImage decoded) {
    std::lock_guard lock(mutex_);
    Insert(path, std::make_shared<const DecodedImage>(std::move(decoded)));
}

void ImageCache::SetWanted(std::vector<std::wstring> wanted) {
    {
        std::lock_guard lock(mutex_);
        wanted_ = std::move(wanted);
        Evict();
        if (workers_.empty()) {
            // 解码线程按需创建，不占用启动时间
            const unsigned n = std::clamp(std::thread::hardware_concurrency() / 2, 1u, 4u);
            for (unsigned i = 0; i < n; ++i) workers_.emplace_back(&ImageCache::WorkerLoop, this);
        }
    }
    cv_.notify_all();
}

std::shared_ptr<const DecodedImage> ImageCache::Find(const std::wstring& path) {
    std::lock_guard lock(mutex_);
    auto it = entries_.find(path);
    if (it == entries_.end()) return nullptr;
    it->second.lastUse = ++tick_;
    return it->second.result;
}

void ImageCache::Remove(const std::wstring& path) {
    std::lock_guard lock(mutex_);
    entries_.erase(path);
}

void ImageCache::Insert(const std::wstring& path, std::shared_ptr<const DecodedImage> result) {
    Entry& e = entries_[path];
    e.bytes = BytesOf(*result);
    e.result = std::move(result);
    e.lastUse = ++tick_;
}

bool ImageCache::PickJob(std::wstring& path) {
    // 按优先级找第一张还没解码的；排在它前面的已占用内存超过预算就不再预读
    size_t used = 0;
    for (size_t i = 0; i < wanted_.size(); ++i) {
        const std::wstring& p = wanted_[i];
        if (auto it = entries_.find(p); it != entries_.end()) {
            used += it->second.bytes;
            continue;
        }
        if (inFlight_.count(p)) continue;
        if (i > 0 && used >= budget_) return false;
        path = p;
        return true;
    }
    return false;
}

void ImageCache::Evict() {
    size_t total = 0;
    for (auto& [p, e] : entries_) total += e.bytes;
    if (total <= budget_) return;

    // 先淘汰不在"想要"列表中的（最久未用的优先），再从优先级最低的往前淘汰
    std::unordered_map<std::wstring, size_t> rank;
    for (size_t i = 0; i < wanted_.size(); ++i) rank.emplace(wanted_[i], i);
    std::vector<std::pair<uint64_t, std::wstring>> unwanted;
    for (auto& [p, e] : entries_) {
        if (!rank.count(p)) unwanted.emplace_back(e.lastUse, p);
    }
    std::sort(unwanted.begin(), unwanted.end());
    for (auto& [use, p] : unwanted) {
        if (total <= budget_) return;
        total -= entries_[p].bytes;
        entries_.erase(p);
    }
    for (size_t i = wanted_.size(); i-- > 1 && total > budget_;) {
        auto it = entries_.find(wanted_[i]);
        if (it == entries_.end()) continue;
        total -= it->second.bytes;
        entries_.erase(it);
    }
}

void ImageCache::WorkerLoop() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    for (;;) {
        std::wstring path;
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [&] { return stop_ || PickJob(path); });
            if (stop_) break;
            inFlight_.insert(path);
        }
        auto result = std::make_shared<const DecodedImage>(DecodeImageFile(path));
        {
            std::lock_guard lock(mutex_);
            inFlight_.erase(path);
            if (stop_) break;
            Insert(path, std::move(result));
            Evict();
        }
        PostMessageW(notifyWindow_, notifyMessage_, 0, 0);
        cv_.notify_all();
    }
    CoUninitialize();
}

}  // namespace picv
