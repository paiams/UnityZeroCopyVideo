#include "uzcv_api.h"
#include "uzcv_mp4_fixtures.h"
#include "uzcv_test_fixtures.h"
#include "FrameQueue.h"

#include <d3d11.h>
#include <d3d12.h>
#include <d3dx12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include "Unity/IUnityGraphics.h"
#include "Unity/IUnityGraphicsD3D11.h"
#include "Unity/IUnityGraphicsD3D12.h"

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <thread>

namespace
{
using Microsoft::WRL::ComPtr;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

#define CHECK(expression) do { \
    if (!(expression)) { \
        throw std::runtime_error(#expression " failed at line " + std::to_string(__LINE__)); \
    } \
} while (0)

#define CHECK_HR(call) do { \
    const HRESULT checkedResult = (call); \
    if (FAILED(checkedResult)) { \
        std::fprintf(stderr, "%s returned 0x%08lx\n", #call, static_cast<unsigned long>(checkedResult)); \
        CHECK(SUCCEEDED(checkedResult)); \
    } \
} while (0)

struct AccessUnit
{
    const char* name;
    uzcv_codec_t codec;
    int size;
    const uint8_t* bytes;
    size_t byteCount;
};

const AccessUnit red{"H.264 red", UZCV_CODEC_H264, 128, kH264Red, sizeof(kH264Red)};
const AccessUnit green{"H.264 green", UZCV_CODEC_H264, 64, kH264Green, sizeof(kH264Green)};
const AccessUnit blue{"HEVC blue", UZCV_CODEC_HEVC, 128, kHevcBlue, sizeof(kHevcBlue)};

template<typename Predicate>
bool WaitUntil(Predicate ready)
{
    const auto deadline = Clock::now() + 10s;
    do
    {
        if (ready())
            return true;
        std::this_thread::sleep_for(2ms);
    } while (Clock::now() < deadline);
    return false;
}

uzcv_stream_t CreateStream(uzcv_codec_t codec, uzcv_output_format_t format,
    uzcv_backend_t backend = UZCV_BACKEND_SOFTWARE, bool zeroCopy = false)
{
    const uzcv_stream_config_t config{
        sizeof(config), codec, backend, format, zeroCopy ? 1 : 0, 0
    };
    const auto handle = uzcv_create_stream(&config);
    CHECK(handle > 0);
    return handle;
}

uzcv_stream_t CreateStream(const AccessUnit& unit, uzcv_output_format_t format,
    uzcv_backend_t backend = UZCV_BACKEND_SOFTWARE, bool zeroCopy = false)
{
    return CreateStream(unit.codec, format, backend, zeroCopy);
}

void Push(uzcv_stream_t handle, const AccessUnit& unit, int64_t pts)
{
    CHECK(uzcv_push_packet(handle, unit.bytes, unit.byteCount, pts, 0) == UZCV_OK);
}

uzcv_stream_stats_t Stats(uzcv_stream_t handle)
{
    uzcv_stream_stats_t stats{};
    CHECK(uzcv_get_stats(handle, &stats) == UZCV_OK);
    return stats;
}

void CheckDecoded(uzcv_stream_t handle, const AccessUnit& unit, uint64_t packetCount)
{
    uzcv_stream_stats_t stats{};
    const bool decoded = WaitUntil([&] {
        stats = Stats(handle);
        return stats.frames_decoded >= 1 && stats.queued_frames >= 1;
    });
    if (!decoded)
        std::fprintf(stderr, "Stream %d (%s): %llu packets, %llu decoded, %d queued, backend %d\n",
            handle, unit.name, static_cast<unsigned long long>(stats.packets_received),
            static_cast<unsigned long long>(stats.frames_decoded), stats.queued_frames, stats.active_backend);
    CHECK(decoded);
    CHECK(stats.packets_received == packetCount);
    CHECK(stats.width == unit.size && stats.height == unit.size);
    CHECK(stats.color_space >= 0 && stats.color_space <= 2);
    CHECK(stats.full_range == 0);
}

void TestFrameSelection()
{
    BoundedFrameQueue queue;
    uint64_t completed = 0, generation = 0;
    auto push = [&](uint64_t id) {
        auto frame = queue.AcquireGpuFrameBuffer(64, 64, GpuFrameType::D3D12);
        frame->frameIndex = frame->gpuSyncFenceValue = id;
        queue.PushReady(frame);
        return frame;
    };
    auto next = [&] {
        return queue.TryPopReady(generation, [&](const auto& f) { return f.gpuSyncFenceValue <= completed; });
    };
    push(1);
    CHECK(!next());
    for (completed = 1; completed <= 120; ++completed)
    {
        push(completed + 1);
        const auto ready = next();
        CHECK(ready && ready->frameIndex == completed && queue.GetQueuedCount() == 1);
    }
    auto pending = next();
    CHECK(pending && pending->frameIndex == 121 && queue.GetDroppedCount() == 0);
    auto batch = [&](uint64_t start, std::chrono::milliseconds span) {
        auto first = push(start);
        auto middle = push(start + 1);
        auto newest = push(start + 2);
        // Set the timing explicitly in this single-threaded queue test.
        middle->readyAt = newest->readyAt;
        first->readyAt = newest->readyAt - span;
        completed = start + 2;
    };
    batch(122, 5ms);
    for (uint64_t id = 122; id <= 124; ++id)
    {
        auto fresh = next();
        CHECK(fresh && fresh->frameIndex == id);
    }
    CHECK(queue.GetDroppedCount() == 0);
    batch(125, 15ms);
    auto current = next();
    CHECK(current && current->frameIndex == 127 && queue.GetDroppedCount() == 2);
    queue.DiscardPending();
    queue.RetryLatest(std::move(current), generation);
    CHECK(!next() && queue.GetDroppedCount() == 3);
    push(128)->readyAt -= 50ms;
    push(129);
    completed = 129;
    current = next();
    CHECK(current && current->frameIndex == 129 && queue.GetDroppedCount() == 4);
    push(130);
    push(131)->fullRange = 1;
    push(132);
    completed = 132;
    current = next();
    CHECK(current && current->frameIndex == 132 && queue.GetDroppedCount() == 6);
    std::puts("Delayed decode fence, short batch, catch-up and obsolete retry passed");
}

void TestLifecycle()
{
    const AccessUnit* units[]{&red, &blue, &green, &blue};
    const uzcv_output_format_t formats[]{
        UZCV_FORMAT_NV12, UZCV_FORMAT_RGBA, UZCV_FORMAT_RGBA, UZCV_FORMAT_NV12
    };
    uzcv_stream_t handles[4]{};
    uzcv_stream_t previous = 0;
    for (size_t i = 0; i < std::size(handles); ++i)
    {
        handles[i] = CreateStream(*units[i], formats[i]);
        CHECK(handles[i] > previous);
        previous = handles[i];
    }

    // Different totals detect stats crossing stream boundaries.
    for (size_t packet = 0; packet < 5; ++packet)
        for (size_t i = 0; i < std::size(handles); ++i)
            if (packet < i + 2)
                Push(handles[i], *units[i], packet % 2 == 0 ? static_cast<int64_t>(packet) * 40000 : UZCV_PTS_UNKNOWN);

    for (size_t i = 0; i < std::size(handles); ++i)
    {
        CheckDecoded(handles[i], *units[i], i + 2);
        const auto stats = Stats(handles[i]);
        CHECK(stats.active_backend == UZCV_BACKEND_SOFTWARE);
        CHECK(stats.frames_rendered == 0);
    }

    const auto stale = handles[1];
    uzcv_destroy_stream(stale);
    uzcv_stream_stats_t staleStats{};
    CHECK(uzcv_get_stats(stale, &staleStats) == UZCV_E_INVALID_STREAM);
    CHECK(uzcv_push_packet(stale, blue.bytes, blue.byteCount, 0, 0) == UZCV_E_INVALID_STREAM);
    handles[1] = CreateStream(green, UZCV_FORMAT_NV12);
    CHECK(handles[1] > previous);
    CHECK(Stats(handles[1]).packets_received == 0 && Stats(handles[1]).frames_decoded == 0);

    const auto survivorFrames = Stats(handles[0]).frames_decoded;
    Push(handles[1], green, 0);
    Push(handles[0], red, 80000);
    Push(handles[1], green, UZCV_PTS_UNKNOWN);
    CheckDecoded(handles[1], green, 2);
    CHECK(WaitUntil([&] { return Stats(handles[0]).frames_decoded > survivorFrames; }));
    CHECK(Stats(handles[0]).packets_received == 3);
    CHECK(Stats(handles[2]).packets_received == 4);
    CHECK(Stats(handles[3]).packets_received == 5);
    for (auto handle : handles)
        uzcv_destroy_stream(handle);
    std::puts("Multi-stream decode, stats, and handle lifecycle passed");
}

class TempMp4
{
public:
    TempMp4()
    {
        const auto directory = std::filesystem::temp_directory_path();
        CHECK(GetTempFileNameW(directory.c_str(), L"uzc", 0, path_) != 0);
    }

