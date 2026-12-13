#include "PluginLog.h"
#include "RenderAPI.h"
#include "StreamDecoder.h"
#include "UrlInputWorker.h"

#include <cstring>
#include <unordered_map>

#ifdef _WIN32
#include <d3d12.h>
#include <wrl/client.h>
#endif

namespace
{
struct TextureBinding
{
    void* texture = nullptr;
    void* uvTexture = nullptr;
    int width = 0;
    int height = 0;
};

#ifdef _WIN32
using DeviceSnapshot = Microsoft::WRL::ComPtr<ID3D12Device>;
#else
using DeviceSnapshot = void*;
#endif

struct StreamEntry
{
    StreamEntry(const uzcv_stream_config_t& config, DeviceSnapshot device,
        std::shared_ptr<VulkanExternalMemoryCapability> vulkanCapability, uint64_t deviceEpoch)
        : config(config), device(std::move(device)), vulkanCapability(std::move(vulkanCapability)), deviceEpoch(deviceEpoch),
          decoder(config.max_queued_frames),
          format(static_cast<uzcv_output_format_t>(config.output_format)) {}

    bool StartDecoder(uzcv_codec_t codec)
    {
        if (retired)
            return false;
        auto resolved = config;
        resolved.codec = codec;
#ifdef _WIN32
        return decoder.Start(resolved, device.Get(), vulkanCapability);
#else
        return decoder.Start(resolved, device, vulkanCapability);
#endif
    }

    void StopDecoder()
    {
        // Finish any submission from this session before resetting the counters or swapping its source.
        std::lock_guard<std::mutex> lock(renderMutex);
        decoder.Stop();
    }

    // Retirement can signal the published worker while a source transition is joining it.
    void CancelUrl()
    {
        if (auto worker = std::atomic_load(&urlInput))
            worker->RequestCancel();
    }

    // Keep the URL selected until its replacement or the raw decoder is ready.
    bool JoinUrl()
    {
        auto worker = std::atomic_load(&urlInput);
        if (!worker)
            return false;
        worker->Stop();
        return true;
    }

    void RestoreRawInput()
    {
        std::lock_guard<std::mutex> lock(sourceMutex);
        if (config.codec != UZCV_CODEC_AUTO)
            StartDecoder(static_cast<uzcv_codec_t>(config.codec));
        std::atomic_store(&urlInput, std::shared_ptr<UrlInputWorker>{});
    }

