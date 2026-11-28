// SbSocket* and SbSocketWaiter* on POSIX sockets + epoll + eventfd, the same
// model as Cobalt's starboard/shared/posix + libevent waiter.
//
// TouchPad specifics (spike S1): kernel 2.6.35, so accept4() is ENOSYS on ARM
// (use accept + fcntl); no IPv6; epoll, eventfd and DNS work in the PDK jail.
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <map>
#include <string>
#include <vector>

#include "platform.h"
#include "starboard/socket.h"
#include "starboard/event.h"
#include "starboard/socket_waiter.h"

struct SbSocketPrivate {
  int fd;
  SbSocketAddressType type;
  SbSocketProtocol protocol;
  SbSocketError error;
  SbSocketWaiter waiter;  // the waiter it is registered with, if any
};

std::atomic<long long> g_net_rx{0}, g_net_tx{0};
std::atomic<int> g_net_open{0}, g_net_connects{0}, g_net_errors{0};

void NetStats(long long* rx, long long* tx, int* open, int* connects, int* errors) {
  *rx = g_net_rx; *tx = g_net_tx; *open = g_net_open; *connects = g_net_connects; *errors = g_net_errors;
}

namespace {

void LogAddr(const char* what, const SbSocketAddress* a, int result) {
  static std::atomic<int> logged{0};
  if (logged++ >= 80) return;
  if (a->type == kSbSocketAddressTypeIpv4)
    PLOG("net: %s %u.%u.%u.%u:%d -> %d (errno %d)", what, a->address[0], a->address[1], a->address[2],
         a->address[3], a->port, result, errno);
  else
    PLOG("net: %s [ipv6]:%d -> %d", what, a->port, result);
}

SbSocketError MapErrno(int e) {
  switch (e) {
    case 0: return kSbSocketOk;
    case EAGAIN: case EINPROGRESS: case EALREADY:
#if EWOULDBLOCK != EAGAIN
    case EWOULDBLOCK:
#endif
      return kSbSocketPending;
    case ECONNRESET: case ENETRESET: case EPIPE: case ECONNABORTED: return kSbSocketErrorConnectionReset;
    default: return kSbSocketErrorFailed;
  }
}

bool SetNonBlocking(int fd) {
  int fl = fcntl(fd, F_GETFL);
  return fl >= 0 && fcntl(fd, F_SETFL, fl | O_NONBLOCK) == 0 && fcntl(fd, F_SETFD, FD_CLOEXEC) == 0;
}

socklen_t ToSockaddr(const SbSocketAddress* a, sockaddr_storage* ss) {
  memset(ss, 0, sizeof *ss);
  if (a->type == kSbSocketAddressTypeIpv4) {
    auto* s = reinterpret_cast<sockaddr_in*>(ss);
    s->sin_family = AF_INET;
    s->sin_port = htons(a->port);
    memcpy(&s->sin_addr, a->address, 4);
    return sizeof *s;
  }
  auto* s = reinterpret_cast<sockaddr_in6*>(ss);
  s->sin6_family = AF_INET6;
  s->sin6_port = htons(a->port);
  memcpy(&s->sin6_addr, a->address, 16);
  return sizeof *s;
}

bool FromSockaddr(const sockaddr* sa, SbSocketAddress* out) {
  memset(out, 0, sizeof *out);
  if (sa->sa_family == AF_INET) {
    auto* s = reinterpret_cast<const sockaddr_in*>(sa);
    out->type = kSbSocketAddressTypeIpv4;
    out->port = ntohs(s->sin_port);
    memcpy(out->address, &s->sin_addr, 4);
    return true;
  }
  if (sa->sa_family == AF_INET6) {
    auto* s = reinterpret_cast<const sockaddr_in6*>(sa);
    out->type = kSbSocketAddressTypeIpv6;
    out->port = ntohs(s->sin6_port);
    memcpy(out->address, &s->sin6_addr, 16);
    return true;
  }
  return false;
}

bool SetOpt(SbSocket s, int level, int name, int value) {
  return s && setsockopt(s->fd, level, name, &value, sizeof value) == 0;
}

}  // namespace

