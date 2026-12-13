# Windows x64 배포 후보 검토

2026-12-12에 검사한 초기 배포 후보 기록이다. 아래 크기와 수치는 UPM SHA-256 `7bd6c7a2e9a3e8b8c9dd9837f7db2d932d1f224380ccb58c22c2407a2934492f` 기준이다. 이후의 [실시간 안정화 작업](REALTIME.ko.md)은 별도 빌드다. 현재 파일의 정확한 크기와 해시는 해당 빌드의 구성표와 체크섬을 확인한다. 외부 게시와 권리 승인은 보류했다. 설치와 재생성 절차는 [Windows 안내](WINDOWS.md)에 있다.

## 기존 배포물과 선택 근거

검토 시작점은 `f9a18468bc1402f35e31212b699353f730cd3233`과 그 위의 미커밋 변경이다. 기존 변경에 D3D11의 두 스트림 제한 제거, WARP 테스트, 합성 미디어, 전용 FFmpeg 빌드와 고지 초안이 포함돼 있었다. 과거 검증 기록은 각 아카이브의 해시에만 해당한다.

| 검사한 빌드 | 실제 런타임 DLL | 확인한 차이 |
| --- | ---: | --- |
| 기존 `windows-upm`, SHA-256 `be7cd474022463e93d239a8da6ca4aa55f8c964fafee2bc12d73bd6dfa17e758` | 6개, 130,691,072 B | 범용 LGPL shared 빌드다. `avcodec`가 `swresample`을 추가로 가져오며 정적으로 결합한 라이브러리가 많다. |
| 기존 `windows-lgpl`, SHA-256 `b59bace9c127c065001d0f294140f1ff2b3db948bb333922efaaf52ace7e4d1f` | 5개, 7,191,040 B | 소스와 빌드 스크립트를 동봉했지만 H.264와 HEVC를 D3D11VA로 지정하면 모두 핸들이 -1이었다. |
| 이 후보 | 5개, 7,187,968 B | D3D11VA2를 켰다. 소스, 툴체인, 헤더, import library, 고지와 실제 DLL 구성을 대조한다. |

범용 SDK는 설치가 쉽지만 이 프로젝트에서 쓰지 않는 코덱·필터·폰트·네트워크 라이브러리까지 대응 소스와 고지를 추적해야 한다. 기존 로컬 플러그인 폴더에는 `avdevice`와 `avfilter`도 있었다. 이 폴더를 배포 입력에서 제외했다. FFmpeg 8.1.4의 `avcodec 62.28.104`는 플러그인이 D3D12VA 직접 출력에 검사하는 62.28.x와 일치한다. 이 버전의 전용 shared 빌드를 유지하고, 추가 툴체인은 [빌드 스크립트](../scripts/Build-FFmpeg.sh)가 SHA-256으로 고정한다. 지원하지 않는 SRT·HTTPS·Vulkan을 Windows 패키지 기능으로 광고하지 않는다.

## 출처와 범위

