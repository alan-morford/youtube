// On-screen remote control, drawn over Cobalt's frame just before each swap.
//
// Styled after the phone remote the user picked (remote.png in the repo
// root): a dark panel with a large touchpad (chevrons at its edges, a light
// OK button in the middle), Back and widescreen pills under it, and a media row
// (previous video, captions, pause/play, music mode, next video). A down arrow on top of
// the remote hides it; a remote button in the bottom-right corner, shown only
// while the remote is hidden, brings it back (remembered in <data>/remote.txt).
// While shown, touches on the remote become remote keys; everything else
// still goes to the page (tap = click, swipe = D-pad).
//
// The design is laid out in the reference image's pixels (346x472) and drawn
// scaled by kScale into the bottom-right of the 1024x768 screen; the page is
// cropped on the right (ui_fit=crop), so YouTube's left menu stays uncovered.
// Everything here is in screen px as the user holds the device; the shaders
// turn it onto the panel (u_rot).
#include <math.h>
#include <pthread.h>
#include <string.h>

#include <algorithm>
#include <atomic>
#include <string>
#include <vector>

#include "overlay.h"
#include "platform.h"
#include "starboard/gles.h"
#include "starboard/key.h"

namespace {

// ---- layout, in reference-image pixels
constexpr float kScale = 0.76f;
constexpr float kDesignW = 346, kDesignH = 472;
constexpr float kTop = -40;  // header strip above the touchpad: the hide arrow
constexpr float kMargin = 10;  // screen px from the right/bottom edges
// Where the remote goes on a W x H screen (each thread sets its own: the
// render thread draws, the main thread hit-tests).
thread_local float kOriginX = 0, kOriginY = 0;  // screen px of design (0, kTop)
thread_local float kShowX = 980, kShowY = 724;  // show button center
void Layout(float w, float h) {
  kOriginX = w - kMargin - kDesignW * kScale;
  kOriginY = h - kMargin - (kDesignH - kTop) * kScale;
  kShowX = w - 44;
  kShowY = h - 44;
}
float X(float x) { return kOriginX + x * kScale; }
float Y(float y) { return kOriginY + (y - kTop) * kScale; }
float S(float v) { return v * kScale; }

struct Box { float x0, y0, x1, y1, r; };
constexpr Box kPad = {6, 6, 340, 336, 18};       // touchpad
constexpr float kPadCx = 173, kPadCy = 171;      // its OK button
constexpr float kOkR = 27, kOkHitR = 46;
constexpr Box kBackPill = {6, 357, 167, 404, 23.5f};
constexpr Box kWidePill = {176, 357, 340, 404, 23.5f};
constexpr float kMediaY = 440;
struct Button { OverlayKey key; float x, r; bool disc; };
const Button kMedia[] = {
    // evenly spaced from the touchpad's left edge to its right one, so the
    // middle button sits under OK, on the remote's center line
    {kOverlayPrevious, 32, 26, true},
    {kOverlayCaptions, 102.5f, 26, true},
    {kOverlayPause, kPadCx, 26, true},
    {kOverlayMusic, 243.5f, 26, true},
    {kOverlayNext, 314, 26, true},
};
constexpr float kHideX = 173, kHideY = -18;  // the hide arrow (design px)

constexpr float kShowR = 30;  // show button radius (screen px)

// First run (no remote.txt yet): remote minimized, and the whole page shown,
// so sign-in's QR code and the account buttons on the right are visible.
std::atomic<bool> g_visible{false};
std::atomic<bool> g_widescreen{true};  // whole 16:9 page, letterboxed
std::atomic<bool> g_music{false};      // music mode
std::atomic<int> g_pressed{-1};  // OverlayKey currently held, or -1
std::atomic<bool> g_toggle_pressed{false};
bool g_loaded = false;

void LoadState() {
  if (g_loaded) return;
  g_loaded = true;
  if (FILE* f = fopen((g_cfg.data + "/remote.txt").c_str(), "r")) {
    int v = 1, w = 0, m = 0;  // (before music mode the file had two numbers)
    int n = fscanf(f, "%d %d %d", &v, &w, &m);
    if (n >= 1) g_visible = v != 0;
    if (n >= 2) g_widescreen = w != 0;
    if (n >= 3) g_music = m != 0;
    fclose(f);
  }
}

void SaveState() {
  if (FILE* f = fopen((g_cfg.data + "/remote.txt").c_str(), "w")) {
    fprintf(f, "%d %d %d\n", g_visible ? 1 : 0, g_widescreen ? 1 : 0, g_music ? 1 : 0);
    fclose(f);
  }
}

// ---------------------------------------------------------------- GL drawing
// Every shape is a quad whose fragment shader computes the distance to the
// shape's edge (rounded box, line segment, arc) and fades the last pixel, so
// edges are anti-aliased: the GPU has no multisampling here.
const SbGlesInterface* gl;
uint32_t g_prog = 0;
int32_t g_loc_color = -1, g_loc_screen = -1, g_loc_center = -1, g_loc_shape = -1, g_loc_shape2 = -1, g_loc_ext = -1,
        g_loc_rot = -1;
// Screen -> panel in clip space, (x', y') = (r0 x + r1 y, r2 x + r3 y), for
// ScreenToPanel's quarter turns (clip y points up).
float g_rot_m[4] = {1, 0, 0, 1};
void Rotation(int rot) {
  static const float kM[4][4] = {{1, 0, 0, 1}, {0, 1, -1, 0}, {-1, 0, 0, -1}, {0, -1, 1, 0}};
  memcpy(g_rot_m, kM[rot & 3], sizeof g_rot_m);
}
float g_color[4] = {1, 1, 1, 1};

uint32_t Compile(uint32_t type, const char* src) {
  uint32_t s = gl->glCreateShader(type);
  gl->glShaderSource(s, 1, &src, nullptr);
  gl->glCompileShader(s);
  int32_t ok = 0;
  gl->glGetShaderiv(s, 0x8B81 /* COMPILE_STATUS */, &ok);
  if (!ok) {
    char log[512] = "";
    gl->glGetShaderInfoLog(s, sizeof log, nullptr, log);
    PLOG("overlay: shader compile failed: %s", log);
  }
  return s;
}

bool InitProgram() {
  if (g_prog) return true;
  const char* vs =
      // The quad-local position travels as 0..1 (v_uv): negative varyings
      // came out clamped to 0 on the Adreno 220, cutting every shape in half.
      // u_rot turns the upright screen onto the panel (see Rotation).
      "attribute vec2 a_pos; uniform vec2 u_screen; uniform vec2 u_center; uniform vec2 u_ext; uniform vec4 u_rot;"
      " varying vec2 v_uv;"
      "void main() { v_uv = (a_pos - u_center) / u_ext * 0.5 + 0.5;"
      " vec2 n = vec2(a_pos.x / u_screen.x * 2.0 - 1.0, 1.0 - a_pos.y / u_screen.y * 2.0);"
      " gl_Position = vec4(dot(u_rot.xy, n), dot(u_rot.zw, n), 0.0, 1.0); }";
  // u_shape2: x = kind (0 box, 1 segment, 2 arc), y = outline half width (0 = filled), z = segment half width
  // box: u_shape = (half w, half h, corner radius)   segment: u_shape = (ax, ay, bx, by)
  // arc ("C", open toward +x): u_shape = (radius, half width, gap half angle)
  const char* fs =
      "#ifdef GL_FRAGMENT_PRECISION_HIGH\nprecision highp float;\n#else\nprecision mediump float;\n#endif\n"
      "uniform vec4 u_color; uniform vec4 u_shape; uniform vec4 u_shape2; uniform vec2 u_ext; varying vec2 v_uv;"
      "void main() { vec2 v_p = (v_uv - 0.5) * 2.0 * u_ext; float d;"
      " if (u_shape2.x < 0.5) { vec2 q = abs(v_p) - u_shape.xy + u_shape.z;"
      "   d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - u_shape.z; }"
      " else if (u_shape2.x < 1.5) { vec2 pa = v_p - u_shape.xy, ba = u_shape.zw - u_shape.xy;"
      "   float h = clamp(dot(pa, ba) / max(dot(ba, ba), 0.0001), 0.0, 1.0); d = length(pa - ba * h) - u_shape2.z; }"
      " else { vec2 p = vec2(-v_p.x, abs(v_p.y)); float lim = 3.14159265 - u_shape.z;"
      "   if (atan(p.y, p.x) <= lim) d = abs(length(p) - u_shape.x) - u_shape.y;"
      "   else d = length(p - u_shape.x * vec2(cos(lim), sin(lim))) - u_shape.y; }"
      " if (u_shape2.y > 0.0) d = abs(d) - u_shape2.y;"
      " gl_FragColor = vec4(u_color.rgb, u_color.a * clamp(0.5 - d, 0.0, 1.0)); }";
  uint32_t p = gl->glCreateProgram();
  gl->glAttachShader(p, Compile(0x8B31 /* VERTEX */, vs));
  gl->glAttachShader(p, Compile(0x8B30 /* FRAGMENT */, fs));
  gl->glBindAttribLocation(p, 0, "a_pos");
  gl->glLinkProgram(p);
  int32_t ok = 0;
  gl->glGetProgramiv(p, 0x8B82 /* LINK_STATUS */, &ok);
  if (!ok) {
    PLOG("overlay: shader program failed to link");
    return false;
  }
  g_prog = p;
  g_loc_color = gl->glGetUniformLocation(p, "u_color");
  g_loc_screen = gl->glGetUniformLocation(p, "u_screen");
  g_loc_center = gl->glGetUniformLocation(p, "u_center");
  g_loc_shape = gl->glGetUniformLocation(p, "u_shape");
  g_loc_shape2 = gl->glGetUniformLocation(p, "u_shape2");
  g_loc_ext = gl->glGetUniformLocation(p, "u_ext");
  g_loc_rot = gl->glGetUniformLocation(p, "u_rot");
  return true;
}

void Color(float gray, float a) { g_color[0] = g_color[1] = g_color[2] = gray; g_color[3] = a; }

// One shape: center (cx,cy) and half extent (ex,ey) of its quad, screen px.
void Draw(float cx, float cy, float ex, float ey, float kind, float s0, float s1, float s2, float s3,
          float outline, float seg_w) {
  ex += 2;
  ey += 2;
  float v[8] = {cx - ex, cy - ey, cx + ex, cy - ey, cx - ex, cy + ey, cx + ex, cy + ey};
  gl->glUniform4f(g_loc_color, g_color[0], g_color[1], g_color[2], g_color[3]);
  gl->glUniform2f(g_loc_center, cx, cy);
  gl->glUniform2f(g_loc_ext, ex, ey);
  gl->glUniform4f(g_loc_shape, s0, s1, s2, s3);
  gl->glUniform4f(g_loc_shape2, kind, outline, seg_w, 0);
  gl->glVertexAttribPointer(0, 2, 0x1406 /* FLOAT */, 0, 0, v);
  gl->glDrawArrays(0x0005 /* TRIANGLE_STRIP */, 0, 4);
}

// ---- screen-px shapes
void SBox(float x0, float y0, float x1, float y1, float r, float outline = 0) {
  float hw = (x1 - x0) / 2, hh = (y1 - y0) / 2;
  Draw(x0 + hw, y0 + hh, hw, hh, 0, hw, hh, r, 0, outline / 2, 0);
}
void SCircle(float cx, float cy, float r, float outline = 0) { Draw(cx, cy, r, r, 0, r, r, r, 0, outline / 2, 0); }
void SSeg(float x0, float y0, float x1, float y1, float w) {
  float cx = (x0 + x1) / 2, cy = (y0 + y1) / 2;
  Draw(cx, cy, fabsf(x1 - x0) / 2 + w, fabsf(y1 - y0) / 2 + w, 1, x0 - cx, y0 - cy, x1 - cx, y1 - cy, 0, w / 2);
}
void SArc(float cx, float cy, float r, float w, float gap) { Draw(cx, cy, r + w, r + w, 2, r, w / 2, gap, 0, 0, 0); }

// ---- the same in design px
constexpr float kStroke = 2.0f;  // icon line width, design px
void DBox(float cx, float cy, float hw, float hh, float r, float outline = 0) {
  SBox(X(cx - hw), Y(cy - hh), X(cx + hw), Y(cy + hh), S(r), S(outline));
}
void DCircle(float cx, float cy, float r) { SCircle(X(cx), Y(cy), S(r)); }
void DSeg(float x0, float y0, float x1, float y1, float w = kStroke) { SSeg(X(x0), Y(y0), X(x1), Y(y1), S(w)); }

// Chevron pointing in direction (dx,dy), centered at design (cx,cy).
void Chevron(float cx, float cy, float dx, float dy, float size, float w) {
  float px = -dy, py = dx;
  float tipx = cx + dx * size * 0.5f, tipy = cy + dy * size * 0.5f;
  float bx = cx - dx * size * 0.5f, by = cy - dy * size * 0.5f;
  DSeg(bx + px * size, by + py * size, tipx, tipy, w);
  DSeg(bx - px * size, by - py * size, tipx, tipy, w);
}

void Icon(OverlayKey k, float x, float y, bool alt) {  // design px, centered
  switch (k) {
    case kOverlayBack:  // arrow pointing left
      DSeg(x - 8, y, x + 8, y);
      DSeg(x - 8, y, x - 2.5f, y - 5.5f);
      DSeg(x - 8, y, x - 2.5f, y + 5.5f);
      break;
    case kOverlayWidescreen:  // a 16:9 frame; arrows out (widen) or in (crop)
      DBox(x, y, 11, 7, 2, kStroke);
      if (alt) {
        Chevron(x - 5, y, 1, 0, 3, 1.6f);
        Chevron(x + 5, y, -1, 0, 3, 1.6f);
      } else {
        Chevron(x - 5, y, -1, 0, 3, 1.6f);
        Chevron(x + 5, y, 1, 0, 3, 1.6f);
      }
      break;
    case kOverlayCaptions:  // framed "CC"
      DBox(x, y, 11, 7.5f, 2.5f, kStroke);
      SArc(X(x - 3.6f), Y(y), S(3), S(1.6f), 0.75f);
      SArc(X(x + 3.9f), Y(y), S(3), S(1.6f), 0.75f);
      break;
    case kOverlayMusic:  // two beamed notes, outlined heads
      SCircle(X(x - 5), Y(y + 5), S(2.6f), S(1.6f));
      SCircle(X(x + 4.6f), Y(y + 3.2f), S(2.6f), S(1.6f));
      DSeg(x - 2.4f, y + 5, x - 2.4f, y - 5.2f, 1.6f);
      DSeg(x + 7.2f, y + 3.2f, x + 7.2f, y - 7, 1.6f);
      DSeg(x - 2.4f, y - 5.2f, x + 7.2f, y - 7, 2.4f);
      break;
    case kOverlayPause:
      if (alt) {  // play: outlined triangle
        DSeg(x - 4.5f, y - 6.5f, x - 4.5f, y + 6.5f);
        DSeg(x - 4.5f, y - 6.5f, x + 6.5f, y);
        DSeg(x - 4.5f, y + 6.5f, x + 6.5f, y);
      } else {  // pause: two outlined bars
        DBox(x - 3.5f, y, 2.2f, 6.5f, 0.8f, 1.6f);
        DBox(x + 3.5f, y, 2.2f, 6.5f, 0.8f, 1.6f);
      }
      break;
    case kOverlayPrevious:  // |< (bar + outlined triangle)
      DSeg(x - 6, y - 6, x - 6, y + 6);
      DSeg(x + 5.5f, y - 6, x + 5.5f, y + 6);
      DSeg(x + 5.5f, y - 6, x - 2.5f, y);
      DSeg(x + 5.5f, y + 6, x - 2.5f, y);
      break;
    case kOverlayNext:  // >|
      DSeg(x + 6, y - 6, x + 6, y + 6);
      DSeg(x - 5.5f, y - 6, x - 5.5f, y + 6);
      DSeg(x - 5.5f, y - 6, x + 2.5f, y);
      DSeg(x - 5.5f, y + 6, x + 2.5f, y);
      break;
    default:
      break;
  }
}

struct SavedState {
  int32_t program, array_buffer, viewport[4], blend_src_rgb, blend_dst_rgb, blend_src_a, blend_dst_a, fbo;
  uint8_t blend, scissor, depth, stencil, cull, color_mask[4];
  int32_t attr_enabled, attr_buffer, attr_size, attr_type, attr_norm, attr_stride;
  void* attr_ptr;
};

void Save(SavedState* s) {
  gl->glGetIntegerv(0x8B8D /* CURRENT_PROGRAM */, &s->program);
  gl->glGetIntegerv(0x8894 /* ARRAY_BUFFER_BINDING */, &s->array_buffer);
  gl->glGetIntegerv(0x0BA2 /* VIEWPORT */, s->viewport);
  gl->glGetIntegerv(0x80C9 /* BLEND_SRC_RGB */, &s->blend_src_rgb);
  gl->glGetIntegerv(0x80C8 /* BLEND_DST_RGB */, &s->blend_dst_rgb);
  gl->glGetIntegerv(0x80CB /* BLEND_SRC_ALPHA */, &s->blend_src_a);
  gl->glGetIntegerv(0x80CA /* BLEND_DST_ALPHA */, &s->blend_dst_a);
  gl->glGetIntegerv(0x8CA6 /* FRAMEBUFFER_BINDING */, &s->fbo);
  s->blend = gl->glIsEnabled(0x0BE2);
  s->scissor = gl->glIsEnabled(0x0C11);
  s->depth = gl->glIsEnabled(0x0B71);
  s->stencil = gl->glIsEnabled(0x0B90);
  s->cull = gl->glIsEnabled(0x0B44);
  gl->glGetBooleanv(0x0C23 /* COLOR_WRITEMASK */, s->color_mask);
  gl->glGetVertexAttribiv(0, 0x8622 /* ENABLED */, &s->attr_enabled);
  gl->glGetVertexAttribiv(0, 0x889F /* BUFFER_BINDING */, &s->attr_buffer);
  gl->glGetVertexAttribiv(0, 0x8623 /* SIZE */, &s->attr_size);
  gl->glGetVertexAttribiv(0, 0x8625 /* TYPE */, &s->attr_type);
  gl->glGetVertexAttribiv(0, 0x886A /* NORMALIZED */, &s->attr_norm);
  gl->glGetVertexAttribiv(0, 0x8624 /* STRIDE */, &s->attr_stride);
  gl->glGetVertexAttribPointerv(0, 0x8645 /* POINTER */, &s->attr_ptr);
}

void SetCap(uint32_t cap, uint8_t on) { on ? gl->glEnable(cap) : gl->glDisable(cap); }

void Restore(const SavedState& s) {
  gl->glBindBuffer(0x8892 /* ARRAY_BUFFER */, s.attr_buffer);
  gl->glVertexAttribPointer(0, s.attr_size, s.attr_type, s.attr_norm, s.attr_stride, s.attr_ptr);
  s.attr_enabled ? gl->glEnableVertexAttribArray(0) : gl->glDisableVertexAttribArray(0);
  gl->glBindBuffer(0x8892, s.array_buffer);
  gl->glUseProgram(s.program);
  gl->glViewport(s.viewport[0], s.viewport[1], s.viewport[2], s.viewport[3]);
  gl->glBlendFuncSeparate(s.blend_src_rgb, s.blend_dst_rgb, s.blend_src_a, s.blend_dst_a);
  gl->glBindFramebuffer(0x8D40 /* FRAMEBUFFER */, s.fbo);
  SetCap(0x0BE2, s.blend);
  SetCap(0x0C11, s.scissor);
  SetCap(0x0B71, s.depth);
  SetCap(0x0B90, s.stencil);
  SetCap(0x0B44, s.cull);
  gl->glColorMask(s.color_mask[0], s.color_mask[1], s.color_mask[2], s.color_mask[3]);
}

// Colors from the reference image.
constexpr float kPanel = 0.094f, kPadGray = 0.17f, kPillGray = 0.165f, kDiscGray = 0.19f, kOkGray = 0.89f;
constexpr float kIcon = 0.86f;
constexpr float kAlpha = 0.86f;  // a little see-through, so video shows behind it

bool InBox(const Box& b, float dx, float dy) { return dx >= b.x0 && dx <= b.x1 && dy >= b.y0 && dy <= b.y1; }

// ---- the update popup (updater.cc): an RGBA image over a dimmed screen
pthread_mutex_t g_popup_mu = PTHREAD_MUTEX_INITIALIZER;
std::vector<uint8_t> g_popup_px, g_notes_px;  // new images to upload (under g_popup_mu)
bool g_popup_new = false;          // under g_popup_mu
std::atomic<bool> g_popup_on{false};
std::atomic<int> g_notes_scroll{0};
// under g_popup_mu: the panel at screen (x, y); the notes (nw x nh) seen
// through the view at panel (vx, vy), vh tall
int g_popup_w = 0, g_popup_h = 0, g_popup_x = 0, g_popup_y = 0;
int g_notes_w = 0, g_notes_h = 0, g_view_x = 0, g_view_y = 0, g_view_h = 0;
uint32_t g_popup_tex = 0, g_notes_tex = 0, g_tex_prog = 0;  // render thread
int32_t g_tex_loc_screen = -1, g_tex_loc_rect = -1, g_tex_loc_sampler = -1, g_tex_loc_rot = -1;

bool InitTexProgram() {
  if (g_tex_prog) return true;
  const char* vs =
      "attribute vec2 a_pos; uniform vec2 u_screen; uniform vec4 u_rect; uniform vec4 u_rot; varying vec2 v_uv;"
      "void main() { v_uv = (a_pos - u_rect.xy) / u_rect.zw;"
      " vec2 n = vec2(a_pos.x / u_screen.x * 2.0 - 1.0, 1.0 - a_pos.y / u_screen.y * 2.0);"
      " gl_Position = vec4(dot(u_rot.xy, n), dot(u_rot.zw, n), 0.0, 1.0); }";
  const char* fs =
      "precision mediump float; uniform sampler2D u_tex; varying vec2 v_uv;"
      "void main() { gl_FragColor = texture2D(u_tex, v_uv); }";
  uint32_t p = gl->glCreateProgram();
  gl->glAttachShader(p, Compile(0x8B31, vs));
  gl->glAttachShader(p, Compile(0x8B30, fs));
  gl->glBindAttribLocation(p, 0, "a_pos");
  gl->glLinkProgram(p);
  int32_t ok = 0;
  gl->glGetProgramiv(p, 0x8B82, &ok);
  if (!ok) {
    PLOG("overlay: popup program failed to link");
    return false;
  }
  g_tex_prog = p;
  g_tex_loc_screen = gl->glGetUniformLocation(p, "u_screen");
  g_tex_loc_rect = gl->glGetUniformLocation(p, "u_rect");
  g_tex_loc_sampler = gl->glGetUniformLocation(p, "u_tex");
  g_tex_loc_rot = gl->glGetUniformLocation(p, "u_rot");
  return true;
}

void Upload(uint32_t* tex, int w, int h, const std::vector<uint8_t>& px) {
  if (!*tex) gl->glGenTextures(1, tex);
  gl->glBindTexture(0x0DE1, *tex);
  gl->glTexParameteri(0x0DE1, 0x2801 /* MIN_FILTER */, 0x2601 /* LINEAR */);
  gl->glTexParameteri(0x0DE1, 0x2800 /* MAG_FILTER */, 0x2601);
  gl->glTexParameteri(0x0DE1, 0x2802 /* WRAP_S */, 0x812F /* CLAMP_TO_EDGE */);
  gl->glTexParameteri(0x0DE1, 0x2803 /* WRAP_T */, 0x812F);
  gl->glTexImage2D(0x0DE1, 0, 0x1908 /* RGBA */, w, h, 0, 0x1908, 0x1401, px.data());
}

void TexQuad(uint32_t tex, int screen_w, int screen_h, float x, float y, float w, float h) {
  gl->glUseProgram(g_tex_prog);
  gl->glUniform2f(g_tex_loc_screen, static_cast<float>(screen_w), static_cast<float>(screen_h));
  gl->glUniform4f(g_tex_loc_rect, x, y, w, h);
  gl->glUniform1i(g_tex_loc_sampler, 0);
  gl->glUniform4f(g_tex_loc_rot, g_rot_m[0], g_rot_m[1], g_rot_m[2], g_rot_m[3]);
  gl->glBindTexture(0x0DE1, tex);
  float v[8] = {x, y, x + w, y, x, y + h, x + w, y + h};
  gl->glVertexAttribPointer(0, 2, 0x1406, 0, 0, v);
  gl->glDrawArrays(0x0005, 0, 4);
  gl->glUseProgram(g_prog);
}

// glScissor for a screen-px rect: turned onto the panel, y from the bottom.
int g_rot_now = 0, g_panel_h = 0;
void ScissorScreen(float x, float y, float w, float h) {
  float ax, ay, bx, by;
  ScreenToPanel(g_rot_now, x, y, &ax, &ay);
  ScreenToPanel(g_rot_now, x + w, y + h, &bx, &by);
  float x0 = std::min(ax, bx), x1 = std::max(ax, bx), y0 = std::min(ay, by), y1 = std::max(ay, by);
  gl->glScissor(int(x0 + 0.5f), g_panel_h - int(y1 + 0.5f), int(x1 - x0 + 0.5f), int(y1 - y0 + 0.5f));
}

void DrawPopup(int screen_w, int screen_h) {
  if (!g_popup_on) return;
  int x, y, w, h, nw, nh, vx, vy, vh;
  int32_t active = 0, bound = 0;
  gl->glGetIntegerv(0x84E0 /* ACTIVE_TEXTURE */, &active);
  gl->glActiveTexture(0x84C0 /* TEXTURE0 */);
  gl->glGetIntegerv(0x8069 /* TEXTURE_BINDING_2D */, &bound);
  pthread_mutex_lock(&g_popup_mu);
  x = g_popup_x, y = g_popup_y, w = g_popup_w, h = g_popup_h;
  nw = g_notes_w, nh = g_notes_h, vx = g_view_x, vy = g_view_y, vh = g_view_h;
  if (g_popup_new) {
    Upload(&g_popup_tex, w, h, g_popup_px);
    Upload(&g_notes_tex, nw, nh, g_notes_px);
    g_popup_new = false;
    std::vector<uint8_t>().swap(g_popup_px);
    std::vector<uint8_t>().swap(g_notes_px);
  }
  pthread_mutex_unlock(&g_popup_mu);
  // dim everything behind it, like YouTube's own dialogs
  Color(0, 0.6f);
  SBox(-4, -4, screen_w + 4, screen_h + 4, 0);
  if (g_popup_tex && g_notes_tex && InitTexProgram()) {
    TexQuad(g_popup_tex, screen_w, screen_h, x, y, w, h);
    // the notes, clipped to their view (scissor y counts from the bottom)
    int scroll = g_notes_scroll;
    int32_t box[4];
    gl->glGetIntegerv(0x0C10 /* SCISSOR_BOX */, box);
    gl->glEnable(0x0C11 /* SCISSOR_TEST */);
    ScissorScreen(x + vx, y + vy, nw, vh);
    TexQuad(g_notes_tex, screen_w, screen_h, x + vx, y + vy - scroll, nw, nh);
    gl->glScissor(box[0], box[1], box[2], box[3]);
    gl->glDisable(0x0C11);
    if (vh > 0 && nh > vh) {  // scrollbar in the right margin (none for a notice: no view)
      float track_x = x + vx + nw + 14, thumb_h = std::max(24.f, float(vh) * vh / nh);
      float thumb_y = y + vy + (vh - thumb_h) * scroll / float(nh - vh);
      Color(1, 0.12f);
      SBox(track_x - 2, y + vy, track_x + 2, y + vy + vh, 2);
      Color(0.67f, 0.9f);
      SBox(track_x - 2, thumb_y, track_x + 2, thumb_y + thumb_h, 2);
    }
  }
  gl->glBindTexture(0x0DE1, bound);
  gl->glActiveTexture(active);
}


}  // namespace

