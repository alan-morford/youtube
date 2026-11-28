// Media capabilities, buffer budgets, audio sink and DRM.
//
// Playback itself is player.cc (FFmpeg H.264 + AAC/Opus, decode-to-texture,
// SDL audio). What can play is decided here, from spike S4: software H.264
// on one Scorpion core manages 360p30 at 2.2x realtime and 480p30 only just,
// yet on the device 480p plays well enough for the user, so the default
// ceiling is 480p (config max_video_height=360 for less CPU). No VP9/AV1, no
// DRM (no Widevine on webOS 3). The SbAudioSink API stays unsupported: the
// player writes PCM straight to SDL audio.
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <set>
#include <string>

#include "platform.h"
#include "starboard/audio_sink.h"
#include "starboard/drm.h"
#include "starboard/media.h"

extern "C" {

// ---------------------------------------------------------------- media policy
namespace {
// Pulls "width=N" / "height=N" style parameters out of a Cobalt mime string.
int Param(const char* mime, const char* key) {
  const char* p = strstr(mime, key);
  return p ? atoi(p + strlen(key)) : 0;
}
}  // namespace

SbMediaSupportType SbMediaCanPlayMimeAndKeySystem(const char* mime, const char* key_system) {
  if (!mime) mime = "";
  SbMediaSupportType r = kSbMediaSupportTypeNotSupported;
  if (!key_system || !*key_system) {
    bool has_codecs = strstr(mime, "codecs") != nullptr;
    bool h264 = strstr(mime, "video/mp4") && (!has_codecs || strstr(mime, "avc1") || strstr(mime, "avc3"));
    bool aac = strstr(mime, "audio/mp4") && (!has_codecs || strstr(mime, "mp4a.40"));
    bool opus = strstr(mime, "audio/webm") && strstr(mime, "opus");
    int w = Param(mime, "width="), h = Param(mime, "height="), fps = Param(mime, "framerate=");
    // Sizes are checked orientation-free: a portrait video (Shorts, 480x854)
    // decodes like its landscape twin. With only one side given, it is taken
    // as a landscape probe. Up to 360p may run at 60 fps (about the pixel
    // rate of 480p30): some videos have no 30 fps H.264 version at all, and
    // refusing every format makes YouTube say "format not supported".
    int max_h = g_cfg.max_video_height, max_w = max_h * 16 / 9 + 2;
    int lo = (w && h) ? std::min(w, h) : h, hi = (w && h) ? std::max(w, h) : w;
    int max_fps = (lo && lo <= 360 && hi <= 642) ? 60 : 30;
    if (h264 && hi <= max_w && lo <= max_h && fps <= max_fps && !strstr(mime, "decode-to-texture=false") &&
        !strstr(mime, "cryptoblockformat") && !strstr(mime, "eotf=smpte") && !strstr(mime, "eotf=arib"))
      r = kSbMediaSupportTypeProbably;
    int ch = Param(mime, "channels=");
    if ((aac || opus) && ch <= 2) r = kSbMediaSupportTypeProbably;
  }
  // Each distinct query once (YouTube repeats them per video).
  static std::set<std::string> seen;
  static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
  pthread_mutex_lock(&mu);
  bool fresh = seen.size() < 300 && seen.insert(std::string(mime) + "|" + (key_system ? key_system : "")).second;
  pthread_mutex_unlock(&mu);
  if (fresh)
    PLOG("media: can play '%s' key_system='%s'? %s", mime, key_system ? key_system : "",
         r == kSbMediaSupportTypeProbably ? "yes" : "no");
  return r;
}
bool SbMediaGetAudioConfiguration(int index, SbMediaAudioConfiguration* out) {
  if (index != 0 || !out) return false;
  memset(out, 0, sizeof *out);
  out->connector = kSbMediaAudioConnectorBuiltIn;
  out->latency = 0;
  out->coding_type = kSbMediaAudioCodingTypePcm;
  out->number_of_channels = 2;
  return true;
}
bool SbMediaIsBufferPoolAllocateOnDemand() { return true; }
int SbMediaGetInitialBufferCapacity() { return 8 * 1024 * 1024; }
int SbMediaGetBufferAllocationUnit() { return 1 * 1024 * 1024; }
int SbMediaGetAudioBufferBudget() { return 5 * 1024 * 1024; }
int SbMediaGetBufferAlignment() { return 1; }
int SbMediaGetBufferPadding() { return 0; }
int64_t SbMediaGetBufferGarbageCollectionDurationThreshold() { return 170ll * 1000000; }
int SbMediaGetProgressiveBufferBudget(SbMediaVideoCodec, int, int, int) { return 12 * 1024 * 1024; }
int SbMediaGetVideoBufferBudget(SbMediaVideoCodec, int, int, int) { return 16 * 1024 * 1024; }

// ---------------------------------------------------------------- audio sink
int SbAudioSinkGetMaxChannels() { return 2; }
bool SbAudioSinkIsAudioSampleTypeSupported(SbMediaAudioSampleType) { return false; }
bool SbAudioSinkIsAudioFrameStorageTypeSupported(SbMediaAudioFrameStorageType) { return false; }
int SbAudioSinkGetNearestSupportedSampleFrequency(int hz) { return hz > 0 ? 48000 : 0; }
int SbAudioSinkGetMinBufferSizeInFrames(int, SbMediaAudioSampleType, int) { return 4096; }
SbAudioSink SbAudioSinkCreate(int, int, SbMediaAudioSampleType, SbMediaAudioFrameStorageType, SbAudioSinkFrameBuffers,
                              int, SbAudioSinkUpdateSourceStatusFunc, SbAudioSinkConsumeFramesFunc, void*) {
  PLOG("media: SbAudioSinkCreate refused (audio is Phase 3)");
  return kSbAudioSinkInvalid;
}
bool SbAudioSinkIsValid(SbAudioSink sink) { return sink != kSbAudioSinkInvalid; }
void SbAudioSinkDestroy(SbAudioSink) {}

// ---------------------------------------------------------------- DRM (none: no Widevine on webOS 3)
SbDrmSystem SbDrmCreateSystem(const char* key_system, void*, SbDrmSessionUpdateRequestFunc, SbDrmSessionUpdatedFunc,
                              SbDrmSessionKeyStatusesChangedFunc, SbDrmServerCertificateUpdatedFunc,
                              SbDrmSessionClosedFunc) {
  PLOG("media: SbDrmCreateSystem(%s) refused: no CDM", key_system ? key_system : "");
  return kSbDrmSystemInvalid;
}
void SbDrmGenerateSessionUpdateRequest(SbDrmSystem, int, const char*, const void*, int) {}
void SbDrmUpdateSession(SbDrmSystem, int, const void*, int, const void*, int) {}
void SbDrmCloseSession(SbDrmSystem, const void*, int) {}
bool SbDrmIsServerCertificateUpdatable(SbDrmSystem) { return false; }
void SbDrmUpdateServerCertificate(SbDrmSystem, int, const void*, int) {}
const void* SbDrmGetMetrics(SbDrmSystem, int* size) {
  if (size) *size = 0;
  return nullptr;
}
void SbDrmDestroySystem(SbDrmSystem) {}

}  // extern "C"