- [FFmpeg 8.1.4 원본](https://ffmpeg.org/releases/ffmpeg-8.1.4.tar.xz)과 [분리 서명](https://ffmpeg.org/releases/ffmpeg-8.1.4.tar.xz.asc)을 [공식 키](https://ffmpeg.org/download.html#verify) `FCF986EA15E6E293A5644F10B4322F04D67658D8`로 검증했다. 원본을 패치하지 않았다. [8.1.4 라이선스 설명](https://github.com/FFmpeg/FFmpeg/blob/n8.1.4/LICENSE.md)과 실제 `*_license()` 및 `*_configuration()`을 함께 확인했다. 기존 선택인 `--enable-version3`를 유지했다. GPL, nonfree, NVENC, CUDA SDK, 자동 외부 의존성 탐지는 꺼져 있다. `configuration.txt`에 실제 활성화된 ASF·RM 등 전이 구성도 기록한다.
- [FFmpeg의 하드웨어 구성](https://github.com/FFmpeg/FFmpeg/blob/n8.1.4/libavcodec/hwconfig.h#L66-L81)에서 `d3d11va2`가 `HW_DEVICE_CTX`를 제공한다. [H.264](https://github.com/FFmpeg/FFmpeg/blob/n8.1.4/libavcodec/h264_slice.c#L895)와 [HEVC](https://github.com/FFmpeg/FFmpeg/blob/n8.1.4/libavcodec/hevc/hevcdec.c#L600)의 픽셀 포맷 후보에는 `d3d11va`도 필요하다. D3D11로 업로드하면서 CUDA로 디코딩하면 이전 누락을 발견할 수 없었다.
- [nv-codec-headers n12.2.72.0](https://github.com/FFmpeg/nv-codec-headers/tree/c69278340ab1d5559c7d7bf0edf615dc33ddbba7)의 pkg-config 버전과 헤더를 기준으로 삼았다. [기존 핀](https://github.com/FFmpeg/nv-codec-headers/tree/0a6fba9a2820628b8103464f4c8753ee05838baa)의 Windows 권장 하한 610 대신 551.76을 명시한 헤더를 골랐다. 실제 시험 드라이버는 621.01이다. 전용 SDK의 `dynlink_cuda.h`와 [CUDA Driver API](https://docs.nvidia.com/cuda/archive/12.9.1/cuda-driver-api/group__CUDA__EXTRES__INTEROP.html) 상수를 사용한다. NVIDIA 드라이버와 CUDA Toolkit은 포함하지 않는다.
- [Microsoft DirectX-Headers v1.606.4](https://github.com/microsoft/DirectX-Headers/tree/f149cfead6063bcf955d1a7b1ee91a6ece90f830)의 `d3dx12.h`를 직접 고정했다. 이전 개발 PC의 CUDA Samples 사본과 별도 CUDA Toolkit 헤더를 배포 빌드에서 제거했다. 개발자가 명시적으로 `CUDA_INCLUDE_DIR`을 지정하는 기존 CMake 경로는 유지했다.
- [llvm-mingw 20261202](https://github.com/mstorsjo/llvm-mingw/releases/tag/20261202)의 [MinGW-w64 빌드 핀](https://github.com/mstorsjo/llvm-mingw/blob/20261202/build-mingw-w64.sh)과 [CRT 원본](https://github.com/mingw-w64/mingw-w64/tree/44440eafbd82db5accf0d0adb7ae07caf405a816/mingw-w64-crt)을 확인했다. strip 전 `__gdtoa`, `__mingw_pformat`, `__mingw_sformat`, `__strtodg`, `___chkstk_ms` 심벌을 조사해 [개별 고지](../ThirdPartyLicenses/MinGW-CRT.txt)와 [LLVM compiler-rt 원문](https://github.com/llvm/llvm-project/blob/6532c21545b74e8dbc62183785d397da73e2442e/compiler-rt/LICENSE.TXT)을 보충했다. 소스는 `stdio/mingw_{p,s}format.c`, `gdtoa`의 각 파일 머리와 `README.mingw`, `DISCLAIMER.PD`다.
- FFmpeg 소스의 IJG 파생 코드에 대해 [IJG 4 미러](https://ftp.icm.edu.pl/packages/jpeg/jpegsrc.v4.tar.gz)와 [IJG 6a](https://www.ijg.org/files/jpegsrc.v6a.tar.gz)의 README를 함께 보존했다. 파일별 고지와 FFmpeg의 변경 요약은 [구성요소 고지](../ThirdPartyLicenses/FFmpeg-components.txt)에 있다.
- 초기 커밋 `6195f26`의 `native/src` 파일 19개가 이전 프로젝트 `Insta360StreamPlugin`의 `37f1b3ffe3522eb3e60cfd0bd9c2bae835971ed0`과 Git blob 단위로 일치한다. 그 프로젝트 `6a95d7b`에서 상위 Unity MIT 문구가 교체된 이력이 있어 [Unity의 MIT 고지](../ThirdPartyLicenses/Unity-NativeRenderingPlugin.txt)를 별도로 보존했다. Windows에 필요한 Unity 헤더 4개와 `RenderAPI.cpp`를 [공개 원본](https://github.com/Unity-Technologies/NativeRenderingPlugin/tree/522254181faf188efa8b50c3e3bf6fce720b26e4/PluginSource/source)과 LF 기준으로 대조했다. 쓰지 않는 D3D11 삼각형 샘플과 내장 셰이더 바이트코드는 제거했다.
- [합성 미디어](../UnitySample/SAMPLE_MEDIA.md)는 지정한 별도 인코더로 전체 파일을 재생성해 SHA-256과 디코드 프레임 수 60·60·60·120을 확인했다. 테스트용 인코더를 패키지나 데모에 넣지 않았다.

## 실제 배포물에서 확인할 위치

빌드 경로를 바꿔도 입력이 같도록 작업 트리의 텍스트 파일을 LF로 정규화한다. MSVC Release에서 `/d1trimfile`로 익명 네임스페이스의 경로 의존성을 제거하고 `/Brepro`로 링크한다. 이 MSVC 옵션의 동작은 컴파일러 교체 시 다시 확인해야 한다. 아카이브의 파일 순서 및 시각도 고정한다. 이 검증은 같은 PC의 격리된 새 디렉터리와 별도 WSL 작업 공간에서 수행했다. 다른 PC나 다른 버전의 도구까지 동일한 바이트를 보장하지 않는다.

| 확인 대상 | 경로 또는 검증 방법 |
| --- | --- |
| 설치 파일과 데모 ZIP | 출력 디렉터리 `SHA256SUMS`. 전달 경로가 다른 신뢰할 수 있는 해시와 대조한다. |
| 최종 DLL 및 모든 파일 | `Documentation~/SHA256SUMS`. 자기 자신을 제외한 모든 파일을 포함한다. |
| 네이티브 구성요소 | `Documentation~/bom.cdx.json`은 [CycloneDX 1.6](https://cyclonedx.org/docs/1.6/json/) 형식이다. DLL 5종의 버전, SHA-256, 원본 참조와 패키지 내 DLL 간 직접 의존성을 기록한다. |
| Windows 원본과 재생성 | `Documentation~/source/UnityZeroCopyVideo.zip`은 [고정 목록](../scripts/Windows-Source.txt)의 빌드 입력을 담는다. 이 스냅샷에서 실제로 컴파일한다. 원본 Git HEAD만으로 미커밋 상태를 지칭하지 않는다. |
| 구성 및 의존성 | `Documentation~/Build.txt`는 MSVC·SDK·CMake 버전, FFmpeg DLL별 버전과 라이선스, 직접 PE 의존성을 기록한다. `configuration.txt`에는 실제 FFmpeg 설정이 있다. |
| 소스와 계약 문서 | `Documentation~/source/`, `COPYING.*`, `ThirdPartyLicenses/`, `THIRD_PARTY_NOTICES.md`. [SDK](../scripts/FFmpeg-Windows.sha256)와 [고지·미디어·Unity 헤더](../scripts/Notices-Windows.sha256) 해시를 별도로 고정한다. |

Windows UCRT, WinSock, BCrypt, Direct3D 및 DXGI와 Visual C++ v14 x64 런타임을 사용한다. 플러그인은 FFmpeg 네 DLL을 동적으로 링크하고 CUDA 사용 시 `nvcuda.dll`을 연다. FFmpeg도 장치별로 `nvcuda.dll`, `nvcuvid.dll`, `d3d11.dll`, `d3d12.dll`, `dxgi.dll`을 열 수 있다. `dxgidebug.dll`은 진단 경로에 있다. PE import 목록만으로 런타임 동적 로드나 정적 링크 전체를 판단하지 않는다.

## 성능 및 재생 확인

Windows 11 Pro x64 10.0.26300, i9-12900K, RTX 3080, 621.01에서 같은 `uzcv_benchmark.exe`와 각 아카이브에서 꺼낸 DLL로 실행했다. 8채널 1080p60, 채널마다 180프레임, `--backend auto`로 순서를 바꿔 3회씩 측정했다. 아래는 합산 FPS 중앙값이다. 이 수치는 재생률을 제한한 짧은 테스트이며, 최대 처리량이나 장시간 무손실을 보증하지 않는다.

| 출력 | 기존 범용 | 이전 전용 | 이번 후보 |
| --- | ---: | ---: | ---: |
| NV12 CUDA 제로카피 | 479.84 | 479.59 | 479.86 |
| NV12 CPU 스테이징 | 479.16 | 479.53 | 479.52 |
| RGBA CPU 스테이징 | 399.77 | 384.56 | 379.99 |

후보의 제로카피 경로는 3회 모두 8/8 활성, 합산 479.85–479.86 FPS, 드롭 0프레임이었다. 같은 입력에 `--frames 7200`을 지정해 120초간 실행했을 때는 57,600프레임을 디코딩하고 57,595프레임을 제출했다. 드롭 5프레임, 합산 479.95 FPS, 렌더 콜백 평균 0.4801 ms, P95 0.8472 ms였다. 별도로 1·2·4·8채널과 출력 3종을 조합해 확인했다.

RGBA 8채널은 세 빌드 모두 목표에 미달했다. 후보의 RGBA 드롭률은 17.50–22.43%였고 합산 FPS 중앙값은 기존 범용보다 낮았다. 채널마다 480프레임으로 늘리고 세 빌드의 실행 순서를 모두 바꿔 6회씩 추가 측정했다. 중앙값은 기존 범용 367.71, 이전 전용 372.66, 이번 후보 372.86 FPS였다. 일관된 순위 차이는 없었지만 이 장치에서 8채널 60 FPS를 유지하려면 NV12 제로카피 경로를 권한다.

입력은 [샘플 생성 도구](../UnitySample/SAMPLE_MEDIA.md)로 아래와 같이 생성했다. SHA-256은 `c3e102d45a3d96764e29f1f6f39719efe20e5e99b1302b975d2935767780a71d`다.

```powershell
ffmpeg -nostdin -v error -n -f lavfi -i testsrc2=size=1920x1080:rate=60 -frames:v 240 -c:v libx264 -pix_fmt yuv420p -preset ultrafast -tune zerolatency -threads 1 -g 60 -bf 0 -colorspace bt709 -f h264 load.h264
./uzcv_benchmark.exe --h264 load.h264 --streams 8 --frames 180 --fps 60 --format nv12 --zero-copy 1 --backend auto
```

Unity 6000.0.81f1 Windows Mono Player에서 실제 로컬 tarball의 DLL과 Player 플러그인 5개의 해시를 대조했다. D3D11과 D3D12 각각 시작, 첫 재시작, 두 번째 재시작마다 네 화면에서 시간차를 둔 카메라 렌더 결과의 색상과 움직임, 프레임 증가, 백엔드를 확인했다. 테스트 구간에서 로드한 5개 DLL이 Player의 플러그인 폴더에 있었고 `nvcuda.dll`과 `nvcuvid.dll`은 Windows 시스템 폴더에 있었다. D3D12에서는 NV12 세 채널이 CUDA 제로카피였고, RGBA와 D3D11 전체는 CPU 스테이징이었다. D3D12VA 디코딩은 강제 설정으로 픽셀을 검증했다. 별도 참조 표면이 필요한 D3D12VA 직접 출력은 이 장치에서 확인되지 않았다.

동봉한 C 헤더·import library로 별도 프로그램을 빌드했다. 127.0.0.1에서만 HTTP MP4, UDP와 RTP의 MPEG-TS, RTSP/TCP, RTMP를 동시에 열었다. H.264 합성 영상으로 HTTP 120프레임과 실시간 입력별 30프레임 이상을 CUDA로 디코딩했다. 라이브 입력 도중에 접속하면 첫 키프레임 전까지 파라미터 세트가 없다는 경고가 나왔다. 매 프레임이 키프레임인 입력으로 다시 검사했을 때는 경고가 없었다. [MediaMTX v1.22.1](https://github.com/bluenviron/mediamtx/releases/tag/v1.22.1)과 별도 FFmpeg 실행 파일은 로컬 테스트 도구이며 배포물에 없다. 공용망·인증·패킷 손실·개별 카메라 호환성까지 검증하지는 않았다.

검증은 로컬 Windows 11 및 Ubuntu 24.04 WSL의 새 빌드 경로에서 진행했다. SDK 파일과 헤더, 서명, 라이선스, 원본, 데모 데이터, 런타임 구성의 변조와 아카이브 누락·중복·경로 이탈·링크 등 31개 실패 조건을 확인했다. 이 검사는 별도로 신뢰하는 체크섬과 검토한 스크립트를 전제로 한다. 파일과 체크섬을 함께 교체할 수 있는 경로에서는 배포자 신원까지 확인할 수 없다.

## 검증 시 관찰한 경고

- FFmpeg 원본을 그대로 빌드할 때 `rawdec.c`의 미사용 함수, `dxva2.c`의 조건부 초기화에 대한 Clang 경고가 있었다. D3D11VA가 켜지고 DXVA2가 꺼진 조합이다. 두 코덱의 강제 D3D11VA 픽셀 검사를 통과했다.
- 원본과 후보 모두 이 장치에서 AUTO가 D3D12VA 직접 출력을 시도할 때 H.264 `no frame!` 메시지가 관찰됐다. 최종 CUDA 경로, 첫 프레임과 재시작을 따로 검사했다. D3D12 Player에서 Unity info queue 조회 경고 `0x80004002`도 관찰됐다. 화면 판정은 카메라 렌더 타깃을 읽은 결과이며 모니터 출력이나 프레임 지연 측정은 아니다.

## 게시 전 별도 검토

1. **원 프로젝트 권한** — 이전 프로젝트의 기여자, 직무상 권리와 계약, SDK에서 유래한 코드 및 셰이더의 재배포 권한을 확인한다. 동일 파일과 MIT 문구만으로 권리 이전은 입증되지 않는다.
2. **Unity 조건과 상표** — [Companion License](https://unity.com/legal/licenses/unity-companion-license)가 명시된 세 헤더, 개별 표시가 없는 `IUnityGraphicsD3D11.h`, 엔진 사용 조건과 [프로젝트명·표시명의 상표 사용](https://unity.com/legal/branding-trademarks)을 검토한다.
3. **코덱과 드라이버** — H.264·HEVC 특허의 제품·지역별 조건과 NVIDIA API·드라이버 사용 조건을 검토한다. 헤더의 허용 문구를 드라이버나 특허로 확대 해석하지 않는다.
4. **제3자·최종 제품** — IJG의 정확한 과거 판본과 추가 고지 필요성, 컴파일러 런타임 예외와 최종 배포 채널의 [LGPLv3](https://opensource.org/license/lgpl-3-0) 의무를 검토한다. 다운로드 안내, 소스 전달, 호환 DLL 교체와 수정 디버깅, EULA와 저작권 표시를 실제 Player에 맞춰 확인한다. 배포자의 서명 및 신뢰할 수 있는 해시 제공 방식도 별도 결정한다.
