<div align="center">

# Zero-Copy Video for Unity

[English](README.md) · **한국어**

[![Unity 6000.0.81f1 검증](https://img.shields.io/badge/Unity-6000.0.81f1-181818)](UnitySample/ProjectSettings/ProjectVersion.txt)
[![코덱 — H.264 및 HEVC](https://img.shields.io/badge/Codecs-H.264%20%7C%20HEVC-007ec6)](#카메라-sdk)
[![그래픽 API — D3D12, D3D11, Vulkan, Metal](https://img.shields.io/badge/APIs-D3D12%20%7C%20D3D11%20%7C%20Vulkan%20%7C%20Metal-e05d21)](#백엔드-지원-현황)
[![C ABI v1](https://img.shields.io/badge/C%20ABI-v1-548000)](native/include/uzcv_api.h)

카메라 SDK나 RTSP로 받은 여러 채널의 영상을 [Unity 6 텍스처](#커스텀-셰이더)로 실시간 디코딩합니다.

[빠른 시작](#빠른-시작) · [카메라 SDK](#카메라-sdk) · [RTSP](#rtsp) · [4채널 1080p60 실측](#벤치마크) · [백엔드](#백엔드-지원-현황) · [빌드 및 테스트](#빌드-및-테스트) · [라이선스](#라이선스)

</div>

---

로봇의 전방·측면 카메라를 한 화면에 띄우거나 드론 관제 화면을 만들 때 카메라 SDK의 콜백 스레드에서 압축 패킷을 바로 넘길 수 있습니다. 영상을 다른 컨테이너로 다시 묶거나 로컬 서버를 띄울 필요가 없습니다. RTSP를 지원하는 카메라는 주소만 지정해 연결할 수 있습니다.

**Windows x64의 NV12 제로카피** 경로에서는 NVDEC로 디코딩한 픽셀이 CUDA와 Direct3D 12를 거쳐 셰이더에 도달할 때까지 GPU에 머뭅니다. 압축 입력은 복사합니다. 채널마다 `player.LatestStats.ZeroCopyActive == 1`인지 확인하세요.

| 입력 또는 용도 | 시작하는 방법 |
| --- | --- |
| 카메라·드론 SDK의 Annex B 패킷 | [C# 콜백 예제](packages/com.paiams.zerocopy-video/Samples~/CustomSdkAdapter/CustomSdkAdapterExample.cs)로 `IntPtr` 또는 `byte[]`를 넘기거나 C++에서 [`uzcv_push_packet`](native/include/uzcv_api.h)을 호출합니다. |
| IP 카메라의 RTSP 주소 | [URL을 열면](#rtsp) 영상이 멈췄을 때 플러그인이 재접속합니다. |
| 부하가 커질수록 뒤처지는 화면 | [프레임 허용 시간](#오래된-프레임-처리)을 설정해 오래된 영상을 숨깁니다. |
| 여러 카메라를 배치할 화면이나 커스텀 셰이더 | 채널마다 다른 머티리얼에 [Y·UV 텍스처](#커스텀-셰이더)를 연결합니다. |
| 카메라 없이 동작부터 확인 | 합성 영상으로 [4채널 데모](#4채널-데모)를 실행합니다. |

## 빠른 시작

**[Windows x64 패키지](docs/WINDOWS.ko.md) · D3D12·D3D11 · 실험 버전 `0.1.0-exp.4`**

1. **저장소를 복제했다면** [Windows 패키지 빌드 안내](docs/WINDOWS.md#rebuild-the-same-inputs)에 따라 설치용 패키지와 데모 ZIP을 만드세요.
2. **패키지가 있다면** Unity Package Manager에서 **Install package from tarball…**을 선택하고 `com.paiams.zerocopy-video-win-x64.tgz`를 지정하세요. 설치한 파일은 그 위치에 두세요. [Visual C++ x64 런타임](https://learn.microsoft.com/cpp/windows/latest-supported-vc-redist)이 필요합니다. FFmpeg는 패키지에 포함되며 CUDA Toolkit은 별도로 설치할 필요가 없습니다.
3. Quad에 [`UnityZeroCopyVideo/UnlitNV12`](packages/com.paiams.zerocopy-video/Runtime/Shaders/UnlitNV12.shader) 셰이더를 쓰는 머티리얼을 적용하세요. [`ZeroCopyVideoPlayer`](packages/com.paiams.zerocopy-video/Runtime/ZeroCopyVideoPlayer.cs)를 추가하고 **Target Renderer**에 Quad의 Renderer를 연결하세요. 채널마다 플레이어를 하나씩 사용합니다.

### 카메라 SDK

C# 콜백을 쓸 때는 **Source URL**을 비워 두고 SDK 출력에 맞게 **H264** 또는 **HEVC**를 선택하세요. 콜백을 등록하기 전에 Unity 메인 스레드에서 `player.Open()`을 호출합니다. SDK 연동 코드에 `using UnityZeroCopyVideo;`를 추가하고 위에서 설정한 활성 컴포넌트를 `player`로 참조하세요.

```csharp
public UzcvResult OnAccessUnit(byte[] data, int length, long ptsUs)
    => player.PushPacket(data, length, ptsUs);
```

디코딩 순서대로 **호출마다 완전한 Annex B 접근 단위(AU) 하나**를 전달하세요. 처음에는 코덱 파라미터 세트와 키프레임이 필요합니다. 타임스탬프는 마이크로초 단위이며 모르면 `UzcvNative.PtsUnknown`을 사용합니다. 반환할 때까지 버퍼를 유지하고 결과 코드를 확인하세요. 종료할 때는 콜백 등록을 해제하고 진행 중인 호출이 모두 끝난 뒤 `Close()`를 호출합니다.

<details>
<summary>SDK에서 받은 포인터와 네이티브 C++ 콜백</summary>

`IntPtr`를 받으면 [`ZeroCopyVideoStream.PushPacket`](packages/com.paiams.zerocopy-video/Runtime/ZeroCopyVideoStream.cs)을 직접 호출하세요. [어댑터 예제](packages/com.paiams.zerocopy-video/Samples~/CustomSdkAdapter/README.md)에서 스트림 생성부터 머티리얼 연결, 렌더 이벤트, 해제까지 확인할 수 있습니다.

C++에서는 패키지의 `Documentation~/native/`에 있는 헤더와 임포트 라이브러리를 사용합니다. 스트림을 열 때마다 새 `stream.Handle`을 네이티브 코드에 전달하세요.

```cpp
#include "uzcv_api.h"

int32_t on_packet(uzcv_stream_t stream, const uint8_t* data, size_t size, int64_t pts_us)
{
    return uzcv_push_packet(stream, data, size, pts_us, 0);
}
```

</details>

### RTSP

다음 코드를 `RtspFeed.cs`로 저장한 뒤 플레이어가 활성화된 Quad에 추가하세요. Inspector에서 **Url**을 지정하세요. `OpenUrl` 호출이 성공하면 비동기로 연결을 시작합니다. 첫 텍스처가 제출되면 `player.LatestStats.FramesRendered`가 증가합니다.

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

RTSP·RTP·UDP·RTMP는 일시적으로 연결이 끊기거나 재생 중 새 영상이 3초간 디코딩되지 않으면 재접속을 시도합니다. 재접속하면 통계가 초기화됩니다. 로컬 파일과 HTTP 다운로드는 파일 끝에서 멈춥니다.

### 오래된 프레임 처리

프레임 수가 계속 늘어도 화면은 뒤처질 수 있습니다. 카메라별로 `MaxLiveFrameAgeMs`를 설정하면 플레이어가 허용 시간을 넘긴 프레임을 버리고, 이미 표시 중인 영상도 다음 Unity 갱신에서 숨깁니다. SDK 패킷과 실시간 URL에 모두 적용됩니다. 예제에서는 250ms를 사용합니다. 기본값 0은 제한을 끕니다.

`player.LiveFrameAgeUs`는 마지막으로 제출한 프레임의 패킷이 로컬 디코더에 들어온 뒤 흐른 시간을 마이크로초로 표시합니다. 앞단의 촬영·네트워크 지연은 제외합니다. 압축 단계에서 버린 입력 수는 `player.LatestStats.PacketsDropped`, 디코딩 후 버린 프레임 수는 `FramesDropped`로 확인하세요.

### 4채널 데모

`UnityZeroCopyVideo-Windows-test.zip`을 풀고 설치용 패키지와 `UnitySample/`을 나란히 두세요. 이 프로젝트에서 [MultiStreamSample.unity](UnitySample/Assets/Scenes/MultiStreamSample.unity)를 재생합니다. `SampleController`의 **Restart All Streams**를 실행하고 네 채널 모두 `Rendered`가 다시 증가하는지 확인하세요.

데모는 [256 × 256 합성 패턴](UnitySample/SAMPLE_MEDIA.md)을 사용합니다. RTX 3080의 D3D12에서 H.264 NV12·HEVC NV12·MP4 NV12 세 채널은 제로카피로 동작했고 RGBA 채널은 CPU를 거쳤습니다. 아래 1080p 부하 시험에는 별도 영상을 사용했습니다.

### 커스텀 셰이더

[`ZeroCopyVideoStream`](packages/com.paiams.zerocopy-video/Runtime/ZeroCopyVideoStream.cs)에서 `YTexture`(R8)와 `UVTexture`(RG16)를 받아 [`NV12Decode.hlsl`](packages/com.paiams.zerocopy-video/Runtime/Shaders/NV12Decode.hlsl)에 색 공간과 범위를 함께 넘기세요. 해상도가 바뀌면 텍스처를 다시 연결합니다. [SDK 예제](packages/com.paiams.zerocopy-video/Samples~/CustomSdkAdapter/CustomSdkAdapterExample.cs)에서 `EnsureTextures`와 `IssueRenderEvent`를 호출하는 위치를 확인할 수 있습니다.

## 벤치마크

**Unity Player에서 합성 H.264 1080p60 네 채널**을 재생했습니다. Windows 11, i9-12900K, RTX 3080, Unity 6000.0.81f1 환경에서 D3D12와 CUDA NV12를 사용했습니다. VSync를 끄고 렌더 목표를 120 FPS로 설정했습니다. 4채널 부하 시험에서는 프레임 허용 시간을 기본값 0으로 두었습니다.

| 시험 | 실측 결과 |
| --- | --- |
| `exp.4` · 45초씩 2회 | 매회 10,800장을 입력해 각각 10,770장과 10,754장을 제출했습니다. 드롭 30장과 46장은 모두 시작 구간에 발생했습니다. 픽셀 지연 P95는 각각 **31.35ms**와 **31.08ms**였습니다. |
| `exp.4` · 네 채널 동시 재시작 | D3D12 10회, D3D11 4회 모두 네 화면이 복귀했습니다. |
| `exp.4` · 로컬 RTSP 송출 중단 | 두 차례 시험에서 총 네 번 모두 복귀했습니다. 재송출 후 바뀐 색상과 해상도를 확인하기까지 1.49~1.99초가 걸렸습니다. |

픽셀 지연은 패킷을 넘기기 직전부터 Unity 렌더 타깃에서 프레임 번호를 읽을 때까지 측정했습니다. 센서 노출과 모니터 표시 시간은 제외했습니다. RTSP 시험에는 **로컬 합성 송출 한 채널**과 데모 세 채널을 사용했습니다.

**`exp.4`의 장시간 안정성은 아직 확인하지 못했습니다.** 이전 `exp.3`의 8시간 시험에서는 6,912,000장 중 16,183장이 제출되지 않았고 최대 픽셀 지연이 1.33초였습니다. 새 시간 제한은 D3D11·D3D12에서 400ms 렌더 정지 시험을 통과했습니다. 부하가 높으면 오래된 영상을 숨기는 동안 화면이 빌 수 있습니다.

[실측 결과와 한계](docs/REALTIME-RESULTS.ko.md) · [재현 안내](docs/REALTIME.ko.md) · [Unity 시험 스크립트](scripts/Test-Realtime.ps1)

<details>
<summary>이전 네이티브 벤치마크 · 1·2·4·8채널</summary>

RTX 3080과 i9-12900K에서 D3D12로 측정한 과거 기록입니다. 채널당 180장을 60 FPS로 약 3초간 공급하며 Unity 밖에서 네이티브 렌더 콜백을 측정했습니다. [벤치마크 소스](native/tests/uzcv_benchmark.cpp)와 [패키지별 비교](docs/WINDOWS-REVIEW.md)를 참고하세요.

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

[네이티브 타깃을 빌드](#빌드-및-테스트)한 뒤 벤치마크 실행 파일이 있는 디렉터리에서 실행합니다.

```powershell
# NV12 제로카피 ON (CUDA-D3D12)
.\uzcv_benchmark.exe --h264 path\to\1080p60.h264 --streams 8 --frames 180 --fps 60 --format nv12 --zero-copy 1 --backend auto

# NV12 CPU 스테이징 비교군
.\uzcv_benchmark.exe --h264 path\to\1080p60.h264 --streams 8 --frames 180 --fps 60 --format nv12 --zero-copy 0 --backend auto

# RGBA CPU 스테이징 비교군
.\uzcv_benchmark.exe --h264 path\to\1080p60.h264 --streams 8 --frames 180 --fps 60 --format rgba --zero-copy 0 --backend auto
```

</details>

## 백엔드 지원 현황

| 그래픽 API | 디코딩한 픽셀의 전달 경로 | 검증 범위 |
| --- | --- | --- |
| **Windows x64 · D3D12** | NVDEC와 Unity가 호환되는 같은 GPU를 사용하면 CUDA로 NV12를 GPU에 유지합니다. RGBA는 CPU를 거칩니다. | RTX 3080의 Unity Player에서 확인했습니다. 하드웨어 디코딩 중에도 제로카피 여부는 따로 확인하세요. |
| **Windows x64 · D3D11** | NV12와 RGBA 모두 CPU를 거칩니다. | Unity Player와 네이티브 WARP 픽셀 검사 |
| Windows · Vulkan | 별도 네이티브 빌드에서 CUDA 연동을 선택할 수 있습니다. | RTX 3080 네이티브 GPU 시험을 통과했습니다. Unity Vulkan Player는 미검증입니다. |
| macOS·iOS · Metal | VideoToolbox와 `CVMetalTextureCache`를 사용합니다. | 구현은 있고 Apple 환경 빌드와 실기 검증이 남았습니다. |

Windows 패키지에는 D3D12와 D3D11이 포함됩니다. D3D12VA 직접 출력에는 별도 참조 표면과 `libavcodec 62.28.x`가 필요합니다. 여기서 확인한 제로카피는 CUDA 경로입니다. 패키지는 영상 디코딩에 초점을 맞추며 오디오 재생, 탐색, HLS/DASH, DRM, SRT, HTTPS는 지원하지 않습니다.

## 빌드 및 테스트

[Windows 빌드 안내](docs/WINDOWS.md)에 따라 고정 버전의 FFmpeg SDK를 준비하세요. 저장소 루트에서 새 출력 디렉터리를 지정해 패키지를 만들고 Player를 검사합니다.

```powershell
./scripts/Pack-Windows.ps1 -FFmpegRoot C:/deps/uzcv-ffmpeg -BuildDir C:/uzcv/out -RequireGpu
./scripts/Test-WindowsPlayer.ps1 -BuildDir C:/uzcv/out
```

`-RequireGpu`는 D3D11VA·D3D12VA·CUDA 각각에서 H.264와 HEVC 픽셀 출력을 검사합니다. 빌드용 PC에서는 생략할 수 있습니다. Player 검사는 호환 NVIDIA GPU와 Unity 6000.0.81f1이 있는 환경에서 실행하세요.

<details>
<summary>설치 파일 검사와 잘못된 입력 거부 시험</summary>

직접 빌드한 결과를 대상으로 VS 2022 개발자 PowerShell에서 실행하세요. Python 3.11 이상과 PowerShell 7.4 이상이 필요합니다. [압축 파일 검사](tests/windows/check_archives.py)는 설치 파일과 데모, 원본 소스, DLL 의존성, CycloneDX 구성표를 대조합니다. [거부 시험](tests/windows/Test-Rejections.ps1)은 빌드 디렉터리 안에 복사본을 만들어 31개 실패 조건을 확인하고 로컬 ABI 검사 프로그램을 실행합니다.

```powershell
python -B tests/windows/check_archives.py C:/uzcv/out
./tests/windows/Test-Rejections.ps1 -BuildDir C:/uzcv/out
```

</details>

[네이티브 C ABI](native/include/uzcv_api.h) · [C# 바인딩](packages/com.paiams.zerocopy-video/Runtime/UzcvNative.cs) · [아키텍처와 네이티브 빌드](docs/ARCHITECTURE.md) · [Windows 배포 검토 기록](docs/WINDOWS-REVIEW.md)

아래 명령은 네이티브 라이브러리를 별도로 빌드할 때 사용합니다. 첫 Windows 예제는 CUDA 연동을 끕니다.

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

- **CUDA–D3D12**: 별도 빌드 디렉터리에서 `-DUZCV_ENABLE_CUDA_D3D12=ON`을 지정합니다. `ffnvcodec/dynlink_cuda.h`가 없는 SDK에서는 `-DCUDA_INCLUDE_DIR=<cuda.h가 있는 경로>`를 추가하고 동일한 빌드·테스트 명령을 실행합니다.
- **Vulkan 및 CUDA–Vulkan**: `-DUZCV_ENABLE_VULKAN=ON`을 지정합니다(CMake가 `vulkan/vulkan.h`를 찾지 못하면 `-DVULKAN_INCLUDE_DIR=<vulkan include 경로>` 추가). CUDA–Vulkan 인터롭을 함께 빌드하려면 `-DUZCV_ENABLE_CUDA_VULKAN=ON`을 켜고 앞서 설명한 헤더 설정을 적용합니다. Vulkan GPU 테스트는 아래 명령으로 단독 실행할 수 있습니다.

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

## 라이선스

프로젝트 자체 코드에는 [MIT 라이선스](LICENSE)가 적용됩니다. Unity 렌더링 샘플, Unity Companion License가 명시된 헤더 및 다른 의존성은 [제3자 고지](THIRD_PARTY_NOTICES.md)에서 확인하세요. [샘플 영상 생성 기록](UnitySample/SAMPLE_MEDIA.md)도 제공합니다.

Windows 패키지는 FFmpeg 8.1.4를 LGPL-3.0-or-later 조건으로 사용합니다. 설치 파일 안의 `Documentation~/`에 라이선스 전문과 고지가 있고, `Documentation~/source/`에 대응 소스와 빌드 스크립트가 있습니다.

**Player를 배포하기 전에** [배포 점검 사항](THIRD_PARTY_NOTICES.md#when-distributing-a-player)과 [FFmpeg 안내](https://ffmpeg.org/legal.html)를 확인하세요. Unity는 이 자료를 Player에 자동으로 복사하지 않습니다. 고지와 대응 소스 제공, 호환 DLL 교체 및 수정 사항 디버깅을 고려하고 대상 지역의 코덱 특허 조건을 별도로 검토하세요.

**이전 버전의 Unity 코드** — `6195f26`부터 `f9a1846`까지의 D3D11 셰이더와 `6195f26`의 D3D12 셰이더는 Unity의 NativeRenderingPlugin에서 가져왔습니다. 이전 버전을 사용할 때도 [원본 MIT 고지](ThirdPartyLicenses/Unity-NativeRenderingPlugin.txt)와 [Unity Companion License](ThirdPartyLicenses/Unity-Companion.txt)가 명시된 헤더의 조건을 확인하세요. 두 전문은 `8c85574`에서 추가했습니다.

이 프로젝트는 Unity Technologies 및 그 계열사의 후원을 받지 않으며 이들과 제휴 관계가 없습니다. Unity는 미국 및 기타 국가에서 Unity Technologies 또는 그 계열사의 상표 또는 등록 상표입니다.
