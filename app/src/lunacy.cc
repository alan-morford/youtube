// Updating in Lunacy (webOS on Android). It has no Preware, but answers the
// request to open Preware with a package to install: it downloads and installs
// the package itself, as for its App Catalog. Its PDL has no service calls, so
// the request goes over the bus socket it gives every app (see also music.cc).
//
// An install there replaces the app's whole folder, and the sign-in with it
// (<app>/data). So before asking, the sign-in and settings are copied to
// <apps>/.com.youtube.touchpad-update, outside the app's folder but still
// private to Lunacy, and the new version takes them back when it starts.
#include <dirent.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <string>
#include <vector>

#include "platform.h"

namespace {

constexpr time_t kKeepSeconds = 3600;  // an update that hasn't happened by then won't

// <apps>/usr/palm/applications/<id> -> <apps>/.com.youtube.touchpad-update
std::string SavedDir(const std::string& app_dir) {
  std::string d = app_dir;
  for (int i = 0; i < 4; i++) {
    size_t slash = d.find_last_of('/');
    if (slash == std::string::npos || slash == 0) return "";
    d.erase(slash);
  }
  return d + "/.com.youtube.touchpad-update";
}

// The files of dir, not its folders.
std::vector<std::string> Files(const std::string& dir) {
  std::vector<std::string> out;
  DIR* d = opendir(dir.c_str());
  if (!d) return out;
  while (dirent* e = readdir(d)) {
    struct stat st;
    if (lstat((dir + "/" + e->d_name).c_str(), &st) == 0 && S_ISREG(st.st_mode)) out.push_back(e->d_name);
  }
  closedir(d);
  return out;
}

bool Copy(const std::string& from, const std::string& to) {
  int in = open(from.c_str(), O_RDONLY | O_CLOEXEC);
  if (in < 0) return false;
  int out = open(to.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  bool ok = out >= 0;
  char buf[16384];
  ssize_t n = 0;
  while (ok && (n = read(in, buf, sizeof buf)) > 0) ok = write(out, buf, n) == n;
  ok = ok && n == 0 && fsync(out) == 0;
  close(in);
  if (out >= 0 && close(out) != 0) ok = false;
  if (!ok) unlink(to.c_str());
  return ok;
}

// Only what SaveForUpdate put there.
void RemoveSaved(const std::string& dir) {
  unlink((dir + "/installed").c_str());
  for (auto& f : Files(dir + "/storage")) unlink((dir + "/storage/" + f).c_str());
  rmdir((dir + "/storage").c_str());
  for (auto& f : Files(dir)) unlink((dir + "/" + f).c_str());
  rmdir(dir.c_str());
}

// Tells one install of the app from the next, even of the same version.
std::string InstallMark(const std::string& app_dir) {
  struct stat st;
  if (stat((app_dir + "/appinfo.json").c_str(), &st) != 0) return "";
  return std::to_string((unsigned long long)st.st_ino) + " " + std::to_string((long long)st.st_ctim.tv_sec) + "." +
         std::to_string((long)st.st_ctim.tv_nsec);
}

bool SaveForUpdate() {
  std::string dir = SavedDir(g_cfg.app_dir), mark = InstallMark(g_cfg.app_dir);
  if (dir.empty() || mark.empty()) return false;
  RemoveSaved(dir);
  if (mkdir(dir.c_str(), 0700) != 0 || mkdir((dir + "/storage").c_str(), 0700) != 0) return false;
  for (auto& f : Files(g_cfg.data + "/storage"))
    if (!Copy(g_cfg.data + "/storage/" + f, dir + "/storage/" + f)) return false;
  for (const char* f : {"config.txt", "remote.txt"})
    if (access((g_cfg.data + "/" + f).c_str(), F_OK) == 0 && !Copy(g_cfg.data + "/" + f, dir + "/" + f)) return false;
  // Written last: without it the copy isn't used.
  FILE* m = fopen((dir + "/installed").c_str(), "w");
  if (!m) return false;
  bool ok = fputs(mark.c_str(), m) >= 0;
  return fclose(m) == 0 && ok;
}

std::string Quote(const std::string& s) {
  std::string o = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\') o += '\\';
    if (static_cast<unsigned char>(c) >= 0x20) o += c;
  }
  return o + "\"";
}

// One call on Lunacy's bus: a line of JSON out, a line back.
bool BusCall(const std::string& url, const std::string& payload, std::string* reply) {
  const char* path = getenv("LUNACY_BUS");
  const char* token = getenv("LUNACY_BUS_TOKEN");
  sockaddr_un addr = {};
  addr.sun_family = AF_UNIX;
  if (!path || !token || strlen(path) >= sizeof addr.sun_path) return false;
  strcpy(addr.sun_path, path);
  int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (s < 0) return false;
  timeval limit = {5, 0};
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
  setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof limit);
  std::string ask = "{\"token\":" + Quote(token) + ",\"url\":" + Quote(url) + ",\"payload\":" + Quote(payload) +
                    ",\"public\":true}\n";
  reply->clear();
  if (connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == 0 &&
      send(s, ask.data(), ask.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(ask.size())) {
    char buf[512];
    ssize_t n;
    while (reply->find('\n') == std::string::npos && reply->size() < 65536 && (n = recv(s, buf, sizeof buf, 0)) > 0)
      reply->append(buf, n);
  }
  close(s);
  return !reply->empty();
}

}  // namespace

bool LunacyInstall(const std::string& ipk_url) {
  if (!SaveForUpdate()) {
    PLOG("update: couldn't set the sign-in aside; not updating");
    RemoveSaved(SavedDir(g_cfg.app_dir));
    return false;
  }
  std::string payload = "{\"id\":\"org.webosinternals.preware\",\"params\":{\"type\":\"install\",\"file\":" +
                        Quote(ipk_url) + "}}";
  std::string reply;
  bool ok = BusCall("palm://com.palm.applicationManager/open", payload, &reply) &&
            reply.find("\"returnValue\":true") != std::string::npos;
  PLOG("update: Lunacy asked to install %s: %s", ipk_url.c_str(), reply.c_str());
  if (!ok) RemoveSaved(SavedDir(g_cfg.app_dir));
  return ok;
}

void LunacyRestoreAfterUpdate(const std::string& app_dir, const std::string& data) {
  std::string dir = SavedDir(app_dir);
  struct stat st;
  if (dir.empty() || stat(dir.c_str(), &st) != 0) return;
  char mark[128] = "";
  if (FILE* m = fopen((dir + "/installed").c_str(), "r")) {
    if (!fgets(mark, sizeof mark, m)) mark[0] = 0;
    fclose(m);
  }
  if (mark[0] && InstallMark(app_dir) == mark) {
    // Opened again before Lunacy was done: the copy is still needed, unless
    // the update failed long ago.
    time_t age = time(nullptr) - st.st_mtime;
    if (age >= 0 && age < kKeepSeconds) return;
  } else if (mark[0]) {
    bool ok = true;
    auto back = [&](const std::string& f) {
      if (access((data + f).c_str(), F_OK) != 0 && !Copy(dir + f, data + f)) ok = false;
    };
    for (auto& f : Files(dir + "/storage")) back("/storage/" + f);
    for (auto& f : Files(dir))
      if (f != "installed") back("/" + f);
    if (!ok) return;  // tried again next time
  }
  RemoveSaved(dir);
}
