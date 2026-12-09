<div align="center">

# UnityZeroCopyVideo

**외부 카메라·드론·로봇·커스텀 네트워크 SDK를 위한 MIT 오픈소스 Unity 6 제로카피 멀티 스트림 비디오 디코더 백엔드**

[![License: MIT](https://img.shields.io/badge/License-MIT-blue?style=flat-square)](#라이선스)
[![Unity: 6000.0+](https://img.shields.io/badge/Unity-6000.0%2B-000000?style=flat-square&logo=unity&logoColor=white)](#빠른-시작)
[![C ABI: v1](https://img.shields.io/badge/C%20ABI-v1-2EA44F?style=flat-square)](native/include/uzcv_api.h)
[![Backends: D3D12 · Vulkan · Metal](https://img.shields.io/badge/Backends-D3D12%20%C2%B7%20Vulkan%20%C2%B7%20Metal-5C2D91?style=flat-square)](#백엔드-지원-현황)

[English](README.md) | **한국어**

[특징](#왜-unityzerocopyvideo인가) · [벤치마크](#벤치마크) · [빠른 시작](#빠른-시작) · [백엔드](#백엔드-지원-현황) · [빌드 및 테스트](#빌드-및-테스트) · [로드맵](#로드맵)

</div>

---

## 왜 UnityZeroCopyVideo인가?

`UnityZeroCopyVideo`는 외부 SDK에서 전달되는 Raw Annex-B H.264/HEVC 비트스트림을 최소한의 렌더 스레드·CPU 부하로 Unity GPU 텍스처에 직접 공급하는 경량 Unity 6 네이티브 디코더 백엔드입니다.

- **제로카피 GPU NV12**: 검증된 Unity 6 + Windows Direct3D 12 제로카피(`D3D12VA` 및 `nvcuda.dll` 동적 로드 기반 `CUDA–D3D12 Interop`, CUDA SDK 재배포 불필요)를 제공하며, 하드웨어 인터롭을 사용할 수 없는 환경에서는 CPU 스테이징 NV12로 자동 폴백합니다.
- **1급 `uzcv_push_packet` 입력**: 별도 리먹싱이나 로컬 루프백 서버 없이, 어떤 백그라운드 SDK 스레드에서도 `uzcv_push_packet`(C/C++) 또는 `ZeroCopyVideoStream.PushPacket(IntPtr, ...)`(C#)로 Raw Annex-B H.264/HEVC 패킷을 직접 투입합니다.
- **동적 `1..N` 멀티 스트림**: 단일 네이티브 엔진 안에서 `uzcv_stream_t` 핸들로 임의 개수의 동시 스트림을 관리하며, 바운디드 저지연 프레임 큐와 논블로킹 펜스 기반 D3D12 슬롯 회수를 제공합니다.
- **Y/UV 텍스처 및 색 공간 메타데이터 직접 노출**: `YTexture`(`TextureFormat.R8`), `UVTexture`(`TextureFormat.RG16`), 스트림별 색 공간 메타데이터(`BT.709` / `BT.601` / `BT.2020`, `Limited` / `Full` 범위)를 노출해 [`NV12Decode.hlsl`](packages/com.paiams.zerocopy-video/Runtime/Shaders/NV12Decode.hlsl), `DualFisheyeSkybox`, 커스텀 URP/HDRP 셰이더에 바로 연결할 수 있습니다.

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
> **Non-Goals (명시적 비목표)**: `UnityZeroCopyVideo`는 범용 미디어 플레이어가 아닌 **디코더 백엔드**입니다.
> - `uzcv_open_url`(`libavformat`: MP4 / RTSP / SRT / UDP / RTMP)은 카메라 하드웨어나 외부 SDK 없이도 5분 만에 제로카피 파이프라인을 검증하기 위한 **온보딩·검증 어댑터**입니다.
> - 오디오 디코딩·믹싱, A/V 싱크, 타임라인/탐색(Seek) UI, 자막, HLS/DASH ABR, DRM은 의도적으로 범위에서 제외합니다.

---

## 벤치마크

측정 환경: [`native/tests/uzcv_benchmark.cpp`](native/tests/uzcv_benchmark.cpp) (`--frames 180 --fps 60`), **Intel Core i9-12900K (16C/24T) + NVIDIA GeForce RTX 3080 (드라이버 `32.0.16.2101`)**, Windows D3D12 + FFmpeg 8.1 LGPL.

### 핵심 요약: 8 × 1080p60 (합산 480 FPS)

| 모드 (8스트림) | 합산 FPS | 드롭률 | `OnRenderEvent` 평균 (P95) | 프로세스 CPU (코어 / 시스템) | 제로카피 대비 |
| :--- | :---: | :---: | :---: | :---: | :--- |
| **NV12 제로카피 ON** (`CUDA–D3D12`) | **479.76** | **0.00%** | **0.68 ms (1.15 ms)** | **21.34% (0.89%)** | **기준 (Baseline)** |
| **NV12 CPU 스테이징** (`enable_zero_copy=0`) | 478.10 | 0.28% | 2.48 ms (3.05 ms) | 63.99% (2.67%) | 업로드 `3.7×` 느림 · CPU `3.0×` 증가 |
| **RGBA CPU 스테이징** (`enable_zero_copy=0`) | 406.92 | 14.93% | 7.05 ms (9.69 ms) | 235.83% (9.83%) | 업로드 `10.4×` 느림 · CPU `11.1×` 증가 |

<details>
<summary>1/2/4/8스트림 전체 12회 측정표 및 재현 명령</summary>

| 모드 | 스트림 수 | 합산 FPS | 드롭률 | `OnRenderEvent` 평균 (P95) | 프로세스 CPU (코어 / 시스템) |
| :--- | :---: | :---: | :---: | :---: | :---: |
| **NV12 제로카피 ON** (`CUDA–D3D12`, `zero_copy_active=1`) | 1 | 59.99 | 0.00% | 0.23 ms (0.34 ms) | 4.69% (0.20%) |
| | 2 | 119.96 | 0.00% | 0.32 ms (0.54 ms) | 9.89% (0.41%) |
| | 4 | 239.92 | 0.00% | 0.42 ms (0.86 ms) | 10.93% (0.46%) |
| | **8** | **479.76** | **0.00%** | **0.68 ms (1.15 ms)** | **21.34% (0.89%)** |
| **NV12 CPU 스테이징** (`enable_zero_copy=0`) | 1 | 59.98 | 0.00% | 0.47 ms (0.74 ms) | 12.50% (0.52%) |
| | 2 | 119.93 | 0.00% | 0.87 ms (1.29 ms) | 24.46% (1.02%) |
| | 4 | 239.89 | 0.00% | 1.32 ms (1.80 ms) | 33.84% (1.41%) |
| | 8 | 478.10 | 0.28% | 2.48 ms (3.05 ms) | 63.99% (2.67%) |
| **RGBA CPU 스테이징** (`enable_zero_copy=0`) | 1 | 59.96 | 0.00% | 0.70 ms (1.06 ms) | 27.07% (1.13%) |
| | 2 | 119.90 | 0.00% | 1.34 ms (1.73 ms) | 52.04% (2.17%) |
| | 4 | 239.71 | 0.00% | 2.79 ms (3.43 ms) | 94.68% (3.94%) |
| | 8 | 406.92 | 14.93% | 7.05 ms (9.69 ms) | 235.83% (9.83%) |

**벤치마크 재현 명령** (네이티브 타깃 빌드 후 실행 — [빌드 및 테스트](#빌드-및-테스트) 또는 [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) 참고):

```powershell
# NV12 제로카피 ON (CUDA-D3D12)
.\uzcv_benchmark.exe --h264 path\to\1080p60.h264 --streams 8 --frames 180 --fps 60 --format nv12 --zero-copy 1 --backend auto

# NV12 CPU 스테이징 비교군
.\uzcv_benchmark.exe --h264 path\to\1080p60.h264 --streams 8 --frames 180 --fps 60 --format nv12 --zero-copy 0 --backend auto

# RGBA CPU 스테이징 비교군
.\uzcv_benchmark.exe --h264 path\to\1080p60.h264 --streams 8 --frames 180 --fps 60 --format rgba --zero-copy 0 --backend auto
```

</details>

---

## 빠른 시작

### 경로 A — 외부 SDK 연동 (C# / C++ + 커스텀 HLSL 셰이더)

전체 예제는 [`packages/com.paiams.zerocopy-video/Samples~/CustomSdkAdapter/`](packages/com.paiams.zerocopy-video/Samples~/CustomSdkAdapter/README.md) ([`CustomSdkAdapterExample.cs`](packages/com.paiams.zerocopy-video/Samples~/CustomSdkAdapter/CustomSdkAdapterExample.cs))를 참고하세요.

#### 1. C# 매니지드 SDK 콜백 (`IntPtr` 제로카피 푸시)

```csharp
using System;
using UnityEngine;
using UnityZeroCopyVideo;

// Unity 메인 스레드(OnEnable)에서 스트림 생성:
var stream = new ZeroCopyVideoStream(new UzcvStreamConfig
{
    Codec = UzcvCodec.H264,              // 또는 UzcvCodec.HEVC
    OutputFormat = UzcvOutputFormat.NV12,
    EnableZeroCopy = 1
});

// 백그라운드 SDK 스레드 어디서든 호출 가능 (호출 반환 시까지 버퍼 유효 유지):
UzcvResult res = stream.PushPacket(annexBPtr, sizeBytes, ptsUs);

// Unity 메인 스레드(Update): R8/RG16 텍스처와 색 공간 메타데이터를 커스텀 셰이더에 바인딩
if (stream.TryGetStats(out var stats) && stream.EnsureTextures(stats.Width, stats.Height))
{
    targetMaterial.SetTexture("_MainTex", stream.YTexture);
    targetMaterial.SetTexture("_UVTex", stream.UVTexture);
    targetMaterial.SetFloat("_ColorSpace", stats.ColorSpace);
    targetMaterial.SetFloat("_FullRange", stats.FullRange);
    targetMaterial.SetFloat("_UseNV12", 1f);
    targetMaterial.EnableKeyword("USE_NV12");
}

// 프레임당 1회(LateUpdate): Unity 렌더 스레드에서 GPU 업로드 실행
ZeroCopyVideoStream.IssueRenderEvent();
```

커스텀 HLSL 셰이더에서는 [`NV12Decode.hlsl`](packages/com.paiams.zerocopy-video/Runtime/Shaders/NV12Decode.hlsl)을 인클루드하고 `UZCV_SampleNV12(_MainTex, _UVTex, uv, _ColorSpace, _FullRange, true)`로 샘플링합니다.

#### 2. 네이티브 C++ 직접 푸시 (매니지드 경유 생략)

네이티브 SDK 브리지를 `UnityZeroCopyVideo`에 링크하고 [`native/include/uzcv_api.h`](native/include/uzcv_api.h)를 인클루드한 뒤, C#에서 받은 `stream.Handle`로 SDK 콜백 스레드에서 직접 호출합니다.

```cpp
#include "uzcv_api.h"

int32_t on_sdk_packet(uzcv_stream_t stream, const uint8_t* data, size_t size, int64_t pts_us)
{
    return uzcv_push_packet(stream, data, size, pts_us, 0);
}
```

### 경로 B — 5분 `UnitySample/` 멀티 스트림 데모

1. Windows(Direct3D 12) 환경의 **Unity 6 (`6000.0+`)**에서 [`UnitySample/`](UnitySample/) 프로젝트를 엽니다.
2. [`UnitySample/Assets/Scenes/MultiStreamSample.unity`](UnitySample/Assets/Scenes/MultiStreamSample.unity) 씬을 엽니다.
3. **Play**를 누르면 별도 카메라 하드웨어 없이 **4개의 동시 스트림**이 즉시 재생됩니다.
   - Raw Annex-B 패킷 푸시 스트림 3개 (`H.264 NV12`, `H.264 RGBA`, `HEVC NV12`)
   - `uzcv_open_url` 온보딩 어댑터 기반 로컬 MP4 스트림 1개

---

## 백엔드 지원 현황

| 그래픽 백엔드 | 플랫폼 | 제로카피 경로 | 폴백 | 검증 현황 |
| :--- | :--- | :--- | :--- | :--- |
| **Direct3D 12** | Windows x64 | `D3D12VA` 및 `CUDA–D3D12` | CPU 스테이징 NV12 / RGBA | ✅ **검증 완료** (RTX 3080 Unity 6 및 네이티브 CTest) |
| **Vulkan** | Windows x64 | CUDA 외부 메모리 (`VK_KHR_external_memory_win32`) | CPU 스테이징 NV12 / RGBA | 🟡 **CTest 검증 완료** (RTX 3080) · Unity Vulkan Player 검증 예정 (Unity 논리 디바이스의 `VK_KHR_external_memory_win32` 활성화 필요) |
| **Metal** | macOS 및 iOS | `VideoToolbox` + `CVMetalTextureCache` (NV12) | CPU 스테이징 NV12 / RGBA | 🟠 **구현 완료 — 하드웨어 미검증** (Windows x64 회귀 통과; Apple 환경 빌드 및 GPU 동작 검증 예정) |
| **Vulkan** | Linux / Android | `DMA-BUF` (`VK_KHR_external_memory_fd`) / `AHardwareBuffer` (`VK_ANDROID_external_memory_android_hardware_buffer`) | CPU 스테이징 NV12 / RGBA | 🗓️ **예정** (동일한 외부 슬롯 인터페이스 확장) |

전체 아키텍처, D3D12 펜스 기반 슬롯 회수 수명주기, Vulkan/Metal 리소스 관리 세부 사항은 [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md)를 참고하세요.

- **공용 C ABI**: [`native/include/uzcv_api.h`](native/include/uzcv_api.h)
- **UPM C# 런타임**: [`ZeroCopyVideoStream.cs`](packages/com.paiams.zerocopy-video/Runtime/ZeroCopyVideoStream.cs), [`ZeroCopyVideoPlayer.cs`](packages/com.paiams.zerocopy-video/Runtime/ZeroCopyVideoPlayer.cs), [`UzcvNative.cs`](packages/com.paiams.zerocopy-video/Runtime/UzcvNative.cs)
- **공통 NV12 셰이더 헤더**: [`NV12Decode.hlsl`](packages/com.paiams.zerocopy-video/Runtime/Shaders/NV12Decode.hlsl)
- **커스텀 SDK 어댑터 샘플**: [`Samples~/CustomSdkAdapter/README.md`](packages/com.paiams.zerocopy-video/Samples~/CustomSdkAdapter/README.md)

---

## 빌드 및 테스트

아래 모든 명령은 저장소 루트에서 실행하며 FFmpeg 8.1 개발 패키지(`FFMPEG_ROOT`)가 필요합니다.

<details>
<summary>Windows x64 — CMake, D3D12 / CUDA / Vulkan 및 CTest</summary>

Visual Studio 2022 x64 빌드를 구성합니다(`FFMPEG_ROOT`에는 FFmpeg 8.1 공유 개발 패키지 경로, `D3DX12_INCLUDE_DIR`에는 `d3dx12.h`가 있는 디렉터리 경로 지정).

```powershell
$build = Join-Path $env:TEMP 'uzcv-build'
cmake -S native -B $build -G "Visual Studio 17 2022" -A x64 `
  "-DFFMPEG_ROOT=C:/deps/ffmpeg-8.1-shared" "-DD3DX12_INCLUDE_DIR=C:/deps/d3dx12/include" `
  -DUZCV_BUILD_TESTS=ON -DUZCV_ENABLE_CUDA_D3D12=OFF
cmake --build $build --config Release
ctest --test-dir $build -C Release --output-on-failure
```

- **CUDA–D3D12**: 별도 빌드 디렉터리에서 `-DUZCV_ENABLE_CUDA_D3D12=ON`과 `-DCUDA_INCLUDE_DIR=<cuda.h가 있는 경로>`를 지정한 뒤 동일한 빌드·테스트 명령을 실행합니다.
- **Vulkan 및 CUDA–Vulkan**: `-DUZCV_ENABLE_VULKAN=ON`을 지정합니다(CMake가 `vulkan/vulkan.h`를 찾지 못하면 `-DVULKAN_INCLUDE_DIR=<vulkan include 경로>` 추가). CUDA–Vulkan 인터롭을 함께 빌드하려면 `-DUZCV_ENABLE_CUDA_VULKAN=ON`과 `-DCUDA_INCLUDE_DIR=<cuda.h가 있는 경로>`를 지정합니다. Vulkan GPU 테스트는 아래 명령으로 단독 실행할 수 있습니다.

```powershell
ctest --test-dir $build -C Release --output-on-failure -V -R '^uzcv_vulkan_test$'
```

`uzcv_vulkan_test`는 실행 시 `vulkan-1.dll`을 동적 로드해 H.264·HEVC NV12 GPU 픽셀 읽기, CPU 스테이징 폴백, 프레임 완료 후 리소스 회수를 검증합니다.

</details>

<details>
<summary>macOS (.bundle) 및 iOS (libUnityZeroCopyVideo.a)</summary>

Xcode와 대상 SDK·아키텍처에 맞춰 VideoToolbox를 활성화한 FFmpeg 8.1 빌드가 필요합니다.

```sh
# macOS -> UnityZeroCopyVideo.bundle 생성
cmake -S native -B build/macos -DCMAKE_BUILD_TYPE=Release \
  -DFFMPEG_ROOT=/path/to/ffmpeg-macos
cmake --build build/macos --config Release

# iOS -> libUnityZeroCopyVideo.a 생성 (__Internal로 P/Invoke 해결)
cmake -S native -B build/ios -G Xcode -DCMAKE_SYSTEM_NAME=iOS \
  -DCMAKE_OSX_SYSROOT=iphoneos -DCMAKE_OSX_ARCHITECTURES=arm64 \
  -DUZCV_IOS_STATIC_LIBRARY=ON -DFFMPEG_ROOT=/path/to/ffmpeg-ios
cmake --build build/ios --config Release
```

네이티브 프레임워크 의존성과 iOS 렌더링 플러그인 등록(`UnityRegisterRenderingPluginV5`) 방법은 [Apple 빌드 및 Unity 연동](docs/ARCHITECTURE.md#apple-build)을 참고하세요.

</details>

---

## 로드맵

- [x] `Insta360StreamPlugin` 코어 C++ 추출 및 UPM 패키지 스캐폴딩
- [x] **M1**: 동적 멀티 스트림 C ABI(`uzcv_api.h`), Windows D3D12VA 및 CUDA–D3D12 제로카피, 펜스 기반 슬롯 회수, CTest 스위트
- [x] **M2**: `libavformat` 온보딩 어댑터(`uzcv_open_url`), Unity 6 C# UPM 런타임, `CustomSdkAdapter` 샘플, `UnitySample/` 4스트림 씬, `uzcv_benchmark`
- [x] **M3**: Metal 제로카피 백엔드(`VideoToolbox` + `CVMetalTextureCache`) 및 CPU 스테이징 NV12/RGBA 업로드 *(Windows x64 회귀 테스트 통과; macOS/iOS 빌드 및 GPU 동작은 Apple 하드웨어 미검증)*
- **M4 — Vulkan 백엔드**
  - [x] 1단계 — `vkCmdCopyBufferToImage` 기반 CPU 스테이징 멀티 스트림 NV12/RGBA 업로드 (Windows + RTX 3080 검증 완료)
  - [x] 2단계 — Windows x64 CUDA 외부 메모리 NV12 제로카피 (RTX 3080 CTest 검증 완료)
  - [ ] Unity Vulkan 디바이스에 `VK_KHR_external_memory_win32`를 활성화한 환경에서 Player 종단 간 검증
  - [ ] 동일한 외부 슬롯 인터페이스를 Linux(`VK_KHR_external_memory_fd` / `DMA-BUF`)와 Android(`VK_ANDROID_external_memory_android_hardware_buffer` / `AHardwareBuffer`)로 확장

---

## 저장소 구조

```text
UnityZeroCopyVideo/
├── docs/
│   └── ARCHITECTURE.md                 # 전체 아키텍처, 슬롯 회수 및 빌드 레퍼런스
├── native/
│   ├── include/uzcv_api.h              # 버전 관리되는 공용 C ABI (UZCV_ABI_VERSION 1)
│   ├── src/                            # StreamManager, StreamDecoder, UrlInputWorker, FrameQueue, RenderAPI
│   └── tests/                          # C11 ABI, D3D12 스모크, Vulkan GPU 테스트, uzcv_benchmark
├── packages/
│   └── com.paiams.zerocopy-video/      # Unity UPM 패키지 (Unity 6000.0+)
│       ├── package.json
│       ├── Runtime/                    # UzcvNative, ZeroCopyVideoStream, ZeroCopyVideoPlayer
│       │   └── Shaders/                # NV12Decode.hlsl, UnlitNV12.shader
│       └── Samples~/CustomSdkAdapter/  # C# 매니지드 및 C++ 네이티브 SDK 연동 샘플
└── UnitySample/                        # 바로 실행 가능한 Unity 6 멀티 스트림 샘플 프로젝트
    └── Assets/Scenes/MultiStreamSample.unity
```

바로가기: [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) · [`packages/com.paiams.zerocopy-video/`](packages/com.paiams.zerocopy-video/) · [`UnitySample/`](UnitySample/) · [`native/`](native/)

---

## 라이선스

- **프로젝트 소스 코드**: [MIT License](LICENSE)
- **Unity PluginAPI 헤더** (`native/src/Unity/`): Unity Companion License
- **FFmpeg 공유 라이브러리**: LGPL (FFmpeg 8.1)
