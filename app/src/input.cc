// SDL 1.2 (Palm PDK) events -> Starboard input, on the main thread.
//
// YouTube on TV is driven by a D-pad, so touch is translated the way the PS
// Vita port does it (proven with the same YouTube TV app):
//   tap                 pointer click where the finger went down
//   swipe               D-pad steps: the first after kFirstSwipeStep pixels
//                       (so a swipe answers quickly), then one per
//                       kSwipeStep pixels; the content
//                       follows the finger (finger left = Right)
//   two-finger tap      Back (Escape)
//   long press          OK (Return), for places a click doesn't reach
// A Bluetooth keyboard maps directly: arrows, Enter, Esc, Backspace, text.
// Palm SDL reports each finger as a mouse button event with .which = finger.
#include <dlfcn.h>
#include <pthread.h>
#include <string.h>

#include <stdlib.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <string>
#include <vector>

#include "SDL.h"
#include "overlay.h"
#include "platform.h"
#include "starboard/input.h"
#include "starboard/key.h"
#include "starboard/media.h"

volatile int64_t g_last_input_us = 0;

namespace {

constexpr float kSwipeStep = 90.f;     // px per D-pad step (~17 mm on the TouchPad)
constexpr float kFirstSwipeStep = 45.f;  // the first step of a swipe (well past kTapSlop)
constexpr float kTapSlop = 24.f;       // px a tap may wander
constexpr int64_t kLongPressUs = 700000;

void Send(const SbInputData& d) {
  if (d.type == kSbInputEventTypePress) LatencyMark();
  SbInputData copy = d;
  SendEvent(kSbEventTypeInput, &copy);
}

void SendKey(SbKey key, wchar_t ch = 0, unsigned mods = 0, SbInputDeviceType dev = kSbInputDeviceTypeKeyboard) {
  SbInputData d = {};
  d.window = CurrentWindow();
  d.device_type = dev;
  d.key = key;
  d.character = ch;
  d.key_modifiers = mods;
  d.type = kSbInputEventTypePress;
  Send(d);
  d.type = kSbInputEventTypeUnpress;
  Send(d);
}

void SendPointer(SbInputEventType type, float x, float y) {
  SbInputData d = {};
  d.window = CurrentWindow();
  d.type = type;
  d.device_type = kSbInputDeviceTypeTouchScreen;
  d.device_id = 1;
  d.key = kSbKeyMouse1;
  d.position.x = x;
  d.position.y = y;
  d.pressure = type == kSbInputEventTypeUnpress ? 0.f : 0.5f;
  d.size.x = d.size.y = 20.f;
  Send(d);
}

// ---- touch gesture state (finger 0 drives it; others only count)
struct {
  bool down = false;
  int fingers_now = 0, fingers_max = 0;
  float press_x = 0, press_y = 0, anchor_x = 0, anchor_y = 0, x = 0, y = 0;
  bool swiped = false, long_fired = false;
  int64_t press_us = 0;
  bool finger_down[10] = {};
} t;

// ---- on-screen remote: fingers that went down on it
struct RemoteFinger {
  bool active = false;
  OverlayKey key = kOverlayNone;
  int64_t next_repeat = 0;
} g_remote[10];

// The webOS keyboard comes up only when the user taps a search bar.
// YouTube tells the platform nothing about its pages. (Its own native-keyboard
// search pages, which call Cobalt's window.onScreenKeyboard, exist only for
// Apple TV and Nintendo Switch; Cobalt devices get the classic page with its
// letter grid, which never asks.) So a tap in the search bar band at the top
// of the page (design coords, see LooksLikeSearchPage) first checks the next
// frame: on the search page the tap is passed on and the keyboard shown. If
// not (the search bar on Home, Music, News..., which leads to the search page;
// the left menu still open over the box; the results page's short box), it is
// a click, and the page is watched for up to 8 s: once the search page is
// up, the keyboard is shown. Any other touch ends the watch, and any other tap
// puts the keyboard away.
// Enter on the webOS keyboard also looks first: YouTube's focus is on the
// suggestions, so Return would open one; on the search page the grid's SEARCH
// button is tapped instead, which searches for what was typed.
enum KbAsk { kAskNone, kAskTap, kAskRecheck, kAskEnter };
KbAsk g_kb_ask = kAskNone;
float g_kb_tap_x = 0, g_kb_tap_y = 0;  // kAskTap: the held-back click (page px)
int64_t g_kb_deadline = 0;  // waiting for the search-page answer until then
int64_t g_kb_watch_until = 0;  // watching for the search page until then (0: not)
int64_t g_kb_watch_next = 0;   // next look
// The first search after launch is slow (YouTube loads the search page's
// code then): over 3 s on the TouchPad. Later ones take about a second.
constexpr int64_t kWatchUs = 8000000, kWatchStepUs = 250000;

void Click(float x, float y) {
  SendPointer(kSbInputEventTypePress, x, y);
  SendPointer(kSbInputEventTypeUnpress, x, y);
}
// Page coordinates of the design-layout point (x, y): see LooksLikeSearchPage.
void TapDesign(float x, float y) {
  float k = LayoutWidth() / 1365.f;
  Click(x * k, y * k);
}
// Is page point (x, y) in the band where search bars sit? The search page's
// box is y 48..97 from x 111 (both layouts); the other pages' bars share the
// row. Left of x 100 is the left menu (avatar).
bool InSearchBand(float x, float y) {
  float k = LayoutWidth() / 1365.f;
  x /= k;
  y /= k;
  return x >= 100 && y >= 36 && y <= 110;
}

// Do what was waiting for the search-page answer |a| (-1: no frame came,
// do the plain thing).
void KeyboardResolve(KbAsk what, int a) {
  if (what == kAskTap) {
    Click(g_kb_tap_x, g_kb_tap_y);
    if (a > 0 && !PlayerVideoActive()) {
      PLOG("input: tap on the search box: webOS keyboard");
      OskShow();
    } else {
      OskHide();
      g_kb_watch_until = NowUs() + kWatchUs;
      g_kb_watch_next = NowUs() + kWatchStepUs;
    }
  } else if (what == kAskRecheck) {
    if (a > 0 && !PlayerVideoActive()) {
      PLOG("input: search page after the tap: webOS keyboard");
      g_kb_watch_until = 0;
      OskShow();
    }
  } else if (what == kAskEnter) {
    if (a == 3) {
      PLOG("input: Enter on the search page: SEARCH button");
      TapDesign(774, 331);
    } else {
      SendKey(kSbKeyReturn);
    }
  }
}
void AskThenAct(KbAsk what) {
  if (g_kb_ask != kAskNone) KeyboardResolve(g_kb_ask, -1);  // never drop one
  AskSearchPage();
  g_kb_ask = what;
  g_kb_deadline = NowUs() + 600000;
  g_last_input_us = NowUs();  // keeps frames coming, so one gets checked
}
void KeyboardTick() {
  if (g_kb_ask == kAskNone && g_kb_watch_until) {
    int64_t now = NowUs();
    if (now >= g_kb_watch_until || PlayerVideoActive()) {
      g_kb_watch_until = 0;
    } else {
      g_last_input_us = now;  // frames keep coming for the checks
      if (now < g_kb_watch_next) return;
      g_kb_watch_next = now + kWatchStepUs;
      AskThenAct(kAskRecheck);
    }
  }
  if (g_kb_ask == kAskNone) return;
  int a = SearchPageAnswer();
  if (a < 0 && NowUs() < g_kb_deadline) {
    g_last_input_us = NowUs();
    return;
  }
  KbAsk what = g_kb_ask;
  g_kb_ask = kAskNone;
  if (a < 0) PLOG("input: no frame to check for the search page");
  KeyboardResolve(what, a);
}

void RemotePress(OverlayKey k) {
  if (k == kOverlayBack) OskHide();
  SbKey key = OverlaySbKey(k);
  if (key == kSbKeyUnknown) return;
  SbInputData d = {};
  d.window = CurrentWindow();
  d.device_type = kSbInputDeviceTypeRemote;
  d.key = key;
  d.type = kSbInputEventTypePress;
  Send(d);
  d.type = kSbInputEventTypeUnpress;
  Send(d);
}

void RemoteTick() {  // auto-repeat held D-pad directions
  int64_t now = NowUs();
  for (auto& f : g_remote)
    if (f.active && OverlayRepeats(f.key) && now >= f.next_repeat) {
      RemotePress(f.key);
      f.next_repeat = now + 140000;
      g_last_input_us = now;
    }
}

// Screen -> page coordinates: the page may be drawn scaled and shifted
// (letterbox, widescreen, crop zoom), so taps are mapped back.
void ToPage(float* x, float* y) {
  RootTransform t;
  if (AppliedRootTransform(&t)) {  // (screen px: the rotation is already undone)
    *x = (*x - t.ox) / t.s;
    *y = (*y - t.oy) / t.s;
  }
}

bool g_popup_finger[10] = {};  // fingers that went down on the update popup

void TouchDown(int finger, float x, float y) {
  if (UpdaterVisible()) {  // modal: every touch goes to it
    if (finger >= 0 && finger < 10) g_popup_finger[finger] = true;
    if (finger == 0) UpdaterTouch(true, x, y);
    else UpdaterDismiss();  // a second finger: the two-finger Back
    g_last_input_us = NowUs();
    return;
  }
  if (finger >= 0 && finger < 10) {
    OverlayHit h = OverlayHitTest(x, y);
    if (h.hit) {
      g_remote[finger] = {true, h.key, NowUs() + 450000};
      OverlaySetPressed(h.key);
      if (h.key != kOverlayToggle) RemotePress(h.key);
      g_last_input_us = NowUs();
      return;
    }
  }
  ToPage(&x, &y);
  if (finger < 0 || finger >= 10) return;
  g_kb_watch_until = 0;  // the user moved on
  if (g_kb_ask == kAskRecheck) g_kb_ask = kAskNone;
  if (!t.finger_down[finger]) { t.finger_down[finger] = true; t.fingers_now++; }
  if (t.fingers_now > t.fingers_max) t.fingers_max = t.fingers_now;
  g_last_input_us = NowUs();
  if (finger != 0) return;
  t.down = true;
  t.press_x = t.anchor_x = t.x = x;
  t.press_y = t.anchor_y = t.y = y;
  t.swiped = t.long_fired = false;
  t.press_us = NowUs();
}

void TouchMove(int finger, float x, float y) {
  if (finger == 0 && g_popup_finger[0]) {  // screen px, like the popup
    UpdaterTouchMove(y);
    return;
  }
  if (finger >= 0 && finger < 10 && (g_remote[finger].active || g_popup_finger[finger])) return;
  ToPage(&x, &y);
  if (finger != 0 || !t.down) return;
  t.x = x;
  t.y = y;
  if (t.fingers_max > 1 || t.long_fired) return;
  float dx = x - t.anchor_x, dy = y - t.anchor_y;
  float ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
  float step = t.swiped ? kSwipeStep : kFirstSwipeStep;
  if (ax >= step && ax >= ay) {
    SendKey(dx < 0 ? kSbKeyRight : kSbKeyLeft);
    t.anchor_x += dx < 0 ? -step : step;
    t.anchor_y = y;
    t.swiped = true;
    g_last_input_us = NowUs();
  } else if (ay >= step) {
    SendKey(dy < 0 ? kSbKeyDown : kSbKeyUp);
    t.anchor_y += dy < 0 ? -step : step;
    t.anchor_x = x;
    t.swiped = true;
    g_last_input_us = NowUs();
  }
}

void TouchUp(int finger, float x, float y) {
  if (finger >= 0 && finger < 10 && g_popup_finger[finger]) {
    g_popup_finger[finger] = false;
    if (finger == 0) UpdaterTouch(false, x, y);
    g_last_input_us = NowUs();
    return;
  }
  if (finger >= 0 && finger < 10 && g_remote[finger].active) {
    OverlayRelease(g_remote[finger].key);
    if (g_remote[finger].key == kOverlayWidescreen) RequestPageTransformUpdate();
    g_remote[finger].active = false;
    g_last_input_us = NowUs();
    return;
  }
  if (finger < 0 || finger >= 10 || !t.finger_down[finger]) return;
  t.finger_down[finger] = false;
  t.fingers_now--;
  g_last_input_us = NowUs();
  if (t.fingers_now > 0) return;  // gesture ends when the last finger lifts
  float dx = t.x - t.press_x, dy = t.y - t.press_y;
  bool still = dx * dx + dy * dy <= kTapSlop * kTapSlop;
  const char* what = "none";
  if (t.long_fired) {
    what = "long-press";
  } else if (!t.swiped && t.fingers_max >= 2) {
    OskHide();
    SendKey(kSbKeyEscape);
    what = "back";
  } else if (!t.swiped && still && !PlayerVideoActive() && InSearchBand(t.press_x, t.press_y)) {
    g_kb_tap_x = t.press_x;
    g_kb_tap_y = t.press_y;
    AskThenAct(kAskTap);  // click, and the keyboard if it is the search box
    what = "click (search box?)";
  } else if (!t.swiped && still) {
    OskHide();
    Click(t.press_x, t.press_y);
    what = "click";
  } else if (t.swiped) {
    what = "swipe";
  }
  PLOG("input: gesture %s fingers=%d at %.0f,%.0f", what, t.fingers_max, t.press_x, t.press_y);
  t.down = false;
  t.fingers_max = 0;
}

// The fingers now down will never be reported lifted (LuneOS took the touch for
// a gesture of its own): forget them, without the tap or swipe they began.
void TouchCancel() {
  for (int i = 0; i < 10; i++) {
    if (g_remote[i].active) OverlayRelease(g_remote[i].key);
    g_remote[i].active = false;
    if (g_popup_finger[i] && i == 0) UpdaterTouch(false, -1, -1);
    g_popup_finger[i] = false;
    t.finger_down[i] = false;
  }
  t.down = t.swiped = t.long_fired = false;
  t.fingers_now = t.fingers_max = 0;
}

void TouchTick() {  // long press fires while the finger is still down
  if (!t.down || t.swiped || t.long_fired || t.fingers_max > 1) return;
  float dx = t.x - t.press_x, dy = t.y - t.press_y;
  if (dx * dx + dy * dy > kTapSlop * kTapSlop) return;
  if (NowUs() - t.press_us >= kLongPressUs) {
    t.long_fired = true;
    SendKey(kSbKeyReturn);
  }
}

// ---- keyboard
SbKey MapKey(SDLKey k) {
  switch (k) {
    case SDLK_UP: return kSbKeyUp;
    case SDLK_DOWN: return kSbKeyDown;
    case SDLK_LEFT: return kSbKeyLeft;
    case SDLK_RIGHT: return kSbKeyRight;
    case SDLK_RETURN: case SDLK_KP_ENTER: return kSbKeyReturn;
    case SDLK_ESCAPE: return kSbKeyEscape;
    case SDLK_BACKSPACE: return kSbKeyBackspace;
    case SDLK_TAB: return kSbKeyTab;
    case SDLK_SPACE: return kSbKeySpace;
    case SDLK_DELETE: return kSbKeyDelete;
    case SDLK_HOME: return kSbKeyHome;
    case SDLK_END: return kSbKeyEnd;
    case SDLK_PAGEUP: return kSbKeyPrior;
    case SDLK_PAGEDOWN: return kSbKeyNext;
    default: break;
  }
  if (k >= SDLK_a && k <= SDLK_z) return static_cast<SbKey>(kSbKeyA + (k - SDLK_a));
  if (k >= SDLK_0 && k <= SDLK_9) return static_cast<SbKey>(kSbKey0 + (k - SDLK_0));
  if (k >= SDLK_F1 && k <= SDLK_F12) return static_cast<SbKey>(kSbKeyF1 + (k - SDLK_F1));
  return kSbKeyUnknown;
}

void Key(const SDL_KeyboardEvent& e) {
  g_last_input_us = NowUs();
  if (UpdaterVisible()) {  // modal: Back closes it (and Enter a notice), other keys wait
    bool enter = e.keysym.sym == SDLK_RETURN || e.keysym.sym == SDLK_KP_ENTER;
    if (e.type == SDL_KEYDOWN && (e.keysym.sym == SDLK_ESCAPE || (enter && NoticeVisible()))) UpdaterDismiss();
    return;
  }
  bool enter = e.keysym.sym == SDLK_RETURN || e.keysym.sym == SDLK_KP_ENTER;
  static bool osk_enter = false;  // this Enter came from the webOS keyboard
  if (e.type == SDL_KEYDOWN && enter && OskActive()) {
    osk_enter = true;
    OskHide();
    AskThenAct(kAskEnter);  // Return or the SEARCH button, see KeyboardTick
    return;
  }
  if (e.type == SDL_KEYUP && enter && osk_enter) {
    osk_enter = false;
    return;
  }
  if (e.type == SDL_KEYDOWN && e.keysym.sym == SDLK_ESCAPE) OskHide();
  SbKey key = MapKey(e.keysym.sym);
  if (key == kSbKeyUnknown && !e.keysym.unicode) return;
  SbInputData d = {};
  d.window = CurrentWindow();
  d.device_type = kSbInputDeviceTypeKeyboard;
  d.type = e.type == SDL_KEYDOWN ? kSbInputEventTypePress : kSbInputEventTypeUnpress;
  d.key = key;
  d.character = e.keysym.unicode;
  unsigned m = 0;
  if (e.keysym.mod & KMOD_SHIFT) m |= kSbKeyModifiersShift;
  if (e.keysym.mod & KMOD_CTRL) m |= kSbKeyModifiersCtrl;
  if (e.keysym.mod & KMOD_ALT) m |= kSbKeyModifiersAlt;
  d.key_modifiers = m;
  g_last_input_us = NowUs();
  Send(d);
}

// Carding the app (minimizing it to a card) pauses a playing video; opening
// the card again resumes it. YouTube is told with Pause/Play keys so its own
// UI agrees, sent while the page still has focus.
bool g_resume_on_focus = false;

void CardClosed() {
  g_resume_on_focus = PlayerIsPlaying();
  if (g_resume_on_focus) {
    PLOG("input: carded while playing: pausing");
    SendKey(kSbKeyPause, 0, 0, kSbInputDeviceTypeRemote);
  }
  SendEvent(kSbEventTypeBlur, nullptr);
}

// The screen dimming or going off looks just like being carded. In music mode
// (music.cc) that must not stop the sound, so the app waits a moment for the
// display's state to arrive: the screen still on means carded, anything else
// plays on, with Cobalt never told.
enum { kMusicNone, kMusicAsking, kMusicPlayingOn };
std::atomic<int> g_music_away{kMusicNone};  // the render thread reads it (MusicPlayingOn)
int64_t g_music_ask_at = 0;
constexpr int64_t kMusicAskUs = 700000;

void MusicTick() {
  if (g_music_away != kMusicAsking || NowUs() < g_music_ask_at) return;
  if (MusicScreenOn()) {
    g_music_away = kMusicNone;
    CardClosed();
  } else {
    g_music_away = kMusicPlayingOn;
    PLOG("input: screen off in music mode: playing on");
  }
}

void CardStateChanged(bool active) {
  if (!active) {
    if (g_music_away != kMusicNone) return;
    if (OverlayMusic() && PlayerIsPlaying()) {
      g_music_away = kMusicAsking;
      g_music_ask_at = NowUs() + kMusicAskUs;
      return;
    }
    CardClosed();
  } else if (g_music_away != kMusicNone) {  // back, and Cobalt never lost the focus
    g_music_away = kMusicNone;
    g_last_input_us = NowUs();
  } else {
    SendEvent(kSbEventTypeFocus, nullptr);
    if (g_resume_on_focus) {
      PLOG("input: card opened: resuming");
      SendKey(kSbKeyPlay, 0, 0, kSbInputDeviceTypeRemote);
      g_resume_on_focus = false;
    }
    g_last_input_us = NowUs();
  }
}

// Lunacy and LuneOS send the active event for carding only, never for the screen. There
// the two together say whether the app can be seen, which is what webOS's one
// event means.
bool g_card_active = true;
void CardOrScreenTick() {
  static bool was = true;
  bool visible = g_card_active && !MusicScreenOff();
  if (visible == was) return;
  was = visible;
  PLOG("input: app %s", visible ? "in view" : g_card_active ? "out of view: screen off" : "out of view: carded");
  CardStateChanged(visible);
}

pthread_mutex_t g_q_mu = PTHREAD_MUTEX_INITIALIZER;
std::vector<SDL_Event> g_queue;  // collected on the render thread
bool g_quit = false;
int64_t g_last_collect = 0;
std::atomic<int64_t> g_max_gap{0};

}  // namespace

