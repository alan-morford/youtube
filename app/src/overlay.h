// On-screen remote control (overlay.cc).
#pragma once
#include <stdint.h>

#include <vector>

#include "starboard/key.h"

enum OverlayKey {
  kOverlayNone = -1,
  kOverlayUp,
  kOverlayDown,
  kOverlayLeft,
  kOverlayRight,
  kOverlayOk,
  kOverlayBack,
  kOverlayWidescreen,  // crop (fill height) <-> whole 16:9 page
  kOverlayCaptions,
  kOverlayPause,
  kOverlayPrevious,
  kOverlayNext,
  kOverlayToggle,  // shows (button) / hides (arrow at the remote's top) the remote
};

struct OverlayHit {
  bool hit;
  OverlayKey key;
};

// Render thread, just before the swap: draws the remote over the frame.
void OverlayDraw(int screen_w, int screen_h);
// Main thread: what a touch at screen (x,y) lands on.
OverlayHit OverlayHitTest(float x, float y);
void OverlaySetPressed(OverlayKey k);
void OverlayRelease(OverlayKey k);
SbKey OverlaySbKey(OverlayKey k);
bool OverlayRepeats(OverlayKey k);
// The user chose to see the whole 16:9 page (letterboxed) instead of the crop.
bool OverlayWidescreen();
// The update popup (updater.cc): an RGBA image (not premultiplied) drawn at
// screen (x, y) over a dimmed screen, above everything. nullptr hides it.
// The notes (nw x nh) show through a view at panel (vx, vy), vh tall,
// scrolled by OverlaySetPopupScroll (px).
void OverlaySetPopup(const std::vector<uint8_t>* rgba, int w, int h, int x, int y, const std::vector<uint8_t>* notes,
                     int nw, int nh, int vx, int vy, int vh);
void OverlaySetPopupScroll(int px);
