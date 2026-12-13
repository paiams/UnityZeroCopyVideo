# UnityZeroCopyVideo Architecture & Implementation Guide

`UnityZeroCopyVideo`는 카메라 SDK나 RTSP로 받은 여러 채널의 H.264·HEVC 영상을 Unity 6 텍스처로 디코딩합니다. Windows 패키지는 Direct3D 12와 Direct3D 11을 포함합니다. [그래픽 API별 검증 범위](../README.ko.md#백엔드-지원-현황)와 [제3자 구성요소별 고지](../THIRD_PARTY_NOTICES.md)를 확인하세요.

---

## 1. 설계 목표 및 Non-Goals

### 핵심 설계 목표

1. **Raw Annex-B 패킷 푸시**: 백그라운드 SDK 스레드에서 `uzcv_push_packet` / `ZeroCopyVideoStream.PushPacket(IntPtr, ...)`로 H.264/HEVC 접근 단위 하나씩을 보냅니다. 네이티브 코드가 압축 입력을 복사합니다. 제로카피는 디코딩된 픽셀의 CPU 경유를 피한다는 뜻입니다. `uzcv_open_url`은 카메라 없이 파일이나 URL로 시험하기 위한 `libavformat` 어댑터입니다.
2. **동적 멀티 스트림 (`1..N`)**: `uzcv_stream_t` 핸들 기반으로 단일 네이티브 엔진에서 다수 스트림을 독립적으로 생성·관리하며, 바운디드 저지연 큐와 논블로킹 펜스 기반 D3D12 슬롯 회수를 적용합니다.
3. **그래픽 API별 전송 경로**:
   - **Direct3D 12 (Windows)**: CUDA–D3D12 NV12 전송 또는 조건부 `D3D12VA` 직접 출력. [직접 출력 검사](../native/src/StreamDecoder.cpp)에는 `libavcodec 62.28.x`, 디코드 Tier 2 이상, `REFERENCE_ONLY_ALLOCATIONS_REQUIRED` 플래그가 필요합니다. 실행 중 `ActiveBackend`와 `ZeroCopyActive`를 따로 확인합니다.
   - **Direct3D 11 (Windows)**: 디코더와 무관하게 NV12와 RGBA 모두 CPU 메모리를 거쳐 업로드합니다.
   - **Metal (macOS / iOS — M3 구현)**: `VideoToolbox` (`CVPixelBufferRef`) → `CVMetalTextureCache` → `MTLBlitCommandEncoder`. CPU 스테이징 NV12/RGBA 폴백을 지원합니다.
   - **Vulkan (Windows x64 — M4 2단계 CTest 검증 완료)** — `VK_KHR_external_memory_win32`를 통한 CUDA 외부 메모리 NV12 제로카피와 CPU 스테이징 NV12/RGBA 업로드
4. **NV12 셰이더 입력**: [`UnlitNV12.shader`](../packages/com.paiams.zerocopy-video/Runtime/Shaders/UnlitNV12.shader)는 `YTexture`(`R8`), `UVTexture`(`RG16`)와 색 공간 정보(`BT.709` / `BT.601` / `BT.2020`, `Limited` / `Full`)를 [`NV12Decode.hlsl`](../packages/com.paiams.zerocopy-video/Runtime/Shaders/NV12Decode.hlsl)에 전달합니다.

### Non-Goals (명시적 비목표)

- `uzcv_open_url`은 온보딩 및 테스트용 어댑터이며, 범용 미디어 플레이어 기능을 목표로 하지 않습니다.
- 다음 항목은 의도적으로 범위에서 제외합니다: 오디오 디코딩/믹싱 및 A/V 싱크, 타임라인/탐색 UI, 자막, HLS/DASH ABR, DRM.

---

## 2. 레이어 구조

```mermaid
flowchart TB
    subgraph Inputs["Input Paths"]
        A1["Raw Annex-B Push (Primary)<br/>uzcv_push_packet / PushPacket(IntPtr)<br/>(Camera, Drone, Robot, Custom SDK)"]
        A2["URL / File Input<br/>uzcv_open_url (libavformat)<br/>(MP4, HTTP, RTSP, RTP, UDP, RTMP)"]
    end

    subgraph Core["Core Native Engine (uzcv_api.h)"]
        Mgr["StreamManager<br/>(Dynamic uzcv_stream_t Handles)"]
        Dec["StreamDecoder<br/>(FFmpeg 8.1 HW Fallback)"]
        Q["Bounded FrameQueue & Pool"]
        API["RenderAPI Abstraction<br/>(D3D12 Verified / D3D11 / Metal / Vulkan)"]
    end

    subgraph Unity["Unity 6 UPM Package (com.paiams.zerocopy-video)"]
        CS["ZeroCopyVideoStream / Player<br/>(P/Invoke + Texture2D R8/RG16)"]
        HLSL["NV12Decode.hlsl<br/>(BT.709 / 601 / 2020, Limited / Full)"]
        Mat["Custom Shaders / UnlitNV12 / Samples~"]
    end

    A1 --> Mgr
    A2 --> Mgr
    Mgr --> Dec --> Q --> API --> CS --> HLSL --> Mat
```

---

## 3. M1–M4 구현 현황

- **네이티브 코어 (`native/`)**:
  - [`native/include/uzcv_api.h`](../native/include/uzcv_api.h) — 버전 관리되는 공용 C ABI (`UZCV_ABI_VERSION 1`, 동적 핸들, `uzcv_push_packet`, `uzcv_open_url`, NV12/RGBA 텍스처 바인딩, 통계)
  - [`native/src/UzcvInternal.h`](../native/src/UzcvInternal.h), [`StreamManager.cpp`](../native/src/StreamManager.cpp), [`UzcvPlugin.cpp`](../native/src/UzcvPlugin.cpp) — 스트림 관리, Unity 플러그인 생명 주기 및 렌더 이벤트 연동
  - [`native/src/StreamDecoder.h`](../native/src/StreamDecoder.h) / [`StreamDecoder.cpp`](../native/src/StreamDecoder.cpp) — FFmpeg 8.1 하드웨어 디코더 폴백, D3D12VA, CUDA–D3D12, CUDA–Vulkan 및 VideoToolbox 연동
  - [`native/src/UrlInputWorker.h`](../native/src/UrlInputWorker.h) / [`UrlInputWorker.cpp`](../native/src/UrlInputWorker.cpp) — `libavformat` 기반 비동기 URL/로컬 파일 디먹싱 및 Annex-B 변환 (`uzcv_open_url`)
  - [`native/src/FrameQueue.h`](../native/src/FrameQueue.h), [`PluginLog.h`](../native/src/PluginLog.h) / [`PluginLog.cpp`](../native/src/PluginLog.cpp), [`PlatformBase.h`](../native/src/PlatformBase.h)
  - [`native/src/RenderAPI.h`](../native/src/RenderAPI.h) / [`RenderAPI.cpp`](../native/src/RenderAPI.cpp), [`RenderAPI_D3D12.cpp`](../native/src/RenderAPI_D3D12.cpp), [`RenderAPI_D3D11.cpp`](../native/src/RenderAPI_D3D11.cpp), [`RenderAPI_Vulkan.cpp`](../native/src/RenderAPI_Vulkan.cpp), [`RenderAPI_Metal.mm`](../native/src/RenderAPI_Metal.mm)
  - `native/src/Unity/` — 공식 Unity PluginAPI 인터페이스 헤더
  - [`native/CMakeLists.txt`](../native/CMakeLists.txt), [`native/tests/CMakeLists.txt`](../native/tests/CMakeLists.txt) — Windows x64 DLL, macOS 번들 및 iOS 정적 라이브러리 빌드, Windows용 C11 ABI 테스트([`uzcv_c_abi_test.c`](../native/tests/uzcv_c_abi_test.c)), D3D11 WARP 및 D3D12 통합 스모크 테스트([`uzcv_smoke_test.cpp`](../native/tests/uzcv_smoke_test.cpp)), Vulkan GPU 읽기 테스트([`uzcv_vulkan_test.cpp`](../native/tests/uzcv_vulkan_test.cpp)), 멀티 스트림 벤치마크([`uzcv_benchmark.cpp`](../native/tests/uzcv_benchmark.cpp))
- **Unity 6 UPM 패키지 (`packages/com.paiams.zerocopy-video/`)**:
  - [`package.json`](../packages/com.paiams.zerocopy-video/package.json) — Unity `6000.0+` UPM 매니페스트 및 샘플 정의
  - `Runtime/` — [`UzcvNative.cs`](../packages/com.paiams.zerocopy-video/Runtime/UzcvNative.cs), [`ZeroCopyVideoStream.cs`](../packages/com.paiams.zerocopy-video/Runtime/ZeroCopyVideoStream.cs), [`ZeroCopyVideoPlayer.cs`](../packages/com.paiams.zerocopy-video/Runtime/ZeroCopyVideoPlayer.cs)
  - `Runtime/Shaders/` — [`NV12Decode.hlsl`](../packages/com.paiams.zerocopy-video/Runtime/Shaders/NV12Decode.hlsl), [`UnlitNV12.shader`](../packages/com.paiams.zerocopy-video/Runtime/Shaders/UnlitNV12.shader)
  - `Samples~/CustomSdkAdapter/` — [`CustomSdkAdapterExample.cs`](../packages/com.paiams.zerocopy-video/Samples~/CustomSdkAdapter/CustomSdkAdapterExample.cs) 및 [`README.md`](../packages/com.paiams.zerocopy-video/Samples~/CustomSdkAdapter/README.md) (C# 매니지드 콜백 & C++ 네이티브 직접 푸시 가이드)
- **온보딩 샘플 프로젝트 (`UnitySample/`)**:
  - [`UnitySample/Assets/Scenes/MultiStreamSample.unity`](../UnitySample/Assets/Scenes/MultiStreamSample.unity) — Raw Annex-B 3스트림 + MP4 `uzcv_open_url` 1스트림 동시 재생 씬

---

## 4. 구현 마일스톤

1. **[완료] M1 — Core C API 및 CMake 빌드 구현 (Windows D3D12)**
   - H.264/HEVC Annex-B 패킷 푸시, 단조 증가 핸들, 스트림별 디코딩과 통계, NV12/RGBA 텍스처 바인딩을 지원합니다.
   - D3D12 업로드는 스트림별로 슬롯을 최대 2개까지 할당합니다. GPU 펜스가 완료되면 슬롯과 관련 리소스를 회수합니다. 동일 장치에서 동시에 실행되는 CUDA–D3D12 디코더는 FFmpeg 장치 컨텍스트를 공유합니다. [실시간 검증 안내](REALTIME.ko.md)에 큐 선택, 입력 손상, 재연결과 프레임 지연 측정 방법이 있습니다.
   - CTest는 네이티브 ABI, D3D11 WARP의 NV12 3채널 동시 업로드·교체·재시작 후 Y/UV 픽셀, 실제 D3D12 텍스처 읽기, 펜스 완료 이후 리소스 해제, 제로카피를 요청한 AUTO 디코딩을 검증합니다. `uzcv_smoke_test --require-gpu`는 H.264 및 HEVC로 D3D11VA·D3D12VA·CUDA를 각각 지정하고 실제 백엔드, 제로카피 플래그, D3D12 Y/UV 픽셀을 확인합니다. D3D11 렌더링과 D3D11VA 디코딩은 별개입니다. FFmpeg 8.1에서는 `d3d11va`와 `d3d11va2` 하드웨어 가속을 모두 켜야 `HW_DEVICE_CTX` 방식으로 두 코덱을 사용할 수 있습니다.
2. **[완료] M2 — `libavformat` 온보딩 어댑터 (`uzcv_open_url`) + Unity 6 UPM C# Runtime + 벤치마크**
   - `UrlInputWorker`는 H.264·HEVC를 Annex B로 전달합니다. `UZCV_CODEC_AUTO`는 코덱을 확인한 뒤 디코더를 시작합니다. RTSP·RTP·UDP·RTMP는 일시적인 장애가 발생하면 재접속하며, 로컬 파일과 HTTP 입력은 EOF에서 종료합니다.
   - `MaxLiveFrameAgeMs`를 설정하면 원본 패킷을 디코더에 넣은 시각을 기준으로 변환 전과 렌더 제출 전에 만료된 프레임을 버립니다. `ZeroCopyVideoPlayer`는 이미 제출된 영상도 다음 갱신에서 숨깁니다. 기본값 0에서는 시간 제한이 꺼집니다. [측정 기준과 한계](REALTIME.ko.md#영상이-밀려도-계속-제출될-때)를 참고하세요.
   - UPM `Runtime/`의 `ZeroCopyVideoStream`·`ZeroCopyVideoPlayer`, `Samples~/CustomSdkAdapter`, `UnitySample/` 4스트림 씬, 그리고 RTX 3080 1080p60 멀티 스트림 벤치마크(`uzcv_benchmark`)를 완료했습니다.
3. **[구현 완료] M3 — Metal 백엔드 (`VideoToolbox` + `CVMetalTextureCache`)**
   - Apple의 `AUTO` 구성은 VideoToolbox를 먼저 시도하고, 초기화에 실패하면 소프트웨어 디코더를 사용합니다.
   - Windows x64 회귀 테스트를 통과했습니다. macOS/iOS 빌드와 GPU 동작은 Apple 하드웨어에서 아직 검증하지 않았습니다.
4. **M4 — Vulkan 백엔드**
   - [x] 1단계 — `vkCmdCopyBufferToImage`를 사용하는 멀티 스트림 NV12/RGBA 업로드를 Windows의 NVIDIA GeForce RTX 3080에서 검증했습니다.
   - [x] 2단계 — Windows x64용 CUDA 외부 메모리 NV12 제로카피를 구현하고 RTX 3080에서 H.264·HEVC 동시 읽기를 CTest로 검증했습니다.
   - [ ] Unity Vulkan Player 종단 간 검증. Unity가 생성한 논리 디바이스에 `VK_KHR_external_memory_win32`가 활성화되어야 합니다.
   - [ ] 동일한 외부 슬롯 인터페이스를 Linux(`VK_KHR_external_memory_fd` / DMA-BUF)와 Android(`VK_ANDROID_external_memory_android_hardware_buffer` / AHardwareBuffer)로 확장.

Metal 백엔드는 VideoToolbox의 8비트 NV12 버퍼에서 Y·UV 플레인 두 개를 Metal 텍스처로 가져와 Unity의 커맨드 버퍼에 GPU 복사를 기록합니다. 커맨드 버퍼가 아직 준비되지 않았으면 다음 렌더 이벤트에서 재시도합니다. GPU 작업이 끝날 때까지 커맨드 버퍼의 완료 핸들러가 두 `CVMetalTextureRef`, 픽셀 버퍼, FFmpeg 프레임과 복사 대상 텍스처를 유지합니다. 스트림 제거 후에도 완료 핸들러는 이 리소스의 수명만 관리합니다.

플레인을 가져오지 못하면 보관한 FFmpeg 프레임을 CPU로 전송하고 공유 `MTLBuffer`를 거쳐 업로드합니다. 제로카피를 끈 경우, RGBA 출력, P010과 같은 비 NV12 입력도 CPU 스테이징을 사용합니다. 두 경로 모두 블릿으로 `MTLStorageModePrivate` 텍스처에 업로드할 수 있습니다.

Vulkan 백엔드는 Unity가 제공한 커맨드 버퍼에 텍스처 복사를 기록합니다. 제로카피 경로에서는 CUDA가 Vulkan에서 내보낸 버퍼에 NV12 플레인을 기록하고, Vulkan이 그 버퍼에서 Unity의 Y·UV 이미지로 복사합니다. 스트림을 제거해도 이미 기록된 복사에 필요한 외부 메모리 슬롯과 스테이징 리소스는 Unity의 `safeFrameNumber`가 해당 프레임에 도달할 때까지 유지됩니다. 다음 렌더 이벤트에서 완료된 프레임의 리소스를 회수하며, 일반 렌더링과 스트림 제거 중에는 `vkDeviceWaitIdle`을 호출하지 않습니다.

---

## 5. 실측 성능 요약 (RTX 3080, 1080p60 H.264)

아래 수치는 Unity 밖에서 채널당 180장씩 약 3초간 실행한 초기 네이티브 벤치마크입니다. [Windows 빌드별 비교](WINDOWS-REVIEW.md)와 [Unity Player의 4채널 측정 및 장시간 시험 결과](REALTIME-RESULTS.ko.md)를 구분해 확인하세요.

`uzcv_benchmark --frames 180 --fps 60` (i9-12900K 16C/24T + NVIDIA GeForce RTX 3080, Driver `32.0.16.2101`, Windows D3D12 + FFmpeg 8.1 LGPL):

- **8스트림 합산 479.76 FPS (NV12 Zero-Copy ON, `CUDA–D3D12`)**: 드롭 **0.00%**, `OnRenderEvent` 평균 **0.68 ms** (P95 **1.15 ms**), 프로세스 CPU **21.34% core** (**0.89% sys**).
- **비교 (8스트림)**:
  - NV12 CPU 스테이징은 478.10 FPS, 드롭 0.28%, `OnRenderEvent` 평균 2.48 ms (P95 3.05 ms), CPU 63.99% core (2.67% sys)였습니다.
  - RGBA CPU 스테이징은 406.92 FPS, 드롭 14.93%, `OnRenderEvent` 평균 7.05 ms (P95 9.69 ms), CPU 235.83% core (9.83% sys)였습니다.

1/2/4/8스트림 전체 측정표는 [`README.ko.md`](../README.ko.md) 또는 [`README.md`](../README.md)를 참고하세요.

---

## 6. 빌드, 테스트 및 벤치마크

Unity 6용 Windows x64 패키지는 [설치 안내](../README.ko.md#빠른-시작)에 따라 [Pack-Windows.ps1](../scripts/Pack-Windows.ps1)로 만듭니다. 이 패키지는 [전용 FFmpeg 빌드](../scripts/Build-FFmpeg.sh)의 동적 라이브러리 4개를 사용합니다. `nv-codec-headers`의 `dynlink_cuda.h`로 CUDA 드라이버 함수 타입을 선언하고 `nvcuda.dll`에서 함수를 조회합니다. 별도의 CUDA Toolkit이나 CUDA Samples 소스가 필요하지 않습니다. [재빌드 안내](WINDOWS.md)와 [배포 점검](WINDOWS-REVIEW.md)을 참고하세요. CUDA–D3D12를 켜고 Vulkan·SRT·HTTPS는 포함하지 않습니다. [고지와 대응 소스](../THIRD_PARTY_NOTICES.md)를 최종 배포물에도 포함하세요. 아래는 패키징과 별개로 네이티브 코드를 시험하는 방법입니다.

저장소 루트에서 Visual Studio 2022 x64 빌드를 구성합니다. `FFMPEG_ROOT`에는 FFmpeg 8.1 공유 개발 패키지 경로를, `D3DX12_INCLUDE_DIR`에는 `d3dx12.h`가 있는 디렉터리 경로를 지정합니다.

```powershell
$build = Join-Path $env:TEMP 'uzcv-build'
cmake -S native -B $build -G "Visual Studio 17 2022" -A x64 `
  "-DFFMPEG_ROOT=C:/deps/ffmpeg-8.1-shared" "-DD3DX12_INCLUDE_DIR=C:/deps/d3dx12/include" `
  -DUZCV_BUILD_TESTS=ON -DUZCV_ENABLE_CUDA_D3D12=OFF
cmake --build $build --config Release
ctest --test-dir $build -C Release --output-on-failure
```

CUDA–D3D12 구성을 검증하려면 별도 빌드 디렉터리에서 `-DUZCV_ENABLE_CUDA_D3D12=ON`을 지정합니다. FFmpeg SDK에 `include/ffnvcodec/dynlink_cuda.h`가 없거나 Toolkit을 사용하려면 `-DCUDA_INCLUDE_DIR=<cuda.h가 있는 경로>`를 지정하세요. 테스트 빌드는 플러그인과 FFmpeg DLL을 각 실행 파일 옆에 복사합니다.

`-DUZCV_ENABLE_VULKAN=ON`으로 Vulkan 백엔드를 활성화합니다. CMake가 Vulkan 헤더를 찾지 못하면 `-DVULKAN_INCLUDE_DIR=<vulkan/vulkan.h가 있는 include 디렉터리>`를 지정합니다. CUDA–Vulkan도 빌드하려면 `-DUZCV_ENABLE_CUDA_VULKAN=ON`과 동일한 CUDA 헤더 설정을 사용합니다. Vulkan 드라이버가 설치된 Windows에서 다음 명령으로 GPU 테스트를 실행할 수 있습니다.

```powershell
ctest --test-dir $build -C Release --output-on-failure -V -R '^uzcv_vulkan_test$'
```

`uzcv_vulkan_test`는 `vulkan-1.dll`을 실행 시 불러옵니다. Unity Vulkan 인터페이스를 테스트에서 구현해 실제 GPU의 CPU 스테이징 NV12/RGBA 업로드와 프레임 완료 후 리소스 회수를 검증합니다. RTX 3080에서는 확장을 활성화한 디바이스로 H.264·HEVC의 Y·UV 플레인을 읽어 소프트웨어 디코딩 결과와 비교합니다. 외부 슬롯이 모두 사용 중일 때의 프레임 드롭, 완료된 슬롯의 재사용, 스트림 제거 및 언로드 후 리소스 해제도 확인합니다. 제로카피를 끄거나 확장 없이 디바이스를 생성하면 CPU 스테이징을 검증합니다. `-DUZCV_ENABLE_CUDA_VULKAN=OFF`에서도 제로카피를 요청해 폴백을 확인할 수 있습니다. `-DUZCV_ENABLE_VULKAN=OFF`에서는 이 테스트가 빌드와 CTest 등록에서 빠집니다.

벤치마크 실행 예:

```powershell
& "$build\tests\uzcv_benchmark\Release\uzcv_benchmark.exe" `
  --h264 path\to\1080p60.h264 --streams 8 --frames 180 --fps 60 `
  --format nv12 --zero-copy 1 --backend auto
```

<a id="apple-build"></a>

### Apple 빌드 및 Unity 연동

저장소 루트에서 CMake를 실행합니다. `FFMPEG_ROOT`에는 대상 SDK 및 아키텍처로 빌드한 FFmpeg 8.1의 `include/`와 `lib/`가 있어야 합니다. FFmpeg에서 VideoToolbox를 활성화하세요.

```sh
cmake -S native -B build/macos -DCMAKE_BUILD_TYPE=Release \
  -DFFMPEG_ROOT=/path/to/ffmpeg-macos
cmake --build build/macos --config Release

cmake -S native -B build/ios -G Xcode -DCMAKE_SYSTEM_NAME=iOS \
  -DCMAKE_OSX_SYSROOT=iphoneos -DCMAKE_OSX_ARCHITECTURES=arm64 \
  -DUZCV_IOS_STATIC_LIBRARY=ON -DFFMPEG_ROOT=/path/to/ffmpeg-ios
cmake --build build/ios --config Release
```

- **macOS**의 `UnityZeroCopyVideo.bundle`을 Unity의 `Assets/Plugins/macOS/` 아래에 두고 macOS용 플러그인으로 활성화합니다. FFmpeg 공유 라이브러리를 사용했다면 해당 dylib와 전이 의존성도 Unity에서 로드할 수 있도록 배치합니다. FFmpeg와 플러그인의 아키텍처는 Unity Editor 또는 Player와 일치해야 합니다.
- **iOS**의 `libUnityZeroCopyVideo.a`를 Unity의 `Assets/Plugins/iOS/` 아래에 두고 iOS용 플러그인으로 활성화합니다. 생성된 Xcode 프로젝트의 UnityFramework 타깃에 FFmpeg 정적 라이브러리(`avformat`, `avcodec`, `swscale`, `avutil`)와 해당 FFmpeg 빌드의 전이 의존성을 링크합니다. Metal, CoreVideo, CoreMedia, VideoToolbox, CoreFoundation, Foundation, QuartzCore 프레임워크도 같은 타깃에 링크합니다.
- iOS 정적 플러그인은 Unity에 렌더링 콜백을 등록해야 합니다. Objective-C++에서 `UnityPluginLoad`와 `UnityPluginUnload`를 `extern "C"`로 선언하고 프로젝트의 `UnityAppController` 등록 지점(`shouldAttachRenderDelegate`)에서 `UnityRegisterRenderingPluginV5(&UnityPluginLoad, &UnityPluginUnload)`를 호출합니다. [Unity의 iOS 등록 예제](https://github.com/Unity-Technologies/NativeRenderingPlugin/blob/master/UnityProject/Assets/Plugins/iOS/RegisterPlugin.mm)
