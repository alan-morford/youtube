// S3 evergreen-load: can the TouchPad load Google's prebuilt Cobalt Evergreen
// (25.lts.60, arm-softfp, Starboard 15) with our own loader, bind all of its
// Starboard imports, run its static constructors and start it?
//
// Headless by design: window, GL, sockets and media are logging stubs, so the
// run shows how far Cobalt's startup gets on real Starboard primitives and
// which platform APIs it reaches for next. That list is the work plan for the
// full port.
//
// Log: /media/internal/ytspike-s3.log. Optional env (handy under qemu):
//   S3_LIB        path to libcobalt.so    (default ./lib/libcobalt.so)
//   S3_CONTENT    Evergreen content dir   (default ./content)
//   S3_DATADIR    writable dir            (default /media/internal/ytspike-s3-data)
//   S3_SECONDS    how long to run the event loop (default 45)
//   S3_URL        --url passed to Cobalt  (default Cobalt's built-in YouTube TV URL)
#include <signal.h>
#include <sys/syscall.h>
#include <sys/ucontext.h>

#include <string>
#include <vector>

#include "elf_loader.h"
#include "sb_platform.h"
#include "spike.h"
#include "starboard/event.h"
#include "starboard/time.h"

static LoadedElf g_elf;

// How far Cobalt's startup got, judged from which platform APIs it reached.
static void ReportMilestones() {
  struct { const char* key; const char* api; const char* what; bool required; } m[] = {
      {"S3.reached_content_dir", "SbSystemGetPath", "Cobalt asked for its content/storage paths", true},
      {"S3.reached_network_thread", "SbSocketWaiterCreate", "network thread started (socket waiter)", true},
      {"S3.reached_window_create", "SbWindowCreate", "browser module asked for a window", true},
      {"S3.reached_graphics_init", "SbGetEglInterface", "renderer asked for EGL (next step: real EGL/GLES tables)", true},
      // Beyond the headless boundary; informational only.
      {"S3.reached_dns_or_connect", "SbSocketResolve", "first network request (needs real sockets)", false},
  };
  for (auto& x : m) {
    long c = SbPlatformCallCount(x.api);
    if (x.required) RESULT(x.key, c > 0, "%s: %s (%ld calls)", x.api, x.what, c);
    else INFO(x.key, "%s: %s (%ld calls)", c > 0 ? "yes" : "no", x.what, c);
  }
}

static void CrashHandler(int sig, siginfo_t* si, void* uc_void) {
  auto* uc = static_cast<ucontext_t*>(uc_void);
  uintptr_t pc = uc->uc_mcontext.arm_pc, lr = uc->uc_mcontext.arm_lr;
  auto off = [](uintptr_t a) -> long {
    return (g_elf.base && a >= (uintptr_t)g_elf.base && a < (uintptr_t)g_elf.base + g_elf.span)
               ? (long)(a - (uintptr_t)g_elf.base) : -1;
  };
  char buf[512];
  int n = snprintf(buf, sizeof buf,
                   "\nCRASH signal %d (%s) fault_addr=%p pc=%p lr=%p sp=%p\n"
                   "CRASH pc offset in libcobalt.so: %s0x%lx  lr offset: %s0x%lx\n",
                   sig, strsignal(sig), si->si_addr, (void*)pc, (void*)lr, (void*)uc->uc_mcontext.arm_sp,
                   off(pc) < 0 ? "(outside) " : "", off(pc), off(lr) < 0 ? "(outside) " : "", off(lr));
  if (write(1, buf, n) < 0) {}
  const char* last = SbPlatformLastStub();
  printf("INFO   %-30s %s\n", "crash.last_stub_called", last);
  // A null-pointer crash right after SbGetEglInterface is the designed end of
  // this headless spike: we hand Cobalt no EGL function table.
  bool on_main = syscall(SYS_gettid) == getpid();  // Start event runs on the main thread
  bool expected = on_main && SbPlatformCallCount("SbGetEglInterface") > 0 && (uintptr_t)si->si_addr < 0x1000;
  printf("RESULT %-30s %s  signal %d at libcobalt+0x%lx%s\n", "S3.no_unexpected_crash", expected ? "PASS" : "FAIL",
         sig, off(pc), expected ? " (expected: headless spike provides no EGL table)" : "");
  ReportMilestones();
  SbPlatformDumpCallSummary();
  spike_sync();
  _exit(128 + sig);
}

static void InstallCrashHandlers() {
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
}

static std::string Env(const char* k, const char* def) {
  const char* v = getenv(k);
  return v && *v ? v : def;
}

static std::string ReadFirmware() {
  FILE* f = fopen("/etc/palm-build-info", "r");
  std::string v;
  char line[256];
  while (f && fgets(line, sizeof line, f)) {
    line[strcspn(line, "\n")] = 0;
    if (!strncmp(line, "PRODUCT_VERSION_STRING=", 23)) v = line + 23;
  }
  if (f) fclose(f);
  return v;
}

