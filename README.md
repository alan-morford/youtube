# YouTube for the HP TouchPad (webOS)

YouTube's TV app on the HP TouchPad and TouchPad Go (webOS 3.x / webOS CE).
It runs Google's prebuilt Cobalt Evergreen runtime (`libcobalt.so`, the
browser engine behind YouTube on TV) on top of a new Starboard platform layer
for webOS, following the approach of the PS Vita port
([YouTubeOnVita](https://github.com/WolffsRoom/YouTubeOnVita)).

## Features

- YouTube's TV interface, sign-in (QR code or yt.be/activate), playback up to
  480p (H.264 + AAC/Opus, software-decoded with FFmpeg), audio in sync
- Fits the 4:3 screen: a crop that fills the height (left menu kept in view)
  or the whole 16:9 page (widescreen button); videos always letterboxed
- On-screen remote: touchpad with OK, Back, widescreen, previous / captions /
  play-pause / next; hides to a button
- Keyboard button: jumps to search and opens the webOS keyboard
- Touch: tap to click, swipe to move, two-finger tap for Back
- Carding the app pauses the video; opening the card resumes it
- Self-contained ipk: bundles glibc 2.19, runs in the standard PDK jail; all
  personal data (sign-in, settings, cache) stays in the app's folder and is
  removed with the app

## Install

Install `com.youtube.touchpad_0.1.0.ipk` like any other ipk (e.g. with a
homebrew installer, or `novacom` + `appinstaller/installNoVerify`).

## Build

Linux/WSL, with the HP webOS SDK/PDK:

```sh
toolchain/setup.sh                       # cross GCC, sysroot (glibc 2.19), PDK
spikes/s3-evergreen-load/fetch-evergreen.sh   # Cobalt Evergreen 25.lts (arm-softfp)
spikes/s4-decode-bench/build-ffmpeg.sh   # static FFmpeg (h264/aac/opus, NEON)
source ~/webos-yt-work/env.sh
make -C app ipk                          # -> ~/webos-yt-work/out/com.youtube.touchpad_0.1.0.ipk
```

`tools/run-spike.sh install|launch|close|remove|log app` drives a device over
`novacom` (`DEVICE=<nduid>` when several are attached). Putting `debug=1` in
the app's `data/config.txt` turns on its log and test hooks.

## Layout

- `app/` the app: Starboard layer (`src/`), build, icons
- `docs/FEASIBILITY.md` the original feasibility study
- `spikes/` the on-device experiments it was based on
- `toolchain/`, `tools/` build and device scripts

## License

Apache License 2.0, see [LICENSE](LICENSE) and [NOTICE](NOTICE). The released
ipk bundles third-party software under its own licenses (Cobalt, FFmpeg
LGPL-2.1+, glibc LGPL-2.1+, fonts): see
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

YouTube is a trademark of Google LLC. This project is not affiliated with or
endorsed by Google or YouTube.
