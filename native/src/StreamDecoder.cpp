#include "StreamDecoder.h"
#include "PluginLog.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <limits>
#include <string>

#if defined(__APPLE__)
#include <CoreVideo/CVPixelBuffer.h>
#endif

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d12.h>
#include <initguid.h>
#include <d3d12video.h>
#endif

#if defined(UZCV_CUDA_D3D12) || defined(UZCV_CUDA_VULKAN)
#ifdef UZCV_FFNV_HEADERS
#include <ffnvcodec/dynlink_cuda.h>
// Driver API constants omitted by nv-codec-headers 12.2.72.0.
constexpr unsigned kCudaMemoryDedicated = 0x1;
constexpr auto kCudaInvalidValue = static_cast<CUresult>(1);
#else
#include <cuda.h>
constexpr unsigned kCudaMemoryDedicated = CUDA_EXTERNAL_MEMORY_DEDICATED;
constexpr auto kCudaInvalidValue = CUDA_ERROR_INVALID_VALUE;
#endif
#endif
#ifdef UZCV_CUDA_D3D12
#include <wrl/client.h>
#endif

extern "C"
{
#include <libavutil/hwcontext.h>
#include <libavutil/pixdesc.h>
#ifdef _WIN32
#include <libavutil/hwcontext_d3d12va.h>
#endif
#if defined(UZCV_CUDA_D3D12) || defined(UZCV_CUDA_VULKAN)
#include <libavutil/hwcontext_cuda.h>
#endif
}

namespace
{
int64_t NowUs()
{
    using namespace std::chrono;
    return duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
}

#if defined(__APPLE__)
struct MetalVideoToolboxFrame
{
    MetalVideoToolboxFrame(const AVFrame* source, CVPixelBufferRef pixelBuffer)
        : pixelBuffer(CVPixelBufferRetain(pixelBuffer)), frame(av_frame_clone(source)) {}

    ~MetalVideoToolboxFrame()
    {
        av_frame_free(&frame);
        CVPixelBufferRelease(pixelBuffer);
    }

    const CVPixelBufferRef pixelBuffer;
    AVFrame* frame;
};
#endif

#ifdef _WIN32
bool ConfigureSeparateD3D12Output(AVCodecContext* context)
{
    // The feature query below mirrors the FFmpeg 8.1 decoder's private configuration.
    if ((avcodec_version() >> 8) != (AV_VERSION_INT(62, 28, 0) >> 8))
    {
        static std::atomic<bool> logged{false};
        if (!logged.exchange(true))
            LogMessage(UZCV_LOG_INFO, "D3D12VA zero-copy disabled: FFmpeg avcodec version mismatch (expected 62.28.x).");
        return false;
    }

    AVBufferRef* frameContext = nullptr;
    if (avcodec_get_hw_frames_parameters(context, context->hw_device_ctx, AV_PIX_FMT_D3D12, &frameContext) < 0)
        return false;

    const auto* frames = reinterpret_cast<const AVHWFramesContext*>(frameContext->data);
    const auto* device = static_cast<const AVD3D12VADeviceContext*>(frames->device_ctx->hwctx);
    D3D12_FEATURE_DATA_VIDEO_DECODE_SUPPORT support{};
    support.Configuration.DecodeProfile = context->codec_id == AV_CODEC_ID_H264
        ? D3D12_VIDEO_DECODE_PROFILE_H264
        : context->profile == AV_PROFILE_HEVC_MAIN_10
            ? D3D12_VIDEO_DECODE_PROFILE_HEVC_MAIN10 : D3D12_VIDEO_DECODE_PROFILE_HEVC_MAIN;
    support.Width = frames->width;
    support.Height = frames->height;
    support.DecodeFormat = frames->sw_format == AV_PIX_FMT_P010 ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
    support.FrameRate = {static_cast<UINT>(context->framerate.num), static_cast<UINT>(context->framerate.den)};
    support.BitRate = static_cast<UINT>(context->bit_rate);

    // FFmpeg 8.1 switches to separate DPB textures only for this exact decode capability.
    // Its output fence then orders the decode write; an AVFrame ref prevents output reuse.
    if (SUCCEEDED(device->video_device->CheckFeatureSupport(D3D12_FEATURE_VIDEO_DECODE_SUPPORT, &support, sizeof(support))) &&
        (support.SupportFlags & D3D12_VIDEO_DECODE_SUPPORT_FLAG_SUPPORTED) &&
        support.DecodeTier >= D3D12_VIDEO_DECODE_TIER_2 &&
        (support.ConfigurationFlags & D3D12_VIDEO_DECODE_CONFIGURATION_FLAG_REFERENCE_ONLY_ALLOCATIONS_REQUIRED) &&
        av_hwframe_ctx_init(frameContext) >= 0)
    {
        context->hw_frames_ctx = frameContext;
        return true;
    }
    av_buffer_unref(&frameContext);
    return false;
}
#endif

int SwsColorspace(AVColorSpace colorspace)
{
    switch (colorspace)
    {
        case AVCOL_SPC_FCC: return SWS_CS_FCC;
        case AVCOL_SPC_BT470BG:
        case AVCOL_SPC_SMPTE170M: return SWS_CS_ITU601;
        case AVCOL_SPC_SMPTE240M: return SWS_CS_SMPTE240M;
        case AVCOL_SPC_BT2020_NCL:
        case AVCOL_SPC_BT2020_CL: return SWS_CS_BT2020;
        default: return SWS_CS_ITU709;
    }
}

uzcv_color_space_t StreamColorspace(int swsColorspace)
{
    switch (swsColorspace)
    {
        case SWS_CS_FCC:
        case SWS_CS_ITU601:
        case SWS_CS_SMPTE240M: return UZCV_CS_BT601;
        case SWS_CS_BT2020: return UZCV_CS_BT2020;
        default: return UZCV_CS_BT709;
    }
}

bool HasPlane(const AVFrame& frame, int plane, int rowBytes)
{
    const int stride = frame.linesize[plane];
    return frame.data[plane] && (stride >= rowBytes || stride <= -rowBytes);
}

void CopyPlane(uint8_t* dst, const uint8_t* src, int srcStride, int rowBytes, int height)
{
    if (srcStride == rowBytes)
    {
        std::memcpy(dst, src, static_cast<size_t>(rowBytes) * height);
        return;
    }
    for (int row = 0; row < height; ++row)
        std::memcpy(dst + static_cast<size_t>(row) * rowBytes,
            src + static_cast<ptrdiff_t>(row) * srcStride, rowBytes);
}

bool CopyNV12(const AVFrame& source, bool planar, DecodedFrameBuffer& output)
{
    if (!HasPlane(source, 0, output.yStride) ||
        !HasPlane(source, 1, planar ? output.uvWidth : output.uvStride) ||
        (planar && !HasPlane(source, 2, output.uvWidth)))
        return false;

    CopyPlane(output.yData.data(), source.data[0], source.linesize[0], output.yStride, output.height);
    if (!planar)
    {
        CopyPlane(output.uvData.data(), source.data[1], source.linesize[1], output.uvStride, output.uvHeight);
        return true;
    }
    for (int row = 0; row < output.uvHeight; ++row)
    {
        const auto* u = source.data[1] + static_cast<ptrdiff_t>(row) * source.linesize[1];
        const auto* v = source.data[2] + static_cast<ptrdiff_t>(row) * source.linesize[2];
        auto* uv = output.uvData.data() + static_cast<size_t>(row) * output.uvStride;
        for (int x = 0; x < output.uvWidth; ++x)
        {
            uv[2 * x] = u[x];
            uv[2 * x + 1] = v[x];
        }
    }
    return true;
}

struct AccessUnitInfo
{
    bool vps = false, sps = false, pps = false, key = false, picture = false;
    size_t pictureOffset = 0;
    bool HasParameterSet() const { return vps || sps || pps; }
};

AccessUnitInfo InspectAccessUnit(const uint8_t* data, size_t size, bool isHevc)
{
    AccessUnitInfo info;
    for (size_t i = 0; i + 3 < size;)
    {
        size_t prefix = 0;
        if (data[i] == 0 && data[i + 1] == 0)
        {
            if (data[i + 2] == 1)
                prefix = 3;
            else if (i + 4 < size && data[i + 2] == 0 && data[i + 3] == 1)
                prefix = 4;
        }
        if (prefix == 0)
        {
            ++i;
            continue;
        }
        const size_t nalPos = i + prefix;
        if (nalPos < size)
        {
            const uint8_t header = data[nalPos];
            const bool hadPicture = info.picture;
            if (isHevc)
            {
                const int nalType = (header >> 1) & 0x3F;
                info.vps |= nalType == 32;
                info.sps |= nalType == 33;
                info.pps |= nalType == 34;
                info.key |= nalType >= 16 && nalType <= 21; // BLA, IDR or CRA
                info.picture |= nalType <= 31;
            }
            else
            {
                const int nalType = header & 0x1F;
                info.sps |= nalType == 7;
                info.pps |= nalType == 8;
                info.key |= nalType == 5;
                info.picture |= nalType >= 1 && nalType <= 5;
            }
            if (!hadPicture && info.picture) info.pictureOffset = i;
        }
        i = nalPos + 1;
    }
    return info;
}
}

