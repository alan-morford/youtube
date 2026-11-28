// SDL 1.2 (Palm PDK) events -> Starboard input, on the main thread.
//
// YouTube on TV is driven by a D-pad, so touch is translated the way the PS
// Vita port does it (proven with the same YouTube TV app):
//   tap                 pointer click where the finger went down
//   swipe               D-pad steps, one per kSwipeStep pixels; the content
//                       follows the finger (finger left = Right)
//   two-finger tap      Back (Escape)
//   long press          OK (Return), for places a click doesn't reach
// A Bluetooth keyboard maps directly: arrows, Enter, Esc, Backspace, text.
// Palm SDL reports each finger as a mouse button event with .which = finger.
#include <pthread.h>
#include <string.h>

#include <stdlib.h>
#include <unistd.h>

#include <atomic>
#include <string>
#include <vector>

#include "SDL.h"
#include "overlay.h"
#include "platform.h"
#include "starboard/input.h"
#include "starboard/key.h"

volatile int64_t g_last_input_us = 0;

namespace {

constexpr float kSwipeStep = 90.f;     // px per D-pad step (~17 mm on the TouchPad)
constexpr float kTapSlop = 24.f;       // px a tap may wander
constexpr int64_t kLongPressUs = 700000;

void Send(const SbInputData& d) {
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

void RunSearchMacro();

// Keyboard button: first look at the next frame. Already on the search page,
// the keys would pick a suggestion, so just bring up the webOS keyboard.
// Enter on the webOS keyboard also looks first: YouTube's focus is on the
// suggestions, so Return would open one; on the search page the grid's SEARCH
// button is tapped instead, which searches for what was typed.
enum KbAsk { kAskNone, kAskButton, kAskEnter };
KbAsk g_kb_ask = kAskNone;
int64_t g_kb_deadline = 0;  // waiting for the search-page answer until then
void AskThenAct(KbAsk what) {
  AskSearchPage();
  g_kb_ask = what;
  g_kb_deadline = NowUs() + 600000;
  g_last_input_us = NowUs();  // keeps frames coming, so one gets checked
}
void KeyboardButton() {
  if (PlayerVideoActive()) {  // watching: certainly not on the search page
    RunSearchMacro();
    return;
  }
  AskThenAct(kAskButton);
}
// Page coordinates of the design-layout point (x, y): see LooksLikeSearchPage.
void TapDesign(float x, float y) {
  float k = LayoutWidth() / 1365.f;
  SendPointer(kSbInputEventTypePress, x * k, y * k);
  SendPointer(kSbInputEventTypeUnpress, x * k, y * k);
}
void KeyboardTick() {
  if (g_kb_ask == kAskNone) return;
  int a = SearchPageAnswer();
  if (a < 0 && NowUs() < g_kb_deadline) {
    g_last_input_us = NowUs();
    return;
  }
  KbAsk what = g_kb_ask;
  g_kb_ask = kAskNone;
  if (a < 0) PLOG("input: no frame to check for the search page");
  if (what == kAskButton) {
    if (a > 0) {
      PLOG("input: keyboard on the search page");
      OskShow();
    } else {
      RunSearchMacro();
    }
  } else if (a == 3) {
    PLOG("input: Enter on the search page: SEARCH button");
    TapDesign(774, 331);
  } else {
    SendKey(kSbKeyReturn);
  }
}

void RemotePress(OverlayKey k) {
  if (k == kOverlayKeyboard) {
    KeyboardButton();
    return;
  }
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
  if (AppliedRootTransform(&t)) {
    *x = (*x - t.ox) / t.s;
    *y = (*y - t.oy) / t.s;
  }
}

void TouchDown(int finger, float x, float y) {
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
  if (finger >= 0 && finger < 10 && g_remote[finger].active) return;
  ToPage(&x, &y);
  if (finger != 0 || !t.down) return;
  t.x = x;
  t.y = y;
  if (t.fingers_max > 1 || t.long_fired) return;
  float dx = x - t.anchor_x, dy = y - t.anchor_y;
  float ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
  if (ax >= kSwipeStep && ax >= ay) {
    SendKey(dx < 0 ? kSbKeyRight : kSbKeyLeft);
    t.anchor_x += dx < 0 ? -kSwipeStep : kSwipeStep;
    t.anchor_y = y;
    t.swiped = true;
    g_last_input_us = NowUs();
  } else if (ay >= kSwipeStep) {
    SendKey(dy < 0 ? kSbKeyDown : kSbKeyUp);
    t.anchor_y += dy < 0 ? -kSwipeStep : kSwipeStep;
    t.anchor_x = x;
    t.swiped = true;
    g_last_input_us = NowUs();
  }
}

void TouchUp(int finger) {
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
    SendKey(kSbKeyEscape);
    what = "back";
  } else if (!t.swiped && still) {
    SendPointer(kSbInputEventTypePress, t.press_x, t.press_y);
    SendPointer(kSbInputEventTypeUnpress, t.press_x, t.press_y);
    what = "click";
  } else if (t.swiped) {
    what = "swipe";
  }
  PLOG("input: gesture %s fingers=%d at %.0f,%.0f", what, t.fingers_max, t.press_x, t.press_y);
  t.down = false;
  t.fingers_max = 0;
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

void CardStateChanged(bool active) {
  if (!active) {
    g_resume_on_focus = PlayerIsPlaying();
    if (g_resume_on_focus) {
      PLOG("input: carded while playing: pausing");
      SendKey(kSbKeyPause, 0, 0, kSbInputDeviceTypeRemote);
    }
    SendEvent(kSbEventTypeBlur, nullptr);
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

pthread_mutex_t g_q_mu = PTHREAD_MUTEX_INITIALIZER;
std::vector<SDL_Event> g_queue;  // collected on the render thread
bool g_quit = false;
int64_t g_last_collect = 0;
std::atomic<int64_t> g_max_gap{0};

}  // namespace

void InputCollect() {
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
    pthread_mutex_lock(&g_q_mu);
    g_queue.insert(g_queue.end(), ev, ev + n);
    pthread_mutex_unlock(&g_q_mu);
    any = true;
  }
  int64_t now = NowUs();
  if (g_last_collect && now - g_last_collect > g_max_gap) g_max_gap = now - g_last_collect;
  g_last_collect = now;
  OskApplyKeyboard();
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
// Keyboard button -> YouTube search with the webOS keyboard up. YouTube has
// no key for search, but Search is second in the left menu: leave the video if
// one is open (D-pad keys would seek), walk left into the menu, up to its top
// (the account entry), down one, select; then show the keyboard, whose keys
// type into the search box.
void RunSearchMacro() {
  OskHide();
  std::vector<std::string> m = {"leavevideo", "keygap 110"};
  for (int i = 0; i < 8; i++) m.push_back("key LEFT");
  for (int i = 0; i < 12; i++) m.push_back("key UP");
  m.push_back("key DOWN");
  m.push_back("keygap 300");
  m.push_back("key RETURN");
  m.push_back("wait 400");
  m.push_back("osk");
  g_script.assign(m.begin(), m.end());
  g_script_pos = 0;
  g_script_next = 0;
  PLOG("input: search shortcut");
}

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
      SendKey(NamedKey(arg));
      g_last_input_us = now;
      g_script_next = now + g_key_gap;
    } else if (!strcmp(cmd, "remote")) {  // remote WIDE|TOGGLE|CC|PAUSE|PREV|NEXT|OK|BACK: an on-screen remote button
      static const struct { const char* n; OverlayKey k; } kRk[] = {
          {"WIDE", kOverlayWidescreen}, {"KEYBOARD", kOverlayKeyboard}, {"TOGGLE", kOverlayToggle}, {"CC", kOverlayCaptions}, {"PAUSE", kOverlayPause}, {"PREV", kOverlayPrevious},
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
    } else if (!strcmp(cmd, "leavevideo")) {
      // Back until the video player closes (a panel or the controls may need
      // closing first); D-pad keys on the watch page would seek instead.
      static int tries = 0;
      if (!PlayerVideoActive()) {
        g_script_next = now + (tries ? 1200000 : 0);  // let the browse page settle
        tries = 0;
      } else if (tries++ < 5) {
        SendKey(kSbKeyEscape, 0, 0, kSbInputDeviceTypeRemote);
        g_last_input_us = now;
        g_script_pos--;  // check again
        g_script_next = now + 1000000;
      } else {
        PLOG("input: home: the video didn't close; stopping");
        tries = 0;
        g_script_pos = g_script.size();
      }
    } else if (!strcmp(cmd, "osk")) {  // show the webOS keyboard
      OskShow();
    } else if (!strcmp(cmd, "keygap")) {  // keygap MS: delay after each key
      g_key_gap = int64_t(atoi(arg)) * 1000;
    } else if (!strcmp(cmd, "tap") && sscanf(l.c_str(), "%*s %d %d", &x, &y) == 2) {
      SendPointer(kSbInputEventTypePress, x, y);
      SendPointer(kSbInputEventTypeUnpress, x, y);
      g_last_input_us = now;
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
    } else if (!strcmp(cmd, "wait")) {
      g_script_next = now + int64_t(atoi(arg)) * 1000;
    } else if (!strcmp(cmd, "grab")) {
      if (FILE* g = fopen((g_cfg.data + "/grab").c_str(), "w")) fclose(g);
      g_last_input_us = now;  // forces frames, so the grab happens
    }
  }
}
}  // namespace

bool InputPump() {
  ScriptTick();
  RemoteTick();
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
    switch (e.type) {
      case SDL_MOUSEBUTTONDOWN: TouchDown(e.button.which, e.button.x, e.button.y); break;
      case SDL_MOUSEBUTTONUP: TouchUp(e.button.which); break;
      case SDL_MOUSEMOTION: if (e.motion.state) TouchMove(e.motion.which, e.motion.x, e.motion.y); break;
      case SDL_KEYDOWN: case SDL_KEYUP: Key(e.key); break;
      case SDL_ACTIVEEVENT:
        PLOG("input: active event gain=%d state=0x%x", e.active.gain, e.active.state);
        if (e.active.state & SDL_APPACTIVE) CardStateChanged(e.active.gain != 0);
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
