#pragma once

#include "uzcv_api.h"

#include <array>
#include <chrono>
#include <memory>
#include <mutex>
#include <vector>

enum uzcv_color_space_t {
    UZCV_CS_BT709 = 0,
    UZCV_CS_BT601 = 1,
    UZCV_CS_BT2020 = 2,
};

struct VulkanExternalMemorySlot
{
    virtual ~VulkanExternalMemorySlot() = default;

    // Shutdown takes this lock before invalidating a slot still held by a decoder.
    std::mutex mutex;
    bool valid = false;
    void* exportHandle = nullptr;
    uint64_t allocationSize = 0;
    uint64_t uvOffset = 0;
    std::shared_ptr<void> cudaMapping;
};

struct VulkanExternalMemoryCapability
{
    virtual ~VulkanExternalMemoryCapability() = default;
    std::array<uint8_t, 16> uuid{};
    std::array<uint8_t, 8> luid{};
    uint32_t nodeMask = 0;
    bool luidValid = false;

    enum class AcquireResult { Acquired, Busy, Failed };
    virtual AcquireResult Acquire(const std::shared_ptr<void>& stream, int width, int height,
        std::shared_ptr<VulkanExternalMemorySlot>& slot) = 0;
};

enum class GpuFrameType { None, D3D12, Vulkan, MetalCVPixelBuffer };
constexpr size_t kD3D12UploadSlots = 2;

struct DecodedFrameBuffer
{
    std::vector<uint8_t> rgbaData;
    std::vector<uint8_t> yData;
    std::vector<uint8_t> uvData;
    int width = 0;
    int height = 0;
    int stride = 0;
    int yStride = 0;
    int uvStride = 0;
    int uvWidth = 0;
    int uvHeight = 0;
    uzcv_output_format_t format = UZCV_FORMAT_RGBA;
    int32_t colorSpace = UZCV_CS_BT709;
    int32_t fullRange = 0;
    int64_t ptsUs = UZCV_PTS_UNKNOWN;
    int64_t receivedUs = 0;
    uint64_t frameIndex = 0;
    std::chrono::steady_clock::time_point readyAt;

    GpuFrameType gpuFrameType = GpuFrameType::None;
    std::shared_ptr<void> gpuFrameOwner;
    std::shared_ptr<VulkanExternalMemorySlot> vulkanFrameOwner;
    void* gpuTexture = nullptr;
    void* gpuUvTexture = nullptr;
    int gpuSubresourceIndex = 0;
    void* gpuSyncFence = nullptr;
    uint64_t gpuSyncFenceValue = 0;
};

class RenderAPI;
void SetSharedD3D12Device(void* device);
void* GetSharedD3D12Device();
void SetVulkanExternalMemoryCapability(std::shared_ptr<VulkanExternalMemoryCapability> capability);
void RenderStreams(RenderAPI& api);
void ResetStreams();
void RetireStreamUpload(uzcv_stream_t stream);
