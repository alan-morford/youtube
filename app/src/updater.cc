// In-app update check: once per launch, look at the GitHub releases of
// alan-morford/youtube; if one is newer than this app and carries an .ipk,
// offer it in a popup styled like YouTube's own dialogs. "Update" hands the
// .ipk's URL to Preware (applicationManager "open", type "install"), which
// downloads and installs it, and then this app closes so its files can be
// replaced. The same contract as the mlbatbat app's update check.
// LuneOS has Preware 2, which takes the same request under its own id. Lunacy
// answers the request to Preware itself (lunacy.cc).
//
// - The request goes through /usr/bin/curl: webOS CE ships webOS Internals'
//   TLS 1.3 curl (org.webosinternals.curl-tls13); stock webOS 3's OpenSSL
//   can't talk to GitHub at all. Certificates: Cobalt's own set, bundled as
//   <app>/ca-certs.pem. Anything missing (no curl, offline, rate limit) just
//   means no popup this time.
// - releases?per_page=10, not releases/latest: /latest skips pre-releases,
//   and this app's releases are pre-releases.
// - The popup is drawn into an RGBA image here (SDL_ttf, loaded with dlopen,
//   with webOS's Prelude font) and shown by overlay.cc over everything. It
//   waits while a video plays. While it is up it takes every touch; Back
//   (Esc, two-finger tap) dismisses it.
#include <ctype.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <string>
#include <utility>
#include <vector>

#include "PDL.h"
#include "SDL.h"
#include "overlay.h"
#include "platform.h"

extern "C" PDL_Err PDL_ServiceCall(const char* uri, const char* payload);

namespace {

constexpr const char* kReleasesUrl = "https://api.github.com/repos/alan-morford/youtube/releases?per_page=10";
constexpr int64_t kCheckDelayUs = 15000000;  // after launch: let YouTube finish starting

// ---------------------------------------------------------------- JSON
struct Json {
  enum Type { kNull, kBool, kNum, kStr, kArr, kObj } type = kNull;
  bool b = false;
  double n = 0;
  std::string s;
  std::vector<Json> arr;
  std::vector<std::pair<std::string, Json>> obj;
  const Json* Get(const char* k) const {
    for (auto& kv : obj)
      if (kv.first == k) return &kv.second;
    return nullptr;
  }
  std::string Str(const char* k) const {
    const Json* v = Get(k);
    return v && v->type == kStr ? v->s : "";
  }
  bool Bool(const char* k) const {
    const Json* v = Get(k);
    return v && v->type == kBool && v->b;
  }
};

struct Parser {
  const char* p;
  const char* end;
  int depth = 0;
  void Ws() {
    while (p < end && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) p++;
  }
  bool Lit(const char* l) {
    size_t n = strlen(l);
    if (size_t(end - p) < n || strncmp(p, l, n)) return false;
    p += n;
    return true;
  }
  static void Utf8(std::string* o, unsigned c) {
    if (c < 0x80) *o += char(c);
    else if (c < 0x800) { *o += char(0xC0 | c >> 6); *o += char(0x80 | (c & 63)); }
    else if (c < 0x10000) { *o += char(0xE0 | c >> 12); *o += char(0x80 | ((c >> 6) & 63)); *o += char(0x80 | (c & 63)); }
    else { *o += char(0xF0 | c >> 18); *o += char(0x80 | ((c >> 12) & 63)); *o += char(0x80 | ((c >> 6) & 63)); *o += char(0x80 | (c & 63)); }
  }
  bool Hex4(unsigned* c) {
    if (end - p < 4) return false;
    *c = 0;
    for (int i = 0; i < 4; i++) {
      char h = *p++;
      *c <<= 4;
      if (h >= '0' && h <= '9') *c |= h - '0';
      else if (h >= 'a' && h <= 'f') *c |= h - 'a' + 10;
      else if (h >= 'A' && h <= 'F') *c |= h - 'A' + 10;
      else return false;
    }
    return true;
  }
  bool String(std::string* o) {
    if (p >= end || *p != '"') return false;
    p++;
    while (p < end && *p != '"') {
      if (*p != '\\') { *o += *p++; continue; }
      if (++p >= end) return false;
      char e = *p++;
      switch (e) {
        case 'n': *o += '\n'; break;
        case 't': *o += '\t'; break;
        case 'r': *o += '\r'; break;
        case 'b': *o += '\b'; break;
        case 'f': *o += '\f'; break;
        case 'u': {
          unsigned c;
          if (!Hex4(&c)) return false;
          if (c >= 0xD800 && c < 0xDC00 && end - p >= 6 && p[0] == '\\' && p[1] == 'u') {
            p += 2;
            unsigned lo;
            if (!Hex4(&lo)) return false;
            c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00);
          }
          Utf8(o, c);
          break;
        }
        default: *o += e;
      }
    }
    if (p >= end) return false;
    p++;
    return true;
  }
  bool Value(Json* v) {
    if (++depth > 64) return false;
    Ws();
    bool ok = true;
    if (p >= end) ok = false;
    else if (*p == '{') {
      v->type = Json::kObj;
      p++;
      Ws();
      if (p < end && *p == '}') p++;
      else
        for (;;) {
          Ws();
          std::pair<std::string, Json> kv;
          if (!String(&kv.first)) { ok = false; break; }
          Ws();
          if (p >= end || *p++ != ':') { ok = false; break; }
          if (!Value(&kv.second)) { ok = false; break; }
          v->obj.push_back(std::move(kv));
          Ws();
          if (p < end && *p == ',') { p++; continue; }
          if (p < end && *p == '}') { p++; break; }
          ok = false;
          break;
        }
    } else if (*p == '[') {
      v->type = Json::kArr;
      p++;
      Ws();
      if (p < end && *p == ']') p++;
      else
        for (;;) {
          v->arr.emplace_back();
          if (!Value(&v->arr.back())) { ok = false; break; }
          Ws();
          if (p < end && *p == ',') { p++; continue; }
          if (p < end && *p == ']') { p++; break; }
          ok = false;
          break;
        }
    } else if (*p == '"') {
      v->type = Json::kStr;
      ok = String(&v->s);
    } else if (Lit("true")) { v->type = Json::kBool; v->b = true; }
    else if (Lit("false")) { v->type = Json::kBool; }
    else if (Lit("null")) { v->type = Json::kNull; }
    else {
      char* e = nullptr;
      v->type = Json::kNum;
      v->n = strtod(p, &e);
      ok = e && e != p;
      if (ok) p = e;
    }
    depth--;
    return ok;
  }
};

