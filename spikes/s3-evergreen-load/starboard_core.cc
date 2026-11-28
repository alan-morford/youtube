// Real Starboard 15 implementations on Linux 2.6.35 + glibc 2.19 (webOS).
// This is the seed of a "starboard-webos" platform: system, threads, sync,
// time, memory, files, directories, storage, logging, strings, CPU features
// and the event loop. Everything else (window, sockets, media...) is a logging
// stub in stubs.cc for this spike.
//
// Types and signatures come from Cobalt 25.lts.60's own starboard/*.h, so the
// compiler checks every signature against what libcobalt.so was built with.
#include "sb_platform.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>

#include <atomic>
#include <map>
#include <string>
#include <vector>

#include "starboard/condition_variable.h"
#include "starboard/configuration_constants.h"
#include "starboard/cpu_features.h"
#include "starboard/directory.h"
#include "starboard/event.h"
#include "starboard/file.h"
#include "starboard/log.h"
#include "starboard/memory.h"
#include "starboard/mutex.h"
#include "starboard/once.h"
#include "starboard/socket_waiter.h"
#include "starboard/storage.h"
#include "starboard/string.h"
#include "starboard/system.h"
#include "starboard/thread.h"
#include "starboard/time.h"
#include "starboard/time_zone.h"
#include "starboard/user.h"

// ---------------------------------------------------------------- constants
// Values match Cobalt's linux/shared configuration where one exists. The
// header declares these with C++ linkage; global variable names aren't
// mangled, so they export exactly the names libcobalt.so imports.
SB_EXPORT const int32_t kSbFileMaxName = 255;
SB_EXPORT const uint32_t kSbFileMaxPath = 4096;
SB_EXPORT const char kSbFileSepChar = '/';
SB_EXPORT const char* kSbFileSepString = "/";
SB_EXPORT const char kSbFileAltSepChar = '/';
SB_EXPORT const uint32_t kSbMaxSystemPathCacheDirectorySize = 24 << 20;
SB_EXPORT const int32_t kSbMaxThreadNameLength = 16;
SB_EXPORT const uint32_t kSbMaxThreads = 256;
SB_EXPORT const size_t kSbMemoryPageSize = 4096;
SB_EXPORT const uint32_t kSbNetworkReceiveBufferSize = 0;  // 0 = OS default
SB_EXPORT const char kSbPathSepChar = ':';
SB_EXPORT const int kSbPreferredRgbaByteOrder = 0;  // SB_PREFERRED_RGBA_BYTE_ORDER_RGBA

namespace {

int64_t PosixToSbTime(int64_t sec, int64_t usec) {
  return sec * kSbTimeSecond + usec - kSbTimeToPosixDelta;  // 1601 epoch
}

std::string Join(const std::string& a, const char* b) { return a + "/" + b; }

void MkdirP(const std::string& path) {
  std::string cur;
  for (size_t i = 0; i <= path.size(); i++) {
    if (i == path.size() || (path[i] == '/' && i > 0)) {
      cur = path.substr(0, i);
      mkdir(cur.c_str(), 0755);
    }
  }
}

}  // namespace

// ---------------------------------------------------------------- platform config
SbPlatformPaths g_sb_paths;

void SbPlatformInitPaths(const std::string& content_dir, const std::string& data_dir) {
  g_sb_paths.content = content_dir;
  g_sb_paths.data = data_dir;
  for (const char* sub : {"cache", "log", "tmp", "storage"}) MkdirP(Join(data_dir, sub));
}

