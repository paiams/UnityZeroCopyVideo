<div align="center">

# UnityZeroCopyVideo

**MIT open-source Unity 6 Zero-Copy Multi-Stream Decoder Backend for external camera, drone, robot, and custom network SDKs**

[![Status](https://img.shields.io/badge/status-M4%20Stage%202%20CTest--verified-brightgreen?style=flat-square)](#roadmap)
[![Graphics](https://img.shields.io/badge/Graphics-D3D12%20(Verified)%20%7C%20Vulkan%20(CTest--verified)%20%7C%20Metal-5C2D91?style=flat-square)](#roadmap)
[![FFmpeg](https://img.shields.io/badge/FFmpeg-8.1%20LGPL-007808?style=flat-square)](#architecture)
[![Unity](https://img.shields.io/badge/Unity-6000.0%2B-000000?style=flat-square)](#quickstart)
[![License](https://img.shields.io/badge/license-MIT-blue?style=flat-square)](#license)

**English** · [한국어](README.ko.md)

</div>

---

## What It Is (and What It Is Not)

`UnityZeroCopyVideo` is **not** a generic media player. It is an **MIT open-source Unity 6 zero-copy multi-stream decoder backend**—a lightweight native building block for external camera, drone, robotics, telemetry, and custom network SDKs that need to push raw Annex-B H.264/HEVC bitstreams straight into Unity GPU textures with minimal render-thread and CPU overhead.

### Core Differentiators

- **First-class raw Annex-B packet push**: Feed H.264/HEVC elementary packets directly from any background SDK thread via `uzcv_push_packet` (C/C++) or `ZeroCopyVideoStream.PushPacket(IntPtr, ...)` (C#)—no remuxing, no local loopback server.
- **Dynamic `1..N` concurrent streams**: Manage arbitrary concurrent `uzcv_stream_t` handles inside a single native engine with bounded low-latency frame queues and non-blocking, fence-driven D3D12 slot retirement.
- **Verified Unity 6 + Windows D3D12 zero-copy**: Hardware decoding via `D3D12VA` and `CUDA–D3D12 Interop` (with dynamic `nvcuda.dll` loading, zero CUDA SDK redistribution required) plus automatic fallback to CPU-staged NV12 when hardware interop is unavailable.
- **Shader-ready NV12 plane & metadata exposure**: Directly exposes `YTexture` (`TextureFormat.R8`), `UVTexture` (`TextureFormat.RG16`), and per-stream color-space metadata (`BT.709` / `BT.601` / `BT.2020`, `Limited` / `Full` range) for custom shaders—[`NV12Decode.hlsl`](packages/com.paiams.zerocopy-video/Runtime/Shaders/NV12Decode.hlsl), `DualFisheyeSkybox`, and URP/HDRP shader graphs.

### Non-Goals

- **`uzcv_open_url` is an onboarding & verification adapter**: Built-in `libavformat` support (MP4 / RTSP / SRT / UDP / RTMP) exists so developers can verify zero-copy playback in 5 minutes without attaching camera hardware or an external SDK.
- **Not a general-purpose media player**: This project intentionally omits audio decoding/mixing, A/V synchronization, timeline/seeking UI, subtitles, HLS/DASH adaptive bitrate streaming, and DRM.

---

## Measured Benchmark (RTX 3080, 1080p 60fps H.264)

Measured with [`native/tests/uzcv_benchmark.cpp`](native/tests/uzcv_benchmark.cpp) (`--frames 180 --fps 60`) on **Intel Core i9-12900K (16C/24T) + NVIDIA GeForce RTX 3080 (Driver `32.0.16.2101`)**, Windows D3D12 + FFmpeg 8.1 LGPL.

> **8-Stream Headline**: At **480 aggregate FPS** (8 × 1080p60), NV12 Zero-Copy achieves **0.00% frame drops**, **3.7× faster** `OnRenderEvent` upload than CPU-staged NV12 (**10.4× faster** than CPU-staged RGBA), and **3.0× / 11.1× lower** process CPU usage.

| Mode | Streams | Aggregate FPS | Drop Rate | `OnRenderEvent` Avg (P95) | Process CPU (Core / Sys) |
| :--- | :---: | :---: | :---: | :---: | :---: |
| **NV12 Zero-Copy ON** (`CUDA–D3D12`, `zero_copy_active=1`) | 1 | 59.99 | 0.00% | 0.23 ms (0.34 ms) | 4.69% (0.20%) |
| | 2 | 119.96 | 0.00% | 0.32 ms (0.54 ms) | 9.89% (0.41%) |
| | 4 | 239.92 | 0.00% | 0.42 ms (0.86 ms) | 10.93% (0.46%) |
| | **8** | **479.76** | **0.00%** | **0.68 ms (1.15 ms)** | **21.34% (0.89%)** |
| **NV12 CPU-Staged** (`enable_zero_copy=0`) | 1 | 59.98 | 0.00% | 0.47 ms (0.74 ms) | 12.50% (0.52%) |
| | 2 | 119.93 | 0.00% | 0.87 ms (1.29 ms) | 24.46% (1.02%) |
| | 4 | 239.89 | 0.00% | 1.32 ms (1.80 ms) | 33.84% (1.41%) |
| | 8 | 478.10 | 0.28% | 2.48 ms (3.05 ms) | 63.99% (2.67%) |
| **RGBA CPU-Staged** (`enable_zero_copy=0`) | 1 | 59.96 | 0.00% | 0.70 ms (1.06 ms) | 27.07% (1.13%) |
| | 2 | 119.90 | 0.00% | 1.34 ms (1.73 ms) | 52.04% (2.17%) |
| | 4 | 239.71 | 0.00% | 2.79 ms (3.43 ms) | 94.68% (3.94%) |
| | 8 | 406.92 | 14.93% | 7.05 ms (9.69 ms) | 235.83% (9.83%) |

### Reproducing the Benchmark

Build the native targets (see [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md)), then run `uzcv_benchmark` against any 1080p60 Annex-B H.264 bitstream:

```powershell
# NV12 Zero-Copy ON (CUDA-D3D12)
.\uzcv_benchmark.exe --h264 path\to\1080p60.h264 --streams 8 --frames 180 --fps 60 --format nv12 --zero-copy 1 --backend auto

# NV12 CPU-Staged baseline
.\uzcv_benchmark.exe --h264 path\to\1080p60.h264 --streams 8 --frames 180 --fps 60 --format nv12 --zero-copy 0 --backend auto

# RGBA CPU-Staged baseline
.\uzcv_benchmark.exe --h264 path\to\1080p60.h264 --streams 8 --frames 180 --fps 60 --format rgba --zero-copy 0 --backend auto
```

---

## Quickstart

### Path A — Production SDK Integration (Raw Annex-B Push)

See the complete adapter sample in [`packages/com.paiams.zerocopy-video/Samples~/CustomSdkAdapter/`](packages/com.paiams.zerocopy-video/Samples~/CustomSdkAdapter/README.md) ([`CustomSdkAdapterExample.cs`](packages/com.paiams.zerocopy-video/Samples~/CustomSdkAdapter/CustomSdkAdapterExample.cs)).

#### 1. Managed C# SDK Callback (`IntPtr` Zero-Copy Push)

```csharp
using System;
using UnityEngine;
using UnityZeroCopyVideo;

// Create stream on Unity's main thread (OnEnable):
var stream = new ZeroCopyVideoStream(new UzcvStreamConfig
{
    Codec = UzcvCodec.H264,              // or UzcvCodec.HEVC
    OutputFormat = UzcvOutputFormat.NV12,
    EnableZeroCopy = 1
});

// Call from ANY background SDK thread (keep buffer valid until PushPacket returns):
UzcvResult res = stream.PushPacket(annexBPtr, sizeBytes, ptsUs);

// On Unity's main thread (Update): bind raw R8/RG16 planes + color metadata to your custom shader
if (stream.TryGetStats(out var stats) && stream.EnsureTextures(stats.Width, stats.Height))
{
    targetMaterial.SetTexture("_MainTex", stream.YTexture);
    targetMaterial.SetTexture("_UVTex", stream.UVTexture);
    targetMaterial.SetFloat("_ColorSpace", stats.ColorSpace);
    targetMaterial.SetFloat("_FullRange", stats.FullRange);
    targetMaterial.SetFloat("_UseNV12", 1f);
    targetMaterial.EnableKeyword("USE_NV12");
}

// Once per frame (LateUpdate): trigger native GPU upload on Unity's render thread
ZeroCopyVideoStream.IssueRenderEvent();
```

In your custom HLSL shader, include [`NV12Decode.hlsl`](packages/com.paiams.zerocopy-video/Runtime/Shaders/NV12Decode.hlsl) and sample with `UZCV_SampleNV12(_MainTex, _UVTex, uv, _ColorSpace, _FullRange, true)`.

#### 2. Native C++ Direct Push (Bypassing Managed Hop)

Link your native SDK bridge against `UnityZeroCopyVideo`, include [`native/include/uzcv_api.h`](native/include/uzcv_api.h), pass `stream.Handle` from C# to C++, and push packets directly from the SDK callback thread:

```cpp
#include "uzcv_api.h"

int32_t on_sdk_packet(uzcv_stream_t stream, const uint8_t* data, size_t size, int64_t pts_us)
{
    return uzcv_push_packet(stream, data, size, pts_us, 0);
}
```

### Path B — 5-Minute Zero-Copy Onboarding (No Camera Hardware Required)

1. Open [`UnitySample/`](UnitySample/) in **Unity 6 (`6000.0+`)** on Windows (Direct3D 12).
2. Open [`UnitySample/Assets/Scenes/MultiStreamSample.unity`](UnitySample/Assets/Scenes/MultiStreamSample.unity).
3. Press **Play** to run **4 concurrent streams** out of the box:
   - 3 raw Annex-B packet-push streams (`H.264 NV12`, `H.264 RGBA`, `HEVC NV12`)
   - 1 local MP4 stream via the `uzcv_open_url` onboarding adapter

---

## Architecture

See [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) for the full architecture, D3D12 slot retirement lifecycle, and CMake build/test instructions.

| Graphics backend | Zero-copy path | Verification |
| :--- | :--- | :--- |
| Direct3D 12 (Windows x64) | D3D12VA and CUDA–D3D12 | Unity 6 and native CTest |
| Vulkan (Windows x64) | CUDA external memory via `VK_KHR_external_memory_win32`, with CPU-staged fallback | Native CTest on RTX 3080. Unity Vulkan Player verification is pending and requires the extension on Unity's logical device. |
| Metal (macOS and iOS) | VideoToolbox and `CVMetalTextureCache` for NV12, with CPU-staged NV12/RGBA fallback | Implemented. Apple compilation and GPU runtime verification pending. |

On Windows, configure with `-DUZCV_ENABLE_VULKAN=ON` and provide `VULKAN_INCLUDE_DIR` if CMake cannot find `vulkan/vulkan.h`. To build CUDA–Vulkan interop, enable `UZCV_ENABLE_CUDA_VULKAN` and point `CUDA_INCLUDE_DIR` to the directory containing `cuda.h`. The native `uzcv_vulkan_test` loads `vulkan-1.dll` at runtime and checks H.264 and HEVC NV12 GPU readback, CPU-staged fallback, and frame-safe resource retirement.

- **Public C ABI**: [`native/include/uzcv_api.h`](native/include/uzcv_api.h)
- **UPM C# Runtime**: [`ZeroCopyVideoStream.cs`](packages/com.paiams.zerocopy-video/Runtime/ZeroCopyVideoStream.cs), [`ZeroCopyVideoPlayer.cs`](packages/com.paiams.zerocopy-video/Runtime/ZeroCopyVideoPlayer.cs), [`UzcvNative.cs`](packages/com.paiams.zerocopy-video/Runtime/UzcvNative.cs)
- **Reusable NV12 Shader Include**: [`packages/com.paiams.zerocopy-video/Runtime/Shaders/NV12Decode.hlsl`](packages/com.paiams.zerocopy-video/Runtime/Shaders/NV12Decode.hlsl)
- **Custom SDK Adapter Sample**: [`packages/com.paiams.zerocopy-video/Samples~/CustomSdkAdapter/README.md`](packages/com.paiams.zerocopy-video/Samples~/CustomSdkAdapter/README.md)

### Build for macOS and iOS

Use Xcode and an FFmpeg 8.1 build with VideoToolbox enabled for the target SDK and architecture. Run these commands from the repository root.

```sh
cmake -S native -B build/macos -DCMAKE_BUILD_TYPE=Release \
  -DFFMPEG_ROOT=/path/to/ffmpeg-macos
cmake --build build/macos --config Release

cmake -S native -B build/ios -G Xcode -DCMAKE_SYSTEM_NAME=iOS \
  -DCMAKE_OSX_SYSROOT=iphoneos -DCMAKE_OSX_ARCHITECTURES=arm64 \
  -DUZCV_IOS_STATIC_LIBRARY=ON -DFFMPEG_ROOT=/path/to/ffmpeg-ios
cmake --build build/ios --config Release
```

The macOS build produces `UnityZeroCopyVideo.bundle`. The iOS build produces `libUnityZeroCopyVideo.a` and Unity resolves its P/Invokes via `__Internal`. See the [Apple build and Unity integration instructions](docs/ARCHITECTURE.md#apple-build) for native dependencies and iOS rendering plugin registration.

---

## Project Structure

```text
UnityZeroCopyVideo/
├── docs/
│   └── ARCHITECTURE.md
├── native/
│   ├── include/uzcv_api.h              # Versioned generic C ABI (UZCV_ABI_VERSION 1)
│   ├── src/                            # StreamManager, StreamDecoder, UrlInputWorker, FrameQueue, RenderAPI
│   └── tests/                          # C11 ABI, D3D12 smoke, Vulkan GPU test, uzcv_benchmark
├── packages/
│   └── com.paiams.zerocopy-video/      # Unity UPM package (Unity 6000.0+)
│       ├── package.json
│       ├── Runtime/                    # UzcvNative, ZeroCopyVideoStream, ZeroCopyVideoPlayer
│       │   └── Shaders/                # NV12Decode.hlsl, UnlitNV12.shader
│       └── Samples~/CustomSdkAdapter/  # Managed C# & native C++ SDK integration sample
└── UnitySample/                        # Ready-to-run Unity 6 multi-stream sample project
    └── Assets/Scenes/MultiStreamSample.unity
```

---

## Roadmap

- [x] Core C++ extraction from `Insta360StreamPlugin` & UPM skeleton
- [x] **M1**: Dynamic multi-stream C API (`uzcv_api.h`), Windows D3D12VA & CUDA–D3D12 zero-copy, fence-driven slot retirement, and CTest suite
- [x] **M2**: `libavformat` onboarding adapter (`uzcv_open_url`), Unity 6 C# UPM runtime, `CustomSdkAdapter` sample, `UnitySample/` 4-stream scene, and `uzcv_benchmark`
- [x] **M3**: Metal zero-copy backend (`VideoToolbox` + `CVMetalTextureCache`) and CPU-staged NV12/RGBA uploads. Windows x64 regression tests passed. macOS/iOS compilation and GPU runtime remain unverified on Apple hardware.
- **M4 — Vulkan backend**
  - [x] Stage 1 — CPU-staged multi-stream NV12/RGBA uploads via `vkCmdCopyBufferToImage`, verified on Windows with an NVIDIA GeForce RTX 3080.
  - [x] Stage 2 — CUDA external-memory NV12 zero-copy on Windows x64, verified by CTest on an NVIDIA GeForce RTX 3080.
  - [ ] Unity Vulkan Player end-to-end verification with `VK_KHR_external_memory_win32` enabled on Unity's Vulkan device.
  - [ ] Extend the same external-slot interface to Linux (`VK_KHR_external_memory_fd` / DMA-BUF) and Android (`VK_ANDROID_external_memory_android_hardware_buffer` / AHardwareBuffer).

---

## License

- Project source code: [MIT License](LICENSE)
- Unity PluginAPI headers (`native/src/Unity/`): Unity Companion License
- FFmpeg shared libraries: LGPL
