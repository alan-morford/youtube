// Platform configuration: TouchPad defaults, optionally overridden by
// <data>/config.txt. Keys (all optional):
//   url=https://www.youtube.com/tv      Cobalt start URL
//   jit=1|0                             V8 JIT (default 1)
//   rasterizer=direct-gles|hardware     Cobalt rasterizer
//   swap_interval=1                     eglSwapInterval
//   quic=0|1                            QUIC over UDP
//   min_frame_ms=33.3                   UI frame-rate cap (0 = none)
//   idle_frame_ms=50                    longest gap between frames (input latency)
//   memory_mb=400                       what Cobalt is told it may use
//   image_cache_mb=24                   decoded image (thumbnail) cache
//   filter_gl_extensions=1|0            hide extensions Cobalt doesn't need
//   gl_trace=0|1                        log every GL proc-address lookup
//   max_video_height=480                highest H.264 resolution offered (Lunacy: 720)
//   video_threads=1                     H.264 decoder threads (Lunacy: up to 4)
//   debug=1                             log.txt + test hooks (inject.txt, grab)
//   ui_fit=crop|letterbox               16:9 UI on the 4:3 screen (see platform.h)
//   crop_zoom=1.06 crop_left=28         crop mode: pull the left menu into the corner
//   thread_nice=5                       nice value for Cobalt's threads
//   rotate=1|0                          follow the device's orientation (0: landscape only)
//   rot_normal=0 rot_pdl=0              sensor / PDL_SetOrientation offsets (quarter turns)
//   gl_hide_extensions=A,B              GL extensions not to advertise (experiments)
//   grab_frames=1 grab_full=1           save frames as <data>/frame-<n>.ppm
//   brand= model= model_year= friendly_name= chipset= platform_name=
//   device_type=                        device identity (User-Agent)
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <algorithm>

#include "platform.h"

PlatformConfig g_cfg;

namespace {

std::string Trim(const std::string& s) {
  size_t b = s.find_first_not_of(" \t\r\n"), e = s.find_last_not_of(" \t\r\n");
  return b == std::string::npos ? "" : s.substr(b, e - b + 1);
}

bool Bool(const std::string& v) { return v == "1" || v == "true" || v == "yes" || v == "on"; }

std::string ReadFirmware(std::string* build) {
  FILE* f = fopen("/etc/palm-build-info", "r");
  std::string v;
  char line[256];
  while (f && fgets(line, sizeof line, f)) {
    line[strcspn(line, "\n")] = 0;
    if (!strncmp(line, "PRODUCT_VERSION_STRING=", 23)) v = line + 23;
    if (!strncmp(line, "BUILDNAME=", 10)) *build = line + 10;  // Nova-HP-Topaz, Nova-HP-Opal
  }
  if (f) fclose(f);
  // "HP webOS 3.0.5" -> "3.0.5"
  size_t sp = v.find_last_of(' ');
  return sp == std::string::npos ? v : v.substr(sp + 1);
}

}  // namespace

// Lunacy sets LUNACY_PDK_* for every PDK app it starts; webOS knows none of them.
bool InLunacy() { return getenv("LUNACY_PDK_SCREEN_W") != nullptr; }

// LuneOS starts PDK apps with /opt/pdk/pdk-run, which sets this for its libpdl.
bool InLuneOS() { return getenv("PDK_APP_DIR") != nullptr; }

