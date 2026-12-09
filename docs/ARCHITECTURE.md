# UnityZeroCopyVideo Architecture & Migration Plan

`UnityZeroCopyVideo`는 `Insta360StreamPlugin`에서 검증된 **FFmpeg 8.1 하드웨어 폴백 디코딩 + Direct3D 12/CUDA 제로카피 + NV12 셰이더 파이프라인**을 범용 Unity 네이티브 플러그인 및 UPM 패키지로 독립시킨 프로젝트입니다.

---

## 1. 설계 목표

1. **입력 소스 독립성**: 특정 카메라 SDK(Insta360 등)에 의존하지 않고, Raw Annex-B H.264/HEVC 패킷 푸시(`uzcv_push_packet`)와 FFmpeg `libavformat` URL/파일 입력(`uzcv_open_url`: RTSP, SRT, UDP, RTMP, MP4 등)을 모두 지원합니다.
2. **동적 멀티 스트림**: 기존 2스트림 고정(`0/1`) 구조에서 `uzcv_stream_t` 핸들 기반의 `1..N`개 동적 스트림으로 확장합니다.
3. **크로스 그래픽 API 제로카피**:
   - **Direct3D 12 (Windows)**: `D3D12VA` 직접 복사 및 `CUDA–D3D12` Interop (`nvcuda.dll` 동적 로드) — 기존 검증 코드 승계
   - **Metal (macOS / iOS / visionOS)**: `VideoToolbox` (`CVPixelBufferRef`) → `CVMetalTextureCache` → `MTLBlitCommandEncoder`
   - **Vulkan (Windows / Linux / Android)**: 1단계 CPU 스테이징(`vkCmdCopyBufferToImage`), 2단계 `Vulkan Video` / `DMA-BUF` / `AHardwareBuffer` 제로카피
4. **UPM 패키지 배포**: `packages/com.paiams.zerocopy-video`를 Git URL 하나로 Unity 6 프로젝트에 설치할 수 있도록 구성합니다.

---

## 2. 레이어 구조

```mermaid
flowchart TB
    subgraph Inputs["Input Adapters (Optional / Pluggable)"]
        A1["RTSP / SRT / UDP / File<br/>(libavformat Built-in)"]
        A2["Raw Packet Push<br/>(WebSocket, gRPC, Custom UDP)"]
        A3["Insta360 Adapter<br/>(External / Sample)"]
    end

    subgraph Core["Core Native Engine (uzcv_api.h)"]
        Mgr["StreamManager<br/>(Dynamic uzcv_stream_t Handles)"]
        Dec["StreamDecoder<br/>(FFmpeg 8.1 HW Fallback)"]
        Q["Bounded FrameQueue & Pool"]
        API["RenderAPI Abstraction<br/>(D3D12 / D3D11 / Metal / Vulkan)"]
    end

    subgraph Unity["Unity UPM Package (com.paiams.zerocopy-video)"]
        CS["ZeroCopyVideoPlayer / Stream<br/>(P/Invoke + Texture2D R8/RG16)"]
        HLSL["NV12Decode.hlsl<br/>(BT.709 / 601 / 2020)"]
        Mat["UnlitNV12.shader / Samples~"]
    end

    A1 --> Mgr
    A2 --> Mgr
    A3 --> Mgr
    Mgr --> Dec --> Q --> API --> CS --> HLSL --> Mat
```

---

## 3. 현재 스캐폴딩 상태 (`native/src/` 이관 현황)

`Insta360StreamPlugin`에서 Insta360 SDK 의존성이 없는 핵심 C++ 소스를 1차 이관했습니다.

- **이관 완료**:
  - `native/include/uzcv_api.h` — 범용 C ABI 초안 (동적 핸들, `uzcv_push_packet`, `uzcv_open_url`, NV12/RGBA 텍스처 바인딩, 통계)
  - `native/src/StreamDecoder.h/.cpp` — FFmpeg 8.1 HW 폴백, D3D12VA 및 CUDA–D3D12 Interop
  - `native/src/FrameQueue.h`, `PluginLog.h/.cpp`, `PlatformBase.h`
  - `native/src/RenderAPI.h/.cpp`, `RenderAPI_D3D12.cpp`, `RenderAPI_D3D11.cpp`, `RenderAPI_Vulkan.cpp`, `RenderAPI_Metal.mm`
  - `native/src/Unity/` — 공식 Unity PluginAPI 인터페이스 헤더
  - `packages/com.paiams.zerocopy-video/` — UPM `package.json`, `NV12Decode.hlsl`, `UnlitNV12.shader`

---

## 4. 구현 마일스톤 (다음 작업 순서)

1. **M1 — Core C API 구현 & CMake 빌드 (Windows D3D12)**
   - `native/src/StreamManager.cpp` 및 `uzcv_api.h` 엔트리포인트 구현 (기존 `Insta360.cpp` 브리지 대체, 동적 핸들 `1..N` 지원)
   - `RenderAPI_D3D12.cpp`의 고정 2슬롯(`kMaxStreams = 2`)을 동적 스트림 맵/슬롯으로 일반화
   - `native/CMakeLists.txt`로 `UnityZeroCopyVideo.dll` 및 네이티브 테스트 하네스 빌드·검증
2. **M2 — `libavformat` URL/파일 입력 (`uzcv_open_url`) + Unity UPM C# Runtime**
   - RTSP / SRT / UDP / 로컬 파일 입력 워커 추가
   - `packages/com.paiams.zerocopy-video/Runtime/` C# 래퍼(`ZeroCopyVideoStream`, `ZeroCopyVideoPlayer`) 구현
   - Unity 6 샘플 씬(RTSP / 로컬 MP4)으로 카메라 없이 Play Mode 검증
3. **M3 — Metal 백엔드 (`VideoToolbox` + `CVMetalTextureCache`)**
   - `RenderAPI_Metal.mm` NV12 제로카피 구현 및 macOS/iOS 빌드
4. **M4 — Vulkan 백엔드**
   - 1차: `vkCmdCopyBufferToImage` NV12 업로드 (Windows/Linux/Android)
   - 2차: `Vulkan Video` / `DMA-BUF` / `AHardwareBuffer` 제로카피