bool MusicPlayingOn() { return g_music_away == kMusicPlayingOn; }

// ---- touch on LuneOS
// Its SDL 1.2 runs on SDL 2, which turns the first finger into a mouse. When
// LuneOS takes a touch over for a gesture of its own (swiping the card away),
// SDL 2 never hears that the finger is gone and presses no mouse button again:
// touch was dead from then on. SDL 2's finger events do keep coming, so take
// those, ahead of the SDL 1.2 layer, and drop the mouse events made from them.
// All on the thread that pumps SDL.
namespace {
constexpr Uint8 kTouchCancel = SDL_USEREVENT + 3;  // in g_queue only
struct Sdl2Finger { uint32_t type, timestamp; int64_t touch, finger; float x, y; };  // SDL_TouchFingerEvent
struct Sdl2Mouse { uint32_t type, timestamp, window, which; };  // the start of SDL_Mouse{Motion,Button}Event
struct { bool down; int64_t id; int64_t seen; } g_lune_finger[10];
int (*g_sdl2_filter)(void*, void*) = nullptr;  // the SDL 1.2 layer's
void* g_sdl2_filter_data = nullptr;
void (*g_sdl2_window_size)(void*, int*, int*) = nullptr;
void* (*g_sdl2_window)() = nullptr;
int (*g_frame_point)(int, int, int*, int*) = nullptr;  // libgles2frame: window px -> frame px

void LuneQueue(const SDL_Event& e) {
  pthread_mutex_lock(&g_q_mu);
  g_queue.push_back(e);
  pthread_mutex_unlock(&g_q_mu);
}

void LuneTouchCancel() {
  for (auto& f : g_lune_finger) f.down = false;
  SDL_Event e = {};
  e.type = kTouchCancel;
  LuneQueue(e);
}

void LuneFinger(const Sdl2Finger& f) {
  int64_t now = NowUs();
  int slot = -1, unused = -1;
  bool lost = false;
  for (int i = 0; i < 10; i++) {
    if (g_lune_finger[i].down && g_lune_finger[i].id == f.finger) slot = i;
    else if (g_lune_finger[i].down && now - g_lune_finger[i].seen > 1500000) lost = true;
    if (!g_lune_finger[i].down && unused < 0) unused = i;
  }
  SDL_Event e = {};
  if (f.type == 0x700 /* SDL_FINGERDOWN */) {
    // A finger silent this long is not half of a two-finger tap: its lift was lost.
    if (lost || slot >= 0) { LuneTouchCancel(); unused = 0; }
    if (unused < 0) return;
    slot = unused;
    g_lune_finger[slot] = {true, f.finger, now};
    e.type = SDL_MOUSEBUTTONDOWN;
  } else {
    if (slot < 0) return;
    g_lune_finger[slot].seen = now;
    e.type = f.type == 0x701 /* SDL_FINGERUP */ ? SDL_MOUSEBUTTONUP : SDL_MOUSEMOTION;
    if (e.type == SDL_MOUSEBUTTONUP) g_lune_finger[slot].down = false;
  }
  int w = 0, h = 0, x = 0, y = 0;
  if (void* win = g_sdl2_window()) g_sdl2_window_size(win, &w, &h);
  int px = static_cast<int>(f.x * w), py = static_cast<int>(f.y * h);
  if (!g_frame_point || !g_frame_point(px, py, &x, &y)) {  // no frame: the window is the picture
    x = static_cast<int>(f.x * DisplayWidth());
    y = static_cast<int>(f.y * DisplayHeight());
  }
  x = std::max(x, 0);
  y = std::max(y, 0);
  if (e.type == SDL_MOUSEMOTION) {
    e.motion.which = slot;
    e.motion.state = 1;
    e.motion.x = x;
    e.motion.y = y;
  } else {
    e.button.which = slot;
    e.button.button = SDL_BUTTON_LEFT;
    e.button.x = x;
    e.button.y = y;
    static int logged = 0;
    if (logged++ < 200) PLOG("input: finger %d %s at %d,%d -> %d,%d", slot, e.type == SDL_MOUSEBUTTONDOWN ? "down" : "up", px, py, x, y);
  }
  LuneQueue(e);
}

int LuneFilter(void* data, void* event) {
  uint32_t type = *static_cast<uint32_t*>(event);
  if (type >= 0x700 && type <= 0x702) {
    LuneFinger(*static_cast<Sdl2Finger*>(event));
    return 0;
  }
  if (type >= 0x400 && type <= 0x402 && static_cast<Sdl2Mouse*>(event)->which == 0xFFFFFFFFu) return 0;  // SDL_TOUCH_MOUSEID
  return g_sdl2_filter ? g_sdl2_filter(data, event) : 1;
}

void LuneTouchInit() {
  static bool done = false;
  if (done) return;
  done = true;
  void* lib = dlopen("libSDL2-2.0.so.0", RTLD_NOW | RTLD_NOLOAD);
  if (!lib) return;
  auto get = reinterpret_cast<int (*)(int (**)(void*, void*), void**)>(dlsym(lib, "SDL_GetEventFilter"));
  auto set = reinterpret_cast<void (*)(int (*)(void*, void*), void*)>(dlsym(lib, "SDL_SetEventFilter"));
  g_sdl2_window = reinterpret_cast<void* (*)()>(dlsym(lib, "SDL_GL_GetCurrentWindow"));
  g_sdl2_window_size = reinterpret_cast<void (*)(void*, int*, int*)>(dlsym(lib, "SDL_GetWindowSize"));
  g_frame_point = reinterpret_cast<int (*)(int, int, int*, int*)>(dlsym(RTLD_DEFAULT, "pdk_gl2_map_point"));
  if (!get || !set || !g_sdl2_window || !g_sdl2_window_size) return;
  get(&g_sdl2_filter, &g_sdl2_filter_data);
  set(LuneFilter, g_sdl2_filter_data);
  PLOG("input: LuneOS: taking SDL 2's finger events (frame mapping %s)", g_frame_point ? "found" : "missing");
}
}  // namespace