#if defined(UZCV_CUDA_D3D12) || defined(UZCV_CUDA_VULKAN)
namespace
{
#define CUDA_INTEROP_FUNCTIONS(X) \
    X(cuCtxPushCurrent, cuCtxPushCurrent_v2) \
    X(cuCtxPopCurrent, cuCtxPopCurrent_v2) \
    X(cuCtxGetDevice, cuCtxGetDevice) \
    X(cuDeviceGetLuid, cuDeviceGetLuid) \
    X(cuImportExternalMemory, cuImportExternalMemory) \
    X(cuDestroyExternalMemory, cuDestroyExternalMemory) \
    X(cuMemcpy2DAsync, cuMemcpy2DAsync_v2) \
    X(cuStreamSynchronize, cuStreamSynchronize)

#ifdef UZCV_CUDA_D3D12
#define CUDA_D3D12_FUNCTIONS(X) \
    X(cuExternalMemoryGetMappedMipmappedArray, cuExternalMemoryGetMappedMipmappedArray) \
    X(cuMipmappedArrayGetLevel, cuMipmappedArrayGetLevel) \
    X(cuMipmappedArrayDestroy, cuMipmappedArrayDestroy) \
    X(cuImportExternalSemaphore, cuImportExternalSemaphore) \
    X(cuSignalExternalSemaphoresAsync, cuSignalExternalSemaphoresAsync) \
    X(cuDestroyExternalSemaphore, cuDestroyExternalSemaphore)
#endif
#ifdef UZCV_CUDA_VULKAN
#define CUDA_VULKAN_FUNCTIONS(X) \
    X(cuInit, cuInit) \
    X(cuDeviceGetCount, cuDeviceGetCount) \
    X(cuDeviceGet, cuDeviceGet) \
    X(cuExternalMemoryGetMappedBuffer, cuExternalMemoryGetMappedBuffer) \
    X(cuMemFree, cuMemFree_v2) \
    X(cuMemcpyDtoDAsync, cuMemcpyDtoDAsync_v2)
#endif

struct CudaDevice
{
    HMODULE driver = nullptr;
    AVBufferRef* device = nullptr;
    AVCUDADeviceContext* hw = nullptr;
    UINT nodeMask = 0;
#ifdef UZCV_FFNV_HEADERS
#define CUDA_DECLARE(fn, symbol) t##symbol* fn = nullptr;
#else
#define CUDA_DECLARE(fn, symbol) decltype(&::fn) fn = nullptr;
#endif
    CUDA_INTEROP_FUNCTIONS(CUDA_DECLARE)
#ifdef UZCV_CUDA_D3D12
    CUDA_D3D12_FUNCTIONS(CUDA_DECLARE)
#endif
#ifdef UZCV_CUDA_VULKAN
    CUDA_VULKAN_FUNCTIONS(CUDA_DECLARE)
    CUDA_DECLARE(cuDeviceGetUuid, cuDeviceGetUuid)
#endif
#undef CUDA_DECLARE

    ~CudaDevice()
    {
        av_buffer_unref(&device);
        if (driver) FreeLibrary(driver);
    }

