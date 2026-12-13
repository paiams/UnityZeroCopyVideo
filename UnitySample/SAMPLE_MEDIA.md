# Sample clip provenance

These four 256×256 clips are synthetic test patterns. No camera recording, stock
footage, soundtrack or third-party input file was used. The release gate checks these bytes against `scripts/Notices-Windows.sha256`. The test scene feeds the
Annex-B clips at 30 packets/s; the MP4 carries its own timestamps.

Regenerate in an empty directory with PowerShell 7.4+ and a **separate** encoder
build of FFmpeg with libx264 and libx265 on PATH. The commands use only lavfi
and will not overwrite files. The encoder executable and libraries are not included
in the UPM package or sample. The shipped decoder build has no encoders.

```powershell
$PSNativeCommandUseErrorActionPreference = $true
$ErrorActionPreference = 'Stop'
$common = '-nostdin', '-v', 'error', '-n', '-f', 'lavfi', '-i', 'testsrc2=size=256x256:rate=30'
$h264 = '-c:v', 'libx264', '-threads', '1', '-g', '30', '-bf', '0', '-pix_fmt', 'yuv420p'
ffmpeg @common -frames:v 60 @h264 -colorspace bt709 -f h264 sample_h264_nv12.h264
ffmpeg @common -frames:v 60 -vf 'hflip,hue=h=90' @h264 -f h264 sample_h264_rgba.h264
ffmpeg @common -frames:v 60 -vf 'vflip,hue=h=180' -c:v libx265 -x265-params 'log-level=error:pools=none:frame-threads=1:bframes=0:keyint=30:repeat-headers=1' -colorspace bt470bg -f hevc sample_hevc_nv12.h265
ffmpeg @common -frames:v 120 -vf 'transpose=clock,hue=h=270' @h264 -movflags +faststart sample_video.mp4
```

Reference tool: [FFmpeg-Builds 8.1 Windows x64 GPL](https://github.com/FFmpeg-Builds/FFmpeg-Builds/releases/tag/autobuild-2026-12-07-13-42),
`ffmpeg-n8.1.4-4-g49be4137df-win64-gpl-8.1.zip` (SHA256
`3b8ad3b790ce2672c424683a000f81d2ad61d9880049a620c24b72cc3d4e79e3`).
The encoder executable has SHA-256 `f5267d346abc93c6f8fcd79cb8ac70aefffb48fe1bcae2086f0661159803e08b`.
Check 60 decoded frames per elementary stream and 120 for the MP4. Copy only
the four media files into `Assets/StreamingAssets/`, preserving their Unity metadata.
This provenance applies to these regenerated files, not to earlier revisions.
