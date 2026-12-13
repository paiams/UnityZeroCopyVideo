#include "uzcv_api.h"

#include <windows.h>
#include <psapi.h>
#include <d3d12.h>
#include <d3dx12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include "Unity/IUnityGraphics.h"
#include "Unity/IUnityGraphicsD3D12.h"

extern "C" {
#include <libavcodec/avcodec.h>
}

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <numeric>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace
{
using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

#define CHECK(expression) do { \
    if (!(expression)) { \
        throw std::runtime_error(std::string(#expression) + " failed at line " + std::to_string(__LINE__)); \
    } \
} while (0)

#define CHECK_HR(call) do { \
    const HRESULT checkedResult = (call); \
    if (FAILED(checkedResult)) { \
        char buffer[256]; \
        std::snprintf(buffer, sizeof(buffer), "%s failed with HRESULT 0x%08lx at line %d", \
            #call, static_cast<unsigned long>(checkedResult), __LINE__); \
        throw std::runtime_error(buffer); \
    } \
} while (0)

struct BenchmarkOptions
{
    std::string bitstreamPath;
    uzcv_codec_t codec = UZCV_CODEC_H264;
    int streams = 4;
    int frames = 180;
    int restarts = 0;
    double fps = 60.0;
    uzcv_output_format_t format = UZCV_FORMAT_NV12;
    bool zeroCopy = true;
    uzcv_backend_t backend = UZCV_BACKEND_AUTO;
    bool verbose = false;
};

void PrintUsage(const char* argv0)
{
    std::fprintf(stderr,
        "Usage: %s (--h264 <path> | --hevc <path>) [options]\n"
        "Options:\n"
        "  --h264 <path>                               Annex-B H.264 elementary bitstream\n"
        "  --hevc <path>                               Annex-B HEVC elementary bitstream\n"
        "  Use - for an Annex-B pipe (NV12, no recording, input controls duration, --fps sets render cadence).\n"
        "  --streams <N>                               Concurrent streams (default: 4)\n"
        "  --frames <F>                                Frames per stream to push (default: 180)\n"
        "  --restarts <N>                              Measure startup/teardown and DXGI usage N+1 times instead\n"
        "  --fps <R>                                   Push cadence per stream; 0 = unpaced (default: 60)\n"
        "  --format <nv12|rgba>                        Output texture format (default: nv12)\n"
        "  --zero-copy <0|1>                           Enable GPU zero-copy path (default: 1)\n"
        "  --backend <auto|cuda|d3d12va|d3d11va|software>  Preferred decoder backend (default: auto)\n"
        "  --verbose                                   Print all plugin log messages to stderr\n"
        "  --help                                      Show this help\n",
        argv0);
}

const char* BackendName(int32_t backend)
{
    switch (backend)
    {
        case UZCV_BACKEND_AUTO:     return "auto";
        case UZCV_BACKEND_CUDA:     return "cuda";
        case UZCV_BACKEND_D3D12VA:  return "d3d12va";
        case UZCV_BACKEND_D3D11VA:  return "d3d11va";
        case UZCV_BACKEND_VULKAN:   return "vulkan";
        case UZCV_BACKEND_METAL:    return "metal";
        case UZCV_BACKEND_SOFTWARE: return "software";
        default:                    return "unknown";
    }
}

const char* FormatName(uzcv_output_format_t format)
{
    return format == UZCV_FORMAT_NV12 ? "nv12" : "rgba";
}

const char* CodecName(uzcv_codec_t codec)
{
    return codec == UZCV_CODEC_HEVC ? "hevc" : "h264";
}

bool ParseInt(const char* text, int& out)
{
    if (!text || *text == '\0')
        return false;
    char* end = nullptr;
    const long value = std::strtol(text, &end, 10);
    if (!end || *end != '\0')
        return false;
    out = static_cast<int>(value);
    return true;
}

bool ParseDouble(const char* text, double& out)
{
    if (!text || *text == '\0')
        return false;
    char* end = nullptr;
    const double value = std::strtod(text, &end);
    if (!end || *end != '\0' || !std::isfinite(value))
        return false;
    out = value;
    return true;
}

bool ParseArgs(int argc, char** argv, BenchmarkOptions& opts)
{
    bool hasInput = false;
    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];
        auto needValue = [&](const char*& value) -> bool {
            if (i + 1 >= argc)
            {
                std::fprintf(stderr, "Missing value for %s\n", arg.c_str());
                return false;
            }
            value = argv[++i];
            return true;
        };

        if (arg == "--help" || arg == "-h")
        {
            PrintUsage(argv[0]);
            std::exit(EXIT_SUCCESS);
        }
        else if (arg == "--h264")
        {
            const char* value = nullptr;
            if (!needValue(value))
                return false;
            opts.bitstreamPath = value;
            opts.codec = UZCV_CODEC_H264;
            hasInput = true;
        }
        else if (arg == "--hevc")
        {
            const char* value = nullptr;
            if (!needValue(value))
                return false;
            opts.bitstreamPath = value;
            opts.codec = UZCV_CODEC_HEVC;
            hasInput = true;
        }
        else if (arg == "--streams")
        {
            const char* value = nullptr;
            if (!needValue(value) || !ParseInt(value, opts.streams) || opts.streams <= 0)
            {
                std::fprintf(stderr, "Invalid --streams value\n");
                return false;
            }
        }
        else if (arg == "--frames")
        {
            const char* value = nullptr;
            if (!needValue(value) || !ParseInt(value, opts.frames) || opts.frames <= 0)
            {
                std::fprintf(stderr, "Invalid --frames value\n");
                return false;
            }
        }
        else if (arg == "--restarts")
        {
            const char* value = nullptr;
            if (!needValue(value) || !ParseInt(value, opts.restarts) || opts.restarts < 1 || opts.restarts > 10000)
                return false;
        }
        else if (arg == "--fps")
        {
            const char* value = nullptr;
            if (!needValue(value) || !ParseDouble(value, opts.fps) || opts.fps < 0.0)
            {
                std::fprintf(stderr, "Invalid --fps value\n");
                return false;
            }
        }
        else if (arg == "--format")
        {
            const char* value = nullptr;
            if (!needValue(value))
                return false;
            const std::string fmt = value;
            if (fmt == "nv12")
                opts.format = UZCV_FORMAT_NV12;
            else if (fmt == "rgba")
                opts.format = UZCV_FORMAT_RGBA;
            else
            {
                std::fprintf(stderr, "Invalid --format value: %s (expected nv12 or rgba)\n", value);
                return false;
            }
        }
        else if (arg == "--zero-copy")
        {
            const char* value = nullptr;
            int flag = 0;
            if (!needValue(value) || !ParseInt(value, flag) || (flag != 0 && flag != 1))
            {
                std::fprintf(stderr, "Invalid --zero-copy value (expected 0 or 1)\n");
                return false;
            }
            opts.zeroCopy = (flag == 1);
        }
        else if (arg == "--backend")
        {
            const char* value = nullptr;
            if (!needValue(value))
                return false;
            const std::string b = value;
            if (b == "auto")
                opts.backend = UZCV_BACKEND_AUTO;
            else if (b == "cuda")
                opts.backend = UZCV_BACKEND_CUDA;
            else if (b == "d3d12va")
                opts.backend = UZCV_BACKEND_D3D12VA;
            else if (b == "d3d11va")
                opts.backend = UZCV_BACKEND_D3D11VA;
            else if (b == "software")
                opts.backend = UZCV_BACKEND_SOFTWARE;
            else
            {
                std::fprintf(stderr, "Invalid --backend value: %s\n", value);
                return false;
            }
        }
        else if (arg == "--verbose")
        {
            opts.verbose = true;
        }
        else
        {
            std::fprintf(stderr, "Unknown argument: %s\n", arg.c_str());
            return false;
        }
    }

    if (!hasInput || opts.bitstreamPath.empty())
    {
        std::fprintf(stderr, "Either --h264 <path> or --hevc <path> is required.\n");
        return false;
    }
    return true;
}