void OverlayDraw(int panel_w, int panel_h, int rot) {
  LoadState();
  gl = RealGles();
  if (!InitProgram()) return;
  // Screen px: the panel as the user holds it.
  int screen_w = rot & 1 ? panel_h : panel_w, screen_h = rot & 1 ? panel_w : panel_h;
  Layout(screen_w, screen_h);
  Rotation(rot);
  g_rot_now = rot;
  g_panel_h = panel_h;
  SavedState st;
  Save(&st);
  gl->glBindFramebuffer(0x8D40, 0);
  gl->glUseProgram(g_prog);
  gl->glUniform2f(g_loc_screen, static_cast<float>(screen_w), static_cast<float>(screen_h));
  gl->glUniform4f(g_loc_rot, g_rot_m[0], g_rot_m[1], g_rot_m[2], g_rot_m[3]);
  gl->glViewport(0, 0, panel_w, panel_h);
  gl->glBindBuffer(0x8892, 0);
  gl->glEnableVertexAttribArray(0);
  gl->glEnable(0x0BE2);
  gl->glBlendFuncSeparate(0x0302 /* SRC_ALPHA */, 0x0303 /* ONE_MINUS_SRC_ALPHA */, 1 /* ONE */, 0x0303);
  gl->glDisable(0x0C11);
  gl->glDisable(0x0B71);
  gl->glDisable(0x0B90);
  gl->glDisable(0x0B44);
  gl->glColorMask(1, 1, 1, 1);

  int pressed = g_pressed;
  if (!g_visible) {  // show button: a little remote on a dark disc
    Color(g_toggle_pressed ? 0.35f : kPanel, 0.85f);
    SCircle(kShowX, kShowY, kShowR);
    Color(kIcon, 0.95f);
    SBox(kShowX - 7.5f, kShowY - 14, kShowX + 7.5f, kShowY + 14, 3.5f, 1.6f);
    SCircle(kShowX, kShowY - 6, 2.8f);
    SSeg(kShowX - 3, kShowY + 2.5f, kShowX + 3, kShowY + 2.5f, 1.6f);
    SSeg(kShowX - 3, kShowY + 7, kShowX + 3, kShowY + 7, 1.6f);
  } else {
    Color(kPanel, kAlpha);  // backing panel
    SBox(kOriginX, kOriginY - S(6), X(kDesignW), Y(kDesignH), S(22));
    bool hide_on = g_toggle_pressed;  // hide arrow
    Color(hide_on ? 1 : kIcon, 1);
    Chevron(kHideX, kHideY, 0, 1, hide_on ? 9 : 8, hide_on ? 3 : 2.4f);

    bool pad_dir = pressed == kOverlayUp || pressed == kOverlayDown || pressed == kOverlayLeft ||
                   pressed == kOverlayRight;
    Color(pad_dir ? 0.24f : kPadGray, kAlpha);
    DBox((kPad.x0 + kPad.x1) / 2, (kPad.y0 + kPad.y1) / 2, (kPad.x1 - kPad.x0) / 2, (kPad.y1 - kPad.y0) / 2, kPad.r);
    const struct { OverlayKey k; float x, y, dx, dy; } dirs[] = {
        {kOverlayUp, kPadCx, 22, 0, -1},
        {kOverlayDown, kPadCx, 320, 0, 1},
        {kOverlayLeft, 22, kPadCy, -1, 0},
        {kOverlayRight, 324, kPadCy, 1, 0},
    };
    for (auto& d : dirs) {
      bool on = pressed == d.k;
      Color(on ? 1 : kIcon, 1);
      Chevron(d.x, d.y, d.dx, d.dy, on ? 7.5f : 5.5f, on ? 2.6f : 1.9f);
    }
    Color(pressed == kOverlayOk ? 0.7f : kOkGray, 1);
    DCircle(kPadCx, kPadCy, pressed == kOverlayOk ? kOkR - 2 : kOkR);

    bool wide = g_widescreen;
    for (const Box* b : {&kBackPill, &kWidePill}) {
      OverlayKey k = b == &kBackPill ? kOverlayBack : kOverlayWidescreen;
      Color(pressed == k ? 0.32f : (k == kOverlayWidescreen && wide) ? 0.24f : kPillGray, kAlpha);
      DBox((b->x0 + b->x1) / 2, (b->y0 + b->y1) / 2, (b->x1 - b->x0) / 2, (b->y1 - b->y0) / 2, b->r);
      Color(kIcon, 1);
      Icon(k, (b->x0 + b->x1) / 2, (b->y0 + b->y1) / 2, wide);
    }

    bool playing = PlayerIsPlaying();
    for (const Button& b : kMedia) {
      bool on = pressed == b.key;
      bool lit = b.key == kOverlayMusic && g_music;  // toggled on: light, like OK
      if (b.disc || on) {
        Color(lit ? (on ? 0.7f : kOkGray) : on ? 0.34f : kDiscGray, lit ? 1 : kAlpha);
        DCircle(b.x, kMediaY, b.r);
      }
      Color(lit ? kPanel : kIcon, 1);
      Icon(b.key, b.x, kMediaY, b.key == kOverlayPause && !playing);
    }
  }
  DrawPopup(screen_w, screen_h);
  Restore(st);
}