    bool LoadDriver()
    {
        driver = LoadLibraryExW(L"nvcuda.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!driver) return false;
#define CUDA_LOAD(fn, symbol) \
        fn = reinterpret_cast<decltype(fn)>(GetProcAddress(driver, #symbol)); \
        if (!fn) return false;
        CUDA_INTEROP_FUNCTIONS(CUDA_LOAD)
#undef CUDA_LOAD
        return true;
    }

    bool RetainContext(AVBufferRef* deviceRef)
    {
        device = av_buffer_ref(deviceRef);
        if (!device) return false;
        hw = static_cast<AVCUDADeviceContext*>(reinterpret_cast<AVHWDeviceContext*>(device->data)->hwctx);
        return true;
    }

#ifdef UZCV_CUDA_D3D12
    bool LoadD3D12(AVBufferRef* deviceRef)
    {
        if (!LoadDriver()) return false;
#define CUDA_LOAD(fn, symbol) \
        fn = reinterpret_cast<decltype(fn)>(GetProcAddress(driver, #symbol)); \
        if (!fn) return false;
        CUDA_D3D12_FUNCTIONS(CUDA_LOAD)
#undef CUDA_LOAD
        return RetainContext(deviceRef);
    }
#endif

#ifdef UZCV_CUDA_VULKAN
    bool LoadVulkan()
    {
        if (!LoadDriver()) return false;
#define CUDA_LOAD(fn, symbol) \
        fn = reinterpret_cast<decltype(fn)>(GetProcAddress(driver, #symbol)); \
        if (!fn) return false;
        CUDA_VULKAN_FUNCTIONS(CUDA_LOAD)
#undef CUDA_LOAD
        cuDeviceGetUuid = reinterpret_cast<decltype(cuDeviceGetUuid)>(GetProcAddress(driver, "cuDeviceGetUuid_v2"));
        if (!cuDeviceGetUuid)
            cuDeviceGetUuid = reinterpret_cast<decltype(cuDeviceGetUuid)>(GetProcAddress(driver, "cuDeviceGetUuid"));
        return cuInit(0) == CUDA_SUCCESS;
    }
#endif
};
#undef CUDA_INTEROP_FUNCTIONS

struct ScopedCudaContext
{
    CudaDevice& device;
    const bool current = device.cuCtxPushCurrent(device.hw->cuda_ctx) == CUDA_SUCCESS;
    ~ScopedCudaContext()
    {
        if (current)
        {
            CUcontext context = nullptr;
            device.cuCtxPopCurrent(&context);
        }
    }
};
}
#endif

#ifdef UZCV_CUDA_D3D12
namespace
{
using Microsoft::WRL::ComPtr;

// Share overlapping decoders on one renderer without changing the application's primary CUDA context.
std::shared_ptr<AVBufferRef> AcquireCudaDevice(void* device)
{
    static std::mutex mutex;
    static void* renderer = nullptr;
    static std::weak_ptr<AVBufferRef> cached;
    std::lock_guard<std::mutex> lock(mutex);
    if (renderer == device)
    {
        if (auto current = cached.lock()) return current;
    }
    AVBufferRef* ref = nullptr;
    if (av_hwdevice_ctx_create(&ref, AV_HWDEVICE_TYPE_CUDA, nullptr, nullptr, 0) < 0)
        return {};
    try
    {
        auto current = std::shared_ptr<AVBufferRef>(ref, [](AVBufferRef* b) { av_buffer_unref(&b); });
        renderer = device;
        cached = current;
        return current;
    }
    catch (const std::bad_alloc&)
    {
        return {}; // The shared_ptr constructor ran the deleter on failure.
    }
}

struct CudaPlane
{
    CUexternalMemory memory = nullptr;
    CUmipmappedArray mip = nullptr;
    CUarray array = nullptr;

    bool Create(CudaDevice& cuda, ID3D12Device* device, UINT width, UINT height, bool chroma,
        ComPtr<ID3D12Resource>& texture)
    {
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        heap.CreationNodeMask = heap.VisibleNodeMask = cuda.nodeMask;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = desc.DepthOrArraySize = desc.SampleDesc.Count = 1;
        desc.Format = chroma ? DXGI_FORMAT_R8G8_UNORM : DXGI_FORMAT_R8_UNORM;
        const auto size = device->GetResourceAllocationInfo(cuda.nodeMask, 1, &desc).SizeInBytes;
        if (size == UINT64_MAX || FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED,
                &desc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&texture))))
            return false;

        HANDLE handle = nullptr;
        if (FAILED(device->CreateSharedHandle(texture.Get(), nullptr, GENERIC_ALL, nullptr, &handle)))
            return false;
        CUDA_EXTERNAL_MEMORY_HANDLE_DESC external{};
        external.type = CU_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE;
        external.flags = kCudaMemoryDedicated;
        external.size = size;
        external.handle.win32.handle = handle;
        const auto result = cuda.cuImportExternalMemory(&memory, &external);
        CloseHandle(handle);
        if (result != CUDA_SUCCESS) return false;

        CUDA_EXTERNAL_MEMORY_MIPMAPPED_ARRAY_DESC mapping{};
        mapping.arrayDesc.Width = width;
        mapping.arrayDesc.Height = height;
        mapping.arrayDesc.Format = CU_AD_FORMAT_UNSIGNED_INT8;
        mapping.arrayDesc.NumChannels = chroma ? 2 : 1;
        mapping.numLevels = 1;
        return cuda.cuExternalMemoryGetMappedMipmappedArray(&mip, memory, &mapping) == CUDA_SUCCESS &&
            cuda.cuMipmappedArrayGetLevel(&array, mip, 0) == CUDA_SUCCESS;
    }
};

struct CudaSurface
{
    struct SharedTextures
    {
        // Unity retirement keeps D3D12 objects alive after the decoder tears down CUDA mappings.
        ComPtr<ID3D12Resource> y, uv;
        ComPtr<ID3D12Fence> fence;
    };

    explicit CudaSurface(CudaDevice& device) : cuda(device) {}

    CudaDevice& cuda;
    CudaPlane planes[2];
    std::shared_ptr<SharedTextures> textures = std::make_shared<SharedTextures>();
    CUexternalSemaphore semaphore = nullptr;
    uint64_t fenceValue = 0;
    int width = 0;
    int height = 0;

    ~CudaSurface()
    {
        const ScopedCudaContext context{cuda};
        if (!context.current) return;
        for (auto& plane : planes)
        {
            if (plane.mip) cuda.cuMipmappedArrayDestroy(plane.mip);
            if (plane.memory) cuda.cuDestroyExternalMemory(plane.memory);
        }
        if (semaphore) cuda.cuDestroyExternalSemaphore(semaphore);
    }

    bool Create(ID3D12Device* device, int w, int h)
    {
        width = w;
        height = h;
        if (!planes[0].Create(cuda, device, w, h, false, textures->y) ||
            !planes[1].Create(cuda, device, w / 2 + w % 2, h / 2 + h % 2, true, textures->uv) ||
            FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&textures->fence))))
            return false;
        HANDLE handle = nullptr;
        if (FAILED(device->CreateSharedHandle(textures->fence.Get(), nullptr, GENERIC_ALL, nullptr, &handle)))
            return false;
        CUDA_EXTERNAL_SEMAPHORE_HANDLE_DESC external{};
        external.type = CU_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE;
        external.handle.win32.handle = handle;
        const auto result = cuda.cuImportExternalSemaphore(&semaphore, &external);
        CloseHandle(handle);
        return result == CUDA_SUCCESS;
    }

    bool Copy(const AVFrame& frame)
    {
        CUresult result = CUDA_SUCCESS;
        for (int i = 0; i < 2 && result == CUDA_SUCCESS; ++i)
        {
            CUDA_MEMCPY2D copy{};
            copy.srcMemoryType = CU_MEMORYTYPE_DEVICE;
            copy.srcDevice = reinterpret_cast<CUdeviceptr>(frame.data[i]);
            copy.srcPitch = frame.linesize[i];
            copy.dstMemoryType = CU_MEMORYTYPE_ARRAY;
            copy.dstArray = planes[i].array;
            copy.WidthInBytes = i ? size_t(width / 2 + width % 2) * 2 : width;
            copy.Height = i ? height / 2 + height % 2 : height;
            result = cuda.cuMemcpy2DAsync(&copy, cuda.hw->stream);
        }
        if (result == CUDA_SUCCESS)
        {
            CUDA_EXTERNAL_SEMAPHORE_SIGNAL_PARAMS signal{};
            signal.params.fence.value = ++fenceValue;
            result = cuda.cuSignalExternalSemaphoresAsync(&semaphore, &signal, 1, cuda.hw->stream);
        }
        // Drain on the decoder worker even after a partial enqueue, before FFmpeg can reuse its frame.
        const auto synchronized = cuda.cuStreamSynchronize(cuda.hw->stream);
        return result == CUDA_SUCCESS && synchronized == CUDA_SUCCESS;
    }
};
}

class CudaD3D12Transfer
{
public:
    explicit CudaD3D12Transfer(size_t maxQueuedFrames)
        : slots_(maxQueuedFrames + kD3D12UploadSlots + 1)
    {
    }

    bool Initialize(ID3D12Device* device, AVBufferRef* deviceRef)
    {
        if (!cuda_.LoadD3D12(deviceRef)) return false;
        const ScopedCudaContext context{cuda_};
        CUdevice gpu = 0;
        LUID luid{};
        const auto d3dLuid = device->GetAdapterLuid();
        return context.current && cuda_.cuCtxGetDevice(&gpu) == CUDA_SUCCESS &&
            cuda_.cuDeviceGetLuid(reinterpret_cast<char*>(&luid), &cuda_.nodeMask, gpu) == CUDA_SUCCESS &&
            cuda_.nodeMask == 1 && device->GetNodeCount() == 1 &&
            luid.LowPart == d3dLuid.LowPart && luid.HighPart == d3dLuid.HighPart;
    }

    bool Copy(ID3D12Device* device, const AVFrame& frame, DecodedFrameBuffer& output)
    {
        const ScopedCudaContext context{cuda_};
        if (!context.current || FAILED(device->GetDeviceRemovedReason())) return false;
        // A ready or submitted frame holds a second reference until it is dropped or its Unity fence retires.
        std::unique_ptr<CudaSurface>* available = nullptr;
        for (auto& slot : slots_)
        {
            if (slot && slot->textures.use_count() != 1) continue;
            if (!available) available = &slot;
            if (slot && slot->width == frame.width && slot->height == frame.height)
            {
                available = &slot;
                break;
            }
        }
        if (!available) return true;
        auto& slot = *available;
        if (!slot || slot->width != frame.width || slot->height != frame.height)
        {
            slot.reset();
            auto surface = std::make_unique<CudaSurface>(cuda_);
            if (!surface->Create(device, frame.width, frame.height)) return false;
            slot = std::move(surface);
        }
        if (!slot->Copy(frame)) return false;
        output.gpuTexture = slot->textures->y.Get();
        output.gpuUvTexture = slot->textures->uv.Get();
        output.gpuSyncFence = slot->textures->fence.Get();
        output.gpuSyncFenceValue = slot->fenceValue;
        output.gpuFrameOwner = slot->textures;
        return true;
    }

private:
    CudaDevice cuda_;
    std::vector<std::unique_ptr<CudaSurface>> slots_;
};
#endif

#ifdef UZCV_CUDA_VULKAN
namespace
{
struct CudaVulkanMapping
{
    explicit CudaVulkanMapping(std::shared_ptr<CudaDevice> device) : cuda(std::move(device)) {}

    ~CudaVulkanMapping()
    {
        const ScopedCudaContext context{*cuda};
        if (!context.current) return;
        if (address) cuda->cuMemFree(address);
        if (memory) cuda->cuDestroyExternalMemory(memory);
    }

    bool Import(VulkanExternalMemorySlot& slot)
    {
        CUDA_EXTERNAL_MEMORY_HANDLE_DESC external{};
        external.type = CU_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32;
        external.flags = kCudaMemoryDedicated;
        external.size = slot.allocationSize;
        external.handle.win32.handle = slot.exportHandle;
        const auto imported = cuda->cuImportExternalMemory(&memory, &external);
        CloseHandle(slot.exportHandle);
        slot.exportHandle = nullptr;
        if (imported != CUDA_SUCCESS)
            return false;

        CUDA_EXTERNAL_MEMORY_BUFFER_DESC buffer{};
        buffer.size = slot.allocationSize;
        return cuda->cuExternalMemoryGetMappedBuffer(&address, memory, &buffer) == CUDA_SUCCESS;
    }