extern "C" {

bool SbSocketIsIpv6Supported() { return false; }  // S1: no IPv6 on the TouchPad

SbSocket SbSocketCreate(SbSocketAddressType type, SbSocketProtocol protocol) {
  int fd = socket(type == kSbSocketAddressTypeIpv4 ? AF_INET : AF_INET6,
                  protocol == kSbSocketProtocolTcp ? SOCK_STREAM : SOCK_DGRAM,
                  protocol == kSbSocketProtocolTcp ? IPPROTO_TCP : IPPROTO_UDP);
  if (fd < 0) return kSbSocketInvalid;
  if (!SetNonBlocking(fd)) { close(fd); return kSbSocketInvalid; }
  if (type == kSbSocketAddressTypeIpv6) {
    int off = 0;
    setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &off, sizeof off);
  }
  g_net_open++;
  return new SbSocketPrivate{fd, type, protocol, kSbSocketOk, kSbSocketWaiterInvalid};
}

bool SbSocketDestroy(SbSocket s) {
  if (!s) return false;
  g_net_open--;
  if (s->waiter) SbSocketWaiterRemove(s->waiter, s);
  close(s->fd);
  delete s;
  return true;
}

SbSocketError SbSocketConnect(SbSocket s, const SbSocketAddress* a) {
  if (!s || !a) return kSbSocketErrorFailed;
  sockaddr_storage ss;
  socklen_t len = ToSockaddr(a, &ss);
  int r;
  do { r = connect(s->fd, reinterpret_cast<sockaddr*>(&ss), len); } while (r < 0 && errno == EINTR);
  g_net_connects++;
  LogAddr(s->protocol == kSbSocketProtocolTcp ? "connect tcp" : "connect udp", a, r);
  return s->error = r == 0 ? kSbSocketOk : MapErrno(errno);
}

SbSocketError SbSocketBind(SbSocket s, const SbSocketAddress* a) {
  if (!s || !a) return kSbSocketErrorFailed;
  sockaddr_storage ss;
  socklen_t len = ToSockaddr(a, &ss);
  return s->error = bind(s->fd, reinterpret_cast<sockaddr*>(&ss), len) == 0 ? kSbSocketOk : MapErrno(errno);
}

SbSocketError SbSocketListen(SbSocket s) {
  if (!s) return kSbSocketErrorFailed;
  return s->error = listen(s->fd, 128) == 0 ? kSbSocketOk : MapErrno(errno);
}

SbSocket SbSocketAccept(SbSocket s) {
  if (!s) return kSbSocketInvalid;
  int fd = accept(s->fd, nullptr, nullptr);  // not accept4: ENOSYS on 2.6.35 ARM
  if (fd < 0) { s->error = MapErrno(errno); return kSbSocketInvalid; }
  if (!SetNonBlocking(fd)) { close(fd); s->error = kSbSocketErrorFailed; return kSbSocketInvalid; }
  s->error = kSbSocketOk;
  return new SbSocketPrivate{fd, s->type, s->protocol, kSbSocketOk, kSbSocketWaiterInvalid};
}

bool SbSocketIsConnected(SbSocket s) {
  if (!s) return false;
  sockaddr_storage ss;
  socklen_t len = sizeof ss;
  return getpeername(s->fd, reinterpret_cast<sockaddr*>(&ss), &len) == 0;
}

bool SbSocketIsConnectedAndIdle(SbSocket s) {
  if (!SbSocketIsConnected(s)) return false;
  char c;
  ssize_t r = recv(s->fd, &c, 1, MSG_PEEK | MSG_DONTWAIT);
  return r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK);  // connected, nothing pending
}

