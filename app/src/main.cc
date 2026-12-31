// vitayt: YouTube on TV for the HP TouchPad.
//
// Loads Google's prebuilt Cobalt Evergreen (lib/libcobalt.so, 25.lts.60,
// arm-softfp, Starboard 15) with our own ELF loader, binds its Starboard
// imports to this platform, and runs it full screen on the PDK's SDL/GLES2
// surface. The main thread owns SDL: it polls input and runs scheduled
// Starboard events; Cobalt renders from its own thread.
//
// Data (log, config, cookies, cache): <app folder>/data (VITAYT_DATA).
//   log.txt / log.prev.txt  this run / the previous one
//   config.txt              optional overrides (config.cc)
//   cobalt_args.txt         optional extra Cobalt flags, one per line
#include <limits.h>
#include <pthread.h>
#include <fcntl.h>
#include <signal.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/ucontext.h>
#include <unistd.h>

#include <atomic>
#include <string>
#include <vector>

#include "elf_loader.h"
#include "platform.h"
#include "starboard/event.h"
#include "starboard/time.h"

namespace {

LoadedElf g_elf;
volatile sig_atomic_t g_term = 0;
int g_lifecycle = 1;  // 1 started, 2 blurred, 3 concealed, 4 frozen, 5 stopped

void MkdirP(const std::string& path) {
  for (size_t i = 1; i <= path.size(); i++)
    if (i == path.size() || path[i] == '/') mkdir(path.substr(0, i).c_str(), 0755);
}

std::string Env(const char* k, const char* def) {
  const char* v = getenv(k);
  return v && *v ? v : def;
}

char g_crash_path[512];  // release: a crash report goes here (stderr is /dev/null)

void OpenLog(const std::string& data) {
  snprintf(g_crash_path, sizeof g_crash_path, "%s/crash.txt", data.c_str());
  if (!g_cfg.debug) {  // release: no log file
    if (freopen("/dev/null", "w", stdout)) {}
    dup2(fileno(stdout), fileno(stderr));
    return;
  }
  std::string log = data + "/log.txt", prev = data + "/log.prev.txt";
  rename(log.c_str(), prev.c_str());
  if (freopen(log.c_str(), "w", stdout)) {}
  dup2(fileno(stdout), fileno(stderr));
  setvbuf(stdout, nullptr, _IOLBF, 0);
  setvbuf(stderr, nullptr, _IOLBF, 0);
}

// Names the mapping (library + offset) that contains |addr|, from /proc/self/maps.
void DescribeAddr(const char* what, uintptr_t addr) {
  FILE* f = fopen("/proc/self/maps", "r");
  char line[512];
  while (f && fgets(line, sizeof line, f)) {
    unsigned long lo, hi, off;
    char path[400] = "";
    if (sscanf(line, "%lx-%lx %*s %lx %*s %*s %399s", &lo, &hi, &off, path) < 3) continue;
    if (addr >= lo && addr < hi) {
      fprintf(stderr, "CRASH %s %p = %s +0x%lx\n", what, (void*)addr, path[0] ? path : "[anon]", addr - lo + off);
      fclose(f);
      return;
    }
  }
  if (f) fclose(f);
  fprintf(stderr, "CRASH %s %p = unmapped\n", what, (void*)addr);
}

void CrashHandler(int sig, siginfo_t* si, void* uc_void) {
  auto* uc = static_cast<ucontext_t*>(uc_void);
  uintptr_t pc = uc->uc_mcontext.arm_pc, lr = uc->uc_mcontext.arm_lr, sp = uc->uc_mcontext.arm_sp;
  if (!g_cfg.debug) {  // release build: write the report to crash.txt
    int fd = open(g_crash_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) dup2(fd, 2);
  }
  long tid = (long)syscall(SYS_gettid);
  char comm[64] = "?", path[64];
  snprintf(path, sizeof path, "/proc/self/task/%ld/comm", tid);
  if (FILE* f = fopen(path, "r")) {
    if (fgets(comm, sizeof comm, f)) comm[strcspn(comm, "\n")] = 0;
    fclose(f);
  }
  fprintf(stderr, "\nCRASH signal %d (%s) thread %ld '%s' fault_addr=%p\n", sig, strsignal(sig), tid, comm,
          si->si_addr);
  fprintf(stderr, "CRASH r0=%lx r1=%lx r2=%lx r3=%lx r4=%lx r5=%lx r6=%lx r7=%lx\n", uc->uc_mcontext.arm_r0,
          uc->uc_mcontext.arm_r1, uc->uc_mcontext.arm_r2, uc->uc_mcontext.arm_r3, uc->uc_mcontext.arm_r4,
          uc->uc_mcontext.arm_r5, uc->uc_mcontext.arm_r6, uc->uc_mcontext.arm_r7);
  DescribeAddr("pc", pc);
  DescribeAddr("lr", lr);
  // Return addresses into libcobalt.so found on the stack (most recent first).
  uintptr_t lo = (uintptr_t)g_elf.base, hi = lo + g_elf.span;
  int found = 0;
  for (uintptr_t* p = (uintptr_t*)sp; found < 24 && p < (uintptr_t*)sp + 2048; p++) {
    uintptr_t v = *p;
    if (v >= lo && v < hi) {
      fprintf(stderr, "CRASH stack[%d] libcobalt+0x%lx\n", (int)(p - (uintptr_t*)sp), (unsigned long)(v - lo));
      found++;
    }
  }
  SbPlatformDumpCallSummary();
  fflush(nullptr);
  _exit(128 + sig);
}

void InstallCrashHandlers() {
  static char altstack[64 * 1024];
  stack_t ss = {};
  ss.ss_sp = altstack;
  ss.ss_size = sizeof altstack;
  sigaltstack(&ss, nullptr);
  struct sigaction sa = {};
  sa.sa_sigaction = CrashHandler;
  sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESETHAND;
  for (int s : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT}) sigaction(s, &sa, nullptr);
  signal(SIGPIPE, SIG_IGN);
  // SIGTERM (tools/run-spike.sh close, or the system): quit in order, so
  // Cobalt saves cookies and the jail is torn down normally.
  signal(SIGTERM, [](int) { g_term = 1; });  // async-signal-safe: main loop polls it
}

