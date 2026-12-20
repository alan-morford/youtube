// Cobalt extensions the platform provides (SbSystemGetExtension):
//   dev.cobalt.extension.Configuration  JIT on, rasterizer, cache sizes, QUIC
//   dev.cobalt.extension.Graphics       frame-rate cap, frames after input
// Without the Configuration extension Cobalt falls back to built-in defaults,
// notably V8 --jitless (all of YouTube's JavaScript interpreted), as the PS
// Vita port found. The TouchPad allows RWX memory (spike S1), so JIT is on.
#include <string.h>

#include "platform.h"
#include "starboard/extension/configuration.h"
#include "starboard/extension/graphics.h"

namespace {

// ---------------------------------------------------------------- Configuration (v3)
const char* ExitStrategy() { return "stop"; }
bool DirtyRegionOnly() { return false; }
int SwapInterval() { return g_cfg.swap_interval; }
const char* FallbackSplash() { return "h5vcc-embedded://black_splash_screen.html"; }
bool EnableQuic() { return g_cfg.quic; }
int SkiaCache() { return 4 * 1024 * 1024; }
int OffscreenCache() { return -1; }
int EncodedImageCache() { return 2 * 1024 * 1024; }
int ImageCache() { return g_cfg.image_cache_mb * 1024 * 1024; }
int LocalTypefaceCache() { return 8 * 1024 * 1024; }
int RemoteTypefaceCache() { return 4 * 1024 * 1024; }
int MeshCache() { return 1024 * 1024; }
int SoftwareSurfaceCache() { return 4 * 1024 * 1024; }
float ImageCacheVideoMultiplier() { return 1.0f; }
int GlyphAtlasWidth() { return -1; }
int GlyphAtlasHeight() { return -1; }
int JsGcThreshold() { return 16 * 1024 * 1024; }
int ReduceCpu() { return -1; }
int ReduceGpu() { return -1; }
bool GcZeal() { return false; }
const char* Rasterizer() { return g_cfg.rasterizer.c_str(); }
bool EnableJit() { return g_cfg.jit; }
const char* SplashTopics() { return ""; }
bool StoreCompiledJs() { return true; }

const CobaltExtensionConfigurationApi kConfiguration = {
    kCobaltExtensionConfigurationName, 3, ExitStrategy, DirtyRegionOnly, SwapInterval, FallbackSplash, EnableQuic,
    SkiaCache, OffscreenCache, EncodedImageCache, ImageCache, LocalTypefaceCache, RemoteTypefaceCache, MeshCache,
    SoftwareSurfaceCache, ImageCacheVideoMultiplier, GlyphAtlasWidth, GlyphAtlasHeight, JsGcThreshold, ReduceCpu,
    ReduceGpu, GcZeal, Rasterizer, EnableJit, SplashTopics, StoreCompiledJs,
};

// ---------------------------------------------------------------- Graphics (v6)
// Max interval: Cobalt otherwise draws only when something changed, and idle
// pages make no swaps for minutes (seen here and on the PS Vita). SDL events
// are pumped after each swap (input.cc), so a frame is forced every
// idle_frame_ms, and every 33 ms for 2 s after input.
float MaxFrameInterval() {
  int64_t last = g_last_input_us;
  return last && NowUs() - last < 2000000 ? 33.f : g_cfg.idle_frame_ms;
}
float MinFrameInterval() { return g_cfg.min_frame_ms; }
bool MapToMesh() { return false; }
bool ClearOnShutdown(float* r, float* g, float* b, float* a) {
  *r = *g = *b = 0;
  *a = 1;
  return true;
}
bool MeshColorAdjust(CobaltExtensionGraphicsMapToMeshColorAdjustment*) { return false; }
bool RenderRootTransform(float* m00, float* m01, float* m02, float* m10, float* m11, float* m12, float* m20,
                         float* m21, float* m22) {
  // Cobalt asks from each web module's thread (the page, the splash screen),
  // which put the transform on their own layer, and from the browser thread
  // (ours, the main thread), which puts it on top of everything: answering
  // both scaled the page twice (0.56, clipped to 768x432). So the browser
  // thread always gets "none".
  if (OnMainThread()) return false;
  RootTransform t;
  bool on = WantedRootTransform(&t);
  NoteRootTransform(on, t);
  if (!on) return false;
  float m[6];
  RootTransformMatrix(t, m);  // scale, shift, and the screen's rotation
  *m00 = m[0]; *m01 = m[1]; *m02 = m[2];
  *m10 = m[3]; *m11 = m[4]; *m12 = m[5];
  *m20 = 0;    *m21 = 0;    *m22 = 1;
  return true;
}
void ReportFullyDrawn() { PLOG("graphics: Cobalt reports the page fully drawn"); }

const CobaltExtensionGraphicsApi kGraphics = {
    kCobaltExtensionGraphicsName, 6, MaxFrameInterval, MinFrameInterval, MapToMesh, ClearOnShutdown,
    MeshColorAdjust, RenderRootTransform, ReportFullyDrawn,
};

}  // namespace

const void* ExtensionLookup(const char* name) {
  if (!strcmp(name, kCobaltExtensionConfigurationName)) return &kConfiguration;
  if (!strcmp(name, kCobaltExtensionGraphicsName)) return &kGraphics;
  return nullptr;
}
