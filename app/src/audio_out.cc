// PCM output through SDL 1.2 audio (Palm SDL -> PulseAudio on webOS).
//
// One output, 48 kHz interleaved S16 stereo: the player resamples every
// stream to that. The ring carries the media timestamp of each written block,
// so the SDL callback knows which media time is reaching the speaker; that is
// the player's master clock while audio plays.
#include <pthread.h>
#include <string.h>

#include <deque>
#include <vector>

#include "SDL.h"
#include "audio_out.h"
#include "platform.h"

namespace {

constexpr int kRate = kAudioOutRate;
constexpr int kChannels = 2;
constexpr int kCapacityFrames = kRate * 2;  // 2 s ring

pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
bool g_open = false, g_paused = true;
std::vector<int16_t> g_ring(kCapacityFrames * kChannels);
int g_read = 0, g_count = 0;  // in frames
struct Block { int64_t pts; int frames; };
std::deque<Block> g_blocks;   // timestamps of what is in the ring, in order
float g_volume = 1.f;
int64_t g_clock_pts = -1;     // media time at the start of the last callback's data
int64_t g_clock_at = 0;       // NowUs() of that callback
int64_t g_latency_us = 60000; // SDL buffer + PulseAudio, estimated
int64_t g_underruns = 0;

void Callback(void*, Uint8* stream, int len) {
  int16_t* out = reinterpret_cast<int16_t*>(stream);
  int want = len / (kChannels * 2);
  pthread_mutex_lock(&g_mu);
  if (!g_blocks.empty()) {
    g_clock_pts = g_blocks.front().pts;
    g_clock_at = NowUs();
  }
  int got = 0;
  while (got < want && g_count > 0) {
    int run = std::min(want - got, std::min(g_count, kCapacityFrames - g_read));
    const int16_t* src = &g_ring[g_read * kChannels];
    if (g_volume >= 0.999f) {
      memcpy(out + got * kChannels, src, run * kChannels * 2);
    } else {
      int v = static_cast<int>(g_volume * 32768);
      for (int i = 0; i < run * kChannels; i++) out[got * kChannels + i] = static_cast<int16_t>((src[i] * v) >> 15);
    }
    g_read = (g_read + run) % kCapacityFrames;
    g_count -= run;
    got += run;
    // advance the block timestamps over what was consumed
    int left = run;
    while (left > 0 && !g_blocks.empty()) {
      Block& b = g_blocks.front();
      int take = std::min(left, b.frames);
      b.frames -= take;
      b.pts += int64_t(take) * 1000000 / kRate;
      left -= take;
      if (b.frames == 0) g_blocks.pop_front();
    }
  }
  if (got < want) {
    memset(out + got * kChannels, 0, (want - got) * kChannels * 2);
    if (got == 0 && g_clock_pts >= 0) g_underruns++;
  }
  pthread_mutex_unlock(&g_mu);
}

}  // namespace

bool AudioOutOpen() {
  if (g_open) return true;
  if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
    PLOG("audio: SDL_InitSubSystem(AUDIO) failed: %s", SDL_GetError());
    return false;
  }
  SDL_AudioSpec want = {}, have = {};
  want.freq = kRate;
  want.format = AUDIO_S16SYS;
  want.channels = kChannels;
  want.samples = 1024;
  want.callback = Callback;
  if (SDL_OpenAudio(&want, &have) != 0) {
    PLOG("audio: SDL_OpenAudio failed: %s", SDL_GetError());
    return false;
  }
  if (have.freq != kRate || have.channels != kChannels || have.format != AUDIO_S16SYS) {
    PLOG("audio: device gave %d Hz %d ch format 0x%x, need %d Hz stereo S16", have.freq, have.channels, have.format,
         kRate);
    SDL_CloseAudio();
    return false;
  }
  g_latency_us = int64_t(have.samples) * 1000000 / kRate + 40000;
  g_open = true;
  g_paused = true;
  PLOG("audio: open %d Hz stereo, %d-frame buffer, latency estimate %lld ms", have.freq, have.samples,
       (long long)g_latency_us / 1000);
  return true;
}

void AudioOutClose() {
  if (!g_open) return;
  SDL_CloseAudio();
  g_open = false;
  AudioOutFlush();
}

int AudioOutWrite(const int16_t* frames, int n, int64_t pts) {
  pthread_mutex_lock(&g_mu);
  int room = kCapacityFrames - g_count;
  if (n > room) n = room;
  int w = (g_read + g_count) % kCapacityFrames;
  for (int done = 0; done < n;) {
    int run = std::min(n - done, kCapacityFrames - w);
    memcpy(&g_ring[w * kChannels], frames + done * kChannels, run * kChannels * 2);
    w = (w + run) % kCapacityFrames;
    done += run;
  }
  g_count += n;
  if (n > 0) g_blocks.push_back({pts, n});
  pthread_mutex_unlock(&g_mu);
  return n;
}

int AudioOutQueuedFrames() {
  pthread_mutex_lock(&g_mu);
  int n = g_count;
  pthread_mutex_unlock(&g_mu);
  return n;
}

int AudioOutFreeFrames() { return kCapacityFrames - AudioOutQueuedFrames(); }

void AudioOutFlush() {
  pthread_mutex_lock(&g_mu);
  g_read = g_count = 0;
  g_blocks.clear();
  g_clock_pts = -1;
  pthread_mutex_unlock(&g_mu);
}

void AudioOutPause(bool paused) {
  if (!g_open || paused == g_paused) return;
  g_paused = paused;
  SDL_PauseAudio(paused ? 1 : 0);
  pthread_mutex_lock(&g_mu);
  g_clock_at = NowUs();  // don't extrapolate across the pause
  pthread_mutex_unlock(&g_mu);
}

void AudioOutSetVolume(float v) {
  pthread_mutex_lock(&g_mu);
  g_volume = v < 0 ? 0 : v > 1 ? 1 : v;
  pthread_mutex_unlock(&g_mu);
}

bool AudioOutClock(int64_t* media_us) {
  pthread_mutex_lock(&g_mu);
  bool ok = g_clock_pts >= 0;
  if (ok) {
    int64_t since = g_paused ? 0 : NowUs() - g_clock_at;
    if (since > 100000) since = 100000;  // the callback stalled: don't run ahead
    *media_us = g_clock_pts + since - g_latency_us;
  }
  pthread_mutex_unlock(&g_mu);
  return ok;
}

int64_t AudioOutUnderruns() { return g_underruns; }
