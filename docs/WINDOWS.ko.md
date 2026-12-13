# Windows에서 시작하기

이 파일은 외부 게시 전 로컬 검증용 패키지에 들어 있습니다. Unity 6, Windows x64와
[Visual C++ v14 x64 런타임](https://learn.microsoft.com/cpp/windows/latest-supported-vc-redist)이 필요합니다.
그래픽 API는 Direct3D 12와 Direct3D 11을 사용하세요. 별도의 FFmpeg나 CUDA Toolkit은 필요하지 않습니다.

## 네 화면 확인

1. `UnityZeroCopyVideo-Windows-test.zip`을 새 폴더에 풉니다. `UnitySample` 옆에 있는 `.tgz` 파일을 그대로 두세요.
2. Unity 6000.0.81f1에서 `UnitySample` 프로젝트를 열고 `Assets/Scenes/MultiStreamSample.unity`를 실행하세요.
3. 네 화면에 서로 다른 테스트 패턴이 움직이는지 확인하세요. `SampleController`의 컴포넌트 메뉴에서 **Restart All Streams**를 선택하고 다시 확인하세요.

H.264 NV12, HEVC NV12, H.264 RGBA, MP4 순서입니다. `Rendered`는 업로드 성공 횟수입니다.
호환 NVIDIA GPU에서 D3D12로 실행하면 NV12 세 채널에서 CUDA 제로카피를 사용할 수 있습니다.
RGBA와 D3D11은 CPU 메모리를 거칩니다. 하드웨어 디코딩 여부는 `ActiveBackend`,
실제 제로카피 여부는 `ZeroCopyActive`로 확인합니다.

## 내 프로젝트에 설치

Package Manager에서 **Install package from tarball…**을 선택하고
`com.paiams.zerocopy-video-win-x64.tgz`를 지정합니다. 연결한 파일을 옮기지 마세요.
기존 플러그인이나 다른 FFmpeg DLL과 중복 설치하지 마세요.

`ZeroCopyVideoPlayer`의 `TargetRenderer`에 `UnityZeroCopyVideo/UnlitNV12` 셰이더를
직접 쓰는 머티리얼을 연결하세요. 이렇게 해야 Player 빌드에 셰이더가 포함됩니다.
코덱이나 URL을 설정한 뒤 활성화된 컴포넌트에서 `Open()`을 호출하세요.
외부 SDK 연동은 패키지의 Custom SDK Adapter 예제와 `Documentation~/native`를 참고하세요.

## 재빌드와 배포 검토

실시간 장애 복구와 4채널 장시간 검증 절차는 동봉된 소스 ZIP의 `docs/REALTIME.ko.md`에 있습니다.
실시간 URL은 연결이 끊기면 다시 엽니다. 세션 전환 때 통계가 초기화됩니다.
`ZeroCopyVideoPlayer`는 raw 입력의 렌더 제출이 2초간 멈추면 이전 영상을 숨깁니다.
제출이 계속돼도 영상이 늦어지면 `MaxLiveFrameAgeMs`에 허용 시간을 지정하세요.
예를 들어 250은 raw 또는 실시간 URL 패킷이 디코더에 들어온 뒤 250ms가 지난
영상을 버리고, 이미 표시 중이면 다음 Unity 갱신에서 숨깁니다. 네트워크나 센서에서
이미 발생한 지연은 포함하지 않습니다. 기본값 0은 시간 제한을 끕니다.
일시 정지 때 마지막 영상을 유지하려면 두 설정을 모두 0으로 두세요.

패키지의 `README.md`에 온라인·오프라인 재빌드 명령이 있습니다.
`Documentation~/bom.cdx.json`에서 네이티브 DLL 5개의 버전, 해시와 직접 의존성을,
`Documentation~/Build.txt`에서 컴파일러와 시스템·드라이버 의존성을 확인하세요.
`Documentation~/source/UnityZeroCopyVideo.zip`에 Windows 빌드용 프로젝트 소스,
스크립트와 `docs/WINDOWS-REVIEW.md`가 있습니다. FFmpeg, NVIDIA 헤더 원본과 빌드
스크립트도 `Documentation~/source/`에 있습니다.

Unity가 일반 Player 빌드에 라이선스와 소스를 자동 복사하지 않습니다. 최종 제품을
배포하려면 `Documentation~/THIRD_PARTY_NOTICES.md`와 별도 권리 검토 항목을 먼저 확인하세요.