    ~TempMp4() { DeleteFileW(path_); }
    TempMp4(const TempMp4&) = delete;
    TempMp4& operator=(const TempMp4&) = delete;

    template<size_t Size>
    void Write(const uint8_t (&bytes)[Size]) const
    {
        std::ofstream file(std::filesystem::path(path_), std::ios::binary);
        file.write(reinterpret_cast<const char*>(bytes), Size);
        file.close();
        CHECK(file);
    }

    void Open(uzcv_stream_t handle) const
    {
        const auto url = std::filesystem::path(path_).u8string();
        CHECK(uzcv_open_url(handle, url.c_str()) == UZCV_OK);
    }

private:
    wchar_t path_[MAX_PATH]{};
};

struct ScopedStream
{
    const uzcv_stream_t handle;
    ~ScopedStream() { uzcv_destroy_stream(handle); }
};

void CheckMp4Eof(uzcv_stream_t handle, int size)
{
    uzcv_stream_stats_t stats{};
    const bool drained = WaitUntil([&] {
        stats = Stats(handle);
        return stats.frames_decoded >= kMp4FrameCount && stats.queued_frames >= 1 &&
            stats.width == size && stats.height == size;
    });
    if (!drained)
        std::fprintf(stderr, "MP4 expected %dx%d: %llu packets, %llu decoded, %d queued at %dx%d\n",
            size, size, static_cast<unsigned long long>(stats.packets_received),
            static_cast<unsigned long long>(stats.frames_decoded), stats.queued_frames, stats.width, stats.height);
    CHECK(drained);
    CHECK(stats.packets_received == kMp4FrameCount);
    CHECK(stats.packets_dropped == 0);
    CHECK(stats.frames_decoded == kMp4FrameCount);
}

void TestMp4Playback(const TempMp4& h264, const TempMp4& hevc)
{
    const ScopedStream stream{CreateStream(UZCV_CODEC_AUTO, UZCV_FORMAT_NV12)};
    h264.Open(stream.handle);
    CheckMp4Eof(stream.handle, kH264Mp4Size);

    hevc.Open(stream.handle);
    CheckMp4Eof(stream.handle, kHevcMp4Size);
    uzcv_close_url(stream.handle);
    const auto stopped = Stats(stream.handle);
    CHECK(stopped.width == 0 && stopped.queued_frames == 0);
    CHECK(stopped.packets_received == 0 && stopped.frames_decoded == 0 &&
        stopped.frames_rendered == 0 && stopped.frames_dropped == 0);
    std::puts("H.264 and HEVC MP4 playback, EOF drain, and URL replacement passed");
}

void WaitForPacingGap(uzcv_stream_t handle)
{
    // Packets 1-4 arrive by 200 ms and packet 5 is due at 2267 ms.
    CHECK(WaitUntil([&] { return Stats(handle).packets_received >= 4; }));
    std::this_thread::sleep_for(50ms);
    const auto stats = Stats(handle);
    CHECK(stats.packets_received == 4);
    CHECK(stats.frames_decoded >= 1);
}

void TestMp4Cancellation(const TempMp4& h264)
{
    const ScopedStream stream{CreateStream(red, UZCV_FORMAT_NV12)};
    h264.Open(stream.handle);
    WaitForPacingGap(stream.handle);
    CHECK(uzcv_push_packet(stream.handle, red.bytes, red.byteCount, 0, 0) == UZCV_E_UNSUPPORTED);

    auto start = Clock::now();
    uzcv_close_url(stream.handle);
    const auto closeTime = Clock::now() - start;
    CHECK(closeTime < 500ms);
    Push(stream.handle, green, 0);
    Push(stream.handle, green, 40000);
    CheckDecoded(stream.handle, green, 2);

    h264.Open(stream.handle);
    WaitForPacingGap(stream.handle);
    start = Clock::now();
    uzcv_destroy_stream(stream.handle);
    const auto destroyTime = Clock::now() - start;
    CHECK(destroyTime < 500ms);
    uzcv_stream_stats_t stats{};
    CHECK(uzcv_get_stats(stream.handle, &stats) == UZCV_E_INVALID_STREAM);
    std::printf("Paced MP4 cancellation and raw resumption passed (close %.1f ms, destroy %.1f ms)\n",
        std::chrono::duration<double, std::milli>(closeTime).count(),
        std::chrono::duration<double, std::milli>(destroyTime).count());
}

namespace MockUnity
{
ComPtr<ID3D11Device> device11;
ComPtr<ID3D11DeviceContext> context11;
ComPtr<ID3D12Device> device;
ComPtr<ID3D12CommandQueue> queue;
ComPtr<ID3D12Fence> frameFence;
UINT64 frameFenceValue = 0;
IUnityGraphicsDeviceEventCallback deviceEvent = nullptr;
bool configured = false;
IUnityGraphics graphics{};
IUnityGraphicsD3D11 d3d11{};
IUnityGraphicsD3D12v7 d3d12{};

IUnityInterface* UNITY_INTERFACE_API GetInterface(UnityInterfaceGUID guid)
{
    if (guid == GetUnityInterfaceGUID<IUnityGraphics>())
        return &graphics;
    if (guid == GetUnityInterfaceGUID<IUnityGraphicsD3D11>())
        return &d3d11;
    if (guid == GetUnityInterfaceGUID<IUnityGraphicsD3D12v7>())
        return &d3d12;
    return nullptr;
}

UINT64 SignalFrame()
{
    CHECK_HR(queue->Signal(frameFence.Get(), ++frameFenceValue));
    return frameFenceValue;
}

UINT64 UNITY_INTERFACE_API ExecuteCommandList(ID3D12GraphicsCommandList* list, int count,
    UnityGraphicsD3D12ResourceState* states)
{
    // All test textures start in COMMON and the plugin leaves them in COMMON.
    for (int i = 0; i < count; ++i)
    {
        CHECK(states[i].expected == D3D12_RESOURCE_STATE_COMMON);
        CHECK(states[i].current == D3D12_RESOURCE_STATE_COMMON);
    }
    ID3D12CommandList* lists[]{list};
    queue->ExecuteCommandLists(1, lists);
    return SignalFrame();
}

IUnityInterfaces Initialize(UnityGfxRenderer renderer)
{
    graphics.RegisterDeviceEventCallback = [](IUnityGraphicsDeviceEventCallback callback) { deviceEvent = callback; };
    graphics.UnregisterDeviceEventCallback = [](IUnityGraphicsDeviceEventCallback callback) {
        CHECK(deviceEvent == callback);
        deviceEvent = nullptr;
    };
    IUnityInterfaces interfaces{};
    interfaces.GetInterface = GetInterface;
    if (renderer == kUnityGfxRendererD3D11)
    {
        CHECK_HR(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
            D3D11_SDK_VERSION, &device11, nullptr, &context11));
        graphics.GetRenderer = [] { return kUnityGfxRendererD3D11; };
        d3d11.GetDevice = [] { return device11.Get(); };
        return interfaces;
    }