    bool CopyPlane(const AVFrame& frame, int plane, CUdeviceptr dst, size_t rowBytes, int rows) const
    {
        CUDA_MEMCPY2D copy{};
        copy.srcMemoryType = copy.dstMemoryType = CU_MEMORYTYPE_DEVICE;
        copy.srcDevice = reinterpret_cast<CUdeviceptr>(frame.data[plane]);
        copy.srcPitch = frame.linesize[plane];
        copy.dstDevice = dst;
        copy.dstPitch = copy.WidthInBytes = rowBytes;
        copy.Height = rows;
        const auto stream = cuda->hw->stream;
        const auto result = cuda->cuMemcpy2DAsync(&copy, stream);
        if (result != kCudaInvalidValue)
            return result == CUDA_SUCCESS;

        // CUDA can reject a packed pitch on pointers that did not come from cuMemAllocPitch.
        for (int row = 0; row < rows; ++row)
        {
            if (cuda->cuMemcpyDtoDAsync(dst + row * rowBytes,
                    copy.srcDevice + row * copy.srcPitch, rowBytes, stream) != CUDA_SUCCESS)
                return false;
        }
        return true;
    }

    std::shared_ptr<CudaDevice> cuda;
    CUexternalMemory memory = nullptr;
    CUdeviceptr address = 0;
};
}

class CudaVulkanTransfer
{
public:
    bool Open(const VulkanExternalMemoryCapability& capability, AVBufferRef*& device)
    {
        if (!cuda_->LoadVulkan())
            return false;
        int count = 0;
        if (cuda_->cuDeviceGetCount(&count) != CUDA_SUCCESS)
            return false;

        int matched = -1;
        for (int ordinal = 0; ordinal < count; ++ordinal)
        {
            CUdevice gpu;
            if (cuda_->cuDeviceGet(&gpu, ordinal) != CUDA_SUCCESS)
                continue;
            CUuuid uuid{};
            if (cuda_->cuDeviceGetUuid && cuda_->cuDeviceGetUuid(&uuid, gpu) == CUDA_SUCCESS &&
                std::memcmp(uuid.bytes, capability.uuid.data(), capability.uuid.size()) == 0)
            {
                matched = ordinal;
                break;
            }
            unsigned int nodeMask = 0;
            char luid[8]{};
            if (capability.luidValid && cuda_->cuDeviceGetLuid(luid, &nodeMask, gpu) == CUDA_SUCCESS &&
                nodeMask == capability.nodeMask && std::memcmp(luid, capability.luid.data(), sizeof(luid)) == 0)
                matched = ordinal;
        }
        if (matched < 0)
            return false;

        const auto ordinal = std::to_string(matched);
        if (av_hwdevice_ctx_create(&device, AV_HWDEVICE_TYPE_CUDA, ordinal.c_str(), nullptr, 0) < 0 ||
            !cuda_->RetainContext(device))
            return false;
        const ScopedCudaContext context{*cuda_};
        CUdevice expected, actual;
        return context.current && cuda_->cuDeviceGet(&expected, matched) == CUDA_SUCCESS &&
            cuda_->cuCtxGetDevice(&actual) == CUDA_SUCCESS && actual == expected;
    }