    const uzcv_stream_config_t config;
    const DeviceSnapshot device;
    const std::shared_ptr<VulkanExternalMemoryCapability> vulkanCapability;
    const uint64_t deviceEpoch;
    std::atomic<bool> retired{false};
    StreamDecoder decoder;
    const uzcv_output_format_t format;
    // Only API transitions take this lock. A worker can acquire sourceMutex while being joined.
    std::mutex sourceTransitionMutex;
    std::mutex sourceMutex;
    std::shared_ptr<UrlInputWorker> urlInput;
    std::mutex renderMutex;
    TextureBinding binding;
};

using StreamRegistry = std::unordered_map<uzcv_stream_t, std::shared_ptr<StreamEntry>>;
// One lock makes device changes and stream publication atomic with respect to reset.
std::mutex registryMutex;
DeviceSnapshot sharedDevice{};
std::shared_ptr<VulkanExternalMemoryCapability> sharedVulkanCapability;
uint64_t deviceEpoch = 0;
int64_t nextStream = 1;
StreamRegistry streams;

std::shared_ptr<StreamEntry> FindStream(uzcv_stream_t handle)
{
    std::lock_guard<std::mutex> lock(registryMutex);
    const auto it = streams.find(handle);
    return it == streams.end() ? nullptr : it->second;
}

void ClearStreamBinding(StreamEntry& entry)
{
    std::lock_guard<std::mutex> lock(entry.renderMutex);
    entry.binding = {};
}

int32_t BindTextures(uzcv_stream_t handle, uzcv_output_format_t format, const TextureBinding& binding)
{
    auto entry = FindStream(handle);
    if (!entry)
        return UZCV_E_INVALID_STREAM;

    std::lock_guard<std::mutex> lock(entry->renderMutex);
    if (entry->retired)
        return UZCV_E_INVALID_STREAM;
    if (entry->format != format)
        return UZCV_E_INVALID_ARGUMENT;
    entry->binding = binding;
    return UZCV_OK;
}

bool UploadRgba(RenderAPI& api, uzcv_stream_t handle, const TextureBinding& binding,
    const DecodedFrameBuffer& frame)
{
    const auto rowBytes = static_cast<size_t>(binding.width) * 4;
    if (frame.stride <= 0 || static_cast<size_t>(frame.stride) < rowBytes ||
        frame.rgbaData.size() / binding.height < static_cast<size_t>(frame.stride))
        return false;

    int pitch = 0;
    auto* dest = static_cast<uint8_t*>(api.BeginModifyTextureForStream(
        handle, binding.texture, binding.width, binding.height, &pitch));
    if (!dest)
        return false;
    if (pitch <= 0 || static_cast<size_t>(pitch) < rowBytes)
    {
        api.AbortModifyTextureForStream(handle, binding.texture, dest);
        return false;
    }

    for (size_t row = 0; row < static_cast<size_t>(binding.height); ++row)
        std::memcpy(dest + row * pitch, frame.rgbaData.data() + row * frame.stride, rowBytes);

    return api.EndModifyTextureForStream(handle, binding.texture, binding.width, binding.height, pitch, dest);
}

bool UploadNv12(RenderAPI& api, uzcv_stream_t handle, const TextureBinding& binding,
    const DecodedFrameBuffer& frame)
{
    const int uvWidth = binding.width / 2 + binding.width % 2;
    const int uvHeight = binding.height / 2 + binding.height % 2;
    if (frame.uvWidth != uvWidth || frame.uvHeight != uvHeight ||
        frame.yStride < binding.width || frame.uvStride / 2 < uvWidth ||
        frame.yData.size() / binding.height < static_cast<size_t>(frame.yStride) ||
        frame.uvData.size() / uvHeight < static_cast<size_t>(frame.uvStride))
        return false;

    return api.UploadNV12TextureForStream(handle, binding.texture, binding.uvTexture,
        binding.width, binding.height, frame.yData.data(), frame.yStride,
        frame.uvData.data(), frame.uvStride);
}

void RenderStream(RenderAPI& api, uzcv_stream_t handle, StreamEntry& entry)
{
    std::unique_lock<std::mutex> lock(entry.renderMutex, std::try_to_lock);
    if (!lock) return;
    const auto& binding = entry.binding;
    if (entry.retired || !binding.texture || api.IsStreamUploadPending(handle))
        return;

    auto& decoder = entry.decoder;
    auto& queue = decoder.GetFrameQueue();
    uint64_t generation = 0;
    auto frame = queue.TryPopReady(generation, [](const DecodedFrameBuffer& candidate) {
#ifdef _WIN32
        if (candidate.gpuFrameType == GpuFrameType::D3D12 && candidate.gpuSyncFence)
            return static_cast<ID3D12Fence*>(candidate.gpuSyncFence)->GetCompletedValue() >= candidate.gpuSyncFenceValue;
#endif
        return true;
    });
    if (!frame)
        return;
    if (frame->width != binding.width || frame->height != binding.height || frame->format != entry.format ||
        decoder.Expired(frame->receivedUs))
    {
        queue.Drop(std::move(frame));
        return;
    }

    bool submitted = false;
    bool zeroCopy = frame->gpuFrameType != GpuFrameType::None;
#if defined(__APPLE__)
    if (frame->gpuFrameType == GpuFrameType::MetalCVPixelBuffer)
    {
        const auto result = api.CopyMetalNV12TextureForStream(handle, frame->gpuTexture, frame->gpuFrameOwner,
            binding.texture, binding.uvTexture, binding.width, binding.height);
        if (result == RenderAPI::CopyResult::Pending)
        {
            queue.RetryLatest(std::move(frame), generation);
            return;
        }
        submitted = result == RenderAPI::CopyResult::Submitted;
        if (!submitted)
        {
            zeroCopy = false;
            const auto freeFrame = [](AVFrame* frame) { av_frame_free(&frame); };
            std::unique_ptr<AVFrame, decltype(freeFrame)> staged(av_frame_alloc(), freeFrame);
            if (StreamDecoder::TransferMetalNV12(*frame, staged.get()))
                submitted = api.UploadNV12TextureForStream(handle, binding.texture, binding.uvTexture,
                    binding.width, binding.height, staged->data[0], staged->linesize[0],
                    staged->data[1], staged->linesize[1]);
        }
    }
    else
#endif
    if (zeroCopy)
    {
        if (!decoder.IsRenderCopyDisabled())
        {
            const auto result = frame->gpuFrameType == GpuFrameType::Vulkan
                ? api.CopyVulkanNV12TextureForStream(frame->vulkanFrameOwner,
                    binding.texture, binding.uvTexture, binding.width, binding.height)
                : api.CopyD3D12NV12TextureForStream(handle,
                    frame->gpuTexture, frame->gpuUvTexture, frame->gpuSubresourceIndex,
                    frame->gpuSyncFence, frame->gpuSyncFenceValue, frame->gpuFrameOwner,
                    binding.texture, binding.uvTexture, binding.width, binding.height);
            if (result == RenderAPI::CopyResult::Pending)
            {
                queue.RetryLatest(std::move(frame), generation);
                return;
            }
            submitted = result == RenderAPI::CopyResult::Submitted;
            if (!submitted)
            {
                if (frame->gpuFrameType == GpuFrameType::Vulkan)
                    decoder.DisableVulkanCopy("UnityZeroCopyVideo: Vulkan external NV12 recording failed. Using staged uploads.\n");
                else
                    decoder.DisableRenderCopy();
            }
        }
    }
    else if (entry.format == UZCV_FORMAT_NV12)
    {
        submitted = UploadNv12(api, handle, binding, *frame);
    }
    else
    {
        submitted = UploadRgba(api, handle, binding, *frame);
    }

    if (submitted)
    {
        decoder.NotifyFrameRendered(zeroCopy, frame->receivedUs);
        queue.Recycle(std::move(frame));
    }
    else
    {
        queue.Drop(std::move(frame));
    }
}
}

