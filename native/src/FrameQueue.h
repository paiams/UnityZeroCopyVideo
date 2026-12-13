#pragma once

#include "UzcvInternal.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <deque>
#include <limits>
#include <mutex>
#include <utility>

class BoundedFrameQueue
{
public:
    explicit BoundedFrameQueue(size_t maxQueued = 3, size_t maxPoolSize = 5)
        : maxQueued_((std::max)(size_t{1}, maxQueued)),
          maxPoolSize_((std::max)(maxPoolSize, maxQueued_ + 2))
    {
        pool_.reserve(maxPoolSize_);
    }

    void SetCapacity(size_t maxQueued)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        maxQueued = (std::max)(size_t{1}, maxQueued);
        pool_.reserve(maxQueued + 2);
        maxQueued_ = maxQueued;
        maxPoolSize_ = maxQueued_ + 2;
        while (ready_.size() > maxQueued_)
            DropOldest();
        if (pool_.size() > maxPoolSize_)
            pool_.resize(maxPoolSize_);
    }

    size_t GetCapacity() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return maxQueued_;
    }

    std::shared_ptr<DecodedFrameBuffer> AcquireWriteBuffer(int width, int height,
        uzcv_output_format_t format = UZCV_FORMAT_RGBA)
    {
        if (width <= 0 || height <= 0 || (format != UZCV_FORMAT_RGBA && format != UZCV_FORMAT_NV12))
            return nullptr;

        const bool nv12 = format == UZCV_FORMAT_NV12;
        const int uvWidth = nv12 ? width / 2 + width % 2 : 0;
        const int uvHeight = nv12 ? height / 2 + height % 2 : 0;
        const int maxStride = (std::numeric_limits<int>::max)();
        if (nv12 ? uvWidth > maxStride / 2 : width > maxStride / 4)
            return nullptr;

        const int rowBytes = nv12 ? width : width * 4;
        const int uvStride = uvWidth * 2;
        const size_t maxSize = (std::numeric_limits<size_t>::max)();
        if (static_cast<size_t>(height) > maxSize / rowBytes ||
            (nv12 && static_cast<size_t>(uvHeight) > maxSize / uvStride))
            return nullptr;

        auto frame = AcquireBuffer();
        ResetGpuFields(*frame);
        const auto size = static_cast<size_t>(rowBytes) * height;
        if (nv12)
        {
            frame->yData.resize(size);
            frame->uvData.resize(static_cast<size_t>(uvStride) * uvHeight);
        }
        else
        {
            frame->rgbaData.resize(size);
        }
        frame->width = width;
        frame->height = height;
        frame->stride = nv12 ? 0 : rowBytes;
        frame->yStride = nv12 ? rowBytes : 0;
        frame->uvStride = uvStride;
        frame->uvWidth = uvWidth;
        frame->uvHeight = uvHeight;
        frame->format = format;
        frame->colorSpace = UZCV_CS_BT709;
        frame->fullRange = 0;
        frame->ptsUs = UZCV_PTS_UNKNOWN;
        frame->frameIndex = 0;
        return frame;
    }

    std::shared_ptr<DecodedFrameBuffer> AcquireGpuFrameBuffer(int width, int height, GpuFrameType type)
    {
        if (width <= 0 || height <= 0)
            return nullptr;

        auto frame = AcquireBuffer();
        ResetGpuFields(*frame);
        frame->width = width;
        frame->height = height;
        frame->uvWidth = width / 2 + width % 2;
        frame->uvHeight = height / 2 + height % 2;
        frame->stride = frame->yStride = frame->uvStride = 0;
        frame->format = UZCV_FORMAT_NV12;
        frame->gpuFrameType = type;
        frame->colorSpace = UZCV_CS_BT709;
        frame->fullRange = 0;
        frame->ptsUs = UZCV_PTS_UNKNOWN;
        frame->frameIndex = 0;
        return frame;
    }

    void PushReady(std::shared_ptr<DecodedFrameBuffer> frame)
    {
        if (!frame)
            return;
        std::lock_guard<std::mutex> lock(mutex_);
        const int width = frame->width;
        const int height = frame->height;
        const uint32_t colorInfo = (static_cast<uint32_t>(frame->colorSpace) << 2) |
            (frame->fullRange ? 2u : 0u) | 1u;
        frame->readyAt = std::chrono::steady_clock::now();
        ready_.push_back(std::move(frame));
        lastReady_ = ready_.back()->readyAt.time_since_epoch().count();
        latestColorInfo_ = colorInfo;
        latestResolution_ = (static_cast<uint64_t>(width) << 32) | static_cast<uint32_t>(height);
        ++framesProduced_;
        if (ready_.size() > maxQueued_)
            DropOldest();
        assert(ready_.size() <= maxQueued_);
    }

    template<typename Ready>
    std::shared_ptr<DecodedFrameBuffer> TryPopReady(uint64_t& generation, Ready isReady)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // A newer, unfinished decode must not starve a completed surface.
        size_t count = ready_.size();
        while (count && !isReady(*ready_[count - 1])) --count;
        if (!count) return nullptr;

        // A camera read can deliver three frames within one 120 Hz render tick.
        // Keep a short batch in order, but skip ahead after a stall or a format change.
        const auto& oldest = *ready_.front();
        const auto& newest = *ready_.back();
        const bool burst = count == 3 && newest.readyAt - oldest.readyAt <= std::chrono::milliseconds(8);
        if (count == ready_.size() && (count == 2 || burst) &&
            std::chrono::steady_clock::now() - oldest.readyAt <= std::chrono::milliseconds(25) &&
            std::all_of(ready_.begin(), ready_.end() - 1, [&](const auto& frame) {
                return frame->width == newest.width && frame->height == newest.height &&
                    frame->colorSpace == newest.colorSpace && frame->fullRange == newest.fullRange &&
                    isReady(*frame);
            }))
            count = 1;
        while (count-- > 1) DropOldest();
        generation = generation_;
        auto frame = std::move(ready_.front());
        ready_.pop_front();
        return frame;
    }

    void RetryLatest(std::shared_ptr<DecodedFrameBuffer> frame, uint64_t generation)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (generation == generation_ && ready_.empty())
        {
            ready_.push_back(std::move(frame));
            return;
        }
        // A discontinuity can invalidate a frame already borrowed by the renderer.
        ++framesDropped_;
        RecycleLocked(std::move(frame));
    }

    void Recycle(std::shared_ptr<DecodedFrameBuffer> frame)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        RecycleLocked(std::move(frame));
    }

    void Drop(std::shared_ptr<DecodedFrameBuffer> frame)
    {
        if (frame)
            Recycle(std::move(frame));
        ++framesDropped_;
    }

    void Clear(bool resetResolution = true)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ++generation_;
        while (!ready_.empty())
        {
            RecycleLocked(std::move(ready_.front()));
            ready_.pop_front();
        }
        if (resetResolution)
        {
            latestResolution_ = 0;
            latestColorInfo_ = 0;
            lastReady_ = 0;
        }
    }

    void DiscardPending()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ++generation_;
        while (!ready_.empty()) DropOldest();
    }

    bool GetLatestResolution(int& width, int& height) const
    {
        const uint64_t resolution = latestResolution_;
        width = static_cast<int>(resolution >> 32);
        height = static_cast<int>(static_cast<uint32_t>(resolution));
        return width > 0 && height > 0;
    }

    bool GetLatestColorInfo(int& outColorSpace, int& outFullRange) const
    {
        const uint32_t colorInfo = latestColorInfo_;
        if ((colorInfo & 1u) == 0)
            return false;
        outColorSpace = static_cast<int>(colorInfo >> 2);
        outFullRange = (colorInfo & 2u) != 0;
        return true;
    }

    uint64_t GetProducedCount() const { return framesProduced_; }
    std::chrono::steady_clock::time_point LastReady() const
    {
        using Clock = std::chrono::steady_clock;
        return Clock::time_point(Clock::duration(lastReady_.load()));
    }
    uint64_t GetDroppedCount() const { return framesDropped_; }
    uint64_t GetPoolAllocCount() const { return poolAllocCount_; }

    size_t GetQueuedCount() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return ready_.size();
    }