    ComPtr<IDXGIFactory4> factory;
    CHECK_HR(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    for (UINT i = 0; ; ++i)
    {
        ComPtr<IDXGIAdapter1> adapter;
        const HRESULT result = factory->EnumAdapters1(i, &adapter);
        if (result == DXGI_ERROR_NOT_FOUND)
            break;
        CHECK_HR(result);
        DXGI_ADAPTER_DESC1 desc{};
        CHECK_HR(adapter->GetDesc1(&desc));
        if (!(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) &&
            SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))))
        {
            std::printf("D3D12 hardware adapter: %ls\n", desc.Description);
            break;
        }
    }
    if (!device)
    {
        ComPtr<IDXGIAdapter> warp;
        CHECK_HR(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)));
        CHECK_HR(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)));
        std::puts("D3D12 adapter: WARP");
    }

    D3D12_COMMAND_QUEUE_DESC queueDesc{};
    queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    CHECK_HR(device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&queue)));
    CHECK_HR(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&frameFence)));

    graphics.GetRenderer = []() -> UnityGfxRenderer { return kUnityGfxRendererD3D12; };
    d3d12.GetDevice = [] { return device.Get(); };
    d3d12.GetFrameFence = [] { return frameFence.Get(); };
    d3d12.GetNextFrameFenceValue = [] { return frameFenceValue + 1; };
    d3d12.ExecuteCommandList = ExecuteCommandList;
    d3d12.GetCommandQueue = [] { return queue.Get(); };
    d3d12.ConfigureEvent = [](int eventId, const UnityD3D12PluginEventConfig*) {
        CHECK(eventId == UZCV_RENDER_EVENT_UPDATE);
        configured = true;
    };
    return interfaces;
}

