// Music mode: the toggle right of play on the remote. While it is on, a playing video
// keeps sounding with the screen off.
//
// With the screen off webOS keeps the app running (Cobalt still renders and
// YouTube's JavaScript still runs), but three things would stop the sound:
//   - LunaSysMgr sends the app the same "paused" event as for carding it
//     (on dim as well as on off), and input.cc pauses the video on that. In
//     music mode it asks MusicScreenOn() first, and only a carded app pauses.
//   - PDL mutes a paused app's sound by itself unless told not to
//     (PDL_SetAutomaticSoundPausing, on by default).
//   - On battery, powerd suspends the device once nothing is active, so an
//     activity is held while the sound plays.
// The screen doesn't time out while a video plays, in music mode or not: only
// the power button turns it off. The toggle is remembered in remote.txt.
#include <string.h>

#include <atomic>

#include "PDL.h"
#include "overlay.h"
#include "platform.h"

namespace {

std::atomic<int> g_screen{-1};  // -1 unknown, 0 dimmed or off, 1 on

// Replies carry "state" (the first one) or "event" (changes).
PDL_bool DisplayStatus(PDL_ServiceParameters* p, void*) {
  char event[32] = "", state[32] = "";
  PDL_GetParamString(p, "event", event, sizeof event);
  PDL_GetParamString(p, "state", state, sizeof state);
  if (!strcmp(event, "displayOn") || !strcmp(state, "on")) g_screen = 1;
  else if (!strcmp(event, "displayOff") || !strcmp(event, "displayDimmed") || !strcmp(state, "off") ||
           !strcmp(state, "dimmed")) g_screen = 0;
  PLOG("music: display %s %s", event, state);
  return PDL_TRUE;
}

constexpr int64_t kRenewUs = 60000000;  // each activity lasts twice as long

}  // namespace

// False also when unknown: better to play on in a card than to stop the
// music when the screen goes off.
bool MusicScreenOn() { return g_screen == 1; }

void MusicApply() {
  static bool applied = false, subscribed = false;
  static int64_t renew_at = 0;
  bool on = OverlayMusic();
  if (on != applied) {
    applied = on;
    PDL_Err r = PDL_SetAutomaticSoundPausing(on ? PDL_FALSE : PDL_TRUE);
    PLOG("music: mode %s (sound pausing: PDL %d)", on ? "on" : "off", (int)r);
    if (on && !subscribed) {
      r = PDL_ServiceCallWithCallback("palm://com.palm.display/status", "{\"subscribe\":true}", DisplayStatus, nullptr,
                                      PDL_FALSE);
      subscribed = r == PDL_NOERROR;
      PLOG("music: display status subscription (PDL %d)", (int)r);
    }
  }
  // Not ended explicitly: it runs out within two minutes of the last video,
  // which also bridges the gap to the next one.
  int64_t now = NowUs();
  if (on && PlayerIsPlaying() && now >= renew_at) {
    renew_at = now + kRenewUs;
    PDL_Err r = PDL_ServiceCall("palm://com.palm.power/com/palm/power/activityStart",
                                "{\"id\":\"com.youtube.touchpad-music\",\"duration_ms\":120000}");
    PLOG("music: keeping the device awake (PDL %d)", (int)r);
  }
}
