#!/usr/bin/env bash
# Fetches the two things S3 needs from Google's public youtube/cobalt repo:
#  1. the prebuilt Evergreen runtime for armv7 softfp / Starboard 15
#     (cobalt_evergreen_5.60.2_arm-softfp_sbversion-15_release.crx, 25.lts.60)
#  2. the matching Starboard 15 public headers (sparse checkout of starboard/)
# Neither is committed to this repo.
set -euo pipefail
WORK="${WORK:-$HOME/webos-yt-work}"
TAG=25.lts.60
CRX=cobalt_evergreen_5.60.2_arm-softfp_sbversion-15_release.crx
SHA256=fed3eaed05b111eb63a119653fb928267522e9783af1cb7f53091ab4f4c9a533
D="$WORK/downloads/evergreen"
mkdir -p "$D"
if [ ! -s "$D/$CRX" ]; then
  curl -fsSL -o "$D/$CRX.part" "https://github.com/youtube/cobalt/releases/download/$TAG/$CRX"
  mv "$D/$CRX.part" "$D/$CRX"
fi
echo "$SHA256  $D/$CRX" | sha256sum -c -
if [ ! -f "$D/x/lib/libcobalt.so" ]; then
  mkdir -p "$D/x"
  # a .crx is a zip with a signed header in front; unzip skips the header
  (cd "$D/x" && unzip -o -q "../$CRX" || [ -f lib/libcobalt.so ])
fi

S="$WORK/downloads/cobalt-sb"
if [ ! -f "$S/starboard/event.h" ]; then
  git clone -q --depth 1 --branch "$TAG" --filter=blob:none --sparse https://github.com/youtube/cobalt "$S"
  git -C "$S" sparse-checkout set --no-cone '/starboard/*.h' '/starboard/evergreen/arm/softfp/*' \
    '/starboard/sabi/arm/softfp/*' '/starboard/elf_loader/*' '/starboard/loader_app/*'
fi
echo "Evergreen: $D/x   Starboard headers: $S"