ComPtr<ID3D11Texture2D> CreateTexture11(DXGI_FORMAT format, int size)
{
    const CD3D11_TEXTURE2D_DESC desc(format, size, size, 1, 1);
    ComPtr<ID3D11Texture2D> texture;
    CHECK_HR(device11->CreateTexture2D(&desc, nullptr, &texture));
    return texture;
}

template<size_t Channels>
void CheckPixels(uzcv_stream_t handle, ID3D11Texture2D* texture, const std::array<int, Channels>& expected)
{
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> readback;
    CHECK_HR(device11->CreateTexture2D(&desc, nullptr, &readback));
    context11->CopyResource(readback.Get(), texture);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    CHECK_HR(context11->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped));
    const auto* bytes = static_cast<const uint8_t*>(mapped.pData);
    bool matches = true;
    for (UINT y = 0; y < desc.Height; ++y)
        for (size_t x = 0; x < desc.Width * Channels; ++x)
            matches &= bytes[y * mapped.RowPitch + x] == expected[x % Channels];
    context11->Unmap(readback.Get(), 0);
    if (!matches)
        std::fprintf(stderr, "D3D11 stream %d: %s plane mismatch\n", handle, Channels == 1 ? "Y" : "UV");
    CHECK(matches);
}

void WaitForGpu()
{
    const UINT64 value = SignalFrame();
    const bool completed = WaitUntil([&] { return frameFence->GetCompletedValue() >= value; });
    CHECK_HR(device->GetDeviceRemovedReason());
    CHECK(completed);
}

ComPtr<ID3D12Resource> CreateTexture(DXGI_FORMAT format, int size)
{
    const CD3DX12_HEAP_PROPERTIES heap(D3D12_HEAP_TYPE_DEFAULT);
    const auto desc = CD3DX12_RESOURCE_DESC::Tex2D(format, size, size, 1, 1);
    ComPtr<ID3D12Resource> texture;
    CHECK_HR(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
        D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&texture)));
    return texture;
}

