#include "RenderAPI.h"
#include "PlatformBase.h"

#if SUPPORT_VULKAN

#define VK_NO_PROTOTYPES
#include "Unity/IUnityGraphicsVulkan.h"

#include <cstring>
#include <limits>
#include <list>
#include <map>
#include <new>

namespace
{
struct VulkanFunctions
{
    PFN_vkCreateBuffer vkCreateBuffer = nullptr;
    PFN_vkDestroyBuffer vkDestroyBuffer = nullptr;
    PFN_vkGetBufferMemoryRequirements vkGetBufferMemoryRequirements = nullptr;
    PFN_vkAllocateMemory vkAllocateMemory = nullptr;
    PFN_vkFreeMemory vkFreeMemory = nullptr;
    PFN_vkBindBufferMemory vkBindBufferMemory = nullptr;
    PFN_vkMapMemory vkMapMemory = nullptr;
    PFN_vkUnmapMemory vkUnmapMemory = nullptr;
    PFN_vkFlushMappedMemoryRanges vkFlushMappedMemoryRanges = nullptr;
    PFN_vkCmdCopyBufferToImage vkCmdCopyBufferToImage = nullptr;
    PFN_vkDeviceWaitIdle vkDeviceWaitIdle = nullptr;
};

struct StagingBuffer
{
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void* mapped = nullptr;
    bool coherent = false;
};

struct PendingUpload
{
    StagingBuffer staging;
    void* texture = nullptr;
    int width = 0;
    int height = 0;
};

struct RecordedUpload
{
    StagingBuffer staging;
    unsigned long long frameNumber;
};

VkBufferImageCopy ImageCopyRegion(int width, int height, VkDeviceSize offset)
{
    VkBufferImageCopy region{};
    region.bufferOffset = offset;
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.layerCount = 1;
    region.imageExtent = {static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1};
    return region;
}

class RenderAPI_Vulkan final : public RenderAPI
{
public:
    ~RenderAPI_Vulkan() override { Shutdown(); }

    void ProcessDeviceEvent(UnityGfxDeviceEventType type, IUnityInterfaces* interfaces) override;
    bool GetUsesReverseZ() override { return true; }

    void* BeginModifyTexture(void* handle, int width, int height, int* pitch) override
    {
        return BeginModifyTextureForStream(0, handle, width, height, pitch);
    }

    void EndModifyTexture(void* handle, int width, int height, int pitch, void* data) override
    {
        EndModifyTextureForStream(0, handle, width, height, pitch, data);
    }

    void* BeginModifyTextureForStream(int streamIndex, void* handle, int width, int height, int* pitch) override;
    bool EndModifyTextureForStream(int streamIndex, void* handle, int width, int height, int pitch, void* data) override;
    void AbortModifyTextureForStream(int streamIndex, void*, void*) override { RetireStreamUpload(streamIndex); }

    bool UploadNV12TextureForStream(int streamIndex, void* yHandle, void* uvHandle, int width, int height,
        const uint8_t* yData, int yStride, const uint8_t* uvData, int uvStride) override;

    void RetireStreamUpload(int streamIndex) override;
    void ReleaseCompletedUploads(bool) override;

private:
    void Shutdown();
    bool CreateStagingBuffer(VkDeviceSize size, StagingBuffer& staging);
    void DestroyStagingBuffer(StagingBuffer& staging);
    bool ValidateTexture(void* handle, const VkBufferImageCopy& region, VkFormat format,
        VkFormat alternateFormat = VK_FORMAT_UNDEFINED);
    bool PrepareTexture(void* handle, UnityVulkanImage& image);
    bool RecordCopies(StagingBuffer& staging, const UnityVulkanImage* images,
        const VkBufferImageCopy* regions, uint32_t count);

    IUnityGraphicsVulkan* m_unityVulkan = nullptr;
    VkDevice m_device = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties m_memoryProperties{};
    VulkanFunctions m_vk;