// ---------------------------------------------------------------- versions
std::vector<int> VersionParts(std::string v) {
  if (!v.empty() && (v[0] == 'v' || v[0] == 'V')) v.erase(0, 1);
  std::vector<int> out;
  const char* s = v.c_str();
  while (*s >= '0' && *s <= '9') {
    out.push_back(atoi(s));
    while (*s >= '0' && *s <= '9') s++;
    if (*s != '.') break;
    s++;
  }
  return out;
}
bool Newer(const std::string& a, const std::string& b) {  // a > b
  std::vector<int> x = VersionParts(a), y = VersionParts(b);
  for (size_t i = 0; i < std::max(x.size(), y.size()); i++) {
    int u = i < x.size() ? x[i] : 0, w = i < y.size() ? y[i] : 0;
    if (u != w) return u > w;
  }
  return false;
}

// ---------------------------------------------------------------- curl
bool Fetch(const std::string& url, std::string* body) {
  // Lunacy's curl is a script that starts an Android program, which can't start
  // with this app's library settings in its environment; and it uses Android's
  // certificates, and fails if given others.
  bool lunacy = InLunacy();
  const char* root = lunacy ? getenv("LUNACY_PDK_ROOT") : nullptr;
  std::string path = std::string(root ? root : "") + "/usr/bin/curl";
  const char* curl = path.c_str();
  if (access(curl, X_OK) != 0) {
    PLOG("update: no %s", curl);
    return false;
  }
  std::string ca = g_cfg.app_dir + "/ca-certs.pem";
  const char* argv[] = {curl, "-s", "-f", "-L", "-m", "25", "-H", "Accept: application/vnd.github+json",
                        "-A", "com.youtube.touchpad-updater", url.c_str(), lunacy ? nullptr : "--cacert", ca.c_str(), nullptr};
  const char* clean[] = {"PATH=/system/bin", "ANDROID_ROOT=/system", "ANDROID_DATA=/data", nullptr};
  int fds[2];
  if (pipe(fds) != 0) return false;
  pid_t pid = vfork();  // a fork would copy the page tables of a ~400 MB process
  if (pid == 0) {
    dup2(fds[1], 1);
    int devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) { dup2(devnull, 0); dup2(devnull, 2); }
    close(fds[0]);
    close(fds[1]);
    // Straight to the kernel: Lunacy's execve puts its own settings back.
    if (lunacy) syscall(SYS_execve, curl, argv, clean);
    else execv(curl, const_cast<char* const*>(argv));
    _exit(127);
  }
  close(fds[1]);
  if (pid < 0) {
    close(fds[0]);
    return false;
  }
  char buf[16384];
  ssize_t n;
  while ((n = read(fds[0], buf, sizeof buf)) > 0 && body->size() < (4u << 20)) body->append(buf, n);
  close(fds[0]);
  int status = 0;
  waitpid(pid, &status, 0);
  bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
  if (!ok) PLOG("update: curl exit %d", WIFEXITED(status) ? WEXITSTATUS(status) : -1);
  return ok;
}