template<size_t Channels>
void CheckPixels(ID3D12Resource* texture, const std::array<int, Channels>& expected, int tolerance = 0)
{
    const auto desc = texture->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT64 totalBytes = 0;
    device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &totalBytes);
    const CD3DX12_HEAP_PROPERTIES heap(D3D12_HEAP_TYPE_READBACK);
    const auto bufferDesc = CD3DX12_RESOURCE_DESC::Buffer(totalBytes);
    ComPtr<ID3D12Resource> readback;
    CHECK_HR(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &bufferDesc,
        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback)));

    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    CHECK_HR(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));
    CHECK_HR(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr,
        IID_PPV_ARGS(&list)));
    const auto toSource = CD3DX12_RESOURCE_BARRIER::Transition(texture,
        D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    const auto toCommon = CD3DX12_RESOURCE_BARRIER::Transition(texture,
        D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    const CD3DX12_TEXTURE_COPY_LOCATION source(texture, 0);
    const CD3DX12_TEXTURE_COPY_LOCATION target(readback.Get(), footprint);
    list->ResourceBarrier(1, &toSource);
    list->CopyTextureRegion(&target, 0, 0, 0, &source, nullptr);
    list->ResourceBarrier(1, &toCommon);
    CHECK_HR(list->Close());
    ID3D12CommandList* lists[]{list.Get()};
    queue->ExecuteCommandLists(1, lists);
    WaitForGpu();

    void* mapped = nullptr;
    const D3D12_RANGE readRange{0, static_cast<SIZE_T>(totalBytes)};
    CHECK_HR(readback->Map(0, &readRange, &mapped));
    const auto* bytes = static_cast<const uint8_t*>(mapped) + footprint.Offset;
    const D3D12_RANGE noWrite{0, 0};
    for (UINT y = 0; y < desc.Height; ++y)
    {
        for (UINT64 x = 0; x < desc.Width; ++x)
        {
            for (size_t channel = 0; channel < Channels; ++channel)
            {
                const int actual = bytes[y * footprint.Footprint.RowPitch + x * Channels + channel];
                if (std::abs(actual - expected[channel]) > tolerance)
                {
                    readback->Unmap(0, &noWrite);
                    std::fprintf(stderr, "Format %d pixel (%llu, %u) channel %zu: expected %d, got %d\n",
                        desc.Format, static_cast<unsigned long long>(x), y, channel, expected[channel], actual);
                    CHECK(std::abs(actual - expected[channel]) <= tolerance);
                }
            }
        }
    }
    readback->Unmap(0, &noWrite);
}
}

struct Nv12Textures
{
    explicit Nv12Textures(int size)
        : y(MockUnity::CreateTexture(DXGI_FORMAT_R8_UNORM, size)),
          uv(MockUnity::CreateTexture(DXGI_FORMAT_R8G8_UNORM, size / 2))
    {}

    void Bind(uzcv_stream_t handle, int size) const
    {
        CHECK(uzcv_set_nv12_textures(handle, y.Get(), uv.Get(), size, size) == UZCV_OK);
    }

    void CheckColor(int luma, int u, int v) const
    {
        MockUnity::CheckPixels(y.Get(), std::array{luma});
        MockUnity::CheckPixels(uv.Get(), std::array{u, v});
    }

    ComPtr<ID3D12Resource> y;
    ComPtr<ID3D12Resource> uv;
};

void RenderUntilUploaded(UnityRenderingEvent render, std::initializer_list<uzcv_stream_t> handles)
{
    const bool uploaded = WaitUntil([&] {
        render(UZCV_RENDER_EVENT_UPDATE);
        for (const auto handle : handles)
            if (Stats(handle).frames_rendered < 1)
                return false;
        return true;
    });
    if (!uploaded)
        for (const auto handle : handles)
        {
            const auto stats = Stats(handle);
            std::fprintf(stderr, "Stream %d: %llu decoded, %llu dropped, %llu rendered, backend %d\n",
                handle, static_cast<unsigned long long>(stats.frames_decoded),
                static_cast<unsigned long long>(stats.frames_dropped),
                static_cast<unsigned long long>(stats.frames_rendered), stats.active_backend);
        }
    CHECK(uploaded);
}

void TestD3D11Uploads(UnityRenderingEvent render)
{
    struct Channel
    {
        const AccessUnit& unit;
        int luma, u, v;
        ComPtr<ID3D11Texture2D> y = MockUnity::CreateTexture11(DXGI_FORMAT_R8_UNORM, unit.size);
        ComPtr<ID3D11Texture2D> uv = MockUnity::CreateTexture11(DXGI_FORMAT_R8G8_UNORM, unit.size / 2);
        ScopedStream stream{CreateStream(unit, UZCV_FORMAT_NV12)};
        uint64_t uploads = 0;
    };

    // Replace blue alone, then recreate all three streams with fresh handles and textures.
    uzcv_stream_t previous = 0;
    for (int round = 0; round < 2; ++round)
    {
        Channel r{red, 81, 90, 240};
        Channel g{green, 81, 91, 81};
        for (int replacement = 0; replacement < 2; ++replacement)
        {
            Channel b{blue, 41, 240, 110};
            const auto channels = {&r, &g, &b};
            for (auto* c : channels)
            {
                const auto handle = c->stream.handle;
                if (!c->uploads)
                {
                    CHECK(handle > previous);
                    previous = handle;
                    const int size = c->unit.size;
                    CHECK(uzcv_set_nv12_textures(handle, c->y.Get(), c->uv.Get(), size, size) == UZCV_OK);
                }
                Push(handle, c->unit, 0);
                Push(handle, c->unit, UZCV_PTS_UNKNOWN);
            }
            for (const auto* c : channels)
                CheckDecoded(c->stream.handle, c->unit, 2 * (c->uploads + 1));
            render(UZCV_RENDER_EVENT_UPDATE);
            for (auto* c : channels)
            {
                ++c->uploads;
                const auto handle = c->stream.handle;
                const auto stats = Stats(handle);
                if (stats.frames_rendered != c->uploads)
                    std::fprintf(stderr, "D3D11 stream %d: %llu decoded, %llu rendered, %llu dropped\n",
                        handle, stats.frames_decoded, stats.frames_rendered, stats.frames_dropped);
                CHECK(stats.frames_rendered == c->uploads);
                MockUnity::CheckPixels(handle, c->y.Get(), std::array{c->luma});
                MockUnity::CheckPixels(handle, c->uv.Get(), std::array{c->u, c->v});
            }
        }
    }
    std::puts("D3D11 WARP NV12 readback passed for three streams, replacement and restart");
}

