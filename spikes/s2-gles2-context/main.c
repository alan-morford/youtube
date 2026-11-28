/* S2 gles2-context: can a PDK app get a stable OpenGL ES 2.0 context on the
 * TouchPad, and does it support what Cobalt's renderer (Skia GL) and a
 * software-video path need?
 *
 * Go/no-go for the whole port: Cobalt renders only through EGL + GLES2.
 *
 * Context strategy comes from /media/internal/ytspike-s2.mode (one word):
 *   sdl2      (default) nizovn's Qt5 QPA recipe: PDL_Init, CONTEXT_MAJOR=2,
 *             SDL_SetVideoMode(0,0,32,SDL_OPENGL). Used by QupZilla/QtWebEngine.
 *   sdl2bpp0  same, bpp 0 (webos-mcp's ES1 recipe but asking for ES2)
 *   sdl1      webos-mcp's documented ES1 recipe (expected: no GLES2 -> FAIL)
 * Change the file and relaunch to compare.
 *
 * Phases (all logged as RESULT lines in /media/internal/ytspike-s2.log):
 *   A  GL strings, extensions Skia cares about, precision, FBO+stencil formats
 *   B  main-thread render: rotating textured quad + 12 blended fullscreen quads
 *   C  I420 upload + YUV->RGB shader at 480p and 720p (software video path)
 *   D  render + swap from a second thread (Cobalt rasterizes off main thread)
 *   E  shared EGL context + pbuffer on a worker thread (texture upload thread)
 *   F  20 s interactive: touch draws a crosshair; watch for compositor flicker.
 *      Tap the top-left corner to quit early.
 */
#include "spike.h"

#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#ifndef GL_DEPTH24_STENCIL8_OES
#define GL_DEPTH24_STENCIL8_OES 0x88F0 /* GL_OES_packed_depth_stencil; old PDK gl2ext.h lacks it */
#endif
#include <PDL.h>
#include <SDL.h>
#include <dlfcn.h>
#include <math.h>
#include <pthread.h>

/* EGL entry points, resolved at runtime so linking libEGL can't change how
 * SDL/the compositor set things up. */
