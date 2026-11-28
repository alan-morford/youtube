// S1 hello-jail: does a modern C++17 binary run inside the webOS PDK jail on
// nizovn's glibc 2.19, and does the kernel/libc provide what a Linux-style
// Starboard port and the Cobalt Evergreen loader need?
//
// Pass = every RESULT line PASS. Log: /media/internal/ytspike-s1.log
#include "spike.h"

#include <arpa/inet.h>
#include <dlfcn.h>
#include <gnu/libc-version.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

static void env_and_identity(int argc, char** argv) {
  struct utsname u;
  uname(&u);
  INFO("uname", "%s %s %s %s", u.sysname, u.release, u.version, u.machine);
  INFO("glibc.runtime", "%s %s", gnu_get_libc_version(), gnu_get_libc_release());
  RESULT("glibc.is_nizovn_2.19", strncmp(gnu_get_libc_version(), "2.19", 4) == 0,
         "running on glibc %s", gnu_get_libc_version());
  INFO("uid/gid", "%d/%d euid=%d", getuid(), getgid(), geteuid());
  char cwd[PATH_MAX];
  INFO("cwd", "%s", getcwd(cwd, sizeof cwd) ? cwd : "?");
  for (int i = 0; i < argc; i++) INFO("argv", "[%d] %s", i, argv[i]);
  for (const char* k : {"HOME", "LD_PRELOAD", "LD_LIBRARY_PATH", "PATH", "SSL_CERT_FILE",
                        "QT_QPA_PLATFORM", "LANG", "TZ"}) {
    const char* v = getenv(k);
    INFO("env", "%s=%s", k, v ? v : "(unset)");
  }
  FILE* f = fopen("/etc/palm-build-info", "r");
  if (f) {
    char line[256];
    while (fgets(line, sizeof line, f)) {
      line[strcspn(line, "\n")] = 0;
      INFO("palm-build-info", "%s", line);
    }
    fclose(f);
  }
}

static void cpu_and_memory() {
  INFO("cpu.online", "%ld", sysconf(_SC_NPROCESSORS_ONLN));
  const char* cpu_keys[] = {"Processor", "model name", "Features", "CPU architecture",
                            "CPU part", "BogoMIPS", "Hardware"};
  spike_log_file_lines("/proc/cpuinfo", cpu_keys, 7);
  FILE* f = fopen("/proc/cpuinfo", "r");
  bool neon = false, vfpv3 = false;
  if (f) {
    char line[512];
    while (fgets(line, sizeof line, f))
      if (!strncmp(line, "Features", 8)) {
        neon |= strstr(line, " neon") != nullptr;
        vfpv3 |= strstr(line, " vfpv3") != nullptr;
      }
    fclose(f);
  }
  RESULT("cpu.neon+vfpv3", neon && vfpv3, "neon=%d vfpv3=%d", neon, vfpv3);

  const char* mem_keys[] = {"MemTotal", "MemFree", "Buffers", "Cached", "SwapTotal",
                            "SwapFree", "CommitLimit", "Committed_AS"};
  spike_log_file_lines("/proc/meminfo", mem_keys, 8);
  for (auto [name, r] : {std::pair{"RLIMIT_AS", RLIMIT_AS}, {"RLIMIT_DATA", RLIMIT_DATA},
                         {"RLIMIT_STACK", RLIMIT_STACK}, {"RLIMIT_NOFILE", RLIMIT_NOFILE},
                         {"RLIMIT_NPROC", RLIMIT_NPROC}}) {
    struct rlimit rl;
    getrlimit(r, &rl);
    INFO("rlimit", "%s cur=%lld max=%lld", name, (long long)rl.rlim_cur, (long long)rl.rlim_max);
  }
  for (const char* p : {"/proc/sys/vm/overcommit_memory", "/proc/sys/vm/overcommit_ratio",
                        "/proc/self/oom_adj", "/proc/sys/kernel/randomize_va_space"}) {
    FILE* g = fopen(p, "r");
    char buf[64] = "?";
    if (g) { if (!fgets(buf, sizeof buf, g)) strcpy(buf, "?"); fclose(g); }
    buf[strcspn(buf, "\n")] = 0;
    INFO("sysctl", "%s = %s", p, buf);
  }
}

