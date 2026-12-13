<div align="center">

# UnityZeroCopyVideo

**Unity 6 zero-copy multi-stream video decoder backend for external camera, drone, robot, and custom network SDKs.**

[![Licenses](https://img.shields.io/badge/Licenses-MIT%20%2B%20third%20party-blue?style=flat-square)](#license)
[![Unity: 6000.0+](https://img.shields.io/badge/Unity-6000.0%2B-000000?style=flat-square&logo=unity&logoColor=white)](#quick-start)
[![C ABI: v1](https://img.shields.io/badge/C%20ABI-v1-2EA44F?style=flat-square)](native/include/uzcv_api.h)
[![Backends: D3D12 · Vulkan · Metal](https://img.shields.io/badge/Backends-D3D12%20%C2%B7%20Vulkan%20%C2%B7%20Metal-5C2D91?style=flat-square)](#backend-support)

**English** | [한국어](README.ko.md)

[Why](#why-unityzerocopyvideo) · [Benchmarks](#benchmarks) · [Quick Start](#quick-start) · [Backends](#backend-support) · [Build & Test](#build-and-test) · [Roadmap](#roadmap)

</div>

---

## Why UnityZeroCopyVideo?

`UnityZeroCopyVideo` is a lightweight native decoder backend for Unity 6 that pushes raw Annex-B H.264/HEVC bitstreams straight into Unity GPU textures with minimal render-thread and CPU overhead.

- **GPU NV12**: CUDA–D3D12 interop avoids a CPU round trip for decoded pixels on supported hardware. Direct `D3D12VA` output requires `libavcodec 62.28.x` and compatible decoder capabilities. Check `ZeroCopyActive` at runtime: hardware decoding alone does not rule out CPU staging.
- **First-Class `uzcv_push_packet`**: Push raw Annex-B H.264/HEVC elementary packets directly from any background SDK thread via `uzcv_push_packet` (C/C++) or `ZeroCopyVideoStream.PushPacket(IntPtr, ...)` (C#) — no remuxing, no local loopback server.
- **Dynamic `1..N` Multi-Stream**: Manage arbitrary concurrent `uzcv_stream_t` handles inside a single native engine with bounded low-latency frame queues and non-blocking, fence-driven D3D12 slot retirement.
- **Y/UV textures and color metadata**: Use `YTexture` (`R8`), `UVTexture` (`RG16`), color space (`BT.709` / `BT.601` / `BT.2020`) and range (`Limited` / `Full`) with [`NV12Decode.hlsl`](packages/com.paiams.zerocopy-video/Runtime/Shaders/NV12Decode.hlsl). See [`UnlitNV12.shader`](packages/com.paiams.zerocopy-video/Runtime/Shaders/UnlitNV12.shader) for a working example.

```mermaid
flowchart LR
    Src["External SDK / URL<br/>(Annex-B H.264 / HEVC)"] --> Push["uzcv_push_packet<br/>(Any Thread)"]
    Push --> Dec["HW Decoder<br/>(NVDEC / D3D12VA / VideoToolbox)"]
    Dec -->|"Zero-Copy"| ZC["GPU Zero-Copy NV12<br/>(CUDA / D3D12VA / CVMetalTextureCache)"]
    Dec -.->|"Auto Fallback"| CPU["CPU-Staged NV12 / RGBA"]
    ZC --> Tex["Unity R8 / RG16 Textures<br/>(YTexture + UVTexture)"]
    CPU --> Tex
    Tex --> Shader["Custom Shader<br/>(NV12Decode.hlsl / URP / HDRP)"]
```

> [!NOTE]
> **Non-Goals**: `UnityZeroCopyVideo` is a **decoder backend**, not a general-purpose media player.
> - `uzcv_open_url` (`libavformat`: MP4 / RTSP / UDP / RTMP) lets you test the decoder without a camera SDK.
> - Audio decoding/mixing, A/V synchronization, timeline/seeking UI, subtitles, HLS/DASH adaptive bitrate streaming, and DRM are intentionally out of scope.

---

## Benchmarks

The figures below are earlier reference measurements. See [Windows candidate validation](docs/WINDOWS-REVIEW.md) for the controlled comparisons.

Measured with [`native/tests/uzcv_benchmark.cpp`](native/tests/uzcv_benchmark.cpp) (`--frames 180 --fps 60`) on **Intel Core i9-12900K (16C/24T) + NVIDIA GeForce RTX 3080 (Driver `32.0.16.2101`)**, Windows D3D12 + FFmpeg 8.1 LGPL.

### Headline: 8 × 1080p60 (480 Aggregate FPS)

| Mode (8 Streams) | Aggregate FPS | Drop Rate | `OnRenderEvent` Avg (P95) | Process CPU (Core / Sys) | vs. Zero-Copy |
| :--- | :---: | :---: | :---: | :---: | :--- |
| **NV12 Zero-Copy ON** (`CUDA–D3D12`) | **479.76** | **0.00%** | **0.68 ms (1.15 ms)** | **21.34% (0.89%)** | **Baseline** |
| **NV12 CPU-Staged** (`enable_zero_copy=0`) | 478.10 | 0.28% | 2.48 ms (3.05 ms) | 63.99% (2.67%) | `3.7×` slower upload · `3.0×` higher CPU |
| **RGBA CPU-Staged** (`enable_zero_copy=0`) | 406.92 | 14.93% | 7.05 ms (9.69 ms) | 235.83% (9.83%) | `10.4×` slower upload · `11.1×` higher CPU |

<details>
<summary>Full 12-run 1080p60 matrix & reproduction commands</summary>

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

**Reproducing the Benchmark** (after building the native targets — see [Build & Test](#build-and-test) or [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md)):

```powershell
# NV12 Zero-Copy ON (CUDA-D3D12)
.\uzcv_benchmark.exe --h264 path\to\1080p60.h264 --streams 8 --frames 180 --fps 60 --format nv12 --zero-copy 1 --backend auto

# NV12 CPU-Staged baseline
.\uzcv_benchmark.exe --h264 path\to\1080p60.h264 --streams 8 --frames 180 --fps 60 --format nv12 --zero-copy 0 --backend auto

# RGBA CPU-Staged baseline
.\uzcv_benchmark.exe --h264 path\to\1080p60.h264 --streams 8 --frames 180 --fps 60 --format rgba --zero-copy 0 --backend auto
```

</details>

---

## Quick Start

### Install on Windows x64

See the [real-time test guide (Korean)](docs/REALTIME.ko.md) for four independent 1080p60 decoder channels, pixel age, drops, reconnects, memory and restart measurements in a Windows Player.

The [measured results and limits (Korean)](docs/REALTIME-RESULTS.ko.md) cover the eight-hour run that exceeded the loss and latency limits, the new frame age limit and its shorter follow-up tests.

**Installing** — In Unity 6 Package Manager, select **Install package from tarball…** and choose `com.paiams.zerocopy-video-win-x64.tgz`. Keep it in place. Install the [x64 Visual C++ v14 runtime](https://learn.microsoft.com/cpp/windows/latest-supported-vc-redist). You do not need a separate FFmpeg installation or CUDA Toolkit.

**Scope** — Direct3D 12 and 11, H.264 and HEVC, local MP4, HTTP, RTSP, RTP, UDP and RTMP. The package excludes SRT, HTTPS and Vulkan. CUDA–D3D12 needs matching adapters and a compatible driver. The [pinned headers](https://github.com/FFmpeg/nv-codec-headers/tree/c69278340ab1d5559c7d7bf0edf615dc33ddbba7) list Windows driver 551.76 or newer.

**Building from source** — Follow the [online and offline build guide](docs/WINDOWS.md). From a new directory without spaces on Ubuntu 24.04 x64 or WSL, run `bash /path/to/repo/scripts/Build-FFmpeg.sh` with GCC, make, pkgconf, NASM 2.16.01, curl, GnuPG, tar and xz. It fetches and checks the sources and llvm-mingw and verifies the FFmpeg signature. Copy all of `work/sdk` to Windows. Use PowerShell 7.4+, VS 2022 C++ x64, CMake 3.21+ and CTest.

```powershell
./scripts/Pack-Windows.ps1 -FFmpegRoot C:/deps/uzcv-ffmpeg -BuildDir build/Windows-x64 -RequireGpu
./scripts/Test-WindowsPlayer.ps1 -BuildDir build/Windows-x64
```

Use a fresh output directory each time. `-RequireGpu` requires real H.264 and HEVC readback from D3D11VA, D3D12VA and CUDA zero-copy. Omit this switch on build machines without those capabilities. Run the separate Player gate on a compatible NVIDIA machine with Unity 6000.0.81f1. The [review record](docs/WINDOWS-REVIEW.md) covers the evidence and open rights questions.

### Path A — External SDK Integration (C# / C++ + Custom HLSL Shader)

The [Custom SDK Adapter](packages/com.paiams.zerocopy-video/Samples~/CustomSdkAdapter/README.md) is a template, not a video source. Wire your SDK into [`CustomSdkAdapterExample.cs`](packages/com.paiams.zerocopy-video/Samples~/CustomSdkAdapter/CustomSdkAdapterExample.cs). Unregister the callback and wait for outstanding calls before disposing the stream. Refresh the handle on each open.

#### 1. Managed C# SDK callback (`IntPtr` input)

Submit one complete Annex-B access unit per call, including parameter sets at startup. Use microseconds or `UzcvNative.PtsUnknown`. The native decoder copies the compressed input before returning; zero-copy refers to decoded pixels.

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

### Path B — Four-stream demo

1. Extract `UnityZeroCopyVideo-Windows-test.zip` into a new folder. Keep `UnitySample/` and the `.tgz` side by side. The project references only the local tarball and built-in Unity modules.
2. Open [`MultiStreamSample.unity`](UnitySample/Assets/Scenes/MultiStreamSample.unity) in Unity 6 on Windows and press **Play**. The scene pushes three Annex-B clips (H.264 NV12, HEVC NV12, H.264 RGBA) and opens one local MP4 (NV12).
3. Check that all four `Rendered` counters are positive, then choose **Restart All Streams** from the controller component menu on `SampleController` and check again. `Rendered` counts successful submissions, not displayed frames. Expect `Zero-copy off` for RGBA and all Direct3D 11 uploads.

On an RTX 3080, the Unity 6000.0.81f1 Windows Player test checked color and motion in all four rendered quads at startup and after two restarts under Direct3D 11 and 12. All three NV12 streams used CUDA zero-copy on Direct3D 12.

---

## Backend Support

| Backend | Platform | Zero-Copy Path | Fallback | Status |
| :--- | :--- | :--- | :--- | :--- |
| **Direct3D 12** | Windows x64 | CUDA–D3D12 or conditional D3D12VA | CPU-staged NV12 / RGBA | CUDA–D3D12 tested on RTX 3080 |
| **Direct3D 11** | Windows x64 | None | CPU-staged NV12 / RGBA | Native WARP NV12 readback, including replacement and restart |
| **Vulkan** | Windows x64 | CUDA external memory (`VK_KHR_external_memory_win32`) | CPU-staged NV12 / RGBA | 🟡 **CTest-verified** on RTX 3080 · Unity Vulkan Player verification pending (requires `VK_KHR_external_memory_win32` on Unity's logical device) |
| **Metal** | macOS & iOS | `VideoToolbox` + `CVMetalTextureCache` (NV12) | CPU-staged NV12 / RGBA | 🟠 **Implemented — unverified on hardware** (Windows x64 regression passed; Apple compile & GPU runtime pending) |
| **Vulkan** | Linux / Android | `DMA-BUF` (`VK_KHR_external_memory_fd`) / `AHardwareBuffer` (`VK_ANDROID_external_memory_android_hardware_buffer`) | CPU-staged NV12 / RGBA | 🗓️ **Planned** (extending the same external-slot interface) |

For full architecture details, D3D12 fence-driven slot retirement, and Vulkan/Metal resource lifecycles, see [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md).

- **Public C ABI**: [`native/include/uzcv_api.h`](native/include/uzcv_api.h)
- **UPM C# Runtime**: [`ZeroCopyVideoStream.cs`](packages/com.paiams.zerocopy-video/Runtime/ZeroCopyVideoStream.cs), [`ZeroCopyVideoPlayer.cs`](packages/com.paiams.zerocopy-video/Runtime/ZeroCopyVideoPlayer.cs), [`UzcvNative.cs`](packages/com.paiams.zerocopy-video/Runtime/UzcvNative.cs)
- **Reusable NV12 Shader Include**: [`NV12Decode.hlsl`](packages/com.paiams.zerocopy-video/Runtime/Shaders/NV12Decode.hlsl)
- **Custom SDK Adapter Sample**: [`Samples~/CustomSdkAdapter/README.md`](packages/com.paiams.zerocopy-video/Samples~/CustomSdkAdapter/README.md)

---

## Build and Test

These commands build native binaries, not a Unity package. Run them from the repository root with FFmpeg 8.1 development files (`FFMPEG_ROOT`). The first Windows example leaves CUDA–D3D12 off, unlike the [packaging script](scripts/Pack-Windows.ps1).

<details>
<summary>Windows x64 — CMake, D3D12 / CUDA / Vulkan & CTest</summary>

Configure and build with Visual Studio 2022 x64 (`FFMPEG_ROOT` pointing to FFmpeg 8.1 shared dev package, `D3DX12_INCLUDE_DIR` pointing to the directory containing `d3dx12.h`):

```powershell
$build = Join-Path $env:TEMP 'uzcv-build'
cmake -S native -B $build -G "Visual Studio 17 2022" -A x64 `
  "-DFFMPEG_ROOT=C:/deps/ffmpeg-8.1-shared" "-DD3DX12_INCLUDE_DIR=C:/deps/d3dx12/include" `
  -DUZCV_BUILD_TESTS=ON -DUZCV_ENABLE_CUDA_D3D12=OFF
cmake --build $build --config Release
ctest --test-dir $build -C Release --output-on-failure
```

- **CUDA–D3D12**: Pass `-DUZCV_ENABLE_CUDA_D3D12=ON` (add `-DCUDA_INCLUDE_DIR=<path-to-cuda.h>` for SDKs without `ffnvcodec/dynlink_cuda.h`) in a separate build directory, then run the same build and CTest commands.
- **Vulkan & CUDA–Vulkan**: Pass `-DUZCV_ENABLE_VULKAN=ON` (and `-DVULKAN_INCLUDE_DIR=<path-to-vulkan-include>` if CMake cannot locate `vulkan/vulkan.h`). To enable CUDA–Vulkan interop, also pass `-DUZCV_ENABLE_CUDA_VULKAN=ON` with the same CUDA header rules. Run the Vulkan GPU test directly with:

```powershell
ctest --test-dir $build -C Release --output-on-failure -V -R '^uzcv_vulkan_test$'
```

`uzcv_vulkan_test` dynamically loads `vulkan-1.dll` at runtime and verifies H.264/HEVC NV12 GPU readback, CPU-staged fallback, and frame-safe resource retirement.

</details>

<details>
<summary>macOS (.bundle) & iOS (libUnityZeroCopyVideo.a)</summary>

Requires Xcode and an FFmpeg 8.1 build with VideoToolbox enabled for the target SDK and architecture.

```sh
# macOS -> produces UnityZeroCopyVideo.bundle
cmake -S native -B build/macos -DCMAKE_BUILD_TYPE=Release \
  -DFFMPEG_ROOT=/path/to/ffmpeg-macos
cmake --build build/macos --config Release

# iOS -> produces libUnityZeroCopyVideo.a (P/Invoke via __Internal)
cmake -S native -B build/ios -G Xcode -DCMAKE_SYSTEM_NAME=iOS \
  -DCMAKE_OSX_SYSROOT=iphoneos -DCMAKE_OSX_ARCHITECTURES=arm64 \
  -DUZCV_IOS_STATIC_LIBRARY=ON -DFFMPEG_ROOT=/path/to/ffmpeg-ios
cmake --build build/ios --config Release
```

See the [Apple build and Unity integration instructions](docs/ARCHITECTURE.md#apple-build) for native framework dependencies and iOS rendering plugin registration (`UnityRegisterRenderingPluginV5`).

</details>

---

## Roadmap

- [x] Core C++ extraction from `Insta360StreamPlugin` & UPM package skeleton
- [x] **M1**: Dynamic multi-stream C ABI (`uzcv_api.h`), Windows D3D12VA & CUDA–D3D12 zero-copy, fence-driven slot retirement, and CTest suite
- [x] **M2**: `libavformat` onboarding adapter (`uzcv_open_url`), Unity 6 C# UPM runtime, `CustomSdkAdapter` sample, `UnitySample/` 4-stream scene, and `uzcv_benchmark`
- [x] **M3**: Metal zero-copy backend (`VideoToolbox` + `CVMetalTextureCache`) and CPU-staged NV12/RGBA uploads *(Windows x64 regression passed; macOS/iOS build & GPU runtime unverified on Apple hardware)*
- **M4 — Vulkan Backend**
  - [x] Stage 1 — CPU-staged multi-stream NV12/RGBA uploads via `vkCmdCopyBufferToImage` (verified on Windows + RTX 3080)
  - [x] Stage 2 — CUDA external-memory NV12 zero-copy on Windows x64 (CTest-verified on RTX 3080)
  - [ ] Unity Vulkan Player end-to-end verification with `VK_KHR_external_memory_win32` enabled on Unity's Vulkan device
  - [ ] Extend the external-slot interface to Linux (`VK_KHR_external_memory_fd` / `DMA-BUF`) and Android (`VK_ANDROID_external_memory_android_hardware_buffer` / `AHardwareBuffer`)

---

## Repository Layout

```text
UnityZeroCopyVideo/
├── docs/
│   └── ARCHITECTURE.md                 # Full architecture, slot retirement & build reference
├── native/
│   ├── include/uzcv_api.h              # Versioned public C ABI (UZCV_ABI_VERSION 1)
│   ├── src/                            # StreamManager, StreamDecoder, UrlInputWorker, FrameQueue, RenderAPI
│   └── tests/                          # C11 ABI, D3D11/12 smoke, Vulkan GPU test, uzcv_benchmark
├── packages/
│   └── com.paiams.zerocopy-video/      # Unity UPM package (Unity 6000.0+)
│       ├── package.json
│       ├── Runtime/                    # UzcvNative, ZeroCopyVideoStream, ZeroCopyVideoPlayer
│       │   └── Shaders/                # NV12Decode.hlsl, UnlitNV12.shader
│       └── Samples~/CustomSdkAdapter/  # Managed C# & native C++ SDK integration sample
└── UnitySample/                        # Unity 6 demo; requires the native runtime
    └── Assets/Scenes/MultiStreamSample.unity
```

Quick links: [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) · [`packages/com.paiams.zerocopy-video/`](packages/com.paiams.zerocopy-video/) · [`UnitySample/`](UnitySample/) · [`native/`](native/)

---

## License

- Original code: [MIT](LICENSE). See [third-party notices](THIRD_PARTY_NOTICES.md) for the Unity rendering sample MIT notice and the separately marked Unity Companion License headers. [Sample media provenance](UnitySample/SAMPLE_MEDIA.md).
- Windows package: **FFmpeg 8.1.4 (LGPL-3.0-or-later)**. Find the corresponding source archives and build script inside the tarball at `Documentation~/source/`, with the LGPLv3 and GPLv3 texts and notices in `Documentation~/`.
- **Shipping a Player?** Unity does not copy this folder automatically. Include notices, licenses and corresponding source in the final distribution and allow replacement with compatible DLLs and debugging of modifications. Review [FFmpeg guidance](https://ffmpeg.org/legal.html) and applicable codec patent terms separately.