std::atomic<bool> g_verboseLogs{false};

void UZCV_CALL LogCallback(int32_t level, const char* message)
{
    if (!message)
        return;
    if (g_verboseLogs.load() || level >= UZCV_LOG_ERROR)
        std::fprintf(stderr, "[uzcv:%d] %s\n", level, message);
}

std::string WideToUtf8(const wchar_t* wide)
{
    if (!wide || *wide == L'\0')
        return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1)
        return {};
    std::string utf8(static_cast<size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide, -1, utf8.data(), needed, nullptr, nullptr);
    return utf8;
}

double FileTimeToSeconds(const FILETIME& ft)
{
    ULARGE_INTEGER uli{};
    uli.LowPart = ft.dwLowDateTime;
    uli.HighPart = ft.dwHighDateTime;
    return static_cast<double>(uli.QuadPart) * 1e-7;
}

uint32_t GetLogicalCoreCount()
{
    const DWORD count = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    if (count > 0)
        return static_cast<uint32_t>(count);
    SYSTEM_INFO sysInfo{};
    GetSystemInfo(&sysInfo);
    return sysInfo.dwNumberOfProcessors > 0 ? static_cast<uint32_t>(sysInfo.dwNumberOfProcessors) : 1u;
}

struct NalSpan
{
    size_t startOffset;
    size_t payloadOffset;
    size_t endOffset;
};

std::vector<uint8_t> ReadFileBytes(const std::string& path)
{
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file)
        throw std::runtime_error("Failed to open bitstream file: " + path);
    const auto fileSize = file.tellg();
    if (fileSize <= 0)
        throw std::runtime_error("Bitstream file is empty: " + path);
    std::vector<uint8_t> bytes(static_cast<size_t>(fileSize));
    file.seekg(0, std::ios::beg);
    if (!file.read(reinterpret_cast<char*>(bytes.data()), fileSize))
        throw std::runtime_error("Failed to read bitstream file: " + path);
    return bytes;
}

