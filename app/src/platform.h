// vitayt: Starboard 15 platform for HP TouchPad (webOS 3.x, PDK, SDL 1.2).
// Shared declarations between the platform's translation units.
#pragma once

#include <stdint.h>
#include <stdio.h>

#include <string>

#include "starboard/configuration.h"
#include "starboard/event.h"
#include "starboard/window.h"

// ---------------------------------------------------------------- logging
// Everything goes to one log file (stdout and stderr are redirected to it in
// main). PLOG lines are prefixed with seconds since start.
void PlatformLog(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
#define PLOG(...) PlatformLog(__VA_ARGS__)

// ---------------------------------------------------------------- config
// Paths and tunables. Defaults suit the TouchPad; most can be overridden in
// <data>/config.txt ("key=value" lines, '#' comments). See config.cc.
struct PlatformConfig {
  std::string app_dir;   // the installed app (read-only)
  std::string content;   // Evergreen content dir (fonts/, ssl/, web/)
  std::string fonts;     // system fonts: fonts.xml + font files
  std::string data;      // writable root: log/, storage/, config
  std::string cache;     // Cobalt's disk cache (default <data>/cache)
  std::string firmware;  // from /etc/palm-build-info

  // Device identity reported to Cobalt (and so in the User-Agent).
  std::string brand = "HP";
  std::string model = "TouchPad";
  std::string model_year = "2011";
  std::string friendly_name = "HP TouchPad";
  std::string chipset = "APQ8060";
  std::string platform_name = "Linux armv7l; webOS";
  std::string device_type = "OTT";

  std::string url;  // --url for Cobalt; empty = Evergreen's built-in default

  int64_t cpu_memory_budget = 400ll << 20;  // S5: ~400 MB is safe
  bool jit = true;                // V8 JIT: the TouchPad allows RWX memory (S1)
  std::string rasterizer = "direct-gles";
  int swap_interval = 1;
  bool quic = false;
  float min_frame_ms = 1000.f / 30;  // cap UI rendering at 30 fps
  bool filter_gl_extensions = true;  // advertise only what Skia/Cobalt need
  bool gl_trace = false;             // log every eglGetProcAddress lookup
  bool egl_trace = false;             // log Cobalt's EGL calls (bring-up)
  bool grab_frames = false;          // save rendered frames as PPM (2.3 MB each)
  bool grab_full = true;             // full resolution (else 1/4 scale)
  std::string gl_hide_extensions;    // extra GL extensions to hide, comma-separated
  int image_cache_mb = 24;
  // Cobalt draws a frame at least this often even when nothing changed, so
  // SDL events (pumped after each swap) keep flowing. 33 ms after input.
  float idle_frame_ms = 50.f;
  int max_video_height = 480;  // 720 in Lunacy on 4 cores or more (config.cc)
  int video_threads = 1;       // S4: on the TouchPad a second one never helped (cpu1 offline)
  // How the 16:9 YouTube UI meets the 4:3 screen: "crop" lays the page out at
  // full height (1365x768) and lets the right edge fall off the screen, so
  // the left-side menu stays visible; "letterbox" keeps 1024x576 with bars.
  // Full-screen video is always shown whole, letterboxed.
  bool debug = false;  // config debug=1: log.txt, inject.txt, frame grabs, status lines
  std::string ui_fit = "crop";
  float crop_zoom = 1.06f;  // crop mode: zoom and left shift that put YouTube's
  float crop_left = 28.f;   // menu and account icon near the top-left corner
  // Rotation (window_gl.cc): follow the device. The sensor's "normal" is
  // rot_normal quarter turns from the panel's landscape (TouchPad 1, Go 0,
  // set in config.cc); PDL_SetOrientation's
  // 0 is rot_pdl quarter turns off ours.
  bool rotate = true;
  int rot_normal = 0;
  int rot_pdl = 0;
  int thread_nice = 5;  // Cobalt's threads yield to webOS services (novacom!)  // S4: 360p30 decodes at 2.2x realtime, 480p barely
};
extern PlatformConfig g_cfg;

void ConfigLoad(const std::string& app_dir, const std::string& data_dir);
void ConfigDump();

// ---------------------------------------------------------------- events
// Scheduled callbacks (SbEventSchedule) run on the main thread, interleaved
// with SDL input polling. Returns the number of callbacks run.
int EventsPump(int64_t max_wait_us);
// Ask the main loop to exit (SbSystemRequestStop).
void EventsRequestStop(int level);
bool EventsStopRequested(int* level);
// Wakes a main loop blocked in EventsPump.
void EventsWake();

// Dispatch an event to Cobalt (main thread only). Set by main.
using EventHandler = void (*)(const SbEvent*);
extern EventHandler g_sb_event_handle;
void SendEvent(SbEventType type, void* data);

// ---------------------------------------------------------------- window + GL
// Creates the SDL/PDL full-screen GLES2 surface. Must run on the main thread
// before Cobalt starts. Returns false (and logs why) on failure.
bool DisplayInit();
void DisplayShutdown();
struct SbGlesInterface;
bool InLunacy();  // running in Lunacy (webOS on Android), not on a webOS device
bool InLuneOS();  // running on LuneOS, through its PDK runtime (pdk-run)
// lunacy.cc: updating in Lunacy. LunacyInstall sets the sign-in aside and asks
// Lunacy to install; the new version takes it back as it starts.
bool LunacyInstall(const std::string& ipk_url);
void LunacyRestoreAfterUpdate(const std::string& app_dir, const std::string& data);
void LuneFitTick();  // LuneOS: let the window take the size of the card (window_gl.cc)
const SbGlesInterface* RealGles();  // the device's GLES2, unwrapped
bool GlContextCurrent();            // a GL context is current on this thread
// The screen as the user holds it: "screen px" everywhere (touches, the
// remote, popups) are in this upright frame, DisplayWidth() x DisplayHeight()
// (768x1024 in portrait). The GL surface itself never turns: ScreenRotation()
// quarter turns map screen px onto it (ScreenToPanel).
int DisplayWidth();
int DisplayHeight();
int ScreenRotation();   // 0..3; odd = portrait
void ScreenToPanel(int rot, float x, float y, float* px, float* py);
void PanelToScreen(int rot, float px, float py, float* x, float* y);
void OrientationPoll();  // render thread, every frame: the PDL orientation sensor
void ForceRotation(int rot);  // debug (inject "rotate N"); -1 = follow the sensor
int LayoutWidth();      // width Cobalt lays the page out at (crop: 1365)
int LayoutHeight();     // its height (the panel's: 768)
// Page -> screen px: scaled by s, shifted by (ox, oy), then turned onto the
// panel by rot (see RootTransformMatrix).
struct RootTransform { float s, ox, oy; int rot; };  // screen = s * page + (ox, oy)
bool WantedRootTransform(RootTransform* t);   // false = identity
void NoteRootTransform(bool on, const RootTransform& t);  // what Cobalt was told
bool AppliedRootTransform(RootTransform* t);
// page -> panel px: panel = (m[0] x + m[1] y + m[2], m[3] x + m[4] y + m[5])
void RootTransformMatrix(const RootTransform& t, float m[6]);
void RequestPageTransformUpdate();  // main thread
// Is YouTube's search page showing? (input.cc asks on search-box taps and
// on Enter from the webOS keyboard.) Ask, then poll: -1 until the next frame
// has been checked, then (once) 0 no, 1 yes, 3 yes and its SEARCH button too.
void AskSearchPage();
void LatencyMark();  // debug: log when the next change reaches the screen
int SearchPageAnswer();
bool TransformAllowed();
bool OnMainThread();  // main.cc: Cobalt's browser thread (SbEventHandle runs here)            // startup frames are done
bool PlayerVideoActive();  // player.cc: a video is presenting frames
// updater.cc: once-per-launch GitHub release check and its popup
void UpdaterStart();
bool UpdaterPump();     // main thread; false = quit (an update is being installed)
bool UpdaterVisible();
void UpdaterTouch(bool down, float x, float y);  // screen px, while visible
void UpdaterTouchMove(float y);                   // finger 0 dragging: scrolls the notes
void UpdaterDismiss();
void UpdaterReposition();  // the screen turned: re-center the popup
// updater.cc: a message panel with an OK button, in the update popup's style
// (main thread). Touches and Back/Enter go to it while it is up.
void NoticeShow(const char* title, const char* text);
bool NoticeVisible();
// media.cc: shows the "needs DRM" notice when YouTube only offered a video
// encrypted (main thread, every loop); player.cc reports players.
void MediaNoticeTick();
void MediaPlayerCreated(bool needs_drm);
// osk.cc: the webOS virtual keyboard
void OskShow();
void OskHide();
bool OskActive();
void OskApplyKeyboard();   // render thread
int InputMaxGapMs();       // input.cc: longest gap between input polls, then reset
bool PlayerIsPlaying();    // player.cc: some player has playback rate > 0
bool PlayerFramesMoving(); // player.cc: playing, and a new frame shown in the last 3 s
void MusicApply();         // music.cc: render thread, every frame
bool MusicPlayingOn();     // input.cc: the screen went off in music mode, and the app isn't back yet
bool MusicScreenOn();      // music.cc: the display is known to be on, not dimmed or off
bool MusicScreenOff();     // music.cc: the display is known to be dimmed or off
void ScreenTimeoutApply(); // window_gl.cc: render thread, every frame
long DisplaySwapCount();
SbWindow CurrentWindow();  // null until Cobalt calls SbWindowCreate

// ---------------------------------------------------------------- input
// SDL events are pumped on Cobalt's render thread, right after each swap,
// where the GL context is current: Palm SDL serves the compositor's
// card-snapshot request (EsdCopyBuffers in libeglwebos) inside its event
// pump, and that crashes on a thread without the context. InputCollect()
// (render thread) moves SDL's events into a queue; InputPump() (main thread)
// turns them into Starboard input. Returns false when the user closed the app.
void InputCollect();
bool InputPump();
extern volatile int64_t g_last_input_us;

void NetStats(long long* rx, long long* tx, int* open, int* connects, int* errors);  // socket.cc
void NetWatchStart();  // reports Wi-Fi drops to Cobalt (socket.cc)
bool NetIsUp();

// ---------------------------------------------------------------- misc
int64_t NowUs();  // monotonic microseconds
void SbPlatformNoteCall(const char* api, const char* detail);
void* SbPlatformResolve(const char* name, bool* is_stub);
void SbPlatformDumpCallSummary();
const void* ExtensionLookup(const char* name);  // extensions.cc