uint32_t UZCV_CALL uzcv_get_abi_version()
{
    return UZCV_ABI_VERSION;
}

void UZCV_CALL uzcv_set_log_callback(uzcv_log_callback_t callback)
{
    SetPluginLogCallback(callback);
}

uzcv_stream_t UZCV_CALL uzcv_create_stream(const uzcv_stream_config_t* config)
{
    if (!config || config->struct_size < sizeof(uzcv_stream_config_t) ||
        (config->codec != UZCV_CODEC_AUTO && config->codec != UZCV_CODEC_H264 && config->codec != UZCV_CODEC_HEVC) ||
        (config->output_format != UZCV_FORMAT_RGBA && config->output_format != UZCV_FORMAT_NV12) ||
        config->preferred_backend < UZCV_BACKEND_AUTO || config->preferred_backend > UZCV_BACKEND_SOFTWARE ||
        (config->enable_zero_copy != 0 && config->enable_zero_copy != 1) || config->max_queued_frames < 0)
        return UZCV_INVALID_STREAM;

    try
    {
        DeviceSnapshot device;
        std::shared_ptr<VulkanExternalMemoryCapability> vulkanCapability;
        uint64_t epoch;
        {
            std::lock_guard<std::mutex> lock(registryMutex);
            device = sharedDevice;
            vulkanCapability = sharedVulkanCapability;
            epoch = deviceEpoch;
        }
        auto entry = std::make_shared<StreamEntry>(*config, std::move(device), std::move(vulkanCapability), epoch);
        if (config->codec != UZCV_CODEC_AUTO && !entry->StartDecoder(static_cast<uzcv_codec_t>(config->codec)))
            return UZCV_INVALID_STREAM;

        {
            std::lock_guard<std::mutex> lock(registryMutex);
            if (entry->deviceEpoch == deviceEpoch && nextStream <= INT32_MAX)
            {
                const auto handle = static_cast<uzcv_stream_t>(nextStream);
                streams.emplace(handle, entry);
                ++nextStream;
                return handle;
            }
        }

        entry->decoder.Stop();
    }
    catch (...)
    {
        // Allocation failure must not escape the C ABI.
    }
    return UZCV_INVALID_STREAM;
}

