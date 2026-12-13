<div align="center">

# Zero-Copy Video for Unity

**English** · [한국어](README.ko.md)

[![Unity 6000.0.81f1 tested](https://img.shields.io/badge/Unity-6000.0.81f1-181818)](UnitySample/ProjectSettings/ProjectVersion.txt)
[![Codecs — H.264 and HEVC](https://img.shields.io/badge/Codecs-H.264%20%7C%20HEVC-007ec6)](#camera-sdk)
[![Graphics APIs — D3D12, D3D11, Vulkan, Metal](https://img.shields.io/badge/APIs-D3D12%20%7C%20D3D11%20%7C%20Vulkan%20%7C%20Metal-e05d21)](#backend-support)
[![C ABI v1](https://img.shields.io/badge/C%20ABI-v1-548000)](native/include/uzcv_api.h)

Decode multiple live feeds from camera SDKs or RTSP into [Unity 6 textures](#custom-shaders).

[Quick start](#quick-start) · [Camera SDK](#camera-sdk) · [RTSP](#rtsp) · [4 × 1080p60 test](#benchmarks) · [Backends](#backend-support) · [Build and test](#build-and-test) · [License](#license)

</div>

---

Building a robot operator console or a drone ground station? Pass compressed video straight from your camera SDK’s callback thread, without remuxing or running a local server. If the camera already streams over RTSP, open its URL instead.

**Zero-copy NV12 on Windows x64.** With NVDEC, CUDA and Direct3D 12, decoded pixels stay on the GPU all the way to your shader. The plugin copies the compressed input. Check `player.LatestStats.ZeroCopyActive == 1` for each feed.

| What you have | Where to start |
| --- | --- |
| Annex B packets from a camera or drone SDK | [C# callback adapter](packages/com.paiams.zerocopy-video/Samples~/CustomSdkAdapter/CustomSdkAdapterExample.cs) for `IntPtr` or `byte[]`, or [`uzcv_push_packet`](native/include/uzcv_api.h) from C++ |
| An IP camera with an RTSP URL | [Open the URL](#rtsp) and let the plugin reconnect if the feed stops |
| A feed that falls behind under load | [Set a frame age limit](#stale-frames) to hide outdated pictures |
| A custom shader or a multi-camera display | Sample [Y and UV textures](#custom-shaders) directly and give each feed its own material |
| No camera yet | [Run the four-stream demo](#four-stream-demo) with synthetic clips |

## Quick start

**[Windows x64 package](docs/WINDOWS.md) · D3D12 and D3D11 · Experimental `0.1.0-exp.4`**

1. **From a clone**, [build the Windows package](docs/WINDOWS.md#rebuild-the-same-inputs) to get the installable tarball and demo ZIP.
2. **With the package**, choose **Install package from tarball…** in Unity Package Manager and select `com.paiams.zerocopy-video-win-x64.tgz`. Keep it in place. Install the [x64 Visual C++ runtime](https://learn.microsoft.com/cpp/windows/latest-supported-vc-redist). The package includes FFmpeg and runs without the CUDA Toolkit.
3. Put a material using [`UnityZeroCopyVideo/UnlitNV12`](packages/com.paiams.zerocopy-video/Runtime/Shaders/UnlitNV12.shader) on a Quad. Add [`ZeroCopyVideoPlayer`](packages/com.paiams.zerocopy-video/Runtime/ZeroCopyVideoPlayer.cs) and assign the Quad’s Renderer to **Target Renderer**. Use one player per feed.

### Camera SDK

For a managed callback, leave **Source URL** empty. Select **H264** or **HEVC** to match the SDK. Call `player.Open()` on Unity’s main thread before registering the callback. In your SDK bridge, import `UnityZeroCopyVideo` and keep a reference to the enabled component as `player`.

```csharp
public UzcvResult OnAccessUnit(byte[] data, int length, long ptsUs)
    => player.PushPacket(data, length, ptsUs);
```

Send **one complete Annex B access unit per call** in decode order. Start with the codec parameter sets and a keyframe. Pass timestamps in microseconds or use `UzcvNative.PtsUnknown`. Keep the buffer valid until the call returns. Check the return code on each call. Before calling `Close()`, unregister the callback and wait for outstanding calls to finish.

<details>
<summary>SDK-owned pointers and native C++ callbacks</summary>

For an `IntPtr`, use [`ZeroCopyVideoStream.PushPacket`](packages/com.paiams.zerocopy-video/Runtime/ZeroCopyVideoStream.cs) directly. The [adapter example](packages/com.paiams.zerocopy-video/Samples~/CustomSdkAdapter/README.md) covers stream creation, material binding, render events and teardown.

For a native callback, use the header and import library in `Documentation~/native/`. Pass the new `stream.Handle` to your bridge each time the stream opens.

```cpp
#include "uzcv_api.h"

int32_t on_packet(uzcv_stream_t stream, const uint8_t* data, size_t size, int64_t pts_us)
{
    return uzcv_push_packet(stream, data, size, pts_us, 0);
}
```

</details>

### RTSP

Save this as `RtspFeed.cs` and attach it to the same Quad as the enabled player. Set **Url** in the Inspector. A successful `OpenUrl` call starts an asynchronous connection. Watch `player.LatestStats.FramesRendered` for the first texture submission.

```csharp
using UnityEngine;
using UnityZeroCopyVideo;

[RequireComponent(typeof(ZeroCopyVideoPlayer))]
public sealed class RtspFeed : MonoBehaviour
{
    [SerializeField] string url = "";
    ZeroCopyVideoPlayer player;

    void OnEnable()
    {
        player = GetComponent<ZeroCopyVideoPlayer>();
        player.Codec = UzcvCodec.Auto;
        player.MaxLiveFrameAgeMs = 250;
        var result = player.OpenUrl(url);
        if (result != UzcvResult.Ok)
            Debug.LogError($"Could not start camera feed ({result})", this);
    }

    void OnDisable() => player.Close();
}
```

RTSP, RTP, UDP and RTMP retry after transient disconnects or three seconds without new decoded video during playback. Local files and HTTP downloads stop at EOF. Counters reset on reconnect.

### Stale frames

A frame counter can keep climbing while the picture falls behind. Set `MaxLiveFrameAgeMs` per camera to drop expired frames and hide old output on the next Unity update. This works for SDK packets and live URLs. The example uses 250 ms. The default is 0 (off).

`player.LiveFrameAgeUs` measures microseconds since the last submitted picture’s packet entered the local decoder. It excludes earlier capture and network delay. Check `player.LatestStats.PacketsDropped` for discarded compressed input and `FramesDropped` for pictures discarded after decoding.

### Four-stream demo

Extract `UnityZeroCopyVideo-Windows-test.zip`, keep the tarball beside `UnitySample/`, then open that project and play [MultiStreamSample.unity](UnitySample/Assets/Scenes/MultiStreamSample.unity). Choose **Restart All Streams** on `SampleController`. Check that all four `Rendered` counters advance again.

The scene uses [256 × 256 test patterns](UnitySample/SAMPLE_MEDIA.md). On the tested RTX 3080, D3D12 reported zero-copy for H.264 NV12, HEVC NV12 and MP4 NV12. The RGBA feed used CPU staging. The 1080p load test below uses a different source.

### Custom shaders

[`ZeroCopyVideoStream`](packages/com.paiams.zerocopy-video/Runtime/ZeroCopyVideoStream.cs) exposes `YTexture` (R8) and `UVTexture` (RG16). Use [`NV12Decode.hlsl`](packages/com.paiams.zerocopy-video/Runtime/Shaders/NV12Decode.hlsl) with the stream’s color space and range. Refresh bindings after a resolution change. The [SDK sample](packages/com.paiams.zerocopy-video/Samples~/CustomSdkAdapter/CustomSdkAdapterExample.cs) shows where to call `EnsureTextures` and `IssueRenderEvent`.

## Benchmarks

The load test fed **four synthetic H.264 streams at 1080p60 each** into a Unity 6000.0.81f1 Windows Player. It ran on an i9-12900K and RTX 3080 with D3D12, CUDA and NV12, targeting 120 FPS with VSync off. The four-stream test used the default age limit (off).

| Test | Observed result |
| --- | --- |
| `exp.4` · Two 45-second runs | 10,770 and 10,754 of 10,800 frames submitted. All 30 and 46 drops occurred during startup. P95 pixel latency was **31.35 ms** and **31.08 ms**. |
| `exp.4` · Restart all four feeds | All 10 D3D12 and 4 D3D11 restarts restored all four pictures. |
| `exp.4` · Local RTSP interruption | All four reconnects across two runs restored the expected color and resolution within 1.49–1.99 seconds of the sender restarting. |

Pixel latency runs from packet submission to reading a frame ID from a Unity render target. It excludes camera exposure and display scanout. The RTSP test used **one local synthetic sender** alongside three sample feeds.

**Endurance remains unverified for `exp.4`.** In an eight-hour run, `exp.3` missed 16,183 of 6,912,000 submissions and reached 1.33 seconds of pixel latency. The new age limit passed a 400 ms render stall test on both graphics APIs. Under load, the player may hide a feed until a fresh picture arrives.

[Measured results and limitations (Korean)](docs/REALTIME-RESULTS.ko.md) · [Reproduction guide (Korean)](docs/REALTIME.ko.md) · [Unity test harness](scripts/Test-Realtime.ps1)

<details>
<summary>Earlier native benchmark · 1, 2, 4 and 8 streams</summary>

This earlier D3D12 test used an RTX 3080 and i9-12900K. Each run fed only 180 frames per stream at 60 FPS, roughly three seconds. It measures native render callbacks outside Unity. See the [benchmark source](native/tests/uzcv_benchmark.cpp) and [package comparison](docs/WINDOWS-REVIEW.md).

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

After building the [native targets](#build-and-test), run the following commands from the benchmark executable’s directory.

```powershell
# NV12 Zero-Copy ON (CUDA-D3D12)
.\uzcv_benchmark.exe --h264 path\to\1080p60.h264 --streams 8 --frames 180 --fps 60 --format nv12 --zero-copy 1 --backend auto

# NV12 CPU-Staged baseline
.\uzcv_benchmark.exe --h264 path\to\1080p60.h264 --streams 8 --frames 180 --fps 60 --format nv12 --zero-copy 0 --backend auto

# RGBA CPU-Staged baseline
.\uzcv_benchmark.exe --h264 path\to\1080p60.h264 --streams 8 --frames 180 --fps 60 --format rgba --zero-copy 0 --backend auto
```

</details>

## Backend support

| Graphics API | Decoded pixels | Verification |
| --- | --- | --- |
| **Windows x64 · D3D12** | CUDA → NV12 on the GPU when NVDEC and Unity use the same compatible adapter. RGBA uses CPU staging. | Unity Player on RTX 3080. Hardware decoding alone does not guarantee zero-copy. |
| **Windows x64 · D3D11** | CPU staging for both NV12 and RGBA | Unity Player and native WARP readback |
| Windows · Vulkan | Optional CUDA interop in a separate native build | Native GPU tests on RTX 3080. Unity Vulkan Player testing is pending. |
| macOS and iOS · Metal | VideoToolbox with `CVMetalTextureCache` | Implementation available. Apple builds and hardware remain unverified. |

The Windows package includes D3D12 and D3D11. Direct D3D12VA output needs separate reference surfaces and `libavcodec 62.28.x`. The verified zero-copy path here uses CUDA. The package focuses on video decoding and excludes audio playback, seeking, HLS/DASH, DRM, SRT and HTTPS.

## Build and test

Follow the [Windows build guide](docs/WINDOWS.md) to prepare the pinned FFmpeg SDK. From the repository root, choose a fresh output directory and run the package and Player checks.

```powershell
./scripts/Pack-Windows.ps1 -FFmpegRoot C:/deps/uzcv-ffmpeg -BuildDir C:/uzcv/out -RequireGpu
./scripts/Test-WindowsPlayer.ps1 -BuildDir C:/uzcv/out
```

`-RequireGpu` checks H.264 and HEVC pixel output on D3D11VA, D3D12VA and CUDA. You can omit it on a build machine. Run the Player check on a compatible NVIDIA system with Unity 6000.0.81f1.

<details>
<summary>Verify the package and test rejected inputs</summary>

Run these checks on your own local build in a VS 2022 Developer PowerShell with Python 3.11+ and PowerShell 7.4+. The [archive check](tests/windows/check_archives.py) compares the tarball, demo, source snapshot, DLL imports and CycloneDX inventory. The [rejection tests](tests/windows/Test-Rejections.ps1) exercise 31 failure cases on copies under the build directory and run the local ABI probe.

```powershell
python -B tests/windows/check_archives.py C:/uzcv/out
./tests/windows/Test-Rejections.ps1 -BuildDir C:/uzcv/out
```

</details>

[Native C ABI](native/include/uzcv_api.h) · [C# bindings](packages/com.paiams.zerocopy-video/Runtime/UzcvNative.cs) · [Architecture and native builds (Korean)](docs/ARCHITECTURE.md) · [Windows package review (Korean)](docs/WINDOWS-REVIEW.md)

These optional builds produce native libraries. The first Windows example disables CUDA interop.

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

## License

The project’s original code is under the [MIT License](LICENSE). See [third-party notices](THIRD_PARTY_NOTICES.md) for the Unity rendering sample, Unity Companion License headers and other dependencies. [Sample clip provenance](UnitySample/SAMPLE_MEDIA.md) documents the test media.

The Windows package uses FFmpeg 8.1.4 under LGPL-3.0-or-later. The tarball contains license texts and notices in `Documentation~/` and corresponding sources and build scripts in `Documentation~/source/`.

**Before shipping a Player**, review the [distribution checklist](THIRD_PARTY_NOTICES.md#when-distributing-a-player) and [FFmpeg guidance](https://ffmpeg.org/legal.html). Unity does not automatically copy these files into your Player. Plan for notices, corresponding source, compatible DLL replacement and debugging of modifications. Review codec patent terms for your target markets.

**Unity code in earlier revisions.** The embedded D3D11 shaders in `6195f26` through `f9a1846` and the D3D12 shaders in `6195f26` came from Unity’s NativeRenderingPlugin. When using older revisions, see the [upstream MIT notice](ThirdPartyLicenses/Unity-NativeRenderingPlugin.txt) and the [Unity Companion License](ThirdPartyLicenses/Unity-Companion.txt) for headers that specify it. Both texts were added in `8c85574`.

This project is independent of Unity Technologies and its affiliates and receives no sponsorship from them. Unity is a trademark or registered trademark of Unity Technologies or its affiliates in the U.S. and elsewhere.