SbSocketError SbSocketGetLastError(SbSocket s) { return s ? s->error : kSbSocketErrorFailed; }
bool SbSocketClearLastError(SbSocket s) {
  if (!s) return false;
  s->error = kSbSocketOk;
  return true;
}

bool SbSocketGetLocalAddress(SbSocket s, SbSocketAddress* out) {
  if (!s || !out) return false;
  sockaddr_storage ss;
  socklen_t len = sizeof ss;
  if (getsockname(s->fd, reinterpret_cast<sockaddr*>(&ss), &len) != 0) return false;
  return FromSockaddr(reinterpret_cast<sockaddr*>(&ss), out);
}

bool SbSocketGetInterfaceAddress(const SbSocketAddress* const destination, SbSocketAddress* out_source,
                                 SbSocketAddress* out_netmask) {
  if (!out_source) return false;
  if (destination && destination->type != kSbSocketAddressTypeIpv4) return false;
  ifaddrs* list = nullptr;
  if (getifaddrs(&list) != 0) return false;
  bool found = false;
  for (ifaddrs* i = list; i && !found; i = i->ifa_next) {
    if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET) continue;
    if ((i->ifa_flags & IFF_LOOPBACK) || !(i->ifa_flags & IFF_UP)) continue;
    FromSockaddr(i->ifa_addr, out_source);
    out_source->port = 0;
    if (out_netmask && i->ifa_netmask) {
      FromSockaddr(i->ifa_netmask, out_netmask);
      out_netmask->port = 0;
    }
    found = true;
  }
  freeifaddrs(list);
  return found;
}

int SbSocketReceiveFrom(SbSocket s, char* data, int size, SbSocketAddress* out_source) {
  if (!s || size < 0) return -1;
  ssize_t r;
  if (s->protocol == kSbSocketProtocolTcp) {
    do { r = recv(s->fd, data, size, 0); } while (r < 0 && errno == EINTR);
    if (r >= 0 && out_source) {
      sockaddr_storage ss;
      socklen_t len = sizeof ss;
      if (getpeername(s->fd, reinterpret_cast<sockaddr*>(&ss), &len) == 0)
        FromSockaddr(reinterpret_cast<sockaddr*>(&ss), out_source);
    }
  } else {
    sockaddr_storage ss;
    socklen_t len = sizeof ss;
    do { r = recvfrom(s->fd, data, size, 0, reinterpret_cast<sockaddr*>(&ss), &len); } while (r < 0 && errno == EINTR);
    if (r >= 0 && out_source) FromSockaddr(reinterpret_cast<sockaddr*>(&ss), out_source);
  }
  s->error = r >= 0 ? kSbSocketOk : MapErrno(errno);
  if (r > 0) g_net_rx += r;
  if (r < 0 && s->error != kSbSocketPending) {
    g_net_errors++;
    PLOG("net: recv error %d (%s)", errno, strerror(errno));
  }
  return r >= 0 ? static_cast<int>(r) : -1;
}

int SbSocketSendTo(SbSocket s, const char* data, int size, const SbSocketAddress* dest) {
  if (!s || size < 0) return -1;
  ssize_t r;
  if (s->protocol == kSbSocketProtocolTcp) {
    if (dest) { s->error = kSbSocketErrorFailed; return -1; }
    do { r = send(s->fd, data, size, MSG_NOSIGNAL); } while (r < 0 && errno == EINTR);
  } else {
    if (!dest) { s->error = kSbSocketErrorFailed; return -1; }
    sockaddr_storage ss;
    socklen_t len = ToSockaddr(dest, &ss);
    do { r = sendto(s->fd, data, size, MSG_NOSIGNAL, reinterpret_cast<sockaddr*>(&ss), len); } while (r < 0 && errno == EINTR);
  }
  s->error = r >= 0 ? kSbSocketOk : MapErrno(errno);
  if (r > 0) g_net_tx += r;
  if (r < 0 && s->error != kSbSocketPending) {
    g_net_errors++;
    PLOG("net: send error %d (%s)", errno, strerror(errno));
  }
  return r >= 0 ? static_cast<int>(r) : -1;
}

