#!/usr/bin/env bash
# Run in an empty Linux directory, or preseed the five downloads for an offline build.
set -euo pipefail
export LC_ALL=C
base=$PWD
[[ $base != *[[:space:]]* ]] || { echo 'Build in a Linux path without whitespace.' >&2; exit 1; }
ff=ffmpeg-8.1.4
nv=c69278340ab1d5559c7d7bf0edf615dc33ddbba7
llvm=llvm-mingw-20261202-ucrt-ubuntu-22.04-x86_64
mkdir work
fetch() {
    if [[ ! -f $1 ]]; then
        curl --proto '=https' -fLsS --retry 2 "$2" -o "work/$1.part"
        mv "work/$1.part" "$1"
    fi
    echo "$3  $1" | sha256sum -c -
}
fetch "$ff.tar.xz" "https://ffmpeg.org/releases/$ff.tar.xz" 8155bdaf6640bfcec206d543a152832d1737a225eb64edf7d9e4f912f0f04bac
fetch "$ff.tar.xz.asc" "https://ffmpeg.org/releases/$ff.tar.xz.asc" d794de75a9c52410b1c4bcebcd71ce1605e1745abcd210c3ffeb346f4ddce819
fetch ffmpeg-devel.asc https://ffmpeg.org/ffmpeg-devel.asc 397b3becedcd5a98769967ff1ff8501ddc89f8368b8f766e4701377d7dbaabe5
gpg --batch --no-options --dearmor < ffmpeg-devel.asc > work/release.gpg
gpgv --keyring "$base/work/release.gpg" --status-fd 1 "$ff.tar.xz.asc" "$ff.tar.xz" > work/signature
grep -F '[GNUPG:] VALIDSIG FCF986EA15E6E293A5644F10B4322F04D67658D8 ' work/signature
fetch nv-codec-headers.tar.gz "https://codeload.github.com/FFmpeg/nv-codec-headers/tar.gz/$nv" 0d06ccc7410671e8ea075f29abb7c1f6c793574d8c768dc1bc96b142797b6628
fetch "$llvm.tar.xz" "https://github.com/mstorsjo/llvm-mingw/releases/download/20261202/$llvm.tar.xz" a6e2251b0e80035795726afe6b8f5be7c095826ff28434188ce18c4b82f0802b
tar xf "$llvm.tar.xz" -C work
export PATH="$base/work/$llvm/bin:$PATH"
nasm -v | grep -E '^NASM version 2\.16\.01( |$)'
tar xf "$ff.tar.xz" -C work
tar xf nv-codec-headers.tar.gz -C work
make -C "work/nv-codec-headers-$nv" install PREFIX="$base/work/headers"
export PKG_CONFIG_LIBDIR="$base/work/headers/lib/pkgconfig" PKG_CONFIG_PATH=
cd "work/$ff"
./configure --prefix=/sdk --enable-cross-compile --arch=x86_64 --target-os=mingw32 \
    --cross-prefix=x86_64-w64-mingw32- --pkg-config=pkgconf \
    --extra-ldflags=-Wl,--no-insert-timestamp --enable-version3 --enable-shared --disable-static --disable-debug --disable-doc \
    --disable-autodetect --disable-programs --disable-avdevice --disable-avfilter --disable-swresample \
    --disable-pthreads --enable-w32threads --disable-everything \
    --enable-ffnvcodec --enable-nvdec --enable-d3d12va --enable-d3d11va \
    --enable-decoder=h264,hevc --enable-parser=h264,hevc \
    --enable-hwaccel=h264_nvdec,hevc_nvdec,h264_d3d12va,hevc_d3d12va,h264_d3d11va,hevc_d3d11va,h264_d3d11va2,hevc_d3d11va2 \
    --enable-bsf=h264_mp4toannexb,hevc_mp4toannexb \
    --enable-demuxer=mov,h264,hevc,mpegts,rtsp,rtp,sdp,flv \
    --enable-protocol=file,http,tcp,udp,rtp,rtmp
# 8.1 uses D3D11VA to offer the pixel format and D3D11VA2 for HW_DEVICE_CTX.
for codec in H264 HEVC; do
    for api in NVDEC D3D12VA D3D11VA D3D11VA2; do
        grep -qx "#define CONFIG_${codec}_${api}_HWACCEL 1" config_components.h
    done
done
grep -qx '#define FFMPEG_LICENSE "LGPL version 3 or later"' config.h
grep -qx '#define CONFIG_GPL 0' config.h
grep -qx '#define CONFIG_NONFREE 0' config.h
make -j"${JOBS:-8}" DESTDIR="$base/work" install
sdk=$base/work/sdk
cp "$sdk"/bin/*.lib "$sdk/lib/"
mkdir "$sdk/source" "$sdk/include/ffnvcodec"
cp "$base/work/headers/include/ffnvcodec/dynlink_cuda.h" "$sdk/include/ffnvcodec/"
cp COPYING.LGPLv3 COPYING.GPLv3 "$sdk/"
grep -E '^#define (FFMPEG_(CONFIGURATION|LICENSE)|HAVE_(X86ASM|W32THREADS|PTHREADS)|CONFIG_(GPL|LGPLV3|NONFREE|VERSION3|SHARED|STATIC|AUTODETECT|FFNVCODEC|CUDA|CUDA_SDK|CUDA_NVCC|NVENC|NVDEC|D3D11VA|D3D12VA)) ' config.h > "$sdk/configuration.txt"
grep -E '^#define CONFIG_.* 1$' config_components.h >> "$sdk/configuration.txt"
cd "$base"
cp "$ff.tar.xz" "$ff.tar.xz.asc" ffmpeg-devel.asc nv-codec-headers.tar.gz "$0" "$sdk/source/"
cd "$sdk"
find include -type f -print0 | sort -z | xargs -0 sha256sum > headers.sha256
sha256sum bin/*.dll lib/*.lib COPYING.* configuration.txt headers.sha256 source/* > SHA256SUMS