std::vector<std::string> ReadArgs(const std::string& path) {
  std::vector<std::string> out;
  FILE* f = fopen(path.c_str(), "r");
  char line[1024];
  while (f && fgets(line, sizeof line, f)) {
    line[strcspn(line, "\r\n")] = 0;
    if (line[0] && line[0] != '#') out.push_back(line);
  }
  if (f) fclose(f);
  return out;
}

// Walks Cobalt through the remaining lifecycle states up to |target|, one
// event per state, as Starboard 15 requires (Blur, Conceal, Freeze, Stop).
void LifecycleTo(int target) {
  static const SbEventType kNext[] = {kSbEventTypeStart, kSbEventTypeStart, kSbEventTypeBlur, kSbEventTypeConceal,
                                      kSbEventTypeFreeze, kSbEventTypeStop};
  while (g_lifecycle < target) {
    g_lifecycle++;
    PLOG("lifecycle: -> %s", g_lifecycle == 2 ? "Blur" : g_lifecycle == 3 ? "Conceal" : g_lifecycle == 4 ? "Freeze" : "Stop");
    SendEvent(kNext[g_lifecycle], nullptr);
  }
}

}  // namespace

long g_main_tid = 0;
bool OnMainThread() { return syscall(SYS_gettid) == g_main_tid; }

