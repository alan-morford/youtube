# Guest mode playback: hand-off

Status as of 2026-11-29. For the porter and for a Linux build VM picking this up.

## TL;DR

- **Guest mode does not get DRM-only streams.** On a real TouchPad (webOS CE
  3.2.0, app 0.3.1 release ipk), 8 of 8 videos played as a guest, including
  major-label music videos and a studio trailer, plus the ads before them:
  13 players created, all plain H.264 + Opus, `drm=(nil)`; **0**
  `SbDrmCreateSystem` calls, 0 refusals, 0 player errors.
- The README's "Watch as guest" limitation ("YouTube serves signed-out
  sessions only DRM-encrypted streams") is not supported by evidence and should
  be rewritten once the remaining failures are explained.
- **Not yet reproduced:** the specific videos the porter sees failing with
  "Something went wrong. This video format is not supported." We need their
  video IDs. The tooling below gives a verdict for each one in about a minute.
- **Top suspect (unconfirmed):** `SbMediaCanPlayMimeAndKeySystem` answers "yes"
  to Cobalt's deliberately invalid probe `experimental=invalid` and to
  `tunnelmode=true` (this player has no tunnel mode). A platform that says yes
  to everything can be offered formats it can't play. Proposed patch below.

## Update 2026-11-30: reproduced, explained, and a message for it

Second test session, on another TouchPad and network, with the app's own
accounts already signed in on the device (debug build of 0.3.1).

- **Reproduced once** out of ~60 guest playbacks (incl. 9 right after a switch from a signed-in account): "Me at the zoo"
  (`jNQXAC9IVRw`), the first video right after switching from a signed-in
  account to "Watch as guest", showed "This video format is not supported".
  The same video played as a guest on every later try (also right after the
  same switch).
- **What happened, from the log:** YouTube asked whether the video's *own*
  H.264 could play with each key system:

  ```
  media: can play 'video/mp4; codecs="avc1.4D400C"; width=320; height=240; framerate=15' key_system=''? yes
  media: can play 'video/mp4; codecs="avc1.4D400C"' key_system='com.widevine.alpha'? no
  media: can play 'video/mp4; codecs="avc1.4D400B"' key_system='com.widevine.alpha'? no
  media: can play 'video/mp4; codecs="avc1.4D400C"' key_system='com.youtube.playready'? no
  ...                                              key_system='com.microsoft.playready'? no
  media: can play 'video/mp4; codecs="avc1.42001E, mp4a.40.2"' key_system=''? yes
  ```

  and then created no player at all. That is the DRM-only case: the formats
  YouTube had for this session were encrypted, our "no" (no CDM) ended it
  before `SbDrmCreateSystem`, which is why the first session's log could show
  0 DRM calls while the README's explanation was still right. An older log
  (2026-11-28) shows the same sequence. In every playback that worked, YouTube
  never asked H.264 with a key system (its start-up probes are VP9 only), so
  the sequence is a clean signal.
- **So:** guest mode works for nearly everything; YouTube occasionally (and
  not per video) serves a guest only encrypted formats. Not something the app
  can or should get around (ground rules below).
- **Probe answers (idea 2) were not the cause:** the failing session never got
  as far as using a format.

What changed in the app (released in 1.0.0):

- `media.cc`: H.264 asked with a key system, then no player within 7 s and
  no video playing (or a player created with DRM) -> a notice, drawn in the update popup's style left
  of YouTube's error panel: "This video can't play on the TouchPad. YouTube
  offered this video only with copy protection (DRM), and the TouchPad has
  none. Watching as a guest? Sign in: ..." OK, Back or Enter closes it.
  Debug builds log every key-system query (others stay once per launch).
- `input.cc`: inject commands `touch X Y` (a real finger tap, through the
  popup), `notice` (shows the notice) and `drmask` (asks the H.264-with-key-
  system question, as YouTube does), and scripted keys respect the popup.
  Checked on the device with `drmask`: the notice appears ~7 s after the
  question on an idle screen; not when a player starts within that time; not
  while a video plays. OK (tap), Back and Enter close it.
- `tools/guest-verdict.sh`: new `DRM ONLY` verdict from that sequence; the
  `DRM` one also counts players created with DRM, punch-out has its own
  verdict, and a refused player is no longer reported as played.
- `tools/guest-run.sh`: under WSL it uses Windows' novacom.exe.
- `tools/guest-run.sh`: DOWN x3 then RETURN on the picker (see below).
- Also tried as a guest: live streams (three channels live at the time) play;
  ended streams show YouTube's own "This live stream recording is not
  available"; a 4K60 upload plays at 480p. The Movies tab here only has
  buy/rent titles, so no free (always-DRM) movie was available to try.
