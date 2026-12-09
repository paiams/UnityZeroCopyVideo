#pragma once

#include "uzcv_api.h"

#include <memory>
#include <vector>

enum uzcv_color_space_t {
    UZCV_CS_BT709 = 0,
    UZCV_CS_BT601 = 1,
    UZCV_CS_BT2020 = 2,
};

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
    uint64_t frameIndex = 0;

    bool isGpuFrame = false;
    std::shared_ptr<void> gpuFrameOwner;
    void* gpuTexture = nullptr;
    void* gpuUvTexture = nullptr;
    int gpuSubresourceIndex = 0;
    void* gpuSyncFence = nullptr;
    uint64_t gpuSyncFenceValue = 0;
};

class RenderAPI;
void SetSharedD3D12Device(void* device);
void* GetSharedD3D12Device();
void RenderStreams(RenderAPI& api);
void ResetStreams();
void RetireStreamUpload(uzcv_stream_t stream);