    bool Copy(VulkanExternalMemorySlot& slot, const AVFrame& frame, size_t uvRowBytes, int uvHeight)
    {
        std::lock_guard<std::mutex> lock(slot.mutex);
        if (!slot.valid)
            return false;
        const ScopedCudaContext context{*cuda_};
        if (!context.current)
            return false;
        if (!slot.cudaMapping)
        {
            auto mapping = std::make_shared<CudaVulkanMapping>(cuda_);
            if (!mapping->Import(slot))
                return false;
            slot.cudaMapping = std::move(mapping);
        }
        const auto& mapping = *static_cast<const CudaVulkanMapping*>(slot.cudaMapping.get());
        const bool copied = mapping.CopyPlane(frame, 0, mapping.address, frame.width, frame.height) &&
            mapping.CopyPlane(frame, 1, mapping.address + slot.uvOffset, uvRowBytes, uvHeight);
        // Drain even after a partial copy before FFmpeg can reuse the decode surface.
        const auto synchronized = cuda_->cuStreamSynchronize(cuda_->hw->stream);
        return copied && synchronized == CUDA_SUCCESS;
    }

private:
    std::shared_ptr<CudaDevice> cuda_ = std::make_shared<CudaDevice>();
};
#endif

StreamDecoder::StreamDecoder(size_t maxQueuedFrames)
    : defaultMaxQueuedFrames_(maxQueuedFrames == 0 ? 3 : maxQueuedFrames),
      frames_(defaultMaxQueuedFrames_, defaultMaxQueuedFrames_ + 2)
{
}

StreamDecoder::~StreamDecoder()
{
    Stop();
}

bool StreamDecoder::Start(const uzcv_stream_config_t& config, void* sharedD3D12Device,
    std::shared_ptr<VulkanExternalMemoryCapability> vulkanCapability)
{
    std::lock_guard<std::shared_mutex> lifecycle(lifecycleMutex_);
    if (worker_.joinable() ||
        (config.codec != UZCV_CODEC_H264 && config.codec != UZCV_CODEC_HEVC) ||
        config.preferred_backend < UZCV_BACKEND_AUTO || config.preferred_backend > UZCV_BACKEND_SOFTWARE ||
        (config.output_format != UZCV_FORMAT_RGBA && config.output_format != UZCV_FORMAT_NV12) ||
        config.max_queued_frames < 0)
        return false;

    outputFormat_ = static_cast<uzcv_output_format_t>(config.output_format);
    renderCopyFailed_ = false;
    codec_ = avcodec_find_decoder(config.codec == UZCV_CODEC_HEVC ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264);
    backendCount_ = backendCursor_ = 0;
    const auto preferredBackend = static_cast<uzcv_backend_t>(config.preferred_backend);
#if defined(__APPLE__)
    metalZeroCopyEnabled_ = config.enable_zero_copy != 0 && outputFormat_ == UZCV_FORMAT_NV12;
    const uzcv_backend_t priority[] = {UZCV_BACKEND_METAL, UZCV_BACKEND_SOFTWARE};
#else
    uzcv_backend_t priority[] = {
        UZCV_BACKEND_CUDA, UZCV_BACKEND_D3D12VA, UZCV_BACKEND_D3D11VA, UZCV_BACKEND_SOFTWARE
    };
#endif
#ifdef _WIN32
    sharedD3D12Device_ = config.enable_zero_copy != 0 && outputFormat_ == UZCV_FORMAT_NV12
        ? sharedD3D12Device : nullptr;
    if (sharedD3D12Device_)
    {
        static_cast<ID3D12Device*>(sharedD3D12Device_)->AddRef();
        std::swap(priority[0], priority[1]);
    }
#else
    (void)sharedD3D12Device;
#endif
    if (!sharedD3D12Device_ && config.enable_zero_copy != 0 && outputFormat_ == UZCV_FORMAT_NV12)
        vulkanCapability_ = std::move(vulkanCapability);

    if (preferredBackend == UZCV_BACKEND_AUTO)
    {
        for (const auto backend : priority)
            backendOrder_[backendCount_++] = backend;
    }
    else
    {
        backendOrder_[backendCount_++] = preferredBackend;
    }

    try
    {
        frames_.SetCapacity(config.max_queued_frames == 0
            ? defaultMaxQueuedFrames_ : static_cast<size_t>(config.max_queued_frames));
        replay_.reserve(maxReplayPackets);
        if (!codec_ || !OpenNextBackend())
        {
            StopLocked();
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(workMutex_);
            running_ = true;
            ++session_;
        }
        worker_ = std::thread(&StreamDecoder::Run, this);
        return true;
    }
    catch (...)
    {
        StopLocked();
        return false;
    }
}

bool StreamDecoder::OpenNextBackend()
{
    FreeResources();
    while (backendCursor_ < backendCount_)
    {
        const auto backend = backendOrder_[backendCursor_++];
        if (OpenBackend(backend))
            return true;
        FreeResources();
    }
    return false;
}

bool StreamDecoder::OpenBackend(uzcv_backend_t backend)
{
#if defined(__APPLE__)
    if (backend != UZCV_BACKEND_METAL && backend != UZCV_BACKEND_SOFTWARE)
#else
    if (backend == UZCV_BACKEND_VULKAN || backend == UZCV_BACKEND_METAL)
#endif
        return false;

    codecCtx_ = avcodec_alloc_context3(codec_);
    frame_ = av_frame_alloc();
    swFrame_ = av_frame_alloc();
    if (!codecCtx_ || !frame_ || !swFrame_)
        return false;

    codecCtx_->pkt_timebase = AVRational{1, 1000000};
    codecCtx_->flags |= AV_CODEC_FLAG_COPY_OPAQUE;
    // Limit CPU contention across streams.
    codecCtx_->thread_count = backend == UZCV_BACKEND_SOFTWARE ? 2 : 1;
    if (backend != UZCV_BACKEND_SOFTWARE)
    {
#if defined(__APPLE__)
        const auto device = AV_HWDEVICE_TYPE_VIDEOTOOLBOX;
#else
        constexpr AVHWDeviceType deviceTypes[] = {
            AV_HWDEVICE_TYPE_CUDA, AV_HWDEVICE_TYPE_D3D12VA, AV_HWDEVICE_TYPE_D3D11VA
        };
        const auto device = deviceTypes[backend - UZCV_BACKEND_CUDA];
#endif
        for (int i = 0; const auto* config = avcodec_get_hw_config(codec_, i); ++i)
        {
            if (config->device_type == device && (config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX))
            {
                hwPixFmt_ = config->pix_fmt;
                break;
            }
        }
        if (hwPixFmt_ == AV_PIX_FMT_NONE)
            return false;
#ifdef _WIN32
        if (backend == UZCV_BACKEND_D3D12VA && sharedD3D12Device_ && outputFormat_ == UZCV_FORMAT_NV12)
        {
            hwDeviceCtx_ = av_hwdevice_ctx_alloc(device);
            if (hwDeviceCtx_)
            {
                auto* context = reinterpret_cast<AVHWDeviceContext*>(hwDeviceCtx_->data);
                auto* d3dContext = static_cast<AVD3D12VADeviceContext*>(context->hwctx);
                auto* d3dDevice = static_cast<ID3D12Device*>(sharedD3D12Device_);
                d3dDevice->AddRef();
                d3dContext->device = d3dDevice;
                context->free = [](AVHWDeviceContext* deviceContext) {
                    static_cast<AVD3D12VADeviceContext*>(deviceContext->hwctx)->device->Release();
                };
                if (av_hwdevice_ctx_init(hwDeviceCtx_) >= 0)
                {
                    usingSharedD3D12Device_ = true;
                    codecCtx_->extra_hw_frames = 6;
                }
                else
                {
                    av_buffer_unref(&hwDeviceCtx_);
                }
            }
        }
#endif
#ifdef UZCV_CUDA_VULKAN
        if (backend == UZCV_BACKEND_CUDA && vulkanCapability_ && !IsRenderCopyDisabled())
        {
            try
            {
                auto transfer = std::make_shared<CudaVulkanTransfer>();
                if (transfer->Open(*vulkanCapability_, hwDeviceCtx_))
                    cudaVulkanTransfer_ = std::move(transfer);
            }
            catch (const std::bad_alloc&)
            {
                // The staged path can still use an ordinary FFmpeg hardware device.
            }
            if (!cudaVulkanTransfer_)
            {
                av_buffer_unref(&hwDeviceCtx_);
                DisableVulkanCopy("UnityZeroCopyVideo: No matching CUDA context for Vulkan. Using staged uploads.\n");
            }
        }
#endif
#ifdef UZCV_CUDA_D3D12
        if (backend == UZCV_BACKEND_CUDA && sharedD3D12Device_ && !hwDeviceCtx_)
        {
            cudaDevice_ = AcquireCudaDevice(sharedD3D12Device_);
            if (!cudaDevice_ || !(hwDeviceCtx_ = av_buffer_ref(cudaDevice_.get())))
                return false;
        }
#endif
        if (!hwDeviceCtx_ && av_hwdevice_ctx_create(&hwDeviceCtx_, device, nullptr, nullptr, 0) < 0)
            return false;
        codecCtx_->hw_device_ctx = av_buffer_ref(hwDeviceCtx_);
        if (!codecCtx_->hw_device_ctx)
            return false;
        codecCtx_->opaque = this;
        codecCtx_->get_format = SelectFormat;
    }
    openedBackend_ = backend;
    activeBackend_ = backend;
    return avcodec_open2(codecCtx_, codec_, nullptr) >= 0;
}

AVPixelFormat StreamDecoder::SelectFormat(AVCodecContext* context, const AVPixelFormat* formats)
{
    auto& decoder = *static_cast<StreamDecoder*>(context->opaque);
    for (auto format = formats; *format != AV_PIX_FMT_NONE; ++format)
    {
        if (*format == decoder.hwPixFmt_)
        {
#ifdef _WIN32
            if (decoder.usingSharedD3D12Device_ && !ConfigureSeparateD3D12Output(context))
                break;
#endif
            decoder.hwFormatSelected_ = true;
            decoder.hwFormatRejected_ = false;
            decoder.activeBackend_ = decoder.openedBackend_;
            return *format;
        }
    }
#ifdef _WIN32
    if (decoder.usingSharedD3D12Device_ && decoder.backendCursor_ < decoder.backendCount_ &&
        decoder.frames_.GetProducedCount() != decoder.producedAtStart_)
    {
        for (auto format = formats; *format != AV_PIX_FMT_NONE; ++format)
        {
            if (*format != context->sw_pix_fmt) continue;
            // Preserve the bitstream state across a midstream format change.
            decoder.DisableRenderCopy();
            decoder.activeBackend_ = UZCV_BACKEND_SOFTWARE;
            return *format;
        }
    }
#endif
    // Requested HW pixel format was not offered (or rejected during renegotiation).
    // Return AV_PIX_FMT_NONE so Process() falls back cleanly through the backend chain
    // or fails cleanly if a specific backend was requested.
    decoder.hwFormatRejected_ = true;
    return AV_PIX_FMT_NONE;
}

void StreamDecoder::DropCorruptPacket()
{
    std::lock_guard<std::mutex> lock(workMutex_);
    if (!running_) return;
    ++packetsReceived_;
    ++packetsDropped_;
    waitingForKey_ = true;
}

bool StreamDecoder::EnqueuePacket(const uint8_t* data, size_t size, int64_t ptsUs, bool live)
{
    if (!data || size == 0 || size > (std::numeric_limits<int>::max)() - AV_INPUT_BUFFER_PADDING_SIZE)
        return false;

    try
    {
        std::lock_guard<std::mutex> lock(workMutex_);
        if (!running_)
            return false;
        ++packetsReceived_;
        bool discontinuity = false;
        constexpr size_t catchUpPackets = 8;
        if (live && flushCompleted_ == flushRequested_ && (waitingForKey_ || work_.size() >= catchUpPackets))
        {
            const bool hevc = codec_->id == AV_CODEC_ID_HEVC;
            const auto info = InspectAccessUnit(data, size, hevc);
            const bool headersOnly = info.HasParameterSet() && !info.picture;
            if (info.key || (headersOnly && work_.size() >= maxPackets))
            {
                const auto before = work_.size();
                if (info.key && info.sps && info.pps && (!hevc || info.vps))
                    work_.clear();
                else
                {
                    // SDP and raw SDKs can send headers separately from the recovery picture.
                    work_.erase(std::remove_if(work_.begin(), work_.end(), [&](const Work& item) {
                        const auto& packet = *item.packet;
                        return !InspectAccessUnit(packet.data, packet.size, hevc).HasParameterSet();
                    }), work_.end());
                    if (work_.size() >= maxPackets) work_.pop_front();
                }
                packetsDropped_ += before - work_.size();
                discontinuity = info.key;
                waitingForKey_ = !info.key;
            }
            else if (!headersOnly && (work_.size() >= maxPackets || waitingForKey_))
            {
                waitingForKey_ = true;
                ++packetsDropped_;
                return true;
            }
        }
        auto packet = std::shared_ptr<AVPacket>(av_packet_alloc(), [](AVPacket* ptr) { av_packet_free(&ptr); });
        if (!packet || av_new_packet(packet.get(), static_cast<int>(size)) < 0)
        {
            ++packetsDropped_;
            return false;
        }
        std::memcpy(packet->data, data, size);
        packet->pts = (ptsUs == UZCV_PTS_UNKNOWN) ? AV_NOPTS_VALUE : ptsUs;
        if (live)
        {
            // Carry local arrival through decoder reordering without changing the caller's PTS.
            const auto received = NowUs();
            packet->opaque_ref = av_buffer_alloc(sizeof(received));
            if (!packet->opaque_ref)
            {
                ++packetsDropped_;
                return false;
            }
            std::memcpy(packet->opaque_ref->data, &received, sizeof(received));
        }
        work_.push_back({std::move(packet), 0, discontinuity, live});
        const bool flushQueued = flushCompleted_ != flushRequested_ &&
            std::any_of(work_.begin(), work_.end(), [](const Work& item) { return item.flushId != 0; });
        if (work_.size() > maxPackets + (flushQueued ? 1 : 0))
        {
            const auto oldest = std::find_if(work_.begin(), work_.end(), [](const Work& item) {
                return static_cast<bool>(item.packet);
            });
            work_.erase(oldest);
            ++packetsDropped_;
        }
    }
    catch (...)
    {
        ++packetsDropped_;
        return false;
    }
    workChanged_.notify_all();
    return true;
}

bool StreamDecoder::Flush(int timeoutMs)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    std::unique_lock<std::mutex> lock(workMutex_);
    const auto session = session_;
    const auto stopped = [&] { return !running_ || session != session_; };
    if (!workChanged_.wait_until(lock, deadline, [&] { return stopped() || flushRequested_ == flushCompleted_; }) ||
        stopped())
        return false;