// ---------------------------------------------------------------- logging
extern "C" {
void SbLog(SbLogPriority priority, const char* message) {
  static const char* kNames[] = {"?", "I", "W", "E", "F"};
  fprintf(stderr, "[cobalt %s] %s", kNames[priority >= 0 && priority <= 4 ? priority : 0], message);
  size_t n = strlen(message);
  if (!n || message[n - 1] != '\n') fputc('\n', stderr);
}
void SbLogRaw(const char* message) { fputs(message, stderr); }
void SbLogRawFormat(const char* format, va_list args) { vfprintf(stderr, format, args); }
void SbLogFormat(const char* format, va_list args) { vfprintf(stderr, format, args); }
void SbLogFlush() { fflush(stderr); fflush(stdout); }

// ---------------------------------------------------------------- strings
int SbStringFormat(char* out_buffer, size_t buffer_size, const char* format, va_list arguments) {
  return vsnprintf(out_buffer, buffer_size, format, arguments);
}
int SbStringFormatWide(wchar_t* out_buffer, size_t buffer_size, const wchar_t* format, va_list arguments) {
  return vswprintf(out_buffer, buffer_size, format, arguments);
}
int SbStringScan(const char* buffer, const char* pattern, va_list arguments) {
  return vsscanf(buffer, pattern, arguments);
}

// ---------------------------------------------------------------- memory
void* SbMemoryAllocate(size_t size) { return malloc(size ? size : 1); }
void* SbMemoryReallocate(void* memory, size_t size) { return realloc(memory, size ? size : 1); }
void* SbMemoryAllocateAligned(size_t alignment, size_t size) {
  void* p = nullptr;
  if (alignment < sizeof(void*)) alignment = sizeof(void*);
  return posix_memalign(&p, alignment, size ? size : 1) == 0 ? p : nullptr;
}
void SbMemoryDeallocate(void* memory) { free(memory); }

void* SbMemoryMap(int64_t size_bytes, int flags, const char* name) {
  (void)name;
  int prot = 0;
  if (flags & kSbMemoryMapProtectRead) prot |= PROT_READ;
  if (flags & kSbMemoryMapProtectWrite) prot |= PROT_WRITE;
  if (flags & kSbMemoryMapProtectExec) prot |= PROT_EXEC;
  void* p = mmap(nullptr, size_bytes, prot, MAP_PRIVATE | MAP_ANONYMOUS | (prot ? 0 : MAP_NORESERVE), -1, 0);
  return p == MAP_FAILED ? SB_MEMORY_MAP_FAILED : p;
}
bool SbMemoryUnmap(void* virtual_address, int64_t size_bytes) { return munmap(virtual_address, size_bytes) == 0; }
bool SbMemoryProtect(void* virtual_address, int64_t size_bytes, int flags) {
  int prot = 0;
  if (flags & kSbMemoryMapProtectRead) prot |= PROT_READ;
  if (flags & kSbMemoryMapProtectWrite) prot |= PROT_WRITE;
  if (flags & kSbMemoryMapProtectExec) prot |= PROT_EXEC;
  return mprotect(virtual_address, size_bytes, prot) == 0;
}

// ---------------------------------------------------------------- time
SbTime SbTimeGetNow() {
  struct timeval tv;
  gettimeofday(&tv, nullptr);
  return PosixToSbTime(tv.tv_sec, tv.tv_usec);
}
SbTimeMonotonic SbTimeGetMonotonicNow() {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return int64_t(ts.tv_sec) * 1000000 + ts.tv_nsec / 1000;
}
SbTimeMonotonic SbTimeGetMonotonicThreadNow() {
  struct timespec ts;
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
  return int64_t(ts.tv_sec) * 1000000 + ts.tv_nsec / 1000;
}
SbTimeZone SbTimeZoneGetCurrent() {
  time_t now = time(nullptr);
  struct tm lt;
  localtime_r(&now, &lt);
  return static_cast<SbTimeZone>(-lt.tm_gmtoff / 60);  // minutes west of UTC
}
const char* SbTimeZoneGetName() {
  tzset();
  return tzname[0] ? tzname[0] : "UTC";
}

// ---------------------------------------------------------------- mutex / condvar / once
// glibc's PTHREAD_MUTEX_INITIALIZER and PTHREAD_ONCE_INIT are all-zero, which
// matches SB_MUTEX_INITIALIZER/SB_ONCE_INITIALIZER ({0}).
static_assert(sizeof(pthread_mutex_t) <= SB_MUTEX_MAX_SIZE, "mutex size");
static_assert(sizeof(pthread_once_t) <= SB_ONCE_MAX_SIZE, "once size");
static pthread_mutex_t* M(SbMutex* m) { return reinterpret_cast<pthread_mutex_t*>(m); }

bool SbMutexCreate(SbMutex* m) { return pthread_mutex_init(M(m), nullptr) == 0; }
bool SbMutexDestroy(SbMutex* m) { return pthread_mutex_destroy(M(m)) == 0; }
SbMutexResult SbMutexAcquire(SbMutex* m) { return pthread_mutex_lock(M(m)) == 0 ? kSbMutexAcquired : kSbMutexDestroyed; }
SbMutexResult SbMutexAcquireTry(SbMutex* m) {
  int r = pthread_mutex_trylock(M(m));
  return r == 0 ? kSbMutexAcquired : r == EBUSY ? kSbMutexBusy : kSbMutexDestroyed;
}
bool SbMutexRelease(SbMutex* m) { return pthread_mutex_unlock(M(m)) == 0; }

// Condition variables use CLOCK_MONOTONIC. A statically initialized ({0}) one
// is set up lazily on first use, the same approach as Cobalt's shared/pthread.
struct CondImpl {
  std::atomic<int32_t> state;  // 0 = uninit, 1 = initializing, 2 = ready
  pthread_cond_t cond;
};
static_assert(sizeof(CondImpl) <= SB_CONDITION_VARIABLE_MAX_SIZE, "condvar size");
static pthread_cond_t* C(SbConditionVariable* c) {
  auto* impl = reinterpret_cast<CondImpl*>(c);
  int32_t expected = 0;
  if (impl->state.load(std::memory_order_acquire) != 2) {
    if (impl->state.compare_exchange_strong(expected, 1)) {
      pthread_condattr_t a;
      pthread_condattr_init(&a);
      pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
      pthread_cond_init(&impl->cond, &a);
      pthread_condattr_destroy(&a);
      impl->state.store(2, std::memory_order_release);
    } else {
      while (impl->state.load(std::memory_order_acquire) != 2) sched_yield();
    }
  }
  return &impl->cond;
}
bool SbConditionVariableCreate(SbConditionVariable* out, SbMutex* opt_mutex) {
  (void)opt_mutex;
  reinterpret_cast<CondImpl*>(out)->state.store(0);
  C(out);
  return true;
}
bool SbConditionVariableDestroy(SbConditionVariable* c) {
  bool ok = pthread_cond_destroy(C(c)) == 0;
  reinterpret_cast<CondImpl*>(c)->state.store(0);
  return ok;
}
SbConditionVariableResult SbConditionVariableWait(SbConditionVariable* c, SbMutex* m) {
  return pthread_cond_wait(C(c), M(m)) == 0 ? kSbConditionVariableSignaled : kSbConditionVariableFailed;
}
SbConditionVariableResult SbConditionVariableWaitTimed(SbConditionVariable* c, SbMutex* m, int64_t timeout) {
  if (timeout < 0) timeout = 0;
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  int64_t ns = ts.tv_nsec + (timeout % 1000000) * 1000;
  ts.tv_sec += timeout / 1000000 + ns / 1000000000;
  ts.tv_nsec = ns % 1000000000;
  int r = pthread_cond_timedwait(C(c), M(m), &ts);
  return r == 0 ? kSbConditionVariableSignaled : r == ETIMEDOUT ? kSbConditionVariableTimedOut : kSbConditionVariableFailed;
}
bool SbConditionVariableBroadcast(SbConditionVariable* c) { return pthread_cond_broadcast(C(c)) == 0; }
bool SbConditionVariableSignal(SbConditionVariable* c) { return pthread_cond_signal(C(c)) == 0; }
bool SbOnce(SbOnceControl* once_control, SbOnceInitRoutine init_routine) {
  return pthread_once(reinterpret_cast<pthread_once_t*>(once_control), init_routine) == 0;
}

// ---------------------------------------------------------------- threads
struct SbThreadLocalKeyPrivate { pthread_key_t key; };

namespace {
struct ThreadStart {
  SbThreadEntryPoint entry;
  void* context;
  char name[16];
};
void* ThreadTrampoline(void* arg) {
  ThreadStart s = *static_cast<ThreadStart*>(arg);
  delete static_cast<ThreadStart*>(arg);
  if (s.name[0]) pthread_setname_np(pthread_self(), s.name);
  return s.entry(s.context);
}
}  // namespace

SbThread SbThreadCreate(int64_t stack_size, SbThreadPriority priority, SbThreadAffinity affinity, bool joinable,
                        const char* name, SbThreadEntryPoint entry_point, void* context) {
  (void)priority; (void)affinity;
  pthread_attr_t a;
  pthread_attr_init(&a);
  if (stack_size > 0) pthread_attr_setstacksize(&a, stack_size < 65536 ? 65536 : stack_size);
  pthread_attr_setdetachstate(&a, joinable ? PTHREAD_CREATE_JOINABLE : PTHREAD_CREATE_DETACHED);
  auto* s = new ThreadStart{entry_point, context, {0}};
  if (name) snprintf(s->name, sizeof s->name, "%s", name);
  pthread_t t;
  int r = pthread_create(&t, &a, ThreadTrampoline, s);
  pthread_attr_destroy(&a);
  if (r != 0) { delete s; return kSbThreadInvalid; }
  return reinterpret_cast<SbThread>(t);
}
bool SbThreadJoin(SbThread thread, void** out_return) {
  return pthread_join(reinterpret_cast<pthread_t>(thread), out_return) == 0;
}
void SbThreadDetach(SbThread thread) { pthread_detach(reinterpret_cast<pthread_t>(thread)); }
void SbThreadYield() { sched_yield(); }
void SbThreadSleep(int64_t duration) {
  if (duration <= 0) return;
  struct timespec ts = {static_cast<time_t>(duration / 1000000), static_cast<long>((duration % 1000000) * 1000)};
  while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {}
}
SbThread SbThreadGetCurrent() { return reinterpret_cast<SbThread>(pthread_self()); }
SbThreadId SbThreadGetId() { return static_cast<SbThreadId>(syscall(SYS_gettid)); }
bool SbThreadIsEqual(SbThread a, SbThread b) {
  return pthread_equal(reinterpret_cast<pthread_t>(a), reinterpret_cast<pthread_t>(b));
}
void SbThreadGetName(char* buffer, int buffer_size) {
  if (pthread_getname_np(pthread_self(), buffer, buffer_size) != 0 && buffer_size > 0) buffer[0] = 0;
}
void SbThreadSetName(const char* name) {
  char n[16];
  snprintf(n, sizeof n, "%s", name);
  pthread_setname_np(pthread_self(), n);
}
SbThreadLocalKey SbThreadCreateLocalKey(SbThreadLocalDestructor destructor) {
  auto* k = new SbThreadLocalKeyPrivate;
  if (pthread_key_create(&k->key, destructor) != 0) { delete k; return kSbThreadLocalKeyInvalid; }
  return k;
}
void SbThreadDestroyLocalKey(SbThreadLocalKey key) {
  if (!key) return;
  pthread_key_delete(key->key);
  delete key;
}
void* SbThreadGetLocalValue(SbThreadLocalKey key) { return key ? pthread_getspecific(key->key) : nullptr; }
bool SbThreadSetLocalValue(SbThreadLocalKey key, void* value) {
  return key && pthread_setspecific(key->key, value) == 0;
}

// ---------------------------------------------------------------- files
struct SbFilePrivate { int fd; };

SbFile SbFileOpen(const char* path, int flags, bool* out_created, SbFileError* out_error) {
  int of = 0;
  if (flags & kSbFileCreateAlways) of |= O_CREAT | O_TRUNC;
  else if (flags & kSbFileCreateOnly) of |= O_CREAT | O_EXCL;
  else if (flags & kSbFileOpenAlways) of |= O_CREAT;
  else if (flags & kSbFileOpenTruncated) of |= O_TRUNC;
  if ((flags & kSbFileRead) && (flags & kSbFileWrite)) of |= O_RDWR;
  else if (flags & kSbFileWrite) of |= O_WRONLY;
  else of |= O_RDONLY;
  bool existed = (flags & kSbFileOpenAlways) && access(path, F_OK) == 0;
  int fd = open(path, of | O_CLOEXEC, 0600);
  if (out_created) *out_created = fd >= 0 && (flags & (kSbFileCreateAlways | kSbFileCreateOnly) || ((flags & kSbFileOpenAlways) && !existed));
  if (fd < 0) {
    if (out_error)
      *out_error = errno == ENOENT ? kSbFileErrorNotFound : errno == EEXIST ? kSbFileErrorExists
                 : errno == EACCES ? kSbFileErrorAccessDenied : errno == EMFILE ? kSbFileErrorTooManyOpened
                 : errno == ENOSPC ? kSbFileErrorNoSpace : errno == ENOTDIR ? kSbFileErrorNotADirectory
                 : kSbFileErrorFailed;
    return kSbFileInvalid;
  }
  if (out_error) *out_error = kSbFileOk;
  return new SbFilePrivate{fd};
}
bool SbFileClose(SbFile f) {
  if (!f) return false;
  bool ok = close(f->fd) == 0;
  delete f;
  return ok;
}
int64_t SbFileSeek(SbFile f, SbFileWhence whence, int64_t offset) {
  return f ? lseek64(f->fd, offset, whence == kSbFileFromBegin ? SEEK_SET : whence == kSbFileFromCurrent ? SEEK_CUR : SEEK_END) : -1;
}
int SbFileRead(SbFile f, char* data, int size) {
  if (!f || size < 0) return -1;
  int done = 0;
  while (done < size) {
    ssize_t r = read(f->fd, data + done, size - done);
    if (r < 0 && errno == EINTR) continue;
    if (r < 0) return done ? done : -1;
    if (r == 0) break;
    done += r;
  }
  return done;
}
int SbFileWrite(SbFile f, const char* data, int size) {
  if (!f || size < 0) return -1;
  int done = 0;
  while (done < size) {
    ssize_t r = write(f->fd, data + done, size - done);
    if (r < 0 && errno == EINTR) continue;
    if (r < 0) return done ? done : -1;
    done += r;
  }
  return done;
}
bool SbFileTruncate(SbFile f, int64_t length) { return f && ftruncate64(f->fd, length) == 0; }
bool SbFileFlush(SbFile f) { return f && fsync(f->fd) == 0; }
static void FillInfo(const struct stat64& st, SbFileInfo* info) {
  info->size = st.st_size;
  info->is_directory = S_ISDIR(st.st_mode);
  info->is_symbolic_link = S_ISLNK(st.st_mode);
  info->last_modified = PosixToSbTime(st.st_mtime, 0);
  info->last_accessed = PosixToSbTime(st.st_atime, 0);
  info->creation_time = PosixToSbTime(st.st_ctime, 0);
}
bool SbFileGetInfo(SbFile f, SbFileInfo* out_info) {
  struct stat64 st;
  if (!f || fstat64(f->fd, &st) != 0) return false;
  FillInfo(st, out_info);
  return true;
}
bool SbFileGetPathInfo(const char* path, SbFileInfo* out_info) {
  struct stat64 st;
  if (stat64(path, &st) != 0) return false;
  FillInfo(st, out_info);
  return true;
}
bool SbFileDelete(const char* path) {
  struct stat st;
  if (lstat(path, &st) != 0) return false;
  return (S_ISDIR(st.st_mode) ? rmdir(path) : unlink(path)) == 0;
}
bool SbFileExists(const char* path) { return access(path, F_OK) == 0; }
bool SbFileAtomicReplace(const char* path, const char* data, int64_t data_size) {
  std::string tmp = std::string(path) + ".tmp";
  int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  if (fd < 0) return false;
  bool ok = true;
  for (int64_t done = 0; ok && done < data_size;) {
    ssize_t r = write(fd, data + done, data_size - done);
    if (r < 0 && errno == EINTR) continue;
    ok = r > 0;
    done += r > 0 ? r : 0;
  }
  ok = ok && fsync(fd) == 0;
  close(fd);
  ok = ok && rename(tmp.c_str(), path) == 0;
  if (!ok) unlink(tmp.c_str());
  return ok;
}

// ---------------------------------------------------------------- directories
struct SbDirectoryPrivate { DIR* dir; };
SbDirectory SbDirectoryOpen(const char* path, SbFileError* out_error) {
  DIR* d = opendir(path);
  if (!d) {
    if (out_error) *out_error = errno == ENOENT ? kSbFileErrorNotFound : errno == ENOTDIR ? kSbFileErrorNotADirectory : kSbFileErrorFailed;
    return kSbDirectoryInvalid;
  }
  if (out_error) *out_error = kSbFileOk;
  return new SbDirectoryPrivate{d};
}
bool SbDirectoryClose(SbDirectory d) {
  if (!d) return false;
  bool ok = closedir(d->dir) == 0;
  delete d;
  return ok;
}
bool SbDirectoryGetNext(SbDirectory d, char* out_entry, size_t out_entry_size) {
  if (!d || !out_entry || out_entry_size < static_cast<size_t>(kSbFileMaxName)) return false;
  while (struct dirent* e = readdir(d->dir)) {
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    snprintf(out_entry, out_entry_size, "%s", e->d_name);
    return true;
  }
  return false;
}
bool SbDirectoryCreate(const char* path) {
  struct stat st;
  if (mkdir(path, 0700) == 0) return true;
  return errno == EEXIST && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

// ---------------------------------------------------------------- user + storage
struct SbUserPrivate { int id; };
static SbUserPrivate g_user = {1};
SbUser SbUserGetCurrent() { return &g_user; }

struct SbStorageRecordPrivate { std::string path; std::vector<char> data; };
static std::string RecordPath(const char* name) {
  return Join(Join(g_sb_paths.data, "storage"), (name && *name) ? name : "default") + ".storage";
}
SbStorageRecord SbStorageOpenRecord(SbUser user, const char* name) {
  if (!user) return kSbStorageInvalidRecord;
  auto* r = new SbStorageRecordPrivate{RecordPath(name), {}};
  if (FILE* f = fopen(r->path.c_str(), "rb")) {
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) r->data.insert(r->data.end(), buf, buf + n);
    fclose(f);
  }
  return r;
}
bool SbStorageCloseRecord(SbStorageRecord r) { delete r; return r != nullptr; }
int64_t SbStorageGetRecordSize(SbStorageRecord r) { return r ? static_cast<int64_t>(r->data.size()) : -1; }
int64_t SbStorageReadRecord(SbStorageRecord r, char* out_data, int64_t data_size) {
  if (!r) return -1;
  int64_t n = std::min<int64_t>(data_size, r->data.size());
  memcpy(out_data, r->data.data(), n);
  return n;
}
bool SbStorageWriteRecord(SbStorageRecord r, const char* data, int64_t data_size) {
  if (!r) return false;
  if (!SbFileAtomicReplace(r->path.c_str(), data, data_size)) return false;
  r->data.assign(data, data + data_size);
  return true;
}
bool SbStorageDeleteRecord(SbUser user, const char* name) {
  return user && unlink(RecordPath(name).c_str()) == 0;
}

// ---------------------------------------------------------------- system
bool SbSystemGetPath(SbSystemPathId id, char* out_path, int path_size) {
  std::string p;
  switch (id) {
    case kSbSystemPathContentDirectory: p = g_sb_paths.content; break;
    case kSbSystemPathCacheDirectory: p = Join(g_sb_paths.data, "cache"); break;
    case kSbSystemPathDebugOutputDirectory: p = Join(g_sb_paths.data, "log"); break;
    case kSbSystemPathFontDirectory: p = Join(g_sb_paths.content, "fonts"); break;
    case kSbSystemPathFontConfigurationDirectory: p = Join(g_sb_paths.content, "fonts"); break;
    case kSbSystemPathTempDirectory: p = Join(g_sb_paths.data, "tmp"); break;
    case kSbSystemPathStorageDirectory: p = Join(g_sb_paths.data, "storage"); break;
    case kSbSystemPathExecutableFile: {
      char buf[4096];
      ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
      if (n <= 0) return false;
      p.assign(buf, n);
      break;
    }
    default: return false;
  }
  if (!out_path || path_size <= static_cast<int>(p.size())) return false;
  memcpy(out_path, p.c_str(), p.size() + 1);
  SbPlatformNoteCall("SbSystemGetPath", p.c_str());
  return true;
}

bool SbSystemGetProperty(SbSystemPropertyId id, char* out_value, int value_length) {
  const char* v = nullptr;
  switch (id) {
    case kSbSystemPropertyChipsetModelNumber: v = "APQ8060"; break;
    case kSbSystemPropertyFirmwareVersion: v = g_sb_paths.firmware.empty() ? "3.0.5" : g_sb_paths.firmware.c_str(); break;
    case kSbSystemPropertyFriendlyName: v = "HP TouchPad"; break;
    case kSbSystemPropertyManufacturerName: v = "HP"; break;
    case kSbSystemPropertyModelName: v = "TouchPad"; break;
    case kSbSystemPropertyModelYear: v = "2011"; break;
    case kSbSystemPropertySystemIntegratorName: v = "vitayt"; break;
    case kSbSystemPropertyPlatformName: v = "Linux armv7l; webOS"; break;
    case kSbSystemPropertyDeviceType: v = "OTT"; break;
    default: return false;  // certification scope, API keys, advertising ID: none
  }
  if (!out_value || value_length <= static_cast<int>(strlen(v))) return false;
  strcpy(out_value, v);
  return true;
}
bool SbSystemHasCapability(SbSystemCapabilityId) { return false; }
const char* SbSystemGetLocaleId() {
  const char* l = getenv("LANG");
  return (l && *l && strcmp(l, "C") != 0) ? l : "en_US";
}
int SbSystemGetNumberOfProcessors() { return static_cast<int>(sysconf(_SC_NPROCESSORS_ONLN)); }
int64_t SbSystemGetTotalCPUMemory() { return g_sb_paths.cpu_memory_budget; }
int64_t SbSystemGetUsedCPUMemory() {
  FILE* f = fopen("/proc/self/statm", "r");
  long pages = 0, rss = 0;
  if (f) { if (fscanf(f, "%ld %ld", &pages, &rss) != 2) rss = 0; fclose(f); }
  return int64_t(rss) * 4096;
}
int64_t SbSystemGetTotalGPUMemory() { return 0; }
int64_t SbSystemGetUsedGPUMemory() { return 0; }
bool SbSystemNetworkIsDisconnected() { return false; }
void SbSystemGetRandomData(void* out_buffer, int buffer_size) {
  static int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
  uint8_t* p = static_cast<uint8_t*>(out_buffer);
  while (buffer_size > 0) {
    ssize_t r = read(fd, p, buffer_size);
    if (r < 0 && errno == EINTR) continue;
    if (r <= 0) abort();
    p += r;
    buffer_size -= r;
  }
}
uint64_t SbSystemGetRandomUInt64() {
  uint64_t v;
  SbSystemGetRandomData(&v, sizeof v);
  return v;
}
SbSystemError SbSystemGetLastError() { return errno; }
void SbSystemClearLastError() { errno = 0; }
int SbSystemGetErrorString(SbSystemError error, char* out_string, int string_length) {
  const char* s = strerror(error);
  if (out_string && string_length > 0) snprintf(out_string, string_length, "%s", s);
  return static_cast<int>(strlen(s));
}
int SbSystemGetStack(void** out_stack, int stack_size) { (void)out_stack; (void)stack_size; return 0; }
bool SbSystemSymbolize(const void* address, char* out_buffer, int buffer_size) {
  (void)address; (void)out_buffer; (void)buffer_size;
  return false;
}
void SbSystemBreakIntoDebugger() {
  SbPlatformNoteCall("SbSystemBreakIntoDebugger", "abort");
  fflush(nullptr);
  abort();
}
bool SbSystemRaisePlatformError(SbSystemPlatformErrorType type, SbSystemPlatformErrorCallback callback, void* user_data) {
  (void)callback; (void)user_data;
  char b[32];
  snprintf(b, sizeof b, "type=%d", type);
  SbPlatformNoteCall("SbSystemRaisePlatformError", b);
  return false;
}
void SbSystemRequestStop(int error_level) {
  char b[32];
  snprintf(b, sizeof b, "error_level=%d", error_level);
  SbPlatformNoteCall("SbSystemRequestStop", b);
  SbPlatformRequestStop(error_level);
}
void SbSystemRequestConceal() { SbPlatformNoteCall("SbSystemRequestConceal", ""); }
void SbSystemRequestFreeze() { SbPlatformNoteCall("SbSystemRequestFreeze", ""); }
void SbSystemHideSplashScreen() { SbPlatformNoteCall("SbSystemHideSplashScreen", ""); }
bool SbSystemSupportsResume() { return false; }
const void* SbSystemGetExtension(const char* name) {
  SbPlatformNoteCall("SbSystemGetExtension", name ? name : "(null)");
  // Log every extension asked for: each is a hook a full port may implement.
  fprintf(stdout, "INFO   %-30s %s\n", "extension_requested", name ? name : "(null)");
  return nullptr;
}
bool SbSystemSignWithCertificationSecretKey(const uint8_t*, size_t, uint8_t*, size_t) { return false; }

// ---------------------------------------------------------------- CPU features
bool SbCPUFeaturesGet(SbCPUFeatures* f) {
  memset(f, 0, sizeof *f);
  f->architecture = kSbCPUFeaturesArchitectureArm;
  f->brand = "Qualcomm Scorpion (APQ8060)";
  f->icache_line_size = 32;
  f->dcache_line_size = 32;
  f->has_fpu = true;
  f->hwcap = static_cast<uint32_t>(getauxval(AT_HWCAP));
  f->hwcap2 = static_cast<uint32_t>(getauxval(AT_HWCAP2));
  // HWCAP bits from linux/arch/arm/include/uapi/asm/hwcap.h
  f->arm.has_neon = f->hwcap & (1 << 12);
  f->arm.has_thumb2 = true;  // ARMv7-A
  f->arm.has_vfp = f->hwcap & (1 << 6);
  f->arm.has_vfp3 = f->hwcap & (1 << 13);
  f->arm.has_vfp4 = f->hwcap & (1 << 16);
  f->arm.has_vfp3_d32 = f->hwcap & (1 << 19);
  f->arm.has_idiva = f->hwcap & (1 << 17);
  f->arm.architecture_generation = 7;
  f->mips_arch.has_msa = false;
  f->x86.vendor = "";
  return true;
}
}  // extern "C"

