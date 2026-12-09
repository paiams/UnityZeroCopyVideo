# UnityZeroCopyVideo Architecture & Migration Plan

`UnityZeroCopyVideo`는 **FFmpeg 8.1 하드웨어 폴백 디코딩, Direct3D 12/CUDA 제로카피, NV12 셰이더**를 제공하는 범용 Unity 네이티브 플러그인 및 UPM 패키지입니다.

---

## 1. 설계 목표

1. **입력 소스 독립성**: Raw Annex-B H.264/HEVC 패킷 푸시(`uzcv_push_packet`)와 FFmpeg `libavformat` URL/파일 입력(`uzcv_open_url`: RTSP, SRT, UDP, RTMP, MP4 등)을 지원합니다.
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
    Mgr --> Dec --> Q --> API --> CS --> HLSL --> Mat
```

---

## 3. M1 네이티브 구현 현황

- **이관 완료**:
  - `native/include/uzcv_api.h` — 범용 C ABI (동적 핸들, `uzcv_push_packet`, `uzcv_open_url`, NV12/RGBA 텍스처 바인딩, 통계)
  - `native/src/UzcvInternal.h`, `StreamManager.cpp`, `UzcvPlugin.cpp` — 스트림 관리, Unity 플러그인 생명 주기 및 렌더 이벤트 연동
  - `native/src/StreamDecoder.h/.cpp` — FFmpeg 8.1 HW 폴백, D3D12VA 및 CUDA–D3D12 Interop
  - `native/src/FrameQueue.h`, `PluginLog.h/.cpp`, `PlatformBase.h`
  - `native/src/RenderAPI.h/.cpp`, `RenderAPI_D3D12.cpp`, `RenderAPI_D3D11.cpp`, `RenderAPI_Vulkan.cpp`, `RenderAPI_Metal.mm`
  - `native/src/Unity/` — 공식 Unity PluginAPI 인터페이스 헤더
  - `native/CMakeLists.txt`, `native/tests/` — Windows x64 DLL 빌드 및 CTest 기반 C11 ABI·D3D12 통합 테스트
  - `packages/com.paiams.zerocopy-video/` — UPM `package.json`, `NV12Decode.hlsl`, `UnlitNV12.shader`

---

## 4. 구현 마일스톤

1. **M1 — Core C API 및 CMake 빌드 구현 (Windows D3D12)**
   - H.264/HEVC Annex-B 패킷 푸시, 단조 증가 핸들, 스트림별 디코딩과 통계, NV12/RGBA 텍스처 바인딩을 지원합니다. URL 입력은 M2에서 구현합니다.
   - D3D12 업로드는 스트림별 슬롯을 사용하며, 스트림을 제거해도 GPU 작업이 끝날 때까지 관련 리소스를 유지합니다.
   - CTest는 네이티브 ABI, 다중 스트림, 실제 D3D12 텍스처 읽기, 펜스 완료 이후 리소스 해제, 제로카피를 요청한 AUTO 디코딩을 검증합니다. 사용 가능한 GPU와 드라이버에 따라 CPU 스테이징 경로를 사용할 수 있습니다.
2. **M2 — `libavformat` URL/파일 입력 (`uzcv_open_url`) + Unity UPM C# Runtime**
   - `UrlInputWorker`가 RTSP / SRT / UDP / RTMP / HTTP 및 로컬 파일을 비동기로 열고 H.264/HEVC를 Annex-B로 전달합니다. `UZCV_CODEC_AUTO`는 코덱을 확인한 뒤 디코더를 시작하며, 탐색 가능한 로컬 파일은 패킷 타임스탬프에 맞춰 재생합니다.
   - UPM의 `Runtime/`에는 네이티브 API를 호출하는 `ZeroCopyVideoStream`과 Unity 컴포넌트인 `ZeroCopyVideoPlayer`가 있습니다. Unity 6 샘플 씬에서 로컬 MP4와 RTSP 재생을 검증할 수 있습니다.
3. **M3 — Metal 백엔드 (`VideoToolbox` + `CVMetalTextureCache`)**
   - `RenderAPI_Metal.mm` NV12 제로카피 구현 및 macOS/iOS 빌드
4. **M4 — Vulkan 백엔드**
   - 1차: `vkCmdCopyBufferToImage` NV12 업로드 (Windows/Linux/Android)
   - 2차: `Vulkan Video` / `DMA-BUF` / `AHardwareBuffer` 제로카피

### M1 빌드 및 테스트

저장소 루트에서 Visual Studio 2022 x64 빌드를 구성합니다. `FFMPEG_ROOT`에는 FFmpeg 8.1 공유 개발 패키지 경로를, `D3DX12_INCLUDE_DIR`에는 `d3dx12.h`가 있는 디렉터리 경로를 지정합니다.

```powershell
$build = Join-Path $env:TEMP 'uzcv-build'
cmake -S native -B $build -G "Visual Studio 17 2022" -A x64 `
  "-DFFMPEG_ROOT=C:/deps/ffmpeg-8.1-shared" "-DD3DX12_INCLUDE_DIR=C:/deps/d3dx12/include" `
  -DUZCV_BUILD_TESTS=ON -DUZCV_ENABLE_CUDA_D3D12=OFF
cmake --build $build --config Release
ctest --test-dir $build -C Release --output-on-failure
```

CUDA–D3D12 구성을 검증하려면 별도 빌드 디렉터리에서 `-DUZCV_ENABLE_CUDA_D3D12=ON` 및 `-DCUDA_INCLUDE_DIR=<cuda.h가 있는 경로>`를 지정한 다음 같은 빌드와 테스트 명령을 실행합니다. 테스트 빌드는 플러그인과 FFmpeg DLL을 각 실행 파일 옆에 복사합니다.