    const auto flushId = flushRequested_ + 1;
    work_.push_back({nullptr, flushId});
    flushRequested_ = flushId;
    workChanged_.notify_all();
    return workChanged_.wait_until(lock, deadline, [&] { return stopped() || flushCompleted_ >= flushId; }) &&
        !stopped();
}

void StreamDecoder::Run()
{
    bool joining = true;
    for (;;)
    {
        Work item;
        {
            std::unique_lock<std::mutex> lock(workMutex_);
            workChanged_.wait(lock, [&] { return !running_ || !work_.empty(); });
            if (!running_)
                return;
            item = std::move(work_.front());
            work_.pop_front();
        }
        const bool isHevc = codec_ && codec_->id == AV_CODEC_ID_HEVC;
        if (joining && item.live && item.packet)
        {
            // A mid-GOP join has no reference pictures. Sending a P slice first can
            // make NVDEC report a hardware failure and pin AUTO to software.
            const auto info = InspectAccessUnit(item.packet->data, item.packet->size, isHevc);
            if (info.key) joining = false;
            else if (info.picture)
            {
                ++packetsDropped_;
                // RTSP may supply its only parameter sets before this very slice.
                if (!info.HasParameterSet() || !info.pictureOffset) continue;
                av_shrink_packet(item.packet.get(), static_cast<int>(info.pictureOffset));
            }
        }
        if (item.discontinuity)
        {
            if (codecCtx_) avcodec_flush_buffers(codecCtx_);
            // A startup fallback may still need the SPS/PPS delivered before a bare IDR.
            replay_.erase(std::remove_if(replay_.begin(), replay_.end(), [&](const auto& packet) {
                auto info = InspectAccessUnit(packet->data, packet->size, isHevc);
                return info.picture || !info.HasParameterSet();
            }), replay_.end());
            frames_.DiscardPending();
        }
        const bool cachedForReplay = item.packet && frames_.GetProducedCount() == producedAtStart_ &&
            backendCursor_ < backendCount_ && replay_.size() < maxReplayPackets;
        if (cachedForReplay)
            replay_.push_back(item.packet);

        const DecodeOutcome outcome = Process(item.packet.get());
        if (outcome == DecodeOutcome::BitstreamError && cachedForReplay && !replay_.empty() &&
            replay_.back() == item.packet &&
            !InspectAccessUnit(item.packet->data, static_cast<size_t>(item.packet->size), isHevc).HasParameterSet())
            replay_.pop_back();
        if (frames_.GetProducedCount() != producedAtStart_)
            replay_.clear();

        if (item.flushId)
        {
            replay_.clear();
            if (codecCtx_)
                avcodec_flush_buffers(codecCtx_);
            {
                std::lock_guard<std::mutex> lock(workMutex_);
                flushCompleted_ = item.flushId;
            }
            workChanged_.notify_all();
        }
    }
}

StreamDecoder::DecodeOutcome StreamDecoder::Process(const AVPacket* packet)
{
    if (!codecCtx_)
        return DecodeOutcome::BitstreamError;

    const DecodeOutcome initial = Decode(packet);
    if (initial != DecodeOutcome::HardwareFailure || frames_.GetProducedCount() != producedAtStart_ ||
        backendCursor_ == backendCount_)
        return initial;

    while (OpenNextBackend())
    {
        DecodeOutcome replayOutcome = DecodeOutcome::Ok;
        for (const auto& cached : replay_)
        {
            replayOutcome = Decode(cached.get());
            if (replayOutcome == DecodeOutcome::HardwareFailure)
                break;
        }
        if (replayOutcome != DecodeOutcome::HardwareFailure &&
            (replay_.empty() || packet != replay_.back().get()))
            replayOutcome = Decode(packet);
        if (replayOutcome != DecodeOutcome::HardwareFailure ||
            frames_.GetProducedCount() != producedAtStart_ || backendCursor_ == backendCount_)
            return replayOutcome;
    }
    return DecodeOutcome::HardwareFailure;
}

StreamDecoder::DecodeOutcome StreamDecoder::Decode(const AVPacket* packet)
{
    hwRuntimeFailed_ = false;
    int result = avcodec_send_packet(codecCtx_, packet);
    if (result == AVERROR(EAGAIN))
    {
        const int drainResult = ReceiveFrames();
        if (ShouldRetryBackend())
            return DecodeOutcome::HardwareFailure;
        if (drainResult != AVERROR(EAGAIN))
            return drainResult == AVERROR_INVALIDDATA ? DecodeOutcome::BitstreamError
                                                      : (openedBackend_ != UZCV_BACKEND_SOFTWARE && hwFormatSelected_
                                                             ? DecodeOutcome::HardwareFailure
                                                             : DecodeOutcome::BitstreamError);
        result = avcodec_send_packet(codecCtx_, packet);
    }
    if (ShouldRetryBackend())
        return DecodeOutcome::HardwareFailure;
    if (result < 0)
    {
        // Pre-IDR / malformed bitstream packets return AVERROR_INVALIDDATA on all decoders;
        // do NOT treat them as hardware backend failures unless SelectFormat rejected HW.
        if (result == AVERROR_INVALIDDATA)
            return DecodeOutcome::BitstreamError;
        if (openedBackend_ != UZCV_BACKEND_SOFTWARE && hwFormatSelected_)
        {
            hwRuntimeFailed_ = true;
            return DecodeOutcome::HardwareFailure;
        }
        return DecodeOutcome::BitstreamError;
    }

    result = ReceiveFrames();
    if (ShouldRetryBackend())
        return DecodeOutcome::HardwareFailure;
    if (result == AVERROR(EAGAIN) || result == AVERROR_EOF)
        return DecodeOutcome::Ok;
    if (result == AVERROR_INVALIDDATA)
        return DecodeOutcome::BitstreamError;
    if (openedBackend_ != UZCV_BACKEND_SOFTWARE && hwFormatSelected_)
    {
        hwRuntimeFailed_ = true;
        return DecodeOutcome::HardwareFailure;
    }
    return DecodeOutcome::BitstreamError;
}

int StreamDecoder::ReceiveFrames()
{
    for (;;)
    {
        const int result = avcodec_receive_frame(codecCtx_, frame_);
        if (result < 0)
            return result;
        ++framesDecoded_;
        if ((frame_->flags & AV_FRAME_FLAG_CORRUPT) || frame_->decode_error_flags)
        {
            av_frame_unref(frame_);
            frames_.Drop(nullptr);
            continue;
        }
        bool published = false;
        try
        {
            published = PublishFrame();
        }
        catch (const std::bad_alloc&)
        {
        }
        av_frame_unref(frame_);
        av_frame_unref(swFrame_);
        if (!published)
        {
            frames_.Drop(nullptr);
            return AVERROR_EXTERNAL;
        }
    }
}

bool StreamDecoder::ShouldRetryBackend() const
{
    return (hwFormatRejected_ || hwRuntimeFailed_) && backendCursor_ < backendCount_ &&
        frames_.GetProducedCount() == producedAtStart_;
}

