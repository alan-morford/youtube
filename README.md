# YouTube for the HP TouchPad (webOS)

YouTube's TV app on the HP TouchPad and TouchPad Go (webOS 3.x / webOS CE).
It runs Google's prebuilt Cobalt Evergreen runtime (`libcobalt.so`, the
browser engine behind YouTube on TV) on top of a new Starboard platform layer
for webOS, following the approach of the PS Vita port
([YouTubeOnVita](https://github.com/WolffsRoom/YouTubeOnVita)).

## Features

- YouTube's TV interface, sign-in (QR code or yt.be/activate), playback up to
  480p (H.264 + AAC/Opus, software-decoded with FFmpeg), audio in sync;
  portrait videos (Shorts) too
- Fits the 4:3 screen: a crop that fills the height (left menu kept in view)
  or the whole 16:9 page (widescreen button); videos always letterboxed
- On-screen remote: touchpad with OK, Back, widescreen, previous / captions /
  play-pause / next; hides to a button
- Search: tap a search bar (on the search page, or on Home, Music, News and
  the other tabs) to open the webOS keyboard. Enter searches for what was
  typed; the keyboard hides on Back, a tap elsewhere, or when a video starts
- Touch: tap to click, swipe to move, two-finger tap for Back
- Carding the app pauses the video; opening the card resumes it
- The screen times out as usual, except while a video plays
- Sound plays on the media channel: it follows the media volume and the
  volume buttons, and keeps playing when webOS "Mute Sound" is on
- Live streams play; when YouTube offers a video only with DRM, the app
  explains why it can't play instead of leaving YouTube's generic error alone
- Update check: once per launch the app looks at this repository's releases;
  when a newer one has an .ipk it shows its "What's new" (scrollable), and
  "Update" hands the ipk to Preware to install (needs webOS CE's TLS 1.3
  curl, which CE ships)
- Self-contained ipk: bundles glibc 2.19, runs in the standard PDK jail; all
  personal data (sign-in, settings, cache) stays in the app's folder and is
  removed with the app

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

## Install

Install `com.youtube.touchpad_1.0.1.ipk` from the
[releases](https://github.com/alan-morford/youtube/releases) like any other
ipk (e.g. with Preware or another homebrew installer, or `novacom` +
`appinstaller/installNoVerify`). Later versions are offered by the app itself.

## Build

Linux/WSL, with the HP webOS SDK/PDK:

```sh
toolchain/setup.sh                       # cross GCC, sysroot (glibc 2.19), PDK
spikes/s3-evergreen-load/fetch-evergreen.sh   # Cobalt Evergreen 25.lts (arm-softfp)
spikes/s4-decode-bench/build-ffmpeg.sh   # static FFmpeg (h264/aac/opus, NEON)
source ~/webos-yt-work/env.sh
make -C app ipk                          # -> ~/webos-yt-work/out/com.youtube.touchpad_1.0.1.ipk
```

`tools/run-spike.sh install|launch|close|remove|log app` drives a device over
`novacom` (`DEVICE=<nduid>` when several are attached). Putting `debug=1` in
the app's `data/config.txt` turns on its log and test hooks;
`tools/measure-launch.sh` and `tools/measure-latency.sh` then time a launch
and the input-to-screen latency.

## Layout

- `app/` the app: Starboard layer (`src/`), build, icons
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