int main(int argc, char** argv) {
  (void)argc;
  spike_log_open("s3");
  spike_chdir_self();
  InstallCrashHandlers();

  std::string lib = Env("S3_LIB", "lib/libcobalt.so");
  std::string content = Env("S3_CONTENT", "content");
  std::string data = Env("S3_DATADIR", "/media/internal/ytspike-s3-data");
  int seconds = atoi(Env("S3_SECONDS", "45").c_str());
  char cwd[PATH_MAX];
  if (content[0] != '/' && getcwd(cwd, sizeof cwd)) content = std::string(cwd) + "/" + content;
  SbPlatformInitPaths(content, data);
  g_sb_paths.firmware = ReadFirmware();
  INFO("paths", "lib=%s content=%s data=%s", lib.c_str(), content.c_str(), data.c_str());
  INFO("firmware", "%s", g_sb_paths.firmware.c_str());

  // 1. load + relocate
  int stubs = 0;
  std::vector<std::string> stubbed;
  auto resolver = [&](const char* name) -> void* {
    bool is_stub = false;
    void* a = SbPlatformResolve(name, &is_stub);
    if (is_stub) { stubs++; stubbed.push_back(name); }
    return a;
  };
  std::string err;
  double t0 = spike_now_ms();
  long rss0 = spike_self_status_kb("VmRSS");
  bool ok = ElfLoad(lib.c_str(), resolver, &g_elf, &err);
  RESULT("S3.load_relocate", ok, "%s base=%p span=%.1f MB in %.0f ms, VmRSS +%ld kB", ok ? "ok" : err.c_str(),
         g_elf.base, g_elf.span / 1048576.0, spike_now_ms() - t0, spike_self_status_kb("VmRSS") - rss0);
  if (!ok) return spike_finish();
  RESULT("S3.all_imports_bound", g_elf.imports_resolved == g_elf.imports_total,
         "%d/%d imports bound: %d real Starboard implementations, %d logging stubs", g_elf.imports_resolved,
         g_elf.imports_total, g_elf.imports_total - stubs, stubs);
  {
    std::string line;
    for (auto& s : stubbed) {
      if (line.size() + s.size() > 180) { INFO("stubbed", "%s", line.c_str()); line.clear(); }
      line += s + " ";
    }
    if (!line.empty()) INFO("stubbed", "%s", line.c_str());
  }

  // 2. SABI check, like Cobalt's loader_app
  auto sabi_fn = reinterpret_cast<const char* (*)()>(ElfLookup(g_elf, "GetEvergreenSabiString"));
  auto ua_fn = reinterpret_cast<const char* (*)()>(ElfLookup(g_elf, "GetCobaltUserAgentString"));
  auto handle = reinterpret_cast<void (*)(const SbEvent*)>(ElfLookup(g_elf, "SbEventHandle"));
  RESULT("S3.exports_found", sabi_fn && handle, "GetEvergreenSabiString=%p SbEventHandle=%p", (void*)sabi_fn, (void*)handle);
  if (!sabi_fn || !handle) return spike_finish();
  const char* sabi = sabi_fn();
  INFO("sabi", "%s", sabi);
  RESULT("S3.sabi_softfp_sb15", strstr(sabi, "\"floating_point_abi\":\"softfp\"") && strstr(sabi, "\"sb_api_version\":15"),
         "Evergreen SABI matches the TouchPad (armv7 softfp, Starboard 15)");
  spike_sync();

  // 3. static constructors
  t0 = spike_now_ms();
  ElfRunInitializers(g_elf);
  RESULT("S3.init_array", true, "%zu initializers ran in %.0f ms", g_elf.init_array.size(), spike_now_ms() - t0);
  if (ua_fn) INFO("user_agent", "%s", ua_fn());
  spike_sync();

  // 4. Start event, then the platform event loop on this (main) thread.
  std::vector<std::string> args = {"cobalt"};
  if (getenv("S3_URL")) args.push_back(std::string("--url=") + getenv("S3_URL"));
  std::vector<char*> cargs;
  for (auto& a : args) cargs.push_back(&a[0]);
  SbEventStartData start = {cargs.data(), static_cast<int>(cargs.size()), nullptr};
  SbEvent ev = {kSbEventTypeStart, SbTimeGetMonotonicNow(), &start};
  t0 = spike_now_ms();
  LOG("dispatching kSbEventTypeStart");
  spike_sync();
  handle(&ev);
  RESULT("S3.start_event_returned", true, "SbEventHandle(Start) returned after %.0f ms", spike_now_ms() - t0);
  spike_sync();

  bool stopped = false;
  int level = 0;
  long n = SbPlatformRunEventLoop(SbTimeGetMonotonicNow() + int64_t(seconds) * 1000000, &stopped, &level);
  INFO("event_loop", "dispatched %ld scheduled callbacks; %s", n,
       stopped ? "Cobalt requested stop" : "time limit reached");
  INFO("memory", "VmRSS=%ld kB VmSize=%ld kB threads=%ld", spike_self_status_kb("VmRSS"), spike_self_status_kb("VmSize"),
       spike_self_status_kb("Threads"));
  RESULT("S3.no_unexpected_crash", true, "survived %s (%d s budget)",
         stopped ? "until Cobalt stopped itself" : "the whole run", seconds);
  if (stopped) INFO("stop_level", "%d", level);
  ReportMilestones();
  SbPlatformDumpCallSummary();
  // Don't run Cobalt's destructors/atexit: its threads are still live.
  int rc = spike_finish();
  _exit(rc);
}