void ConfigLoad(const std::string& app_dir, const std::string& data_dir) {
  g_cfg.app_dir = app_dir;
  g_cfg.content = app_dir + "/content";
  g_cfg.fonts = app_dir + "/fonts";
  g_cfg.data = data_dir;
  // Inside the app's own folder (cryptofs, not FAT: Cobalt's disk cache on
  // FAT /media/internal stalled YouTube's start-up), capped at 32 MB
  // (kSbMaxSystemPathCacheDirectorySize). Uninstalling removes it.
  g_cfg.cache = data_dir + "/cache";
  std::string build;
  g_cfg.firmware = ReadFirmware(&build);
  // The orientation sensor's "normal" is the device's natural way up: the
  // TouchPad's is portrait (a quarter turn from its landscape panel), the
  // TouchPad Go's is landscape.
  if (build.find("Topaz") != std::string::npos) g_cfg.rot_normal = 1;
  if (g_cfg.firmware.empty()) g_cfg.firmware = "3.0.5";
  // Android devices and LuneOS's are far faster than a TouchPad: with four
  // cores to decode on, offer 720p too. YouTube still picks the quality.
  if (InLunacy() || InLuneOS()) {
    int cores = static_cast<int>(sysconf(_SC_NPROCESSORS_CONF));
    g_cfg.video_threads = std::max(1, std::min(cores, 4));
    if (cores >= 4) g_cfg.max_video_height = 720;
  }

  std::string path = data_dir + "/config.txt";
  FILE* f = fopen(path.c_str(), "r");
  if (!f) return;
  char line[512];
  while (fgets(line, sizeof line, f)) {
    std::string l = Trim(line);
    if (l.empty() || l[0] == '#') continue;
    size_t eq = l.find('=');
    if (eq == std::string::npos) continue;
    std::string k = Trim(l.substr(0, eq)), v = Trim(l.substr(eq + 1));
    if (k == "url") g_cfg.url = v;
    else if (k == "cache_dir") g_cfg.cache = v;
    else if (k == "jit") g_cfg.jit = Bool(v);
    else if (k == "rasterizer") g_cfg.rasterizer = v;
    else if (k == "swap_interval") g_cfg.swap_interval = atoi(v.c_str());
    else if (k == "quic") g_cfg.quic = Bool(v);
    else if (k == "min_frame_ms") g_cfg.min_frame_ms = strtof(v.c_str(), nullptr);
    else if (k == "idle_frame_ms") g_cfg.idle_frame_ms = strtof(v.c_str(), nullptr);
    else if (k == "memory_mb") g_cfg.cpu_memory_budget = int64_t(atoi(v.c_str())) << 20;
    else if (k == "image_cache_mb") g_cfg.image_cache_mb = atoi(v.c_str());
    else if (k == "filter_gl_extensions") g_cfg.filter_gl_extensions = Bool(v);
    else if (k == "gl_trace") g_cfg.gl_trace = Bool(v);
    else if (k == "egl_trace") g_cfg.egl_trace = Bool(v);
    else if (k == "grab_frames") g_cfg.grab_frames = Bool(v);
    else if (k == "grab_full") g_cfg.grab_full = Bool(v);
    else if (k == "gl_hide_extensions") g_cfg.gl_hide_extensions = v;
    else if (k == "max_video_height") g_cfg.max_video_height = atoi(v.c_str());
    else if (k == "video_threads") g_cfg.video_threads = std::max(1, atoi(v.c_str()));
    else if (k == "ui_fit") g_cfg.ui_fit = v;
    else if (k == "debug") g_cfg.debug = atoi(v.c_str()) != 0;
    else if (k == "crop_zoom") g_cfg.crop_zoom = strtof(v.c_str(), nullptr);
    else if (k == "crop_left") g_cfg.crop_left = strtof(v.c_str(), nullptr);
    else if (k == "thread_nice") g_cfg.thread_nice = atoi(v.c_str());
    else if (k == "rotate") g_cfg.rotate = Bool(v);
    else if (k == "rot_normal") g_cfg.rot_normal = atoi(v.c_str());
    else if (k == "rot_pdl") g_cfg.rot_pdl = atoi(v.c_str());
    else if (k == "brand") g_cfg.brand = v;
    else if (k == "model") g_cfg.model = v;
    else if (k == "model_year") g_cfg.model_year = v;
    else if (k == "friendly_name") g_cfg.friendly_name = v;
    else if (k == "chipset") g_cfg.chipset = v;
    else if (k == "platform_name") g_cfg.platform_name = v;
    else if (k == "device_type") g_cfg.device_type = v;
    else PLOG("config: unknown key '%s'", k.c_str());
  }
  fclose(f);
  PLOG("config: read %s", path.c_str());
}

void ConfigDump() {
  PLOG("config: app=%s data=%s cache=%s firmware=%s", g_cfg.app_dir.c_str(), g_cfg.data.c_str(), g_cfg.cache.c_str(),
       g_cfg.firmware.c_str());
  PLOG("config: url=%s jit=%d rasterizer=%s swap_interval=%d quic=%d min_frame_ms=%.1f memory=%lld MB image_cache=%d MB",
       g_cfg.url.empty() ? "(default)" : g_cfg.url.c_str(), g_cfg.jit, g_cfg.rasterizer.c_str(), g_cfg.swap_interval,
       g_cfg.quic, g_cfg.min_frame_ms, (long long)(g_cfg.cpu_memory_budget >> 20), g_cfg.image_cache_mb);
  PLOG("config: max_video_height=%d video_threads=%d filter_gl_extensions=%d gl_trace=%d", g_cfg.max_video_height, g_cfg.video_threads, g_cfg.filter_gl_extensions,
       g_cfg.gl_trace);
  PLOG("config: identity brand=%s model=%s year=%s type=%s", g_cfg.brand.c_str(), g_cfg.model.c_str(),
       g_cfg.model_year.c_str(), g_cfg.device_type.c_str());
}