// ---------------------------------------------------------------- socket waiter
// Socket-less waiter: blocks until the timeout or a WakeUp. Enough for
// Cobalt's network thread to idle properly in a spike without real sockets.
// (A full port backs this with epoll + eventfd, both verified by S1.)
struct SbSocketWaiterPrivate {
  pthread_mutex_t mu;
  pthread_cond_t cv;
  bool woken;
};
extern "C" {
SbSocketWaiter SbSocketWaiterCreate() {
  auto* w = new SbSocketWaiterPrivate;
  pthread_mutex_init(&w->mu, nullptr);
  pthread_condattr_t a;
  pthread_condattr_init(&a);
  pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
  pthread_cond_init(&w->cv, &a);
  pthread_condattr_destroy(&a);
  w->woken = false;
  SbPlatformNoteCall("SbSocketWaiterCreate", "socket-less waiter");
  return w;
}
bool SbSocketWaiterDestroy(SbSocketWaiter w) {
  if (!w) return false;
  pthread_cond_destroy(&w->cv);
  pthread_mutex_destroy(&w->mu);
  delete w;
  return true;
}
SbSocketWaiterResult SbSocketWaiterWaitTimed(SbSocketWaiter w, int64_t duration) {
  if (!w) return kSbSocketWaiterResultInvalid;
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  if (duration < 0) duration = 0;
  int64_t ns = ts.tv_nsec + (duration % 1000000) * 1000;
  ts.tv_sec += duration / 1000000 + ns / 1000000000;
  ts.tv_nsec = ns % 1000000000;
  pthread_mutex_lock(&w->mu);
  int r = 0;
  while (!w->woken && r != ETIMEDOUT) r = pthread_cond_timedwait(&w->cv, &w->mu, &ts);
  bool woken = w->woken;
  w->woken = false;
  pthread_mutex_unlock(&w->mu);
  return woken ? kSbSocketWaiterResultWokenUp : kSbSocketWaiterResultTimedOut;
}
void SbSocketWaiterWait(SbSocketWaiter w) { SbSocketWaiterWaitTimed(w, int64_t(3600) * 1000000); }
void SbSocketWaiterWakeUp(SbSocketWaiter w) {
  if (!w) return;
  pthread_mutex_lock(&w->mu);
  w->woken = true;
  pthread_cond_signal(&w->cv);
  pthread_mutex_unlock(&w->mu);
}
}  // extern "C"

