// The webOS virtual keyboard for typing into YouTube (search, ...).
//
// YouTube TV doesn't ask for a platform keyboard (tested: with Cobalt's
// OnScreenKeyboard extension provided it never called Show and drew its own
// letter grid), but it accepts typed keys on its search page. So a tap on the
// search page's text box summons the webOS keyboard (PDL_SetKeyboardState,
// see input.cc) and its keys reach the page as ordinary keyboard input. Enter,
// Back, a tap elsewhere or a video starting puts the keyboard away. PDL_SetKeyboardState runs on the render thread,
// beside SDL's event pump.
#include <atomic>

#include "PDL.h"
#include "platform.h"

namespace {
std::atomic<bool> g_shown{false};
std::atomic<int> g_want_keyboard{-1};  // render thread: -1 none, 0 hide, 1 show
}  // namespace

void OskShow() {
  g_shown = true;
  g_want_keyboard = 1;
}

void OskHide() {
  if (!g_shown.exchange(false)) return;
  g_want_keyboard = 0;
}

bool OskActive() { return g_shown; }

void OskApplyKeyboard() {
  int want = g_want_keyboard.exchange(-1);
  if (want < 0) return;
  PDL_Err r = PDL_SetKeyboardState(want ? PDL_TRUE : PDL_FALSE);
  PLOG("osk: webOS keyboard %s (PDL %d)", want ? "shown" : "hidden", (int)r);
}