std::vector<std::vector<uint8_t>> SplitAnnexBAccessUnits(const std::vector<uint8_t>& data, uzcv_codec_t codec)
{
    std::vector<NalSpan> nals;
    const size_t size = data.size();
    for (size_t i = 0; i + 2 < size;)
    {
        size_t prefix = 0;
        if (data[i] == 0 && data[i + 1] == 0)
        {
            if (data[i + 2] == 1)
                prefix = 3;
            else if (i + 3 < size && data[i + 2] == 0 && data[i + 3] == 1)
                prefix = 4;
        }
        if (prefix > 0)
        {
            if (!nals.empty())
                nals.back().endOffset = i;
            nals.push_back(NalSpan{i, i + prefix, size});
            i += prefix;
        }
        else
        {
            ++i;
        }
    }

    const bool isHevc = (codec == UZCV_CODEC_HEVC);
    std::vector<std::vector<uint8_t>> accessUnits;
    std::vector<uint8_t> current;
    bool hasVcl = false;

    auto flushCurrent = [&]() {
        if (!current.empty())
        {
            accessUnits.push_back(std::move(current));
            current.clear();
        }
        hasVcl = false;
    };

    for (const auto& nal : nals)
    {
        if (nal.payloadOffset >= nal.endOffset)
            continue;

        bool isVcl = false;
        bool startsNewAu = false;

        if (isHevc)
        {
            const uint8_t hdr0 = data[nal.payloadOffset];
            const int nalType = (hdr0 >> 1) & 0x3F;
            isVcl = (nalType <= 31);
            const bool isLeadingNonVcl =
                (nalType == 32 || nalType == 33 || nalType == 34 || nalType == 35 || nalType == 39);
            if (hasVcl)
            {
                if (isLeadingNonVcl)
                    startsNewAu = true;
                else if (isVcl && nal.payloadOffset + 2 < nal.endOffset &&
                    (data[nal.payloadOffset + 2] & 0x80) != 0)
                    startsNewAu = true;
            }
        }
        else
        {
            const uint8_t hdr = data[nal.payloadOffset];
            const int nalType = hdr & 0x1F;
            isVcl = (nalType >= 1 && nalType <= 5);
            const bool isLeadingNonVcl =
                (nalType == 6 || nalType == 7 || nalType == 8 || nalType == 9 ||
                 (nalType >= 14 && nalType <= 18));
            if (hasVcl)
            {
                if (isLeadingNonVcl)
                    startsNewAu = true;
                else if ((nalType == 1 || nalType == 2 || nalType == 5) &&
                    nal.payloadOffset + 1 < nal.endOffset &&
                    (data[nal.payloadOffset + 1] & 0x80) != 0)
                    startsNewAu = true;
            }
        }

        if (startsNewAu)
            flushCurrent();

        current.insert(current.end(), data.begin() + static_cast<ptrdiff_t>(nal.startOffset),
            data.begin() + static_cast<ptrdiff_t>(nal.endOffset));
        if (isVcl)
            hasVcl = true;
    }

    if (hasVcl)
        flushCurrent();

    return accessUnits;
}

class HighResPacer
{
public:
    HighResPacer()
    {
        timer_ = CreateWaitableTimerExW(
            nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    }

    ~HighResPacer()
    {
        if (timer_)
            CloseHandle(timer_);
    }

    HighResPacer(const HighResPacer&) = delete;
    HighResPacer& operator=(const HighResPacer&) = delete;

    void WaitUntil(Clock::time_point target) const
    {
        const auto now = Clock::now();
        if (now >= target)
            return;
        if (timer_)
        {
            const auto remainingNs = std::chrono::duration_cast<std::chrono::nanoseconds>(target - now).count();
            const LONGLONG ticks100ns = remainingNs / 100;
            if (ticks100ns > 0)
            {
                LARGE_INTEGER due{};
                due.QuadPart = -ticks100ns;
                if (SetWaitableTimerEx(timer_, &due, 0, nullptr, nullptr, nullptr, 0))
                {
                    WaitForSingleObject(timer_, INFINITE);
                    return;
                }
            }
        }
        std::this_thread::sleep_until(target);
    }

private:
    HANDLE timer_ = nullptr;
};

namespace MockUnity
{
ComPtr<ID3D12Device> device;
ComPtr<ID3D12CommandQueue> queue;
ComPtr<ID3D12Fence> frameFence;
HANDLE fenceEvent = nullptr;
UINT64 frameFenceValue = 0;
IUnityGraphicsDeviceEventCallback deviceEvent = nullptr;
bool configured = false;
bool isHardwareAdapter = false;
std::string adapterName = "Unknown";
std::atomic<bool> stateViolation{false};
IUnityGraphics graphics{};
IUnityGraphicsD3D12v7 d3d12{};

IUnityInterface* UNITY_INTERFACE_API GetInterface(UnityInterfaceGUID guid)
{
    if (guid == GetUnityInterfaceGUID<IUnityGraphics>())
        return &graphics;
    if (guid == GetUnityInterfaceGUID<IUnityGraphicsD3D12v7>())
        return &d3d12;
    return nullptr;
}

UINT64 SignalFrame()
{
    const HRESULT hr = queue->Signal(frameFence.Get(), ++frameFenceValue);
    if (FAILED(hr))
        stateViolation.store(true);
    return frameFenceValue;
}

UINT64 UNITY_INTERFACE_API ExecuteCommandList(ID3D12GraphicsCommandList* list, int count,
    UnityGraphicsD3D12ResourceState* states)
{
    for (int i = 0; i < count; ++i)
    {
        if (states[i].expected != D3D12_RESOURCE_STATE_COMMON ||
            states[i].current != D3D12_RESOURCE_STATE_COMMON)
        {
            stateViolation.store(true);
        }
    }
    ID3D12CommandList* lists[]{list};
    queue->ExecuteCommandLists(1, lists);
    return SignalFrame();
}

IUnityInterfaces Initialize()
{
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
            adapterName = WideToUtf8(desc.Description);
            isHardwareAdapter = true;
            break;
        }
    }
    if (!device)
    {
        ComPtr<IDXGIAdapter> warp;
        CHECK_HR(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)));
        CHECK_HR(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)));
        adapterName = "Microsoft Basic Render Driver (WARP)";
        isHardwareAdapter = false;
    }

    D3D12_COMMAND_QUEUE_DESC queueDesc{};
    queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    CHECK_HR(device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&queue)));
    CHECK_HR(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&frameFence)));
    fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    CHECK(fenceEvent != nullptr);

    graphics.GetRenderer = []() -> UnityGfxRenderer { return kUnityGfxRendererD3D12; };
    graphics.RegisterDeviceEventCallback = [](IUnityGraphicsDeviceEventCallback callback) {
        deviceEvent = callback;
    };
    graphics.UnregisterDeviceEventCallback = [](IUnityGraphicsDeviceEventCallback callback) {
        if (deviceEvent == callback)
            deviceEvent = nullptr;
    };
    d3d12.GetDevice = [] { return device.Get(); };
    d3d12.GetFrameFence = [] { return frameFence.Get(); };
    d3d12.GetNextFrameFenceValue = [] { return frameFenceValue + 1; };
    d3d12.ExecuteCommandList = ExecuteCommandList;
    d3d12.GetCommandQueue = [] { return queue.Get(); };
    d3d12.ConfigureEvent = [](int eventId, const UnityD3D12PluginEventConfig*) {
        if (eventId == UZCV_RENDER_EVENT_UPDATE)
            configured = true;
    };

    IUnityInterfaces interfaces{};
    interfaces.GetInterface = GetInterface;
    return interfaces;
}

