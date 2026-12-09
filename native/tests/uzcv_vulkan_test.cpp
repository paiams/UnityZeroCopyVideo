#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#include <windows.h>

#include "Unity/IUnityGraphics.h"
#include "Unity/IUnityGraphicsVulkan.h"
#include "uzcv_api.h"
#include "uzcv_test_fixtures.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace
{
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

[[noreturn]] void FailTest()
{
    // DLL teardown would join live decoder threads under the Windows loader lock.
    std::fflush(stderr);
    TerminateProcess(GetCurrentProcess(), EXIT_FAILURE);
    std::abort();
}

#define CHECK(expression) do { \
    if (!(expression)) { \
        std::fprintf(stderr, "%s failed at line %d\n", #expression, __LINE__); \
        FailTest(); \
    } \
} while (0)

#define CHECK_VK(call) do { \
    const VkResult result = (call); \
    if (result != VK_SUCCESS) { \
        std::fprintf(stderr, "%s returned VkResult %d at line %d\n", #call, result, __LINE__); \
        FailTest(); \
    } \
} while (0)

namespace MockUnity
{
UnityVulkanInstance instance{};
UnityVulkanRecordingState recording{};
IUnityGraphicsDeviceEventCallback deviceEvent = nullptr;
IUnityGraphics graphics{};
IUnityGraphicsVulkan graphicsVulkan{};
bool configured = false;

HMODULE loader = nullptr;
PFN_vkGetInstanceProcAddr getInstanceProcAddr = nullptr;
PFN_vkGetDeviceProcAddr getDeviceProcAddr = nullptr;
PFN_vkDestroyInstance destroyInstance = nullptr;

#define DEVICE_FUNCTIONS(X) \
    X(vkDestroyDevice) X(vkGetDeviceQueue) \
    X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkResetCommandPool) \
    X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) \
    X(vkCreateFence) X(vkDestroyFence) X(vkResetFences) X(vkWaitForFences) X(vkQueueSubmit) \
    X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) X(vkBindImageMemory) \
    X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory) \
    X(vkAllocateMemory) X(vkFreeMemory) X(vkMapMemory) X(vkUnmapMemory) \
    X(vkInvalidateMappedMemoryRanges) X(vkCmdPipelineBarrier) X(vkCmdCopyImageToBuffer) X(vkDeviceWaitIdle)

#define DECLARE(name) PFN_##name name = nullptr;
DEVICE_FUNCTIONS(DECLARE)
#undef DECLARE

VkPhysicalDeviceMemoryProperties memoryProperties{};
VkCommandPool commandPool = VK_NULL_HANDLE;
VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
VkFence frameFence = VK_NULL_HANDLE;
constexpr VkDeviceSize readbackCapacity = (128 * 128 + 192 * 192) * 3 / 2 + 64 * 64 * 4;
VkBuffer readback = VK_NULL_HANDLE;
VkDeviceMemory readbackMemory = VK_NULL_HANDLE;
std::unordered_map<VkImage, UnityVulkanImage> textures;

std::unordered_set<VkBuffer> stagingBuffers;
std::unordered_set<VkDeviceMemory> stagingMemories;
std::unordered_set<VkBuffer> externalBuffers;
std::mutex resourceMutex;
unsigned int deviceWaitIdleCalls = 0;
uint32_t deviceApiVersion = VK_API_VERSION_1_0;
bool selectedRtx3080 = false;
bool externalMemoryEnabled = false;

void CheckPluginResources(size_t external, size_t staged)
{
    std::lock_guard<std::mutex> lock(resourceMutex);
    CHECK(externalBuffers.size() == external);
    CHECK(stagingBuffers.size() == external + staged);
    CHECK(stagingMemories.size() == external + staged);
}

VkResult VKAPI_CALL TrackCreateBuffer(VkDevice device, const VkBufferCreateInfo* info,
    const VkAllocationCallbacks* allocator, VkBuffer* buffer)
{
    const auto result = vkCreateBuffer(device, info, allocator, buffer);
    if (result == VK_SUCCESS)
    {
        std::lock_guard<std::mutex> lock(resourceMutex);
        CHECK(stagingBuffers.insert(*buffer).second);
        for (auto* next = static_cast<const VkBaseInStructure*>(info->pNext); next; next = next->pNext)
        {
            if (next->sType == VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO)
                CHECK(externalBuffers.insert(*buffer).second);
        }
    }
    return result;
}

void VKAPI_CALL TrackDestroyBuffer(VkDevice device, VkBuffer buffer, const VkAllocationCallbacks* allocator)
{
    if (buffer != VK_NULL_HANDLE)
    {
        std::lock_guard<std::mutex> lock(resourceMutex);
        CHECK(stagingBuffers.erase(buffer) == 1);
        externalBuffers.erase(buffer);
    }
    vkDestroyBuffer(device, buffer, allocator);
}