int main(int argc, char** argv) {
  (void)argc;
  g_main_tid = syscall(SYS_gettid);
  char exe[PATH_MAX] = {0};
  ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
  std::string app_dir = n > 0 ? std::string(exe, n) : std::string(argv[0]);
  app_dir = app_dir.substr(0, app_dir.find_last_of('/'));
  // Everything personal (sign-in cookies, settings, cache) lives in the app's
  // own install folder, so uninstalling the app removes it. The jail makes the
  // folder writable and sets HOME to it.
  std::string data = Env("VITAYT_DATA", (app_dir + "/data").c_str());
  for (const char* sub : {"", "/cache", "/log", "/tmp", "/storage"}) MkdirP(data + sub);
  if (InLunacy()) LunacyRestoreAfterUpdate(app_dir, data);
  ConfigLoad(app_dir, data);
  OpenLog(data);
  InstallCrashHandlers();
  MkdirP(g_cfg.cache);
  PLOG("vitayt (built " __DATE__ " " __TIME__ ")");
  ConfigDump();

  // The display first, then Google's runtime. (0.3.0 loaded libcobalt.so on
  // a helper thread during DisplayInit to save ~30 ms; launched right after
  // an install, with the 32 MB file still uncached on cryptofs, SDL's window
  // setup then sometimes never finished: the app hung with no card, and
  // webOS ignored further launches.)
  // Watchdog: if Palm SDL's window setup never finishes, exit rather than
  // hang. A hung instance keeps its (invisible) card "running", so webOS
  // would ignore every later launch; after an exit the next tap just works.
  static std::atomic<bool> display_ready{false};
  pthread_t watchdog;
  if (pthread_create(&watchdog, nullptr, [](void*) -> void* {
        for (int i = 0; i < 200 && !display_ready; i++) usleep(100000);
        if (!display_ready) {
          PLOG("FATAL: display setup took over 20 s; exiting");
          if (FILE* f = fopen(g_crash_path, "w")) {
            fputs("display setup (SDL window) took over 20 s; exited\n", f);
            fclose(f);
          }
          _exit(3);
        }
        return nullptr;
      }, nullptr) == 0)
    pthread_detach(watchdog);
  bool display = DisplayInit();
  display_ready = true;
  if (!display) {
    PLOG("FATAL: no display");
    return 1;
  }

  // 1. load + relocate Google's runtime
  std::string lib = app_dir + "/lib/libcobalt.so";
  std::vector<std::string> stubbed;
  auto resolver = [&](const char* name) -> void* {
    bool is_stub = false;
    void* a = SbPlatformResolve(name, &is_stub);
    if (is_stub) stubbed.push_back(name);
    return a;
  };
  std::string err;
  int64_t t0 = NowUs();
  if (!ElfLoad(lib.c_str(), resolver, &g_elf, &err)) {
    PLOG("FATAL: loading %s: %s", lib.c_str(), err.c_str());
    return 1;
  }
  PLOG("loader: %s at %p (%.1f MB) in %lld ms; %d/%d imports bound, %zu to logging stubs", lib.c_str(), g_elf.base,
       g_elf.span / 1048576.0, (long long)(NowUs() - t0) / 1000, g_elf.imports_resolved, g_elf.imports_total,
       stubbed.size());
  for (auto& s : stubbed) PLOG("loader: no implementation for %s (logging stub)", s.c_str());
  if (g_elf.imports_resolved != g_elf.imports_total) {
    PLOG("FATAL: unresolved imports");
    return 1;
  }
  auto sabi_fn = reinterpret_cast<const char* (*)()>(ElfLookup(g_elf, "GetEvergreenSabiString"));
  auto ua_fn = reinterpret_cast<const char* (*)()>(ElfLookup(g_elf, "GetCobaltUserAgentString"));
  g_sb_event_handle = reinterpret_cast<EventHandler>(ElfLookup(g_elf, "SbEventHandle"));
  if (!sabi_fn || !g_sb_event_handle) {
    PLOG("FATAL: libcobalt.so lacks SbEventHandle / GetEvergreenSabiString");
    return 1;
  }
  const char* sabi = sabi_fn();
  if (!strstr(sabi, "\"floating_point_abi\":\"softfp\"") || !strstr(sabi, "\"sb_api_version\":15")) {
    PLOG("FATAL: SABI mismatch: %s", sabi);
    return 1;
  }

  // 2. static constructors
  t0 = NowUs();
  ElfRunInitializers(g_elf);
  PLOG("loader: %zu initializers ran in %lld ms", g_elf.init_array.size(), (long long)(NowUs() - t0) / 1000);
  if (ua_fn) PLOG("user agent: %s", ua_fn());

  // 3. Start
  std::vector<std::string> args = {"vitayt"};
  if (!g_cfg.url.empty()) args.push_back("--url=" + g_cfg.url);
  // Crop mode: lay the page out at full screen height in 16:9 (1365x768); the
  // window reports the same size, so it is drawn 1:1 and the right edge falls
  // off the screen.
  if (g_cfg.ui_fit == "crop")
    args.push_back("--viewport=" + std::to_string(LayoutWidth()) + "x" + std::to_string(LayoutHeight()));
  for (auto& a : ReadArgs(data + "/cobalt_args.txt")) args.push_back(a);
  std::vector<char*> cargs;
  for (auto& a : args) {
    cargs.push_back(&a[0]);
    if (cargs.size() > 1) PLOG("start arg: %s", a.c_str());
  }
  cargs.push_back(nullptr);
  SbEventStartData start = {cargs.data(), static_cast<int>(args.size()), nullptr};
  NetWatchStart();
  PLOG("dispatching Start");
  SendEvent(kSbEventTypeStart, &start);
  PLOG("Start returned");
  UpdaterStart();

  // 4. main loop: scheduled Starboard events + SDL input
  int level = 0;
  int64_t next_status = NowUs() + 10000000;
  long last_swaps = 0;
  for (;;) {
    EventsPump(8000);  // <= 8 ms between input polls
    if (g_cfg.debug && NowUs() >= next_status) {  // heartbeat: frames, memory, CPU
      next_status += 10000000;
      long swaps = DisplaySwapCount();
      long rss = 0, utime = 0, stime = 0;
      if (FILE* f = fopen("/proc/self/statm", "r")) { long a; if (fscanf(f, "%ld %ld", &a, &rss) != 2) rss = 0; fclose(f); }
      if (FILE* f = fopen("/proc/self/stat", "r")) {
        if (fscanf(f, "%*d %*s %*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %ld %ld", &utime, &stime) != 2) utime = stime = 0;
        fclose(f);
      }
      long long rx, tx;
      int open, conns, errs;
      NetStats(&rx, &tx, &open, &conns, &errs);
      PLOG("status: %ld frames (+%ld in 10 s), RSS %ld MB, CPU %.1f s, net rx %lld kB tx %lld kB, %d sockets open, "
           "%d connects, %d errors, input gap max %d ms", swaps, swaps - last_swaps, rss * 4 / 1024, (utime + stime) / 100.0, rx / 1024,
           tx / 1024, open, conns, errs, InputMaxGapMs());
      last_swaps = swaps;
    }
    if (!InputPump()) break;
    // Cobalt asks for the page transform only when it lays out a new frame;
    // when what it last got differs from what we want now (startup, a video
    // opening or closing on a still page, a quality change), make it ask.
    static int64_t next_xf_check = 0, last_xf_request = 0;
    int64_t now = NowUs();
    if (now >= next_xf_check) {
      next_xf_check = now + 250000;
      RootTransform want, have;
      bool w = WantedRootTransform(&want), h = AppliedRootTransform(&have);
      bool differ = w != h || (w && (want.s != have.s || want.ox != have.ox || want.oy != have.oy));
      if (differ && now - last_xf_request >= 1000000) {
        last_xf_request = now;
        RequestPageTransformUpdate();
      }
    }
    if (g_term) {
      PLOG("SIGTERM: quitting");
      break;
    }
    if (EventsStopRequested(&level)) {
      PLOG("Cobalt requested stop (level %d)", level);
      break;
    }
  }

  // 5. orderly shutdown so Cobalt flushes cookies/storage, then exit
  LifecycleTo(5);
  int64_t until = NowUs() + 1500000;
  while (NowUs() < until) EventsPump(50000);
  PLOG("exit");
  SbPlatformDumpCallSummary();
  fflush(nullptr);
  DisplayShutdown();
  _exit(level);  // Cobalt's threads are still alive: skip global destructors
}