static struct {
  EGLDisplay (*GetCurrentDisplay)(void);
  EGLContext (*GetCurrentContext)(void);
  EGLSurface (*GetCurrentSurface)(EGLint);
  EGLBoolean (*MakeCurrent)(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
  EGLBoolean (*SwapBuffers)(EGLDisplay, EGLSurface);
  EGLBoolean (*QueryContext)(EGLDisplay, EGLContext, EGLint, EGLint*);
  EGLBoolean (*GetConfigs)(EGLDisplay, EGLConfig*, EGLint, EGLint*);
  EGLBoolean (*GetConfigAttrib)(EGLDisplay, EGLConfig, EGLint, EGLint*);
  EGLContext (*CreateContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint*);
  EGLSurface (*CreatePbufferSurface)(EGLDisplay, EGLConfig, const EGLint*);
  EGLBoolean (*DestroySurface)(EGLDisplay, EGLSurface);
  EGLBoolean (*DestroyContext)(EGLDisplay, EGLContext);
  EGLint (*GetError)(void);
  const char* (*QueryString)(EGLDisplay, EGLint);
  EGLBoolean (*SwapInterval)(EGLDisplay, EGLint);
} egl;

static int load_egl(void) {
  void* h = dlopen("libEGL.so", RTLD_NOW | RTLD_GLOBAL);
  if (!h) { LOG("dlopen libEGL.so: %s", dlerror()); return 0; }
#define L(n) *(void**)&egl.n = dlsym(h, "egl" #n)
  L(GetCurrentDisplay); L(GetCurrentContext); L(GetCurrentSurface); L(MakeCurrent);
  L(SwapBuffers); L(QueryContext); L(GetConfigs); L(GetConfigAttrib); L(CreateContext);
  L(CreatePbufferSurface); L(DestroySurface); L(DestroyContext); L(GetError);
  L(QueryString); L(SwapInterval);
#undef L
  return egl.GetCurrentContext && egl.MakeCurrent;
}

static int W, H;
static char g_mode[32] = "sdl2";

/* ---------- shaders ---------- */
static const char* kVS =
    "attribute vec2 a_pos; attribute vec2 a_uv; uniform mat2 u_rot; uniform vec2 u_off;"
    "uniform vec2 u_scale; varying vec2 v_uv;"
    "void main(){ v_uv=a_uv; gl_Position=vec4(u_rot*(a_pos*u_scale)+u_off,0.0,1.0); }";
static const char* kFSTex =
    "precision mediump float; varying vec2 v_uv; uniform sampler2D u_tex; uniform vec4 u_tint;"
    "void main(){ gl_FragColor=texture2D(u_tex,v_uv)*u_tint; }";
/* BT.601 limited range I420 -> RGB, the conversion a video path needs */
static const char* kFSYuv =
    "precision mediump float; varying vec2 v_uv;"
    "uniform sampler2D u_y; uniform sampler2D u_u; uniform sampler2D u_v;"
    "void main(){ float y=1.1643*(texture2D(u_y,v_uv).r-0.0625);"
    " float u=texture2D(u_u,v_uv).r-0.5; float v=texture2D(u_v,v_uv).r-0.5;"
    " gl_FragColor=vec4(y+1.5958*v, y-0.39173*u-0.8129*v, y+2.017*u, 1.0); }";

static GLuint compile(GLenum type, const char* src) {
  GLuint s = glCreateShader(type);
  glShaderSource(s, 1, &src, NULL);
  glCompileShader(s);
  GLint ok = 0;
  glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
  if (!ok) {
    char log[1024];
    glGetShaderInfoLog(s, sizeof log, NULL, log);
    LOG("shader compile error: %s", log);
  }
  return s;
}

static GLuint program(const char* vs, const char* fs) {
  GLuint p = glCreateProgram();
  glAttachShader(p, compile(GL_VERTEX_SHADER, vs));
  glAttachShader(p, compile(GL_FRAGMENT_SHADER, fs));
  glBindAttribLocation(p, 0, "a_pos");
  glBindAttribLocation(p, 1, "a_uv");
  glLinkProgram(p);
  GLint ok = 0;
  glGetProgramiv(p, GL_LINK_STATUS, &ok);
  if (!ok) {
    char log[1024];
    glGetProgramInfoLog(p, sizeof log, NULL, log);
    LOG("program link error: %s", log);
    return 0;
  }
  return p;
}

static GLuint g_tex_prog, g_yuv_prog, g_checker;

static void set_xform(GLuint prog, float angle, float ox, float oy, float sx, float sy) {
  float c = cosf(angle), s = sinf(angle);
  float rot[4] = {c, s, -s, c};
  glUniformMatrix2fv(glGetUniformLocation(prog, "u_rot"), 1, GL_FALSE, rot);
  glUniform2f(glGetUniformLocation(prog, "u_off"), ox, oy);
  glUniform2f(glGetUniformLocation(prog, "u_scale"), sx, sy);
}

static void draw_quad(void) {
  static const GLfloat v[] = {-1, -1, 0, 1, 1, -1, 1, 1, -1, 1, 0, 0, 1, 1, 1, 0};
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 16, v);
  glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 16, v + 2);
  glEnableVertexAttribArray(0);
  glEnableVertexAttribArray(1);
  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

static GLuint make_checker(void) {
  enum { N = 256 };
  static uint8_t px[N * N * 4];
  for (int y = 0; y < N; y++)
    for (int x = 0; x < N; x++) {
      uint8_t* p = px + (y * N + x) * 4;
      int on = ((x >> 5) ^ (y >> 5)) & 1;
      p[0] = on ? 230 : 30; p[1] = on ? 40 : 30; p[2] = on ? 40 : 30; p[3] = 255;
    }
  GLuint t;
  glGenTextures(1, &t);
  glBindTexture(GL_TEXTURE_2D, t);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, N, N, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
  return t;
}

/* One frame of the standard scene: clear, spinning checker, `layers` blended
 * full-screen quads (approximates UI compositing cost). */