bool StreamDecoder::PublishFrame()
{
    // FFmpeg can renegotiate to software after a driver rejects its first hardware surface.
    if (ShouldRetryBackend())
        return false;

    const auto timestamp = frame_->best_effort_timestamp;
    const auto ptsUs = timestamp == AV_NOPTS_VALUE ? UZCV_PTS_UNKNOWN : timestamp;
    const auto frameIndex = frames_.GetProducedCount() - producedAtStart_ + 1;
    int64_t receivedUs = 0;
    if (frame_->opaque_ref && frame_->opaque_ref->size == sizeof(receivedUs))
        std::memcpy(&receivedUs, frame_->opaque_ref->data, sizeof(receivedUs));
    // Preserve reference decoding, but skip conversion and interop for late pictures.
    if (Expired(receivedUs))
    {
        frames_.Drop(nullptr);
        return true;
    }
#if defined(_WIN32) || defined(__APPLE__)
    auto publishGpuFrame = [&](std::shared_ptr<DecodedFrameBuffer> output, bool fullRange) {
        output->colorSpace = StreamColorspace(SwsColorspace(frame_->colorspace));
        output->fullRange = fullRange;
        output->ptsUs = ptsUs;
        output->receivedUs = receivedUs;
        output->frameIndex = frameIndex;
        frames_.PushReady(std::move(output));
        return true;
    };
#endif
#if defined(__APPLE__)
    const auto pixelBuffer = frame_->format == AV_PIX_FMT_VIDEOTOOLBOX
        ? reinterpret_cast<CVPixelBufferRef>(frame_->data[3]) : nullptr;
    const auto pixelFormat = pixelBuffer ? CVPixelBufferGetPixelFormatType(pixelBuffer) : 0;
    const bool fullRangeNv12 = pixelFormat == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange;
    if (metalZeroCopyEnabled_ && !IsRenderCopyDisabled() && frame_->width > 0 && frame_->height > 0 &&
        (fullRangeNv12 || pixelFormat == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange) &&
        CVPixelBufferGetPlaneCount(pixelBuffer) == 2)
    {
        auto owner = std::make_shared<MetalVideoToolboxFrame>(frame_, pixelBuffer);
        if (owner->frame)
        {
            auto output = frames_.AcquireGpuFrameBuffer(frame_->width, frame_->height, GpuFrameType::MetalCVPixelBuffer);
            output->gpuTexture = owner->pixelBuffer;
            output->gpuFrameOwner = std::move(owner);
            return publishGpuFrame(std::move(output),
                frame_->color_range == AVCOL_RANGE_UNSPECIFIED ? fullRangeNv12 : frame_->color_range == AVCOL_RANGE_JPEG);
        }
    }
#endif
#ifdef _WIN32
#ifdef UZCV_CUDA_VULKAN
    if (cudaVulkanTransfer_ && IsRenderCopyDisabled())
        cudaVulkanTransfer_.reset();
    if (cudaVulkanTransfer_ && frame_->format == AV_PIX_FMT_CUDA && frame_->hw_frames_ctx)
    {
        const auto* hwFrames = reinterpret_cast<const AVHWFramesContext*>(frame_->hw_frames_ctx->data);
        const int width = frame_->width;
        const int height = frame_->height;
        const size_t uvRowBytes = static_cast<size_t>(width / 2 + width % 2) * 2;
        const int uvHeight = height / 2 + height % 2;
        if (hwFrames->sw_format == AV_PIX_FMT_NV12 && hwDeviceCtx_ &&
            hwFrames->device_ctx == reinterpret_cast<const AVHWDeviceContext*>(hwDeviceCtx_->data) &&
            width > 0 && height > 0 && frame_->data[0] && frame_->data[1] &&
            frame_->linesize[0] >= width && frame_->linesize[1] >= 0 &&
            static_cast<size_t>(frame_->linesize[1]) >= uvRowBytes)
        {
            try
            {
                std::shared_ptr<VulkanExternalMemorySlot> slot;
                const auto result = vulkanCapability_->Acquire(cudaVulkanTransfer_, width, height, slot);
                if (result == VulkanExternalMemoryCapability::AcquireResult::Busy)
                {
                    frames_.Drop(nullptr);
                    return true;
                }
                if (result == VulkanExternalMemoryCapability::AcquireResult::Acquired &&
                    cudaVulkanTransfer_->Copy(*slot, *frame_, uvRowBytes, uvHeight))
                {
                    auto output = frames_.AcquireGpuFrameBuffer(width, height, GpuFrameType::Vulkan);
                    output->vulkanFrameOwner = std::move(slot);
                    return publishGpuFrame(std::move(output), frame_->color_range == AVCOL_RANGE_JPEG);
                }
            }
            catch (const std::bad_alloc&)
            {
                // Allocation failure is also eligible for the staged path.
            }
            cudaVulkanTransfer_.reset();
            DisableVulkanCopy("UnityZeroCopyVideo: Vulkan external buffer transfer failed. Using staged uploads.\n");
        }
    }
#endif
#ifdef UZCV_CUDA_D3D12
    if (renderCopyFailed_.load())
        cudaTransfer_.reset();

    if (sharedD3D12Device_ && !renderCopyFailed_.load() && outputFormat_ == UZCV_FORMAT_NV12 &&
        frame_->format == AV_PIX_FMT_CUDA && frame_->hw_frames_ctx)
    {
        const auto* hwFrames = reinterpret_cast<const AVHWFramesContext*>(frame_->hw_frames_ctx->data);
        const int width = frame_->width;
        const int height = frame_->height;
        if (hwFrames->sw_format == AV_PIX_FMT_NV12 && hwDeviceCtx_ &&
            hwFrames->device_ctx == reinterpret_cast<const AVHWDeviceContext*>(hwDeviceCtx_->data) &&
            width > 0 && height > 0 && width <= D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION &&
            height <= D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION && frame_->data[0] && frame_->data[1] &&
            frame_->linesize[0] >= width && frame_->linesize[1] >= width + width % 2)
        {
            auto* device = static_cast<ID3D12Device*>(sharedD3D12Device_);
            if (!cudaTransfer_)
            {
                auto transfer = std::make_shared<CudaD3D12Transfer>(frames_.GetCapacity());
                if (transfer->Initialize(device, hwDeviceCtx_))
                    cudaTransfer_ = std::move(transfer);
            }

            if (cudaTransfer_)
            {
                auto output = frames_.AcquireGpuFrameBuffer(width, height, GpuFrameType::D3D12);
                if (cudaTransfer_->Copy(device, *frame_, *output))
                {
                    if (output->gpuFrameOwner)
                        return publishGpuFrame(std::move(output), frame_->color_range == AVCOL_RANGE_JPEG);
                    frames_.Drop(std::move(output));
                    return true;
                }
                frames_.Recycle(std::move(output));
            }
            cudaTransfer_.reset();
            DisableRenderCopy();
        }
    }
#endif
    if (usingSharedD3D12Device_ && !renderCopyFailed_.load() && outputFormat_ == UZCV_FORMAT_NV12 &&
        hwPixFmt_ == AV_PIX_FMT_D3D12 && frame_->format == AV_PIX_FMT_D3D12)
    {
        const auto* d3dFrame = reinterpret_cast<const AVD3D12VAFrame*>(frame_->data[0]);
        if (d3dFrame && d3dFrame->texture && d3dFrame->sync_ctx.fence && d3dFrame->sync_ctx.fence_value)
        {
            const auto desc = d3dFrame->texture->GetDesc();
            if (desc.Format == DXGI_FORMAT_NV12 && frame_->width > 0 && frame_->height > 0 &&
                desc.Width >= static_cast<UINT64>(frame_->width) && desc.Height >= static_cast<UINT>(frame_->height) &&
                d3dFrame->subresource_index == 0 && desc.DepthOrArraySize == 1)
            {
                auto ownedFrame = std::shared_ptr<AVFrame>(av_frame_alloc(), [](AVFrame* f) { av_frame_free(&f); });
                if (!ownedFrame || av_frame_ref(ownedFrame.get(), frame_) < 0)
                    return false;
                auto output = frames_.AcquireGpuFrameBuffer(frame_->width, frame_->height, GpuFrameType::D3D12);
                output->gpuTexture = d3dFrame->texture;
                output->gpuSubresourceIndex = d3dFrame->subresource_index;
                output->gpuSyncFence = d3dFrame->sync_ctx.fence;
                output->gpuSyncFenceValue = d3dFrame->sync_ctx.fence_value;
                output->gpuFrameOwner = std::move(ownedFrame);
                return publishGpuFrame(std::move(output), frame_->color_range == AVCOL_RANGE_JPEG);
            }
        }
    }
#endif
    const AVFrame* source = frame_;
    if (hwPixFmt_ != AV_PIX_FMT_NONE && frame_->format == hwPixFmt_)
    {
        if (av_hwframe_transfer_data(swFrame_, frame_, 0) < 0)
        {
            hwRuntimeFailed_ = true;
            return false;
        }
        source = swFrame_;
    }

    auto format = static_cast<AVPixelFormat>(source->format);
    const auto range = source->color_range != AVCOL_RANGE_UNSPECIFIED ? source->color_range : frame_->color_range;
    bool fullRange = range == AVCOL_RANGE_JPEG;
#if defined(__APPLE__)
    if (range == AVCOL_RANGE_UNSPECIFIED)
        fullRange = fullRangeNv12;
#endif
    switch (format)
    {
        case AV_PIX_FMT_YUVJ420P: format = AV_PIX_FMT_YUV420P; fullRange = true; break;
        case AV_PIX_FMT_YUVJ422P: format = AV_PIX_FMT_YUV422P; fullRange = true; break;
        case AV_PIX_FMT_YUVJ444P: format = AV_PIX_FMT_YUV444P; fullRange = true; break;
        case AV_PIX_FMT_YUVJ440P: format = AV_PIX_FMT_YUV440P; fullRange = true; break;
        case AV_PIX_FMT_YUVJ411P: format = AV_PIX_FMT_YUV411P; fullRange = true; break;
        default: break;
    }

    const int width = source->width;
    const int height = source->height;
    const auto colorspace = source->colorspace != AVCOL_SPC_UNSPECIFIED ? source->colorspace : frame_->colorspace;
    const int swsColorspace = SwsColorspace(colorspace);
    const bool nv12 = outputFormat_ == UZCV_FORMAT_NV12;
    auto output = frames_.AcquireWriteBuffer(width, height, outputFormat_);
    if (!output)
        return false;

    bool converted = false;
    if (nv12 && (format == AV_PIX_FMT_NV12 || format == AV_PIX_FMT_YUV420P))
    {
        converted = CopyNV12(*source, format == AV_PIX_FMT_YUV420P, *output);
    }
    else
    {
        // FFmpeg's unscaled high-bit-depth semiplanar converter can misread tail samples.
        double identityCoefficients[] = {0.0, 1.0, 0.0};
        SwsVector identity{identityCoefficients, 3};
        SwsFilter identityFilter{&identity, nullptr, nullptr, nullptr};
        const auto* descriptor = nv12 ? av_pix_fmt_desc_get(format) : nullptr;
        const bool shiftedSemiplanar = descriptor && descriptor->nb_components == 3 &&
            descriptor->comp[0].shift > 0 && descriptor->comp[0].plane != descriptor->comp[1].plane &&
            descriptor->comp[1].plane == descriptor->comp[2].plane;
        sws_ = sws_getCachedContext(sws_, width, height, format, width, height,
            nv12 ? AV_PIX_FMT_NV12 : AV_PIX_FMT_RGBA, SWS_BILINEAR,
            shiftedSemiplanar ? &identityFilter : nullptr, nullptr, nullptr);
        const int* coefficients = sws_getCoefficients(swsColorspace);
        if (sws_ && sws_setColorspaceDetails(sws_, coefficients, fullRange, coefficients,
                !nv12 || fullRange, 0, 1 << 16, 1 << 16) >= 0)
        {
            uint8_t* destination[] = {
                nv12 ? output->yData.data() : output->rgbaData.data() + static_cast<size_t>(height - 1) * output->stride,
                nv12 ? output->uvData.data() : nullptr, nullptr, nullptr
            };
            const int strides[] = {nv12 ? output->yStride : -output->stride, output->uvStride, 0, 0};
            converted = sws_scale(sws_, source->data, source->linesize, 0, height, destination, strides) == height;
        }
    }
    if (!converted)
    {
        frames_.Recycle(std::move(output));
        return false;
    }

    output->colorSpace = StreamColorspace(swsColorspace);
    output->fullRange = fullRange;
    output->ptsUs = ptsUs;
    output->receivedUs = receivedUs;
    output->frameIndex = frameIndex;
    frames_.PushReady(std::move(output));
    return true;
}

