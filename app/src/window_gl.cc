// SbWindow + SbGetEglInterface / SbGetGlesInterface on webOS PDK.
//
// Spike S2 proved the recipe on the device: Palm SDL 1.2 hands out a full
// screen OpenGL ES 2.0 context (PDL_Init, CONTEXT_MAJOR_VERSION 2,
// SDL_SetVideoMode(0,0,32,SDL_OPENGL)); that context can be released on the
// main thread, made current on a second thread with eglMakeCurrent, and
// presented from there with SDL_GL_SwapBuffers, at 60 fps with no compositor
// flicker.
//
// Cobalt, though, wants to create its own EGL window surface and context. The
// PDK offers no native window to build a surface from, so the EGL table we
// give Cobalt maps its requests onto SDL's objects:
//   eglGetDisplay            -> SDL's display
//   eglChooseConfig          -> SDL's surface config, when it matches
//   eglCreateWindowSurface   -> SDL's surface (destroy = no-op)
//   eglCreateContext         -> SDL's context for the first unshared ES2
//                               context, real contexts otherwise (destroy of
//                               SDL's = no-op)
//   eglSwapBuffers on it     -> SDL_GL_SwapBuffers (the compositor path)
//   eglCreatePbufferSurface  -> a real one; a stand-in where EGL makes none
//                               (Lunacy, see ShimCreatePbufferSurface)
//   eglTerminate             -> no-op
// Everything else is the device's real libEGL / libGLESv2, looked up by name
// for each member of Cobalt's interface structs (tools/gen_gl_tables.py).
#include <dlfcn.h>
#include <pthread.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <string>
#include <type_traits>
#include <vector>

#include "PDL.h"
#include "PDL_Sensors.h"
#include "SDL.h"
#include "overlay.h"
#include "platform.h"
#include "starboard/egl.h"
#include "starboard/gles.h"
#include "starboard/window.h"

struct SbWindowPrivate { int magic; };  // Starboard's opaque window type

