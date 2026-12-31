// Starts vitayt on LuneOS. Not used on webOS or in Lunacy.
//
// vitayt names the glibc 2.19 in its own folder as its loader and, by RPATH,
// for its libraries: webOS CE's is 2.8. LuneOS's SDL and PDL need glibc 2.34,
// so there it must run with the glibc they came with. No environment variable
// overrides an RPATH, but the loader has an option to ignore it, so this runs
// LuneOS's loader on vitayt with that option. pdk-run (through pdk.env) runs
// this in the app's place and has set LD_LIBRARY_PATH and LD_PRELOAD.
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define LIBSELFEXE "/usr/lib/libselfexe.so"

int main(int argc, char** argv) {
  const char* prefix = getenv("PDK_PREFIX");
  const char* sys = getenv("PDK_SYSROOT");
  const char* dir = getenv("PDK_APP_DIR");
  char sysroot[PATH_MAX], loader[PATH_MAX + 32], app[PATH_MAX], selfexe[PATH_MAX + 32], preload[4 * PATH_MAX];
  if (!dir) {
    fprintf(stderr, "start-luneos: PDK_APP_DIR is not set; run by pdk-run only\n");
    return 1;
  }
  if (sys) snprintf(sysroot, sizeof sysroot, "%s", sys);
  else snprintf(sysroot, sizeof sysroot, "%s/sysroot", prefix ? prefix : "/opt/pdk");
  snprintf(loader, sizeof loader, "%s/lib/ld-linux.so.3", sysroot);
  snprintf(app, sizeof app, "%s/vitayt", dir);

  // /proc/self/exe would be the loader; libselfexe makes it the app again.
  // pdk-run may have set this up for start-luneos already: name vitayt instead.
  snprintf(selfexe, sizeof selfexe, "%s" LIBSELFEXE, sysroot);
  if (access(selfexe, R_OK) == 0) {
    const char* old = getenv("LD_PRELOAD");
    setenv("PDK_SELF_EXE", app, 1);
    setenv("PDK_SELF_LOADER", loader, 1);
    if (!old || !strstr(old, LIBSELFEXE)) {
      snprintf(preload, sizeof preload, "%s%s%s", selfexe, old && *old ? ":" : "", old ? old : "");
      setenv("LD_PRELOAD", preload, 1);
    }
  }

  char** args = calloc(argc + 4, sizeof *args);
  int n = 0;
  if (!args) return 1;
  args[n++] = loader;
  args[n++] = "--inhibit-rpath";
  args[n++] = "";  // the main program's
  args[n++] = app;
  for (int i = 1; i < argc; i++) args[n++] = argv[i];
  execv(loader, args);
  perror(loader);
  return 127;
}