#if defined(__APPLE__)
bool StreamDecoder::TransferMetalNV12(const DecodedFrameBuffer& frame, AVFrame* destination)
{
    if (!destination || frame.gpuFrameType != GpuFrameType::MetalCVPixelBuffer || !frame.gpuFrameOwner)
        return false;

    const auto& owner = *static_cast<const MetalVideoToolboxFrame*>(frame.gpuFrameOwner.get());
    return av_hwframe_transfer_data(destination, owner.frame, 0) >= 0 &&
        destination->format == AV_PIX_FMT_NV12 &&
        destination->width == frame.width && destination->height == frame.height;
}
#endif

void StreamDecoder::FreeResources()
{
    zeroCopyActive_ = false;
    usingSharedD3D12Device_ = false;
    cudaTransfer_.reset();
    cudaVulkanTransfer_.reset();
    avcodec_free_context(&codecCtx_);
    av_frame_free(&frame_);
    av_frame_free(&swFrame_);
    av_buffer_unref(&hwDeviceCtx_);
#ifdef UZCV_CUDA_D3D12
    cudaDevice_.reset();
#endif
    sws_freeContext(sws_);
    sws_ = nullptr;
    hwPixFmt_ = AV_PIX_FMT_NONE;
    hwFormatSelected_ = hwFormatRejected_ = hwRuntimeFailed_ = false;
    activeBackend_ = UZCV_BACKEND_AUTO;
}

void StreamDecoder::Stop()
{
    std::lock_guard<std::shared_mutex> lifecycle(lifecycleMutex_);
    StopLocked();
}

void StreamDecoder::StopLocked()
{
    {
        std::lock_guard<std::mutex> lock(workMutex_);
        running_ = false;
        waitingForKey_ = false;
        work_.clear();
        flushCompleted_ = flushRequested_;
    }
    workChanged_.notify_all();
    if (worker_.joinable())
        worker_.join();
    if (codecCtx_)
        avcodec_flush_buffers(codecCtx_);
    frames_.Clear();
    producedAtStart_ = frames_.GetProducedCount();
    droppedAtStart_ = frames_.GetDroppedCount();
    packetsReceived_ = packetsDropped_ = framesDecoded_ = framesRendered_ = 0;
    renderedInputUs_ = 0;
    FreeResources();
    vulkanCapability_.reset();
#ifdef _WIN32
    if (sharedD3D12Device_)
    {
        static_cast<ID3D12Device*>(sharedD3D12Device_)->Release();
        sharedD3D12Device_ = nullptr;
    }
#endif
    replay_.clear();
}

void StreamDecoder::DisableVulkanCopy(const char* message)
{
    zeroCopyActive_ = false;
#ifdef _WIN32
    // These paths can run inside decoder or renderer locks.
    if (!renderCopyFailed_.exchange(true))
        OutputDebugStringA(message);
#else
    (void)message;
    renderCopyFailed_ = true;
#endif
}

int64_t StreamDecoder::LiveFrameAgeUs() const
{
    const int64_t received = renderedInputUs_;
    return received ? NowUs() - received : -1;
}

bool StreamDecoder::Expired(int64_t receivedUs) const
{
    const int64_t limit = ageLimitUs_;
    return limit && receivedUs && NowUs() - receivedUs >= limit;
}

void StreamDecoder::GetStats(uzcv_stream_stats_t& stats) const
{
    // Polling a reconnecting channel must not stall Unity's updates for the other channels.
    std::shared_lock<std::shared_mutex> lifecycle(lifecycleMutex_, std::try_to_lock);
    if (!lifecycle)
    {
        stats = {};
        return;
    }
    stats.packets_received = packetsReceived_;
    stats.packets_dropped = packetsDropped_;
    stats.frames_decoded = framesDecoded_;
    stats.frames_rendered = framesRendered_;
    stats.frames_dropped = frames_.GetDroppedCount() - droppedAtStart_;
    frames_.GetLatestResolution(stats.width, stats.height);
    stats.active_backend = GetActiveBackend();
    stats.zero_copy_active = IsZeroCopyActive();
    stats.color_space = UZCV_CS_BT709;
    stats.full_range = 0;
    frames_.GetLatestColorInfo(stats.color_space, stats.full_range);
    stats.queued_frames = static_cast<int32_t>(frames_.GetQueuedCount());
}

uzcv_stream_stats_t StreamDecoder::GetStats() const
{
    uzcv_stream_stats_t stats{};
    GetStats(stats);
    return stats;
}