void InputCollect() {
  if (InLuneOS()) {
    LuneTouchInit();
    LuneFitTick();
  }
  static bool unicode_on = false;
  if (!unicode_on) { SDL_EnableUNICODE(1); unicode_on = true; }
  SDL_PumpEvents();
  SDL_Event ev[32];
  int n;
  bool any = false;
  while ((n = SDL_PeepEvents(ev, 32, SDL_GETEVENT, SDL_ALLEVENTS)) > 0) {
    static int logged = 0;
    for (int i = 0; i < n && logged < 40; i++)
      if (ev[i].type != SDL_MOUSEMOTION) { logged++; PLOG("input: SDL event type %d", ev[i].type); }
    for (int i = 0; InLuneOS() && i < n; i++)
      if (ev[i].type == SDL_ACTIVEEVENT && !ev[i].active.gain) LuneTouchCancel();
    pthread_mutex_lock(&g_q_mu);
    g_queue.insert(g_queue.end(), ev, ev + n);
    pthread_mutex_unlock(&g_q_mu);
    any = true;
  }
  int64_t now = NowUs();
  if (g_last_collect && now - g_last_collect > g_max_gap) g_max_gap = now - g_last_collect;
  g_last_collect = now;
  OrientationPoll();
  OskApplyKeyboard();
  ScreenTimeoutApply();
  MusicApply();
  if (any) EventsWake();
}