// ---------------------------------------------------------------- the popup image
struct Ttf {
  void* lib = nullptr;
  int (*Init)() = nullptr;
  void* (*OpenFont)(const char*, int) = nullptr;
  void (*CloseFont)(void*) = nullptr;
  int (*SizeUTF8)(void*, const char*, int*, int*) = nullptr;
  int (*FontHeight)(void*) = nullptr;
  SDL_Surface* (*RenderUTF8_Blended)(void*, const char*, SDL_Color) = nullptr;
  bool Load() {
    lib = dlopen("libSDL_ttf-2.0.so.0", RTLD_NOW | RTLD_LOCAL);
    if (!lib) lib = dlopen("libSDL_ttf.so", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return false;
    Init = reinterpret_cast<int (*)()>(dlsym(lib, "TTF_Init"));
    OpenFont = reinterpret_cast<void* (*)(const char*, int)>(dlsym(lib, "TTF_OpenFont"));
    CloseFont = reinterpret_cast<void (*)(void*)>(dlsym(lib, "TTF_CloseFont"));
    SizeUTF8 = reinterpret_cast<int (*)(void*, const char*, int*, int*)>(dlsym(lib, "TTF_SizeUTF8"));
    FontHeight = reinterpret_cast<int (*)(void*)>(dlsym(lib, "TTF_FontHeight"));
    RenderUTF8_Blended = reinterpret_cast<SDL_Surface* (*)(void*, const char*, SDL_Color)>(dlsym(lib, "TTF_RenderUTF8_Blended"));
    return Init && OpenFont && CloseFont && SizeUTF8 && FontHeight && RenderUTF8_Blended && Init() == 0;
  }
};

struct Rgb { uint8_t r, g, b; };
// YouTube's dark theme.
constexpr Rgb kPanel = {0x21, 0x21, 0x21}, kText = {0xF1, 0xF1, 0xF1}, kSubtle = {0xAA, 0xAA, 0xAA},
              kButton = {0x3F, 0x3F, 0x3F}, kRed = {0xFF, 0x00, 0x33}, kWhite = {0xFF, 0xFF, 0xFF};

struct Canvas {
  int w, h;
  std::vector<uint8_t> px;  // RGBA, not premultiplied
  Canvas(int w_, int h_) : w(w_), h(h_), px(size_t(w_) * h_ * 4, 0) {}
  void Blend(int x, int y, Rgb c, float a) {
    if (x < 0 || y < 0 || x >= w || y >= h || a <= 0) return;
    uint8_t* d = &px[(size_t(y) * w + x) * 4];
    float da = d[3] / 255.f, oa = a + da * (1 - a);
    if (oa <= 0) return;
    const uint8_t s[3] = {c.r, c.g, c.b};
    for (int i = 0; i < 3; i++) d[i] = uint8_t((s[i] * a + d[i] * da * (1 - a)) / oa + 0.5f);
    d[3] = uint8_t(oa * 255 + 0.5f);
  }
  // Anti-aliased rounded box (signed distance, like overlay.cc's shapes).
  void Box(float x0, float y0, float x1, float y1, float r, Rgb c) {
    float cx = (x0 + x1) / 2, cy = (y0 + y1) / 2, hw = (x1 - x0) / 2, hh = (y1 - y0) / 2;
    for (int y = int(y0) - 1; y <= int(y1) + 1; y++)
      for (int x = int(x0) - 1; x <= int(x1) + 1; x++) {
        float qx = fabsf(x + 0.5f - cx) - hw + r, qy = fabsf(y + 0.5f - cy) - hh + r;
        float ox = std::max(qx, 0.f), oy = std::max(qy, 0.f);
        float d = sqrtf(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.f) - r;
        Blend(x, y, c, std::min(std::max(0.5f - d, 0.f), 1.f));
      }
  }
};

struct Fonts {
  Ttf* ttf;
  void* title = nullptr;
  void* body = nullptr;
  void* button = nullptr;
};

int TextWidth(Ttf* t, void* f, const std::string& s) {
  int w = 0, h = 0;
  return t->SizeUTF8(f, s.c_str(), &w, &h) == 0 ? w : 0;
}

void DrawText(Canvas* c, Ttf* t, void* f, const std::string& s, int x, int y, Rgb col) {
  if (s.empty()) return;
  SDL_Color sc = {col.r, col.g, col.b, 255};
  SDL_Surface* surf = t->RenderUTF8_Blended(f, s.c_str(), sc);
  if (!surf) return;
  for (int j = 0; j < surf->h; j++)
    for (int i = 0; i < surf->w; i++) {
      Uint32 v = *reinterpret_cast<Uint32*>(static_cast<uint8_t*>(surf->pixels) + j * surf->pitch + i * 4);
      Uint8 r, g, b, a;
      SDL_GetRGBA(v, surf->format, &r, &g, &b, &a);
      c->Blend(x + i, y + j, Rgb{r, g, b}, a / 255.f);
    }
  SDL_FreeSurface(surf);
}

// Release notes (GitHub markdown) as plain lines: headings and bold lose their
// marks, list items get a bullet.
// A heading line: "## Title" or a line that is all bold ("**Title**").
bool IsHeading(const std::string& l) {
  size_t k = l.find_first_not_of(' ');
  if (k == std::string::npos) return false;
  if (l[k] == '#') return true;
  std::string t = l.substr(k);
  while (!t.empty() && (t.back() == '\r' || t.back() == ' ')) t.pop_back();
  return t.size() > 4 && t.compare(0, 2, "**") == 0 && t.compare(t.size() - 2, 2, "**") == 0;
}

// The "What's new" section of the release notes when there is one (up to the
// next heading), else all of them.
std::string WhatsNew(const std::string& md) {
  std::string lower = md;
  for (char& ch : lower) ch = char(tolower(static_cast<unsigned char>(ch)));
  size_t h = lower.find("what's new");
  if (h == std::string::npos) h = lower.find("what\xE2\x80\x99s new");
  if (h == std::string::npos) return md;
  size_t start = md.find('\n', h);
  if (start == std::string::npos) return md;
  start++;
  size_t i = start;
  while (i < md.size()) {
    size_t e = md.find('\n', i);
    if (e == std::string::npos) e = md.size();
    if (IsHeading(md.substr(i, e - i))) return md.substr(start, i - start);
    i = e + 1;
  }
  return md.substr(start);
}

std::vector<std::string> NoteLines(const std::string& md_all) {
  std::string md = WhatsNew(md_all);
  std::vector<std::string> out;
  size_t i = 0;
  while (i <= md.size()) {
    size_t e = md.find('\n', i);
    if (e == std::string::npos) e = md.size();
    std::string l = md.substr(i, e - i);
    i = e + 1;
    while (!l.empty() && (l.back() == '\r' || l.back() == ' ')) l.pop_back();
    size_t k = l.find_first_not_of(' ');
    if (k == std::string::npos) {
      if (!out.empty() && !out.back().empty()) out.push_back("");
      continue;
    }
    l = l.substr(k);
    if (l[0] == '#') l = l.substr(l.find_first_not_of("# "));
    else if ((l[0] == '-' || l[0] == '*') && l.size() > 1 && l[1] == ' ') l = "\xE2\x80\xA2 " + l.substr(2);
    for (size_t b; (b = l.find("**")) != std::string::npos;) l.erase(b, 2);
    for (size_t b; (b = l.find('`')) != std::string::npos;) l.erase(b, 1);
    out.push_back(l);
  }
  while (!out.empty() && out.back().empty()) out.pop_back();
  return out;
}

std::vector<std::string> Wrap(Ttf* t, void* f, const std::string& line, int width) {
  std::vector<std::string> out;
  std::string cur;
  size_t i = 0;
  while (i < line.size()) {
    size_t e = line.find(' ', i);
    if (e == std::string::npos) e = line.size();
    std::string word = line.substr(i, e - i);
    i = e + 1;
    std::string next = cur.empty() ? word : cur + " " + word;
    if (!cur.empty() && TextWidth(t, f, next) > width) {
      out.push_back(cur);
      cur = (line.compare(0, 4, "\xE2\x80\xA2 ") == 0 ? "   " : "") + word;  // hang list items
    } else {
      cur = next;
    }
  }
  out.push_back(cur);
  return out;
}

struct Popup {
  Canvas* canvas = nullptr;  // the panel: title, version line, "What's new", buttons
  Canvas* notes = nullptr;   // the notes, as tall as they need; shown through view[]
  int later[4] = {}, update[4] = {};  // button boxes, image px: x0 y0 x1 y1
  int view[4] = {};          // the notes' scrolling area, image px: x0 y0 x1 y1
};

// SDL_ttf (FreeType) is not thread-safe: the update popup is composed on the
// check thread, a notice on the main thread.
pthread_mutex_t g_ttf_mu = PTHREAD_MUTEX_INITIALIZER;
struct TtfLock {
  TtfLock() { pthread_mutex_lock(&g_ttf_mu); }
  ~TtfLock() { pthread_mutex_unlock(&g_ttf_mu); }
};

bool Compose(const std::string& version, const std::string& local, const std::string& notes, Popup* out) {
  TtfLock lock;
  static Ttf ttf;
  static bool loaded = ttf.Load();
  if (!loaded) {
    PLOG("update: SDL_ttf unavailable");
    return false;
  }
  void* title = ttf.OpenFont("/usr/share/fonts/Prelude-Bold.ttf", 30);
  void* body = ttf.OpenFont("/usr/share/fonts/Prelude-Medium.ttf", 19);
  void* button = ttf.OpenFont("/usr/share/fonts/Prelude-Bold.ttf", 21);
  if (!title || !body || !button) {
    PLOG("update: fonts unavailable");
    if (title) ttf.CloseFont(title);
    if (body) ttf.CloseFont(body);
    if (button) ttf.CloseFont(button);
    return false;
  }
  // A fixed size: ten lines of notes' room (the user liked it), of which the
  // "What's new" heading takes one; longer notes scroll inside it.
  constexpr int kW = 620, kPad = 36, kRoomLines = 10, kMaxNotesPx = 4000;  // GL textures: <= 4096
  int text_w = kW - 2 * kPad;
  int th = ttf.FontHeight(title), bh = ttf.FontHeight(body), lh = bh + 4;
  std::vector<std::string> lines;
  for (auto& l : NoteLines(notes))
    for (auto& w : Wrap(&ttf, body, l, text_w)) lines.push_back(w);
  if (int(lines.size()) * lh > kMaxNotesPx) lines.resize(kMaxNotesPx / lh);
  int y_title = kPad, y_sub = y_title + th + 6, y_heading = y_sub + bh + 22;
  int y_view = y_heading + lh + 6, view_h = kRoomLines * lh + 8 - lh - 6;
  int y_buttons = y_view + view_h + 18;
  constexpr int kBtnH = 54;
  int h = y_buttons + kBtnH + kPad;

  auto* c = new Canvas(kW, h);
  c->Box(0, 0, kW, h, 24, kPanel);
  DrawText(c, &ttf, title, "Update available", kPad, y_title, kText);
  DrawText(c, &ttf, body, "YouTube " + version + " is ready to install. You have " + local + ".", kPad, y_sub, kSubtle);
  DrawText(c, &ttf, button, "What's new", kPad, y_heading, kText);
  // The notes on their own transparent canvas, drawn by overlay.cc clipped
  // to the view and shifted by the scroll offset.
  auto* n = new Canvas(text_w, std::max(1, int(lines.size()) * lh));
  for (size_t i = 0; i < lines.size(); i++) DrawText(n, &ttf, body, lines[i], 0, int(i) * lh, kText);

  const char* kLater = "Not now";
  const char* kUpdate = "Update";
  int lw = TextWidth(&ttf, button, kLater) + 56, uw = TextWidth(&ttf, button, kUpdate) + 64;
  int ux1 = kW - kPad, ux0 = ux1 - uw, lx1 = ux0 - 16, lx0 = lx1 - lw;
  int y1 = y_buttons + kBtnH;
  c->Box(lx0, y_buttons, lx1, y1, kBtnH / 2.f, kButton);
  c->Box(ux0, y_buttons, ux1, y1, kBtnH / 2.f, kRed);
  int bth = ttf.FontHeight(button), ty = y_buttons + (kBtnH - bth) / 2;
  DrawText(c, &ttf, button, kLater, lx0 + (lw - TextWidth(&ttf, button, kLater)) / 2, ty, kText);
  DrawText(c, &ttf, button, kUpdate, ux0 + (uw - TextWidth(&ttf, button, kUpdate)) / 2, ty, kWhite);
  ttf.CloseFont(title);
  ttf.CloseFont(body);
  ttf.CloseFont(button);

  out->canvas = c;
  out->notes = n;
  int l[4] = {lx0, y_buttons, lx1, y1}, u[4] = {ux0, y_buttons, ux1, y1}, v[4] = {kPad, y_view, kPad + text_w, y_view + view_h};
  memcpy(out->later, l, sizeof l);
  memcpy(out->update, u, sizeof u);
  memcpy(out->view, v, sizeof v);
  return true;
}

// A notice (NoticeShow): title, wrapped text and one OK button, the same
// panel style. The notes canvas is a transparent pixel: nothing scrolls.
bool ComposeNotice(const std::string& title_s, const std::string& text, Popup* out) {
  TtfLock lock;
  static Ttf ttf;
  static bool loaded = ttf.Load();
  if (!loaded) return false;
  void* title = ttf.OpenFont("/usr/share/fonts/Prelude-Bold.ttf", 28);
  void* body = ttf.OpenFont("/usr/share/fonts/Prelude-Medium.ttf", 19);
  void* button = ttf.OpenFont("/usr/share/fonts/Prelude-Bold.ttf", 21);
  if (!title || !body || !button) {
    if (title) ttf.CloseFont(title);
    if (body) ttf.CloseFont(body);
    if (button) ttf.CloseFont(button);
    return false;
  }
  constexpr int kW = 560, kPad = 32, kBtnH = 54;
  int text_w = kW - 2 * kPad, th = ttf.FontHeight(title), lh = ttf.FontHeight(body) + 4;
  std::vector<std::string> lines;
  size_t i = 0;
  while (i <= text.size()) {  // paragraphs split at \n, an empty line between them
    size_t e = text.find('\n', i);
    if (e == std::string::npos) e = text.size();
    if (!lines.empty()) lines.push_back("");
    for (auto& w : Wrap(&ttf, body, text.substr(i, e - i), text_w)) lines.push_back(w);
    i = e + 1;
  }
  int y_text = kPad + th + 16, y_button = y_text + int(lines.size()) * lh + 20, h = y_button + kBtnH + kPad;
  auto* c = new Canvas(kW, h);
  c->Box(0, 0, kW, h, 24, kPanel);
  DrawText(c, &ttf, title, title_s, kPad, kPad, kText);
  for (size_t k = 0; k < lines.size(); k++) DrawText(c, &ttf, body, lines[k], kPad, y_text + int(k) * lh, kSubtle);
  const char* kOk = "OK";
  int bw = TextWidth(&ttf, button, kOk) + 96, bx1 = kW - kPad, bx0 = bx1 - bw, by1 = y_button + kBtnH;
  c->Box(bx0, y_button, bx1, by1, kBtnH / 2.f, kText);  // light, like YouTube's focused buttons
  DrawText(c, &ttf, button, kOk, bx0 + (bw - TextWidth(&ttf, button, kOk)) / 2,
           y_button + (kBtnH - ttf.FontHeight(button)) / 2, kPanel);
  ttf.CloseFont(title);
  ttf.CloseFont(body);
  ttf.CloseFont(button);
  out->canvas = c;
  out->notes = new Canvas(1, 1);
  int u[4] = {bx0, y_button, bx1, by1}, none[4] = {-1000, -1000, -1000, -1000};
  memcpy(out->update, u, sizeof u);
  memcpy(out->later, none, sizeof none);
  memset(out->view, 0, sizeof out->view);
  return true;
}

// ---------------------------------------------------------------- state
pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
Popup g_ready;                 // composed, waiting to be shown (under g_mu)
std::string g_ipk_url;         // under g_mu
std::atomic<bool> g_have{false}, g_visible{false};
int g_x0 = 0, g_y0 = 0;        // screen position of the shown popup (main thread)
int g_w = 0, g_h = 0;          // its size (main thread)
Popup g_shown;                 // main thread
int g_pressed = 0;             // 1 later, 2 update (main thread)
// Scrolling the notes (main thread): a drag anywhere on the popup.
int g_scroll = 0, g_scroll_max = 0;
float g_drag_y = 0;
int g_drag_scroll = 0;
bool g_dragging = false;
constexpr float kDragSlop = 12;  // px before a touch is a drag rather than a press
int64_t g_quit_at = 0;         // main thread
bool g_notice = false;         // the shown popup is a notice, not the update (main thread)

// Screen px, centered: the overlay draws over Cobalt's finished frame and
// touches reach it before any page mapping, so the crop zoom and widescreen
// modes don't move it. A notice sits left of center in landscape, so
// YouTube's own error panel (on the right) stays readable.
void PlacePopup(int w, int h, bool notice) {
  g_w = w, g_h = h;
  int sw = DisplayWidth(), sh = DisplayHeight();
  g_x0 = notice && sw > sh ? std::max(16, (sw * 5 / 8 - w) / 2) : (sw - w) / 2;
  g_y0 = (sh - h) / 2;
}

std::string LocalVersion() {
  char v[64] = "";
  if (PDL_GetAppinfoValue("version", v, sizeof v) == PDL_NOERROR && v[0]) return v;
  std::string text;
  if (FILE* f = fopen((g_cfg.app_dir + "/appinfo.json").c_str(), "r")) {
    char buf[4096];
    size_t n = fread(buf, 1, sizeof buf, f);
    text.assign(buf, n);
    fclose(f);
  }
  Json info;
  Parser ps{text.data(), text.data() + text.size()};
  std::string s = ps.Value(&info) ? info.Str("version") : "";
  return s.empty() ? "0" : s;
}

void* CheckThread(void*) {
  usleep(kCheckDelayUs);
  std::string local = LocalVersion(), body;
  // Debug builds: <data>/update-test.json (a GitHub release list) stands in
  // for GitHub, to try the popup with any notes.
  std::string test = g_cfg.data + "/update-test.json";
  FILE* f = g_cfg.debug ? fopen(test.c_str(), "r") : nullptr;
  if (f) {
    char buf[8192];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) body.append(buf, n);
    fclose(f);
    PLOG("update: using %s", test.c_str());
  } else if (!Fetch(kReleasesUrl, &body)) {
    return nullptr;
  }
  Json root;
  Parser ps{body.data(), body.data() + body.size()};
  if (!ps.Value(&root) || root.type != Json::kArr) {
    PLOG("update: unexpected reply (%zu bytes)", body.size());
    return nullptr;
  }
  const Json* best = nullptr;
  std::string best_url;
  for (const Json& r : root.arr) {
    if (r.type != Json::kObj || r.Bool("draft")) continue;
    std::string tag = r.Str("tag_name"), url;
    const Json* assets = r.Get("assets");
    if (assets && assets->type == Json::kArr)
      for (const Json& a : assets->arr) {
        std::string n = a.Str("name");
        if (n.size() > 4 && !strcasecmp(n.c_str() + n.size() - 4, ".ipk")) {
          url = a.Str("browser_download_url");
          break;
        }
      }
    if (url.empty() || VersionParts(tag).empty()) continue;
    if (!best || Newer(tag, best->Str("tag_name"))) {
      best = &r;
      best_url = url;
    }
  }
  if (!best) {
    PLOG("update: no release with an .ipk");
    return nullptr;
  }
  std::string version = best->Str("tag_name");
  if (!version.empty() && (version[0] == 'v' || version[0] == 'V')) version.erase(0, 1);
  PLOG("update: latest release %s, this app %s", version.c_str(), local.c_str());
  if (!Newer(version, local)) return nullptr;
  Popup p;
  if (!Compose(version, local, best->Str("body"), &p)) return nullptr;
  pthread_mutex_lock(&g_mu);
  g_ready = p;
  g_ipk_url = best_url;
  pthread_mutex_unlock(&g_mu);
  g_have = true;
  return nullptr;
}

