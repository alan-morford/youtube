// Shared declarations for the S3 Starboard shim. Pulls in Starboard 15's
// configuration with the SABI defines for Evergreen arm-softfp (see Makefile).
#pragma once

#include <stdint.h>

#include <string>

#include "starboard/configuration.h"

struct SbPlatformPaths {
  std::string content;   // Evergreen content dir (fonts/, ssl/, web/)
  std::string data;      // writable root: cache/, log/, tmp/, storage/
  std::string firmware;  // from /etc/palm-build-info
  int64_t cpu_memory_budget = 400ll << 20;
};
extern SbPlatformPaths g_sb_paths;

void SbPlatformInitPaths(const std::string& content_dir, const std::string& data_dir);

// Records a noteworthy Starboard call (milestones in the log summary).
void SbPlatformNoteCall(const char* api, const char* detail);

// Event loop (starboard_core.cc).
void SbPlatformRequestStop(int level);
long SbPlatformRunEventLoop(int64_t run_until_monotonic, bool* stopped, int* stop_level);

// Import resolution (stubs.cc): real implementation, else a logging stub.
void* SbPlatformResolve(const char* name, bool* is_stub);
void SbPlatformDumpCallSummary();
long SbPlatformCallCount(const char* name);  // stubs + noted APIs only
const char* SbPlatformLastStub();
