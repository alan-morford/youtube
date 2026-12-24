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
  kOverlayMusic,  // toggle: the sound plays on with the screen off (music.cc)
  kOverlayPause,
  kOverlayPrevious,
  kOverlayNext,
  kOverlayToggle,  // shows (button) / hides (arrow at the remote's top) the remote
};

struct OverlayHit {
  bool hit;
  OverlayKey key;
};

// Render thread, just before the swap: draws the remote over the frame, on
// a panel_w x panel_h surface turned |rot| quarter turns (ScreenRotation).
void OverlayDraw(int panel_w, int panel_h, int rot);
// Main thread: what a touch at screen (x,y) lands on.
OverlayHit OverlayHitTest(float x, float y);
void OverlaySetPressed(OverlayKey k);
void OverlayRelease(OverlayKey k);
SbKey OverlaySbKey(OverlayKey k);
bool OverlayRepeats(OverlayKey k);
// The user chose to see the whole 16:9 page (letterboxed) instead of the crop.
bool OverlayWidescreen();
bool OverlayMusic();  // the music toggle is on
// The update popup (updater.cc): an RGBA image (not premultiplied) drawn at
// screen (x, y) over a dimmed screen, above everything. nullptr hides it.
// The notes (nw x nh) show through a view at panel (vx, vy), vh tall,
// scrolled by OverlaySetPopupScroll (px).
void OverlaySetPopup(const std::vector<uint8_t>* rgba, int w, int h, int x, int y, const std::vector<uint8_t>* notes,
                     int nw, int nh, int vx, int vy, int vh);
void OverlaySetPopupScroll(int px);
void OverlayMovePopup(int x, int y);  // the screen turned
