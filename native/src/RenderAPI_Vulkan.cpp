#include "RenderAPI.h"
#include "PlatformBase.h"

#if SUPPORT_VULKAN

#define VK_NO_PROTOTYPES
#ifdef UZCV_CUDA_VULKAN
#define VK_USE_PLATFORM_WIN32_KHR
#endif
#include "Unity/IUnityGraphicsVulkan.h"

#include "UzcvInternal.h"

#include <cassert>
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

#ifdef UZCV_CUDA_VULKAN
constexpr auto externalHandleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
constexpr size_t externalSlotLimit = 3;

struct VulkanExternalSlot final : VulkanExternalMemorySlot
{
    const VulkanExternalMemoryCapability* owner = nullptr;
    std::weak_ptr<void> stream;
    int width = 0;
    int height = 0;
    bool retired = false;
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
};

class VulkanExternalMemoryPool final : public VulkanExternalMemoryCapability
{
public:
    VulkanExternalMemoryPool(VkDevice device, VulkanFunctions vk, VkPhysicalDeviceMemoryProperties properties,
        PFN_vkGetMemoryWin32HandleKHR exportMemory)
        : device_(device), vk_(vk), properties_(properties), exportMemory_(exportMemory) {}

    AcquireResult Acquire(const std::shared_ptr<void>& stream, int width, int height,
        std::shared_ptr<VulkanExternalMemorySlot>& slot) override;
    void Collect();
    void Shutdown();

private:
    bool Allocate(VulkanExternalSlot& slot);
    void Destroy(VulkanExternalSlot& slot);
    void CollectLocked();

    VkDevice device_;
    const VulkanFunctions vk_;
    const VkPhysicalDeviceMemoryProperties properties_;
    const PFN_vkGetMemoryWin32HandleKHR exportMemory_;
    std::mutex mutex_;
    std::list<std::shared_ptr<VulkanExternalSlot>> slots_;
};

VulkanExternalMemoryCapability::AcquireResult VulkanExternalMemoryPool::Acquire(
    const std::shared_ptr<void>& stream, int width, int height, std::shared_ptr<VulkanExternalMemorySlot>& slot)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (device_ == VK_NULL_HANDLE)
        return AcquireResult::Failed;

    size_t count = 0;
    for (auto& candidate : slots_)
    {
        if (candidate->retired || candidate->stream.owner_before(stream) || stream.owner_before(candidate->stream))
            continue;
        if (candidate->width != width || candidate->height != height)
        {
            candidate->retired = true;
            continue;
        }
        ++count;
        if (!slot && candidate.use_count() == 1)
            slot = candidate;
    }
    CollectLocked();
    assert(count <= externalSlotLimit);
    if (slot)
        return AcquireResult::Acquired;
    if (count >= externalSlotLimit)
        return AcquireResult::Busy;

    // Keep the allocation in the pool before creating any Vulkan handles.
    auto candidate = std::make_shared<VulkanExternalSlot>();
    candidate->owner = this;
    candidate->stream = stream;
    candidate->width = width;
    candidate->height = height;
    slots_.push_back(candidate);
    if (!Allocate(*candidate))
    {
        Destroy(*candidate);
        slots_.pop_back();
        return AcquireResult::Failed;
    }
    slot = std::move(candidate);
    return AcquireResult::Acquired;
}

