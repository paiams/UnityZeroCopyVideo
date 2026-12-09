<div align="center">

# UnityZeroCopyVideo

**Low-latency, hardware-accelerated H.264/H.265 video decoding and zero-copy NV12 rendering for Unity**

[![Status](https://img.shields.io/badge/status-scaffolding-orange?style=flat-square)](#roadmap)
[![Graphics](https://img.shields.io/badge/Graphics-D3D12%20%7C%20Metal%20%7C%20Vulkan-5C2D91?style=flat-square)](#architecture)
[![FFmpeg](https://img.shields.io/badge/FFmpeg-8.1%20LGPL-007808?style=flat-square)](#architecture)
[![Unity](https://img.shields.io/badge/Unity-6000.0%2B-000000?style=flat-square)](#project-structure)
[![License](https://img.shields.io/badge/license-MIT-blue?style=flat-square)](#license)

**English** · [한국어](README.ko.md)

</div>

---

## Overview

`UnityZeroCopyVideo` is a general-purpose native video streaming plugin and UPM package for Unity, extracted from the hardware decoding and D3D12/CUDA zero-copy core originally built for `Insta360StreamPlugin`.

- **Source-agnostic input**: Push raw Annex-B H.264/HEVC packets (`uzcv_push_packet`) from any SDK or network transport (Insta360, WebSocket, gRPC, custom UDP), or open streams directly via FFmpeg `libavformat` (`uzcv_open_url`: RTSP, SRT, UDP, local files).
- **Dynamic multi-stream handles**: Manage `1..N` concurrent video streams cleanly through `uzcv_stream_t` handles.
- **Zero-copy NV12 pipeline**: Keep decoded NV12 frames in GPU memory and convert YUV → RGB in Unity shaders (`NV12Decode.hlsl`, BT.709/601/2020, Limited/Full range).

---

## Architecture

See [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) for the full design and milestone plan.

- **Public C ABI**: [`native/include/uzcv_api.h`](native/include/uzcv_api.h)
- **Reusable NV12 Shader Include**: [`packages/com.paiams.zerocopy-video/Runtime/Shaders/NV12Decode.hlsl`](packages/com.paiams.zerocopy-video/Runtime/Shaders/NV12Decode.hlsl)

---

## Project Structure

```text
UnityZeroCopyVideo/
├── docs/
│   └── ARCHITECTURE.md
├── native/
│   ├── include/uzcv_api.h              # Versioned generic C ABI
│   ├── src/                            # FFmpeg StreamDecoder, FrameQueue, RenderAPI backends
│   └── tests/                          # Native decoder & GPU readback tests
└── packages/
    └── com.paiams.zerocopy-video/      # Unity UPM package
        ├── package.json
        ├── Runtime/Shaders/
        │   ├── NV12Decode.hlsl
        │   └── UnlitNV12.shader
        └── Samples~/DualFisheyeSkybox/
```

---

## Roadmap

- [x] Core C++ extraction from `Insta360StreamPlugin` & UPM skeleton
- [ ] **M1**: Dynamic multi-stream C API (`uzcv_api.h`) + CMake build on Windows D3D12
- [ ] **M2**: `libavformat` URL/RTSP/file input + Unity C# UPM runtime
- [ ] **M3**: Metal zero-copy backend (`VideoToolbox` + `CVMetalTextureCache`)
- [ ] **M4**: Vulkan backend (CPU-staged NV12 → Vulkan Video / external memory zero-copy)

---

## License

- Project source code: [MIT License](LICENSE)
- Unity PluginAPI headers (`native/src/Unity/`): Unity Companion License
- FFmpeg shared libraries: LGPL
