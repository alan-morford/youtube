// SbEventSchedule / SbEventCancel and the main-thread pump that runs them.
// Callbacks scheduled from any thread run on the main thread, which also polls
// SDL for input between them (main.cc).
#include <pthread.h>
#include <stdarg.h>
#include <time.h>

#include <atomic>
#include <map>

#include "platform.h"
#include "starboard/event.h"
#include "starboard/time.h"

namespace {

int64_t Mono() {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return int64_t(ts.tv_sec) * 1000000 + ts.tv_nsec / 1000;
}
const int64_t g_start = Mono();

struct Scheduled {
  SbEventId id;
  SbEventCallback cb;
  void* ctx;
};
pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t g_cv;
pthread_once_t g_once = PTHREAD_ONCE_INIT;
std::multimap<int64_t, Scheduled> g_queue;  // keyed by monotonic deadline
std::atomic<uint32_t> g_next_id{1};
std::atomic<bool> g_stop{false};
std::atomic<int> g_stop_level{0};
bool g_woken = false;

void Init() {
  pthread_condattr_t a;
  pthread_condattr_init(&a);
  pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
  pthread_cond_init(&g_cv, &a);
  pthread_condattr_destroy(&a);
}

}  // namespace

int64_t NowUs() { return Mono() - g_start; }

void PlatformLog(const char* fmt, ...) {
  if (!g_cfg.debug) return;  // release: no log
  char buf[1024];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  fprintf(stderr, "[%8.3f] %s\n", NowUs() / 1e6, buf);
}

EventHandler g_sb_event_handle = nullptr;

void SendEvent(SbEventType type, void* data) {
  if (!g_sb_event_handle) return;
  SbEvent ev = {type, SbTimeGetMonotonicNow(), data};
  g_sb_event_handle(&ev);
}

extern "C" SbEventId SbEventSchedule(SbEventCallback callback, void* context, int64_t delay) {
  if (!callback) return kSbEventIdInvalid;
  pthread_once(&g_once, Init);
  SbEventId id = g_next_id++;
  if (id == kSbEventIdInvalid) id = g_next_id++;
  int64_t when = Mono() + (delay > 0 ? delay : 0);
  pthread_mutex_lock(&g_mu);
  g_queue.emplace(when, Scheduled{id, callback, context});
  pthread_cond_signal(&g_cv);
  pthread_mutex_unlock(&g_mu);
  return id;
}

extern "C" void SbEventCancel(SbEventId event_id) {
  pthread_mutex_lock(&g_mu);
  for (auto it = g_queue.begin(); it != g_queue.end(); ++it)
    if (it->second.id == event_id) { g_queue.erase(it); break; }
  pthread_mutex_unlock(&g_mu);
}

void EventsRequestStop(int level) {
  pthread_once(&g_once, Init);
  g_stop_level = level;
  g_stop = true;
  EventsWake();
}

bool EventsStopRequested(int* level) {
  if (level) *level = g_stop_level;
  return g_stop;
}

void EventsWake() {
  pthread_once(&g_once, Init);
  pthread_mutex_lock(&g_mu);
  g_woken = true;
  pthread_cond_signal(&g_cv);
  pthread_mutex_unlock(&g_mu);
}

int EventsPump(int64_t max_wait_us) {
  pthread_once(&g_once, Init);
  int ran = 0;
  int64_t until = Mono() + max_wait_us;
  pthread_mutex_lock(&g_mu);
  for (;;) {
    int64_t now = Mono();
    if (!g_queue.empty() && g_queue.begin()->first <= now) {
      Scheduled s = g_queue.begin()->second;
      g_queue.erase(g_queue.begin());
      pthread_mutex_unlock(&g_mu);
      s.cb(s.ctx);
      ran++;
      pthread_mutex_lock(&g_mu);
      if (ran >= 64) break;  // let input in between long bursts
      continue;
    }
    // Nothing due: return to the caller once something ran, or wait.
    if (ran || g_woken || g_stop || now >= until) break;
    int64_t wake = g_queue.empty() ? until : std::min(until, g_queue.begin()->first);
    struct timespec ts = {static_cast<time_t>(wake / 1000000), static_cast<long>((wake % 1000000) * 1000)};
    pthread_cond_timedwait(&g_cv, &g_mu, &ts);
  }
  g_woken = false;
  pthread_mutex_unlock(&g_mu);
  return ran;
}