bool In(const int* b, float x, float y) {
  return x >= g_x0 + b[0] - 6 && x <= g_x0 + b[2] + 6 && y >= g_y0 + b[1] - 6 && y <= g_y0 + b[3] + 6;
}

void Hide() {
  g_visible = false;
  g_notice = false;
  g_pressed = 0;
  OverlaySetPopup(nullptr, 0, 0, 0, 0, nullptr, 0, 0, 0, 0, 0);
}

std::string JsonEscape(const std::string& s) {
  std::string o;
  for (char ch : s) {
    if (ch == '"' || ch == '\\') o += '\\';
    if (static_cast<unsigned char>(ch) >= 0x20) o += ch;
  }
  return o;
}

void StartUpdate() {
  pthread_mutex_lock(&g_mu);
  std::string url = g_ipk_url;
  pthread_mutex_unlock(&g_mu);
  Hide();
  if (InLunacy()) {
    if (LunacyInstall(url)) {
      g_quit_at = NowUs();  // Lunacy downloads it, then replaces this app's files
    } else {
      NoticeShow("The update couldn\u2019t start", "Try again the next time you open YouTube.");
    }
    return;
  }
  std::string preware = InLuneOS() ? "com.palm.app.preware2" : "org.webosinternals.preware";
  std::string payload = "{\"id\":\"" + preware + "\",\"params\":{\"type\":\"install\",\"file\":\"" +
                        JsonEscape(url) + "\"}}";
  PDL_Err e = PDL_ServiceCall("palm://com.palm.applicationManager/open", payload.c_str());
  PLOG("update: Preware asked to install %s (PDL %d)", url.c_str(), (int)e);
  if (e != PDL_NOERROR) return;
  // Preware replaces this app's files: close once it is in front.
  g_quit_at = NowUs() + 2500000;
}

}  // namespace