    // The plugin serializes renderer calls, including stream retirement.
    std::map<int, PendingUpload> m_pendingUploads;
    std::list<RecordedUpload> m_recordedUploads;
};

void RenderAPI_Vulkan::ProcessDeviceEvent(UnityGfxDeviceEventType type, IUnityInterfaces* interfaces)
{
    if (type == kUnityGfxDeviceEventShutdown)
    {
        Shutdown();
        return;
    }
    if (type != kUnityGfxDeviceEventInitialize || !interfaces || m_unityVulkan)
        return;

    auto* unityVulkan = interfaces->Get<IUnityGraphicsVulkan>();
    if (!unityVulkan || !unityVulkan->Instance || !unityVulkan->EnsureOutsideRenderPass ||
        !unityVulkan->AccessTexture || !unityVulkan->CommandRecordingState)
        return;

    const auto instance = unityVulkan->Instance();
    if (!instance.getInstanceProcAddr || !instance.instance || !instance.physicalDevice || !instance.device)
        return;

    const auto getDeviceProcAddr = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
        instance.getInstanceProcAddr(instance.instance, "vkGetDeviceProcAddr"));
    const auto getMemoryProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
        instance.getInstanceProcAddr(instance.instance, "vkGetPhysicalDeviceMemoryProperties"));
    if (!getDeviceProcAddr || !getMemoryProperties)
        return;

