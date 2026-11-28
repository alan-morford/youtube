#!/usr/bin/env bash
# Cross-build a minimal static FFmpeg for the TouchPad (Cortex-A8 class, NEON,
# softfp) against the glibc 2.19 sysroot: H.264 + AAC + Opus decoders, MP4/WebM
# demuxers. This is what Cobalt's starboard/shared/ffmpeg player would link.
set -euo pipefail
source "${WORK:-$HOME/webos-yt-work}/env.sh"
VER=6.1.2
SRC="$WORK/build/ffmpeg-$VER"
PREFIX="$WORK/build/ffmpeg-install"
mkdir -p "$WORK/downloads"
[ -s "$WORK/downloads/ffmpeg-$VER.tar.xz" ] || curl -fsSL -o "$WORK/downloads/ffmpeg-$VER.tar.xz" "https://ffmpeg.org/releases/ffmpeg-$VER.tar.xz"
[ -d "$SRC" ] || tar xJf "$WORK/downloads/ffmpeg-$VER.tar.xz" -C "$WORK/build"
cd "$SRC"
./configure \
  --prefix="$PREFIX" --enable-cross-compile --target-os=linux --arch=arm --cpu=cortex-a8 \
  --cross-prefix=arm-linux-gnueabi- --sysroot="$SYSROOT" \
  --extra-cflags="$ARCH_FLAGS -O3" --extra-ldflags="$ARCH_FLAGS" \
  --enable-neon --enable-pthreads --enable-static --disable-shared \
  --disable-programs --disable-doc --disable-network --disable-avdevice --disable-avfilter \
  --disable-swscale --disable-postproc --disable-debug --disable-everything \
  --enable-decoder=h264,aac,aac_fixed,opus,vp9 --enable-parser=h264,aac,opus,vp9 \
  --enable-demuxer=mov,matroska --enable-protocol=file --enable-swresample \
  > "$WORK/build/ffmpeg-configure.log"
make -j"$(nproc)" > "$WORK/build/ffmpeg-make.log" 2>&1
make install >> "$WORK/build/ffmpeg-make.log" 2>&1
echo "FFmpeg $VER installed to $PREFIX"