void TestD3D12Uploads(UnityRenderingEvent render)
{
    const auto redStream = CreateStream(red, UZCV_FORMAT_NV12);
    const auto blueStream = CreateStream(blue, UZCV_FORMAT_NV12);
    const auto greenStream = CreateStream(green, UZCV_FORMAT_RGBA);
    const Nv12Textures redTextures(red.size);
    const Nv12Textures blueTextures(blue.size);
    const auto greenTexture = MockUnity::CreateTexture(DXGI_FORMAT_R8G8B8A8_UNORM, green.size);
    redTextures.Bind(redStream, red.size);
    blueTextures.Bind(blueStream, blue.size);
    CHECK(uzcv_set_rgba_texture(greenStream, greenTexture.Get(), green.size, green.size) == UZCV_OK);

    for (const auto pts : {int64_t{0}, UZCV_PTS_UNKNOWN})
    {
        Push(redStream, red, pts);
        Push(blueStream, blue, pts);
        Push(greenStream, green, pts);
    }
    CheckDecoded(redStream, red, 2);
    CheckDecoded(blueStream, blue, 2);
    CheckDecoded(greenStream, green, 2);
    RenderUntilUploaded(render, {redStream, blueStream, greenStream});
    redTextures.CheckColor(81, 90, 240);
    blueTextures.CheckColor(41, 240, 110);
    // Limited-range BT.709 conversion of YUV (81, 91, 81), with rounding tolerance.
    MockUnity::CheckPixels(greenTexture.Get(), std::array{0, 109, 0, 255}, 3);

    for (const auto handle : {redStream, blueStream, greenStream})
    {
        CHECK(Stats(handle).zero_copy_active == 0);
        uzcv_destroy_stream(handle);
    }
    std::puts("D3D12 readback passed for two NV12 streams and one RGBA stream");
}

ULONG RefCount(ID3D12Resource* resource)
{
    resource->AddRef();
    return resource->Release();
}

