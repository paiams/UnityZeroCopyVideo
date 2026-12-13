# Zero-Copy Video for Unity 6 on Windows x64

This local candidate targets Direct3D 12 and Direct3D 11. Keep
`com.paiams.zerocopy-video-win-x64.tgz` in a stable location. In Package Manager,
choose **Install package from tarball**. Use the x64
[Visual C++ v14 runtime](https://learn.microsoft.com/cpp/windows/latest-supported-vc-redist)
at least as recent as the compiler in `Documentation~/Build.txt`.
Remove other copies of this plugin and conflicting FFmpeg DLLs from the project.
The Korean quick start is in `Documentation~/WINDOWS.ko.md` or `START.ko.md` in the demo ZIP.

Use `ZeroCopyVideoPlayer` or `ZeroCopyVideoStream` with H.264/HEVC Annex B
access units. For the player component, assign a renderer with a material
using `UnityZeroCopyVideo/UnlitNV12` so the shader is included in the build.
Set the codec or source URL, then call `Open()` on the enabled component.
The included Custom SDK Adapter is a template. For a native SDK
bridge, use `Documentation~/native/uzcv_api.h` and `UnityZeroCopyVideo.lib`.
The optional URL adapter supports local MP4, HTTP, RTSP, RTP, UDP and RTMP.
This package excludes SRT, HTTPS, Vulkan and audio playback.

CUDA–D3D12 zero-copy needs NVDEC, compatible drivers and matching adapters.
The [pinned headers](https://github.com/FFmpeg/nv-codec-headers/tree/c69278340ab1d5559c7d7bf0edf615dc33ddbba7)
list Windows driver 551.76 or newer. Direct D3D12VA output additionally needs
separate reference surfaces and avcodec 62.28.x. Check `ZeroCopyActive` on
each stream. D3D11 uploads and RGBA output use CPU staging. No CUDA Toolkit
or separate FFmpeg installation is required at runtime.

RTSP, RTMP, RTP and UDP inputs retry after disconnection or a three-second
loss of decoded video. Statistics reset on source changes. Local files and
HTTP downloads retain their EOF behavior. For raw input, `ZeroCopyVideoPlayer`
restores the original material after two seconds without a submission.
Set `MaxLiveFrameAgeMs` to discard late pictures and hide old output on the
next Unity update, even if submissions continue. This optional limit measures
time from local raw or live URL packet enqueue. It excludes prior capture and
network delay. Its default is zero (off). Set both this limit and
`RawFrameTimeout` to zero to keep a paused raw picture. See
`docs/REALTIME.ko.md` in the source ZIP for the long-run and fault tests.

## Four-stream kit

Extract `UnityZeroCopyVideo-Windows-test.zip` into a new directory. Keep the
tarball beside `UnitySample`, open that project in Unity 6000.0.81f1 and play
`Assets/Scenes/MultiStreamSample.unity`. Check all four videos, then choose
**Restart All Streams** on SampleController and check again. The project uses
only the local tarball and built-in Unity modules. See `UnitySample/SAMPLE_MEDIA.md`
for the test patterns. The test harness modifies a separate project copy.

## Rebuild the same inputs

1. Use a checkout or extract `Documentation~/source/UnityZeroCopyVideo.zip`.
   This is a Windows-only source snapshot. Commands below start at its root.
   No Git metadata, ignored plugin directory or previous CMake cache is needed.
2. On Ubuntu 24.04 x86_64 or WSL install `build-essential nasm pkgconf curl
   ca-certificates xz-utils gpg gpgv`. Use NASM 2.16.01. Run the script in a
   fresh directory on the Linux filesystem without spaces.

```bash
repo=$PWD
mkdir -p "$HOME/uzcv-build"
cd "$HOME/uzcv-build"
bash "$repo/scripts/Build-FFmpeg.sh"
cd work/sdk
sha256sum -c "$repo/scripts/FFmpeg-Windows.sha256"
sha256sum -c headers.sha256
```

The script checks the FFmpeg signature and the pinned hashes before unpacking.
For offline use, copy `ffmpeg-8.1.4.tar.xz`, `ffmpeg-8.1.4.tar.xz.asc`,
`ffmpeg-devel.asc` and `nv-codec-headers.tar.gz` from `Documentation~/source/`
into the fresh directory. Preseed
[llvm-mingw-20261202-ucrt-ubuntu-22.04-x86_64.tar.xz](https://github.com/mstorsjo/llvm-mingw/releases/download/20261202/llvm-mingw-20261202-ucrt-ubuntu-22.04-x86_64.tar.xz)
there as well. The toolchain SHA-256 is in `Build-FFmpeg.sh`.

3. Copy the entire `work/sdk` to Windows. Use PowerShell 7.4+ x64, Visual
   Studio 2022 C++ x64 with Windows SDK 10.0.26100.0, CMake 3.21+ and CTest.
   CMake can be on PATH or installed through Visual Studio. Pick a fresh,
   short build path. Supply `-D3DX12Include` pointing to the extracted
   `Documentation~/source` for an offline run. Otherwise the script downloads
   and checks the single Microsoft header.

```powershell
./scripts/Pack-Windows.ps1 -FFmpegRoot C:/deps/uzcv-ffmpeg -BuildDir C:/uzcv/out -RequireGpu
./scripts/Test-WindowsPlayer.ps1 -BuildDir C:/uzcv/out
```

The strict GPU run requires H.264 and HEVC on D3D11VA, D3D12VA and CUDA,
including CUDA–D3D12 interop and active zero-copy for Auto raw and MP4 input.
Omit `-RequireGpu` for a general build with
portable smoke tests. The separate Player test requires Unity 6000.0.81f1
with Windows Mono build support and a licensed editor. Its reference profile
expects CUDA in Auto mode, three NV12 zero-copy streams on D3D12 and none on
D3D11. It checks actual loaded DLL paths and compares the four moving test
patterns at startup and after two restarts. It writes logs and camera readbacks in `player-test/`. Pass
`-UnityEditor` for another installation path and `-TestDir` for another run.

Compare the output `SHA256SUMS` against a trusted copy before installing.
`Documentation~/bom.cdx.json` lists the five shipped DLLs, their versions,
SHA-256 values, source references and direct dependencies in CycloneDX 1.6.
The graph covers the native DLLs only. For driver loads, compiler support,
headers and component notices see `Build.txt` and `THIRD_PARTY_NOTICES.md`.
`Documentation~/SHA256SUMS` covers every other tar entry. The source ZIP
identifies the exact inputs even with uncommitted changes. Review changes to
the toolchain, licenses and component list before updating any pins.
Packaging checks do not run in the Player or prevent DLL replacement.
For byte comparisons use the same tool versions and OS architecture. The
reference build used PowerShell 7.6.5, VS 2022 MSVC 19.44.35223, Windows SDK
10.0.26100.0 and CMake 3.31.6-msvc6. Check reproducibility again on compiler
updates, in particular the MSVC-specific `/d1trimfile` flag used for Release.
See `Documentation~/THIRD_PARTY_NOTICES.md` before sharing a Player.
This candidate has no external release approval.
