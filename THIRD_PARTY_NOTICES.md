# UnityZeroCopyVideo third-party notices

The MIT text in LICENSE covers the project's original contributions. The
dependencies below have their own terms. In the Windows package, the full
notices, source archives and build records are under `Documentation~/`.

## Rendering code and headers

- Portions of the rendering backend derive from Unity Technologies'
  [NativeRenderingPlugin](https://github.com/Unity-Technologies/NativeRenderingPlugin/tree/522254181faf188efa8b50c3e3bf6fce720b26e4/PluginSource/source),
  copyright (c) 2016 Unity Technologies. See the [MIT notice](ThirdPartyLicenses/Unity-NativeRenderingPlugin.txt).
  The initial extraction from Insta360StreamPlugin is recorded in `6195f26`.
- Unity Native Plugin API copyright © 2015 Unity Technologies ApS.
  `IUnityInterface.h`, `IUnityGraphics.h` and `IUnityGraphicsD3D12.h`
  identify the [Unity Companion License](ThirdPartyLicenses/Unity-Companion.txt).
  Use these headers in connection with a valid Unity engine license and retain
  individual notices. `IUnityGraphicsD3D11.h` in the same tree has no individual
  license statement. The archive preserves the headers as supplied, with LF endings.
- `d3dx12.h` is from Microsoft's [DirectX-Headers v1.606.4](https://github.com/microsoft/DirectX-Headers/tree/f149cfead6063bcf955d1a7b1ee91a6ece90f830).
  See the [Microsoft MIT notice](ThirdPartyLicenses/Microsoft-DirectX.txt).
- Unity Technologies and its affiliates do not sponsor this project or have
  any affiliation with it. Unity is their trademark or registered trademark
  in the US and other countries.

## FFmpeg for Windows x64

This software uses [FFmpeg](https://ffmpeg.org/) 8.1.4, copyright © the FFmpeg
developers, under the GNU Lesser General Public License version 3 or later
(LGPL-3.0-or-later). The four DLLs are dynamically linked and replaceable.
This project permits modification of the libraries and reverse engineering
for debugging those modifications. Use interface-compatible replacements.

- `COPYING.LGPLv3` and `COPYING.GPLv3` contain the applicable texts. LGPLv3
  incorporates the GPLv3 text. The build disables GPL and nonfree components.
- `source/` contains the unpatched FFmpeg release, signature and release key,
  [nv-codec-headers n12.2.72.0](https://github.com/FFmpeg/nv-codec-headers/tree/c69278340ab1d5559c7d7bf0edf615dc33ddbba7)
  and `Build-FFmpeg.sh`. The plugin also uses `dynlink_cuda.h` from that archive.
  The MIT-style notices in the headers cover the headers only. CUDA Toolkit,
  CUDA Samples, the NVIDIA driver and the Unity Editor are not bundled.
- This software is based in part on the work of the Independent JPEG Group.
  See the [component notices and change summary](ThirdPartyLicenses/FFmpeg-components.txt),
  including NVIDIA, and the historical IJG READMEs for
  [release 4](ThirdPartyLicenses/IJG-4-README.txt) and
  [release 6a](ThirdPartyLicenses/IJG-6a-README.txt).
- The cross-build uses [llvm-mingw 20261202 UCRT](https://github.com/mstorsjo/llvm-mingw/releases/tag/20261202).
  Runtime support includes [MinGW-w64](ThirdPartyLicenses/MinGW-w64.txt),
  [CRT and gdtoa notices](ThirdPartyLicenses/MinGW-CRT.txt) and
  [LLVM compiler-rt](ThirdPartyLicenses/LLVM-compiler-rt.txt).
  See [MinGW-w64 sources](https://github.com/mingw-w64/mingw-w64/tree/44440eafbd82db5accf0d0adb7ae07caf405a816/mingw-w64-crt)
  and [compiler-rt sources](https://github.com/llvm/llvm-project/tree/6532c21545b74e8dbc62183785d397da73e2442e/compiler-rt).
  The toolchain itself is a separate build prerequisite.
- See `Build.txt`, `configuration.txt`, `FFmpeg-Windows.sha256`, `headers.sha256`,
  `SHA256SUMS` and `source/UnityZeroCopyVideo.zip` for the exact inputs and recipe.
  The Windows build instructions are in `docs/WINDOWS.md` in that ZIP.

## When distributing a Player

Unity does not automatically carry this documentation into a Player. Accompany
the Player with the notices, license texts and corresponding source, for example
by copying the entire `Documentation~` directory alongside the executable.
Identify FFmpeg and the source location at download time. Preserve library
replacement and debugging rights in any EULA. If the application displays
copyright notices, include FFmpeg and the license location there too. Review
[FFmpeg's guidance](https://ffmpeg.org/legal.html) for the delivery method.
These notices do not establish ownership or clear codec patent or trademark rights.
