<div align="center">

# UnityZeroCopyVideo

**Unity용 저지연 하드웨어 가속 H.264/H.265 디코딩 및 제로카피 NV12 렌더링 플러그인**

[![Status](https://img.shields.io/badge/status-scaffolding-orange?style=flat-square)](#로드맵)
[![Graphics](https://img.shields.io/badge/Graphics-D3D12%20%7C%20Metal%20%7C%20Vulkan-5C2D91?style=flat-square)](#아키텍처)
[![FFmpeg](https://img.shields.io/badge/FFmpeg-8.1%20LGPL-007808?style=flat-square)](#아키텍처)
[![Unity](https://img.shields.io/badge/Unity-6000.0%2B-000000?style=flat-square)](#프로젝트-구조)
[![License](https://img.shields.io/badge/license-MIT-blue?style=flat-square)](#라이선스)

[English](README.md) · **한국어**

</div>

---

## 개요

`UnityZeroCopyVideo`는 `Insta360StreamPlugin`에서 검증된 하드웨어 폴백 디코딩 및 D3D12/CUDA 제로카피 코어를 특정 카메라 SDK와 분리해 독립시킨 범용 Unity 네이티브 비디오 플러그인 및 UPM 패키지입니다.

- **입력 소스 독립**: Raw Annex-B H.264/HEVC 패킷 푸시(`uzcv_push_packet`)로 어떤 SDK·네트워크 프로토콜이든 연결할 수 있고, FFmpeg `libavformat` 기반 `uzcv_open_url`(RTSP, SRT, UDP, 로컬 파일)도 지원할 예정입니다.
- **동적 멀티 스트림**: `uzcv_stream_t` 핸들로 `1..N`개의 스트림을 독립적으로 생성·관리합니다.
- **제로카피 NV12 파이프라인**: 디코딩된 NV12 프레임을 GPU 메모리에 유지한 채 Unity 셰이더(`NV12Decode.hlsl`, BT.709/601/2020, Limited/Full 범위)에서 RGB로 변환합니다.

---

## 아키텍처

상세 설계와 마일스톤은 [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md)를 참고하세요.

- **공용 C ABI**: [`native/include/uzcv_api.h`](native/include/uzcv_api.h)
- **공통 NV12 셰이더 헤더**: [`packages/com.paiams.zerocopy-video/Runtime/Shaders/NV12Decode.hlsl`](packages/com.paiams.zerocopy-video/Runtime/Shaders/NV12Decode.hlsl)

---

## 프로젝트 구조

```text
UnityZeroCopyVideo/
├── docs/
│   └── ARCHITECTURE.md
├── native/
│   ├── include/uzcv_api.h              # 버전 관리되는 범용 C ABI
│   ├── src/                            # FFmpeg StreamDecoder, FrameQueue, RenderAPI 백엔드
│   └── tests/                          # 네이티브 디코더 및 GPU 리드백 테스트
└── packages/
    └── com.paiams.zerocopy-video/      # Unity UPM 패키지
        ├── package.json
        ├── Runtime/Shaders/
        │   ├── NV12Decode.hlsl
        │   └── UnlitNV12.shader
        └── Samples~/DualFisheyeSkybox/
```

---

## 로드맵

- [x] `Insta360StreamPlugin` 코어 C++ 추출 및 UPM 스캐폴딩
- [ ] **M1**: 동적 멀티 스트림 C API(`uzcv_api.h`) 구현 및 Windows D3D12 CMake 빌드
- [ ] **M2**: `libavformat` URL/RTSP/파일 입력 및 Unity C# UPM 런타임 구현
- [ ] **M3**: Metal 제로카피 백엔드 (`VideoToolbox` + `CVMetalTextureCache`)
- [ ] **M4**: Vulkan 백엔드 (CPU 스테이징 NV12 → Vulkan Video / 외부 메모리 제로카피)

---

## 라이선스

- 프로젝트 소스 코드: [MIT License](LICENSE)
- Unity PluginAPI 헤더 (`native/src/Unity/`): Unity Companion License
- FFmpeg 공유 라이브러리: LGPL
