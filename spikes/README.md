# TouchPad feasibility spikes

Small native webOS (PDK) apps. Each one answers a single go/no-go question
about running Cobalt Evergreen, and with it the real YouTube-on-TV app that
YouTubeOnVita runs, on an HP TouchPad. Each writes a grep-friendly log to
`/media/internal/ytspike-<name>.log`, with `RESULT <check> PASS|FAIL` lines.

| Spike | Question | Pass means | Package(s) |
|---|---|---|---|
| **S1** hello-jail | Does a C++17 binary run in the PDK jail on nizovn's glibc 2.19 and get the kernel features a Linux Starboard needs? | every `RESULT` PASS (exec memory, threads, condvars, epoll/eventfd/pipe2/accept4, DNS+TCP to youtube.com:443, PDK libs loadable) | `s1` |
| **S2** gles2-context | Can a PDK app get a stable **OpenGL ES 2.0** context, render from a second thread, share textures across contexts, and upload I420 video frames fast enough? **Go/no-go for the whole port.** | `A.gles2_context`, `A.fbo_with_stencil`, `B.*`, `C.yuv_upload_480p`, `D.render_from_second_thread` PASS, and **no flicker on touch** during phase F (watch the screen) | `s2` (glibc 2.19), `s2sys` (stock glibc) |
| **S3** evergreen-load | Does Google's prebuilt Evergreen (`25.lts.60`, arm-softfp, Starboard 15) load with our own ELF loader, bind all 209 imports, start, and reach graphics init? | all `S3.*` PASS. The run ends with a deliberate, *expected* crash at `SbGetEglInterface`, because this headless spike provides no EGL table. | `s3` |
| **S4** decode-bench | How fast is software H.264 decoding (FFmpeg 6.1, NEON) at 360p/720p/1080p? | `decode.360p_realtime` PASS, plus `decode.480p_estimated` ≥ 37.5 fps (30 fps + 25% headroom). 720p is reported but not required. | `s4` |
| **S5** memory | How much RAM can a PDK app actually use before webOS reaps it? | `mem.reached_400MB` PASS for at least one `requiredMemory` value. Otherwise the last `step` line in the log is the ceiling. | `s5m256`, `s5m512` (+ `…sys`) |

## Prerequisites on the TouchPad

* **webOS CE / webOS 3.0.5** with developer mode, connected via novacom.
* For everything except the `…sys` variants: **`com.nizovn.glibc`** and
  **`com.nizovn.qt5sdk`** (both already installed on the reference topaz,
  2026-11-26). The spikes' `appinfo.json` carries the `"qt5sdk": {}` key, which
  makes the jailer mount the glibc package into the app's jail.
  `tools/device-check.sh` reports whether they're present.

## Build (host: WSL/Ubuntu 22.04)

```sh
toolchain/setup.sh                  # once: sysroot, cross g++, PDK, qemu (needs gcc-arm-linux-gnueabi)
spikes/build-all.sh                 # -> ~/webos-yt-work/out/*.ipk
```

Large inputs and build outputs stay in `~/webos-yt-work`, outside OneDrive.
S3 downloads Google's Evergreen `.crx` (SHA-256 checked) and the Starboard 15
headers. S4 builds FFmpeg 6.1.2 and fetches Big Buck Bunny test clips. None of
these are committed.

## Run

The device is reached through the Windows SDK's `novacom.exe` (see
`../CLAUDE.md`). Each step is its own novacom session:

```sh
tools/device-check.sh               # read-only survey of the device
tools/run-spike.sh install s1       # novacom put + appinstaller (webOS CE rejects palm-install)
tools/run-spike.sh launch s1        # starts it inside the PDK jail
tools/run-spike.sh log s1           # pulls /media/internal/ytspike-s1.log into spikes/results/
```

S2 needs someone at the screen: touch it during its last 20 s and watch for
flicker. S4 takes a few minutes. S2 can switch context strategy without a
rebuild: write `sdl2`, `sdl2bpp0` or `sdl1` into
`/media/internal/ytspike-s2.mode` and relaunch.

## Host-side evidence (qemu-arm, real glibc 2.19 from the device package)

`spikes/results/qemu/` holds runs of S1, S3 and S4 under qemu-user. They
prove the binaries, the toolchain and the Evergreen loader are functionally
correct. They say nothing about TouchPad performance, the GPU or the jail.

* **S1**: all PASS except the three checks that need the device (NEON in
  cpuinfo, the PDK's libSDL/libpdl).
* **S3**: libcobalt.so loads in about 20 ms, binds 209/209 imports (115 real,
  94 stubs) and matches the SABI (armv7 / softfp / VFPv3 / Starboard 15). Its
  74 static constructors run, and the user agent comes out as `Cobalt/25.lts.60 …
  v8/8.8.278.17-jitless … Starboard/15`. The Start event then reaches content
  paths → network thread → `SbWindowCreate` → `SbGetEglInterface`, where the
  headless spike stops by design.
* **S4**: FFmpeg's NEON H.264 path decodes 300/300 frames correctly. The
  fps figures are host-emulated and meaningless for the device.