void WaitForGpu()
{
    const UINT64 target = SignalFrame();
    if (frameFence->GetCompletedValue() < target)
    {
        CHECK_HR(frameFence->SetEventOnCompletion(target, fenceEvent));
        const DWORD waitRes = WaitForSingleObject(fenceEvent, 15000);
        CHECK(waitRes == WAIT_OBJECT_0);
    }
    CHECK_HR(device->GetDeviceRemovedReason());
    CHECK(!stateViolation.load());
}

ComPtr<ID3D12Resource> CreateTexture(DXGI_FORMAT format, int width, int height)
{
    const CD3DX12_HEAP_PROPERTIES heap(D3D12_HEAP_TYPE_DEFAULT);
    const auto desc = CD3DX12_RESOURCE_DESC::Tex2D(
        format, static_cast<UINT64>(width), static_cast<UINT>(height), 1, 1);
    ComPtr<ID3D12Resource> texture;
    CHECK_HR(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
        D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&texture)));
    return texture;
}

void Shutdown()
{
    if (fenceEvent)
    {
        CloseHandle(fenceEvent);
        fenceEvent = nullptr;
    }
    frameFence.Reset();
    queue.Reset();
    device.Reset();
}
} // namespace MockUnity

struct StreamSlot
{
    uzcv_stream_t handle = UZCV_INVALID_STREAM;
    ComPtr<ID3D12Resource> tex0; // Y (NV12) or RGBA
    ComPtr<ID3D12Resource> tex1; // UV (NV12)
    uzcv_stream_stats_t baseStats{};
};

uzcv_stream_stats_t GetStats(uzcv_stream_t handle)
{
    uzcv_stream_stats_t stats{};
    CHECK(uzcv_get_stats(handle, &stats) == UZCV_OK);
    return stats;
}

double Percentile(std::vector<double> values, double p)
{
    if (values.empty())
        return 0.0;
    std::sort(values.begin(), values.end());
    const double rank = p * static_cast<double>(values.size());
    size_t idx = rank > 0.0 ? static_cast<size_t>(std::ceil(rank)) - 1 : 0;
    if (idx >= values.size())
        idx = values.size() - 1;
    return values[idx];
}