bool SbSocketSetBroadcast(SbSocket s, bool v) { return SetOpt(s, SOL_SOCKET, SO_BROADCAST, v); }
bool SbSocketSetReuseAddress(SbSocket s, bool v) { return SetOpt(s, SOL_SOCKET, SO_REUSEADDR, v); }
bool SbSocketSetReceiveBufferSize(SbSocket s, int32_t n) { return SetOpt(s, SOL_SOCKET, SO_RCVBUF, n); }
bool SbSocketSetSendBufferSize(SbSocket s, int32_t n) { return SetOpt(s, SOL_SOCKET, SO_SNDBUF, n); }
bool SbSocketSetTcpNoDelay(SbSocket s, bool v) { return SetOpt(s, IPPROTO_TCP, TCP_NODELAY, v); }
bool SbSocketSetTcpWindowScaling(SbSocket s, bool) { return s != nullptr; }  // kernel default
bool SbSocketSetTcpKeepAlive(SbSocket s, bool v, int64_t period) {
  if (!SetOpt(s, SOL_SOCKET, SO_KEEPALIVE, v)) return false;
  if (!v) return true;
  int secs = static_cast<int>(period / 1000000);
  if (secs < 1) secs = 1;
  return SetOpt(s, IPPROTO_TCP, TCP_KEEPIDLE, secs) && SetOpt(s, IPPROTO_TCP, TCP_KEEPINTVL, secs);
}
bool SbSocketJoinMulticastGroup(SbSocket s, const SbSocketAddress* a) {
  if (!s || !a || a->type != kSbSocketAddressTypeIpv4) return false;
  ip_mreq m = {};
  memcpy(&m.imr_multiaddr, a->address, 4);
  m.imr_interface.s_addr = htonl(INADDR_ANY);
  return setsockopt(s->fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &m, sizeof m) == 0;
}

SbSocketResolution* SbSocketResolve(const char* hostname, int filters) {
  if (!hostname) return nullptr;
  addrinfo hints = {};
  hints.ai_family = filters == kSbSocketResolveFilterIpv4 ? AF_INET
                    : filters == kSbSocketResolveFilterIpv6 ? AF_INET6 : AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;  // one entry per address
  addrinfo* list = nullptr;
  int64_t t0 = NowUs();
  // webOS restarts its local dnsmasq every few minutes; a lookup that lands
  // in that window fails with EAI_AGAIN, so retry briefly before giving up.
  int r = EAI_AGAIN;
  for (int attempt = 0; attempt < 40; attempt++) {  // up to ~10 s: a dnsmasq restart takes a few
    r = getaddrinfo(hostname, nullptr, &hints, &list);
    if (r != EAI_AGAIN) break;
    usleep(250000);
  }
  if (r != 0) {
    PLOG("net: resolve %s failed: %s", hostname, gai_strerror(r));
    return nullptr;
  }
  std::vector<SbSocketAddress> out;
  for (addrinfo* i = list; i; i = i->ai_next) {
    SbSocketAddress a;
    if (!FromSockaddr(i->ai_addr, &a)) continue;
    if (a.type == kSbSocketAddressTypeIpv6 && filters == kSbSocketResolveFilterNone) continue;  // no IPv6 route
    out.push_back(a);
  }
  freeaddrinfo(list);
  static int logged = 0;
  if (logged++ < 30) PLOG("net: resolve %s -> %zu address(es) in %lld ms", hostname, out.size(), (long long)(NowUs() - t0) / 1000);
  if (out.empty()) return nullptr;
  auto* res = new SbSocketResolution;
  res->address_count = static_cast<int>(out.size());
  res->addresses = new SbSocketAddress[out.size()];
  memcpy(res->addresses, out.data(), out.size() * sizeof(SbSocketAddress));
  SbPlatformNoteCall("SbSocketResolve", hostname);
  return res;
}