#define LOAD_DEVICE_FUNCTION(name) \
    if (!(m_vk.name = reinterpret_cast<PFN_##name>(getDeviceProcAddr(instance.device, #name)))) return
    LOAD_DEVICE_FUNCTION(vkCreateBuffer);
    LOAD_DEVICE_FUNCTION(vkDestroyBuffer);
    LOAD_DEVICE_FUNCTION(vkGetBufferMemoryRequirements);
    LOAD_DEVICE_FUNCTION(vkAllocateMemory);
    LOAD_DEVICE_FUNCTION(vkFreeMemory);
    LOAD_DEVICE_FUNCTION(vkBindBufferMemory);
    LOAD_DEVICE_FUNCTION(vkMapMemory);
    LOAD_DEVICE_FUNCTION(vkUnmapMemory);
    LOAD_DEVICE_FUNCTION(vkFlushMappedMemoryRanges);
    LOAD_DEVICE_FUNCTION(vkCmdCopyBufferToImage);
    LOAD_DEVICE_FUNCTION(vkDeviceWaitIdle);
#undef LOAD_DEVICE_FUNCTION

    m_unityVulkan = unityVulkan;
    m_device = instance.device;
    getMemoryProperties(instance.physicalDevice, &m_memoryProperties);

    if (m_unityVulkan->ConfigureEvent)
    {
        UnityVulkanPluginEventConfig config{};
        config.renderPassPrecondition = kUnityVulkanRenderPass_EnsureOutside;
        config.graphicsQueueAccess = kUnityVulkanGraphicsQueueAccess_DontCare;
        m_unityVulkan->ConfigureEvent(UZCV_RENDER_EVENT_UPDATE, &config);
    }
}

void RenderAPI_Vulkan::Shutdown()
{
    for (auto& entry : m_pendingUploads)
        DestroyStagingBuffer(entry.second.staging);
    m_pendingUploads.clear();

    if (m_device != VK_NULL_HANDLE && !m_recordedUploads.empty())
        m_vk.vkDeviceWaitIdle(m_device);
    for (auto& upload : m_recordedUploads)
        DestroyStagingBuffer(upload.staging);
    m_recordedUploads.clear();

    m_unityVulkan = nullptr;
    m_device = VK_NULL_HANDLE;
    m_memoryProperties = {};
    m_vk = {};
}

bool RenderAPI_Vulkan::CreateStagingBuffer(VkDeviceSize size, StagingBuffer& staging)
{
    VkBufferCreateInfo bufferInfo{};
    bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufferInfo.size = size;
    bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (m_vk.vkCreateBuffer(m_device, &bufferInfo, nullptr, &staging.buffer) != VK_SUCCESS)
    {
        staging.buffer = VK_NULL_HANDLE;
        return false;
    }

    VkMemoryRequirements requirements{};
    m_vk.vkGetBufferMemoryRequirements(m_device, staging.buffer, &requirements);

    uint32_t memoryType = m_memoryProperties.memoryTypeCount;
    for (uint32_t index = 0; index < m_memoryProperties.memoryTypeCount; ++index)
    {
        const auto flags = m_memoryProperties.memoryTypes[index].propertyFlags;
        if (!(requirements.memoryTypeBits & (1u << index)) || !(flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
            continue;
        if (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)
        {
            memoryType = index;
            staging.coherent = true;
            break;
        }
        if (memoryType == m_memoryProperties.memoryTypeCount)
            memoryType = index;
    }

    if (memoryType < m_memoryProperties.memoryTypeCount)
    {
        VkMemoryAllocateInfo memoryInfo{};
        memoryInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        memoryInfo.allocationSize = requirements.size;
        memoryInfo.memoryTypeIndex = memoryType;

        VkDeviceMemory memory = VK_NULL_HANDLE;
        if (m_vk.vkAllocateMemory(m_device, &memoryInfo, nullptr, &memory) == VK_SUCCESS)
        {
            staging.memory = memory;
            void* mapped = nullptr;
            if (m_vk.vkBindBufferMemory(m_device, staging.buffer, memory, 0) == VK_SUCCESS &&
                m_vk.vkMapMemory(m_device, memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS)
            {
                staging.mapped = mapped;
                return true;
            }
        }
    }

    DestroyStagingBuffer(staging);
    return false;
}

void RenderAPI_Vulkan::DestroyStagingBuffer(StagingBuffer& staging)
{
    if (staging.mapped)
        m_vk.vkUnmapMemory(m_device, staging.memory);
    if (staging.buffer != VK_NULL_HANDLE)
        m_vk.vkDestroyBuffer(m_device, staging.buffer, nullptr);
    if (staging.memory != VK_NULL_HANDLE)
        m_vk.vkFreeMemory(m_device, staging.memory, nullptr);
    staging = {};
}

bool RenderAPI_Vulkan::ValidateTexture(void* handle, const VkBufferImageCopy& region, VkFormat format, VkFormat alternateFormat)
{
    // Check transfer usage before asking Unity to transition to a transfer layout.
    UnityVulkanImage image{};
    return m_unityVulkan->AccessTexture(handle, UnityVulkanWholeImage, VK_IMAGE_LAYOUT_UNDEFINED, 0, 0,
               kUnityVulkanResourceAccess_ObserveOnly, &image) &&
        image.image != VK_NULL_HANDLE && (image.usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) &&
        image.type == VK_IMAGE_TYPE_2D && image.samples == VK_SAMPLE_COUNT_1_BIT &&
        image.extent.width == region.imageExtent.width && image.extent.height == region.imageExtent.height &&
        image.extent.depth == 1 &&
        (image.format == format || (alternateFormat != VK_FORMAT_UNDEFINED && image.format == alternateFormat));
}

bool RenderAPI_Vulkan::PrepareTexture(void* handle, UnityVulkanImage& image)
{
    return m_unityVulkan->AccessTexture(handle, UnityVulkanWholeImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
               VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
               kUnityVulkanResourceAccess_PipelineBarrier, &image) &&
        image.image != VK_NULL_HANDLE;
}

bool RenderAPI_Vulkan::RecordCopies(StagingBuffer& staging, const UnityVulkanImage* images,
    const VkBufferImageCopy* regions, uint32_t count)
{
    UnityVulkanRecordingState recording{};
    if (!m_unityVulkan->CommandRecordingState(&recording, kUnityVulkanGraphicsQueueAccess_DontCare) ||
        recording.commandBuffer == VK_NULL_HANDLE)
        return false;

    if (!staging.coherent)
    {
        // The whole allocation is mapped, so the flush covers complete non-coherent atoms.
        VkMappedMemoryRange range{};
        range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
        range.memory = staging.memory;
        range.size = VK_WHOLE_SIZE;
        if (m_vk.vkFlushMappedMemoryRanges(m_device, 1, &range) != VK_SUCCESS)
            return false;
    }

    // Reserve retirement storage before any command can reference the buffer.
    try
    {
        m_recordedUploads.push_back({staging, recording.currentFrameNumber});
    }
    catch (const std::bad_alloc&)
    {
        return false;
    }

    m_vk.vkUnmapMemory(m_device, staging.memory);
    m_recordedUploads.back().staging.mapped = nullptr;
    for (uint32_t i = 0; i < count; ++i)
        m_vk.vkCmdCopyBufferToImage(recording.commandBuffer, staging.buffer, images[i].image,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &regions[i]);
    staging = {};
    return true;
}

bool RenderAPI_Vulkan::UploadNV12TextureForStream(int streamIndex, void* yHandle, void* uvHandle, int width, int height,
    const uint8_t* yData, int yStride, const uint8_t* uvData, int uvStride)
{
    if (!m_unityVulkan || streamIndex < 0 || !yHandle || !uvHandle || !yData || !uvData || width <= 0 || height <= 0)
        return false;
    const int uvWidth = width / 2 + width % 2;
    const int uvHeight = height / 2 + height % 2;
    if (yStride < width || uvStride / 2 < uvWidth)
        return false;

    const size_t ySize = static_cast<size_t>(width) * height;
    const size_t uvOffset = (ySize + 3) & ~size_t{3};
    const size_t uvRowBytes = static_cast<size_t>(uvWidth) * 2;
    const VkBufferImageCopy regions[] = {ImageCopyRegion(width, height, 0), ImageCopyRegion(uvWidth, uvHeight, uvOffset)};

    m_unityVulkan->EnsureOutsideRenderPass();
    if (!ValidateTexture(yHandle, regions[0], VK_FORMAT_R8_UNORM) ||
        !ValidateTexture(uvHandle, regions[1], VK_FORMAT_R8G8_UNORM))
        return false;

    UnityVulkanImage images[2]{};
    if (!PrepareTexture(yHandle, images[0]) || !PrepareTexture(uvHandle, images[1]))
        return false;

    StagingBuffer staging;
    if (!CreateStagingBuffer(uvOffset + uvRowBytes * uvHeight, staging))
        return false;
    auto* bytes = static_cast<uint8_t*>(staging.mapped);
    for (size_t row = 0; row < static_cast<size_t>(height); ++row)
        std::memcpy(bytes + row * width, yData + row * yStride, width);
    for (size_t row = 0; row < static_cast<size_t>(uvHeight); ++row)
        std::memcpy(bytes + uvOffset + row * uvRowBytes, uvData + row * uvStride, uvRowBytes);

    const bool recorded = RecordCopies(staging, images, regions, 2);
    DestroyStagingBuffer(staging);
    return recorded;
}

void* RenderAPI_Vulkan::BeginModifyTextureForStream(int streamIndex, void* handle, int width, int height, int* pitch)
{
    if (!m_unityVulkan || streamIndex < 0 || !handle || !pitch ||
        width <= 0 || width > std::numeric_limits<int>::max() / 4 || height <= 0)
        return nullptr;
    if (!ValidateTexture(handle, ImageCopyRegion(width, height, 0), VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB))
        return nullptr;

    const int rowPitch = width * 4;
    try
    {
        auto [it, inserted] = m_pendingUploads.try_emplace(streamIndex);
        if (!inserted)
            return nullptr;
        auto& upload = it->second;
        if (!CreateStagingBuffer(static_cast<VkDeviceSize>(rowPitch) * height, upload.staging))
        {
            m_pendingUploads.erase(it);
            return nullptr;
        }
        upload.texture = handle;
        upload.width = width;
        upload.height = height;
        *pitch = rowPitch;
        return upload.staging.mapped;
    }
    catch (const std::bad_alloc&)
    {
        return nullptr;
    }
}

bool RenderAPI_Vulkan::EndModifyTextureForStream(int streamIndex, void* handle, int width, int height, int pitch, void* data)
{
    auto pending = m_pendingUploads.extract(streamIndex);
    if (pending.empty())
        return false;

    auto& upload = pending.mapped();
    bool recorded = false;
    if (handle == upload.texture && width == upload.width && height == upload.height &&
        pitch == width * 4 && data == upload.staging.mapped)
    {
        m_unityVulkan->EnsureOutsideRenderPass();
        const auto region = ImageCopyRegion(width, height, 0);
        UnityVulkanImage image{};
        if (ValidateTexture(handle, region, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB) &&
            PrepareTexture(handle, image))
            recorded = RecordCopies(upload.staging, &image, &region, 1);
    }
    DestroyStagingBuffer(upload.staging);
    return recorded;
}

void RenderAPI_Vulkan::RetireStreamUpload(int streamIndex)
{
    auto pending = m_pendingUploads.extract(streamIndex);
    if (!pending.empty())
        DestroyStagingBuffer(pending.mapped().staging);
}

void RenderAPI_Vulkan::ReleaseCompletedUploads(bool)
{
    if (m_recordedUploads.empty())
        return;

    UnityVulkanRecordingState recording{};
    if (!m_unityVulkan->CommandRecordingState(&recording, kUnityVulkanGraphicsQueueAccess_DontCare))
        return;

    m_recordedUploads.remove_if([&](RecordedUpload& upload)
    {
        if (upload.frameNumber > recording.safeFrameNumber)
            return false;
        DestroyStagingBuffer(upload.staging);
        return true;
    });
}
}

RenderAPI* CreateRenderAPI_Vulkan()
{
    return new RenderAPI_Vulkan();
}

#endif // SUPPORT_VULKAN