void UpdaterStart() {
  pthread_t t;
  pthread_attr_t a;
  pthread_attr_init(&a);
  pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
  pthread_attr_setstacksize(&a, 256 * 1024);
  if (pthread_create(&t, &a, CheckThread, nullptr) != 0) PLOG("update: no thread");
  pthread_attr_destroy(&a);
}

// Main thread, every loop: shows a waiting popup once no video plays; after
// "Update", closes the app. Returns false when the app should quit.
bool UpdaterPump() {
  if (g_quit_at && NowUs() >= g_quit_at) return false;
  if (g_have && !g_visible && !PlayerVideoActive()) {
    pthread_mutex_lock(&g_mu);
    Popup p = g_ready;
    g_ready = Popup();
    pthread_mutex_unlock(&g_mu);
    g_have = false;
    if (!p.canvas || !p.notes) return true;
    g_shown = p;
    PlacePopup(p.canvas->w, p.canvas->h, false);
    int view_h = p.view[3] - p.view[1];
    g_scroll = 0;
    g_scroll_max = std::max(0, p.notes->h - view_h);
    OskHide();
    OverlaySetPopup(&p.canvas->px, p.canvas->w, p.canvas->h, g_x0, g_y0, &p.notes->px, p.notes->w, p.notes->h,
                    p.view[0], p.view[1], view_h);
    delete p.canvas;
    delete p.notes;
    g_shown.canvas = nullptr;
    g_shown.notes = nullptr;
    g_visible = true;
    g_last_input_us = NowUs();  // a frame soon, so it appears
    PLOG("update: popup shown");
  }
  return true;
}