// ---------------------------------------------------------------- event loop
namespace {
struct Scheduled {
  SbEventId id;
  SbEventCallback cb;
  void* ctx;
  int64_t when;
};
pthread_mutex_t g_ev_mu = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t g_ev_cv;
std::multimap<int64_t, Scheduled> g_queue;
std::atomic<uint32_t> g_next_id{1};
std::atomic<bool> g_stop{false};
std::atomic<int> g_stop_level{0};
pthread_once_t g_ev_once = PTHREAD_ONCE_INIT;
void EvInit() {
  pthread_condattr_t a;
  pthread_condattr_init(&a);
  pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
  pthread_cond_init(&g_ev_cv, &a);
}
}  // namespace

extern "C" SbEventId SbEventSchedule(SbEventCallback callback, void* context, int64_t delay) {
  pthread_once(&g_ev_once, EvInit);
  SbEventId id = g_next_id++;
  int64_t when = SbTimeGetMonotonicNow() + (delay > 0 ? delay : 0);
  pthread_mutex_lock(&g_ev_mu);
  g_queue.emplace(when, Scheduled{id, callback, context, when});
  pthread_cond_signal(&g_ev_cv);
  pthread_mutex_unlock(&g_ev_mu);
  return id;
}

extern "C" void SbEventCancel(SbEventId event_id) {
  pthread_mutex_lock(&g_ev_mu);
  for (auto it = g_queue.begin(); it != g_queue.end(); ++it)
    if (it->second.id == event_id) { g_queue.erase(it); break; }
  pthread_mutex_unlock(&g_ev_mu);
}