void UZCV_CALL uzcv_destroy_stream(uzcv_stream_t stream)
{
    // A log callback on an input thread cannot synchronously join an input worker.
    if (UrlInputWorker::IsInputThread())
        return;
    StreamRegistry::node_type detached;
    {
        std::lock_guard<std::mutex> lock(registryMutex);
        detached = streams.extract(stream);
        if (!detached.empty())
            detached.mapped()->retired = true;
    }
    if (detached.empty())
        return;

    auto& entry = *detached.mapped();
    entry.CancelUrl();
    {
        std::lock_guard<std::mutex> lock(entry.sourceTransitionMutex);
        entry.JoinUrl();
    }
    ClearStreamBinding(entry);
    entry.decoder.Stop();
    RetireStreamUpload(stream);
}

int32_t UZCV_CALL uzcv_push_packet(uzcv_stream_t stream, const uint8_t* data, size_t size,
    int64_t pts_us, uint32_t flags)
{
    if (flags != 0 || !data || size == 0)
        return UZCV_E_INVALID_ARGUMENT;
    auto entry = FindStream(stream);
    if (!entry)
        return UZCV_E_INVALID_STREAM;
    if (UrlInputWorker::IsInputThread() && std::atomic_load(&entry->urlInput))
        return UZCV_E_UNSUPPORTED;
    std::lock_guard<std::mutex> lock(entry->sourceMutex);
    if (entry->retired)
        return UZCV_E_INVALID_STREAM;
    if (entry->config.codec == UZCV_CODEC_AUTO || std::atomic_load(&entry->urlInput))
        return UZCV_E_UNSUPPORTED;
    return entry->decoder.EnqueuePacket(data, size, pts_us) ? UZCV_OK : UZCV_E_FAILED;
}

int32_t UZCV_CALL uzcv_open_url(uzcv_stream_t stream, const char* url)
{
    if (!url || !url[0])
        return UZCV_E_INVALID_ARGUMENT;
#ifdef _WIN32
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, url, -1, nullptr, 0))
        return UZCV_E_INVALID_ARGUMENT;
#endif
    auto entry = FindStream(stream);
    if (!entry)
        return UZCV_E_INVALID_STREAM;
    if (UrlInputWorker::IsInputThread())
        return UZCV_E_FAILED;

    try
    {
        auto* target = entry.get();
        auto worker = std::make_shared<UrlInputWorker>(url, static_cast<uzcv_codec_t>(entry->config.codec), target->decoder,
            [target](uzcv_codec_t codec) {
                std::lock_guard<std::mutex> lock(target->sourceMutex);
                return target->StartDecoder(codec);
            },
            [target] { target->StopDecoder(); });

        std::lock_guard<std::mutex> transition(entry->sourceTransitionMutex);
        if (entry->retired)
            return UZCV_E_INVALID_STREAM;
        entry->JoinUrl();
        {
            std::lock_guard<std::mutex> lock(entry->sourceMutex);
            std::atomic_store(&entry->urlInput, worker);
        }
        if (entry->retired)
            return UZCV_E_INVALID_STREAM;
        entry->StopDecoder();
        if (worker->Start())
            return UZCV_OK;

        entry->RestoreRawInput();
    }
    catch (...)
    {
        // Allocation failure must not escape the C ABI.
    }
    return UZCV_E_FAILED;
}

void UZCV_CALL uzcv_close_url(uzcv_stream_t stream)
{
    if (UrlInputWorker::IsInputThread())
        return;
    auto entry = FindStream(stream);
    if (!entry)
        return;
    std::lock_guard<std::mutex> lock(entry->sourceTransitionMutex);
    if (entry->retired || !entry->JoinUrl() || entry->retired)
        return;
    entry->StopDecoder();
    entry->RestoreRawInput();
}