bool UpdaterVisible() { return g_visible; }

// Touches while the popup is up (screen px). Buttons act on release, unless
// the finger dragged: then it scrolled the notes.
void UpdaterTouch(bool down, float x, float y) {
  if (!g_visible) return;
  int hit = In(g_shown.update, x, y) ? 2 : In(g_shown.later, x, y) ? 1 : 0;
  if (down) {
    g_pressed = hit;
    g_drag_y = y;
    g_drag_scroll = g_scroll;
    g_dragging = false;
    return;
  }
  int was = g_pressed;
  g_pressed = 0;
  if (g_dragging) {
    g_dragging = false;
    return;
  }
  if (!hit || hit != was) return;
  if (g_notice) {
    PLOG("notice: OK");
    Hide();
  } else if (hit == 1) {
    PLOG("update: not now");
    Hide();
  } else {
    StartUpdate();
  }
  g_last_input_us = NowUs();
}

void UpdaterTouchMove(float y) {
  if (!g_visible) return;
  float dy = y - g_drag_y;
  if (!g_dragging && fabsf(dy) < kDragSlop) return;
  g_dragging = true;
  g_pressed = 0;
  int s = std::min(std::max(int(g_drag_scroll - dy), 0), g_scroll_max);  // finger up = text up
  if (s != g_scroll) {
    g_scroll = s;
    OverlaySetPopupScroll(s);
  }
  g_last_input_us = NowUs();
}

