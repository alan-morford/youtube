# YouTube for the HP TouchPad: status and to-do

*Updated 31 Dec 2026 · current release: v1.0.4*

## Working on the device
- **Runtime:** Google's Cobalt Evergreen 25.lts.60 (arm-softfp, Starboard 15),
  loaded by our own ELF loader. All 209 Starboard imports are implemented, and
  V8 runs with its JIT.
- **Video:** YouTube's TV app with sign-in (QR code or yt.be/activate) and
  playback up to 480p. H.264, AAC and Opus are decoded with FFmpeg on one
  thread, and audio goes out through SDL to PulseAudio's media sink
  (appinfo "audiopolicy": "media": media volume, unaffected by Mute Sound),
  used as the master clock. Shorts and live streams play too. A video YouTube
  offers only with DRM gets a plain-words notice (media.cc).
- **Screen:** widescreen (the whole 16:9 page, letterboxed) or crop (zoom 1.06
  with the left menu kept in view).
- **Rotation:** the app follows the device (PDL orientation sensor) in all four
  directions; the page, video, remote, popups and touches turn with it, and
  webOS's keyboard is turned too (PDL_SetOrientation, counted the other way
  round). YouTube's TV page is always 16:9 (laid out upright it draws a
  768x432 band), so upright, widescreen and video fit it to the width, and
  crop fills the height with the left menu in the corner (~40% of the page's
  width; the focused tile stays at the left). Verified on the TouchPad and the TouchPad Go. The screen times out as usual except while a
  video plays: webOS never dims a full-screen PDK app by default, so the app
  turns the timeout back on at its first frame and blocks it only while video
  frames move (released 10 s after they stop; window_gl.cc).
- **Input:**
  - An on-screen remote: touchpad with OK, Back, widescreen, previous /
    captions / play-pause / music mode / next. It hides to a button.
  - Touch: tap to click, swipe for D-pad steps (the first after 45 px, then
    every 90 px), two-finger tap for Back, long press for OK.
  - A Bluetooth keyboard works.
- **Music mode** (the remote's toggle right of play, remembered): a playing video
  keeps sounding when the power button turns the screen off (music.cc). The
  screen still doesn't time out by itself while a video plays. Carding still pauses. On the TouchPad,
  playback ran on through 3 minutes of dark screen (system log).
- **Search:** tapping a search bar (on the search page, or on Home, Music,
  News...) opens the webOS keyboard. Enter presses YouTube's SEARCH button.
- **Lifecycle:** carding pauses the video and reopening resumes it. Closing
  the app quits cleanly (cookies are saved).
  If Palm SDL's window setup never finishes (0.3.0 hung that way right after
  an update, while it read libcobalt.so at the same time), a 20 s watchdog
  exits the app, so the next launch works.
- **Updates:** a once-per-launch GitHub release check with a YouTube-styled
  popup; "Update" hands the ipk to Preware. Verified end to end on the
  TouchPad: the sign-in survives.
- **Packaging:** the ipk is self-contained. It bundles glibc 2.19 and runs in
  the stock PDK jail. All personal data lives in `<app>/data`: an install
  over the old version keeps it, and uninstalling removes it.
- **LuneOS and Lunacy** (tested on a Sony Xperia X and a 2013 Nexus 7): the
  same ipk runs there. Both get a 1366x768 picture and, on four or more cores,
  720p. LuneOS starts the app through its PDK runner with its own glibc
  (luneos/), and the window follows the card between LuneOS's bars. Neither
  tells an app that the screen went off, so music.cc asks for the display's
  state. The in-app update works on both, sign-in kept: LuneOS through Preware 2;
  Lunacy answers the request to Preware itself, but its installs replace the
  whole app folder, so the app sets the sign-in aside first and takes it back on
  the next start (lunacy.cc). Any other install over the old version in Lunacy
  signs you out. LuneOS removes an app whose version isn't three numbers: never
  release a 1.0.4.1.
- **Builds:** release builds log nothing. `debug=1` in `<app>/data/config.txt`
  turns on the log and the test hooks (see app/src/input.cc, window_gl.cc).

The hard-won device facts are in the comments in `app/src`, e.g. eglSwapInterval
crashing libeglsubdrv, SDL's second surface, the event pump on the GL thread,
Adreno shader quirks, and Cobalt's disk cache stalling on FAT.

## Measured (29 Nov 2026, `tools/measure-launch.sh`, `tools/measure-latency.sh`)
- **Launch:**
  - webOS hands over in 0.05 s.
  - Home is fully drawn after about 7–9 s, CPU-bound on YouTube's own
    JavaScript.
  - The first launch after an install or a reboot is about 2 s slower: a cold
    read of the 32 MB libcobalt.so from cryptofs.
- **Key → screen:** about 250–350 ms median. Nearly all of it is YouTube's
  JavaScript (about 0.3 s of CPU per key). Thread priority, the frame-rate cap
  and the idle frame interval made no measurable difference.

## To do / ideas
- [ ] **Hardware H.264 (OMX):** Qualcomm's `libOmxCore`/`libOmxVdec` load
      from the jail (spikes). Getting them to work would allow 720p and much
      less CPU at 480p. This is the biggest remaining upgrade, and it's untried.
- [ ] **480p on busy scenes** drops frames (software decode on one core).
- [ ] **Cold start:** lz4-compressing libcobalt.so would save about 0.8 s on
      the first launch after a reboot but cost about 0.2 s on every other
      launch. Not done.
- [ ] **Input latency** is bound by YouTube's JS. A remaining platform-side
      idea is pumping SDL input mid-frame instead of after each frame (saves
      about 35 ms on average); it's risky, because Palm SDL's pump must run on
      the GL thread.
- [ ] The TouchPad rebooted by itself once during early testing (27 Nov). It
      hasn't been seen since, and wasn't investigated.

## Won't fix
- **Guest mode / DRM:** for some videos YouTube sends signed-out sessions only
  Widevine/PlayReady streams; webOS has no DRM. They play when signed in.
- **YouTube's native-keyboard search page** exists only for Apple TV and
  Nintendo Switch. Cobalt gets the classic page, which never asks for a
  keyboard; getting the native page would mean posing as another device.
