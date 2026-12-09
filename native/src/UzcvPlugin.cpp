#include "RenderAPI.h"
#include "UzcvInternal.h"

#include <mutex>

namespace
{
// Keep device events ordered while shutdown drains resources outside the renderer lock.
std::mutex s_DeviceEventMutex;
std::mutex s_RendererMutex;
IUnityInterfaces* s_UnityInterfaces = nullptr;
IUnityGraphics* s_Graphics = nullptr;
std::unique_ptr<RenderAPI> s_CurrentAPI;

void ShutdownRenderer()
{
    std::unique_ptr<RenderAPI> detached;
    {
        std::lock_guard<std::mutex> lock(s_RendererMutex);
        detached = std::move(s_CurrentAPI);
    }

    SetSharedD3D12Device(nullptr);
    ResetStreams();
    if (detached)
        detached->ProcessDeviceEvent(kUnityGfxDeviceEventShutdown, s_UnityInterfaces);
}

void UNITY_INTERFACE_API OnGraphicsDeviceEvent(UnityGfxDeviceEventType eventType)
{
    std::lock_guard<std::mutex> eventLock(s_DeviceEventMutex);
    if (!s_Graphics)
        return;
    if (eventType == kUnityGfxDeviceEventShutdown)
    {
        ShutdownRenderer();
        return;
    }

    std::lock_guard<std::mutex> lock(s_RendererMutex);
    if (eventType == kUnityGfxDeviceEventInitialize)
    {
        if (s_CurrentAPI)
            return;
        const auto deviceType = s_Graphics->GetRenderer();
        s_CurrentAPI.reset(CreateRenderAPI(deviceType));
    }
    if (s_CurrentAPI)
        s_CurrentAPI->ProcessDeviceEvent(eventType, s_UnityInterfaces);
}

void UNITY_INTERFACE_API OnRenderEvent(int eventID)
{
    if (eventID != UZCV_RENDER_EVENT_UPDATE)
        return;

    std::lock_guard<std::mutex> lock(s_RendererMutex);
    if (s_CurrentAPI)
        RenderStreams(*s_CurrentAPI);
}
}

extern "C" void UNITY_INTERFACE_EXPORT UNITY_INTERFACE_API UnityPluginLoad(IUnityInterfaces* interfaces)
{
    auto* graphics = interfaces ? interfaces->Get<IUnityGraphics>() : nullptr;
    if (!graphics)
        return;
    {
        std::lock_guard<std::mutex> lock(s_DeviceEventMutex);
        s_UnityInterfaces = interfaces;
        s_Graphics = graphics;
    }
    graphics->RegisterDeviceEventCallback(OnGraphicsDeviceEvent);
    OnGraphicsDeviceEvent(kUnityGfxDeviceEventInitialize);
}

extern "C" void UNITY_INTERFACE_EXPORT UNITY_INTERFACE_API UnityPluginUnload()
{
    if (s_Graphics)
        s_Graphics->UnregisterDeviceEventCallback(OnGraphicsDeviceEvent);

    std::lock_guard<std::mutex> lock(s_DeviceEventMutex);
    ShutdownRenderer();
    s_Graphics = nullptr;
    s_UnityInterfaces = nullptr;
}

void* UZCV_CALL uzcv_get_render_event_func()
{
    return reinterpret_cast<void*>(OnRenderEvent);
}

void RetireStreamUpload(uzcv_stream_t stream)
{
    std::lock_guard<std::mutex> lock(s_RendererMutex);
    if (s_CurrentAPI)
        s_CurrentAPI->RetireStreamUpload(stream);
}
