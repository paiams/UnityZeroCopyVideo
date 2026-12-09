<div align="center">

# UnityZeroCopyVideo

**외부 카메라·드론·로봇·커스텀 네트워크 SDK를 위한 MIT 오픈소스 Unity 6 제로카피 멀티 스트림 디코더 백엔드**

[![Status](https://img.shields.io/badge/status-M4%20Stage%202%20CTest--verified-brightgreen?style=flat-square)](#로드맵)
[![Graphics](https://img.shields.io/badge/Graphics-D3D12%20(Verified)%20%7C%20Vulkan%20(CTest--verified)%20%7C%20Metal-5C2D91?style=flat-square)](#로드맵)
[![FFmpeg](https://img.shields.io/badge/FFmpeg-8.1%20LGPL-007808?style=flat-square)](#아키텍처)
[![Unity](https://img.shields.io/badge/Unity-6000.0%2B-000000?style=flat-square)](#빠른-시작)
[![License](https://img.shields.io/badge/license-MIT-blue?style=flat-square)](#라이선스)

[English](README.md) · **한국어**

</div>

---

## 정체성 및 범위 (What It Is / Non-Goals)

`UnityZeroCopyVideo`는 범용 미디어 플레이어가 **아닙니다**. 외부 카메라, 드론, 로봇, 커스텀 네트워크 SDK에서 전달되는 Raw Annex-B H.264/HEVC 스트림을 최소한의 렌더 스레드·CPU 부하로 Unity GPU 텍스처에 직접 공급하는 **MIT 오픈소스 Unity 6 제로카피 멀티 스트림 디코더 백엔드(빌딩 블록)**입니다.

### 4가지 핵심 차별점

- **1급 Raw Annex-B H.264/HEVC 패킷 푸시**: 별도 리먹싱이나 로컬 루프백 서버 없이, 어떤 백그라운드 SDK 스레드에서도 `uzcv_push_packet`(C/C++) 또는 `ZeroCopyVideoStream.PushPacket(IntPtr, ...)`(C#)로 비트스트림을 직접 투입합니다.
- **단일 네이티브 엔진 내 `1..N` 동적 멀티 스트림**: `uzcv_stream_t` 핸들로 여러 스트림을 동적으로 관리하며, 바운디드 저지연 큐와 논블로킹 펜스 기반 D3D12 슬롯 회수를 제공합니다.
- **검증된 Unity 6 + Windows D3D12 제로카피**: `D3D12VA` 및 `CUDA–D3D12 Interop`(`nvcuda.dll` 동적 로드, MIT)을 지원하며, 하드웨어 인터롭을 사용할 수 없는 환경에서는 CPU 스테이징 NV12로 자동 폴백합니다.
- **커스텀 셰이더용 NV12 플레인·메타데이터 직접 노출**: `YTexture`(`TextureFormat.R8`), `UVTexture`(`TextureFormat.RG16`), 색 공간 메타데이터(`BT.709` / `BT.601` / `BT.2020`, `Limited` / `Full` 범위)를 그대로 노출해 [`NV12Decode.hlsl`](packages/com.paiams.zerocopy-video/Runtime/Shaders/NV12Decode.hlsl), `DualFisheyeSkybox`, URP/HDRP 셰이더에 바로 연결할 수 있습니다.

### Non-Goals (명시적 비목표)

- **`uzcv_open_url`은 온보딩·검증용 어댑터입니다**: `libavformat` 기반 입력(MP4 / RTSP / SRT / UDP / RTMP)은 카메라 SDK나 하드웨어 없이도 5분 만에 제로카피 파이프라인을 테스트할 수 있도록 제공하는 보조 어댑터입니다.
- **범용 미디어 플레이어를 지향하지 않습니다**: 오디오 디코딩·믹싱 및 A/V 싱크, 타임라인/탐색(Seek) UI, 자막, HLS/DASH ABR, DRM은 구현 대상에서 제외합니다.

---

## 실측 벤치마크 (RTX 3080, 1080p 60fps H.264)

측정 환경: [`native/tests/uzcv_benchmark.cpp`](native/tests/uzcv_benchmark.cpp) (`--frames 180 --fps 60`), **Intel Core i9-12900K (16C/24T) + NVIDIA GeForce RTX 3080 (드라이버 `32.0.16.2101`)**, Windows D3D12 + FFmpeg 8.1 LGPL.

> **8스트림 핵심 요약**: **합산 480 FPS** (8 × 1080p60)에서 NV12 제로카피는 **프레임 드롭 0.00%**, CPU 스테이징 NV12 대비 **3.7× 빠른** `OnRenderEvent` 업로드(**RGBA 대비 10.4×**), 프로세스 CPU 사용량 **3.0× / 11.1× 절감**을 달성했습니다.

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

### 벤치마크 재현 명령

네이티브 타깃을 빌드한 뒤([`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) 참고), 1080p60 Annex-B H.264 비트스트림으로 `uzcv_benchmark`를 실행합니다.

```powershell
# NV12 제로카피 ON (CUDA-D3D12)
.\uzcv_benchmark.exe --h264 path\to\1080p60.h264 --streams 8 --frames 180 --fps 60 --format nv12 --zero-copy 1 --backend auto

# NV12 CPU 스테이징 비교군
.\uzcv_benchmark.exe --h264 path\to\1080p60.h264 --streams 8 --frames 180 --fps 60 --format nv12 --zero-copy 0 --backend auto

# RGBA CPU 스테이징 비교군
.\uzcv_benchmark.exe --h264 path\to\1080p60.h264 --streams 8 --frames 180 --fps 60 --format rgba --zero-copy 0 --backend auto
```

---

## 빠른 시작

### 경로 A — 프로덕션 SDK 연동 (Raw Annex-B 패킷 푸시)

전체 예제는 [`packages/com.paiams.zerocopy-video/Samples~/CustomSdkAdapter/`](packages/com.paiams.zerocopy-video/Samples~/CustomSdkAdapter/README.md) ([`CustomSdkAdapterExample.cs`](packages/com.paiams.zerocopy-video/Samples~/CustomSdkAdapter/CustomSdkAdapterExample.cs))를 참고하세요.

#### 1. C# 매니지드 SDK 콜백 (`IntPtr` 직접 전달)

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

### 경로 B — 5분 제로카피 온보딩 (카메라 하드웨어 불필요)

1. Windows(Direct3D 12) 환경의 **Unity 6 (`6000.0+`)**에서 [`UnitySample/`](UnitySample/) 프로젝트를 엽니다.
2. [`UnitySample/Assets/Scenes/MultiStreamSample.unity`](UnitySample/Assets/Scenes/MultiStreamSample.unity) 씬을 엽니다.
3. **Play**를 누르면 별도 장비 없이 **4개의 동시 스트림**이 즉시 재생됩니다.
   - Raw Annex-B 패킷 푸시 스트림 3개 (`H.264 NV12`, `H.264 RGBA`, `HEVC NV12`)
   - `uzcv_open_url` 온보딩 어댑터 기반 로컬 MP4 스트림 1개

---

## 아키텍처

전체 아키텍처, D3D12 펜스 기반 슬롯 회수 수명주기, CMake 빌드 및 테스트 명령은 [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md)를 참고하세요.

| 그래픽 백엔드 | 제로카피 경로 | 검증 현황 |
| :--- | :--- | :--- |
| Direct3D 12 (Windows x64) | D3D12VA, CUDA–D3D12 | Unity 6 및 네이티브 CTest |
| Vulkan (Windows x64) | `VK_KHR_external_memory_win32`를 통한 CUDA 외부 메모리, CPU 스테이징 폴백 | RTX 3080에서 네이티브 CTest 통과. Unity Vulkan Player 검증은 Unity의 논리 디바이스에 해당 확장이 활성화되어야 진행할 수 있습니다. |
| Metal (macOS 및 iOS) | VideoToolbox와 `CVMetalTextureCache`를 이용한 NV12 제로카피, CPU 스테이징 NV12/RGBA 폴백 | 구현 완료. Apple 환경에서 빌드 및 GPU 동작 검증 예정. |

Windows에서 Vulkan 백엔드를 빌드하려면 `-DUZCV_ENABLE_VULKAN=ON`을 지정하세요. CMake가 `vulkan/vulkan.h`를 찾지 못하면 `VULKAN_INCLUDE_DIR`에 헤더 경로를 지정하세요. CUDA–Vulkan을 빌드하려면 `UZCV_ENABLE_CUDA_VULKAN`을 켜고 `CUDA_INCLUDE_DIR`에 `cuda.h`가 들어 있는 디렉터리를 지정하세요. 네이티브 테스트 `uzcv_vulkan_test`는 실행 시 `vulkan-1.dll`을 불러와 H.264·HEVC NV12 GPU 픽셀, CPU 스테이징 폴백, 프레임 완료 후 리소스 회수를 검증합니다.

- **공용 C ABI**: [`native/include/uzcv_api.h`](native/include/uzcv_api.h)
- **UPM C# 런타임**: [`ZeroCopyVideoStream.cs`](packages/com.paiams.zerocopy-video/Runtime/ZeroCopyVideoStream.cs), [`ZeroCopyVideoPlayer.cs`](packages/com.paiams.zerocopy-video/Runtime/ZeroCopyVideoPlayer.cs), [`UzcvNative.cs`](packages/com.paiams.zerocopy-video/Runtime/UzcvNative.cs)
- **공통 NV12 셰이더 헤더**: [`packages/com.paiams.zerocopy-video/Runtime/Shaders/NV12Decode.hlsl`](packages/com.paiams.zerocopy-video/Runtime/Shaders/NV12Decode.hlsl)
- **커스텀 SDK 어댑터 샘플**: [`packages/com.paiams.zerocopy-video/Samples~/CustomSdkAdapter/README.md`](packages/com.paiams.zerocopy-video/Samples~/CustomSdkAdapter/README.md)

### macOS 및 iOS 빌드

Xcode와 대상 SDK 및 아키텍처에 맞춰 VideoToolbox를 활성화한 FFmpeg 8.1이 필요합니다. 저장소 루트에서 실행하세요.

```sh
cmake -S native -B build/macos -DCMAKE_BUILD_TYPE=Release \
  -DFFMPEG_ROOT=/path/to/ffmpeg-macos
cmake --build build/macos --config Release

cmake -S native -B build/ios -G Xcode -DCMAKE_SYSTEM_NAME=iOS \
  -DCMAKE_OSX_SYSROOT=iphoneos -DCMAKE_OSX_ARCHITECTURES=arm64 \
  -DUZCV_IOS_STATIC_LIBRARY=ON -DFFMPEG_ROOT=/path/to/ffmpeg-ios
cmake --build build/ios --config Release
```

macOS에서는 `UnityZeroCopyVideo.bundle`을, iOS에서는 `libUnityZeroCopyVideo.a`를 생성합니다. iOS Player는 `__Internal`로 네이티브 함수를 호출합니다. 의존 라이브러리와 iOS 렌더링 플러그인 등록 방법은 [Apple 빌드 및 Unity 연동](docs/ARCHITECTURE.md#apple-build)을 참고하세요.

---

## 프로젝트 구조

```text
UnityZeroCopyVideo/
├── docs/
│   └── ARCHITECTURE.md
├── native/
│   ├── include/uzcv_api.h              # 버전 관리되는 범용 C ABI (UZCV_ABI_VERSION 1)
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

---

## 로드맵

- [x] `Insta360StreamPlugin` 코어 C++ 추출 및 UPM 스캐폴딩
- [x] **M1**: 동적 멀티 스트림 C API(`uzcv_api.h`), Windows D3D12VA 및 CUDA–D3D12 제로카피, 펜스 기반 슬롯 회수, CTest 스위트
- [x] **M2**: `libavformat` 온보딩 어댑터(`uzcv_open_url`), Unity 6 C# UPM 런타임, `CustomSdkAdapter` 샘플, `UnitySample/` 4스트림 씬, `uzcv_benchmark`
- [x] **M3**: Metal 제로카피 백엔드(`VideoToolbox` + `CVMetalTextureCache`)와 CPU 스테이징 NV12/RGBA 업로드를 구현했습니다. Windows x64 회귀 테스트를 통과했습니다. macOS/iOS 빌드와 GPU 동작은 Apple 하드웨어에서 아직 검증하지 않았습니다.
- **M4 — Vulkan 백엔드**
  - [x] 1단계 — CPU 스테이징을 거친 멀티 스트림 NV12/RGBA 업로드를 `vkCmdCopyBufferToImage`로 구현하고 Windows의 NVIDIA GeForce RTX 3080에서 검증했습니다.
  - [x] 2단계 — Windows x64에서 CUDA 외부 메모리를 이용한 NV12 제로카피를 구현하고 NVIDIA GeForce RTX 3080에서 CTest로 검증했습니다.
  - [ ] Unity Vulkan 디바이스에 `VK_KHR_external_memory_win32`를 활성화한 환경에서 Player 종단 간 검증.
  - [ ] 동일한 외부 슬롯 인터페이스를 Linux(`VK_KHR_external_memory_fd` / DMA-BUF)와 Android(`VK_ANDROID_external_memory_android_hardware_buffer` / AHardwareBuffer)로 확장.

---

## 라이선스

- 프로젝트 소스 코드: [MIT License](LICENSE)
- Unity PluginAPI 헤더 (`native/src/Unity/`): Unity Companion License
- FFmpeg 공유 라이브러리: LGPL
