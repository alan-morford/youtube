// Import resolution for libcobalt.so: real implementations from
// starboard_core.cc, everything else bound to a generic logging stub.
//
// A generic stub returns uint64_t 0. Under the ARM EABI (softfp) every
// Starboard return type used here (bool, int, int64_t, pointers, enums,
// float/double in core registers) comes back in r0/r1, so "all zero" is a
// well-formed false / 0 / nullptr / kSb*Invalid for each of them.
#include <pthread.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <string>
#include <utility>
#include <vector>

#include "sb_platform.h"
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

namespace {

struct Entry { const char* name; void* addr; };

#define F(n) {#n, (void*)(&n)}  // C cast: also drops const on data imports
const Entry kReal[] = {
    F(SbLog), F(SbLogRaw), F(SbLogRawFormat), F(SbLogFormat), F(SbLogFlush),
    F(SbStringFormat), F(SbStringFormatWide), F(SbStringScan),
    F(SbMemoryAllocate), F(SbMemoryReallocate), F(SbMemoryAllocateAligned), F(SbMemoryDeallocate),
    F(SbMemoryMap), F(SbMemoryUnmap), F(SbMemoryProtect),
    F(SbTimeGetNow), F(SbTimeGetMonotonicNow), F(SbTimeGetMonotonicThreadNow),
    F(SbTimeZoneGetCurrent), F(SbTimeZoneGetName),
    F(SbMutexCreate), F(SbMutexDestroy), F(SbMutexAcquire), F(SbMutexAcquireTry), F(SbMutexRelease),
    F(SbConditionVariableCreate), F(SbConditionVariableDestroy), F(SbConditionVariableWait),
    F(SbConditionVariableWaitTimed), F(SbConditionVariableBroadcast), F(SbConditionVariableSignal),
    F(SbOnce),
    F(SbThreadCreate), F(SbThreadJoin), F(SbThreadDetach), F(SbThreadYield), F(SbThreadSleep),
    F(SbThreadGetCurrent), F(SbThreadGetId), F(SbThreadIsEqual), F(SbThreadGetName), F(SbThreadSetName),
    F(SbThreadCreateLocalKey), F(SbThreadDestroyLocalKey), F(SbThreadGetLocalValue), F(SbThreadSetLocalValue),
    F(SbFileOpen), F(SbFileClose), F(SbFileSeek), F(SbFileRead), F(SbFileWrite), F(SbFileTruncate),
    F(SbFileFlush), F(SbFileGetInfo), F(SbFileGetPathInfo), F(SbFileDelete), F(SbFileExists),
    F(SbFileAtomicReplace),
    F(SbDirectoryOpen), F(SbDirectoryClose), F(SbDirectoryGetNext), F(SbDirectoryCreate),
    F(SbUserGetCurrent),
    F(SbStorageOpenRecord), F(SbStorageCloseRecord), F(SbStorageGetRecordSize), F(SbStorageReadRecord),
    F(SbStorageWriteRecord), F(SbStorageDeleteRecord),
    F(SbSystemGetPath), F(SbSystemGetProperty), F(SbSystemHasCapability), F(SbSystemGetLocaleId),
    F(SbSystemGetNumberOfProcessors), F(SbSystemGetTotalCPUMemory), F(SbSystemGetUsedCPUMemory),
    F(SbSystemGetTotalGPUMemory), F(SbSystemGetUsedGPUMemory), F(SbSystemNetworkIsDisconnected),
    F(SbSystemGetRandomData), F(SbSystemGetRandomUInt64), F(SbSystemGetLastError), F(SbSystemClearLastError),
    F(SbSystemGetErrorString), F(SbSystemGetStack), F(SbSystemSymbolize), F(SbSystemBreakIntoDebugger),
    F(SbSystemRaisePlatformError), F(SbSystemRequestStop), F(SbSystemRequestConceal), F(SbSystemRequestFreeze),
    F(SbSystemHideSplashScreen), F(SbSystemSupportsResume), F(SbSystemGetExtension),
    F(SbSystemSignWithCertificationSecretKey),
    F(SbCPUFeaturesGet), F(SbEventSchedule), F(SbEventCancel),
    F(SbSocketWaiterCreate), F(SbSocketWaiterDestroy), F(SbSocketWaiterWait), F(SbSocketWaiterWaitTimed),
    F(SbSocketWaiterWakeUp),
    // data imports
    F(kSbFileMaxName), F(kSbFileMaxPath), F(kSbFileSepChar), F(kSbFileSepString), F(kSbFileAltSepChar),
    F(kSbMaxSystemPathCacheDirectorySize), F(kSbMaxThreadNameLength), F(kSbMaxThreads), F(kSbMemoryPageSize),
    F(kSbNetworkReceiveBufferSize), F(kSbPathSepChar), F(kSbPreferredRgbaByteOrder),
};
#undef F

// ---- call accounting (stubs + noted real calls) ----
constexpr int kMaxSlots = 256;
struct Slot {
  const char* name = nullptr;
  std::atomic<long> calls{0};
  std::atomic<int64_t> first_us{0};
  bool stub = false;
};
Slot g_slots[kMaxSlots];
std::atomic<int> g_nslots{0};
pthread_mutex_t g_slot_mu = PTHREAD_MUTEX_INITIALIZER;
int64_t g_t0 = SbTimeGetMonotonicNow();

int SlotFor(const char* name, bool stub) {
  int n = g_nslots.load();
  for (int i = 0; i < n; i++)
    if (!strcmp(g_slots[i].name, name)) return i;
  pthread_mutex_lock(&g_slot_mu);
  n = g_nslots.load();
  for (int i = 0; i < n; i++)
    if (!strcmp(g_slots[i].name, name)) { pthread_mutex_unlock(&g_slot_mu); return i; }
  int i = n < kMaxSlots ? n : kMaxSlots - 1;
  g_slots[i].name = strdup(name);
  g_slots[i].stub = stub;
  g_nslots = i + 1;
  pthread_mutex_unlock(&g_slot_mu);
  return i;
}

std::atomic<int> g_last_stub{-1};

void Hit(int i, const char* detail) {
  if (g_slots[i].stub) g_last_stub = i;
  long c = ++g_slots[i].calls;
  int64_t zero = 0;
  g_slots[i].first_us.compare_exchange_strong(zero, SbTimeGetMonotonicNow() - g_t0);
  if (c <= 3)
    fprintf(stderr, "[%s +%.3fs] %s%s%s%s\n", g_slots[i].stub ? "stub" : "note",
            (SbTimeGetMonotonicNow() - g_t0) / 1e6, g_slots[i].name, detail && *detail ? " (" : "",
            detail ? detail : "", detail && *detail ? ")" : "");
  else if (c == 4)
    fprintf(stderr, "[%s] %s: further calls counted silently\n", g_slots[i].stub ? "stub" : "note", g_slots[i].name);
}

// One distinct function per stub slot so each knows its name.
template <int N>
uint64_t Stub() {
  Hit(N, nullptr);
  return 0;
}
template <int... I>
constexpr std::array<void*, sizeof...(I)> MakeStubs(std::integer_sequence<int, I...>) {
  return {reinterpret_cast<void*>(&Stub<I>)...};
}
const auto kStubs = MakeStubs(std::make_integer_sequence<int, kMaxSlots>{});

}  // namespace