- **Careful on a device with accounts:** the picker then focuses the first
  account, and DOWN lands on its gear; RETURN there opens "Use account /
  Remove account". From the avatar it is DOWN, DOWN to "Watch as guest";
  further DOWNs stay there, hence DOWN x3 in `guest-run.sh`. After an error
  screen a link can bring up a side panel listing the accounts instead (one
  focused, "Add account" below, no guest button): check before RETURN.

## Ground rules (agreed with the project owner)

- Guest playback is designed into YouTube's TV app; making it work here is
  fixing a bug, not circumventing anything.
- Acceptable not to play: restricted content as a guest (age-gated etc.), and
  DRM content we have no CDM for, signed in or not.
- Not part of the plan: obtaining Widevine/PlayReady keys or CDMs, posing as a
  certified device (other brand/model or certification secret), pulling stream
  URLs through another client's API, faking attestation tokens, or signing
  guests into a shared Google account. The app reports itself honestly
  (`app/src/platform.h:32`, HP TouchPad, no certification scope:
  `app/src/core.cc:547`); keep it that way.

## What was run

Device: HP TouchPad, webOS CE 3.2.0 (Nova-HP-Topaz build 86), on USB to a Mac
(`/usr/local/bin/novacom`). App: release `com.youtube.touchpad_0.3.1.ipk` from
`alan-morford/youtube`, installed fresh (no sign-in), `debug=1` in
`data/config.txt`. Format cap: default `max_video_height=480`.

Driving the app without a person:
1. `link https://www.youtube.com/tv?v=ID` (inject command) reloads YouTube onto
   its **account picker**, not straight into the video.
2. On the picker, taps do nothing (`tap 512 601` on "Watch as guest" was
   ignored); keys work: `key DOWN` then `key RETURN` picks "Watch as guest".
3. YouTube then plays any ads, then the linked video.
4. Writing `inject.txt` directly with `novacom put` races the app's
   once-a-second poll: it read an empty file ("inject: 0 commands") and
   deleted it. Write to `/tmp` on the device and `mv` it into place.

All of that is wrapped in `tools/guest-run.sh`. It refuses to start if the
app isn't running (the inject file would never be read), and stops waiting if
the app exits mid-run. `debug=1` must be in `config.txt` **before** launch: the
app only polls for `inject.txt` in debug mode. Verified end to end on the
device after these fixes (`jNQXAC9IVRw`: played, verdict PLAYED).

## Results (guest, 480p cap)

| Video | ID | Outcome |
|---|---|---|
| Rick Astley, Never Gonna Give You Up | `dQw4w9WgXcQ` | plays, avc1.4D401E 854x480, after 2 ads |
| Luis Fonsi, Despacito (VEVO) | `kJQP7kiw5Fk` | plays, 854x480 |
| Me at the zoo | `jNQXAC9IVRw` | plays, avc1.4D400C 320x240 |
| PSY, Gangnam Style | `9bZkp7q19f0` | plays, avc1.4D401F 854x480 |
| Big Buck Bunny | `aqz-KE-bpKQ` | plays, 854x480 |
| Ed Sheeran, Shape of You | `JGwWNGJdvx8` | plays, 854x480 |
| Marvel trailer | `TcMBFSGVi1c` | plays, after a portrait 480x854 ad |
| OneRepublic, Counting Stars | `hT_nvWreIhg` | plays, after an ad |

Audio was Opus 48 kHz stereo throughout. One example of decode load from the
log: 511 frames decoded, 117 dropped, over a 21-second ad at 480p.

The full log (CDN hostnames and IPs redacted) is in
`docs/guest-mode-logs/2026-11-29-guest-session.log`. Useful lines:

```
player: create video=1 (video/mp4; codecs="avc1.4D401E" 854x480) audio=4 (audio/webm; codecs="opus" 48000 Hz 2 ch) mode=0 drm=(nil)
media: can play 'video/mp4; codecs="avc1.4d401e"; experimental=invalid' key_system=''? yes   <- should be no
media: can play 'video/mp4; codecs="avc1.4d401e"; tunnelmode=true' key_system=''? yes        <- should be no
media: can play 'video/webm; codecs="vp9"' key_system='com.widevine.alpha'? no               <- capability probe only, normal
```

