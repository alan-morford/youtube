# YouTubeOnVita → HP TouchPad (legacy webOS): feasibility

*27 Nov 2026 · target: HP TouchPad "topaz", webOS CE 3.2.0 (system glibc 2.8) · status: all five spikes run on the device*

> **Outcome (updated 29 Nov 2026):** the port was built. YouTube for the HP
> TouchPad is published at github.com/alan-morford/youtube (pre-releases
> v0.1.0 on 28 Nov, v0.2.0, and v0.3.0 on 29 Nov). The study below is kept as
> written on 27 Nov; notes marked **Outcome** say where things turned out
> differently. The app's current status is in `app/TODO.md`.
>
> - **What worked:** the predicted architecture works on the device: our ELF
>   loader + Google's Evergreen binary + a new Starboard layer over Palm
>   SDL/GLES2, FFmpeg and SDL audio.
> - **Video:** software decode reaches **480p** (the default), not the 360p
>   planned below. It drops frames on busy scenes; OMX hardware decode was
>   never tried.
> - **JIT:** V8 runs with its **JIT** (the TouchPad allows RWX memory), not
>   jitless.
> - **glibc:** 2.19 is **bundled in the ipk** (`<app>/glibc`, via
>   `PT_INTERP` + `DT_RPATH`). The app runs in the stock PDK jail with no
>   nizovn package and no `qt5sdk` key.
> - **Data:** Cobalt's cache and storage live in the app's own folder
>   (`<app>/data` on cryptofs), not `/media/internal`, so uninstalling removes
>   them and an update keeps the sign-in.
> - **Bundling:** the ipk **bundles** Google's `libcobalt.so` (with notices in
>   THIRD_PARTY_NOTICES.md) instead of downloading it on first run, as risk 8
>   suggested.
> - **Timing:** phases 1–4 took about two days, not the 6–12 weeks estimated
>   below.
> - **Measured performance (29 Nov):**
>   - Home is fully drawn 7–9 s after launch.
>   - Key → screen takes about 250–350 ms.
>   - Both are bound by YouTube's JavaScript on the 1.2 GHz Scorpion.

## Verdict

**Feasible. Graphics is no longer the blocker; video decode is. It's a new
platform port, not a recompile of the Vita app.** All five spikes have run on
the TouchPad:

1. **Graphics, the go/no-go: passed (S2).** Palm's SDL hands out a real
   **OpenGL ES 2.0** context on the Adreno 220 at 1024×768, with
   D24S8 framebuffers, highp fragment shaders and EGL 1.4. Rendering from a
   second thread and texture sharing across contexts both work at 60 fps.
   There was **no flicker on touch** (checked by eye). The webos-mcp warning
   about ES2 through SDL doesn't apply on CE 3.2.0.
2. **Evergreen runs on the hardware (S3).** Google's prebuilt ARM softfp /
   Starboard 15 `libcobalt.so` loads under our own loader in 151 ms, binds
   all 209 imports and starts, reaching window and EGL setup.
3. **The toolchain and runtime work (S1).** GCC 11 + nizovn glibc 2.19 +
   static libstdc++ runs in the PDK jail. 19 of 20 runtime checks pass; the
   one failure (`accept4`) has a known workaround.
4. **Video is the limit (S4).** Software H.264 on one core: **360p at 2.2×
   realtime**, 480p only just realtime (about 35 fps estimated against 30),
   720p at half speed. That leaves no room at 480p for audio decode and
   JavaScript, so **plan for 360p** unless Qualcomm's OMX hardware decoder
   (`libOmxVdec`, loadable from the jail) can be made to work.
5. **Memory isn't capped by webOS; the port has to cap itself (S5).** The app
   was never reaped, even at 900 MB, but beyond about 650 MB the system
   swaps itself into a lock-up. Budget Cobalt at **about 400 MB**.

## What YouTubeOnVita actually is

It is not a hand-written YouTube client. It runs the **genuine YouTube-on-TV
web app** inside **Cobalt Evergreen**, Google's prebuilt TV browser runtime
(`libcobalt.so`, 33.5 MB, containing V8, Skia and BoringSSL). The Vita
project's own work is the **Starboard** platform layer under it:

```
YouTube on TV (HTML/JS, served by Google)
        │
Cobalt Evergreen libcobalt.so  ← Google's binary, unchanged
        │  209 Starboard imports (Sb*, kSb*)
Starboard platform layer       ← the port: written per platform
        │
OS + hardware
```

So "porting it to the TouchPad" means **writing a webOS Starboard layer**.
The Vita-specific code (GXM/vitaGL graphics, SceAvcdec hardware decode,
SceCtrl, kubridge) does not carry over. What does carry over:

* **The approach.** Load Google's Evergreen binary with a custom ELF loader
  and implement Starboard 15. S3 re-implements this for Linux in about 200
  lines, because the TouchPad needs no kernel bridge to get executable memory.
* **The evidence** that YouTube serves its TV app to an uncertified Cobalt
  device, and that Evergreen runs on a 32-bit ARM handheld.
  **Outcome:** confirmed on the TouchPad, signed in and as a guest.
* **Lessons**: `-fno-short-enums`, extension hooks, the symbol gap list.

Because the TouchPad runs **Linux**, the main code donor for the port is
**Cobalt's own Linux Starboard** (`starboard/shared/posix`, `pthread`,
`ffmpeg`, `linux/shared`), not the Vita code.

## Target architecture

```
YouTube on TV ─► Cobalt Evergreen 25.lts (arm-softfp, SB15, jitless V8)
                     │
             Starboard-webOS (new)
   ┌────────────┬─────────────┬───────────────┬──────────────┬────────────┐
 window/GL      input          network        media          system
 SDL 1.2 +      SDL touch →    POSIX sockets  SbPlayer:      files, threads,
 PDL, GLES2     pointer/keys,  + epoll        FFmpeg H.264/  storage, time
 via EGL from   on-screen      (BoringSSL     AAC (NEON) →   (done in S3)
 SDL's context  D-pad overlay  is inside      YUV textures;
                               Evergreen)     ALSA/SDL audio
   └────────────┴─────────────┴───────────────┴──────────────┴────────────┘
       webOS 3.x: Linux 2.6.35, Adreno 220, 1 GB RAM, PDK jail,
       nizovn glibc 2.19 (com.nizovn.glibc) instead of stock glibc 2.5
```

## Platform comparison