bool VulkanExternalMemoryPool::Allocate(VulkanExternalSlot& slot)
{
    slot.uvOffset = (static_cast<VkDeviceSize>(slot.width) * slot.height + 3) & ~VkDeviceSize{3};
    const VkDeviceSize uvWidth = slot.width / 2 + slot.width % 2;
    const VkDeviceSize uvHeight = slot.height / 2 + slot.height % 2;

    VkExternalMemoryBufferCreateInfo external{};
    external.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO;
    external.handleTypes = externalHandleType;
    VkBufferCreateInfo buffer{};
    buffer.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    buffer.pNext = &external;
    buffer.size = slot.uvOffset + uvWidth * uvHeight * 2;
    buffer.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    buffer.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vk_.vkCreateBuffer(device_, &buffer, nullptr, &slot.buffer) != VK_SUCCESS)
        return false;

    VkMemoryRequirements requirements{};
    vk_.vkGetBufferMemoryRequirements(device_, slot.buffer, &requirements);
    uint32_t memoryType = 0;
    while (memoryType < properties_.memoryTypeCount)
    {
        if ((requirements.memoryTypeBits & (1u << memoryType)) &&
            (properties_.memoryTypes[memoryType].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
            break;
        ++memoryType;
    }
    if (memoryType == properties_.memoryTypeCount)
        return false;

    VkMemoryDedicatedAllocateInfo dedicated{};
    dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
    dedicated.buffer = slot.buffer;
    VkExportMemoryAllocateInfo exportInfo{};
    exportInfo.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO;
    exportInfo.pNext = &dedicated;
    exportInfo.handleTypes = externalHandleType;
    VkMemoryAllocateInfo memory{};
    memory.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    memory.pNext = &exportInfo;
    memory.allocationSize = requirements.size;
    memory.memoryTypeIndex = memoryType;
    if (vk_.vkAllocateMemory(device_, &memory, nullptr, &slot.memory) != VK_SUCCESS ||
        vk_.vkBindBufferMemory(device_, slot.buffer, slot.memory, 0) != VK_SUCCESS)
        return false;

    VkMemoryGetWin32HandleInfoKHR handleInfo{};
    handleInfo.sType = VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR;
    handleInfo.memory = slot.memory;
    handleInfo.handleType = externalHandleType;
    HANDLE handle = nullptr;
    if (exportMemory_(device_, &handleInfo, &handle) != VK_SUCCESS || !handle)
        return false;
    slot.exportHandle = handle;
    slot.allocationSize = requirements.size;
    slot.valid = true;
    return true;
}

void VulkanExternalMemoryPool::Destroy(VulkanExternalSlot& slot)
{
    std::lock_guard<std::mutex> lock(slot.mutex);
    slot.valid = false;
    slot.cudaMapping.reset();
    if (slot.exportHandle)
    {
        CloseHandle(slot.exportHandle);
        slot.exportHandle = nullptr;
    }
    if (slot.buffer != VK_NULL_HANDLE)
        vk_.vkDestroyBuffer(device_, slot.buffer, nullptr);
    if (slot.memory != VK_NULL_HANDLE)
        vk_.vkFreeMemory(device_, slot.memory, nullptr);
}

void VulkanExternalMemoryPool::CollectLocked()
{
    slots_.remove_if([this](const auto& slot)
    {
        if (slot.use_count() != 1 || (!slot->retired && !slot->stream.expired()))
            return false;
        Destroy(*slot);
        return true;
    });
}

void VulkanExternalMemoryPool::Collect()
{
    std::unique_lock<std::mutex> lock(mutex_, std::try_to_lock);
    if (lock.owns_lock())
        CollectLocked();
}

void VulkanExternalMemoryPool::Shutdown()
{
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& slot : slots_)
        Destroy(*slot);
    slots_.clear();
    device_ = VK_NULL_HANDLE;
}
#endif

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
#ifdef UZCV_CUDA_VULKAN
    CopyResult CopyVulkanNV12TextureForStream(const std::shared_ptr<VulkanExternalMemorySlot>& slot,
        void* yHandle, void* uvHandle, int width, int height) override;
    bool InitializeExternalMemory(const UnityVulkanInstance& instance, PFN_vkGetDeviceProcAddr getDeviceProcAddr);

    std::shared_ptr<VulkanExternalMemoryPool> m_externalMemory;
    std::list<std::pair<std::shared_ptr<VulkanExternalMemorySlot>, unsigned long long>> m_recordedExternalUploads;
    PFN_vkCmdPipelineBarrier m_pipelineBarrier = nullptr;
    uint32_t m_queueFamily = VK_QUEUE_FAMILY_IGNORED;
#endif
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
        config.flags = kUnityVulkanEventConfigFlag_EnsurePreviousFrameSubmission;
        m_unityVulkan->ConfigureEvent(UZCV_RENDER_EVENT_UPDATE, &config);
    }