// Longest gap between input polls since the last call: the worst-case delay
// before a touch is seen (polls happen once per frame).
int InputMaxGapMs() {
  int64_t g = g_max_gap;
  g_max_gap = 0;
  return static_cast<int>(g / 1000);
}

// ---------------------------------------------------------------- remote control
// For testing without a person at the device: <data>/inject.txt is read and
// deleted, then its lines run one by one from the main loop:
//   key UP|DOWN|LEFT|RIGHT|RETURN|ESCAPE|SPACE|PLAY|PAUSE   tap X Y   wait MS   grab
//   keygap MS   keycode N   link URL   event blur|focus|conceal|reveal|freeze|unfreeze
//   card off|on   (simulates minimizing the app to a card / reopening it)
//   touch X Y     (a finger tap at screen px, through the popup and remote)
//   notice        (shows the "needs DRM" notice)
//   drmask        (asks H.264 with a key system, as YouTube does for a DRM-only video)
//   rotate N|auto (turns the screen N quarter turns, or back to following the sensor)
// (grab saves the next rendered frame as <data>/frame-<n>.ppm)
namespace {
std::vector<std::string> g_script;
size_t g_script_pos = 0;
int64_t g_key_gap = 300000;  // after each scripted key or tap
int64_t g_script_next = 0;

SbKey NamedKey(const std::string& k) {
  if (k == "UP") return kSbKeyUp;
  if (k == "DOWN") return kSbKeyDown;
  if (k == "LEFT") return kSbKeyLeft;
  if (k == "RIGHT") return kSbKeyRight;
  if (k == "RETURN" || k == "ENTER") return kSbKeyReturn;
  if (k == "ESCAPE" || k == "BACK") return kSbKeyEscape;
  if (k == "SPACE") return kSbKeySpace;
  if (k == "PLAYPAUSE") return kSbKeyMediaPlayPause;
  if (k == "PAUSE") return kSbKeyPause;
  if (k == "PLAY") return kSbKeyPlay;
  return kSbKeyUnknown;
}

}  // namespace