static void draw_scene(float t, int layers) {
  glViewport(0, 0, W, H);
  glClearColor(0.05f, 0.05f, 0.08f, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  glUseProgram(g_tex_prog);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, g_checker);
  glUniform1i(glGetUniformLocation(g_tex_prog, "u_tex"), 0);
  glEnable(GL_BLEND);
  glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  for (int i = 0; i < layers; i++) {
    glUniform4f(glGetUniformLocation(g_tex_prog, "u_tint"), 1, 1, 1, 0.06f);
    set_xform(g_tex_prog, 0, 0, 0, 1, 1);
    draw_quad();
  }
  glDisable(GL_BLEND);
  glUniform4f(glGetUniformLocation(g_tex_prog, "u_tint"), 1, 1, 1, 1);
  set_xform(g_tex_prog, t, 0, 0, 0.5f * H / W, 0.5f);
  draw_quad();
}

static int has_ext(const char* exts, const char* name) {
  size_t n = strlen(name);
  for (const char* p = exts; (p = strstr(p, name)); p += n)
    if ((p == exts || p[-1] == ' ') && (p[n] == ' ' || p[n] == 0)) return 1;
  return 0;
}

/* ---------- phase A ---------- */
static void phase_a_capabilities(void) {
  const char* ver = (const char*)glGetString(GL_VERSION);
  INFO("gl.vendor", "%s", glGetString(GL_VENDOR));
  INFO("gl.renderer", "%s", glGetString(GL_RENDERER));
  INFO("gl.version", "%s", ver ? ver : "(null)");
  INFO("gl.sl_version", "%s", glGetString(GL_SHADING_LANGUAGE_VERSION));
  RESULT("A.gles2_context", ver && strstr(ver, "OpenGL ES 2."), "GL_VERSION=%s", ver ? ver : "(null)");
  const char* ext = (const char*)glGetString(GL_EXTENSIONS);
  if (!ext) ext = "";
  /* print the extension list in chunks */
  for (const char* p = ext; *p;) {
    const char* e = p + strlen(p) < p + 200 ? p + strlen(p) : p + 200;
    while (e > p && *e && *e != ' ') e--;
    if (e == p) e = p + strlen(p);
    INFO("gl.extensions", "%.*s", (int)(e - p), p);
    p = *e ? e + 1 : e;
  }
  /* Extensions Skia/Cobalt's GLES2 path uses or benefits from. */
  const char* want[] = {"GL_OES_rgb8_rgba8", "GL_OES_packed_depth_stencil", "GL_OES_depth24",
                        "GL_EXT_texture_format_BGRA8888", "GL_OES_texture_npot",
                        "GL_OES_vertex_array_object", "GL_OES_mapbuffer", "GL_EXT_discard_framebuffer",
                        "GL_OES_standard_derivatives", "GL_OES_EGL_image", "GL_OES_EGL_image_external",
                        "GL_EXT_unpack_subimage", "GL_OES_element_index_uint", "GL_EXT_texture_rg",
                        "GL_OES_texture_half_float", "GL_EXT_multisampled_render_to_texture",
                        "GL_QCOM_tiled_rendering", "GL_AMD_compressed_ATC_texture",
                        "GL_EXT_texture_compression_dxt1", "GL_OES_compressed_ETC1_RGB8_texture"};
  for (unsigned i = 0; i < sizeof want / sizeof *want; i++)
    INFO("gl.ext_check", "%-40s %s", want[i], has_ext(ext, want[i]) ? "yes" : "no");
  RESULT("A.ext_rgba8_renderable", has_ext(ext, "GL_OES_rgb8_rgba8"), "GL_OES_rgb8_rgba8");

  GLint v[2];
#define IV(name) glGetIntegerv(name, v); INFO("gl.limit", "%-36s %d", #name, v[0])
  IV(GL_MAX_TEXTURE_SIZE); IV(GL_MAX_RENDERBUFFER_SIZE); IV(GL_MAX_VERTEX_ATTRIBS);
  IV(GL_MAX_TEXTURE_IMAGE_UNITS); IV(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS);
  IV(GL_MAX_VARYING_VECTORS); IV(GL_MAX_FRAGMENT_UNIFORM_VECTORS); IV(GL_MAX_VERTEX_UNIFORM_VECTORS);
  IV(GL_STENCIL_BITS); IV(GL_DEPTH_BITS); IV(GL_ALPHA_BITS); IV(GL_SAMPLES);
#undef IV
  GLint range[2], prec;
  glGetShaderPrecisionFormat(GL_FRAGMENT_SHADER, GL_HIGH_FLOAT, range, &prec);
  INFO("gl.frag_highp_float", "range=%d,%d precision=%d", range[0], range[1], prec);
  RESULT("A.frag_highp", prec > 0, "fragment highp float precision bits=%d", prec);

  /* Offscreen targets: Skia renders layers into texture FBOs with stencil. */
  struct { const char* name; GLenum color; GLenum ds; int packed; } cfgs[] = {
      {"RGBA8 tex + D24S8 packed", GL_RGBA, GL_DEPTH24_STENCIL8_OES, 1},
      {"RGBA8 tex + STENCIL_INDEX8", GL_RGBA, GL_STENCIL_INDEX8, 0},
      {"RGBA8 tex only", GL_RGBA, 0, 0},
  };
  int any_stencil = 0;
  for (unsigned i = 0; i < 3; i++) {
    GLuint fbo, tex, rb = 0;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1024, 576, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    if (cfgs[i].ds) {
      glGenRenderbuffers(1, &rb);
      glBindRenderbuffer(GL_RENDERBUFFER, rb);
      glRenderbufferStorage(GL_RENDERBUFFER, cfgs[i].ds, 1024, 576);
      glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, rb);
      if (cfgs[i].packed)
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, rb);
    }
    GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    INFO("gl.fbo", "%-28s status=0x%04x %s glError=0x%x", cfgs[i].name, st,
         st == GL_FRAMEBUFFER_COMPLETE ? "COMPLETE" : "incomplete", glGetError());
    if (cfgs[i].ds && st == GL_FRAMEBUFFER_COMPLETE) any_stencil = 1;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo);
    glDeleteTextures(1, &tex);
    if (rb) glDeleteRenderbuffers(1, &rb);
  }
  RESULT("A.fbo_with_stencil", any_stencil, "texture FBO with a stencil attachment completes");
}