#ifdef UZCV_CUDA_VULKAN
    if (!InitializeExternalMemory(instance, getDeviceProcAddr))
        OutputDebugStringA("UnityZeroCopyVideo: Vulkan external memory unavailable. Using staged uploads.\n");
#endif
}

#ifdef UZCV_CUDA_VULKAN
bool RenderAPI_Vulkan::InitializeExternalMemory(const UnityVulkanInstance& instance,
    PFN_vkGetDeviceProcAddr getDeviceProcAddr)
{
    const auto resolve = [&](const char* core, const char* extension)
    {
        const auto proc = instance.getInstanceProcAddr(instance.instance, core);
        return proc ? proc : instance.getInstanceProcAddr(instance.instance, extension);
    };
    const auto getProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
        resolve("vkGetPhysicalDeviceProperties2", "vkGetPhysicalDeviceProperties2KHR"));
    const auto getExternalProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceExternalBufferProperties>(
        resolve("vkGetPhysicalDeviceExternalBufferProperties", "vkGetPhysicalDeviceExternalBufferPropertiesKHR"));
    const auto exportMemory = reinterpret_cast<PFN_vkGetMemoryWin32HandleKHR>(
        getDeviceProcAddr(m_device, "vkGetMemoryWin32HandleKHR"));
    m_pipelineBarrier = reinterpret_cast<PFN_vkCmdPipelineBarrier>(getDeviceProcAddr(m_device, "vkCmdPipelineBarrier"));
    if (!exportMemory || !getProperties || !getExternalProperties || !m_pipelineBarrier ||
        instance.queueFamilyIndex == VK_QUEUE_FAMILY_IGNORED)
        return false;

    VkPhysicalDeviceExternalBufferInfo query{};
    query.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO;
    query.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    query.handleType = externalHandleType;
    VkExternalBufferProperties external{};
    external.sType = VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES;
    getExternalProperties(instance.physicalDevice, &query, &external);
    if (!(external.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT))
        return false;

    VkPhysicalDeviceIDProperties id{};
    id.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
    VkPhysicalDeviceProperties2 properties{};
    properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    properties.pNext = &id;
    getProperties(instance.physicalDevice, &properties);
    // Dedicated allocations are core in 1.1. On 1.0 the device must enable the KHR entry point.
    if (properties.properties.apiVersion < VK_API_VERSION_1_1 &&
        !getDeviceProcAddr(m_device, "vkGetBufferMemoryRequirements2KHR"))
        return false;

    try
    {
        m_externalMemory = std::make_shared<VulkanExternalMemoryPool>(m_device, m_vk, m_memoryProperties, exportMemory);
    }
    catch (const std::bad_alloc&)
    {
        return false;
    }
    static_assert(VK_UUID_SIZE == 16 && VK_LUID_SIZE == 8);
    std::memcpy(m_externalMemory->uuid.data(), id.deviceUUID, VK_UUID_SIZE);
    std::memcpy(m_externalMemory->luid.data(), id.deviceLUID, VK_LUID_SIZE);
    m_externalMemory->nodeMask = id.deviceNodeMask;
    m_externalMemory->luidValid = id.deviceLUIDValid && id.deviceNodeMask &&
        (id.deviceNodeMask & (id.deviceNodeMask - 1)) == 0;
    m_queueFamily = instance.queueFamilyIndex;
    SetVulkanExternalMemoryCapability(m_externalMemory);
    return true;
}
#endif