namespace {
void ScriptTick() {
  int64_t now = NowUs();
  static int64_t next_check = 0;
  if (g_cfg.debug && g_script_pos >= g_script.size() && now >= next_check) {
    next_check = now + 1000000;
    std::string path = g_cfg.data + "/inject.txt";
    FILE* f = fopen(path.c_str(), "r");
    if (!f) return;
    g_script.clear();
    g_script_pos = 0;
    char line[256];
    while (fgets(line, sizeof line, f)) {
      line[strcspn(line, "\r\n")] = 0;
      if (line[0] && line[0] != '#') g_script.push_back(line);
    }
    fclose(f);
    unlink(path.c_str());
    PLOG("inject: %zu commands", g_script.size());
  }
  while (g_script_pos < g_script.size() && now >= g_script_next) {
    char cmd[32] = "", arg[200] = "";
    int x = 0, y = 0;
    const std::string& l = g_script[g_script_pos++];
    sscanf(l.c_str(), "%31s %199s", cmd, arg);
    PLOG("inject: %s", l.c_str());
    if (!strcmp(cmd, "key")) {
      SbKey k = NamedKey(arg);
      if (UpdaterVisible()) {  // the popup is modal, as for a real key (Key)
        if (k == kSbKeyEscape || (k == kSbKeyReturn && NoticeVisible())) UpdaterDismiss();
      } else {
        SendKey(k);
      }
      g_last_input_us = now;
      g_script_next = now + g_key_gap;
    } else if (!strcmp(cmd, "remote")) {  // remote WIDE|TOGGLE|CC|MUSIC|PAUSE|PREV|NEXT|OK|BACK: an on-screen remote button
      static const struct { const char* n; OverlayKey k; } kRk[] = {
          {"WIDE", kOverlayWidescreen}, {"TOGGLE", kOverlayToggle}, {"CC", kOverlayCaptions}, {"MUSIC", kOverlayMusic}, {"PAUSE", kOverlayPause}, {"PREV", kOverlayPrevious},
          {"NEXT", kOverlayNext}, {"OK", kOverlayOk}, {"BACK", kOverlayBack}};
      for (auto& r : kRk)
        if (!strcmp(arg, r.n)) {  // a whole tap: press, key, release
          OverlaySetPressed(r.k);
          if (r.k != kOverlayToggle) RemotePress(r.k);
          OverlayRelease(r.k);
          if (r.k == kOverlayWidescreen) RequestPageTransformUpdate();
        }
      g_last_input_us = now;
      if (g_script_pos >= g_script.size()) g_script_next = now + g_key_gap;  
    } else if (!strcmp(cmd, "keygap")) {  // keygap MS: delay after each key
      g_key_gap = int64_t(atoi(arg)) * 1000;
    } else if (!strcmp(cmd, "tap") && sscanf(l.c_str(), "%*s %d %d", &x, &y) == 2) {
      Click(x, y);
      g_last_input_us = now;
      g_script_next = now + 300000;
    } else if (!strcmp(cmd, "touch") && sscanf(l.c_str(), "%*s %d %d", &x, &y) == 2) {  // a finger tap, screen px
      TouchDown(0, x, y);
      TouchUp(0, x, y);
      g_script_next = now + 300000;
    } else if (!strcmp(cmd, "notice")) {  // show the "needs DRM" notice
      MediaPlayerCreated(true);
      g_script_next = now + 300000;
    } else if (!strcmp(cmd, "drmask")) {  // YouTube's question for a DRM-only video (the notice follows if no player)
      SbMediaCanPlayMimeAndKeySystem("video/mp4; codecs=\"avc1.4D400C\"", "com.widevine.alpha");
      g_script_next = now + 300000;
    } else if (!strcmp(cmd, "keycode")) {  // keycode N (Starboard key, decimal or 0x hex)
      SendKey(static_cast<SbKey>(strtol(arg, nullptr, 0)), 0, 0, kSbInputDeviceTypeRemote);
      g_last_input_us = now;
      g_script_next = now + 300000;
    } else if (!strcmp(cmd, "link")) {  // link URL: a deep link, as a launcher would send
      static std::string link;
      link = arg;
      SendEvent(kSbEventTypeLink, &link[0]);
      g_last_input_us = now;
      g_script_next = now + 300000;
    } else if (!strcmp(cmd, "event")) {  // raw lifecycle event
      static const struct { const char* n; SbEventType t; } kEv[] = {
          {"blur", kSbEventTypeBlur}, {"focus", kSbEventTypeFocus}, {"conceal", kSbEventTypeConceal},
          {"reveal", kSbEventTypeReveal}, {"freeze", kSbEventTypeFreeze}, {"unfreeze", kSbEventTypeUnfreeze}};
      for (auto& e : kEv)
        if (!strcmp(arg, e.n)) SendEvent(e.t, nullptr);
      g_last_input_us = now;
      g_script_next = now + 300000;
    } else if (!strcmp(cmd, "card")) {  // card off|on: simulate minimizing / reopening
      CardStateChanged(strcmp(arg, "off") != 0);
      g_script_next = now + 300000;
    } else if (!strcmp(cmd, "rotate")) {
      ForceRotation(strcmp(arg, "auto") ? atoi(arg) : -1);
      g_last_input_us = now;
      g_script_next = now + 300000;
    } else if (!strcmp(cmd, "wait")) {
      g_script_next = now + int64_t(atoi(arg)) * 1000;
    } else if (!strcmp(cmd, "grab")) {
      if (FILE* g = fopen((g_cfg.data + "/grab").c_str(), "w")) fclose(g);
      g_last_input_us = now;  // forces frames, so the grab happens
    }
  }
}
}  // namespace