void SbSocketFreeResolution(SbSocketResolution* r) {
  if (!r) return;
  delete[] r->addresses;
  delete r;
}

}  // extern "C"

// ---------------------------------------------------------------- network state
// The TouchPad drops Wi-Fi often (on the reference device: "LinkLoss" twice a
// minute against a 5 GHz access point). webOS then removes the default route
// and re-adds it a few seconds later. Watch /proc/net/route and tell Cobalt
// (kSbEventTypeOsNetworkDisconnected / Connected), so it retries failed
// requests when the link comes back instead of leaving YouTube stuck.
namespace {
std::atomic<bool> g_net_up{true};

bool HasDefaultRoute() {
  FILE* f = fopen("/proc/net/route", "r");
  if (!f) return true;  // can't tell: assume connected
  char line[256];
  bool found = false;
  if (fgets(line, sizeof line, f)) {}  // header
  while (!found && fgets(line, sizeof line, f)) {
    char iface[32];
    unsigned dest = 1, flags = 0;
    if (sscanf(line, "%31s %x %*x %x", iface, &dest, &flags) == 3 && dest == 0 && (flags & 1 /* RTF_UP */) &&
        strcmp(iface, "lo") != 0)
      found = true;
  }
  fclose(f);
  return found;
}

void PostNetworkEvent(void* up) {
  SendEvent(up ? kSbEventTypeOsNetworkConnected : kSbEventTypeOsNetworkDisconnected, nullptr);
}

void* NetWatch(void*) {
  pthread_setname_np(pthread_self(), "vitayt_netwatch");
  bool up = HasDefaultRoute();
  g_net_up = up;
  int64_t down_since = 0, downs = 0;
  for (;;) {
    usleep(500000);
    bool now = HasDefaultRoute();
    if (now == up) continue;
    up = now;
    g_net_up = up;
    if (!up) { down_since = NowUs(); downs++; }
    PLOG("net: link %s%s", up ? "back" : "down",
         up ? (" after " + std::to_string((NowUs() - down_since) / 1000) + " ms (drop #" + std::to_string(downs) + ")").c_str()
            : "");
    // Events go to Cobalt from the main thread, like every other event.
    SbEventSchedule(PostNetworkEvent, up ? reinterpret_cast<void*>(1) : nullptr, 0);
  }
  return nullptr;
}
}  // namespace

void NetWatchStart() {
  pthread_t t;
  pthread_create(&t, nullptr, NetWatch, nullptr);
  pthread_detach(t);
}

bool NetIsUp() { return g_net_up; }

// ---------------------------------------------------------------- waiter
// Add/Remove/Wait are called only on the waiter's own thread (Starboard's
// contract); WakeUp from any thread, through the eventfd.
struct SbSocketWaiterPrivate {
  int epfd;
  int wakefd;
  struct Reg {
    void* context;
    SbSocketWaiterCallback callback;
    int interests;
    bool persistent;
  };
  std::map<SbSocket, Reg> regs;
};

namespace {
uint32_t EpollMask(int interests) {
  uint32_t m = 0;
  if (interests & kSbSocketWaiterInterestRead) m |= EPOLLIN;
  if (interests & kSbSocketWaiterInterestWrite) m |= EPOLLOUT;
  return m;
}
}  // namespace

