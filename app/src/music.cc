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
//
// Lunacy (webOS on Android) tells a PDK app nothing when the screen goes off,
// and its PDL has no service calls. It does give every app its bus socket (the
// one its luna-send command uses), so there a thread subscribes to the display
// status on that, and input.cc acts on it as on webOS's paused event.
//
// LuneOS tells a PDK app nothing about the screen either, and its PDL drops
// the replies to service calls. There a thread reads them from luna-send.
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <signal.h>
#include <unistd.h>

#include <atomic>
#include <string>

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

// One connection to Lunacy's bus: a line of JSON out, then a line per reply,
// the first at once and one whenever the screen goes on or off. Returns when
// the connection ends; true if it ever answered.
bool LunacyDisplayWatch(const char* path, const char* token) {
  sockaddr_un addr = {};
  addr.sun_family = AF_UNIX;
  if (strlen(path) >= sizeof addr.sun_path) return false;
  strcpy(addr.sun_path, path);
  int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (s < 0) return false;
  bool answered = false;
  std::string ask = std::string("{\"token\":\"") + token +
                    "\",\"url\":\"palm://com.palm.display/control/status\","
                    "\"payload\":\"{\\\"subscribe\\\":true}\",\"public\":true}\n";
  if (connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == 0 &&
      send(s, ask.data(), ask.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(ask.size())) {
    std::string in;
    char buf[512];
    ssize_t n;
    while ((n = read(s, buf, sizeof buf)) > 0 && in.size() < 65536) {
      in.append(buf, n);
      for (size_t nl; (nl = in.find('\n')) != std::string::npos; in.erase(0, nl + 1)) {
        std::string line = in.substr(0, nl);
        int v = line.find("\"state\":\"on\"") != std::string::npos ? 1
                : line.find("\"state\":\"off\"") != std::string::npos ? 0 : -1;
        if (v < 0) { PLOG("music: Lunacy's display status: %s", line.c_str()); continue; }
        answered = true;
        if (g_screen.exchange(v) != v) PLOG("music: Lunacy's screen is %s", v ? "on" : "off");
        EventsWake();
      }
    }
  }
  close(s);
  g_screen = -1;
  return answered;
}

void* LunacyDisplayThread(void*) {
  const char* path = getenv("LUNACY_BUS");
  const char* token = getenv("LUNACY_BUS_TOKEN");
  // A few tries: the shell may restart its bus. Without it the screen is
  // unknown and nothing changes when it goes off.
  for (int failed = 0; path && token && failed < 5; sleep(5)) {
    if (LunacyDisplayWatch(path, token)) failed = 0;
    else failed++;
  }
  PLOG("music: no display status from Lunacy");
  return nullptr;
}

// The same on LuneOS, from luna-send's output: a line per reply, the first with
// "state", later ones with "event". Returns when luna-send ends; true if it
// ever answered.
bool LuneDisplayWatch() {
  int out[2];
  if (pipe2(out, O_CLOEXEC) != 0) return false;
  int null = open("/dev/null", O_RDWR | O_CLOEXEC);
  const char* argv[] = {"/usr/bin/luna-send", "-i", "luna://com.palm.display/control/status", "{\"subscribe\":true}", nullptr};
  const char* env[] = {"PATH=/usr/bin:/bin", nullptr};  // a system program: without pdk-run's library paths
  pid_t parent = getpid();
  pid_t pid = vfork();  // a fork would copy the page tables of a ~400 MB process
  if (pid == 0) {
    prctl(PR_SET_PDEATHSIG, SIGTERM);  // ends with the app, however that ends
    if (getppid() != parent) _exit(127);
    dup2(null, 0);
    dup2(out[1], 1);
    dup2(null, 2);
    for (int fd = 3; fd < 1024; fd++) close(fd);
    execve(argv[0], const_cast<char**>(argv), const_cast<char**>(env));
    _exit(127);
  }
  close(out[1]);
  if (null >= 0) close(null);
  bool answered = false;
  if (pid > 0) {
    std::string in;
    char buf[512];
    ssize_t n;
    while ((n = read(out[0], buf, sizeof buf)) > 0 && in.size() < 65536) {
      in.append(buf, n);
      for (size_t nl; (nl = in.find('\n')) != std::string::npos; in.erase(0, nl + 1)) {
        std::string line = in.substr(0, nl);
        auto has = [&line](const char* what) { return line.find(what) != std::string::npos; };
        int v = has("\"displayOn\"") || has("\"state\":\"on\"") ? 1
                : has("\"displayOff\"") || has("\"state\":\"off\"") ? 0 : -1;
        if (v < 0) { PLOG("music: LuneOS's display status: %s", line.c_str()); continue; }
        answered = true;
        if (g_screen.exchange(v) != v) PLOG("music: LuneOS's screen is %s", v ? "on" : "off");
        EventsWake();
      }
    }
    kill(pid, SIGTERM);
    waitpid(pid, nullptr, 0);
  }
  close(out[0]);
  g_screen = -1;
  return answered;
}

void* LuneDisplayThread(void*) {
  for (int failed = 0; failed < 5; sleep(5)) {
    if (LuneDisplayWatch()) failed = 0;
    else failed++;
  }
  PLOG("music: no display status from LuneOS");
  return nullptr;
}

constexpr int64_t kRenewUs = 60000000;  // each activity lasts twice as long

}  // namespace

// False also when unknown: better to play on in a card than to stop the
// music when the screen goes off.
bool MusicScreenOn() { return g_screen == 1; }
bool MusicScreenOff() { return g_screen == 0; }

void MusicApply() {
  static bool watching = false;
  if (!watching && (InLunacy() || InLuneOS())) {
    watching = true;
    pthread_t t;
    if (pthread_create(&t, nullptr, InLunacy() ? LunacyDisplayThread : LuneDisplayThread, nullptr) == 0) pthread_detach(t);
  }
  static bool applied = false, subscribed = false;
  static int64_t renew_at = 0;
  bool on = OverlayMusic();
  if (on != applied) {
    applied = on;
    PDL_Err r = PDL_SetAutomaticSoundPausing(on ? PDL_FALSE : PDL_TRUE);
    PLOG("music: mode %s (sound pausing: PDL %d)", on ? "on" : "off", (int)r);
    if (on && !subscribed && !InLunacy() && !InLuneOS()) {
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