VkResult VKAPI_CALL TrackAllocateMemory(VkDevice device, const VkMemoryAllocateInfo* info,
    const VkAllocationCallbacks* allocator, VkDeviceMemory* memory)
{
    const auto result = vkAllocateMemory(device, info, allocator, memory);
    if (result == VK_SUCCESS)
    {
        std::lock_guard<std::mutex> lock(resourceMutex);
        CHECK(stagingMemories.insert(*memory).second);
    }
    return result;
}

void VKAPI_CALL TrackFreeMemory(VkDevice device, VkDeviceMemory memory, const VkAllocationCallbacks* allocator)
{
    if (memory != VK_NULL_HANDLE)
    {
        std::lock_guard<std::mutex> lock(resourceMutex);
        CHECK(stagingMemories.erase(memory) == 1);
    }
    vkFreeMemory(device, memory, allocator);
}

VkResult VKAPI_CALL TrackDeviceWaitIdle(VkDevice device)
{
    ++deviceWaitIdleCalls;
    return vkDeviceWaitIdle(device);
}

PFN_vkVoidFunction VKAPI_CALL InstrumentedDeviceDispatch(VkDevice device, const char* name)
{
    // Only the plugin uses these wrappers. The mock uses the loader's dispatch.
#define INTERCEPT(command, wrapper) \
    if (std::strcmp(name, #command) == 0) return reinterpret_cast<PFN_vkVoidFunction>(wrapper)
    INTERCEPT(vkCreateBuffer, TrackCreateBuffer);
    INTERCEPT(vkDestroyBuffer, TrackDestroyBuffer);
    INTERCEPT(vkAllocateMemory, TrackAllocateMemory);
    INTERCEPT(vkFreeMemory, TrackFreeMemory);
    INTERCEPT(vkDeviceWaitIdle, TrackDeviceWaitIdle);
#undef INTERCEPT
    return getDeviceProcAddr(device, name);
}

PFN_vkVoidFunction VKAPI_CALL InstrumentedInstanceDispatch(VkInstance vkInstance, const char* name)
{
    if (std::strcmp(name, "vkGetDeviceProcAddr") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(InstrumentedDeviceDispatch);
    return getInstanceProcAddr(vkInstance, name);
}

template<typename Function>
Function InstanceFunction(const char* name)
{
    const auto function = reinterpret_cast<Function>(getInstanceProcAddr(instance.instance, name));
    CHECK(function);
    return function;
}

bool SelectPhysicalDevice(const std::vector<VkPhysicalDevice>& devices)
{
    const auto getProperties = InstanceFunction<PFN_vkGetPhysicalDeviceProperties>("vkGetPhysicalDeviceProperties");
    const auto getQueueFamilies = InstanceFunction<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
        "vkGetPhysicalDeviceQueueFamilyProperties");
    int bestRank = 0;
    VkPhysicalDeviceProperties selected{};
    for (auto device : devices)
    {
        VkPhysicalDeviceProperties properties{};
        getProperties(device, &properties);
        const int rank = std::strcmp(properties.deviceName, "NVIDIA GeForce RTX 3080") == 0 ? 3 :
            (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 2 : 1);
        if (rank <= bestRank)
            continue;

        uint32_t familyCount = 0;
        getQueueFamilies(device, &familyCount, nullptr);
        std::vector<VkQueueFamilyProperties> families(familyCount);
        getQueueFamilies(device, &familyCount, families.data());
        for (uint32_t i = 0; i < familyCount; ++i)
        {
            if (families[i].queueCount == 0 || !(families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT))
                continue;
            instance.physicalDevice = device;
            instance.queueFamilyIndex = i;
            selected = properties;
            bestRank = rank;
            break;
        }
    }
    if (bestRank > 0)
    {
        deviceApiVersion = selected.apiVersion;
        selectedRtx3080 = bestRank == 3;
        std::printf("Vulkan device: %s\n", selected.deviceName);
    }
    return bestRank > 0;
}

VkDeviceMemory Allocate(const VkMemoryRequirements& requirements, VkMemoryPropertyFlags flags)
{
    for (uint32_t i = 0; i < memoryProperties.memoryTypeCount; ++i)
    {
        if ((requirements.memoryTypeBits & (1u << i)) &&
            (memoryProperties.memoryTypes[i].propertyFlags & flags) == flags)
        {
            const VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, requirements.size, i};
            VkDeviceMemory memory = VK_NULL_HANDLE;
            CHECK_VK(vkAllocateMemory(instance.device, &info, nullptr, &memory));
            return memory;
        }
    }
    std::fprintf(stderr, "No Vulkan memory type matches flags 0x%x\n", flags);
    FailTest();
}

bool SupportsExternalMemory()
{
    const auto enumerateExtensions = InstanceFunction<PFN_vkEnumerateDeviceExtensionProperties>(
        "vkEnumerateDeviceExtensionProperties");
    uint32_t count = 0;
    CHECK_VK(enumerateExtensions(instance.physicalDevice, nullptr, &count, nullptr));
    std::vector<VkExtensionProperties> extensions(count);
    CHECK_VK(enumerateExtensions(instance.physicalDevice, nullptr, &count, extensions.data()));
    for (uint32_t i = 0; i < count; ++i)
    {
        if (std::strcmp(extensions[i].extensionName, VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME) == 0)
            return true;
    }
    return false;
}

void InitializeVulkan(bool requestExternalMemory)
{
    loader = LoadLibraryA("vulkan-1.dll");
    CHECK(loader);
    getInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(loader, "vkGetInstanceProcAddr"));
    CHECK(getInstanceProcAddr);
    uint32_t loaderVersion = VK_API_VERSION_1_0;
    const auto enumerateVersion = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
        getInstanceProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceVersion"));
    if (enumerateVersion)
        CHECK_VK(enumerateVersion(&loaderVersion));
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.apiVersion = loaderVersion >= VK_API_VERSION_1_1 ? VK_API_VERSION_1_1 : VK_API_VERSION_1_0;
    VkInstanceCreateInfo instanceInfo{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    instanceInfo.pApplicationInfo = &application;
    const auto createInstance = InstanceFunction<PFN_vkCreateInstance>("vkCreateInstance");
    CHECK_VK(createInstance(&instanceInfo, nullptr, &instance.instance));
    destroyInstance = InstanceFunction<PFN_vkDestroyInstance>("vkDestroyInstance");
    instance.getInstanceProcAddr = InstrumentedInstanceDispatch;

    const auto enumerate = InstanceFunction<PFN_vkEnumeratePhysicalDevices>("vkEnumeratePhysicalDevices");
    uint32_t deviceCount = 0;
    CHECK_VK(enumerate(instance.instance, &deviceCount, nullptr));
    CHECK(deviceCount > 0);
    std::vector<VkPhysicalDevice> devices(deviceCount);
    CHECK_VK(enumerate(instance.instance, &deviceCount, devices.data()));
    devices.resize(deviceCount);
    CHECK(SelectPhysicalDevice(devices));
    InstanceFunction<PFN_vkGetPhysicalDeviceMemoryProperties>("vkGetPhysicalDeviceMemoryProperties")(
        instance.physicalDevice, &memoryProperties);

    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queueInfo{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queueInfo.queueFamilyIndex = instance.queueFamilyIndex;
    queueInfo.queueCount = 1;
    queueInfo.pQueuePriorities = &priority;
    VkDeviceCreateInfo deviceInfo{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    const char* extensions[] = {VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME};
    externalMemoryEnabled = requestExternalMemory && application.apiVersion >= VK_API_VERSION_1_1 &&
        deviceApiVersion >= VK_API_VERSION_1_1 && SupportsExternalMemory();
    if (externalMemoryEnabled)
    {
        deviceInfo.enabledExtensionCount = 1;
        deviceInfo.ppEnabledExtensionNames = extensions;
    }
    deviceInfo.queueCreateInfoCount = 1;
    deviceInfo.pQueueCreateInfos = &queueInfo;
    const auto createDevice = InstanceFunction<PFN_vkCreateDevice>("vkCreateDevice");
    CHECK_VK(createDevice(instance.physicalDevice, &deviceInfo, nullptr, &instance.device));
    getDeviceProcAddr = InstanceFunction<PFN_vkGetDeviceProcAddr>("vkGetDeviceProcAddr");
    CHECK((getDeviceProcAddr(instance.device, "vkGetMemoryWin32HandleKHR") != nullptr) == externalMemoryEnabled);

#define LOAD(name) name = reinterpret_cast<PFN_##name>(getDeviceProcAddr(instance.device, #name)); CHECK(name);
    DEVICE_FUNCTIONS(LOAD)
#undef LOAD
#undef DEVICE_FUNCTIONS

    vkGetDeviceQueue(instance.device, instance.queueFamilyIndex, 0, &instance.graphicsQueue);
    const VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, 0,
        instance.queueFamilyIndex};
    CHECK_VK(vkCreateCommandPool(instance.device, &poolInfo, nullptr, &commandPool));
    const VkCommandBufferAllocateInfo commandInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr,
        commandPool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    CHECK_VK(vkAllocateCommandBuffers(instance.device, &commandInfo, &commandBuffer));
    const VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    CHECK_VK(vkCreateFence(instance.device, &fenceInfo, nullptr, &frameFence));

    VkBufferCreateInfo readbackInfo{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    readbackInfo.size = readbackCapacity;
    readbackInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    CHECK_VK(vkCreateBuffer(instance.device, &readbackInfo, nullptr, &readback));
    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(instance.device, readback, &requirements);
    readbackMemory = Allocate(requirements, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    CHECK_VK(vkBindBufferMemory(instance.device, readback, readbackMemory, 0));
}

VkImage CreateTexture(VkFormat format, uint32_t size)
{
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = {size, size, 1};
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    UnityVulkanImage texture{};
    CHECK_VK(vkCreateImage(instance.device, &info, nullptr, &texture.image));
    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(instance.device, texture.image, &requirements);
    texture.memory.memory = Allocate(requirements, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    CHECK_VK(vkBindImageMemory(instance.device, texture.image, texture.memory.memory, 0));
    texture.layout = info.initialLayout;
    texture.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    texture.usage = info.usage;
    texture.format = info.format;
    texture.extent = info.extent;
    texture.tiling = info.tiling;
    texture.type = info.imageType;
    texture.samples = info.samples;
    texture.layers = 1;
    texture.mipCount = 1;
    textures.emplace(texture.image, texture);
    return texture.image;
}

void Transition(UnityVulkanImage& texture, VkImageLayout layout, VkPipelineStageFlags stage, VkAccessFlags access)
{
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    VkPipelineStageFlags sourceStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    switch (texture.layout)
    {
    case VK_IMAGE_LAYOUT_UNDEFINED:
        sourceStage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
        break;
    case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        break;
    case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        break;
    default:
        CHECK(false);
    }
    barrier.dstAccessMask = access;
    barrier.oldLayout = texture.layout;
    barrier.newLayout = layout;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = texture.image;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(recording.commandBuffer, sourceStage, stage, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    texture.layout = layout;
}

bool UNITY_INTERFACE_API AccessTexture(void* nativeTexture, const VkImageSubresource* subresource,
    VkImageLayout layout, VkPipelineStageFlags stage, VkAccessFlags access, UnityVulkanResourceAccessMode mode,
    UnityVulkanImage* output)
{
    const auto found = textures.find(reinterpret_cast<VkImage>(nativeTexture));
    CHECK(found != textures.end() && subresource == UnityVulkanWholeImage);
    auto& texture = found->second;
    if (mode == kUnityVulkanResourceAccess_PipelineBarrier)
    {
        CHECK(recording.commandBuffer != VK_NULL_HANDLE);
        Transition(texture, layout, stage, access);
    }
    else
        CHECK(mode == kUnityVulkanResourceAccess_ObserveOnly);
    *output = texture;
    return true;
}

IUnityInterfaces Initialize(bool requestExternalMemory)
{
    InitializeVulkan(requestExternalMemory);
    graphics.GetRenderer = [] { return kUnityGfxRendererVulkan; };
    graphics.RegisterDeviceEventCallback = [](IUnityGraphicsDeviceEventCallback callback) { deviceEvent = callback; };
    graphics.UnregisterDeviceEventCallback = [](IUnityGraphicsDeviceEventCallback callback) {
        CHECK(deviceEvent == callback);
        deviceEvent = nullptr;
    };
    graphicsVulkan.Instance = [] { return instance; };
    graphicsVulkan.ConfigureEvent = [](int id, const UnityVulkanPluginEventConfig* config) {
        CHECK(id == UZCV_RENDER_EVENT_UPDATE);
        CHECK(config->renderPassPrecondition == kUnityVulkanRenderPass_EnsureOutside);
        CHECK(config->graphicsQueueAccess == kUnityVulkanGraphicsQueueAccess_DontCare);
        configured = true;
    };
    graphicsVulkan.CommandRecordingState = [](UnityVulkanRecordingState* state, UnityVulkanGraphicsQueueAccess access) {
        CHECK(access == kUnityVulkanGraphicsQueueAccess_DontCare);
        *state = recording;
        return state->commandBuffer != VK_NULL_HANDLE;
    };
    graphicsVulkan.AccessTexture = AccessTexture;
    graphicsVulkan.EnsureOutsideRenderPass = [] {
        CHECK(recording.commandBuffer != VK_NULL_HANDLE && recording.renderPass == VK_NULL_HANDLE);
    };

    IUnityInterfaces interfaces{};
    interfaces.GetInterface = [](UnityInterfaceGUID guid) -> IUnityInterface* {
        if (guid == GetUnityInterfaceGUID<IUnityGraphics>())
            return &graphics;
        if (guid == GetUnityInterfaceGUID<IUnityGraphicsVulkan>())
            return &graphicsVulkan;
        return nullptr;
    };
    return interfaces;
}

void BeginCommands()
{
    CHECK(recording.commandBuffer == VK_NULL_HANDLE);
    CHECK_VK(vkResetCommandPool(instance.device, commandPool, 0));
    const VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
        VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    CHECK_VK(vkBeginCommandBuffer(commandBuffer, &begin));
    recording.commandBuffer = commandBuffer;
    recording.subPassIndex = -1;
}

void BeginFrame()
{
    BeginCommands();
    ++recording.currentFrameNumber;
}

void SubmitAndWait()
{
    CHECK_VK(vkEndCommandBuffer(commandBuffer));
    recording.commandBuffer = VK_NULL_HANDLE;
    CHECK_VK(vkResetFences(instance.device, 1, &frameFence));
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &commandBuffer;
    CHECK_VK(vkQueueSubmit(instance.graphicsQueue, 1, &submit, frameFence));
    CHECK_VK(vkWaitForFences(instance.device, 1, &frameFence, VK_TRUE, 10'000'000'000ULL));
}

struct PixelCheck
{
    const char* name;
    VkImage image;
    std::initializer_list<int> channels;
    int tolerance = 0;
};

void SubmitAndCheckPixels(std::initializer_list<PixelCheck> checks)
{
    // Complete Unity's upload submission before recording the test's readback.
    SubmitAndWait();
    BeginCommands();
    VkDeviceSize offset = 0;
    for (const auto& check : checks)
    {
        auto& texture = textures.at(check.image);
        CHECK(texture.layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        Transition(texture, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_TRANSFER_READ_BIT);
        VkBufferImageCopy region{};
        region.bufferOffset = offset;
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = texture.extent;
        offset += static_cast<VkDeviceSize>(texture.extent.width) * texture.extent.height * check.channels.size();
        CHECK(offset <= readbackCapacity);
        vkCmdCopyImageToBuffer(commandBuffer, texture.image, texture.layout, readback, 1, &region);
    }
    const VkMemoryBarrier hostRead{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
        0, 1, &hostRead, 0, nullptr, 0, nullptr);
    SubmitAndWait();

    void* mapped = nullptr;
    CHECK_VK(vkMapMemory(instance.device, readbackMemory, 0, VK_WHOLE_SIZE, 0, &mapped));
    const VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, readbackMemory, 0, VK_WHOLE_SIZE};
    CHECK_VK(vkInvalidateMappedMemoryRanges(instance.device, 1, &range));
    auto* bytes = static_cast<const uint8_t*>(mapped);
    for (const auto& check : checks)
    {
        const auto extent = textures.at(check.image).extent;
        for (uint32_t pixel = 0; pixel < extent.width * extent.height; ++pixel)
        {
            for (const int expected : check.channels)
            {
                const int actual = *bytes++;
                if (std::abs(actual - expected) > check.tolerance)
                {
                    std::fprintf(stderr, "%s pixel %u: got %d, expected %d (tolerance %d)\n",
                        check.name, pixel, actual, expected, check.tolerance);
                    FailTest();
                }
            }
        }
    }
    vkUnmapMemory(instance.device, readbackMemory);
}

void Shutdown()
{
    vkDestroyCommandPool(instance.device, commandPool, nullptr);
    vkDestroyFence(instance.device, frameFence, nullptr);
    for (const auto& entry : textures)
    {
        vkDestroyImage(instance.device, entry.first, nullptr);
        vkFreeMemory(instance.device, entry.second.memory.memory, nullptr);
    }
    vkDestroyBuffer(instance.device, readback, nullptr);
    vkFreeMemory(instance.device, readbackMemory, nullptr);
    vkDestroyDevice(instance.device, nullptr);
    destroyInstance(instance.instance, nullptr);
    FreeLibrary(loader);
    textures.clear();
    instance = {};
    recording = {};
    configured = false;
    deviceWaitIdleCalls = 0;
}
}

struct AccessUnit
{
    uzcv_codec_t codec;
    uint32_t size;
    const uint8_t* bytes;
    size_t byteCount;
};

const AccessUnit red{UZCV_CODEC_H264, 128, kH264Red, sizeof(kH264Red)};
const AccessUnit blue{UZCV_CODEC_HEVC, 128, kHevcBlue, sizeof(kHevcBlue)};
const AccessUnit green{UZCV_CODEC_H264, 64, kH264Green, sizeof(kH264Green)};

uzcv_stream_stats_t Stats(uzcv_stream_t stream)
{
    uzcv_stream_stats_t stats{};
    CHECK(uzcv_get_stats(stream, &stats) == UZCV_OK);
    return stats;
}

struct VideoStream
{
    uzcv_stream_t handle = UZCV_INVALID_STREAM;
    VkImage primary = VK_NULL_HANDLE;
    VkImage chroma = VK_NULL_HANDLE;
};

VideoStream CreateStream(const AccessUnit& unit, uzcv_output_format_t format,
    uzcv_backend_t backend, bool zeroCopy)
{
    const uzcv_stream_config_t config{sizeof(config), unit.codec, backend, format, zeroCopy, 0};
    VideoStream stream{};
    stream.handle = uzcv_create_stream(&config);
    CHECK(stream.handle > 0);
    if (format == UZCV_FORMAT_NV12)
    {
        stream.primary = MockUnity::CreateTexture(VK_FORMAT_R8_UNORM, unit.size);
        stream.chroma = MockUnity::CreateTexture(VK_FORMAT_R8G8_UNORM, unit.size / 2);
        CHECK(uzcv_set_nv12_textures(stream.handle, reinterpret_cast<void*>(stream.primary),
            reinterpret_cast<void*>(stream.chroma), unit.size, unit.size) == UZCV_OK);
    }
    else
    {
        stream.primary = MockUnity::CreateTexture(VK_FORMAT_R8G8B8A8_UNORM, unit.size);
        CHECK(uzcv_set_rgba_texture(stream.handle, reinterpret_cast<void*>(stream.primary),
            unit.size, unit.size) == UZCV_OK);
    }
    return stream;
}

void Push(const VideoStream& stream, const AccessUnit& unit, int64_t pts)
{
    CHECK(uzcv_push_packet(stream.handle, unit.bytes, unit.byteCount, pts, 0) == UZCV_OK);
}

VideoStream CreateAndPush(const AccessUnit& unit, uzcv_output_format_t format,
    uzcv_backend_t backend = UZCV_BACKEND_SOFTWARE, bool zeroCopy = false)
{
    const auto stream = CreateStream(unit, format, backend, zeroCopy);
    Push(stream, unit, 0);
    Push(stream, unit, UZCV_PTS_UNKNOWN);
    return stream;
}

template<typename Predicate>
uzcv_stream_stats_t WaitForStats(uzcv_stream_t stream, Predicate ready)
{
    const auto deadline = Clock::now() + 10s;
    uzcv_stream_stats_t stats{};
    do
    {
        stats = Stats(stream);
        if (ready(stats))
            return stats;
        std::this_thread::sleep_for(2ms);
    } while (Clock::now() < deadline);
    std::fprintf(stderr, "Timed out waiting for stream %d (backend=%d, decoded=%llu, rendered=%llu, dropped=%llu, queued=%d)\n",
        stream, stats.active_backend, static_cast<unsigned long long>(stats.frames_decoded),
        static_cast<unsigned long long>(stats.frames_rendered), static_cast<unsigned long long>(stats.frames_dropped),
        stats.queued_frames);
    FailTest();
}

void WaitForDecode(uzcv_stream_t stream)
{
    WaitForStats(stream, [](const auto& stats) { return stats.queued_frames > 0; });
}

void RenderUpdate(UnityRenderingEvent render)
{
    render(UZCV_RENDER_EVENT_UPDATE);
    CHECK(MockUnity::deviceWaitIdleCalls == 0);
}

void TestMultiStreamUploads(UnityRenderingEvent render)
{
    const auto redStream = CreateAndPush(red, UZCV_FORMAT_NV12);
    const auto blueStream = CreateAndPush(blue, UZCV_FORMAT_NV12);
    const auto greenStream = CreateAndPush(green, UZCV_FORMAT_RGBA);
    const auto streams = {redStream.handle, blueStream.handle, greenStream.handle};
    for (const auto handle : streams)
        WaitForDecode(handle);

    MockUnity::BeginFrame();
    RenderUpdate(render);
    for (const auto handle : streams)
        CHECK(Stats(handle).frames_rendered == 1);
    MockUnity::SubmitAndCheckPixels({
        {"red Y", redStream.primary, {81}}, {"red UV", redStream.chroma, {90, 240}},
        {"blue Y", blueStream.primary, {41}}, {"blue UV", blueStream.chroma, {240, 110}},
        {"green RGBA", greenStream.primary, {0, 109, 0, 255}, 3},
    });
    for (const auto handle : streams)
        uzcv_destroy_stream(handle);
    CHECK(MockUnity::deviceWaitIdleCalls == 0);
    MockUnity::recording.safeFrameNumber = MockUnity::recording.currentFrameNumber;
    std::puts("Vulkan readback passed for two NV12 streams and one RGBA stream (0 vkDeviceWaitIdle calls)");
}

uzcv_stream_t TestDeferredRetirement(UnityRenderingEvent render)
{
    MockUnity::BeginFrame();
    RenderUpdate(render);
    CHECK(MockUnity::stagingBuffers.empty() && MockUnity::stagingMemories.empty());

    const auto stream = CreateAndPush(green, UZCV_FORMAT_RGBA);
    WaitForDecode(stream.handle);
    RenderUpdate(render);
    CHECK(Stats(stream.handle).frames_rendered == 1);
    const auto submittedFrame = MockUnity::recording.currentFrameNumber;
    CHECK(MockUnity::recording.safeFrameNumber < submittedFrame);
    const auto buffers = MockUnity::stagingBuffers.size();
    const auto memories = MockUnity::stagingMemories.size();
    CHECK(buffers > 0 && memories > 0);

    const auto destroyStart = Clock::now();
    uzcv_destroy_stream(stream.handle);
    const auto destroyTime = Clock::now() - destroyStart;
    CHECK(destroyTime < 500ms);
    CHECK(MockUnity::deviceWaitIdleCalls == 0);
    CHECK(MockUnity::stagingBuffers.size() == buffers && MockUnity::stagingMemories.size() == memories);
    uzcv_stream_stats_t stale{};
    CHECK(uzcv_get_stats(stream.handle, &stale) == UZCV_E_INVALID_STREAM);
    RenderUpdate(render);
    CHECK(MockUnity::stagingBuffers.size() == buffers && MockUnity::stagingMemories.size() == memories);

    MockUnity::SubmitAndCheckPixels({{"retired green RGBA", stream.primary, {0, 109, 0, 255}, 3}});
    MockUnity::recording.safeFrameNumber = submittedFrame;
    MockUnity::BeginFrame();
    RenderUpdate(render);
    CHECK(MockUnity::stagingBuffers.empty() && MockUnity::stagingMemories.empty());
    std::printf("Vulkan staging survived destroy in %.3f ms (buffers=%zu, memories=%zu) and retired after frame %llu fence\n",
        std::chrono::duration<double, std::milli>(destroyTime).count(), buffers, memories, submittedFrame);

    const auto replacement = CreateAndPush(red, UZCV_FORMAT_NV12);
    CHECK(replacement.handle > stream.handle);
    WaitForDecode(replacement.handle);
    RenderUpdate(render);
    CHECK(Stats(replacement.handle).frames_rendered == 1);
    MockUnity::SubmitAndCheckPixels({
        {"replacement red Y", replacement.primary, {81}}, {"replacement red UV", replacement.chroma, {90, 240}},
    });
    CHECK(!MockUnity::stagingBuffers.empty() && !MockUnity::stagingMemories.empty());
    CHECK(MockUnity::deviceWaitIdleCalls == 0);
    return replacement.handle;
}

void TestStagedNV12(UnityRenderingEvent render, bool requestZeroCopy)
{
    MockUnity::CheckPluginResources(0, 0);
    const auto stream = CreateAndPush(red, UZCV_FORMAT_NV12, UZCV_BACKEND_AUTO, requestZeroCopy);
    WaitForDecode(stream.handle);
    MockUnity::BeginFrame();
    RenderUpdate(render);
    const auto stats = Stats(stream.handle);
    CHECK(stats.frames_rendered == 1 && stats.zero_copy_active == 0);
    MockUnity::CheckPluginResources(0, 1);
    MockUnity::SubmitAndCheckPixels({
        {"staged red Y", stream.primary, {81}}, {"staged red UV", stream.chroma, {90, 240}},
    });
    uzcv_destroy_stream(stream.handle);
    CHECK(MockUnity::deviceWaitIdleCalls == 0);
    MockUnity::recording.safeFrameNumber = MockUnity::recording.currentFrameNumber;
    MockUnity::BeginFrame();
    RenderUpdate(render);
    MockUnity::CheckPluginResources(0, 0);
    MockUnity::SubmitAndWait();
    std::printf("Vulkan CPU-staged NV12 passed (external_memory_win32=%d, enable_zero_copy=%d, zero_copy_active=%d)\n",
        MockUnity::externalMemoryEnabled, requestZeroCopy, stats.zero_copy_active);
}

#ifdef UZCV_CUDA_VULKAN
// One 192x192 Main-profile IDR, large enough for NVDEC. FFmpeg software decode yields Y=41, U=240, V=110.
constexpr uint8_t kHevcBlue192[] = {
    0, 0, 0, 1, 64, 1, 12, 1, 255, 255, 1, 96, 0, 0, 3, 0, 144, 0, 0, 3, 0, 0, 3, 0, 90, 153, 192, 144,
    0, 0, 0, 1, 66, 1, 1, 1, 96, 0, 0, 3, 0, 144, 0, 0, 3, 0, 0, 3, 0, 90, 160, 24, 32, 48, 89, 102, 116,
    164, 33, 25, 27, 245, 12, 4, 4, 0, 0, 3, 0, 4, 0, 0, 3, 0, 5, 128, 23, 121, 68, 0, 2, 73, 240, 0, 0,
    244, 36, 4, 0, 0, 0, 1, 68, 1, 192, 165, 124, 12, 201, 0, 0, 0, 1, 78, 1, 1, 3, 0, 0, 10, 128, 0, 0,
    0, 1, 38, 1, 175, 6, 120, 148, 216, 186, 175, 247, 114, 255, 239, 127, 197, 253, 255, 255, 239, 86,
    127, 47, 242, 41, 232, 227, 122, 197, 125, 201, 135, 176, 150, 57, 166, 204, 0, 0, 3, 0, 0, 3, 0, 0,
    3, 0, 0, 3, 0, 1, 151,
};
const AccessUnit blue192{UZCV_CODEC_HEVC, 192, kHevcBlue192, sizeof(kHevcBlue192)};

void TestCudaVulkanUploads(UnityRenderingEvent render)
{
    const auto h264 = CreateStream(red, UZCV_FORMAT_NV12, UZCV_BACKEND_CUDA, true);
    const auto hevc = CreateStream(blue192, UZCV_FORMAT_NV12, UZCV_BACKEND_CUDA, true);
    const auto streams = {h264.handle, hevc.handle};
    const auto pushBoth = [&](int64_t pts) {
        Push(h264, red, pts);
        Push(hevc, blue192, pts);
    };
    const auto checkReadback = [&] {
        MockUnity::SubmitAndCheckPixels({
            {"CUDA H.264 Y", h264.primary, {81}}, {"CUDA H.264 UV", h264.chroma, {90, 240}},
            {"CUDA HEVC Y", hevc.primary, {41}}, {"CUDA HEVC UV", hevc.chroma, {240, 110}},
        });
    };
    const auto recordCopies = [&](uint64_t framesRendered) {
        for (const auto handle : streams)
            WaitForDecode(handle);
        MockUnity::BeginFrame();
        RenderUpdate(render);
        for (const auto handle : streams)
        {
            const auto stats = Stats(handle);
            CHECK(stats.frames_rendered == framesRendered);
            CHECK(stats.active_backend == UZCV_BACKEND_CUDA && stats.zero_copy_active == 1);
        }
    };

    // HEVC retains the first IDR until the next access unit arrives.
    Push(hevc, blue192, 0);
    // Keep all three leases per stream unsafe even after the test's readback fence signals.
    const auto firstFrame = MockUnity::recording.currentFrameNumber + 1;
    for (uint64_t frame = 1; frame <= 3; ++frame)
    {
        pushBoth(frame * 40000);
        recordCopies(frame);
        MockUnity::CheckPluginResources(frame * streams.size(), 0);
        checkReadback();
    }
    CHECK(MockUnity::recording.safeFrameNumber < firstFrame);
    pushBoth(160000);
    for (const auto handle : streams)
    {
        const auto stats = WaitForStats(handle, [](const auto& stats) { return stats.frames_dropped > 0; });
        CHECK(stats.queued_frames == 0 && stats.frames_rendered == 3);
    }
    MockUnity::CheckPluginResources(6, 0);

    MockUnity::recording.safeFrameNumber = firstFrame;
    MockUnity::BeginFrame();
    RenderUpdate(render);
    MockUnity::SubmitAndWait();
    pushBoth(200000);
    recordCopies(4);
    MockUnity::CheckPluginResources(6, 0);

    // Destroy before the final copy is submitted. Its external buffers must remain valid.
    const auto destroyStart = Clock::now();
    for (const auto handle : streams)
        uzcv_destroy_stream(handle);
    const auto destroyTime = Clock::now() - destroyStart;
    CHECK(destroyTime < 500ms);
    CHECK(MockUnity::deviceWaitIdleCalls == 0);
    MockUnity::CheckPluginResources(6, 0);
    checkReadback();
    MockUnity::recording.safeFrameNumber = MockUnity::recording.currentFrameNumber;
    MockUnity::BeginFrame();
    RenderUpdate(render);
    MockUnity::CheckPluginResources(0, 0);
    MockUnity::SubmitAndWait();
    std::printf("Vulkan H.264 + HEVC: active_backend=CUDA, zero_copy_active=1, 4 frames each, "
        "0 vkDeviceWaitIdle calls, destroyed both streams in %.3f ms\n",
        std::chrono::duration<double, std::milli>(destroyTime).count());
}
#endif
}

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const auto module = GetModuleHandleW(L"UnityZeroCopyVideo.dll");
    CHECK(module);
    const auto load = reinterpret_cast<decltype(&UnityPluginLoad)>(GetProcAddress(module, "UnityPluginLoad"));
    const auto unload = reinterpret_cast<decltype(&UnityPluginUnload)>(GetProcAddress(module, "UnityPluginUnload"));
    CHECK(load && unload);
    const auto loadPlugin = [&](IUnityInterfaces& interfaces) {
        load(&interfaces);
        CHECK(MockUnity::deviceEvent);
        MockUnity::deviceEvent(kUnityGfxDeviceEventInitialize);
        CHECK(MockUnity::configured);
    };

    auto interfaces = MockUnity::Initialize(false);
    loadPlugin(interfaces);
    const auto render = reinterpret_cast<UnityRenderingEvent>(uzcv_get_render_event_func());
    CHECK(render);
    TestStagedNV12(render, true);
    TestMultiStreamUploads(render);
    const auto replacement = TestDeferredRetirement(render);
    unload();
    CHECK(MockUnity::deviceEvent == nullptr);
    CHECK(MockUnity::stagingBuffers.empty() && MockUnity::stagingMemories.empty());
    uzcv_stream_stats_t stale{};
    CHECK(uzcv_get_stats(replacement, &stale) == UZCV_E_INVALID_STREAM);
    std::puts("Vulkan replacement readback passed and plugin unload left 0 staging buffers and 0 staging memories");
    MockUnity::Shutdown();

    interfaces = MockUnity::Initialize(true);
    loadPlugin(interfaces);
    TestStagedNV12(render, false);
#ifdef UZCV_CUDA_VULKAN
    if (MockUnity::externalMemoryEnabled && MockUnity::selectedRtx3080)
        TestCudaVulkanUploads(render);
    else
        std::puts("CUDA-Vulkan RTX 3080 coverage skipped (RTX 3080 with VK_KHR_external_memory_win32 required)");
#else
    TestStagedNV12(render, true);
    std::puts("CUDA-Vulkan build disabled; CPU-staged NV12 verified with zero-copy requested");
#endif
    unload();
    CHECK(MockUnity::deviceEvent == nullptr);
    MockUnity::CheckPluginResources(0, 0);
    CHECK(MockUnity::deviceWaitIdleCalls == 0);
    MockUnity::Shutdown();
    std::puts("Vulkan plugin unload left 0 buffers and 0 device-memory allocations");
    return EXIT_SUCCESS;
}