namespace {

SbEglInterface r_egl;   // the device's real EGL
SbGlesInterface r_gl;   // the device's real GLES2
SbEglInterface g_egl;   // what Cobalt gets
SbGlesInterface g_gl;
void* g_egl_lib = nullptr;
void* g_gl_lib = nullptr;

struct {
  SbEglDisplay dpy = nullptr;
  SbEglContext ctx = nullptr;
  SbEglSurface surf = nullptr;         // SDL's current window surface
  SbEglSurface cobalt_surf = nullptr;  // the stable handle Cobalt was given
  SbEglConfig cfg = nullptr;
  SbEglInt32 cfg_id = 0;
  bool ctx_adopted = false;
  int w = 0, h = 0;
} g;

std::atomic<SbEglSurface> g_sdl_surf{nullptr};  // SDL's newest window surface
thread_local SbEglInt32 t_error = SB_EGL_SUCCESS;  // error set by a shim
SbEglInt32 Fail(SbEglInt32 err) { t_error = err; return SB_EGL_FALSE; }

SbWindowPrivate g_window = {0};

std::string g_extensions;  // filtered GL_EXTENSIONS

SbEglInt32 ConfigId(SbEglConfig c) {
  SbEglInt32 id = -1;
  r_egl.eglGetConfigAttrib(g.dpy, c, SB_EGL_CONFIG_ID, &id);
  return id;
}

const char* AttrName(SbEglInt32 a) {
  switch (a) {
    case 0x3024: return "RED"; case 0x3023: return "GREEN"; case 0x3022: return "BLUE";
    case 0x3021: return "ALPHA"; case 0x3025: return "DEPTH"; case 0x3026: return "STENCIL";
    case 0x3033: return "SURFACE_TYPE"; case 0x3040: return "RENDERABLE_TYPE";
    case 0x3032: return "SAMPLE_BUFFERS"; case 0x3031: return "SAMPLES";
    case 0x3039: return "BIND_TO_TEXTURE_RGB"; case 0x303A: return "BIND_TO_TEXTURE_RGBA";
    case 0x3098: return "CONTEXT_CLIENT_VERSION"; case 0x3042: return "CONFORMANT";
    default: return nullptr;
  }
}

std::string Attribs(const SbEglInt32* a) {
  std::string s;
  char b[64];
  for (; a && a[0] != SB_EGL_NONE; a += 2) {
    const char* n = AttrName(a[0]);
    if (n) snprintf(b, sizeof b, "%s=0x%x ", n, a[1]);
    else snprintf(b, sizeof b, "0x%x=0x%x ", a[0], a[1]);
    s += b;
  }
  return s;
}

// ---------------------------------------------------------------- EGL shims
SbEglDisplay ShimGetDisplay(SbEglNativeDisplayType) { return g.dpy; }

SbEglBoolean ShimInitialize(SbEglDisplay dpy, SbEglInt32* major, SbEglInt32* minor) {
  if (dpy != g.dpy) return Fail(0x3008 /* EGL_BAD_DISPLAY */);
  SbEglBoolean ok = r_egl.eglInitialize(dpy, major, minor);
  if (!ok) PLOG("egl: eglInitialize failed");
  return ok;
}

SbEglBoolean ShimTerminate(SbEglDisplay) { return SB_EGL_TRUE; }  // SDL owns the display

SbEglBoolean ShimChooseConfig(SbEglDisplay dpy, const SbEglInt32* attribs, SbEglConfig* configs,
                              SbEglInt32 size, SbEglInt32* num) {
  SbEglConfig found[64];
  SbEglInt32 n = 0;
  if (!r_egl.eglChooseConfig(dpy, attribs, found, 64, &n)) return SB_EGL_FALSE;
  bool has_sdl = false;
  for (int i = 0; i < n; i++) has_sdl |= ConfigId(found[i]) == g.cfg_id;
  PLOG("egl: eglChooseConfig(%s) -> %d configs, SDL's config %d %s", Attribs(attribs).c_str(), n, g.cfg_id,
       has_sdl ? "included: offering only it" : "NOT included");
  // On LuneOS SDL's window has no alpha, which Cobalt asks for. It can only
  // ever draw into that window, and nothing behind it is meant to show.
  if (!has_sdl && InLuneOS()) {
    SbEglInt32 alpha = -1, type = -1;
    r_egl.eglGetConfigAttrib(g.dpy, g.cfg, SB_EGL_ALPHA_SIZE, &alpha);
    r_egl.eglGetConfigAttrib(g.dpy, g.cfg, SB_EGL_SURFACE_TYPE, &type);
    PLOG("egl: offering SDL's config all the same (alpha %d, surface type 0x%x)", alpha, type);
    has_sdl = true;
  }
  if (has_sdl) {
    if (configs && size > 0) configs[0] = g.cfg;
    if (num) *num = 1;
    return SB_EGL_TRUE;
  }
  if (num) *num = configs ? std::min(n, size) : n;
  for (int i = 0; configs && i < n && i < size; i++) configs[i] = found[i];
  return SB_EGL_TRUE;
}

SbEglSurface ShimCreateWindowSurface(SbEglDisplay dpy, SbEglConfig cfg, SbEglNativeWindowType, const SbEglInt32* attribs) {
  SbEglInt32 id = ConfigId(cfg);
  PLOG("egl: eglCreateWindowSurface(config %d, %s) -> %s", id, Attribs(attribs).c_str(),
       dpy == g.dpy && id == g.cfg_id ? "SDL's surface" : "refused (config mismatch)");
  if (dpy != g.dpy || id != g.cfg_id) { t_error = SB_EGL_BAD_MATCH; return nullptr; }
  return g.cobalt_surf;
}

// As a webOS card, the app's window is maximized right after launch and Palm
// SDL then replaces its EGL window surface: the handle Cobalt holds goes stale
// (EGL_BAD_SURFACE from the next swap, after which Cobalt stops drawing).
// Cobalt keeps one stable handle; every call that takes a surface maps it to
// SDL's current one, re-read after each swap and event pump.
SbEglSurface Real(SbEglSurface s) {
  if (!s || s != g.cobalt_surf) return s;
  SbEglSurface sdl = g_sdl_surf;  // SDL's newest window surface, if it made one
  if (sdl && sdl != g.surf) {
    PLOG("egl: Cobalt's window now maps to SDL's surface %p (was %p)", sdl, g.surf);
    g.surf = sdl;
  }
  return g.surf;
}

void RefreshSurface(const char* why) {
  SbEglSurface cur = r_egl.eglGetCurrentSurface(SB_EGL_DRAW);
  if (cur && cur != g.surf) {
    PLOG("egl: SDL's window surface changed %p -> %p (%s)", g.surf, cur, why);
    g.surf = cur;
  }
}

// Lunacy (webOS on Android) has one context and one surface, SDL's, current on
// every thread for good: no pbuffers, and eglMakeCurrent refuses to release.
// Cobalt needs a pbuffer to hold the context between frames (it draws nothing
// into it) and aborts without one. So when the real call fails, it gets this
// handle, which stands for SDL's surface, and from then on releasing the
// context just succeeds; t_has_ctx keeps what EGL itself can't say there:
// whether this thread is the one meant to be using GL. Lunacy's GL stream has
// no lock, so two threads must not. A real webOS device never gets here.
char g_pbuffer_tag;
const SbEglSurface kStandInPbuffer = reinterpret_cast<SbEglSurface>(&g_pbuffer_tag);
std::atomic<bool> g_stand_in{false};
thread_local bool t_has_ctx = false;

SbEglSurface ShimCreatePbufferSurface(SbEglDisplay dpy, SbEglConfig cfg, const SbEglInt32* attribs) {
  SbEglSurface s = r_egl.eglCreatePbufferSurface(dpy, cfg, attribs);
  if (s) return s;
  SbEglInt32 e = r_egl.eglGetError();
  PLOG("egl: eglCreatePbufferSurface(%s) failed 0x%x: using a stand-in", Attribs(attribs).c_str(), e);
  g_stand_in = true;
  return kStandInPbuffer;
}

SbEglBoolean ShimDestroySurface(SbEglDisplay dpy, SbEglSurface s) {
  if (s == g.cobalt_surf || s == kStandInPbuffer) return SB_EGL_TRUE;
  return r_egl.eglDestroySurface(dpy, s);
}

SbEglBoolean ShimMakeCurrent(SbEglDisplay dpy, SbEglSurface draw, SbEglSurface read, SbEglContext ctx) {
  if (g_stand_in) {
    if (!ctx) { t_has_ctx = false; return SB_EGL_TRUE; }
    if (draw == kStandInPbuffer) draw = g.cobalt_surf;
    if (read == kStandInPbuffer) read = g.cobalt_surf;
  }
  SbEglBoolean ok = r_egl.eglMakeCurrent(dpy, Real(draw), Real(read), ctx);
  if (!ok) {
    SbEglInt32 e = r_egl.eglGetError();
    static int logged = 0;
    if (logged++ < 20) PLOG("egl: eglMakeCurrent(%p->%p) failed 0x%x", draw, Real(draw), e);
    t_error = e;
  }
  if (ok) t_has_ctx = ctx != nullptr;
  return ok;
}

SbEglBoolean ShimQuerySurface(SbEglDisplay dpy, SbEglSurface s, SbEglInt32 attr, SbEglInt32* value) {
  // Cobalt sizes its frame from the window surface: report the layout width
  // (crop mode draws 1365 wide; the GL viewport clips at the screen edge).
  if (s == g.cobalt_surf && attr == 0x3057 /* EGL_WIDTH */ && value) {
    *value = LayoutWidth();
    return SB_EGL_TRUE;
  }
  // On LuneOS the surface is the card, whatever its shape; the app draws into
  // a frame of the size it asked for.
  if (s == g.cobalt_surf && attr == 0x3056 /* EGL_HEIGHT */ && value && InLuneOS()) {
    *value = LayoutHeight();
    return SB_EGL_TRUE;
  }
  if (s == kStandInPbuffer) s = g.cobalt_surf;
  return r_egl.eglQuerySurface(dpy, Real(s), attr, value);
}

SbEglBoolean ShimSurfaceAttrib(SbEglDisplay dpy, SbEglSurface s, SbEglInt32 attr, SbEglInt32 value) {
  return r_egl.eglSurfaceAttrib(dpy, Real(s), attr, value);
}

SbEglContext ShimCreateContext(SbEglDisplay dpy, SbEglConfig cfg, SbEglContext share, const SbEglInt32* attribs) {
  int version = 1;
  for (const SbEglInt32* a = attribs; a && a[0] != SB_EGL_NONE; a += 2)
    if (a[0] == SB_EGL_CONTEXT_CLIENT_VERSION) version = a[1];
  SbEglInt32 id = ConfigId(cfg);
  if (version == 2 && !share && id == g.cfg_id && !g.ctx_adopted) {
    g.ctx_adopted = true;
    PLOG("egl: eglCreateContext(ES2, config %d) -> SDL's context %p", id, g.ctx);
    return g.ctx;
  }
  SbEglContext c = r_egl.eglCreateContext(dpy, cfg, share, attribs);
  PLOG("egl: eglCreateContext(ES%d, config %d, share %p) -> %p (err 0x%x)", version, id, share, c,
       c ? 0 : r_egl.eglGetError());
  return c;
}

SbEglBoolean ShimDestroyContext(SbEglDisplay dpy, SbEglContext c) {
  if (c == g.ctx) { g.ctx_adopted = false; return SB_EGL_TRUE; }
  return r_egl.eglDestroyContext(dpy, c);
}

std::atomic<long> g_swaps{0};

// Saves what Cobalt drew (before the swap) as a 4x-downscaled PPM in the data
// dir: frame-<n>.ppm. A screenshot through webOS doesn't capture a PDK GL
// surface, so this is how to see the screen without someone at the device.
void GrabFrame(long n) {
  int w = g.w, h = g.h, step = g_cfg.grab_full ? 1 : 4;
  std::vector<uint8_t> px(size_t(w) * h * 4);
  r_gl.glReadPixels(0, 0, w, h, 0x1908 /* GL_RGBA */, 0x1401 /* GL_UNSIGNED_BYTE */, px.data());
  std::string path = g_cfg.data + "/frame-" + std::to_string(n) + ".ppm";
  FILE* f = fopen(path.c_str(), "wb");
  if (!f) return;
  fprintf(f, "P6\n%d %d\n255\n", w / step, h / step);
  std::vector<uint8_t> row(size_t(w / step) * 3);
  for (int y = h - step; y >= 0; y -= step) {  // GL rows are bottom-up
    for (int x = 0, i = 0; x < w; x += step, i += 3) memcpy(&row[i], &px[(size_t(y) * w + x) * 4], 3);
    fwrite(row.data(), 1, row.size(), f);
  }
  fclose(f);
  PLOG("egl: saved %s", path.c_str());
}

bool WantGrab(long n) {
  if (g_cfg.grab_frames && (n <= 10 || n == 30 || n == 100 || n == 300 || n % 1000 == 0)) return true;
  if (g_cfg.debug && n % 8 == 0 && access((g_cfg.data + "/grab").c_str(), F_OK) == 0) {  // touch <data>/grab: save the next frame
    unlink((g_cfg.data + "/grab").c_str());
    return true;
  }
  return false;
}

// Letterbox (widescreen, full-screen video, portrait): Cobalt clears the
// whole surface to its page color, then draws the scaled page, so the bars
// around it are cleared to black here.
void ClearLetterboxBars() {
  RootTransform t;
  if (!AppliedRootTransform(&t)) return;
  float m[6];
  RootTransformMatrix(t, m);
  float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;  // the page on the panel
  for (float px : {0.f, float(LayoutWidth())})
    for (float py : {0.f, float(LayoutHeight())}) {
      float x = m[0] * px + m[1] * py + m[2], y = m[3] * px + m[4] * py + m[5];
      x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
    }
  int l = std::max(0, int(x0 + 0.5f)), r = std::max(0, g.w - int(x1 + 0.5f));
  int top = std::max(0, int(y0 + 0.5f)), bottom = std::max(0, g.h - int(y1 + 0.5f));
  if (!l && !r && !top && !bottom) return;
  uint8_t scissor = r_gl.glIsEnabled(0x0C11 /* SCISSOR_TEST */);
  int32_t box[4];
  float color[4];
  uint8_t mask[4];
  r_gl.glGetIntegerv(0x0C10 /* SCISSOR_BOX */, box);
  r_gl.glGetFloatv(0x0C22 /* COLOR_CLEAR_VALUE */, color);
  r_gl.glGetBooleanv(0x0C23 /* COLOR_WRITEMASK */, mask);
  r_gl.glEnable(0x0C11);
  r_gl.glColorMask(1, 1, 1, 1);
  r_gl.glClearColor(0, 0, 0, 1);
  // (scissor y counts from the bottom)
  const int boxes[4][4] = {{0, 0, g.w, bottom}, {0, g.h - top, g.w, top}, {0, 0, l, g.h}, {g.w - r, 0, r, g.h}};
  for (auto& b : boxes) {
    if (b[2] <= 0 || b[3] <= 0) continue;
    r_gl.glScissor(b[0], b[1], b[2], b[3]);
    r_gl.glClear(0x4000 /* COLOR_BUFFER_BIT */);
  }
  r_gl.glClearColor(color[0], color[1], color[2], color[3]);
  r_gl.glColorMask(mask[0], mask[1], mask[2], mask[3]);
  r_gl.glScissor(box[0], box[1], box[2], box[3]);
  if (!scissor) r_gl.glDisable(0x0C11);
}

// Start of each frame: clear the whole screen to black. After a swap the back
// buffer's contents are undefined (the Adreno shows stale 256-px tiles), and
// with a page transform Cobalt doesn't paint every pixel (bars, widescreen).
void ClearNextFrame() {
  int32_t fbo = 0;
  r_gl.glGetIntegerv(0x8CA6 /* FRAMEBUFFER_BINDING */, &fbo);
  uint8_t scissor = r_gl.glIsEnabled(0x0C11 /* SCISSOR_TEST */);
  float color[4];
  uint8_t mask[4];
  r_gl.glGetFloatv(0x0C22 /* COLOR_CLEAR_VALUE */, color);
  r_gl.glGetBooleanv(0x0C23 /* COLOR_WRITEMASK */, mask);
  if (fbo) r_gl.glBindFramebuffer(0x8D40 /* FRAMEBUFFER */, 0);
  if (scissor) r_gl.glDisable(0x0C11);
  r_gl.glColorMask(1, 1, 1, 1);
  r_gl.glClearColor(0, 0, 0, 1);
  r_gl.glClear(0x4000 /* COLOR_BUFFER_BIT */);
  r_gl.glClearColor(color[0], color[1], color[2], color[3]);
  r_gl.glColorMask(mask[0], mask[1], mask[2], mask[3]);
  if (scissor) r_gl.glEnable(0x0C11);
  if (fbo) r_gl.glBindFramebuffer(0x8D40, fbo);
}

// Is YouTube on its search page? Asked by a tap on the search box (input.cc) and
// answered from the next frame Cobalt draws. YouTube TV tells the platform
// nothing about its pages, but the search page's text box is unmistakable:
// a flat grey (or, focused, white) bar across the top, page y 48..97 in the
// 1365-wide layout, from x 111 to 866 (signed in, with the left rail) or 908
// (guest, no rail). The home page's box ends at 623, and with the left menu
// open the menu covers x 300. Rows 54 and 91 stay clear of the typed text;
// row 110, just below the box, is the page background.
// Upright in crop mode only about x < 560 is on the screen: points off it are
// skipped, so the home page's shorter box passes too (harmless: tapping it
// leads to the search page anyway), and an unseen SEARCH button is assumed.
std::atomic<int> g_search_probe{0};  // 0 idle, 1 asked, else 2 + LooksLikeSearchPage()

int LooksLikeSearchPage() {  // 0 no, 1 search page, 3 with its SEARCH button
  RootTransform t = {1, 0, 0, 0};
  AppliedRootTransform(&t);
  float m[6];
  RootTransformMatrix(t, m);
  float k = LayoutWidth() / 1365.f;  // page px per design px
  auto panel = [&](float x, float y, int* sx, int* sy) {
    x *= k, y *= k;
    *sx = static_cast<int>(m[0] * x + m[1] * y + m[2]), *sy = static_cast<int>(m[3] * x + m[4] * y + m[5]);
    return *sx >= 0 && *sy >= 0 && *sx < g.w && *sy < g.h;
  };
  auto seen = [&](float x, float y) { int sx, sy; return panel(x, y, &sx, &sy); };
  auto read = [&](float x, float y, uint8_t* out) {
    int sx, sy;
    if (!panel(x, y, &sx, &sy)) return false;
    r_gl.glReadPixels(sx, g.h - 1 - sy, 1, 1, 0x1908 /* GL_RGBA */, 0x1401 /* GL_UNSIGNED_BYTE */, out);
    return true;
  };
  auto diff = [](const uint8_t* a, const uint8_t* b) {
    int d = 0;
    for (int i = 0; i < 3; i++) d = std::max(d, std::abs(int(a[i]) - int(b[i])));
    return d;
  };
  uint8_t box[4], gap[4], c[4];
  if (!read(300, 54, box) || !read(seen(600, 110) ? 600 : 300, 110, gap)) return false;
  if (diff(box, gap) < 16) return false;  // no bar there
  if (std::abs(int(box[0]) - int(box[1])) > 10 || std::abs(int(box[1]) - int(box[2])) > 10) return false;  // not grey
  for (float y : {54.f, 91.f})
    for (float x : {300.f, 450.f, 600.f, 700.f, 780.f, 850.f})
      if (seen(x, y) && (!read(x, y, c) || diff(c, box) > 8)) return false;
  for (float x : {300.f, 850.f})
    if (seen(x, 110) && (!read(x, 110, c) || diff(c, gap) > 8)) return false;
  // The letter grid's SEARCH button (both layouts): x 728..820, y 312..350,
  // grey or (focused) white, with background around it.
  uint8_t btn[4];
  if (!seen(736, 316) && !seen(812, 344)) return 3;
  if (!read(736, 316, btn) || diff(btn, gap) < 16) return 1;
  for (auto xy : {std::make_pair(812.f, 316.f), std::make_pair(736.f, 344.f), std::make_pair(812.f, 344.f)})
    if (!read(xy.first, xy.second, c) || diff(c, btn) > 8) return 1;
  for (auto xy : {std::make_pair(774.f, 302.f), std::make_pair(774.f, 358.f), std::make_pair(722.f, 330.f), std::make_pair(830.f, 330.f)})
    if (!read(xy.first, xy.second, c) || diff(c, gap) > 8) return 1;
  return 3;
}

// Debug builds: input-to-screen latency. input.cc marks the moment it hands
// Cobalt an input (LatencyMark); the frames after it are compared with the
// first one (four rows of pixels, before the remote is drawn), and the first
// that differs is logged with the time it reached the screen.
std::atomic<int64_t> g_lat_mark{0};
std::atomic<int64_t> g_frame_begin{0};  // first GL call of the frame being drawn (debug)

// Debug: the first draw call after a swap marks when Cobalt started drawing
// the next frame.
void ShimDrawArrays(SbGlEnum mode, SbGlInt32 first, SbGlSizei count) {
  if (!g_frame_begin) g_frame_begin = NowUs();
  r_gl.glDrawArrays(mode, first, count);
}
void ShimDrawElements(SbGlEnum mode, SbGlSizei count, SbGlEnum type, const void* indices) {
  if (!g_frame_begin) g_frame_begin = NowUs();
  r_gl.glDrawElements(mode, count, type, indices);
}

uint32_t FrameRowsHash() {
  static std::vector<uint8_t> row;
  row.resize(static_cast<size_t>(g.w) * 4);
  uint32_t h = 2166136261u;
  for (int i = 1; i <= 4; i++) {
    r_gl.glReadPixels(0, g.h * i / 5, g.w, 1, 0x1908 /* GL_RGBA */, 0x1401 /* GL_UNSIGNED_BYTE */, row.data());
    for (uint8_t b : row) h = (h ^ b) * 16777619u;
  }
  return h;
}

// LuneOS's SDL 1.2 runs on SDL 2, which keeps the current window per thread and
// silently refuses to swap on a thread that never made it current through SDL.
// Cobalt does so through EGL, on its own thread, so before that thread's first
// swap tell SDL as well: same window, surface and context. Palm's SDL and
// Lunacy's don't care.
struct {
  void* window = nullptr;
  void* context = nullptr;
  int (*make_current)(void*, void*) = nullptr;
  const char* (*get_error)() = nullptr;
} g_sdl2;

void Sdl2Remember() {  // on the thread that set the video mode
  void* lib = dlopen("libSDL2-2.0.so.0", RTLD_NOW | RTLD_NOLOAD);
  if (!lib) { PLOG("sdl2: not loaded: %s", dlerror()); return; }
  auto window = reinterpret_cast<void* (*)()>(dlsym(lib, "SDL_GL_GetCurrentWindow"));
  auto context = reinterpret_cast<void* (*)()>(dlsym(lib, "SDL_GL_GetCurrentContext"));
  g_sdl2.make_current = reinterpret_cast<int (*)(void*, void*)>(dlsym(lib, "SDL_GL_MakeCurrent"));
  g_sdl2.get_error = reinterpret_cast<const char* (*)()>(dlsym(lib, "SDL_GetError"));
  if (window) g_sdl2.window = window();
  if (context) g_sdl2.context = context();
  PLOG("sdl2: window %p context %p", g_sdl2.window, g_sdl2.context);
}

void Sdl2MakeCurrentHere() {
  static thread_local bool done = false;
  if (done || !g_sdl2.make_current || !g_sdl2.window || !g_sdl2.context) return;
  done = true;
  int rc = g_sdl2.make_current(g_sdl2.window, g_sdl2.context);
  PLOG("sdl2: window made current on thread %ld: %s", (long)syscall(SYS_gettid),
       rc == 0 ? "ok" : g_sdl2.get_error ? g_sdl2.get_error() : "failed");
}

struct WlEglWindow { intptr_t version; int width, height; };  // the start of wayland-egl-backend.h's
std::atomic<bool> g_lune_fitted{false};  // LuneFitTick has run: SDL's size can be trusted
SbEglNativeWindowType g_sdl_native = 0;  // the wl_egl_window SDL made its surface with

// After LuneFitTick SDL knows the window's new size but leaves its
// wl_egl_window, which decides how large the frames are, at the old one.
// Between frames, on the drawing thread.
void Sdl2FitSurface() {
  if (!g_lune_fitted) return;
  static void* sdl = dlopen("libSDL2-2.0.so.0", RTLD_NOW | RTLD_NOLOAD);
  static void* wl = dlopen("libwayland-egl.so.1", RTLD_NOW | RTLD_NOLOAD);
  if (!sdl || !wl || !g_sdl_native || !g_sdl2.window) return;
  static auto get_size = reinterpret_cast<void (*)(void*, int*, int*)>(dlsym(sdl, "SDL_GetWindowSize"));
  static auto resize = reinterpret_cast<void (*)(void*, int, int, int, int)>(dlsym(wl, "wl_egl_window_resize"));
  if (!get_size || !resize) return;
  // SDL_GetWindowSizeInPixels stays at the old size too. The two are the same
  // for a window without SDL_WINDOW_ALLOW_HIGHDPI, which SDL 1.2's never has.
  auto* native = (WlEglWindow*)g_sdl_native;
  int w = 0, h = 0;
  get_size(g_sdl2.window, &w, &h);
  if (native->version != 3 || w <= 0 || h <= 0 || (native->width == w && native->height == h)) return;
  PLOG("sdl2: frames of %dx%d now, were %dx%d", w, h, native->width, native->height);
  resize((void*)g_sdl_native, w, h, 0, 0);
}

SbEglBoolean ShimSwapBuffers(SbEglDisplay dpy, SbEglSurface s) {
  if (s == kStandInPbuffer) return SB_EGL_TRUE;  // as for a real pbuffer: no effect
  if (s != g.cobalt_surf) return r_egl.eglSwapBuffers(dpy, s);
  if (InLuneOS()) Sdl2MakeCurrentHere();
  long n = ++g_swaps;
  static int64_t frames = 0, t0 = 0;
  static int traced = 0;
  if (traced < 3) { traced++; PLOG("egl: swap %d via SDL_GL_SwapBuffers on thread %ld", traced, (long)syscall(SYS_gettid)); }
  ClearLetterboxBars();
  if (g_search_probe == 1) {  // before the remote is drawn over the page
    int v = LooksLikeSearchPage();
    PLOG("display: search page %s", v == 3 ? "showing, with its SEARCH button" : v ? "showing" : "not showing");
    g_search_probe = 2 + v;
  }
  static int64_t lat_at = 0;
  static uint32_t lat_base = 0;
  static int lat_frames = 0;
  static std::string lat_trace;  // per frame: drawing started / swap done, ms after the input
  bool lat_changed = false;
  int64_t frame_begin = g_frame_begin.exchange(0);
  if (g_cfg.debug) {
    if (int64_t m = g_lat_mark.exchange(0)) {
      lat_at = m;
      lat_base = FrameRowsHash();
      lat_frames = 0;
      lat_trace.clear();
    } else if (lat_at) {
      char b[48];
      snprintf(b, sizeof b, " %lld-", (long long)(frame_begin - lat_at) / 1000);
      lat_trace += b;
      lat_frames++;
      lat_changed = FrameRowsHash() != lat_base;
      if (!lat_changed && NowUs() - lat_at > 2000000) {
        PLOG("latency: no change on screen within 2 s (%d frames)", lat_frames);
        lat_at = 0;
      }
    }
  }
  OverlayDraw(g.w, g.h, ScreenRotation());  // on-screen remote, over Cobalt's frame
  if (WantGrab(n)) GrabFrame(n);  // what the user sees
  SDL_GL_SwapBuffers();
  if (InLuneOS()) Sdl2FitSurface();
  if (lat_at && lat_frames) {
    char b[24];
    snprintf(b, sizeof b, "%lld", (long long)(NowUs() - lat_at) / 1000);
    lat_trace += b;
  }
  if (lat_changed) {
    PLOG("latency: input -> screen %lld ms (frame %d after it); frames drawn (ms):%s", (long long)(NowUs() - lat_at) / 1000,
         lat_frames, lat_trace.c_str());
    lat_at = 0;
  }
  // SDL's swap may fail after the card is maximized (stale surface). Consume
  // the error here so Cobalt doesn't see it, and pick up SDL's new surface
  // once its event pump (below) has made it current.
  SbEglInt32 err = r_egl.eglGetError();
  if (err != SB_EGL_SUCCESS) {
    static int logged = 0;
    if (logged++ < 20) PLOG("egl: swap %ld: SDL_GL_SwapBuffers left EGL error 0x%x", n, err);
  }
  InputCollect();  // SDL's event pump must run where the context is current
  RefreshSurface(err != SB_EGL_SUCCESS ? "after a failed swap" : "after event pump");
  ClearNextFrame();
  static bool first = true;
  if (first) { first = false; PLOG("egl: first frame presented"); }
  frames++;
  int64_t now = NowUs();
  if (!t0) t0 = now;
  if (now - t0 >= 30000000) {  // fps line every 30 s while rendering
    PLOG("egl: %.1f fps over the last %.0f s", frames * 1e6 / (now - t0), (now - t0) / 1e6);
    frames = 0;
    t0 = now;
  }
  return SB_EGL_TRUE;
}

// The TouchPad's EGL sub-driver (libeglsubdrv.so) segfaults in
// eglSwapInterval when called from Cobalt's render thread (null + 0x30, seen
// on the device). SDL_GL_SwapBuffers already presents at the display's
// pace, so accept the call and do nothing.
SbEglBoolean ShimSwapInterval(SbEglDisplay, SbEglInt32 interval) {
  static bool logged = false;
  if (!logged) { logged = true; PLOG("egl: eglSwapInterval(%d) accepted, not passed to the driver", interval); }
  return SB_EGL_TRUE;
}

SbEglInt32 ShimGetError() {
  SbEglInt32 e = t_error;
  if (e != SB_EGL_SUCCESS) { t_error = SB_EGL_SUCCESS; return e; }
  return r_egl.eglGetError();
}

const SbGlUInt8* ShimGetString(SbGlEnum name);
SbEglCastsToProperFunctionPointerType ShimGetProcAddress(const char* name);
void TraceEglTable();

// ---------------------------------------------------------------- GLES shims
// GL_UNPACK_ROW_LENGTH / SKIP_ROWS / SKIP_PIXELS are GLES 3 (or
// EXT_unpack_subimage); Cobalt sets them anyway when uploading glyphs into
// its text atlas. The Adreno's GLES 2 driver rejects them, so the upload read
// rows at the wrong stride: images drew, text didn't (the PS Vita port hit
// the same and emulated it). Track them here and repack the pixels.
constexpr SbGlEnum kUnpackRowLength = 0x0CF2, kUnpackSkipRows = 0x0CF3, kUnpackSkipPixels = 0x0CF4,
                   kUnpackAlignment = 0x0CF5;
struct {
  int32_t row_length = 0, skip_rows = 0, skip_pixels = 0, alignment = 4;
} g_unpack;  // render-thread state (Cobalt uses one context)

void ShimPixelStorei(SbGlEnum pname, SbGlInt32 param) {
  switch (pname) {
    case kUnpackRowLength: g_unpack.row_length = param; return;
    case kUnpackSkipRows: g_unpack.skip_rows = param; return;
    case kUnpackSkipPixels: g_unpack.skip_pixels = param; return;
    case kUnpackAlignment: g_unpack.alignment = param; break;
    default: break;
  }
  r_gl.glPixelStorei(pname, param);
}

void ShimGetIntegerv(SbGlEnum pname, SbGlInt32* data) {
  if (data) {
    switch (pname) {
      case kUnpackRowLength: *data = g_unpack.row_length; return;
      case kUnpackSkipRows: *data = g_unpack.skip_rows; return;
      case kUnpackSkipPixels: *data = g_unpack.skip_pixels; return;
      default: break;
    }
  }
  r_gl.glGetIntegerv(pname, data);
}

int BytesPerPixel(SbGlEnum format, SbGlEnum type) {
  if (type == 0x8363 || type == 0x8033 || type == 0x8034) return 2;  // 565, 4444, 5551
  switch (format) {
    case 0x1906: case 0x1909: return 1;           // ALPHA, LUMINANCE
    case 0x190A: return 2;                        // LUMINANCE_ALPHA
    case 0x1907: return 3;                        // RGB
    case 0x1908: case 0x80E1: return 4;           // RGBA, BGRA_EXT
    default: return 0;
  }
}

// Returns a tightly packed copy (alignment 1) when the unpack state needs
// one, else null (upload as is).
std::vector<uint8_t> g_repack;
const void* Repack(int w, int h, SbGlEnum format, SbGlEnum type, const void* pixels, bool* repacked) {
  *repacked = false;
  if (!pixels) return pixels;
  bool custom = (g_unpack.row_length && g_unpack.row_length != w) || g_unpack.skip_rows || g_unpack.skip_pixels;
  if (!custom) return pixels;
  int bpp = BytesPerPixel(format, type);
  if (!bpp) return pixels;
  int row_px = g_unpack.row_length ? g_unpack.row_length : w;
  int a = g_unpack.alignment > 0 ? g_unpack.alignment : 4;
  size_t stride = (size_t(row_px) * bpp + a - 1) / a * a;
  const uint8_t* src = static_cast<const uint8_t*>(pixels) + size_t(g_unpack.skip_rows) * stride +
                       size_t(g_unpack.skip_pixels) * bpp;
  g_repack.resize(size_t(w) * h * bpp);
  for (int y = 0; y < h; y++) memcpy(&g_repack[size_t(y) * w * bpp], src + y * stride, size_t(w) * bpp);
  *repacked = true;
  static int logged = 0;
  if (logged++ < 5) PLOG("gl: repacked %dx%d upload (row length %d, skip %d/%d)", w, h, g_unpack.row_length,
                         g_unpack.skip_rows, g_unpack.skip_pixels);
  return g_repack.data();
}

// Diagnostic: single-channel uploads are (almost always) Skia's glyph atlas.
void LogA8(const char* fn, int x, int y, int w, int h, SbGlEnum format, const void* p) {
  static int logged = 0;
  if ((format != 0x1906 && format != 0x1909) || logged >= 40) return;  // ALPHA, LUMINANCE
  logged++;
  int nz = 0;
  if (p)
    for (int i = 0; i < w * h; i++) nz += static_cast<const uint8_t*>(p)[i] != 0;
  PLOG("gl: %s A8 %dx%d at %d,%d: %s, %d of %d pixels non-zero (row length %d, align %d)", fn, w, h, x, y,
       p ? "data" : "no data", nz, w * h, g_unpack.row_length, g_unpack.alignment);
}

void ShimTexImage2D(SbGlEnum target, SbGlInt32 level, SbGlInt32 ifmt, SbGlSizei w, SbGlSizei h, SbGlInt32 border,
                    SbGlEnum format, SbGlEnum type, const void* pixels) {
  LogA8("glTexImage2D", 0, 0, w, h, format, pixels);
  bool repacked;
  const void* p = Repack(w, h, format, type, pixels, &repacked);
  if (repacked) r_gl.glPixelStorei(kUnpackAlignment, 1);
  r_gl.glTexImage2D(target, level, ifmt, w, h, border, format, type, p);
  if (repacked) r_gl.glPixelStorei(kUnpackAlignment, g_unpack.alignment);
}

void ShimTexSubImage2D(SbGlEnum target, SbGlInt32 level, SbGlInt32 x, SbGlInt32 y, SbGlSizei w, SbGlSizei h,
                       SbGlEnum format, SbGlEnum type, const void* pixels) {
  LogA8("glTexSubImage2D", x, y, w, h, format, pixels);
  bool repacked;
  const void* p = Repack(w, h, format, type, pixels, &repacked);
  if (repacked) r_gl.glPixelStorei(kUnpackAlignment, 1);
  r_gl.glTexSubImage2D(target, level, x, y, w, h, format, type, p);
  if (repacked) r_gl.glPixelStorei(kUnpackAlignment, g_unpack.alignment);
}

// The Adreno 220's GLES 2 compiler accepts default precision statements only
// for float and int; Skia writes "precision mediump sampler2D;" into its
// fragment shaders, which then fail to compile, so nothing Skia draws (all
// text) appeared. GLES 2 already gives samplers a default precision (lowp),
// so those statements are dropped before compiling.
void ShimShaderSource(SbGlUInt32 shader, SbGlSizei count, const SbGlChar* const* strings, const SbGlInt32* lengths) {
  std::string src;
  for (SbGlSizei i = 0; i < count; i++) {
    if (!strings[i]) continue;
    if (lengths && lengths[i] >= 0) src.append(strings[i], lengths[i]);
    else src.append(strings[i]);
  }
  static int rewritten = 0;
  for (size_t pos = 0; (pos = src.find("precision ", pos)) != std::string::npos;) {
    size_t end = src.find(';', pos);
    if (end == std::string::npos) break;
    std::string stmt = src.substr(pos, end - pos);
    if (stmt.find("sampler") != std::string::npos) {
      src.erase(pos, end + 1 - pos);
      rewritten++;
    } else {
      pos = end + 1;
    }
  }
  static bool logged = false;
  if (rewritten && !logged) { logged = true; PLOG("gl: dropping sampler default-precision statements (Adreno 220)"); }
  const SbGlChar* one = src.c_str();
  r_gl.glShaderSource(shader, 1, &one, nullptr);
}

// Diagnostic: log shader compile / program link failures with the driver's
// message (and the shader source), so a GLSL construct the Adreno 220's
// GLES 2 compiler rejects shows up in the log.
void ShimCompileShader(SbGlUInt32 shader) {
  r_gl.glCompileShader(shader);
  SbGlInt32 ok = 1;
  r_gl.glGetShaderiv(shader, 0x8B81 /* COMPILE_STATUS */, &ok);
  static int compiled = 0, failed = 0;
  compiled++;
  if (ok || failed >= 10) return;
  failed++;
  char info[1024] = "", src[4096] = "";
  SbGlSizei n = 0;
  r_gl.glGetShaderInfoLog(shader, sizeof info - 1, &n, info);
  r_gl.glGetShaderSource(shader, sizeof src - 1, &n, src);
  PLOG("gl: shader %u FAILED to compile (shader #%d): %s", shader, compiled, info);
  PLOG("gl: source:\n%s", src);
}

void ShimLinkProgram(SbGlUInt32 program) {
  r_gl.glLinkProgram(program);
  SbGlInt32 ok = 1;
  r_gl.glGetProgramiv(program, 0x8B82 /* LINK_STATUS */, &ok);
  static int failed = 0;
  if (ok || failed >= 10) return;
  failed++;
  char info[1024] = "";
  SbGlSizei n = 0;
  r_gl.glGetProgramInfoLog(program, sizeof info - 1, &n, info);
  PLOG("gl: program %u FAILED to link: %s", program, info);
}

const SbGlUInt8* ShimGetString(SbGlEnum name) {
  // LuneOS's GL bridge passes on the GPU's own version (3.2) but has only the
  // ES 2 calls; its software GL has them, but not all Skia then looks up.
  // Skia uses ES 3's when told of them: say what the app asked for.
  if (InLuneOS()) {
    const char* v = reinterpret_cast<const char*>(r_gl.glGetString(name));
    if (name == SB_GL_VERSION && v && !strncmp(v, "OpenGL ES 3", 11))
      return reinterpret_cast<const SbGlUInt8*>("OpenGL ES 2.0");
    if (name == 0x8B8C /* GL_SHADING_LANGUAGE_VERSION */ && v && strstr(v, "GLSL ES 3"))
      return reinterpret_cast<const SbGlUInt8*>("OpenGL ES GLSL ES 1.00");
  }
  if (name == SB_GL_EXTENSIONS && g_cfg.filter_gl_extensions && !g_extensions.empty())
    return reinterpret_cast<const SbGlUInt8*>(g_extensions.c_str());
  return r_gl.glGetString(name);
}

// Extensions that need no entry points, or whose entry points the driver
// exports, and that Cobalt's renderer / Skia can use. The rest (AMD, QCOM,
// NV_fence, OES_texture_3D, program binaries...) would make Skia look up
// functions it doesn't need, and one missing pointer invalidates its whole
// GL interface (the Vita port hit exactly that).
const char* kKeepExtensions[] = {
    "GL_OES_rgb8_rgba8", "GL_OES_packed_depth_stencil", "GL_OES_depth24", "GL_OES_depth_texture",
    "GL_EXT_texture_format_BGRA8888", "GL_OES_texture_npot", "GL_OES_standard_derivatives",
    "GL_OES_EGL_image", "GL_OES_EGL_image_external", "GL_OES_element_index_uint",
    "GL_OES_fragment_precision_high", "GL_OES_texture_half_float", "GL_OES_texture_half_float_linear",
    "GL_OES_texture_float", "GL_EXT_texture_filter_anisotropic", "GL_OES_compressed_ETC1_RGB8_texture",
    "GL_OES_fbo_render_mipmap",
};

void BuildExtensionList() {
  const char* all = reinterpret_cast<const char*>(r_gl.glGetString(SB_GL_EXTENSIONS));
  if (!all) return;
  std::string a = std::string(" ") + all + " ", kept, dropped;
  std::string hide = "," + g_cfg.gl_hide_extensions + ",";
  for (const char* e : kKeepExtensions) {
    if (hide.find(std::string(",") + e + ",") != std::string::npos) { dropped += std::string(e) + " "; continue; }
    if (a.find(std::string(" ") + e + " ") != std::string::npos) kept += std::string(e) + " ";
  }
  if (!dropped.empty()) PLOG("gl: hidden by config: %s", dropped.c_str());
  g_extensions = kept;
  PLOG("gl: advertising %s", kept.c_str());
}

// ---------------------------------------------------------------- SDL's own EGL calls
// Palm SDL dlopen()s libEGL and looks its functions up with dlsym(). As a
// webOS card, SDL replaces its window surface after launch and swaps the new
// one, which Cobalt never made current (EGL_BAD_SURFACE on every swap, black
// screen). The executable exports dlsym (see Makefile), so libSDL's lookups
// come here: SDL gets wrappers that record the surface it creates, makes
// current and swaps; Cobalt's window handle is then mapped to that surface.
using DlsymFn = void* (*)(void*, const char*);
DlsymFn RealDlsym() {
  static DlsymFn real = reinterpret_cast<DlsymFn>(dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.4"));
  return real;
}

SbEglSurface (*sdl_create_ws)(SbEglDisplay, SbEglConfig, SbEglNativeWindowType, const SbEglInt32*);
SbEglBoolean (*sdl_make_current)(SbEglDisplay, SbEglSurface, SbEglSurface, SbEglContext);
SbEglBoolean (*sdl_swap)(SbEglDisplay, SbEglSurface);
SbEglBoolean (*sdl_destroy_surface)(SbEglDisplay, SbEglSurface);

SbEglConfig g_sdl_cfg = nullptr;  // the config SDL made its window surface with

SbEglSurface SdlCreateWindowSurface(SbEglDisplay d, SbEglConfig c, SbEglNativeWindowType w, const SbEglInt32* a) {
  g_sdl_cfg = c;
  g_sdl_native = w;
  SbEglSurface s = sdl_create_ws(d, c, w, a);
  PLOG("sdl-egl: eglCreateWindowSurface(win %p) -> %p on thread %ld", (void*)w, s, (long)syscall(SYS_gettid));
  if (s) g_sdl_surf = s;
  return s;
}
SbEglBoolean SdlMakeCurrent(SbEglDisplay d, SbEglSurface dr, SbEglSurface rd, SbEglContext c) {
  SbEglBoolean ok = sdl_make_current(d, dr, rd, c);
  static int logged = 0;
  if (logged++ < 20) PLOG("sdl-egl: eglMakeCurrent(%p, ctx %p) = %u on thread %ld", dr, c, ok, (long)syscall(SYS_gettid));
  return ok;
}
SbEglBoolean SdlSwap(SbEglDisplay d, SbEglSurface s) {
  SbEglBoolean ok = sdl_swap(d, s);
  static int logged = 0;
  if (logged++ < 6 || (!ok && logged < 30))
    PLOG("sdl-egl: eglSwapBuffers(%p) = %u (current %p)", s, ok, r_egl.eglGetCurrentSurface(SB_EGL_DRAW));
  return ok;
}
SbEglBoolean SdlDestroySurface(SbEglDisplay d, SbEglSurface s) {
  PLOG("sdl-egl: eglDestroySurface(%p)", s);
  if (s == g_sdl_surf) g_sdl_surf = nullptr;
  return sdl_destroy_surface(d, s);
}

}  // namespace

// RTLD_NEXT means "after the caller", which libc works out from the return
// address. Passing such a lookup on with an ordinary call would make this
// program the caller: Lunacy's preload asking for the next fopen64 got its own
// wrapper back and recursed until the stack ran out. So those jump straight to
// the real dlsym with the caller's registers intact; the rest go to DlsymHook.
extern "C" __attribute__((used, visibility("hidden"))) void* DlsymReal() { return reinterpret_cast<void*>(RealDlsym()); }
extern "C" __attribute__((used, visibility("hidden"))) void* DlsymHook(void* handle, const char* name);
extern "C" __attribute__((visibility("default"), naked)) void* dlsym(void*, const char*) {
  asm("cmn r0, #1\n"  // RTLD_NEXT is -1
      "bne DlsymHook\n"
      "push {r0, r1, r2, lr}\n"  // r2 only keeps the stack 8-aligned
      "bl DlsymReal\n"
      "mov r12, r0\n"
      "pop {r0, r1, r2, lr}\n"
      "bx r12\n");
}

void* DlsymHook(void* handle, const char* name) {
  void* p = RealDlsym()(handle, name);
  if (!p) return p;
#define WRAP(n, store, fn) \
  if (!strcmp(name, n)) { store = reinterpret_cast<decltype(store)>(p); return reinterpret_cast<void*>(fn); }
  WRAP("eglCreateWindowSurface", sdl_create_ws, SdlCreateWindowSurface)
  WRAP("eglMakeCurrent", sdl_make_current, SdlMakeCurrent)
  WRAP("eglSwapBuffers", sdl_swap, SdlSwap)
  WRAP("eglDestroySurface", sdl_destroy_surface, SdlDestroySurface)
#undef WRAP
  return p;
}

namespace {

// ---------------------------------------------------------------- tables
void* Sym(void* lib, const char* name) {
  void* p = nullptr;
  // LuneOS draws a PDK app into a frame of its own, which it turns and scales
  // onto the card: libgles2frame, preloaded, stands in for the few GL calls
  // that takes (glBindFramebuffer(0) is the frame). Asking libGLESv2 itself
  // would miss it and draw where nobody looks, so ask the way a linked app's
  // calls are found.
  if (InLuneOS() && !strncmp(name, "gl", 2)) p = RealDlsym()(RTLD_DEFAULT, name);
  if (!p && lib) p = RealDlsym()(lib, name);
  if (!p && r_egl.eglGetProcAddress) p = reinterpret_cast<void*>(r_egl.eglGetProcAddress(name));
  return p;
}

bool LoadTables() {
  g_egl_lib = dlopen("libEGL.so", RTLD_NOW | RTLD_GLOBAL);
  g_gl_lib = dlopen("libGLESv2.so", RTLD_NOW | RTLD_GLOBAL);
  if (!g_egl_lib || !g_gl_lib) {
    PLOG("gl: dlopen failed: %s", dlerror());
    return false;
  }
  r_egl.eglGetProcAddress = reinterpret_cast<decltype(r_egl.eglGetProcAddress)>(RealDlsym()(g_egl_lib, "eglGetProcAddress"));
  int missing = 0;
  std::string miss;
#define X(n) \
  r_egl.n = reinterpret_cast<decltype(r_egl.n)>(Sym(g_egl_lib, #n)); \
  if (!r_egl.n) { missing++; miss += #n " "; }
#include "egl_members.inc"
#undef X
  PLOG("gl: EGL table: %d of %zu entries missing (EGL 1.5 ones are expected): %s", missing,
       sizeof(SbEglInterface) / sizeof(void*), miss.c_str());
  // EGL 1.5 entries take 64-bit SbEglAttrib, where the device's EGLAttrib is
  // 32-bit: never pass them through even if a driver exported them.
  r_egl.eglCreateSync = nullptr; r_egl.eglDestroySync = nullptr; r_egl.eglClientWaitSync = nullptr;
  r_egl.eglGetSyncAttrib = nullptr; r_egl.eglCreateImage = nullptr; r_egl.eglDestroyImage = nullptr;
  r_egl.eglGetPlatformDisplay = nullptr; r_egl.eglCreatePlatformWindowSurface = nullptr;
  r_egl.eglCreatePlatformPixmapSurface = nullptr; r_egl.eglWaitSync = nullptr;
  missing = 0;
  miss.clear();
#define X(n) \
  r_gl.n = reinterpret_cast<decltype(r_gl.n)>(Sym(g_gl_lib, #n)); \
  if (!r_gl.n) { missing++; if (missing <= 12) miss += #n " "; }
#include "gles_members.inc"
#undef X
  PLOG("gl: GLES table: %d of %zu entries missing (ES3-only ones are expected), e.g. %s", missing,
       sizeof(SbGlesInterface) / sizeof(void*), miss.c_str());

  g_egl = r_egl;
  g_egl.eglGetDisplay = ShimGetDisplay;
  g_egl.eglInitialize = ShimInitialize;
  g_egl.eglTerminate = ShimTerminate;
  g_egl.eglChooseConfig = ShimChooseConfig;
  g_egl.eglCreateWindowSurface = ShimCreateWindowSurface;
  g_egl.eglCreatePbufferSurface = ShimCreatePbufferSurface;
  g_egl.eglDestroySurface = ShimDestroySurface;
  g_egl.eglCreateContext = ShimCreateContext;
  g_egl.eglDestroyContext = ShimDestroyContext;
  g_egl.eglSwapBuffers = ShimSwapBuffers;
  g_egl.eglGetError = ShimGetError;
  g_egl.eglGetProcAddress = ShimGetProcAddress;
  g_egl.eglSwapInterval = ShimSwapInterval;
  g_egl.eglMakeCurrent = ShimMakeCurrent;
  g_egl.eglQuerySurface = ShimQuerySurface;
  g_egl.eglSurfaceAttrib = ShimSurfaceAttrib;
  g_gl = r_gl;
  g_gl.glGetString = ShimGetString;
  g_gl.glPixelStorei = ShimPixelStorei;
  g_gl.glGetIntegerv = ShimGetIntegerv;
  g_gl.glTexImage2D = ShimTexImage2D;
  g_gl.glTexSubImage2D = ShimTexSubImage2D;
  g_gl.glCompileShader = ShimCompileShader;
  g_gl.glShaderSource = ShimShaderSource;
  g_gl.glLinkProgram = ShimLinkProgram;
  if (g_cfg.debug) {
    g_gl.glDrawArrays = ShimDrawArrays;
    g_gl.glDrawElements = ShimDrawElements;
  }
  if (g_cfg.egl_trace) TraceEglTable();
  return true;
}

SbEglCastsToProperFunctionPointerType ShimGetProcAddress(const char* name) {
  void* p = nullptr;
  if (!name) return nullptr;
  // Our own shims first, so Cobalt can't sidestep them through a lookup.
  static const struct { const char* n; void* f; } kOwn[] = {
      {"eglGetDisplay", (void*)ShimGetDisplay}, {"eglInitialize", (void*)ShimInitialize},
      {"eglTerminate", (void*)ShimTerminate}, {"eglChooseConfig", (void*)ShimChooseConfig},
      {"eglCreateWindowSurface", (void*)ShimCreateWindowSurface}, {"eglDestroySurface", (void*)ShimDestroySurface},
      {"eglCreatePbufferSurface", (void*)ShimCreatePbufferSurface},
      {"eglCreateContext", (void*)ShimCreateContext}, {"eglDestroyContext", (void*)ShimDestroyContext},
      {"eglSwapBuffers", (void*)ShimSwapBuffers}, {"eglGetError", (void*)ShimGetError},
      {"eglGetProcAddress", (void*)ShimGetProcAddress}, {"glGetString", (void*)ShimGetString},
      {"eglSwapInterval", (void*)ShimSwapInterval}, {"glPixelStorei", (void*)ShimPixelStorei},
      {"glGetIntegerv", (void*)ShimGetIntegerv}, {"glTexImage2D", (void*)ShimTexImage2D},
      {"glTexSubImage2D", (void*)ShimTexSubImage2D}, {"glCompileShader", (void*)ShimCompileShader}, {"glShaderSource", (void*)ShimShaderSource},
      {"glLinkProgram", (void*)ShimLinkProgram}, {"eglMakeCurrent", (void*)ShimMakeCurrent},
      {"eglQuerySurface", (void*)ShimQuerySurface}, {"eglSurfaceAttrib", (void*)ShimSurfaceAttrib},
  };
  for (auto& o : kOwn)
    if (!strcmp(o.n, name)) p = o.f;
  if (!p) p = Sym(!strncmp(name, "egl", 3) ? g_egl_lib : g_gl_lib, name);
  static int logged = 0;
  if (g_cfg.gl_trace || (!p && logged < 60)) {
    logged++;
    PLOG("gl: getProcAddress(%s) -> %s", name, p ? "ok" : "MISSING");
  }
  return reinterpret_cast<SbEglCastsToProperFunctionPointerType>(p);
}

// ---------------------------------------------------------------- EGL call trace
// Every EGL entry Cobalt gets can be wrapped to log its calls (thread, name,
// arguments as words, result), so a crash inside the driver names the call
// that led there. Only the first kTraceCalls calls: Cobalt makes its context
// current every frame.
constexpr int kTraceCalls = 300;
std::atomic<int> g_trace_n{0};
const char* g_trace_names[64];
void* g_trace_real[64];

template <typename T> unsigned long Word(T v) {
  if constexpr (std::is_pointer_v<T>) return reinterpret_cast<unsigned long>(v);
  else return static_cast<unsigned long>(v);
}

template <int I, typename R, typename... A>
R Traced(A... a) {
  int n = g_trace_n++;
  bool log = n < kTraceCalls;
  if (log) {
    char args[160] = "";
    size_t used = 0;
    ((used += snprintf(args + used, used < sizeof args ? sizeof args - used : 0, "%lx ", Word(a))), ...);
    PLOG("egl> [%ld] %s(%s)", (long)syscall(SYS_gettid), g_trace_names[I], args);
  }
  auto f = reinterpret_cast<R (*)(A...)>(g_trace_real[I]);
  if constexpr (std::is_void_v<R>) {
    f(a...);
  } else {
    R r = f(a...);
    if (log) PLOG("egl< %s = %lx", g_trace_names[I], Word(r));
    return r;
  }
}

template <int I, typename R, typename... A>
auto MakeTraced(R (*f)(A...), const char* name) -> R (*)(A...) {
  static_assert(I < 64, "trace slots");
  if (!f) return nullptr;
  g_trace_real[I] = reinterpret_cast<void*>(f);
  g_trace_names[I] = name;
  return &Traced<I, R, A...>;
}

void TraceEglTable() {
#define X(n) g_egl.n = MakeTraced<__COUNTER__ - kCounterBase>(g_egl.n, #n);
  constexpr int kCounterBase = __COUNTER__ + 1;
#include "egl_members.inc"
#undef X
}

}  // namespace

// ---------------------------------------------------------------- display init
bool DisplayInit() {
  PDL_Err pe = PDL_Init(0);
  if (SDL_Init(SDL_INIT_VIDEO) != 0) {
    PLOG("display: SDL_Init failed: %s", SDL_GetError());
    return false;
  }
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
  SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
  SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);
  // SDL_FULLSCREEN matters for a card app: the Warzone 2100 / emu7800 PDK
  // ports found GL needs SDL_OPENGL | SDL_FULLSCREEN after PDL_Init.
  // 0 x 0 is the device's own screen: what every real webOS device gets.
  // Lunacy (webOS on Android) calls that a TouchPad's
  // 1024 x 768 whatever the Android screen is, but shows any size an app asks
  // for, scaled to fit. Its screens are mostly wide and YouTube's page is
  // always 16:9, so there we ask for that: the page then fills the picture
  // (LayoutWidth() == g.w), as large as the screen can show it whole.
  // LuneOS's phones and tablets likewise.
  int mode_w = 0, mode_h = 0;
  if (InLunacy() || InLuneOS()) mode_w = 1366, mode_h = 768;
  SDL_Surface* screen = SDL_SetVideoMode(mode_w, mode_h, 32, SDL_OPENGL | SDL_FULLSCREEN);
  if (!screen) {
    PLOG("display: SetVideoMode with stencil failed (%s), retrying without", SDL_GetError());
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);
    screen = SDL_SetVideoMode(mode_w, mode_h, 32, SDL_OPENGL | SDL_FULLSCREEN);
  }
  if (!screen) {
    PLOG("display: SDL_SetVideoMode failed: %s", SDL_GetError());
    return false;
  }
  g.w = screen->w;
  g.h = screen->h;
  SDL_ShowCursor(SDL_DISABLE);
  if (InLuneOS()) Sdl2Remember();
  if (!LoadTables()) return false;

  g.dpy = r_egl.eglGetCurrentDisplay();
  g.ctx = r_egl.eglGetCurrentContext();
  g.surf = r_egl.eglGetCurrentSurface(SB_EGL_DRAW);
  g.cobalt_surf = g.surf;
  r_egl.eglQueryContext(g.dpy, g.ctx, SB_EGL_CONFIG_ID, &g.cfg_id);
  SbEglConfig cfgs[64];
  SbEglInt32 n = 0;
  r_egl.eglGetConfigs(g.dpy, cfgs, 64, &n);
  for (int i = 0; i < n; i++)
    if (ConfigId(cfgs[i]) == g.cfg_id) g.cfg = cfgs[i];
  // LuneOS's GL bridge doesn't answer eglQueryContext(EGL_CONFIG_ID).
  if (!g.cfg && g_sdl_cfg) {
    g.cfg = g_sdl_cfg;
    g.cfg_id = ConfigId(g.cfg);
  }
  PLOG("display: %dx%d PDL_Init=%d dpy=%p ctx=%p surf=%p config=%d (%s)", g.w, g.h, pe, g.dpy, g.ctx, g.surf,
       g.cfg_id, g.cfg ? "found" : "NOT FOUND");
  PLOG("gl: %s / %s / %s", r_gl.glGetString(0x1F00), r_gl.glGetString(0x1F01), r_gl.glGetString(SB_GL_VERSION));
  if (!g.dpy || !g.ctx || !g.surf || !g.cfg) return false;
  BuildExtensionList();

  // Black screen right away, then hand the context over to Cobalt's render
  // thread (it makes it current there).
  r_gl.glClearColor(0, 0, 0, 1);
  r_gl.glClear(SB_GL_COLOR_BUFFER_BIT);
  SDL_GL_SwapBuffers();
  // Lunacy's EGL refuses to release it, and LuneOS's left an error at the
  // config query above. Harmless, but none must stay pending: Cobalt aborts on
  // whatever its first eglGetError returns.
  bool released = r_egl.eglMakeCurrent(g.dpy, nullptr, nullptr, nullptr);
  SbEglInt32 e = r_egl.eglGetError();
  if (!released || e != SB_EGL_SUCCESS)
    PLOG("egl: %s, error 0x%x (ignored)", released ? "context released" : "releasing the context failed", e);
  return true;
}

// LuneOS: the card is as large as LuneOS makes it: between its status bar and
// its gesture area (pdk.env asks for that instead of the whole screen), smaller
// for a notification, and its own shape when minimized. SDL 2 draws the first
// size right, but then goes back to calling the window as large as SDL 1.2
// made it (1024x768), and that kind of window can't be resized. So tell it once
// what it is drawing, and that the size may change; from then on Sdl2FitSurface
// follows it, and libgles2frame turns and scales the picture into the frames in
// its own proportions. On the thread that pumps SDL.
void LuneFitTick() {
  if (g_lune_fitted || g_swaps < 3 || !g_sdl2.window || !g_sdl_native) return;
  static void* lib = dlopen("libSDL2-2.0.so.0", RTLD_NOW | RTLD_NOLOAD);
  if (!lib) return;
  static auto flags = reinterpret_cast<uint32_t (*)(void*)>(dlsym(lib, "SDL_GetWindowFlags"));
  static auto set_full = reinterpret_cast<int (*)(void*, uint32_t)>(dlsym(lib, "SDL_SetWindowFullscreen"));
  static auto set_size = reinterpret_cast<void (*)(void*, int, int)>(dlsym(lib, "SDL_SetWindowSize"));
  static auto set_resizable = reinterpret_cast<void (*)(void*, int)>(dlsym(lib, "SDL_SetWindowResizable"));
  if (!flags || !set_full || !set_size || !set_resizable) return;
  auto* native = (WlEglWindow*)g_sdl_native;
  if (native->version != 3 || native->width <= 0 || native->height <= 0) return;
  int w = native->width, h = native->height;
  if (flags(g_sdl2.window) & 1 /* SDL_WINDOW_FULLSCREEN */) set_full(g_sdl2.window, 0);  // no size changes in it
  set_resizable(g_sdl2.window, 1);
  set_size(g_sdl2.window, w, h);
  PLOG("sdl2: window is %dx%d", w, h);
  g_lune_fitted = true;
}

// The screen may time out and sleep as usual, except while a video plays.
// webOS never dims a full-screen PDK app by default (PDK dev guide, "Display
// access"; LunaSysMgr logs a pushDNAST for the window), so the first frame
// turns the timeout back on: g_timeout_blocked starts true to match.
// LunaSysMgr counts "don't time out" requests (pushDNAST): blocking it for
// the app's whole life leaked one if the window opened while the screen was
// off and locked (pushed twice, popped once on close), and the screen then
// never slept again until a reboot. Blocking only while a video plays drops
// the request on the first frame, and we let go of it before quitting.
// Blocked as soon as frames move; released 10 s after they stop, so a
// quality change or the gap to the next autoplay video doesn't toggle it
// (webOS counts its timeout from the release).
// PDL calls run on the render thread, beside SDL's event pump.
namespace {
std::atomic<bool> g_timeout_blocked{true};  // shutdown reads it from the main thread
int64_t g_moving_us = 0;  // last time frames were moving
}  // namespace

void ScreenTimeoutApply() {
  int64_t now = NowUs();
  if (PlayerFramesMoving()) g_moving_us = now;
  // Not while music mode plays on behind a dark screen: a wake to the lock
  // screen would then never time out again.
  bool want = !MusicPlayingOn() && g_moving_us && now - g_moving_us < 10000000;
  if (want == g_timeout_blocked) return;
  g_timeout_blocked = want;
  PDL_Err r = PDL_ScreenTimeoutEnable(want ? PDL_FALSE : PDL_TRUE);
  PLOG("display: screen timeout %s (PDL %d)", want ? "blocked: video playing" : "allowed", (int)r);
}

void DisplayShutdown() {
  if (g_timeout_blocked.exchange(false)) PDL_ScreenTimeoutEnable(PDL_TRUE);
  PDL_Quit();
  SDL_Quit();
}

long DisplaySwapCount() { return g_swaps; }
const SbGlesInterface* RealGles() { return &r_gl; }
bool GlContextCurrent() {
  if (g_stand_in) return t_has_ctx;  // EGL would say yes on every thread
  return r_egl.eglGetCurrentContext && r_egl.eglGetCurrentContext() != nullptr;
}
// YouTube's TV page is always 16:9: laid out in an upright 768x1024 window
// it draws a 768x432 band and leaves the rest black (tried on the Go). So
// the page keeps its landscape layout in every orientation.
int LayoutWidth() { return g_cfg.ui_fit == "crop" ? (g.h * 16 + 8) / 9 : g.w; }
int LayoutHeight() { return g.h; }

// ---------------------------------------------------------------- rotation
// The PDK hands a full-screen app the panel in its native landscape and never
// turns it: the app follows the device itself. The PDL orientation sensor
// (webOS 3) says which edge is down; the picture is then turned by quarter
// turns: Cobalt's page through its root transform (one matrix, no extra
// pass), the remote and popups in their own shaders, touches back the other
// way. YouTube's TV page stays 16:9: upright, it is fitted to the width.
// webOS is told too (PDL_SetOrientation), so its keyboard and banners turn.
namespace {
std::atomic<int> g_rot{0};          // quarter turns, screen -> panel
std::atomic<int> g_rot_forced{-1};  // debug override
int g_rot_sensor = 0;               // render thread: what the sensor last said
}  // namespace

int ScreenRotation() { return g_rot; }
int DisplayWidth() { return g_rot & 1 ? g.h : g.w; }
int DisplayHeight() { return g_rot & 1 ? g.w : g.h; }

// rot 1 = a quarter turn clockwise: the screen's top edge is the panel's right.
void ScreenToPanel(int rot, float x, float y, float* px, float* py) {
  switch (rot & 3) {
    case 0: *px = x; *py = y; break;
    case 1: *px = g.w - y; *py = x; break;
    case 2: *px = g.w - x; *py = g.h - y; break;
    default: *px = y; *py = g.h - x; break;
  }
}
void PanelToScreen(int rot, float px, float py, float* x, float* y) {
  switch (rot & 3) {
    case 0: *x = px; *y = py; break;
    case 1: *x = py; *y = g.w - px; break;
    case 2: *x = g.w - px; *y = g.h - py; break;
    default: *x = g.h - py; *y = px; break;
  }
}

void ForceRotation(int rot) {
  g_rot_forced = rot < 0 ? -1 : rot & 3;
  PLOG("display: rotation %s", rot < 0 ? "follows the sensor" : "forced");
}

void OrientationPoll() {
  using EnableFn = PDL_Err (*)(PDL_SensorType, PDL_bool);
  using PollFn = PDL_Err (*)(PDL_SensorType, PDL_SensorEvent*);
  using SetFn = PDL_Err (*)(PDL_Orientation);
  static PollFn poll = nullptr;
  static SetFn set_orientation = nullptr;
  static bool tried = false;
  if (!tried) {  // looked up, not linked: older libpdl builds lack the sensor calls
    tried = true;
    if (g_cfg.rotate) {
      auto enable = reinterpret_cast<EnableFn>(RealDlsym()(RTLD_DEFAULT, "PDL_EnableSensor"));
      poll = reinterpret_cast<PollFn>(RealDlsym()(RTLD_DEFAULT, "PDL_PollSensor"));
      set_orientation = reinterpret_cast<SetFn>(RealDlsym()(RTLD_DEFAULT, "PDL_SetOrientation"));
      PDL_Err e = enable && poll ? enable(PDL_SENSOR_ORIENTATION, PDL_TRUE) : PDL_ECONNECTION;
      PLOG("display: orientation sensor %s (%d)", e == PDL_NOERROR ? "on" : "unavailable", (int)e);
      if (e != PDL_NOERROR) poll = nullptr;
    }
  }
  PDL_SensorEvent ev;
  for (int i = 0; poll && i < 8 && poll(PDL_SENSOR_ORIENTATION, &ev) == PDL_NOERROR && ev.type != PDL_SENSOR_NONE;
       i++) {
    // Which edge is down; face up/down and unknown keep the last one.
    int o = ev.orientation.orientation, r = -1;
    switch (o) {
      case PDL_SENSOR_ORIENTATION_NORMAL: r = g_cfg.rot_normal; break;
      // (on the TouchPad Go, left side down = a quarter turn clockwise)
      case PDL_SENSOR_ORIENTATION_LEFT_SIDE_DOWN: r = g_cfg.rot_normal + 1; break;
      case PDL_SENSOR_ORIENTATION_UP_SIDE_DOWN: r = g_cfg.rot_normal + 2; break;
      case PDL_SENSOR_ORIENTATION_RIGHT_SIDE_DOWN: r = g_cfg.rot_normal + 3; break;
      default: break;
    }
    PLOG("display: orientation sensor says %d%s", o, r < 0 ? " (kept)" : "");
    if (r >= 0) g_rot_sensor = r & 3;
  }
  int want = g_rot_forced >= 0 ? g_rot_forced.load() : g_rot_sensor;
  if (want == g_rot) return;
  g_rot = want;
  PLOG("display: screen turned: rotation %d (%dx%d)", want, DisplayWidth(), DisplayHeight());
  if (set_orientation) {
    // PDL_ORIENTATION_n: the system's keyboard and banners, n quarter turns
    // from the panel's native landscape (see rot_pdl in config.cc).
    // PDL counts its quarter turns the other way round (the Go showed the
    // keyboard upside down in portrait with the same number).
    int pdl = (4 - want + g_cfg.rot_pdl) & 3;
    PDL_Err e = set_orientation(static_cast<PDL_Orientation>(pdl));
    PLOG("display: PDL_SetOrientation(%d) = %d", pdl, (int)e);
  }
  g_last_input_us = NowUs();  // frames soon, so the turn shows
}

// Page -> screen transform (screen = s * page + offset), the same rules in
// both orientations:
//  - full-screen video, the user's widescreen choice, or ui_fit=letterbox
//    held upright: the whole 16:9 page fitted to the screen width, with bars
//    above and below;
//  - crop mode otherwise: the page fills the screen's height, zoomed a little
//    more (crop_zoom) and shifted up/left so YouTube's left menu and the
//    account icon sit near the screen's corner; the right side falls off.
//    Upright that leaves about 40% of the page's width, but YouTube keeps
//    the focused tile at the left of each row, so it stays in view.
// Then turned onto the panel by the rotation.
// (Formerly held off during start-up to dodge a doubled transform; the real
// cause was the browser thread's query, see extensions.cc.)
constexpr long kTransformAfterSwaps = 0;
bool TransformAllowed() { return g_swaps >= kTransformAfterSwaps; }

bool WantedRootTransform(RootTransform* t) {
  *t = {1, 0, 0, g_rot};
  if (!TransformAllowed()) return false;
  float sw = DisplayWidth(), sh = DisplayHeight(), pw = LayoutWidth(), ph = LayoutHeight();
  bool crop = LayoutWidth() != g.w && !PlayerVideoActive() && !OverlayWidescreen();
  if (crop) {
    float k = sh / ph;  // fill the height: 1 in landscape
    t->s = (g_cfg.crop_zoom > 1.f ? g_cfg.crop_zoom : 1.f) * k;
    t->ox = -g_cfg.crop_left * k;
    t->oy = sh - ph * t->s;  // the page's bottom edge stays on the screen's
  } else if ((t->rot & 1) || LayoutWidth() != g.w) {
    t->s = sw / pw;
    t->oy = (sh - ph * t->s) / 2;
  }
  return t->rot != 0 || t->s != 1 || t->ox != 0 || t->oy != 0;
}

void RootTransformMatrix(const RootTransform& t, float m[6]) {
  // screen (x, y) = (s px + ox, s py + oy), then ScreenToPanel
  float s = t.s;
  switch (t.rot & 3) {
    case 0: m[0] = s, m[1] = 0, m[2] = t.ox, m[3] = 0, m[4] = s, m[5] = t.oy; break;
    case 1: m[0] = 0, m[1] = -s, m[2] = g.w - t.oy, m[3] = s, m[4] = 0, m[5] = t.ox; break;
    case 2: m[0] = -s, m[1] = 0, m[2] = g.w - t.ox, m[3] = 0, m[4] = -s, m[5] = g.h - t.oy; break;
    default: m[0] = 0, m[1] = s, m[2] = t.oy, m[3] = -s, m[4] = 0, m[5] = g.h - t.ox; break;
  }
}

// What Cobalt was last told by RenderRootTransform. Cobalt asks only now and
// then (not every frame), so the bars and touch mapping follow this, not the
// current video state.
pthread_mutex_t g_xf_mu = PTHREAD_MUTEX_INITIALIZER;
RootTransform g_applied = {1, 0, 0, 0};
bool g_applied_on = false;
void NoteRootTransform(bool on, const RootTransform& t) {
  pthread_mutex_lock(&g_xf_mu);
  bool changed = on != g_applied_on ||
                 (on && (t.s != g_applied.s || t.ox != g_applied.ox || t.oy != g_applied.oy || t.rot != g_applied.rot));
  g_applied_on = on;
  if (on) g_applied = t;
  pthread_mutex_unlock(&g_xf_mu);
  if (changed) {
    if (on) PLOG("display: page transform scale %.3f offset %.1f,%.1f rotation %d (swap %ld)", t.s, t.ox, t.oy, t.rot, (long)g_swaps);
    else PLOG("display: page transform off (swap %ld)", (long)g_swaps);
  }
}
bool AppliedRootTransform(RootTransform* t) {
  pthread_mutex_lock(&g_xf_mu);
  bool on = g_applied_on;
  if (on) *t = g_applied;
  pthread_mutex_unlock(&g_xf_mu);
  return on;
}
// Cobalt asks for the page transform only when it has a new frame to lay
// out, so after the user switches crop <-> widescreen on a still page,
// window-size events make it lay out and ask again.
void RequestPageTransformUpdate() {
  if (!g_window.magic) return;
  SbEventWindowSizeChangedData d = {};
  d.window = &g_window;
  SbWindowGetSize(&g_window, &d.size);
  // Cobalt ignores a size it already has, so nudge it by a pixel and back.
  d.size.height -= 1;
  SendEvent(kSbEventTypeWindowSizeChanged, &d);
  d.size.height += 1;
  SendEvent(kSbEventTypeWindowSizeChanged, &d);
}
void AskSearchPage() { g_search_probe = 1; }
void LatencyMark() {
  if (g_cfg.debug) g_lat_mark = NowUs();
}
int SearchPageAnswer() {
  int v = g_search_probe;
  if (v < 2) return -1;
  g_search_probe = 0;
  return v - 2;
}
SbWindow CurrentWindow() { return g_window.magic ? &g_window : kSbWindowInvalid; }

// ---------------------------------------------------------------- Starboard API
extern "C" {
const SbEglInterface* SbGetEglInterface() {
  SbPlatformNoteCall("SbGetEglInterface", "");
  return &g_egl;
}
const SbGlesInterface* SbGetGlesInterface() { return &g_gl; }

void SbWindowSetDefaultOptions(SbWindowOptions* options) {
  if (!options) return;
  memset(options, 0, sizeof *options);
  options->size.width = LayoutWidth();
  options->size.height = g.h;
  options->size.video_pixel_ratio = 1.f;
  options->windowed = false;
}
SbWindow SbWindowCreate(const SbWindowOptions* options) {
  PLOG("window: SbWindowCreate(%dx%d) -> %dx%d full screen", options ? options->size.width : 0,
       options ? options->size.height : 0, g.w, g.h);
  SbPlatformNoteCall("SbWindowCreate", "");
  g_window.magic = 0x57454253;
  return &g_window;
}
bool SbWindowDestroy(SbWindow window) {
  if (window != &g_window) return false;
  PLOG("window: SbWindowDestroy");
  g_window.magic = 0;
  return true;
}
bool SbWindowGetSize(SbWindow window, SbWindowSize* size) {
  if (window != &g_window || !size) return false;
  size->width = LayoutWidth();
  size->height = LayoutHeight();
  size->video_pixel_ratio = 1.f;
  return true;
}
float SbWindowGetDiagonalSizeInInches(SbWindow) { return 9.7f; }
void* SbWindowGetPlatformHandle(SbWindow window) {
  // Cobalt passes this to eglCreateWindowSurface, which maps it to SDL's
  // surface anyway; it only has to be non-null.
  return window == &g_window ? static_cast<void*>(&g_window) : nullptr;
}
}  // extern "C"
