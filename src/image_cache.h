#pragma once
#include <windows.h>

#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "decode/decoder.h"
#include "image.h"

namespace picv {

struct DecodedImage {
    std::shared_ptr<const Image> image;  // 解码失败时为空
    uint32_t width = 0;                  // 原图尺寸（已按方向转正）
    uint32_t height = 0;
    bool animated = false;  // image 为第一帧，播放时另行逐帧解码
    bool vector = false;    // 矢量图：放大时重新栅格化
    ImageFormat format = ImageFormat::Unknown;
    std::wstring error;
};

// 解码一个文件（第一帧、完整尺寸）。线程安全，调用线程需已初始化 COM。
DecodedImage DecodeImageFile(const std::wstring& path);

// 预读缓存：后台线程按优先级解码"想要"的图片，总内存不超过预算。
// 每解码完一张，向 notifyWindow 投递 notifyMessage。
class ImageCache {
public:
    ImageCache(HWND notifyWindow, UINT notifyMessage, size_t budgetBytes);
    ~ImageCache();
    ImageCache(const ImageCache&) = delete;
    ImageCache& operator=(const ImageCache&) = delete;

    // 放入已解码的图片（启动时的第一张）。
    void Put(const std::wstring& path, DecodedImage decoded);
    // 按优先级排列的想要的文件；第一个是当前图片，永远不会因超预算被淘汰。
    void SetWanted(std::vector<std::wstring> wanted);
    // 已解码完成则返回结果，否则返回空。
    std::shared_ptr<const DecodedImage> Find(const std::wstring& path);
    void Remove(const std::wstring& path);

private:
    struct Entry {
        std::shared_ptr<const DecodedImage> result;
        size_t bytes = 0;
        uint64_t lastUse = 0;
    };

    void WorkerLoop();
    bool PickJob(std::wstring& path);  // 需持有锁
    void Evict();                      // 需持有锁
    void Insert(const std::wstring& path, std::shared_ptr<const DecodedImage> result);  // 需持有锁

    const HWND notifyWindow_;
    const UINT notifyMessage_;
    const size_t budget_;

    std::mutex mutex_;
    std::condition_variable cv_;
    bool stop_ = false;
    uint64_t tick_ = 0;
    std::unordered_map<std::wstring, Entry> entries_;
    std::unordered_set<std::wstring> inFlight_;
    std::vector<std::wstring> wanted_;
    std::vector<std::thread> workers_;
};

}  // namespace picv