// A real producer drives this path. A pipe is consumed once and never copied to a file or a window.
void RunPipe(const BenchmarkOptions& opts, std::vector<StreamSlot>& slots, UnityRenderingEvent render)
{
    const HANDLE pipe = GetStdHandle(STD_INPUT_HANDLE);
    CHECK(GetFileType(pipe) == FILE_TYPE_PIPE && opts.format == UZCV_FORMAT_NV12);
    const auto codec = opts.codec == UZCV_CODEC_H264 ? AV_CODEC_ID_H264 : AV_CODEC_ID_HEVC;
    std::unique_ptr<AVCodecParserContext, decltype(&av_parser_close)> parser(av_parser_init(codec), av_parser_close);
    const auto release = [](AVCodecContext* c) { avcodec_free_context(&c); };
    std::unique_ptr<AVCodecContext, decltype(release)> context(avcodec_alloc_context3(avcodec_find_decoder(codec)), release);
    CHECK(parser && context && MockUnity::isHardwareAdapter);
    std::vector<uint8_t> input(65536 + AV_INPUT_BUFFER_PADDING_SIZE);
    size_t packets = 0;
    auto first = Clock::now(), last = first;
    auto nextRender = first;
    HighResPacer pacer;
    const auto period = std::chrono::duration_cast<Clock::duration>(
        std::chrono::duration<double>(1.0 / (opts.fps > 0 ? opts.fps : 1000)));
    size_t burst = 0, peakBatch = 0;
    double longestInputGap = 0;
    uint64_t firstSecondDrops = 0, peakQueued = 0;
    std::vector<Clock::time_point> lastSubmit(slots.size());
    double longestGap = 0;
    bool started = false;
    bool eof = false;
    while (!eof || Clock::now() - last < 350ms)
    {
        DWORD available = 0;
        const bool ended = !eof && !PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr);
        if (ended)
        {
            CHECK(GetLastError() == ERROR_BROKEN_PIPE);
            eof = true;
        }
        if (available || ended)
        {
            DWORD bytes = 0;
            if (!eof)
                CHECK(ReadFile(pipe, input.data(), (std::min)(available, 65536UL), &bytes, nullptr));
            std::memset(input.data() + bytes, 0, AV_INPUT_BUFFER_PADDING_SIZE);
            size_t batch = 0;
            for (int pos = 0; pos < static_cast<int>(bytes) || ended;)
            {
                uint8_t* data = nullptr;
                int size = 0;
                const int n = av_parser_parse2(parser.get(), context.get(), &data, &size, input.data() + pos,
                    static_cast<int>(bytes) - pos, AV_NOPTS_VALUE, AV_NOPTS_VALUE, -1);
                CHECK(n >= 0 && (n || size || eof));
                if (size)
                {
                    auto now = Clock::now();
                    if (packets)
                    {
                        if (now - last < 2ms) ++burst;
                        longestInputGap = (std::max)(longestInputGap, std::chrono::duration<double, std::milli>(now - last).count());
                    }
                    last = now;
                    if (packets == 0) first = last;
                    ++packets;
                    ++batch;
                    for (auto& s : slots)
                        CHECK(uzcv_push_packet(s.handle, data, size, UZCV_PTS_UNKNOWN, 0) == UZCV_OK);
                }
                if (ended) break;
                pos += n;
            }
            peakBatch = (std::max)(peakBatch, batch);
        }
        CHECK(eof || Clock::now() - last < 15s);
        if (Clock::now() < nextRender)
        {
            if (!available) pacer.WaitUntil((std::min)(nextRender, Clock::now() + 1ms));
            continue;
        }
        nextRender = (std::max)(nextRender + period, Clock::now());
        uint64_t drops = 0;
        for (size_t i = 0; i < slots.size(); ++i)
        {
            auto& s = slots[i];
            const auto st = GetStats(s.handle);
            if (st.frames_rendered != s.baseStats.frames_rendered)
            {
                const auto current = Clock::now();
                if (lastSubmit[i] != Clock::time_point{})
                    longestGap = (std::max)(longestGap, std::chrono::duration<double, std::milli>(current - lastSubmit[i]).count());
                lastSubmit[i] = current;
                s.baseStats = st;
            }
            peakQueued = (std::max)(peakQueued, uint64_t(st.queued_frames));
            drops += st.frames_dropped;
            if (s.tex0) continue;
            if (st.width <= 0 || st.height <= 0) continue;
            s.tex0 = MockUnity::CreateTexture(DXGI_FORMAT_R8_UNORM, st.width, st.height);
            s.tex1 = MockUnity::CreateTexture(DXGI_FORMAT_R8G8_UNORM, (st.width + 1) / 2, (st.height + 1) / 2);
            CHECK(uzcv_set_nv12_textures(s.handle, s.tex0.Get(), s.tex1.Get(), st.width, st.height) == UZCV_OK);
        }
        if (packets && Clock::now() - first < 1s) firstSecondDrops = drops;
        render(UZCV_RENDER_EVENT_UPDATE);
        if (!started && GetStats(slots.back().handle).frames_rendered)
        {
            std::printf("first_submit_ms=%.3f\n", std::chrono::duration<double, std::milli>(Clock::now() - first).count());
            started = true;
        }
    }
    MockUnity::WaitForGpu();
    CHECK(packets > 1);
    const double seconds = std::chrono::duration<double>(last - first).count();
    std::printf("input=pipe packets=%zu seconds=%.3f input_fps=%.3f streams=%zu\n",
        packets, seconds, (packets - 1) / seconds, slots.size());
    std::printf("arrival_under_2ms=%zu max_arrival_gap_ms=%.3f max_au_per_read=%zu peak_ready=%llu drops_first_sec=%llu\n",
        burst, longestInputGap, peakBatch, peakQueued, firstSecondDrops);
    std::printf("max_submission_gap_ms=%.3f\n", longestGap);
    bool lossless = true;
    for (size_t i = 0; i < slots.size(); ++i)
    {
        const auto& s = slots[i];
        const auto st = GetStats(s.handle);
        std::printf("stream=%d resolution=%dx%d backend=%s zero_copy=%d packets=%llu packet_drops=%llu decoded=%llu submitted=%llu dropped=%llu\n",
            s.handle, st.width, st.height, BackendName(st.active_backend), st.zero_copy_active, st.packets_received,
            st.packets_dropped, st.frames_decoded, st.frames_rendered, st.frames_dropped);
        CHECK(st.frames_rendered && st.packets_received == packets && !st.packets_dropped);
        CHECK(st.frames_rendered + st.frames_dropped == st.frames_decoded && st.queued_frames == 0);
        CHECK(lastSubmit[i] != Clock::time_point{} && last - lastSubmit[i] < 2s && longestGap < 2000);
        lossless &= st.frames_rendered == packets && st.frames_dropped == 0;
        if (opts.zeroCopy) CHECK(st.zero_copy_active);
    }
    std::printf("all_packets_submitted=%d\n", int(lossless));
}

struct Usage
{
    PROCESS_MEMORY_COUNTERS_EX memory{};
    DWORD handles = 0;
    DXGI_QUERY_VIDEO_MEMORY_INFO video{};

    explicit Usage(IDXGIAdapter3* adapter)
    {
        CHECK(GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory)));
        CHECK(GetProcessHandleCount(GetCurrentProcess(), &handles));
        CHECK_HR(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &video));
    }
};