| | PS Vita (works today) | HP TouchPad |
|---|---|---|
| CPU | 4× Cortex-A9 @ 333–444 MHz | 2× Scorpion @ 1.2 GHz (NEON) |
| RAM available to the app | 512 MB device; "Full" build uses the Vita's extended-RAM app mode | 1 GB total (940 MB usable). `requiredMemory` isn't enforced; about 400 MB is safe (S5) |
| Evergreen build | arm-**hardfp** SB15 | arm-**softfp** SB15 ✅ (exists, SHA-256 pinned) |
| Executable memory | needs kubridge kernel plugin | plain `mmap`/`mprotect` ✅ (verified, S1) |
| GPU / API | GXM via vitaGL translation | Adreno 220, native GLES2 through Palm SDL ✅ (S2: no flicker, works from a second thread) |
| H.264 decode | **hardware** (SceAvcdec), 720p | **software** (FFmpeg/NEON): 360p ✅, 480p marginal, 720p ✗ (S4). Qualcomm OMX libs load from the jail; unproven |
| TLS | BoringSSL inside Evergreen | same ✅ (the device's ancient OpenSSL is irrelevant) |
| Input | buttons + touch | touch only (+ BT keyboard). Needs a D-pad/back overlay |
| Screen | 960×544 (16:9) | 1024×768 (4:3) → 1024×576 letterbox |

## On the TouchPad (26–27 Nov 2026, webOS CE 3.2.0)

Logs in `spikes/results/`. Launched through the application manager, so
everything ran inside the real PDK jail (uid 6378, `LD_PRELOAD=libpvrtc.so`).

* **S2 graphics: all PASS, no flicker on touch.** With `SDL_GL_CONTEXT_MAJOR_VERSION 2`,
  `SDL_SetVideoMode(0,0,32,SDL_OPENGL)` takes 128 ms and gives a
  1024×768 surface. The GL strings are `Qualcomm / Adreno (TM) 220 /
  OpenGL ES 2.0`, and the EGL config is RGBA8888 with D24 and S8. Measured:
  - texture FBO + packed D24S8 is complete (a separate `STENCIL_INDEX8` isn't)
  - highp fragment floats with 24-bit precision; 4096 maximum texture size
  - 12 blended full-screen layers run at 26.9 fps, so fill rate is finite but adequate
  - I420 upload (three planes) costs 2.8 ms per frame at 480p and 4.9 ms at 720p
  - rendering moved to a second thread runs at 59.8 fps, and a texture
    uploaded on a shared context is visible to the render context
  - during 20 s of interactive touch the frame rate held at 59.9 fps, with
    no flicker (watched on the device)

  There's no VAO, `discard_framebuffer` or `texture_rg`; Cobalt has fallbacks
  for all three. `OES_EGL_image_external` and `EGL_KHR_image` are present,
  which a zero-copy hardware video path would need.
* **S4 software decode (FFmpeg 6.1.2, NEON), best full-quality result:**

  | Clip | fps | vs realtime |
  |---|---|---|
  | 360p30 | 64.6 | 2.15× ✅ |
  | 480p30 (estimated by pixel count) | about 35–36 | about 1.2× (marginal) |
  | 720p30 | 15.5 | 0.52× ✗ |
  | 1080p60 | 8.4 | 0.14× ✗ |

  Two decoder threads never help, and frame threading is slower. The reason
  is the platform: **cpu1 is offline**, and cpu0 sits at its 192 MHz floor
  under the `ondemandtcl` governor until load ramps it toward 1.188 GHz.
  **Outcome:** in the full app, cpu1 does come online under load: during
  startup the process used about 11 s of CPU in 10 s. The player still
  decodes on one thread.
  Skipping the deblocking filter gains only about 7%. With both cores online
  (a root-level system setting this work hasn't changed) 480p would likely
  gain headroom, but a shipped app can't count on it.
* **S5 memory (`requiredMemory` 512): never reaped.** The app reached the
  full 900 MB test target. Its RSS plateaued at about 810 MB and the rest
  went to swap. The kernel first evicted the page cache, 407 MB down to
  15 MB, between about 250 and 675 MB; past that the device thrashed and
  **locked up for a minute or two** before recovering. Nothing kills a
  runaway PDK app (`oom_adj -17`), so the port must keep Cobalt's own
  budgets (`SbSystemGetTotalCPUMemory`, image/encoded-media caches) at
  about 400 MB.
* **S3 Evergreen load: same as qemu, on hardware.** Google's `libcobalt.so`
  loads and relocates in 151 ms, binds 209/209 imports, matches the SABI and
  runs its 74 constructors. The Start event reaches `SbGetEglInterface`
  about 220 ms later, through the content paths, network thread and window
  creation. It also asks for one more extension than under qemu:
  `dev.cobalt.extension.Configuration`.
* **S1 runtime: 19/20 PASS.** The failure is real and cheap to fix:
  `accept4` returns `ENOSYS`, because ARM only gained that syscall in kernel
  2.6.36 and the TouchPad runs 2.6.35. A port uses `accept` + `fcntl`, as
  Cobalt's POSIX layer does when `accept4` is unavailable.
* **Libraries load from inside the jail** on nizovn's glibc 2.19: SDL, PDL,
  EGL, GLESv2, ALSA, PulseAudio, GStreamer, and **Qualcomm's
  `libOmxCore.so` / `libOmxVdec.so`**. A hardware H.264 path through
  OpenMAX is therefore plausible from a PDK app.
* **Environment facts for the port:**
  - The app directory is read-only and `/tmp` holds only 40 MB, so Cobalt's
    cache and storage go to `/media/internal` (11.9 GB free).
    **Outcome:** Cobalt's disk cache stalled on FAT `/media/internal`. The
    app's own folder turned out to be writable from the jail, so everything
    lives in `<app>/data` on cryptofs. The cache there is capped at 32 MB.
  - There's no IPv6, but DNS and TCP to youtube.com:443 work (25 ms connect).
  - About 420 MB of RAM is free, plus 512 MB swap with overcommit on, and
    the app runs with `oom_adj -17`.
  - `RLIMIT_NOFILE` is 1024.

## Evidence from the host (qemu-arm, the device's own glibc 2.19)

From `spikes/results/qemu/`:

* **S3 Evergreen load**: ✅ 209/209 imports bound (115 real Starboard
  functions, 94 logging stubs). ✅ SABI string matches
  `armv7 / softfp / vfpv3 / sb_api_version 15`. ✅ 74 static constructors
  run. ✅ `kSbEventTypeStart` runs Cobalt's startup: content dir → network
  thread → `SbWindowCreate` → `SbGetEglInterface`, where the headless spike
  stops by design. User agent:
  `Cobalt/25.lts.60 … v8/8.8.278.17-jitless … Starboard/15, vitayt_OTT_APQ8060_2011/3.0.5 (HP, TouchPad)`.
  Cobalt also asks for these Starboard extensions (all optional):
  `InstallationManager`, `PlatformInfo`, `CrashHandler`, `OnScreenKeyboard`, `Graphics`.
* **S1 runtime**: ✅ RWX and W^X anonymous code execution, 48 MB
  reservations, threads with TLS/names/4 MB stacks, monotonic condvars,
  C++ exceptions across threads, epoll/eventfd/pipe2/accept4, DNS +
  TCP to youtube.com:443, atomic file replace.
* **S4 decode**: ✅ FFmpeg 6.1.2's NEON H.264 path decodes all frames
  correctly. Speed has to be measured on the device.

## Toolchain findings

* Stock webOS userspace is **glibc 2.5 / libstdc++ 6.0.9 (GCC 4.2 era)**.
  That's too old for Cobalt's C++17 Starboard code (`pipe2`, `epoll_create1`,
  `accept4`, `pthread_setname_np`, …).
* **nizovn's `com.nizovn.glibc` is glibc 2.19** (Linaro 2014.08), a full
  sysroot that QupZilla, VLC and Qt5 already use on the TouchPad. Binaries
  select it with `--dynamic-linker`, and the `"qt5sdk"` appinfo key makes the
  jailer mount it.
* Linaro's download site is gone, so `toolchain/setup.sh` assembles the
  sysroot itself: nizovn's runtime libs + Debian jessie glibc 2.19 headers +
  the SDK-redux PDK. It uses **Ubuntu's GCC 11** (unpacked without root)
  with two fixes for its prebuilt libstdc++:
  1. Disable three `pthread_*clock*` features in `c++config.h`.
  2. Define `char __libc_single_threaded = 0` (`toolchain/compat/`). This is
     always correct, because it forces the atomic path.

  Result: binaries need **at most GLIBC_2.16**, and a build-time check
  enforces ≤ 2.19.
* The PDK has **no libEGL**. `libEGL.so` and its headers come from nizovn's
  QPA plugin repo.

## Risks, ranked

| # | Risk | Status | How it's being settled |
|---|---|---|---|
| 1 | **GLES2 context** under SDL/PDL without compositor flicker, current on Cobalt's render thread | **retired** ✅ | S2: ES2 context from Palm SDL, render from a second thread, shared contexts, 60 fps, no flicker on touch |
| 2 | **Software video decode** speed | **confirmed limit** | S4: 360p comfortable, 480p marginal, 720p no. Cap `SbMediaIsVideoSupported` at 360p (try 480p). Single core online. The real upgrade is Qualcomm OMX (`libOmxVdec` loads from the jail), which needs its own spike. **Outcome:** 480p ships as the default; it drops frames on busy scenes. OMX untried |
| 3 | Toolchain / glibc modernity | **retired** ✅ | S1 on the device: 19/20; `accept4` → `accept` + `fcntl` |
| 4 | Memory: no reaping, but thrashing | **understood** | S5: no quota enforcement, lock-up past about 650 MB. Report about 400 MB through `SbSystemGetTotalCPUMemory` and keep Cobalt's caches small. **Outcome:** done; RSS runs at about 110–160 MB while browsing |
| 5 | **jitless V8** on a 1.2 GHz Scorpion: UI responsiveness | open, partly informed | The Vita runs the same jitless Evergreen on slower cores. Measure once graphics work. **Outcome:** JIT on; key → screen about 250–350 ms, set by YouTube's JS |
| 6 | Touch-only UX for a D-pad UI | design work | Pointer events + on-screen D-pad/back overlay; BT keyboard arrows. **Outcome:** done: taps, swipes, two-finger Back, an on-screen remote, the webOS keyboard for search |
| 7 | YouTube changing what it serves to uncertified devices | external, unfixable | Same exposure as the Vita port. **Outcome:** seen once: some videos reach signed-out sessions only DRM-encrypted; they play when signed in |
| 8 | Redistribution | policy | Don't bundle Google's binary in a public package. Fetch the pinned `.crx` from Google's GitHub release on first run. **Outcome:** the released ipk bundles it, with notices |

## Effort estimate

Rough calendar time for one developer working with AI assistance. For
calibration: the Vita port's notes show it going from "Evergreen never
executed" (16 Nov 2026) to a public release within about a week, but it had a
hardware decoder.

| Phase | Work | Estimate |
|---|---|---|
| 0 | Run spikes S1–S5 on the device, update this report | **done** |
| 1 | Window + EGL/GLES tables over SDL's context, render-thread handoff, touch → pointer, D-pad overlay → **YouTube TV UI on screen** | 1–3 weeks |
| 2 | Real sockets (lift Cobalt's `shared/posix`), DNS, network status, storage hardening → **browse, search, sign-in** | 1 week |
| 3 | `SbPlayer` on FFmpeg (Cobalt's `shared/ffmpeg` + player filters), YUV-texture output, AAC/Opus → ALSA/SDL audio sink, A/V sync → **playback at 360–480p** | 3–6 weeks |
| 4 | Lifecycle (card minimize → conceal/freeze), fonts, packaging + first-run download, perf tuning | 1–2 weeks |

## Next steps (as planned on 27 Nov; all done except the optional ones)

**Outcome:** steps 1 and Phases 1–4 are done. Neither S6 (OMX) nor the cpu1 /
governor rerun was tried. Remaining ideas are in `app/TODO.md`.

1. **Start Phase 1** from S3's code (`spikes/s3-evergreen-load/`), the seed
   of the Starboard-webOS layer, plus S2's SDL/EGL setup. The goal is to fill
   `SbGetEglInterface`/`SbGetGlesInterface` from the dlopen'd EGL/GLESv2,
   hand the context to Cobalt's render thread, and get **the YouTube TV UI
   on screen**.
2. **Optional S6: OMX hardware decode.** Drive `libOmxVdec` from the jail
   and decode the 720p clip. If it works, playback goes from 360p to 720p.
   This is worth doing before Phase 3.
3. **Optional:** rerun S4 with cpu1 forced online and the performance
   governor. This needs root and changes system settings, so only with the
   owner's go-ahead. It would show how much headroom a dual-core decode has.

## Notes on the sources

* `webOS-ports/luneos-porting-mcp` covers **porting LuneOS to Android
  hardware** (Halium/GKI), not legacy webOS app development. The relevant
  knowledge base is **`webOSArchive/webos-mcp`** (`pdk.md`,
  `opengl-es-on-touchpad.md`, `nizovn-packages.md`, `tls-and-networking.md`).
* webos-mcp's `nizovn-packages.md` calls the TouchPad GPU a "PowerVR
  SGX540"; it is an **Adreno 220** (as `opengl-es-on-touchpad.md` says).
  Its claim that ES2 contexts fail through Palm SDL doesn't hold on webOS
  CE 3.2.0: S2 got one first try, with no flicker.
* `webosarchive/webos-sdk-redux` supplies the PDK headers and device
  libraries (glibc 2.5, SDL 1.2, PDL, GLES 1/2), but no compiler and no EGL.