Note: YouTube probes Widevine/PlayReady key systems on every session. A
`key_system='com.widevine.alpha'` line alone means nothing; DRM is only in use
if `SbDrmCreateSystem(...)` or `player: refused: needs DRM` appears.

## How to reproduce a failing video

```sh
# once: install the app and turn on debug (guest-run.sh also adds debug=1)
tools/run-spike.sh install app          # set NOVACOM=/usr/local/bin/novacom on a Mac
tools/run-spike.sh launch app
# then, with the app on screen:
DEVICE=<nduid> tools/guest-run.sh <VIDEO_ID> [<VIDEO_ID>...]     # WAIT=55 s per video
tools/run-spike.sh log app              # -> app/logs/log.txt
tools/guest-verdict.sh app/logs/log.txt
```

`guest-verdict.sh` prints one of:
- **PLAYED**: no DRM, player(s) created, no player errors. (A long list of
  refused formats is normal here: YouTube asks about AV1, VP9 and 720p+ for
  every video, and also sends invalid probes like `width=99999`, which we
  correctly refuse.)
- **DRM**: YouTube really set up encrypted playback for this session.
  Acceptable outcome; show a clear "sign in to watch" message (idea 3 below).
- **FORMAT LIMITS**: no DRM; every plain format offered was refused by our
  limits (it lists them). Fixable: widen `SbMediaCanPlayMimeAndKeySystem`.
- **Inconclusive**: no DRM and a player was created; failure came later. It
  prints the last `player: error` lines.

Caveat: format queries are logged **once per distinct string per launch**
(`app/src/media.cc:58`). For a clean FORMAT LIMITS verdict, close and relaunch
the app before testing the failing video
(`tools/run-spike.sh close app && tools/run-spike.sh launch app`).

Compare the same video signed in vs guest if it still fails: the difference in
`media: can play` lines shows what the guest session was offered.

## Ideas to work, in order

1. **Get the failing IDs and run them.** Everything else is guessing until a
   failing video is in a log.
2. **Answer Cobalt's probes honestly** (`app/src/media.cc:34`). Proposed change,
   not yet built or tested:

   ```cpp
   // Cobalt appends attributes to check the platform parses them: unknown
   // values must be refused, or YouTube may offer formats we can't play.
   static bool AttrOk(const char* mime) {
     if (strstr(mime, "experimental=") && !strstr(mime, "experimental=allowed")) return false;
     if (strstr(mime, "tunnelmode=true")) return false;          // no tunnel mode here
     return true;
   }
   ...
   if (h264 && AttrOk(mime) && hi <= max_w && ... ) r = kSbMediaSupportTypeProbably;
   ```

   Check Cobalt 25.lts `starboard/shared/starboard/media/mime_type.cc` /
   `media_util.cc` for the full list of attributes the reference platforms
   validate (e.g. `bitrate=`, `channels=` ranges) and mirror them. Re-run the
   8-video table above afterwards to make sure nothing regressed.
3. **If a failure turns out to be real DRM:** detect it (`SbDrmCreateSystem`
   refused, or `player: refused: needs DRM`) and show "This video needs sign-in
   on this device" with the QR/yt.be/activate sign-in, instead of YouTube's
   generic error.
4. **If a failure is format limits:** e.g. a video whose only H.264 is 480p60
   or 720p+. Options: accept 480p60 and drop frames (today only <=360p may be
   60 fps, `media.cc:50`), or raise `max_video_height` per video when nothing
   smaller is offered. Measure CPU on device; in this session 480p already
   dropped 117 of 511 frames (~23%) during one ad.
5. **Update the README** "Known limitations" once 1-4 are settled: guest mode
   plays normally; only DRM-protected titles (rentals, purchases, and anything
   YouTube encrypts for this session) don't play.

## Files

- `tools/guest-run.sh`: drives guest playback of given video IDs (new).
- `tools/guest-verdict.sh`: reads a log, prints DRM / FORMAT LIMITS /
  inconclusive (new).
- `docs/guest-mode-logs/2026-11-29-guest-session.log`: the session above.
- `app/src/media.cc`: capability answers and the (refusing) DRM stubs.
- `app/src/player.cc:480-505`: where a player is refused for DRM or punch-out.
- `app/src/input.cc:470`: inject command reference (`link`, `key`, `grab`, ...).

## Build note

The Mac used for this session has no build tree (`~/webos-yt-work`); the test
used the published 0.3.1 ipk. Code changes (idea 2 onward) need the Linux/WSL
toolchain: `toolchain/setup.sh`, the two fetch/build scripts and
`make -C app ipk`, per the README.