int RunBenchmark(const BenchmarkOptions& opts)
{
    g_verboseLogs.store(opts.verbose);
    CHECK(uzcv_get_abi_version() == UZCV_ABI_VERSION);
    uzcv_set_log_callback(LogCallback);

    // Load bitstream and split into complete access units before timed measurement.
    std::vector<std::vector<uint8_t>> accessUnits;
    if (opts.bitstreamPath != "-")
    {
        accessUnits = SplitAnnexBAccessUnits(ReadFileBytes(opts.bitstreamPath), opts.codec);
        if (accessUnits.empty())
            throw std::runtime_error("No Annex-B access units found in " + opts.bitstreamPath);
    }

    auto interfaces = MockUnity::Initialize();
    const auto module = GetModuleHandleW(L"UnityZeroCopyVideo.dll");
    CHECK(module != nullptr);
    const auto load = reinterpret_cast<decltype(&UnityPluginLoad)>(GetProcAddress(module, "UnityPluginLoad"));
    const auto unload = reinterpret_cast<decltype(&UnityPluginUnload)>(GetProcAddress(module, "UnityPluginUnload"));
    CHECK(load != nullptr && unload != nullptr);

    load(&interfaces);
    CHECK(MockUnity::deviceEvent != nullptr);
    if (!MockUnity::configured)
        MockUnity::deviceEvent(kUnityGfxDeviceEventInitialize);
    CHECK(MockUnity::configured);

    const auto render = reinterpret_cast<UnityRenderingEvent>(uzcv_get_render_event_func());
    CHECK(render != nullptr);

    std::vector<StreamSlot> slots(static_cast<size_t>(opts.streams));
    auto destroyStreams = [&]() {
        for (auto& s : slots)
        {
            if (s.handle != UZCV_INVALID_STREAM)
            {
                uzcv_destroy_stream(s.handle);
                s.handle = UZCV_INVALID_STREAM;
            }
            s.tex0.Reset();
            s.tex1.Reset();
        }
    };
    auto cleanup = [&]() {
        destroyStreams();
        if (MockUnity::device)
        {
            MockUnity::WaitForGpu();
        }
        unload();
        MockUnity::Shutdown();
    };

    try
    {
        // Create all streams.
        const uzcv_stream_config_t config{
            sizeof(uzcv_stream_config_t),
            opts.codec,
            opts.backend,
            opts.format,
            opts.zeroCopy ? 1 : 0,
            0
        };
        auto create = [&]() {
            for (auto& s : slots)
            {
                s.handle = uzcv_create_stream(&config);
                CHECK(s.handle > 0);
            }
        };

        if (opts.bitstreamPath == "-")
        {
            CHECK(!opts.restarts);
            create();
            RunPipe(opts, slots, render);
            cleanup();
            return EXIT_SUCCESS;
        }

        // Warmup stage 1: push access units until all streams decode at least one frame and report resolution.
        const int64_t ptsStepUs = opts.fps > 0.0
            ? static_cast<int64_t>(std::llround(1'000'000.0 / opts.fps))
            : 16'667;
        size_t pushedCount = 0;
        int videoWidth = 0;
        int videoHeight = 0;

        auto pushNextAuToAll = [&]() {
            const auto& au = accessUnits[pushedCount % accessUnits.size()];
            const int64_t ptsUs = static_cast<int64_t>(pushedCount) * ptsStepUs;
            for (const auto& s : slots)
            {
                CHECK(uzcv_push_packet(s.handle, au.data(), au.size(), ptsUs, 0) == UZCV_OK);
            }
            ++pushedCount;
        };

        auto warmup = [&]() {
            create();
            pushedCount = videoWidth = videoHeight = 0;
            const auto warmupDeadline = Clock::now() + 20s;
            pushNextAuToAll();
            while (Clock::now() < warmupDeadline)
            {
                bool allDecoded = true;
                for (const auto& s : slots)
                {
                    const auto st = GetStats(s.handle);
                    if (st.frames_decoded < 1 || st.width <= 0 || st.height <= 0)
                    {
                        allDecoded = false;
                        break;
                    }
                    videoWidth = st.width;
                    videoHeight = st.height;
                }
                if (allDecoded)
                    break;
                std::this_thread::sleep_for(5ms);
                if (pushedCount < (std::min)(accessUnits.size(), size_t{16}))
                    pushNextAuToAll();
            }
            CHECK(videoWidth > 0 && videoHeight > 0);

            // Allocate and bind real D3D12 textures matching decoded stream dimensions.
            for (auto& s : slots)
            {
                if (opts.format == UZCV_FORMAT_NV12)
                {
                    const int uvWidth = (videoWidth + 1) / 2;
                    const int uvHeight = (videoHeight + 1) / 2;
                    s.tex0 = MockUnity::CreateTexture(DXGI_FORMAT_R8_UNORM, videoWidth, videoHeight);
                    s.tex1 = MockUnity::CreateTexture(DXGI_FORMAT_R8G8_UNORM, uvWidth, uvHeight);
                    CHECK(uzcv_set_nv12_textures(s.handle, s.tex0.Get(), s.tex1.Get(), videoWidth, videoHeight) == UZCV_OK);
                }
                else
                {
                    s.tex0 = MockUnity::CreateTexture(DXGI_FORMAT_R8G8B8A8_UNORM, videoWidth, videoHeight);
                    CHECK(uzcv_set_rgba_texture(s.handle, s.tex0.Get(), videoWidth, videoHeight) == UZCV_OK);
                }
            }

            // Warmup stage 2: pump OnRenderEvent until every stream renders at least one frame.
            const auto renderWarmupDeadline = Clock::now() + 20s;
            while (Clock::now() < renderWarmupDeadline)
            {
                render(UZCV_RENDER_EVENT_UPDATE);
                MockUnity::WaitForGpu();

                bool allRendered = true;
                bool needPacket = false;
                for (const auto& s : slots)
                {
                    const auto st = GetStats(s.handle);
                    if (st.frames_rendered < 1)
                    {
                        allRendered = false;
                        if (st.queued_frames == 0)
                            needPacket = true;
                    }
                }
                if (allRendered)
                    break;
                if (needPacket)
                    pushNextAuToAll();
                std::this_thread::sleep_for(2ms);
            }
            for (const auto& s : slots)
                CHECK(GetStats(s.handle).frames_rendered >= 1);
        };

        if (opts.restarts)
        {
            ComPtr<IDXGIFactory4> factory;
            ComPtr<IDXGIAdapter3> adapter;
            CHECK(MockUnity::isHardwareAdapter);
            CHECK_HR(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
            CHECK_HR(factory->EnumAdapterByLuid(MockUnity::device->GetAdapterLuid(), IID_PPV_ARGS(&adapter)));
            std::puts("round,first_ms,close_ms,active_private,active_local,active_handles,closed_private,closed_local,closed_handles");
            for (int i = 0; i <= opts.restarts; ++i)
            {
                const auto start = Clock::now();
                warmup();
                const auto ready = Clock::now();
                for (const auto& s : slots)
                {
                    const auto stats = GetStats(s.handle);
                    if (opts.zeroCopy) CHECK(stats.zero_copy_active);
                    if (opts.backend != UZCV_BACKEND_AUTO) CHECK(stats.active_backend == opts.backend);
                }
                const Usage active(adapter.Get());
                const auto stop = Clock::now();
                destroyStreams();
                MockUnity::WaitForGpu();
                const auto done = Clock::now();
                const Usage closed(adapter.Get());
                std::printf("%d,%.3f,%.3f,%zu,%llu,%lu,%zu,%llu,%lu\n", i,
                    std::chrono::duration<double, std::milli>(ready - start).count(),
                    std::chrono::duration<double, std::milli>(done - stop).count(),
                    active.memory.PrivateUsage, active.video.CurrentUsage, active.handles,
                    closed.memory.PrivateUsage, closed.video.CurrentUsage, closed.handles);
                std::fflush(stdout);
            }
            cleanup();
            return EXIT_SUCCESS;
        }
        warmup();

        // Drain any remaining warmup frames so queues and GPU are completely settled before timing.
        const auto drainDeadline = Clock::now() + 2s;
        while (Clock::now() < drainDeadline)
        {
            render(UZCV_RENDER_EVENT_UPDATE);
            MockUnity::WaitForGpu();
            std::this_thread::sleep_for(10ms);
            bool allEmpty = true;
            for (const auto& s : slots)
            {
                if (GetStats(s.handle).queued_frames > 0)
                {
                    allEmpty = false;
                    break;
                }
            }
            if (allEmpty)
                break;
        }
        MockUnity::WaitForGpu();

        // Snapshot baseline stream stats and process CPU times.
        for (auto& s : slots)
            s.baseStats = GetStats(s.handle);

        const HANDLE process = GetCurrentProcess();
        FILETIME ct0{}, et0{}, kt0{}, ut0{};
        CHECK(GetProcessTimes(process, &ct0, &et0, &kt0, &ut0) != 0);

        std::vector<double> renderEventMs;
        renderEventMs.reserve(static_cast<size_t>(opts.frames));

        const auto timedStart = Clock::now();

        if (opts.fps > 0.0)
        {
            HighResPacer pacer;
            const auto framePeriod = std::chrono::duration<double>(1.0 / opts.fps);

            // Push frame 0 at t = 0 so it decodes during interval [0, dt), then render on each tick 1..F.
            pushNextAuToAll();
            for (int f = 1; f <= opts.frames; ++f)
            {
                const auto target = timedStart +
                    std::chrono::duration_cast<Clock::duration>(framePeriod * static_cast<double>(f));
                pacer.WaitUntil(target);

                const auto r0 = Clock::now();
                render(UZCV_RENDER_EVENT_UPDATE);
                const auto r1 = Clock::now();
                renderEventMs.push_back(std::chrono::duration<double, std::milli>(r1 - r0).count());

                if (f < opts.frames)
                    pushNextAuToAll();
            }
            MockUnity::WaitForGpu();
        }
        else
        {
            // Unpaced max-throughput mode: push each frame and wait for decode+render across all streams.
            for (int f = 0; f < opts.frames; ++f)
            {
                pushNextAuToAll();
                const uint64_t expectedCount = static_cast<uint64_t>(f + 1);
                const auto frameDeadline = Clock::now() + 10s;

                while (Clock::now() < frameDeadline)
                {
                    bool allDecoded = true;
                    for (const auto& s : slots)
                    {
                        const auto st = GetStats(s.handle);
                        const uint64_t decDelta = st.frames_decoded - s.baseStats.frames_decoded;
                        if (decDelta < expectedCount)
                        {
                            allDecoded = false;
                            break;
                        }
                    }
                    if (allDecoded)
                        break;
                    SwitchToThread();
                }

                // Render until all streams have submitted this frame.
                const auto renderDeadline = Clock::now() + 10s;
                while (Clock::now() < renderDeadline)
                {
                    uint64_t renderedBefore = 0;
                    for (const auto& s : slots)
                        renderedBefore += GetStats(s.handle).frames_rendered;

                    const auto r0 = Clock::now();
                    render(UZCV_RENDER_EVENT_UPDATE);
                    const auto r1 = Clock::now();

                    uint64_t renderedAfter = 0;
                    bool allDone = true;
                    for (const auto& s : slots)
                    {
                        const auto st = GetStats(s.handle);
                        renderedAfter += st.frames_rendered;
                        const uint64_t done = (st.frames_rendered - s.baseStats.frames_rendered) +
                            (st.frames_dropped - s.baseStats.frames_dropped);
                        if (done < expectedCount)
                            allDone = false;
                    }
                    if (renderedAfter > renderedBefore)
                        renderEventMs.push_back(std::chrono::duration<double, std::milli>(r1 - r0).count());

                    MockUnity::WaitForGpu();
                    if (allDone)
                        break;
                    SwitchToThread();
                }
            }
        }

        const auto timedEnd = Clock::now();
        FILETIME ct1{}, et1{}, kt1{}, ut1{};
        CHECK(GetProcessTimes(process, &ct1, &et1, &kt1, &ut1) != 0);

        const double elapsedSec = std::chrono::duration<double>(timedEnd - timedStart).count();
        const double userCpuSec = FileTimeToSeconds(ut1) - FileTimeToSeconds(ut0);
        const double kernelCpuSec = FileTimeToSeconds(kt1) - FileTimeToSeconds(kt0);
        const double totalCpuSec = userCpuSec + kernelCpuSec;
        const uint32_t logicalCores = GetLogicalCoreCount();
        const double cpuCorePct = elapsedSec > 0.0 ? (totalCpuSec / elapsedSec) * 100.0 : 0.0;
        const double cpuSystemPct = cpuCorePct / static_cast<double>(logicalCores);

        uint64_t totalPackets = 0;
        uint64_t totalDecoded = 0;
        uint64_t totalRendered = 0;
        uint64_t totalDropped = 0;
        uint64_t totalPacketsDropped = 0;
        int zeroCopyCount = 0;
        int32_t activeBackend = UZCV_BACKEND_AUTO;
        bool mixedBackend = false;

        for (size_t i = 0; i < slots.size(); ++i)
        {
            const auto st = GetStats(slots[i].handle);
            const auto& base = slots[i].baseStats;
            totalPackets += (st.packets_received - base.packets_received);
            totalDecoded += (st.frames_decoded - base.frames_decoded);
            totalRendered += (st.frames_rendered - base.frames_rendered);
            totalDropped += (st.frames_dropped - base.frames_dropped);
            totalPacketsDropped += (st.packets_dropped - base.packets_dropped);
            if (st.zero_copy_active == 1)
                ++zeroCopyCount;
            if (i == 0)
                activeBackend = st.active_backend;
            else if (st.active_backend != activeBackend)
                mixedBackend = true;
        }

        const int zeroCopyActive = (zeroCopyCount == opts.streams) ? 1 : 0;
        const double dropPct = totalDecoded > 0
            ? (static_cast<double>(totalDropped) / static_cast<double>(totalDecoded)) * 100.0
            : 0.0;
        const double aggFps = elapsedSec > 0.0 ? static_cast<double>(totalRendered) / elapsedSec : 0.0;
        const double perStreamFps = opts.streams > 0 ? aggFps / static_cast<double>(opts.streams) : 0.0;
        const double renderAvgMs = !renderEventMs.empty()
            ? std::accumulate(renderEventMs.begin(), renderEventMs.end(), 0.0) / static_cast<double>(renderEventMs.size())
            : 0.0;
        const double renderP95Ms = Percentile(renderEventMs, 0.95);

        std::printf("=== uzcv_benchmark ===\n");
        std::printf("gpu_adapter=%s\n", MockUnity::adapterName.c_str());
        std::printf("cpu_logical_cores=%u\n", logicalCores);
        std::printf("codec=%s\n", CodecName(opts.codec));
        std::printf("access_units_loaded=%zu\n", accessUnits.size());
        std::printf("resolution=%dx%d\n", videoWidth, videoHeight);
        std::printf("streams=%d\n", opts.streams);
        std::printf("frames_per_stream=%d\n", opts.frames);
        std::printf("target_fps=%.2f\n", opts.fps);
        std::printf("format=%s\n", FormatName(opts.format));
        std::printf("backend_requested=%s\n", BackendName(opts.backend));
        std::printf("active_backend=%s\n", mixedBackend ? "mixed" : BackendName(activeBackend));
        std::printf("zero_copy_requested=%d\n", opts.zeroCopy ? 1 : 0);
        std::printf("zero_copy_active=%d\n", zeroCopyActive);
        std::printf("zero_copy_streams=%d/%d\n", zeroCopyCount, opts.streams);
        std::printf("elapsed_s=%.4f\n", elapsedSec);
        std::printf("packets_pushed=%llu\n", static_cast<unsigned long long>(totalPackets));
        std::printf("packets_dropped=%llu\n", static_cast<unsigned long long>(totalPacketsDropped));
        std::printf("frames_decoded=%llu\n", static_cast<unsigned long long>(totalDecoded));
        std::printf("frames_rendered=%llu\n", static_cast<unsigned long long>(totalRendered));
        std::printf("frames_dropped=%llu\n", static_cast<unsigned long long>(totalDropped));
        std::printf("drop_pct=%.2f\n", dropPct);
        std::printf("aggregate_fps=%.2f\n", aggFps);
        std::printf("per_stream_fps=%.2f\n", perStreamFps);
        std::printf("render_event_samples=%zu\n", renderEventMs.size());
        std::printf("render_event_avg_ms=%.4f\n", renderAvgMs);
        std::printf("render_event_p95_ms=%.4f\n", renderP95Ms);
        std::printf("cpu_time_s=%.4f\n", totalCpuSec);
        std::printf("cpu_core_pct=%.2f\n", cpuCorePct);
        std::printf("cpu_system_pct=%.2f\n", cpuSystemPct);
        std::fflush(stdout);

        cleanup();
        return EXIT_SUCCESS;
    }
    catch (...)
    {
        try { cleanup(); } catch (...) {}
        throw;
    }
}
} // namespace

int main(int argc, char** argv)
{
    try
    {
        BenchmarkOptions opts;
        if (!ParseArgs(argc, argv, opts))
        {
            PrintUsage(argv[0]);
            return EXIT_FAILURE;
        }
        return RunBenchmark(opts);
    }
    catch (const std::exception& error)
    {
        std::fprintf(stderr, "Benchmark error: %s\n", error.what());
        return EXIT_FAILURE;
    }
}
