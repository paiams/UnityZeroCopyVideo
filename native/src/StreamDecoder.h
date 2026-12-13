#pragma once

#include "FrameQueue.h"

#include <condition_variable>
#include <shared_mutex>
#include <thread>

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
}

class CudaD3D12Transfer;
class CudaVulkanTransfer;

class StreamDecoder
{
public:
    explicit StreamDecoder(size_t maxQueuedFrames = 3);
    ~StreamDecoder();

    bool Start(const uzcv_stream_config_t& config, void* sharedD3D12Device = nullptr,
        std::shared_ptr<VulkanExternalMemoryCapability> vulkanCapability = nullptr);
    bool EnqueuePacket(const uint8_t* data, size_t size, int64_t ptsUs, bool live = true);
    void DropCorruptPacket();
    bool Flush(int timeoutMs = 2000);
    void Stop();

    uzcv_backend_t GetActiveBackend() const { return activeBackend_; }
    bool IsZeroCopyActive() const { return !renderCopyFailed_.load() && zeroCopyActive_.load(); }
    BoundedFrameQueue& GetFrameQueue() { return frames_; }
    void GetStats(uzcv_stream_stats_t& stats) const;
    uzcv_stream_stats_t GetStats() const;
    int64_t LiveFrameAgeUs() const;
    void SetLiveFrameAgeLimitMs(int32_t ms) { ageLimitUs_ = int64_t{ms} * 1000; }
    bool Expired(int64_t receivedUs) const;
    void NotifyFrameRendered(bool gpu, int64_t receivedUs)
    {
        renderedInputUs_ = receivedUs;
        zeroCopyActive_ = gpu;
        ++framesRendered_;
    }
    bool IsRenderCopyDisabled() const { return renderCopyFailed_.load(); }
    void DisableRenderCopy() { renderCopyFailed_ = true; zeroCopyActive_ = false; }
    void DisableVulkanCopy(const char* message);
#if defined(__APPLE__)
    static bool TransferMetalNV12(const DecodedFrameBuffer& frame, AVFrame* destination);
#endif

private:
    struct Work
    {
        std::shared_ptr<AVPacket> packet;
        uint64_t flushId = 0;
        bool discontinuity = false;
        bool live = false;
    };

    enum class DecodeOutcome
    {
        Ok,
        BitstreamError,
        HardwareFailure
    };

    static AVPixelFormat SelectFormat(AVCodecContext* context, const AVPixelFormat* formats);
    bool OpenNextBackend();
    bool OpenBackend(uzcv_backend_t backend);
    void FreeResources();
    void StopLocked();
    void Run();
    DecodeOutcome Process(const AVPacket* packet);
    DecodeOutcome Decode(const AVPacket* packet);
    int ReceiveFrames();
    bool PublishFrame();
    bool ShouldRetryBackend() const;

    static constexpr size_t maxPackets = 60;
    static constexpr size_t maxReplayPackets = 8;
    mutable std::shared_mutex lifecycleMutex_;
    std::mutex workMutex_;
    std::condition_variable workChanged_;
    std::deque<Work> work_;
    std::thread worker_;
    bool running_ = false;
    bool waitingForKey_ = false;
    uint64_t session_ = 0;
    uint64_t flushRequested_ = 0;
    uint64_t flushCompleted_ = 0;

    const AVCodec* codec_ = nullptr;
    AVCodecContext* codecCtx_ = nullptr;
    AVBufferRef* hwDeviceCtx_ = nullptr;
    AVPixelFormat hwPixFmt_ = AV_PIX_FMT_NONE;
    bool hwFormatSelected_ = false;
    bool hwFormatRejected_ = false;
    bool hwRuntimeFailed_ = false;
    AVFrame* frame_ = nullptr;
    AVFrame* swFrame_ = nullptr;
    SwsContext* sws_ = nullptr;
    uzcv_output_format_t outputFormat_ = UZCV_FORMAT_RGBA;
#if defined(__APPLE__)
    bool metalZeroCopyEnabled_ = false;
#endif
    void* sharedD3D12Device_ = nullptr;
    bool usingSharedD3D12Device_ = false;
    std::shared_ptr<CudaD3D12Transfer> cudaTransfer_;
#ifdef UZCV_CUDA_D3D12
    std::shared_ptr<AVBufferRef> cudaDevice_;
#endif
    std::shared_ptr<VulkanExternalMemoryCapability> vulkanCapability_;
    std::shared_ptr<CudaVulkanTransfer> cudaVulkanTransfer_;
    std::atomic<bool> renderCopyFailed_{false};
    std::atomic<bool> zeroCopyActive_{false};
    uzcv_backend_t backendOrder_[4]{};
    size_t backendCount_ = 0;
    size_t backendCursor_ = 0;
    uzcv_backend_t openedBackend_ = UZCV_BACKEND_SOFTWARE;
    std::atomic<uzcv_backend_t> activeBackend_{UZCV_BACKEND_AUTO};
    std::vector<std::shared_ptr<AVPacket>> replay_;

    const size_t defaultMaxQueuedFrames_;
    BoundedFrameQueue frames_;
    std::atomic<uint64_t> producedAtStart_{0};
    std::atomic<uint64_t> droppedAtStart_{0};
    std::atomic<uint64_t> packetsReceived_{0};
    std::atomic<uint64_t> packetsDropped_{0};
    std::atomic<uint64_t> framesDecoded_{0};
    std::atomic<uint64_t> framesRendered_{0};
    std::atomic<int64_t> renderedInputUs_{0};
    std::atomic<int64_t> ageLimitUs_{0};
};