// The screen turned (OrientationPoll, render thread): the page is laid out
// again with the new transform, the popup re-centered, and a gesture in
// progress dropped (its coordinates were the old way round).
void RotationTick() {
  static int last = 0;
  int r = ScreenRotation();
  if (r == last) return;
  last = r;
  for (auto& f : g_remote) f.active = false;
  OverlaySetPressed(kOverlayNone);
  for (bool& f : g_popup_finger) f = false;
  t = {};
  UpdaterReposition();
  RequestPageTransformUpdate();
}

// SDL reports touches in panel px; everything else works in screen px.
void ToScreen(float* x, float* y) { PanelToScreen(ScreenRotation(), *x, *y, x, y); }

bool InputPump() {
  if (!UpdaterPump()) return false;
  RotationTick();
  MediaNoticeTick();
  ScriptTick();
  RemoteTick();
  if (InLunacy() || InLuneOS()) CardOrScreenTick();
  MusicTick();
  KeyboardTick();
  if (OskActive() && PlayerVideoActive()) {  // a video started (picked from search, ...)
    PLOG("input: video started: hiding the webOS keyboard");
    OskHide();
  }
  std::vector<SDL_Event> events;
  pthread_mutex_lock(&g_q_mu);
  events.swap(g_queue);
  pthread_mutex_unlock(&g_q_mu);
  for (const SDL_Event& e : events) {
    float x = 0, y = 0;
    if (e.type == SDL_MOUSEBUTTONDOWN || e.type == SDL_MOUSEBUTTONUP) x = e.button.x, y = e.button.y;
    if (e.type == SDL_MOUSEMOTION) x = e.motion.x, y = e.motion.y;
    ToScreen(&x, &y);
    switch (e.type) {
      case SDL_MOUSEBUTTONDOWN: TouchDown(e.button.which, x, y); break;
      case SDL_MOUSEBUTTONUP: TouchUp(e.button.which, x, y); break;
      case SDL_MOUSEMOTION: if (e.motion.state) TouchMove(e.motion.which, x, y); break;
      case kTouchCancel: TouchCancel(); break;
      case SDL_KEYDOWN: case SDL_KEYUP: Key(e.key); break;
      case SDL_ACTIVEEVENT:
        PLOG("input: active event gain=%d state=0x%x", e.active.gain, e.active.state);
        // (LuneOS: a card only loses the input focus)
        if (e.active.state & (InLuneOS() ? SDL_APPACTIVE | SDL_APPINPUTFOCUS : SDL_APPACTIVE)) {
          if (InLunacy() || InLuneOS()) g_card_active = e.active.gain != 0;  // CardOrScreenTick
          else CardStateChanged(e.active.gain != 0);
        }
        break;
      case SDL_QUIT:
        PLOG("input: SDL_QUIT (card closed)");
        g_quit = true;
        break;
      default: break;
    }
  }
  if (g_quit) return false;
  TouchTick();
  return true;
}