static int pump_events(int* quit) {
  SDL_Event e;
  int n = 0;
  while (SDL_PollEvent(&e)) {
    n++;
    if (e.type == SDL_QUIT) *quit = 1;
    if (e.type == SDL_MOUSEBUTTONDOWN && e.button.x < 80 && e.button.y < 80) *quit = 1;
  }
  return n;
}

/* ---------- phase B ---------- */
static void phase_b_main_render(void) {
  int quit = 0, frames = 0;
  double t0 = spike_now_ms();
  while (spike_now_ms() - t0 < 5000 && !quit) {
    pump_events(&quit);
    draw_scene((float)(spike_now_ms() - t0) / 1000.0f, 12);
    SDL_GL_SwapBuffers();
    frames++;
  }
  double fps = frames * 1000.0 / (spike_now_ms() - t0);
  GLenum err = glGetError();
  RESULT("B.main_thread_render", frames > 0 && err == GL_NO_ERROR, "%.1f fps with 12 blended fullscreen layers, glError=0x%x", fps, err);
}

/* ---------- phase C ---------- */
static void phase_c_yuv_upload(void) {
  static const int sizes[][2] = {{640, 360}, {854, 480}, {1280, 720}};
  GLuint tex[3];
  glGenTextures(3, tex);
  for (unsigned s = 0; s < 3; s++) {
    int vw = sizes[s][0], vh = sizes[s][1];
    size_t ysz = (size_t)vw * vh, csz = ysz / 4;
    uint8_t* buf = malloc(ysz + 2 * csz);
    for (int i = 0; i < 3; i++) {
      int w = i ? vw / 2 : vw, h = i ? vh / 2 : vh;
      glBindTexture(GL_TEXTURE_2D, tex[i]);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, w, h, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, NULL);
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glUseProgram(g_yuv_prog);
    glUniform1i(glGetUniformLocation(g_yuv_prog, "u_y"), 0);
    glUniform1i(glGetUniformLocation(g_yuv_prog, "u_u"), 1);
    glUniform1i(glGetUniformLocation(g_yuv_prog, "u_v"), 2);
    int frames = 0, quit = 0;
    double upload_ms = 0, t0 = spike_now_ms();
    while (spike_now_ms() - t0 < 3000 && !quit) {
      pump_events(&quit);
      /* moving colour bars so every frame's data really changes */
      for (int y = 0; y < vh; y++) memset(buf + (size_t)y * vw, 16 + ((y + frames * 4) & 0xff) * 219 / 255, vw);
      for (size_t i = 0; i < csz; i++) { buf[ysz + i] = (uint8_t)(i / (vw / 2) + frames); buf[ysz + csz + i] = (uint8_t)(i % (vw / 2)); }
      double u0 = spike_now_ms();
      for (int i = 0; i < 3; i++) {
        int w = i ? vw / 2 : vw, h = i ? vh / 2 : vh;
        glActiveTexture(GL_TEXTURE0 + i);
        glBindTexture(GL_TEXTURE_2D, tex[i]);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_LUMINANCE, GL_UNSIGNED_BYTE,
                        buf + (i == 0 ? 0 : i == 1 ? ysz : ysz + csz));
      }
      upload_ms += spike_now_ms() - u0;
      glViewport(0, (H - W * 9 / 16) / 2, W, W * 9 / 16);  /* 16:9 letterbox */
      glClear(GL_COLOR_BUFFER_BIT);
      set_xform(g_yuv_prog, 0, 0, 0, 1, 1);
      draw_quad();
      SDL_GL_SwapBuffers();
      frames++;
    }
    double el = spike_now_ms() - t0;
    char key[64];
    snprintf(key, sizeof key, "C.yuv_upload_%dp", vh);
    RESULT(key, frames > 0 && glGetError() == GL_NO_ERROR, "%.1f fps, upload %.2f ms/frame (3 planes)",
           frames * 1000.0 / el, upload_ms / (frames ? frames : 1));
    free(buf);
  }
  glDeleteTextures(3, tex);
  glActiveTexture(GL_TEXTURE0);
}

