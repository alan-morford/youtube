# Third-party notices

The source code in this repository is licensed under the Apache License 2.0
(see `LICENSE`). The released ipk also contains the third-party software
below, each under its own license. Their license texts ship inside the ipk,
in the app's `licenses/` folder (and `fonts/LICENSES.txt`).

## Cobalt Evergreen (`lib/libcobalt.so`, `content/`)

Google's prebuilt Cobalt runtime, release 25.lts.60 / Evergreen 5.60.2
(`cobalt_evergreen_5.60.2_arm-softfp_sbversion-15_release.crx`), redistributed
unmodified. Copyright The Cobalt Authors; BSD-3-Clause and Apache-2.0, with
third-party components (V8, Skia, BoringSSL, ICU, and others) under their own
licenses. Source and full notices: https://github.com/youtube/cobalt

The app implements Cobalt's Starboard platform interface (Apache-2.0,
Copyright The Cobalt Authors); its headers are used at build time and are not
part of this repository.

## FFmpeg 6.1.2 (statically linked into `vitayt`)

libavcodec, libavutil and libswresample, built as LGPL version 2.1 or later
(no GPL or non-free parts), with only the H.264, AAC, Opus and VP9 decoders.
Copyright the FFmpeg developers. Source: https://ffmpeg.org/releases/ffmpeg-6.1.2.tar.xz.
The exact configuration is in `spikes/s4-decode-bench/build-ffmpeg.sh`; this
repository's source and Makefile let you relink the app against a modified
FFmpeg, as the LGPL requires.

## GNU C Library 2.19 (`glibc/`)

Linaro eglibc 2.19-2014.08 shared libraries, unmodified, as packaged for
webOS by nizovn (`com.nizovn.glibc` 4.8-2015.06). LGPL version 2.1 or later.
Copyright the Free Software Foundation and contributors. Source:
https://www.gnu.org/software/libc/ (glibc 2.19) and Linaro's eglibc 2.19
branch; `toolchain/setup.sh` shows where the binaries come from.

## GCC runtime (libstdc++, libgcc; statically linked)

GPL-3.0 with the GCC Runtime Library Exception, which permits this use.
Copyright the Free Software Foundation.

## Fonts (`fonts/`)

Cobalt's font set: Roboto (Apache-2.0), Noto fonts (SIL Open Font License
1.1), Droid Sans Fallback (Apache-2.0). Details in `fonts/LICENSES.txt`.

## Trademarks

YouTube is a trademark of Google LLC. This project is not affiliated with or
endorsed by Google or YouTube.