void OverlaySetPopup(const std::vector<uint8_t>* rgba, int w, int h, int x, int y, const std::vector<uint8_t>* notes,
                     int nw, int nh, int vx, int vy, int vh) {
  pthread_mutex_lock(&g_popup_mu);
  if (rgba && notes) {
    g_popup_px = *rgba;
    g_notes_px = *notes;
    g_popup_w = w, g_popup_h = h, g_popup_x = x, g_popup_y = y;
    g_notes_w = nw, g_notes_h = nh, g_view_x = vx, g_view_y = vy, g_view_h = vh;
    g_popup_new = true;
  }
  g_notes_scroll = 0;
  g_popup_on = rgba && notes;
  pthread_mutex_unlock(&g_popup_mu);
}

void OverlaySetPopupScroll(int px) { g_notes_scroll = px; }

void OverlayMovePopup(int x, int y) {
  pthread_mutex_lock(&g_popup_mu);
  g_popup_x = x, g_popup_y = y;
  pthread_mutex_unlock(&g_popup_mu);
}

OverlayHit OverlayHitTest(float x, float y) {
  LoadState();
  Layout(DisplayWidth(), DisplayHeight());
  float dx, dy;
  if (!g_visible) {
    dx = x - kShowX;
    dy = y - kShowY;
    if (dx * dx + dy * dy <= (kShowR + 12) * (kShowR + 12)) return {true, kOverlayToggle};
    return {false, kOverlayNone};
  }
  float u = (x - kOriginX) / kScale, v = (y - kOriginY) / kScale + kTop;  // design px
  if (u < -8 || v < kTop - 8 || u > kDesignW + 4 || v > kDesignH + 4) return {false, kOverlayNone};
  if (v < kPad.y0) return {true, kOverlayToggle};  // header strip: the hide arrow
  if (InBox(kPad, u, v)) {
    dx = u - kPadCx;
    dy = v - kPadCy;
    if (dx * dx + dy * dy <= kOkHitR * kOkHitR) return {true, kOverlayOk};
    if (fabsf(dx) > fabsf(dy)) return {true, dx < 0 ? kOverlayLeft : kOverlayRight};
    return {true, dy < 0 ? kOverlayUp : kOverlayDown};
  }
  if (v >= kBackPill.y0 - 6 && v <= kBackPill.y1 + 6) return {true, u < (kBackPill.x1 + kWidePill.x0) / 2 ? kOverlayBack : kOverlayWidescreen};
  if (v > kBackPill.y1 + 6) {  // media row: nearest button
    const Button* best = &kMedia[0];
    for (const Button& b : kMedia)
      if (fabsf(u - b.x) < fabsf(u - best->x)) best = &b;
    return {true, best->key};
  }
  return {true, kOverlayNone};  // panel background: swallow the touch
}