extern "C" {

SbSocketWaiter SbSocketWaiterCreate() {
  int ep = epoll_create(64);  // epoll_create1 needs nothing we want here
  int wf = eventfd(0, 0);
  if (ep < 0 || wf < 0 || !SetNonBlocking(wf)) {
    if (ep >= 0) close(ep);
    if (wf >= 0) close(wf);
    return kSbSocketWaiterInvalid;
  }
  fcntl(ep, F_SETFD, FD_CLOEXEC);
  epoll_event ev = {};
  ev.events = EPOLLIN;
  ev.data.ptr = nullptr;  // null = the wake-up fd
  epoll_ctl(ep, EPOLL_CTL_ADD, wf, &ev);
  SbPlatformNoteCall("SbSocketWaiterCreate", "epoll");
  return new SbSocketWaiterPrivate{ep, wf, {}};
}

bool SbSocketWaiterDestroy(SbSocketWaiter w) {
  if (!w) return false;
  if (!w->regs.empty()) return false;  // Starboard: must be empty
  close(w->epfd);
  close(w->wakefd);
  delete w;
  return true;
}

bool SbSocketWaiterAdd(SbSocketWaiter w, SbSocket s, void* context, SbSocketWaiterCallback callback, int interests,
                       bool persistent) {
  if (!w || !s || !callback || !interests) return false;
  if (s->waiter && s->waiter != w) return false;
  if (w->regs.count(s)) return false;  // already registered
  epoll_event ev = {};
  ev.events = EpollMask(interests);
  ev.data.ptr = s;
  if (epoll_ctl(w->epfd, EPOLL_CTL_ADD, s->fd, &ev) != 0) return false;
  w->regs[s] = {context, callback, interests, persistent};
  s->waiter = w;
  return true;
}

bool SbSocketWaiterRemove(SbSocketWaiter w, SbSocket s) {
  if (!w || !s) return false;
  auto it = w->regs.find(s);
  if (it == w->regs.end()) return false;
  epoll_ctl(w->epfd, EPOLL_CTL_DEL, s->fd, nullptr);
  w->regs.erase(it);
  s->waiter = kSbSocketWaiterInvalid;
  return true;
}

SbSocketWaiterResult SbSocketWaiterWaitTimed(SbSocketWaiter w, int64_t duration) {
  if (!w) return kSbSocketWaiterResultInvalid;
  int64_t until = duration < 0 ? -1 : NowUs() + duration;
  for (;;) {
    int timeout_ms = -1;
    if (until >= 0) {
      int64_t left = until - NowUs();
      if (left <= 0) return kSbSocketWaiterResultTimedOut;
      timeout_ms = static_cast<int>((left + 999) / 1000);
    }
    epoll_event evs[32];
    int n = epoll_wait(w->epfd, evs, 32, timeout_ms);
    if (n < 0) {
      if (errno == EINTR) continue;
      return kSbSocketWaiterResultInvalid;
    }
    bool woken = false;
    for (int i = 0; i < n; i++) {
      if (!evs[i].data.ptr) {
        uint64_t v;
        while (read(w->wakefd, &v, sizeof v) > 0) {}
        woken = true;
        continue;
      }
      SbSocket s = static_cast<SbSocket>(evs[i].data.ptr);
      auto it = w->regs.find(s);  // an earlier callback may have removed it
      if (it == w->regs.end()) continue;
      SbSocketWaiterPrivate::Reg reg = it->second;
      int ready = 0;
      uint32_t e = evs[i].events;
      if (e & (EPOLLIN | EPOLLHUP | EPOLLERR)) ready |= kSbSocketWaiterInterestRead;
      if (e & (EPOLLOUT | EPOLLHUP | EPOLLERR)) ready |= kSbSocketWaiterInterestWrite;
      ready &= reg.interests;
      if (!ready) continue;
      if (!reg.persistent) SbSocketWaiterRemove(w, s);
      reg.callback(w, s, reg.context, ready);
    }
    if (woken) return kSbSocketWaiterResultWokenUp;
  }
}

void SbSocketWaiterWait(SbSocketWaiter w) { SbSocketWaiterWaitTimed(w, -1); }

void SbSocketWaiterWakeUp(SbSocketWaiter w) {
  if (!w) return;
  uint64_t one = 1;
  if (write(w->wakefd, &one, sizeof one) < 0) {}
}

}  // extern "C"
