/* Shared helpers for the TouchPad feasibility spikes.
 *
 * A launcher-launched PDK app's stdout/stderr go nowhere, so every spike
 * redirects both to /media/internal/ytspike-<name>.log (override the directory
 * with YTSPIKE_LOGDIR, e.g. when running under qemu on the host) before doing
 * anything that can fail.
 *
 * Log line formats (grep-friendly):
 *   [   1234.5] free text
 *   INFO   <key> <value>
 *   RESULT <key> PASS|FAIL <detail>
 */
#ifndef YTSPIKE_SPIKE_H
#define YTSPIKE_SPIKE_H

#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifdef __cplusplus
extern "C" {
#endif

static inline double spike_now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static double g_spike_t0;
static int g_spike_fail_count;

#define LOG(...)                                                  \
  do {                                                            \
    printf("[%9.1f] ", spike_now_ms() - g_spike_t0);              \
    printf(__VA_ARGS__);                                          \
    printf("\n");                                                 \
    fflush(stdout);                                               \
  } while (0)

#define INFO(key, ...)                                            \
  do {                                                            \
    printf("INFO   %-30s ", key);                                 \
    printf(__VA_ARGS__);                                          \
    printf("\n");                                                 \
    fflush(stdout);                                               \
  } while (0)

#define RESULT(key, ok, ...)                                      \
  do {                                                            \
    int ok_ = (ok);                                               \
    if (!ok_) g_spike_fail_count++;                               \
    printf("RESULT %-30s %s  ", key, ok_ ? "PASS" : "FAIL");      \
    printf(__VA_ARGS__);                                          \
    printf("\n");                                                 \
    fflush(stdout);                                               \
  } while (0)

/* Redirect stdout/stderr to the spike log. Call first thing in main(). */
static inline void spike_log_open(const char* name) {
  g_spike_t0 = spike_now_ms();
  const char* dir = getenv("YTSPIKE_LOGDIR");
  if (!dir || !*dir) dir = "/media/internal";
  char path[PATH_MAX];
  snprintf(path, sizeof(path), "%s/ytspike-%s.log", dir, name);
  int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd >= 0) {
    dup2(fd, 1);
    dup2(fd, 2);
    close(fd);
  }
  setvbuf(stdout, NULL, _IOLBF, 0);
  setvbuf(stderr, NULL, _IONBF, 0);
  LOG("ytspike %s log: %s (built " __DATE__ " " __TIME__ ")", name, path);
}

/* Force the log to storage (used before steps that may get us killed). */
static inline void spike_sync(void) {
  fflush(stdout);
  fsync(1);
}

/* chdir to the directory holding our own binary (the app dir on device). */
static inline void spike_chdir_self(void) {
  /* Host runs under qemu set YTSPIKE_LOGDIR; there /proc/self/exe is qemu
   * itself, so stay in the current directory. */
  if (getenv("YTSPIKE_LOGDIR")) return;
  char exe[PATH_MAX];
  ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
  if (n > 0) {
    exe[n] = 0;
    if (chdir(dirname(exe)) != 0) LOG("chdir(%s) failed: %s", exe, strerror(errno));
  }
}

/* Print the first line of a file matching a prefix (e.g. /proc/meminfo). */
static inline void spike_log_file_lines(const char* path, const char* const* prefixes, int n) {
  FILE* f = fopen(path, "r");
  if (!f) { LOG("cannot open %s: %s", path, strerror(errno)); return; }
  char line[512];
  while (fgets(line, sizeof(line), f)) {
    line[strcspn(line, "\n")] = 0;
    for (int i = 0; i < n; i++) {
      if (!prefixes || strncmp(line, prefixes[i], strlen(prefixes[i])) == 0) {
        INFO(path, "%s", line);
        break;
      }
    }
    if (!prefixes && n == 0) INFO(path, "%s", line);
  }
  fclose(f);
}

static inline long spike_meminfo_kb(const char* key) {
  FILE* f = fopen("/proc/meminfo", "r");
  if (!f) return -1;
  char line[256];
  long v = -1;
  size_t kl = strlen(key);
  while (fgets(line, sizeof(line), f)) {
    if (strncmp(line, key, kl) == 0 && line[kl] == ':') { v = atol(line + kl + 1); break; }
  }
  fclose(f);
  return v;
}

static inline long spike_self_status_kb(const char* key) {
  FILE* f = fopen("/proc/self/status", "r");
  if (!f) return -1;
  char line[256];
  long v = -1;
  size_t kl = strlen(key);
  while (fgets(line, sizeof(line), f)) {
    if (strncmp(line, key, kl) == 0 && line[kl] == ':') { v = atol(line + kl + 1); break; }
  }
  fclose(f);
  return v;
}

static inline int spike_finish(void) {
  LOG("done: %d failure(s)", g_spike_fail_count);
  INFO("summary.failures", "%d", g_spike_fail_count);
  spike_sync();
  return g_spike_fail_count ? 1 : 0;
}

#ifdef __cplusplus
}
#endif
#endif