void OverlaySetPressed(OverlayKey k) {
  if (k == kOverlayToggle) { g_toggle_pressed = true; return; }
  g_pressed = k;
}

void OverlayRelease(OverlayKey k) {
  if (k == kOverlayToggle) {
    g_toggle_pressed = false;
    g_visible = !g_visible;
    SaveState();
    PLOG("overlay: remote %s", g_visible ? "shown" : "hidden");
    return;
  }
  g_pressed = -1;
  if (k == kOverlayWidescreen) {
    g_widescreen = !g_widescreen;
    SaveState();
    PLOG("overlay: %s", g_widescreen ? "widescreen (whole page)" : "crop (fill height)");
  } else if (k == kOverlayMusic) {
    g_music = !g_music;
    SaveState();
    PLOG("overlay: music mode %s", g_music ? "on" : "off");
  } else if (k == kOverlayCaptions) {  // YouTube's captions panel opens under the remote
    g_visible = false;
    SaveState();
    PLOG("overlay: remote hidden for the captions panel");
  }
}

bool OverlayWidescreen() {
  LoadState();
  return g_widescreen;
}

bool OverlayMusic() {
  LoadState();
  return g_music;
}

SbKey OverlaySbKey(OverlayKey k) {
  switch (k) {
    case kOverlayUp: return kSbKeyUp;
    case kOverlayDown: return kSbKeyDown;
    case kOverlayLeft: return kSbKeyLeft;
    case kOverlayRight: return kSbKeyRight;
    case kOverlayOk: return kSbKeyReturn;
    case kOverlayBack: return kSbKeyEscape;
    case kOverlayCaptions: return kSbKeySubtitle;
    case kOverlayPause: return kSbKeyMediaPlayPause;
    case kOverlayPrevious: return kSbKeyMediaPrevTrack;
    case kOverlayNext: return kSbKeyMediaNextTrack;
    default: return kSbKeyUnknown;
  }
}

bool OverlayRepeats(OverlayKey k) {
  return k == kOverlayUp || k == kOverlayDown || k == kOverlayLeft || k == kOverlayRight;
}
