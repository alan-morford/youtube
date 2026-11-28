#!/usr/bin/env bash
# Builds a cross-compilation sysroot for HP TouchPad (webOS 3.0.5 / CE) native
# code that runs against nizovn's glibc 2.19 (com.nizovn.glibc), plus the PDK
# device libraries (SDL 1.2, PDL, GLESv2) and EGL.
#
# Compiler: the host's arm-linux-gnueabi-gcc (Ubuntu: apt install
# gcc-arm-linux-gnueabi g++-arm-linux-gnueabi). Linaro's own download site is
# gone, so we assemble the glibc 2.19 sysroot ourselves:
#   * runtime libs + crt files  <- com.nizovn.glibc ipk (exactly what runs on device)
#   * glibc 2.19 headers        <- Debian jessie libc6-dev (armel)
#   * kernel headers            <- Debian jessie linux-libc-dev (armel)
#   * PDK headers/libs          <- webOSArchive/webos-sdk-redux pdk/
#   * EGL headers + libEGL.so   <- nizovn/qt5-qpa-webos-plugin files/device
#
# Everything lands in $WORK (default ~/webos-yt-work), outside OneDrive.
set -euo pipefail

WORK="${WORK:-$HOME/webos-yt-work}"
DL="$WORK/downloads"
SYSROOT="$WORK/sysroot"
PDK="$WORK/pdk"
mkdir -p "$DL" "$SYSROOT" "$PDK"

fetch() { # url dest
  [ -s "$2" ] || { echo "fetch $1"; curl -fsSL -o "$2.part" "$1"; mv "$2.part" "$2"; }
}

DEB=http://archive.debian.org/debian/pool/main
QUPZILLA=https://raw.githubusercontent.com/codepoet80/qupzilla-webos/HEAD/related-packages
fetch "$DEB/g/glibc/libc6-dev_2.19-18+deb8u10_armel.deb" "$DL/libc6-dev_2.19_armel.deb"
fetch "$DEB/l/linux/linux-libc-dev_3.16.56-1+deb8u1_armel.deb" "$DL/linux-libc-dev_3.16_armel.deb"
fetch "$QUPZILLA/com.nizovn.glibc_4.8-2015.06-0_armv7.ipk" "$DL/com.nizovn.glibc.ipk"

extract_deb() { # deb outdir
  local tmp; tmp=$(mktemp -d)
  (cd "$tmp" && ar x "$1" && tar xf data.tar.* -C "$2")
  rm -rf "$tmp"
}

if [ ! -f "$SYSROOT/.done" ]; then
  rm -rf "$SYSROOT"; mkdir -p "$SYSROOT"
  extract_deb "$DL/libc6-dev_2.19_armel.deb" "$SYSROOT"
  extract_deb "$DL/linux-libc-dev_3.16_armel.deb" "$SYSROOT"
  # Debian puts arch headers in usr/include/arm-linux-gnueabi; flatten them so
  # the cross gcc (which does not know Debian multiarch in a --sysroot) finds them.
  cp -a "$SYSROOT/usr/include/arm-linux-gnueabi/." "$SYSROOT/usr/include/"
  rm -rf "$SYSROOT/usr/lib/arm-linux-gnueabi"   # Debian's armv4t libs: replaced below

  tmp=$(mktemp -d)
  (cd "$tmp" && ar x "$DL/com.nizovn.glibc.ipk" && tar xzf data.tar.gz)
  G="$tmp/usr/palm/applications/com.nizovn.glibc/lib"
  mkdir -p "$SYSROOT/usr/lib" "$SYSROOT/lib"
  # glibc runtime + crt files + libc_nonshared.a, exactly as shipped to the device
  cp -a "$G"/*.so* "$G"/*.o "$G"/*.a "$SYSROOT/usr/lib/" 2>/dev/null || true
  rm -f "$SYSROOT/usr/lib/"libstdc++* "$SYSROOT/usr/lib/"libgcc* "$SYSROOT/usr/lib/"crtbegin* "$SYSROOT/usr/lib/"crtend*
  # libc.so / libpthread.so are linker scripts with absolute paths; make them sysroot-relative
  for s in libc.so libpthread.so; do
    if file "$SYSROOT/usr/lib/$s" | grep -q text; then
      sed -i -E 's#/[^ ]*/(lib[a-z_]+\.so\.[0-9]+|libc_nonshared\.a|libpthread_nonshared\.a|ld-linux\.so\.3)#\1#g' "$SYSROOT/usr/lib/$s"
    fi
  done
  rm -rf "$tmp"
  ln -sf ld-2.19-2014.08-1-git.so "$SYSROOT/usr/lib/ld-linux.so.3"
  touch "$SYSROOT/.done"
fi