private:
    std::shared_ptr<DecodedFrameBuffer> AcquireBuffer()
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!pool_.empty())
            {
                auto frame = std::move(pool_.back());
                pool_.pop_back();
                return frame;
            }
        }
        auto frame = std::make_shared<DecodedFrameBuffer>();
        ++poolAllocCount_;
        return frame;
    }

    static void ResetGpuFields(DecodedFrameBuffer& frame)
    {
        frame.gpuFrameOwner.reset();
        frame.vulkanFrameOwner.reset();
        frame.gpuFrameType = GpuFrameType::None;
        frame.gpuTexture = nullptr;
        frame.gpuUvTexture = nullptr;
        frame.gpuSubresourceIndex = 0;
        frame.gpuSyncFence = nullptr;
        frame.gpuSyncFenceValue = 0;
    }

    void RecycleLocked(std::shared_ptr<DecodedFrameBuffer> frame)
    {
        if (!frame)
            return;
        ResetGpuFields(*frame);
        if (frame.use_count() == 1 && pool_.size() < maxPoolSize_)
            pool_.push_back(std::move(frame));
    }

    void DropOldest()
    {
        RecycleLocked(std::move(ready_.front()));
        ready_.pop_front();
        ++framesDropped_;
    }

    size_t maxQueued_;
    size_t maxPoolSize_;
    mutable std::mutex mutex_;
    std::deque<std::shared_ptr<DecodedFrameBuffer>> ready_;
    uint64_t generation_ = 0;
    std::vector<std::shared_ptr<DecodedFrameBuffer>> pool_;
    std::atomic<uint64_t> latestResolution_{0};
    std::atomic<uint32_t> latestColorInfo_{0};
    std::atomic<uint64_t> framesProduced_{0};
    std::atomic<std::chrono::steady_clock::duration::rep> lastReady_{0};
    std::atomic<uint64_t> framesDropped_{0};
    std::atomic<uint64_t> poolAllocCount_{0};
};