struct QueueGate
{
    ComPtr<ID3D12Fence> fence;
    QueueGate()
    {
        CHECK_HR(MockUnity::device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
        CHECK_HR(MockUnity::queue->Wait(fence.Get(), 1));
    }
    ~QueueGate() { fence->Signal(1); }
};

void TestDeferredRetirement(UnityRenderingEvent render, bool cuda = false)
{
    const auto handle = CreateStream(red, UZCV_FORMAT_NV12,
        cuda ? UZCV_BACKEND_CUDA : UZCV_BACKEND_SOFTWARE, cuda);
    const Nv12Textures textures(red.size);
    textures.Bind(handle, red.size);
    Push(handle, red, 0);
    Push(handle, red, UZCV_PTS_UNKNOWN);
    CheckDecoded(handle, red, 2);
    // Age includes time spent waiting for the first render, even without a PTS.
    CHECK(uzcv_get_live_frame_age_us(handle) == -1);
    std::this_thread::sleep_for(40ms);

    QueueGate gate;

    const auto baselineY = RefCount(textures.y.Get());
    const auto baselineUv = RefCount(textures.uv.Get());
    const auto before = MockUnity::frameFenceValue;
    RenderUntilUploaded(render, {handle});
    const auto age = uzcv_get_live_frame_age_us(handle);
    CHECK(age >= 35000);
    std::this_thread::sleep_for(5ms);
    CHECK(uzcv_get_live_frame_age_us(handle) > age);
    // A delayed Unity fence must allow a second submission, without reusing either slot.
    Push(handle, red, 80000);
    CHECK(WaitUntil([&] { return Stats(handle).queued_frames > 0; }));
    render(UZCV_RENDER_EVENT_UPDATE);
    std::printf("Held frame fence: %llu submissions, CUDA=%d\n", Stats(handle).frames_rendered, int(cuda));
    CHECK(Stats(handle).frames_rendered == 2);
    CHECK(Stats(handle).zero_copy_active == int(cuda));
    Push(handle, red, 120000);
    CHECK(WaitUntil([&] { return Stats(handle).queued_frames > 0; }));
    render(UZCV_RENDER_EVENT_UPDATE);
    CHECK(Stats(handle).frames_rendered == 2 && Stats(handle).queued_frames > 0);
    const auto submitted = MockUnity::frameFenceValue;
    CHECK(submitted > before && MockUnity::frameFence->GetCompletedValue() < submitted);

    auto destroy = std::async(std::launch::async, [handle] { uzcv_destroy_stream(handle); });
    const bool finishedWhileBlocked = destroy.wait_for(1s) == std::future_status::ready;
    const bool retainedWhileBlocked = RefCount(textures.y.Get()) >= baselineY + 2 &&
        RefCount(textures.uv.Get()) >= baselineUv + 2;
    CHECK_HR(gate.fence->Signal(1));
    CHECK(finishedWhileBlocked);
    destroy.get();
    CHECK(retainedWhileBlocked);
    uzcv_stream_stats_t stats{};
    CHECK(uzcv_get_stats(handle, &stats) == UZCV_E_INVALID_STREAM);

    MockUnity::WaitForGpu();
    CHECK(WaitUntil([&] {
        return RefCount(textures.y.Get()) == baselineY && RefCount(textures.uv.Get()) == baselineUv;
    }));
    textures.CheckColor(81, 90, 240);
    std::puts("Destroy returned before GPU completion and retired both texture references after signaling");
}

void TestLiveAgeLimit(UnityRenderingEvent render, bool cuda)
{
    const ScopedStream stream{CreateStream(red, UZCV_FORMAT_NV12,
        cuda ? UZCV_BACKEND_CUDA : UZCV_BACKEND_SOFTWARE, cuda)};
    const auto h = stream.handle;
    const Nv12Textures textures(red.size);
    textures.Bind(h, red.size);
    for (int i = 0; i < 4; ++i) Push(h, red, UZCV_PTS_UNKNOWN);
    CHECK(WaitUntil([&] {
        const auto s = Stats(h);
        // FFmpeg's two-thread software decoder may retain its last picture.
        return s.frames_decoded >= 3 && s.queued_frames + s.frames_dropped == s.frames_decoded;
    }));
    CHECK(uzcv_set_live_frame_age_limit_ms(h, 25) == UZCV_OK);
    std::this_thread::sleep_for(50ms);
    render(UZCV_RENDER_EVENT_UPDATE);
    const auto old = Stats(h);
    CHECK(!old.frames_rendered && !old.queued_frames && old.frames_dropped == old.frames_decoded);
    CHECK(uzcv_get_live_frame_age_us(h) == -1);
    CHECK(uzcv_set_live_frame_age_limit_ms(h, 1000) == UZCV_OK);
    for (int i = 0; i < 3; ++i) Push(h, red, i * 40000);
    RenderUntilUploaded(render, {h});
    CHECK(uzcv_get_live_frame_age_us(h) >= 0);
    CHECK(Stats(h).zero_copy_active == int(cuda));
    textures.CheckColor(81, 90, 240);
    std::printf("Expired live pictures discarded and fresh output restored, CUDA=%d\n", int(cuda));
}

void TestRetirementPressure(UnityRenderingEvent render)
{
    const Nv12Textures textures(red.size);
    const auto initial = RefCount(textures.y.Get());
    QueueGate gate;
    int submitted = 0;
    for (int i = 0; i < 48; ++i)
    {
        const ScopedStream stream{CreateStream(red, UZCV_FORMAT_NV12)};
        textures.Bind(stream.handle, red.size);
        Push(stream.handle, red, 0);
        Push(stream.handle, red, 16000);
        CheckDecoded(stream.handle, red, 2);
        render(UZCV_RENDER_EVENT_UPDATE);
        if (Stats(stream.handle).frames_rendered) ++submitted;
    }
    const auto held = RefCount(textures.y.Get()) - initial;
    CHECK_HR(gate.fence->Signal(1));
    MockUnity::WaitForGpu();
    CHECK(WaitUntil([&] { return RefCount(textures.y.Get()) == initial; }));
    std::fprintf(stderr, "Retirement pressure: %d/48 submitted, %lu held target references\n", submitted, held);
    CHECK(submitted > 0 && submitted < 48 && held >= static_cast<ULONG>(submitted));
}

void TestD3D12Mp4(UnityRenderingEvent render, const TempMp4& h264, bool rawZeroCopyActive)
{
    const Nv12Textures textures(kH264Mp4Size);
    const ScopedStream stream{CreateStream(UZCV_CODEC_AUTO, UZCV_FORMAT_NV12, UZCV_BACKEND_AUTO, true)};
    textures.Bind(stream.handle, kH264Mp4Size);
    h264.Open(stream.handle);
    CHECK(uzcv_set_live_frame_age_limit_ms(stream.handle, 1) == UZCV_OK);
    RenderUntilUploaded(render, {stream.handle});
    CHECK(uzcv_get_live_frame_age_us(stream.handle) == -1);
    const auto stats = Stats(stream.handle);
    std::printf("MP4 NV12 readback: active_backend=%d, zero_copy_active=%d\n",
        stats.active_backend, stats.zero_copy_active);
    CHECK(stats.frames_rendered >= 1);
    CHECK(stats.zero_copy_active == 0 || stats.zero_copy_active == 1);
    CHECK(!rawZeroCopyActive || stats.zero_copy_active == 1);
    if (stats.zero_copy_active)
        CHECK(stats.active_backend == UZCV_BACKEND_D3D12VA || stats.active_backend == UZCV_BACKEND_CUDA);
    textures.CheckColor(81, 90, 240);
}

void TestHardwareDecoders(UnityRenderingEvent render)
{
    const AccessUnit blue192{"HEVC blue 192", UZCV_CODEC_HEVC, 192, kHevcBlue192, sizeof(kHevcBlue192)};
    for (const auto backend : {UZCV_BACKEND_D3D11VA, UZCV_BACKEND_D3D12VA, UZCV_BACKEND_CUDA})
    {
        // Test decode independently of the optional separate-DPB feature of D3D12VA.
        const bool zeroCopy = backend == UZCV_BACKEND_CUDA;
        std::printf("Checking forced backend %d, zero_copy=%d\n", backend, zeroCopy);
        const Nv12Textures h264(red.size), hevc(blue192.size);
        const ScopedStream r{CreateStream(red, UZCV_FORMAT_NV12, backend, zeroCopy)};
        const ScopedStream b{CreateStream(blue192, UZCV_FORMAT_NV12, backend, zeroCopy)};
        h264.Bind(r.handle, red.size);
        hevc.Bind(b.handle, blue192.size);
        for (int i = 0; i < 4; ++i)
        {
            Push(r.handle, red, i * 40000);
            Push(b.handle, blue192, i * 40000);
        }
        CheckDecoded(r.handle, red, 4);
        CheckDecoded(b.handle, blue192, 4);
        RenderUntilUploaded(render, {r.handle, b.handle});
        h264.CheckColor(81, 90, 240);
        hevc.CheckColor(41, 240, 110);
        for (const auto handle : {r.handle, b.handle})
        {
            const auto stats = Stats(handle);
            CHECK(stats.active_backend == backend);
            CHECK(uzcv_get_live_frame_age_us(handle) >= 0);
            CHECK(stats.zero_copy_active == int(zeroCopy));
        }
        std::printf("H.264 + HEVC pixel readback passed for backend %d\n", backend);
    }
}

void TestRenderers(const TempMp4& h264, bool requireGpu)
{
    // Resolve the Unity entry points as Unity does. The headers declare plugin exports.
    const auto module = GetModuleHandleW(L"UnityZeroCopyVideo.dll");
    CHECK(module);
    const auto load = reinterpret_cast<decltype(&UnityPluginLoad)>(GetProcAddress(module, "UnityPluginLoad"));
    const auto unload = reinterpret_cast<decltype(&UnityPluginUnload)>(GetProcAddress(module, "UnityPluginUnload"));
    CHECK(load && unload);
    IUnityInterfaces interfaces{};
    auto loadRenderer = [&](UnityGfxRenderer renderer) {
        interfaces = MockUnity::Initialize(renderer);
        load(&interfaces);
        CHECK(MockUnity::deviceEvent);
        MockUnity::deviceEvent(kUnityGfxDeviceEventInitialize);
        const auto render = reinterpret_cast<UnityRenderingEvent>(uzcv_get_render_event_func());
        CHECK(render);
        return render;
    };

    TestD3D11Uploads(loadRenderer(kUnityGfxRendererD3D11));
    unload();
    CHECK(MockUnity::deviceEvent == nullptr);
    CHECK_HR(MockUnity::device11->GetDeviceRemovedReason());
    MockUnity::context11.Reset();
    MockUnity::device11.Reset();

    const auto render = loadRenderer(kUnityGfxRendererD3D12);
    CHECK(MockUnity::configured);
    TestD3D12Uploads(render);
    TestDeferredRetirement(render);
    TestLiveAgeLimit(render, false);
    TestRetirementPressure(render);
    if (requireGpu)
    {
        TestDeferredRetirement(render, true);
        TestLiveAgeLimit(render, true);
        TestHardwareDecoders(render);
    }

    const auto handle = CreateStream(red, UZCV_FORMAT_NV12, UZCV_BACKEND_AUTO, true);
    const Nv12Textures textures(red.size);
    textures.Bind(handle, red.size);
    for (int i = 0; i < 4; ++i)
        Push(handle, red, i * 40000);
    CheckDecoded(handle, red, 4);
    RenderUntilUploaded(render, {handle});
    textures.CheckColor(81, 90, 240);
    auto stats = Stats(handle);
    std::printf("Shared-device AUTO readback: active_backend=%d, zero_copy_active=%d\n",
        stats.active_backend, stats.zero_copy_active);
    CHECK(stats.zero_copy_active == 0 || stats.zero_copy_active == 1);
    if (requireGpu)
        CHECK(stats.zero_copy_active == 1);
    if (stats.zero_copy_active)
        CHECK(stats.active_backend == UZCV_BACKEND_D3D12VA || stats.active_backend == UZCV_BACKEND_CUDA);

    TestD3D12Mp4(render, h264, stats.zero_copy_active == 1);

    // Leave AUTO live to exercise stream teardown through UnityPluginUnload.
    unload();
    CHECK(uzcv_get_stats(handle, &stats) == UZCV_E_INVALID_STREAM);
    CHECK(MockUnity::deviceEvent == nullptr);
    CHECK_HR(MockUnity::device->GetDeviceRemovedReason());
    MockUnity::frameFence.Reset();
    MockUnity::queue.Reset();
    MockUnity::device.Reset();
    std::puts("Unity unload completed");
}
}

int main(int argc, char** argv)
{
    try
    {
        CHECK(argc == 1 || (argc == 2 && std::string(argv[1]) == "--require-gpu"));
        TestFrameSelection();
        TestLifecycle();
        const TempMp4 h264;
        const TempMp4 hevc;
        h264.Write(kH264Mp4);
        hevc.Write(kHevcMp4);
        TestMp4Playback(h264, hevc);
        TestMp4Cancellation(h264);
        TestRenderers(h264, argc == 2);
        return EXIT_SUCCESS;
    }
    catch (const std::exception& error)
    {
        std::fprintf(stderr, "%s\n", error.what());
        return EXIT_FAILURE;
    }
}
