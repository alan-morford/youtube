# YouTube for the HP TouchPad (webOS)

YouTube's TV app on the HP TouchPad and TouchPad Go (webOS 3.x / webOS CE).
It also runs on [LuneOS](https://www.webos-ports.org) and in Lunacy (webOS on
Android).
It runs Google's prebuilt Cobalt Evergreen runtime (`libcobalt.so`, the
browser engine behind YouTube on TV) on top of a new Starboard platform layer
for webOS, following the approach of the PS Vita port
([YouTubeOnVita](https://github.com/WolffsRoom/YouTubeOnVita)).

## Screenshots

| On-screen remote, music mode on | Video playback | Search |
|---|---|---|
| ![The on-screen remote over a playing video](docs/screenshots/remote.png) | ![A video playing full screen, letterboxed](docs/screenshots/video.png) | ![The search page in widescreen](docs/screenshots/search.png) |

The remote picture is the app's own drawing code run on a PC over a frame
captured on the TouchPad; the other two are captures. The video is *Big Buck
Bunny*, © Blender Foundation, CC BY 3.0.

## Features

**Watching**
- YouTube's full TV interface, with all its tabs
- Sign in with a QR code or at yt.be/activate, or watch as a guest
- Video up to 480p (H.264 with AAC or Opus, software-decoded with FFmpeg),
  audio in sync. Up to 720p on LuneOS and in Lunacy, on four or more cores
- Shorts and other portrait videos, and live streams
- Captions, from the remote's CC button
- A clear message when YouTube offers a video only with DRM

**Screen**
- Two fits for the 4:3 screen: crop (fills the height, left menu kept in view)
  or widescreen (the whole 16:9 page). Videos are always shown whole
- Rotates with the device, in portrait and landscape
- On LuneOS and in Lunacy the picture is always widescreen
- The screen times out as usual, but never while a video plays

**On-screen remote**
- Touchpad with arrows and OK (hold an arrow to repeat), Back, and the
  widescreen / crop switch
- Previous video, captions, play/pause, music mode, next video
- Hides to a small button in the corner. The app remembers whether it was
  open, the screen fit and music mode

**Music mode**
- Highlight the note button, then turn the screen off with the power button:
  the video's sound keeps playing

**Touch and keyboard**
- Tap to click, swipe to move, long press for OK, two-finger tap for Back
- Tap a search bar to open the webOS keyboard; Enter searches. It hides on
  Back, on a tap elsewhere, or when a video starts
- Bluetooth keyboards work

**Sound and multitasking**
- Sound follows the media volume and the volume buttons, and keeps playing
  when webOS "Mute Sound" is on
- Minimizing the app to a card pauses the video; opening the card resumes it

**Updates, install and privacy**
- Checks this repository for a new release once per launch, shows what's new,
  and installs it, keeping your sign-in: through Preware on webOS (needs the
  TLS 1.3 curl that webOS CE ships), Preware 2 on LuneOS, and Lunacy itself in
  Lunacy
- Self-contained ipk: it bundles glibc 2.19 and runs in the standard PDK jail,
  with no other packages needed
- Your sign-in, settings and cache stay in the app's folder and are removed
  when you uninstall it

See [CHANGELOG.md](CHANGELOG.md) for what changed in each version.

## Known limitations

- **Watch as guest:** most videos play normally as a guest. Now and then
  YouTube offers a guest a video only DRM-encrypted (Widevine / PlayReady),
  and webOS has no DRM: YouTube then shows "Something went wrong. This video
  format is not supported", and the app explains why next to it. Signing in
  (QR code or yt.be/activate) usually gets a version that plays; trying the
  video again later can work too.
- No DRM at all, so rentals and purchased films don't play, signed in or not.
- 480p uses a lot of CPU and can drop frames on busy scenes.
- Sign-in and settings live inside the app's folder: uninstalling signs you
  out. Installing a new version over the old one keeps them.
- LuneOS keeps apps like this one upright: hold the phone sideways to watch, and
  swipe from its short bottom edge (the gesture area) to minimize the app.
- In Lunacy, update from inside the app: installing a new version over the old
  one any other way signs you out.

## Install

Install the ipk from the latest
[release](https://github.com/alan-morford/youtube/releases/latest) like any other
ipk (e.g. with Preware or another homebrew installer, or `novacom` +
`appinstaller/installNoVerify`). Later versions are offered by the app itself.

## Build

Linux/WSL, with the HP webOS SDK/PDK:

```sh
toolchain/setup.sh                       # cross GCC, sysroot (glibc 2.19), PDK
spikes/s3-evergreen-load/fetch-evergreen.sh   # Cobalt Evergreen 25.lts (arm-softfp)
spikes/s4-decode-bench/build-ffmpeg.sh   # static FFmpeg (h264/aac/opus, NEON)
source ~/webos-yt-work/env.sh
make -C app ipk                          # -> ~/webos-yt-work/out/com.youtube.touchpad_1.0.4.ipk
```

`tools/run-spike.sh install|launch|close|remove|log app` drives a device over
`novacom` (`DEVICE=<nduid>` when several are attached). Putting `debug=1` in
the app's `data/config.txt` turns on its log and test hooks;
`tools/measure-launch.sh` and `tools/measure-latency.sh` then time a launch
and the input-to-screen latency.

## Layout

- `app/` the app: Starboard layer (`src/`), LuneOS starter (`luneos/`), build, icons
- `docs/FEASIBILITY.md` the original feasibility study, with its outcome
- `app/TODO.md` current status, measurements and ideas
- `spikes/` the on-device experiments it was based on
- `toolchain/`, `tools/` build and device scripts

## License

Apache License 2.0, see [LICENSE](LICENSE) and [NOTICE](NOTICE). The released
ipk bundles third-party software under its own licenses (Cobalt, FFmpeg
LGPL-2.1+, glibc LGPL-2.1+, fonts): see
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

YouTube is a trademark of Google LLC. This project is not affiliated with or
endorsed by Google or YouTube.