void SbPlatformNoteCall(const char* api, const char* detail) { Hit(SlotFor(api, false), detail); }

void* SbPlatformResolve(const char* name, bool* is_stub) {
  for (const auto& e : kReal)
    if (!strcmp(e.name, name)) { *is_stub = false; return e.addr; }
  if (!strncmp(name, "kSb", 3)) { *is_stub = false; return nullptr; }  // unknown data import: fail loudly
  *is_stub = true;
  int slot = SlotFor(name, true);
  return kStubs[slot];
}

long SbPlatformCallCount(const char* name) {
  int n = g_nslots.load();
  for (int i = 0; i < n; i++)
    if (!strcmp(g_slots[i].name, name)) return g_slots[i].calls.load();
  return 0;
}

const char* SbPlatformLastStub() {
  int i = g_last_stub.load();
  return i >= 0 ? g_slots[i].name : "(none)";
}

void SbPlatformDumpCallSummary() {
  int n = g_nslots.load();
  std::vector<int> idx;
  for (int i = 0; i < n; i++) if (g_slots[i].calls) idx.push_back(i);
  std::sort(idx.begin(), idx.end(), [](int a, int b) { return g_slots[a].first_us < g_slots[b].first_us; });
  printf("---- Starboard calls observed (stubs + noted APIs), in order of first call ----\n");
  for (int i : idx)
    printf("CALL   %-44s %-4s first at %8.3fs  calls=%ld\n", g_slots[i].name, g_slots[i].stub ? "STUB" : "real",
           g_slots[i].first_us / 1e6, g_slots[i].calls.load());
  int never = 0;
  for (int i = 0; i < n; i++) if (g_slots[i].stub && !g_slots[i].calls) never++;
  printf("---- %d stubbed imports were never called ----\n", never);
  fflush(stdout);
}