void SbPlatformRequestStop(int level) {
  pthread_once(&g_ev_once, EvInit);
  g_stop_level = level;
  g_stop = true;
  pthread_mutex_lock(&g_ev_mu);
  pthread_cond_signal(&g_ev_cv);
  pthread_mutex_unlock(&g_ev_mu);
}

// Runs scheduled callbacks on the calling (main) thread until stop or deadline.
// Returns number of callbacks dispatched; *stopped tells whether Cobalt asked to stop.
long SbPlatformRunEventLoop(int64_t run_until_monotonic, bool* stopped, int* stop_level) {
  pthread_once(&g_ev_once, EvInit);
  long dispatched = 0;
  pthread_mutex_lock(&g_ev_mu);
  while (!g_stop) {
    int64_t now = SbTimeGetMonotonicNow();
    if (now >= run_until_monotonic) break;
    if (!g_queue.empty() && g_queue.begin()->first <= now) {
      Scheduled s = g_queue.begin()->second;
      g_queue.erase(g_queue.begin());
      pthread_mutex_unlock(&g_ev_mu);
      s.cb(s.ctx);
      dispatched++;
      pthread_mutex_lock(&g_ev_mu);
      continue;
    }
    int64_t wake = g_queue.empty() ? run_until_monotonic : std::min(run_until_monotonic, g_queue.begin()->first);
    struct timespec ts = {static_cast<time_t>(wake / 1000000), static_cast<long>((wake % 1000000) * 1000)};
    pthread_cond_timedwait(&g_ev_cv, &g_ev_mu, &ts);
  }
  pthread_mutex_unlock(&g_ev_mu);
  *stopped = g_stop;
  *stop_level = g_stop_level;
  return dispatched;
}