void UpdaterDismiss() {
  if (!g_visible) return;
  PLOG(g_notice ? "notice: dismissed" : "update: dismissed");
  Hide();
  g_last_input_us = NowUs();
}

bool NoticeVisible() { return g_visible && g_notice; }

void UpdaterReposition() {
  if (!g_visible) return;
  PlacePopup(g_w, g_h, g_notice);
  OverlayMovePopup(g_x0, g_y0);
  g_pressed = 0;
  g_dragging = false;
}

// Main thread: a message in the popup's style, left of center so YouTube's
// own error panel (on the right) stays readable. Not over the update popup.
void NoticeShow(const char* title, const char* text) {
  if (g_visible) return;
  Popup p;
  if (!ComposeNotice(title, text, &p)) return;
  g_shown = p;
  PlacePopup(p.canvas->w, p.canvas->h, true);
  g_scroll = g_scroll_max = 0;
  OskHide();
  OverlaySetPopup(&p.canvas->px, p.canvas->w, p.canvas->h, g_x0, g_y0, &p.notes->px, 1, 1, 0, 0, 0);
  delete p.canvas;
  delete p.notes;
  g_shown.canvas = nullptr;
  g_shown.notes = nullptr;
  g_visible = true;
  g_notice = true;
  g_last_input_us = NowUs();
  PLOG("notice: shown: %s", title);
}