int32_t UZCV_CALL uzcv_set_rgba_texture(uzcv_stream_t stream, void* rgba_texture, int32_t width, int32_t height)
{
    const bool clear = !rgba_texture && width == 0 && height == 0;
    if (!clear && (!rgba_texture || width <= 0 || height <= 0))
        return UZCV_E_INVALID_ARGUMENT;
    return BindTextures(stream, UZCV_FORMAT_RGBA, {rgba_texture, nullptr, width, height});
}

int32_t UZCV_CALL uzcv_set_nv12_textures(uzcv_stream_t stream, void* y_texture, void* uv_texture,
    int32_t width, int32_t height)
{
    const bool clear = !y_texture && !uv_texture && width == 0 && height == 0;
    if (!clear && (!y_texture || !uv_texture || width <= 0 || height <= 0))
        return UZCV_E_INVALID_ARGUMENT;
    return BindTextures(stream, UZCV_FORMAT_NV12, {y_texture, uv_texture, width, height});
}

int32_t UZCV_CALL uzcv_get_stats(uzcv_stream_t stream, uzcv_stream_stats_t* out_stats)
{
    if (!out_stats)
        return UZCV_E_INVALID_ARGUMENT;
    auto entry = FindStream(stream);
    if (!entry)
        return UZCV_E_INVALID_STREAM;
    entry->decoder.GetStats(*out_stats);
    return UZCV_OK;
}

int64_t UZCV_CALL uzcv_get_live_frame_age_us(uzcv_stream_t stream)
{
    auto entry = FindStream(stream);
    return entry ? entry->decoder.LiveFrameAgeUs() : -1;
}

int32_t UZCV_CALL uzcv_set_live_frame_age_limit_ms(uzcv_stream_t stream, int32_t limit_ms)
{
    if (limit_ms < 0) return UZCV_E_INVALID_ARGUMENT;
    auto entry = FindStream(stream);
    if (!entry) return UZCV_E_INVALID_STREAM;
    entry->decoder.SetLiveFrameAgeLimitMs(limit_ms);
    return UZCV_OK;
}

void SetSharedD3D12Device(void* device)
{
    std::lock_guard<std::mutex> lock(registryMutex);
#ifdef _WIN32
    sharedDevice = static_cast<ID3D12Device*>(device);
#else
    sharedDevice = device;
#endif
    ++deviceEpoch;
}

void* GetSharedD3D12Device()
{
    std::lock_guard<std::mutex> lock(registryMutex);
#ifdef _WIN32
    return sharedDevice.Get();
#else
    return sharedDevice;
#endif
}

void SetVulkanExternalMemoryCapability(std::shared_ptr<VulkanExternalMemoryCapability> capability)
{
    std::lock_guard<std::mutex> lock(registryMutex);
    sharedVulkanCapability = std::move(capability);
    ++deviceEpoch;
}

void ResetStreams()
{
    StreamRegistry detached;
    {
        std::lock_guard<std::mutex> lock(registryMutex);
        sharedDevice = nullptr;
        sharedVulkanCapability.reset();
        ++deviceEpoch;
        detached.swap(streams);
        for (const auto& [handle, entry] : detached)
            entry->retired = true;
    }

    for (const auto& [handle, entry] : detached)
        entry->CancelUrl();
    for (const auto& [handle, entry] : detached)
    {
        std::lock_guard<std::mutex> lock(entry->sourceTransitionMutex);
        entry->JoinUrl();
    }
    for (const auto& [handle, entry] : detached)
    {
        ClearStreamBinding(*entry);
        RetireStreamUpload(handle);
        entry->decoder.Stop();
    }
}

void RenderStreams(RenderAPI& api)
{
    api.ReleaseCompletedUploads(false);

    std::vector<std::pair<uzcv_stream_t, std::shared_ptr<StreamEntry>>> snapshot;
    {
        std::lock_guard<std::mutex> lock(registryMutex);
        snapshot.assign(streams.begin(), streams.end());
    }
    for (const auto& [handle, entry] : snapshot)
        RenderStream(api, handle, *entry);
}