void RenderAPI_Vulkan::Shutdown()
{
    for (auto& entry : m_pendingUploads)
        DestroyStagingBuffer(entry.second.staging);
    m_pendingUploads.clear();

    bool hasOutstandingUploads = !m_recordedUploads.empty();
#ifdef UZCV_CUDA_VULKAN
    hasOutstandingUploads |= !m_recordedExternalUploads.empty();
#endif
    if (m_device != VK_NULL_HANDLE && hasOutstandingUploads)
        m_vk.vkDeviceWaitIdle(m_device);
#ifdef UZCV_CUDA_VULKAN
    if (m_externalMemory)
    {
        m_externalMemory->Shutdown();
        m_recordedExternalUploads.clear();
        m_externalMemory.reset();
    }
#endif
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

#ifdef UZCV_CUDA_VULKAN
RenderAPI::CopyResult RenderAPI_Vulkan::CopyVulkanNV12TextureForStream(
    const std::shared_ptr<VulkanExternalMemorySlot>& lease, void* yHandle, void* uvHandle, int width, int height)
{
    const auto& slot = static_cast<const VulkanExternalSlot&>(*lease);
    if (!m_externalMemory || slot.owner != m_externalMemory.get() || !yHandle || !uvHandle ||
        slot.width != width || slot.height != height)
        return CopyResult::Failed;

    UnityVulkanRecordingState recording{};
    if (!m_unityVulkan->CommandRecordingState(&recording, kUnityVulkanGraphicsQueueAccess_DontCare) ||
        recording.commandBuffer == VK_NULL_HANDLE)
        return CopyResult::Pending;

    const VkBufferImageCopy regions[] = {
        ImageCopyRegion(width, height, 0),
        ImageCopyRegion(width / 2 + width % 2, height / 2 + height % 2, slot.uvOffset)
    };
    m_unityVulkan->EnsureOutsideRenderPass();
    UnityVulkanImage images[2]{};
    if (!ValidateTexture(yHandle, regions[0], VK_FORMAT_R8_UNORM) ||
        !ValidateTexture(uvHandle, regions[1], VK_FORMAT_R8G8_UNORM) ||
        !PrepareTexture(yHandle, images[0]) || !PrepareTexture(uvHandle, images[1]))
        return CopyResult::Failed;

    if (!m_unityVulkan->CommandRecordingState(&recording, kUnityVulkanGraphicsQueueAccess_DontCare) ||
        recording.commandBuffer == VK_NULL_HANDLE)
        return CopyResult::Pending;
    try
    {
        m_recordedExternalUploads.emplace_back(lease, recording.currentFrameNumber);
    }
    catch (const std::bad_alloc&)
    {
        return CopyResult::Failed;
    }

    // CUDA stream completion precedes publication. Unity's frame fence covers the release back to CUDA.
    VkBufferMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
    barrier.dstQueueFamilyIndex = m_queueFamily;
    barrier.buffer = slot.buffer;
    barrier.size = VK_WHOLE_SIZE;
    m_pipelineBarrier(recording.commandBuffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 0, nullptr, 1, &barrier, 0, nullptr);
    for (uint32_t i = 0; i < 2; ++i)
        m_vk.vkCmdCopyBufferToImage(recording.commandBuffer, slot.buffer, images[i].image,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &regions[i]);
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    barrier.dstAccessMask = 0;
    barrier.srcQueueFamilyIndex = m_queueFamily;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
    m_pipelineBarrier(recording.commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
        0, 0, nullptr, 1, &barrier, 0, nullptr);
    return CopyResult::Submitted;
}
#endif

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
#ifdef UZCV_CUDA_VULKAN
    if (m_externalMemory)
        m_externalMemory->Collect();
#endif
}

void RenderAPI_Vulkan::ReleaseCompletedUploads(bool)
{
    bool hasOutstandingUploads = !m_recordedUploads.empty();
#ifdef UZCV_CUDA_VULKAN
    hasOutstandingUploads |= !m_recordedExternalUploads.empty();
#endif
    UnityVulkanRecordingState recording{};
    if (hasOutstandingUploads &&
        m_unityVulkan->CommandRecordingState(&recording, kUnityVulkanGraphicsQueueAccess_DontCare))
    {
        m_recordedUploads.remove_if([&](RecordedUpload& upload)
        {
            if (upload.frameNumber > recording.safeFrameNumber)
                return false;
            DestroyStagingBuffer(upload.staging);
            return true;
        });
#ifdef UZCV_CUDA_VULKAN
        m_recordedExternalUploads.remove_if([&](const auto& upload)
        {
            return upload.second <= recording.safeFrameNumber;
        });
#endif
    }
#ifdef UZCV_CUDA_VULKAN
    if (m_externalMemory)
        m_externalMemory->Collect();
#endif
}
}

RenderAPI* CreateRenderAPI_Vulkan()
{
    return new RenderAPI_Vulkan();
}

#endif // SUPPORT_VULKAN