// The Evergreen loader maps libcobalt.so's code into anonymous memory and
// V8 JITs into anonymous memory. Both need PROT_EXEC on anonymous pages.
static void exec_memory() {
  static const uint32_t kRet42[] = {0xe3a0002a /* mov r0,#42 */, 0xe12fff1e /* bx lr */};
  // 1. RWX directly
  void* p = mmap(nullptr, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (p == MAP_FAILED) {
    RESULT("mem.anon_rwx", false, "mmap RWX: %s", strerror(errno));
  } else {
    memcpy(p, kRet42, sizeof kRet42);
    __builtin___clear_cache((char*)p, (char*)p + sizeof kRet42);
    int r = ((int (*)())p)();
    RESULT("mem.anon_rwx", r == 42, "called JIT stub -> %d", r);
    munmap(p, 4096);
  }
  // 2. W^X: write RW, then mprotect to RX (how a careful loader does it)
  p = mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  memcpy(p, kRet42, sizeof kRet42);
  bool ok = mprotect(p, 4096, PROT_READ | PROT_EXEC) == 0;
  int err = errno;
  __builtin___clear_cache((char*)p, (char*)p + sizeof kRet42);
  int r = ok ? ((int (*)())p)() : -1;
  RESULT("mem.mprotect_rx", ok && r == 42, "mprotect=%s call=%d", ok ? "ok" : strerror(err), r);
  munmap(p, 4096);

  // 3. Reserve a 48 MB span PROT_NONE and commit 34 MB of it (libcobalt.so
  //    has a 33.8 MB virtual extent; V8 also reserves large regions).
  size_t span = 48u << 20, commit = 34u << 20;
  void* base = mmap(nullptr, span, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
  if (base == MAP_FAILED) {
    RESULT("mem.reserve_48MB", false, "%s", strerror(errno));
  } else {
    void* c = mmap(base, commit, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    bool good = c == base;
    if (good) memset(c, 0xA5, commit);
    long rss = spike_self_status_kb("VmRSS");
    RESULT("mem.reserve_48MB_commit_34MB", good, "base=%p VmRSS=%ld kB", base, rss);
    munmap(base, span);
  }
  // 4. Bigger single reservations, as V8/Cobalt may make.
  for (size_t mb : {128u, 256u, 512u}) {
    void* q = mmap(nullptr, mb << 20, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    INFO("mem.reserve_none", "%zu MB -> %s", mb, q == MAP_FAILED ? strerror(errno) : "ok");
    if (q != MAP_FAILED) munmap(q, mb << 20);
  }
}

static void threads_and_sync() {
  std::atomic<int> sum{0};
  std::vector<std::thread> ts;
  for (int i = 0; i < 8; i++)
    ts.emplace_back([&sum, i] {
      char name[16];
      snprintf(name, sizeof name, "ytspike-w%d", i);
      pthread_setname_np(pthread_self(), name);
      thread_local int tls = 0;
      for (int k = 0; k < 10000; k++) tls++;
      sum += tls;
    });
  for (auto& t : ts) t.join();
  RESULT("thread.std_thread_x8+tls+setname", sum == 80000, "sum=%d", sum.load());

  std::mutex m;
  std::condition_variable cv;
  bool ready = false;
  std::thread waker([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    std::lock_guard<std::mutex> g(m);
    ready = true;
    cv.notify_one();
  });
  std::unique_lock<std::mutex> lk(m);
  auto t0 = std::chrono::steady_clock::now();
  bool got = cv.wait_for(lk, std::chrono::seconds(2), [&] { return ready; });
  auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
  lk.unlock();
  waker.join();
  RESULT("thread.condvar_wait_for", got && ms < 1000, "woke after %lld ms", (long long)ms);

  // Timed wait that should time out (exercises the steady-clock fallback path
  // since pthread_cond_clockwait is not in glibc 2.19).
  std::unique_lock<std::mutex> lk2(m);
  t0 = std::chrono::steady_clock::now();
  bool timed_out = cv.wait_for(lk2, std::chrono::milliseconds(100)) == std::cv_status::timeout;
  ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
  RESULT("thread.condvar_timeout", timed_out && ms >= 90 && ms < 600, "%lld ms", (long long)ms);

  // Exceptions across a thread boundary (static libgcc unwinder on device).
  std::string what;
  std::thread([&] {
    try { throw std::runtime_error("unwind-ok"); } catch (const std::exception& e) { what = e.what(); }
  }).join();
  RESULT("cxx.exceptions_in_thread", what == "unwind-ok", "%s", what.c_str());

  // Thread stack size Cobalt asks for (it creates many threads w/ explicit stacks).
  pthread_attr_t a;
  pthread_attr_init(&a);
  pthread_attr_setstacksize(&a, 4 << 20);
  pthread_t th;
  int rc = pthread_create(&th, &a, [](void*) -> void* { return (void*)7; }, nullptr);
  void* ret = nullptr;
  if (rc == 0) pthread_join(th, &ret);
  RESULT("thread.4MB_stack", rc == 0 && ret == (void*)7, "rc=%d", rc);
  pthread_attr_destroy(&a);
}

static void syscalls() {
  struct timespec ts;
  for (auto [n, c] : {std::pair{"MONOTONIC", CLOCK_MONOTONIC}, {"MONOTONIC_RAW", 4},
                      {"THREAD_CPUTIME", CLOCK_THREAD_CPUTIME_ID}, {"REALTIME", CLOCK_REALTIME}}) {
    int rc = clock_gettime(c, &ts);
    INFO("clock", "%s rc=%d %ld.%09ld", n, rc, (long)ts.tv_sec, ts.tv_nsec);
  }
  int ep = epoll_create1(EPOLL_CLOEXEC);
  RESULT("sys.epoll_create1", ep >= 0, "%s", ep >= 0 ? "ok" : strerror(errno));
  int ev = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
  RESULT("sys.eventfd(NONBLOCK|CLOEXEC)", ev >= 0, "%s", ev >= 0 ? "ok" : strerror(errno));
  if (ep >= 0 && ev >= 0) {
    struct epoll_event e = {};
    e.events = EPOLLIN;
    epoll_ctl(ep, EPOLL_CTL_ADD, ev, &e);
    uint64_t one = 1;
    if (write(ev, &one, 8) != 8) LOG("eventfd write failed");
    struct epoll_event out;
    int n = epoll_wait(ep, &out, 1, 500);
    RESULT("sys.epoll_wait_eventfd", n == 1, "n=%d", n);
  }
  if (ep >= 0) close(ep);
  if (ev >= 0) close(ev);
  int pf[2];
  int rc = pipe2(pf, O_CLOEXEC | O_NONBLOCK);
  RESULT("sys.pipe2", rc == 0, "%s", rc == 0 ? "ok" : strerror(errno));
  if (rc == 0) { close(pf[0]); close(pf[1]); }

  // Loopback TCP with accept4 + SOCK_CLOEXEC/NONBLOCK flags on socket().
  int ls = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
  sockaddr_in sa = {};
  sa.sin_family = AF_INET;
  sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  socklen_t sl = sizeof sa;
  bool ok = ls >= 0 && bind(ls, (sockaddr*)&sa, sizeof sa) == 0 && listen(ls, 1) == 0 &&
            getsockname(ls, (sockaddr*)&sa, &sl) == 0;
  int cs = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  if (ok) connect(cs, (sockaddr*)&sa, sizeof sa);
  pollfd pfd = {ls, POLLIN, 0};
  ok = ok && poll(&pfd, 1, 1000) == 1;
  int as = ok ? accept4(ls, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK) : -1;
  RESULT("sys.loopback_accept4", as >= 0, "%s", as >= 0 ? "ok" : strerror(errno));
  for (int fd : {ls, cs, as}) if (fd >= 0) close(fd);
  int s6 = socket(AF_INET6, SOCK_STREAM, 0);
  INFO("net.ipv6_socket", "%s", s6 >= 0 ? "available" : strerror(errno));
  if (s6 >= 0) close(s6);
}

static void network() {
  addrinfo hints = {}, *res = nullptr;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_family = AF_UNSPEC;
  double t0 = spike_now_ms();
  int rc = getaddrinfo("www.youtube.com", "443", &hints, &res);
  RESULT("net.dns_youtube", rc == 0, "%s (%.0f ms)", rc == 0 ? "ok" : gai_strerror(rc), spike_now_ms() - t0);
  bool connected = false;
  for (addrinfo* ai = res; ai && !connected; ai = ai->ai_next) {
    char host[64] = "?";
    getnameinfo(ai->ai_addr, ai->ai_addrlen, host, sizeof host, nullptr, 0, NI_NUMERICHOST);
    int s = socket(ai->ai_family, SOCK_STREAM | SOCK_NONBLOCK, 0);
    if (s < 0) continue;
    t0 = spike_now_ms();
    connect(s, ai->ai_addr, ai->ai_addrlen);
    pollfd p = {s, POLLOUT, 0};
    int soerr = -1;
    socklen_t l = sizeof soerr;
    if (poll(&p, 1, 4000) == 1) getsockopt(s, SOL_SOCKET, SO_ERROR, &soerr, &l);
    INFO("net.connect", "%s:443 -> %s (%.0f ms)", host, soerr == 0 ? "connected" : strerror(soerr > 0 ? soerr : ETIMEDOUT),
         spike_now_ms() - t0);
    connected = soerr == 0;
    close(s);
  }
  if (res) freeaddrinfo(res);
  RESULT("net.tcp_youtube_443", connected, "%s", connected ? "ok" : "no address connected");
  // TLS itself is BoringSSL inside Evergreen; we only need raw TCP here.
  for (const char* p : {"/etc/ssl/certs/ca-certificates.crt", "/etc/ssl/certs",
                        "/media/cryptofs/apps/usr/palm/applications/com.nizovn.cacert/files/cert.pem"}) {
    struct stat st;
    INFO("ssl.path", "%s -> %s", p, stat(p, &st) == 0 ? "present" : "missing");
  }
}

static void storage() {
  for (const char* p : {"/media/internal", ".", "/tmp", "/var/tmp"}) {
    struct statvfs v;
    if (statvfs(p, &v) == 0)
      INFO("fs.free", "%s %.0f MB free, flags=0x%lx%s", p, (double)v.f_bavail * v.f_frsize / 1048576.0,
           v.f_flag, (v.f_flag & ST_NOEXEC) ? " (noexec)" : "");
    else
      INFO("fs.free", "%s: %s", p, strerror(errno));
  }
  // Atomic replace pattern used by SbFileAtomicReplace / storage records.
  const char* dir = getenv("YTSPIKE_LOGDIR");
  std::string base = std::string(dir && *dir ? dir : "/media/internal") + "/ytspike-s1-tmp";
  FILE* f = fopen((base + ".new").c_str(), "w");
  bool ok = f && fputs("hello", f) >= 0 && fflush(f) == 0 && fsync(fileno(f)) == 0;
  if (f) fclose(f);
  ok = ok && rename((base + ".new").c_str(), base.c_str()) == 0;
  RESULT("fs.write_fsync_rename", ok, "%s", base.c_str());
  unlink(base.c_str());
}

// Can a glibc-2.19 process load the PDK's platform libs (built against 2.5)?
static void platform_libs() {
  for (const char* lib : {"libSDL-1.2.so.0", "libpdl.so", "libGLESv2.so", "libEGL.so",
                          "libasound.so.2", "libpulse-simple.so.0", "libOmxCore.so", "libOmxVdec.so",
                          "libgstreamer-0.10.so.0"}) {
    void* h = dlopen(lib, RTLD_NOW | RTLD_LOCAL);
    INFO("dlopen", "%-24s %s", lib, h ? "OK" : dlerror());
  }
  void* sdl = dlopen("libSDL-1.2.so.0", RTLD_NOW);
  RESULT("dlopen.libSDL_from_glibc219", sdl != nullptr, "%s", sdl ? "ok" : dlerror());
  void* pdl = dlopen("libpdl.so", RTLD_NOW);
  RESULT("dlopen.libpdl_from_glibc219", pdl != nullptr, "%s", pdl ? "ok" : dlerror());
}

int main(int argc, char** argv) {
  spike_log_open("s1");
  spike_chdir_self();
  env_and_identity(argc, argv);
  cpu_and_memory();
  exec_memory();
  threads_and_sync();
  syscalls();
  storage();
  platform_libs();
  network();
  return spike_finish();
}
