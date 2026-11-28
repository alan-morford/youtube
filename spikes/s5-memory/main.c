/* S5 memory: how much RAM can a PDK app actually use before webOS reaps it?
 *
 * Allocates and touches memory in 25 MB steps (up to 900 MB), fsync'ing the
 * log after every step. When LunaSysMgr kills the app for exceeding its
 * requiredMemory quota (or the kernel OOM-kills it), the last "step" line in
 * /media/internal/ytspike-<name>.log is the ceiling. Built twice with
 * requiredMemory 256 and 512 (apps ...s5m256 / ...s5m512).
 *
 * After the run, also check: grep -i -E 'restriction|childProcessDied|oom' /var/log/messages
 */
#include "spike.h"

#include <stdint.h>
#include <sys/mman.h>

#define STEP_MB 25
#define MAX_MB 900

int main(void) {
  spike_log_open(SPIKE_NAME);
  INFO("appinfo.requiredMemory", "%d MB", SPIKE_REQ_MEM);
  const char* keys[] = {"MemTotal", "MemFree", "Buffers", "Cached", "SwapTotal", "SwapFree"};
  spike_log_file_lines("/proc/meminfo", keys, 6);
  {
    FILE* f = fopen("/proc/self/oom_adj", "r");
    int adj = 0;
    if (f) { if (fscanf(f, "%d", &adj) != 1) adj = -999; fclose(f); }
    INFO("oom_adj", "%d", adj);
  }
  LOG("columns: step allocated_MB VmRSS_kB MemFree_kB Cached_kB");
  spike_sync();

  int reached = 0;
  for (int mb = STEP_MB; mb <= (getenv("S5_MAX_MB") ? atoi(getenv("S5_MAX_MB")) : MAX_MB); mb += STEP_MB) {
    size_t sz = (size_t)STEP_MB << 20;
    uint8_t* p = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) {
      RESULT("mem.mmap_step", 0, "mmap failed at %d MB: %s", mb, strerror(errno));
      break;
    }
    for (size_t i = 0; i < sz; i += 4096) p[i] = (uint8_t)(i >> 12);  /* touch every page */
    printf("step %4d MB  VmRSS=%ld  MemFree=%ld  Cached=%ld\n", mb, spike_self_status_kb("VmRSS"),
           spike_meminfo_kb("MemFree"), spike_meminfo_kb("Cached"));
    spike_sync();
    reached = mb;
    usleep(250 * 1000);  /* give LunaSysMgr's memory watcher a chance to act */
  }
  INFO("mem.max_reached_MB", "%d", reached);
  RESULT("mem.reached_400MB", reached >= 400, "survived to %d MB without being reaped", reached);
  LOG("holding allocation for 15 s");
  spike_sync();
  sleep(getenv("S5_MAX_MB") ? 0 : 15);
  return spike_finish();
}