/* ---------- phase D ---------- */
static struct {
  EGLDisplay dpy;
  EGLContext ctx;
  EGLSurface surf;
  volatile int done;
  int frames;
  int ok;
  char err[128];
} g_rt;

static void* render_thread(void* arg) {
  (void)arg;
  if (!egl.MakeCurrent(g_rt.dpy, g_rt.surf, g_rt.surf, g_rt.ctx)) {
    snprintf(g_rt.err, sizeof g_rt.err, "eglMakeCurrent on render thread: 0x%x", egl.GetError());
    g_rt.done = 1;
    return NULL;
  }
  double t0 = spike_now_ms();
  while (spike_now_ms() - t0 < 5000) {
    draw_scene((float)(spike_now_ms() - t0) / 400.0f, 4);
    /* SDL_GL_SwapBuffers swaps SDL's own display/surface: it is the
       compositor-friendly path, called here from a non-main thread. */
    SDL_GL_SwapBuffers();
    g_rt.frames++;
  }
  GLenum e = glGetError();
  g_rt.ok = e == GL_NO_ERROR && g_rt.frames > 0;
  if (e) snprintf(g_rt.err, sizeof g_rt.err, "glError 0x%x", e);
  egl.MakeCurrent(g_rt.dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  g_rt.done = 1;
  return NULL;
}

static void phase_d_render_thread(void) {
  g_rt.dpy = egl.GetCurrentDisplay();
  g_rt.ctx = egl.GetCurrentContext();
  g_rt.surf = egl.GetCurrentSurface(EGL_DRAW);
  INFO("egl.current", "dpy=%p ctx=%p surf=%p", g_rt.dpy, g_rt.ctx, g_rt.surf);
  if (!g_rt.ctx || g_rt.ctx == EGL_NO_CONTEXT) {
    RESULT("D.render_from_second_thread", 0, "no current EGL context to hand over");
    return;
  }
  EGLint cfg_id = -1, client = -1;
  egl.QueryContext(g_rt.dpy, g_rt.ctx, EGL_CONFIG_ID, &cfg_id);
  egl.QueryContext(g_rt.dpy, g_rt.ctx, EGL_CONTEXT_CLIENT_VERSION, &client);
  INFO("egl.context", "config_id=%d client_version=%d", cfg_id, client);
  if (egl.QueryString) {
    INFO("egl.vendor", "%s", egl.QueryString(g_rt.dpy, EGL_VENDOR));
    INFO("egl.version", "%s", egl.QueryString(g_rt.dpy, EGL_VERSION));
    INFO("egl.extensions", "%s", egl.QueryString(g_rt.dpy, EGL_EXTENSIONS));
  }
  /* hand the context to another thread; keep pumping SDL events here */
  egl.MakeCurrent(g_rt.dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  pthread_t th;
  pthread_create(&th, NULL, render_thread, NULL);
  int quit = 0;
  while (!g_rt.done) { pump_events(&quit); SDL_Delay(5); }
  pthread_join(th, NULL);
  int back = egl.MakeCurrent(g_rt.dpy, g_rt.surf, g_rt.surf, g_rt.ctx);
  RESULT("D.render_from_second_thread", g_rt.ok && back, "%d frames (%.1f fps) %s; main re-acquire=%d",
         g_rt.frames, g_rt.frames / 5.0, g_rt.err, back);
}

/* ---------- phase E ---------- */
static struct { EGLConfig cfg; GLuint tex; int ok; char err[128]; } g_up;

static void* upload_thread(void* arg) {
  (void)arg;
  const EGLint ctx_attr[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
  const EGLint pb_attr[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
  EGLContext c = egl.CreateContext(g_rt.dpy, g_up.cfg, g_rt.ctx, ctx_attr);
  EGLSurface s = c ? egl.CreatePbufferSurface(g_rt.dpy, g_up.cfg, pb_attr) : EGL_NO_SURFACE;
  if (!c || !s || !egl.MakeCurrent(g_rt.dpy, s, s, c)) {
    snprintf(g_up.err, sizeof g_up.err, "ctx=%p pbuf=%p eglError=0x%x", c, s, egl.GetError());
    if (s) egl.DestroySurface(g_rt.dpy, s);
    if (c) egl.DestroyContext(g_rt.dpy, c);
    return NULL;
  }
  enum { N = 128 };
  static uint8_t px[N * N * 4];
  for (int i = 0; i < N * N; i++) { px[i * 4] = 40; px[i * 4 + 1] = 200; px[i * 4 + 2] = 60; px[i * 4 + 3] = 255; }
  glGenTextures(1, &g_up.tex);
  glBindTexture(GL_TEXTURE_2D, g_up.tex);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, N, N, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
  glFinish();
  g_up.ok = glGetError() == GL_NO_ERROR;
  egl.MakeCurrent(g_rt.dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  egl.DestroySurface(g_rt.dpy, s);
  egl.DestroyContext(g_rt.dpy, c);  /* texture survives: owned by the share group */
  return NULL;
}

static void phase_e_shared_context(void) {
  EGLint cfg_id = -1, n = 0;
  egl.QueryContext(g_rt.dpy, g_rt.ctx, EGL_CONFIG_ID, &cfg_id);
  EGLConfig cfgs[64];
  egl.GetConfigs(g_rt.dpy, cfgs, 64, &n);
  INFO("egl.num_configs", "%d", n);
  g_up.cfg = NULL;
  for (int i = 0; i < n; i++) {
    EGLint id, st, rt, r, g, b, a, d, s;
    egl.GetConfigAttrib(g_rt.dpy, cfgs[i], EGL_CONFIG_ID, &id);
    egl.GetConfigAttrib(g_rt.dpy, cfgs[i], EGL_SURFACE_TYPE, &st);
    egl.GetConfigAttrib(g_rt.dpy, cfgs[i], EGL_RENDERABLE_TYPE, &rt);
    egl.GetConfigAttrib(g_rt.dpy, cfgs[i], EGL_RED_SIZE, &r);
    egl.GetConfigAttrib(g_rt.dpy, cfgs[i], EGL_GREEN_SIZE, &g);
    egl.GetConfigAttrib(g_rt.dpy, cfgs[i], EGL_BLUE_SIZE, &b);
    egl.GetConfigAttrib(g_rt.dpy, cfgs[i], EGL_ALPHA_SIZE, &a);
    egl.GetConfigAttrib(g_rt.dpy, cfgs[i], EGL_DEPTH_SIZE, &d);
    egl.GetConfigAttrib(g_rt.dpy, cfgs[i], EGL_STENCIL_SIZE, &s);
    INFO("egl.config", "id=%2d rgba=%d%d%d%d depth=%2d stencil=%d surf=0x%x renderable=0x%x%s", id, r, g, b, a,
         d, s, st, rt, id == cfg_id ? "  <- current" : "");
    if (id == cfg_id && (st & EGL_PBUFFER_BIT)) g_up.cfg = cfgs[i];
  }
  if (!g_up.cfg) /* fall back to any ES2 pbuffer-capable config */
    for (int i = 0; i < n && !g_up.cfg; i++) {
      EGLint st, rt;
      egl.GetConfigAttrib(g_rt.dpy, cfgs[i], EGL_SURFACE_TYPE, &st);
      egl.GetConfigAttrib(g_rt.dpy, cfgs[i], EGL_RENDERABLE_TYPE, &rt);
      if ((st & EGL_PBUFFER_BIT) && (rt & EGL_OPENGL_ES2_BIT)) g_up.cfg = cfgs[i];
    }
  if (!g_up.cfg) { RESULT("E.shared_ctx_upload_thread", 0, "no pbuffer-capable ES2 config"); return; }
  pthread_t th;
  pthread_create(&th, NULL, upload_thread, NULL);
  pthread_join(th, NULL);
  int drawn = 0;
  if (g_up.ok) { /* draw the texture uploaded by the other context */
    int quit = 0;
    for (int f = 0; f < 60; f++) {
      pump_events(&quit);
      draw_scene(f / 20.0f, 0);
      glUseProgram(g_tex_prog);
      glBindTexture(GL_TEXTURE_2D, g_up.tex);
      glUniform4f(glGetUniformLocation(g_tex_prog, "u_tint"), 1, 1, 1, 1);
      set_xform(g_tex_prog, 0, 0.6f, 0.6f, 0.2f * H / W, 0.2f);
      draw_quad();
      SDL_GL_SwapBuffers();
    }
    drawn = glGetError() == GL_NO_ERROR;
  }
  RESULT("E.shared_ctx_upload_thread", g_up.ok && drawn, "%s", g_up.ok ? "texture shared across contexts" : g_up.err);
}

/* ---------- phase F ---------- */
static void phase_f_interactive(void) {
  LOG("phase F: 20 s interactive. Touch the screen; watch for flicker. Top-left corner quits.");
  double t0 = spike_now_ms();
  int quit = 0, touches = 0, frames = 0;
  float tx = -2, ty = -2;
  while (spike_now_ms() - t0 < 20000 && !quit) {
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
      if (e.type == SDL_QUIT) quit = 1;
      if (e.type == SDL_MOUSEBUTTONDOWN || (e.type == SDL_MOUSEMOTION && e.motion.state)) {
        int x = e.type == SDL_MOUSEMOTION ? e.motion.x : e.button.x;
        int y = e.type == SDL_MOUSEMOTION ? e.motion.y : e.button.y;
        int finger = e.type == SDL_MOUSEMOTION ? e.motion.which : e.button.which;
        if (e.type == SDL_MOUSEBUTTONDOWN) {
          touches++;
          LOG("touch down finger=%d at %d,%d", finger, x, y);
          if (x < 80 && y < 80) quit = 1;
        }
        tx = 2.0f * x / W - 1;
        ty = 1 - 2.0f * y / H;
      }
      if (e.type == SDL_KEYDOWN) LOG("key sym=%d unicode=%d", e.key.keysym.sym, e.key.keysym.unicode);
      if (e.type == SDL_ACTIVEEVENT) LOG("active gain=%d state=%d", e.active.gain, e.active.state);
    }
    draw_scene((float)(spike_now_ms() - t0) / 1000.0f, 2);
    glUseProgram(g_tex_prog);
    glBindTexture(GL_TEXTURE_2D, g_checker);
    glUniform4f(glGetUniformLocation(g_tex_prog, "u_tint"), 0.2f, 1, 0.2f, 1);
    set_xform(g_tex_prog, 0, tx, ty, 0.004f, 1);
    draw_quad();
    set_xform(g_tex_prog, 0, tx, ty, 1, 0.006f);
    draw_quad();
    SDL_GL_SwapBuffers();
    frames++;
  }
  INFO("F.touches", "%d", touches);
  INFO("F.fps", "%.1f", frames * 1000.0 / (spike_now_ms() - t0));
  LOG("If the screen flickered on touch, record that in the results: FLICKER = FAIL.");
}

int main(int argc, char** argv) {
  (void)argc; (void)argv;
  spike_log_open("s2");
  spike_chdir_self();
  FILE* mf = fopen("/media/internal/ytspike-s2.mode", "r");
  if (mf) {
    if (fscanf(mf, "%31s", g_mode) != 1) strcpy(g_mode, "sdl2");
    fclose(mf);
  }
  INFO("mode", "%s", g_mode);

  PDL_Err pe = PDL_Init(0);
  INFO("PDL_Init", "%d", pe);
  if (SDL_Init(SDL_INIT_VIDEO) != 0) {
    RESULT("SDL_Init", 0, "%s", SDL_GetError());
    return spike_finish();
  }
  int major = strcmp(g_mode, "sdl1") == 0 ? 1 : 2;
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, major);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, major == 1 ? 1 : 0);
  SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
  SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);
  int bpp = strcmp(g_mode, "sdl2") == 0 ? 32 : 0;
  double t0 = spike_now_ms();
  SDL_Surface* screen = SDL_SetVideoMode(0, 0, bpp, SDL_OPENGL);
  if (!screen) {
    LOG("stencil 8 request failed (%s); retrying without stencil", SDL_GetError());
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);
    screen = SDL_SetVideoMode(0, 0, bpp, SDL_OPENGL);
  }
  RESULT("SDL_SetVideoMode", screen != NULL, "%s major=%d bpp=%d -> %s (%.0f ms)", g_mode, major, bpp,
         screen ? "ok" : SDL_GetError(), spike_now_ms() - t0);
  if (!screen) return spike_finish();
  W = screen->w;
  H = screen->h;
  RESULT("SDL.native_resolution", W == 1024 && H == 768, "surface %dx%d flags=0x%x", W, H, screen->flags);
  PDL_ScreenTimeoutEnable(PDL_FALSE);
  int sv = 0;
  SDL_GL_GetAttribute(SDL_GL_STENCIL_SIZE, &sv);
  INFO("SDL.stencil_size", "%d", sv);

  load_egl();
  phase_a_capabilities();
  const char* ver = (const char*)glGetString(GL_VERSION);
  if (!ver || !strstr(ver, "OpenGL ES 2.")) {
    LOG("no GLES2 context; skipping render phases");
    SDL_Quit();
    PDL_Quit();
    return spike_finish();
  }
  g_tex_prog = program(kVS, kFSTex);
  g_yuv_prog = program(kVS, kFSYuv);
  RESULT("A.shaders_link", g_tex_prog && g_yuv_prog, "texture + YUV->RGB programs");
  g_checker = make_checker();
  spike_sync();

  phase_b_main_render();
  spike_sync();
  phase_c_yuv_upload();
  spike_sync();
  if (egl.GetCurrentContext) {
    phase_d_render_thread();
    spike_sync();
    phase_e_shared_context();
  } else {
    RESULT("D.render_from_second_thread", 0, "libEGL.so not loadable");
  }
  spike_sync();
  phase_f_interactive();
  SDL_Quit();
  PDL_Quit();
  return spike_finish();
}