# C++ cross compiler: Ubuntu's g++-11-arm-linux-gnueabi unpacked into a private
# prefix (no root). Its prefix must NOT expose Ubuntu's glibc 2.35, or the linker
# silently binds GLIBC_2.34 symbols; we keep only libstdc++/libgcc there.
CROSS_ROOT="$WORK/cross/root"
if [ ! -f "$WORK/cross/.done" ]; then
  command -v arm-linux-gnueabi-gcc-11 >/dev/null || {
    echo "need: sudo apt install gcc-arm-linux-gnueabi"; exit 1; }
  mkdir -p "$WORK/cross/debs"
  (cd "$WORK/cross/debs" && apt-get download g++-11-arm-linux-gnueabi libstdc++-11-dev-armel-cross)
  for d in "$WORK"/cross/debs/*.deb; do dpkg-deb -x "$d" "$CROSS_ROOT"; done
  R="$CROSS_ROOT/usr"
  mkdir -p "$R/lib/gcc-cross/arm-linux-gnueabi/11" "$R/arm-linux-gnueabi" "$R/bin"
  cp -asn /usr/lib/gcc-cross/arm-linux-gnueabi/11/. "$R/lib/gcc-cross/arm-linux-gnueabi/11/"
  cp -asn /usr/arm-linux-gnueabi/. "$R/arm-linux-gnueabi/"
  (cd "$R/arm-linux-gnueabi/lib" && find . -maxdepth 1 \( -type l -o -type f \) \
      ! -name 'libstdc++*' ! -name 'libsupc++*' ! -name 'libatomic*' ! -name 'libgcc_s*' -delete)
  (cd "$R/arm-linux-gnueabi/include" && find . -mindepth 1 -maxdepth 1 ! -name 'c++' -exec rm -rf {} +)
  cp --remove-destination /usr/bin/arm-linux-gnueabi-gcc-11 "$R/bin/arm-linux-gnueabi-gcc"
  ln -sf arm-linux-gnueabi-g++-11 "$R/bin/arm-linux-gnueabi-g++"
  for t in as ld ld.bfd ar ranlib strip objdump readelf nm objcopy; do
    ln -sf "/usr/bin/arm-linux-gnueabi-$t" "$R/bin/arm-linux-gnueabi-$t"
  done
  # libstdc++ headers were configured for glibc 2.35; these pthread_*_clock* APIs
  # do not exist in glibc 2.19.
  CFG="$R/arm-linux-gnueabi/include/c++/11/arm-linux-gnueabi/bits/c++config.h"
  sed -i -E 's@^#define (_GLIBCXX_USE_PTHREAD_(COND_CLOCKWAIT|MUTEX_CLOCKLOCK|RWLOCK_CLOCKLOCK)) 1@/* glibc 2.19: \1 disabled */@' "$CFG"
  touch "$WORK/cross/.done"
fi

# qemu-arm for host-side smoke tests against the real device glibc
if [ ! -x "$WORK/qemu/root/usr/bin/qemu-arm-static" ]; then
  mkdir -p "$WORK/qemu" && (cd "$WORK/qemu" && apt-get download qemu-user-static && dpkg-deb -x qemu-user-static_*.deb root)
fi

# PDK (headers + device libs) from webos-sdk-redux, sparse checkout of pdk/
if [ ! -d "$PDK/repo/pdk" ]; then
  git clone --depth 1 --filter=blob:none --sparse https://github.com/webosarchive/webos-sdk-redux "$PDK/repo"
  git -C "$PDK/repo" sparse-checkout set pdk
fi
ln -sfn "$PDK/repo/pdk/include" "$PDK/include"
ln -sfn "$PDK/repo/pdk/device/lib" "$PDK/lib"

# EGL headers + device libEGL.so (not in the PDK) from nizovn's QPA plugin repo
if [ ! -f "$PDK/egl/lib/libEGL.so" ]; then
  mkdir -p "$PDK/egl/include/EGL" "$PDK/egl/include/KHR" "$PDK/egl/lib"
  R=https://raw.githubusercontent.com/nizovn/qt5-qpa-webos-plugin/HEAD/files/device
  for h in EGL/egl.h EGL/eglext.h EGL/eglplatform.h KHR/khrplatform.h; do
    fetch "$R/include/$h" "$PDK/egl/include/$h"
  done
  fetch "$R/lib/libEGL.so" "$PDK/egl/lib/libEGL.so"
fi

# Link-only dir with just the PDK's platform libs. The PDK lib dir also holds
# glibc 2.5 (libc.so.6, libpthread...), which must never shadow the 2.19 sysroot.
mkdir -p "$PDK/linklib"
for l in libSDL-1.2.so libSDL.so libpdl.so libGLESv2.so libGLES_CM.so; do
  ln -sfn "$PDK/repo/pdk/device/lib/$l" "$PDK/linklib/$l"
done
ln -sfn "$PDK/egl/lib/libEGL.so" "$PDK/linklib/libEGL.so"

cat > "$WORK/env.sh" <<EOF
# source this: cross-compile settings for TouchPad + nizovn glibc 2.19
export WORK="$WORK"
export SYSROOT="$SYSROOT"
export PDK="$PDK"
export CROSS=arm-linux-gnueabi-
export PATH="$CROSS_ROOT/usr/bin:\$PATH"
export NIZOVN_GLIBC=/media/cryptofs/apps/usr/palm/applications/com.nizovn.glibc/lib
export ARCH_FLAGS="-march=armv7-a -mtune=cortex-a8 -mfpu=neon -mfloat-abi=softfp -fno-short-enums -marm"
# run an ARM binary on the host against the device's glibc 2.19
export QEMU="$WORK/qemu/root/usr/bin/qemu-arm-static -cpu cortex-a8 $SYSROOT/usr/lib/ld-linux.so.3 --library-path $SYSROOT/usr/lib"
EOF
echo "OK. source $WORK/env.sh"
