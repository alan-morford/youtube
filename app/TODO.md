# vitayt app: status and to-do

## Working on the device (27 Nov 2026)
- Cobalt Evergreen loads, all 209 Starboard imports implemented, renders through
  SDL's GLES2 context. YouTube TV loads fully with text, sign-in works, touch
  swipes navigate, and **videos play** (360p H.264 + Opus via FFmpeg/SDL audio).
- Fixed on the way (see app/src comments):
  - eglSwapInterval crashes the EGL sub-driver: accepted, not passed on.
  - Card apps need SDL_OPENGL|SDL_FULLSCREEN; SDL then swaps a second window
    surface: Cobalt's handle is mapped to it (dlsym interposition).
  - Palm SDL serves card snapshots (EsdCopyBuffers) inside its event pump:
    pump on the render thread, frames forced every 100 ms.
  - Cobalt's disk cache stalls on FAT (/media/internal): cache in /var/tmp.
  - Adreno 220 rejects "precision mediump sampler2D;": stripped from shaders.
  - Wi-Fi drops (LinkLoss on 5 GHz): Cobalt told via OsNetwork events.

## To do
- [ ] **Startup reliability**: first DNS lookup can hit a dnsmasq restart
      (retries now ~10 s); confirm the libeglwebos main-thread crash was only
      the collision with a second (diagnostic) instance.
- [ ] **Input**: confirm tap / swipe / two-finger Back / long-press on the
      real UI; tapping into the sign-in text block did nothing.
- [ ] **Fit the UI to the 1024x768 (4:3) screen** (user request). YouTube TV is
      laid out for 16:9: decide between letterboxing to 1024x576 (Graphics
      extension `GetRenderRootTransform` / viewport) and letting the page lay
      out at 4:3.
- [ ] **Playback (Phase 3)**: plays! Check sound/sync, smoothness at ~95% CPU,
      seek, pause, end of stream, AAC streams.
- [ ] TouchPad rebooted once by itself during testing (cause unknown).
- [ ] tools/app-remote.sh: novacom.exe has no `sh -c`; send the script on stdin.
- [ ] **Lifecycle**: card minimize/restore (Blur/Conceal), close, sign-in kept
      across restarts (cookies in /media/internal/vitayt/storage).
- [ ] Turn bring-up logging down (egl_trace, frame grabs) once stable.
