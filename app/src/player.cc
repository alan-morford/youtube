// SbPlayer on FFmpeg (spike S4: NEON H.264 decodes 360p at 2.2x realtime on
// one Scorpion core) with decode-to-texture output.
//
//   WriteSamples ─► packet queues ─► worker thread ─► H.264 ─► frame queue ─► GetCurrentFrame
//                                    (one thread:   AAC/Opus ─► swresample ─► audio_out (SDL)
//                                     cpu1 is offline anyway)
//
// Audio is the master clock (audio_out reports the media time reaching the
// speaker); without an audio stream a wall clock runs from the seek point.
// GetCurrentFrame runs on Cobalt's render thread, with its GL context current:
// it picks the newest frame due, uploads its Y/U/V planes into three GL_ALPHA
// textures (as Cobalt's own Linux decode targets do) and returns an I420
// decode target over them.
#include <pthread.h>
#include <string.h>
#include <unistd.h>

#include <atomic>
#include <deque>
#include <string>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
}

#include "audio_out.h"
#include "platform.h"
#include "starboard/decode_target.h"
#include "starboard/gles.h"
#include "starboard/media.h"
#include "starboard/player.h"

struct SbDecodeTargetPrivate {
  SbDecodeTargetInfo info;
};

namespace {

constexpr size_t kMaxVideoPackets = 60;
constexpr size_t kMaxAudioPackets = 120;
constexpr size_t kMaxFrames = 4;           // decoded frames kept ahead
constexpr int kPrerollAudioFrames = kAudioOutRate / 4;  // 250 ms

std::atomic<SbPlayer> g_audio_owner{nullptr};
std::atomic<int> g_playing{0};
std::atomic<int> g_showing{0};  // live players that have shown a video frame
std::atomic<int64_t> g_last_shown_destroyed_us{0};  // players with playback rate > 0
std::atomic<int64_t> g_last_video_frame_us{0};  // last GetCurrentFrame that showed a new frame

AVPacket* CopyPacket(const SbPlayerSampleInfo& s) {
  AVPacket* p = av_packet_alloc();
  if (av_new_packet(p, s.buffer_size) < 0) { av_packet_free(&p); return nullptr; }
  memcpy(p->data, s.buffer, s.buffer_size);
  p->pts = p->dts = s.timestamp;
  if (s.type == kSbMediaTypeVideo && s.video_sample_info.is_key_frame) p->flags |= AV_PKT_FLAG_KEY;
  return p;
}

}  // namespace

struct SbPlayerPrivate {
  // creation
  SbPlayerDeallocateSampleFunc dealloc;
  SbPlayerDecoderStatusFunc decoder_status;
  SbPlayerStatusFunc status;
  SbPlayerErrorFunc error;
  void* ctx;
  SbDecodeTargetGraphicsContextProvider* provider;
  bool has_audio = false, has_video = false;

  // decoders (worker thread only)
  AVCodecContext* vdec = nullptr;
  AVCodecContext* adec = nullptr;
  SwrContext* swr = nullptr;
  AVFrame* scratch = nullptr;
  std::vector<int16_t> pcm;

  // shared state, under mu
  pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
  pthread_cond_t cv;
  pthread_t worker;
  bool quit = false;
  int ticket = SB_PLAYER_INITIAL_TICKET;
  bool seek_pending = false;
  int64_t seek_to = 0;
  SbPlayerState state = kSbPlayerStateInitialized;
  bool initialized_sent = false;
  bool seeking_once = false;  // a Seek has happened (feeding may start)
  std::deque<AVPacket*> vq, aq;
  bool v_need = false, a_need = false;   // a NeedsData is outstanding
  bool v_eos_in = false, a_eos_in = false;
  bool v_drained = false, a_drained = false;
  bool v_flushing = false;
  std::deque<AVFrame*> frames;           // decoded, in pts order
  double rate = 1.0;
  bool counted_playing = false;  // included in g_playing
  bool counted_showing = false;  // included in g_showing
  float volume = 1.f;
  bool eos_sent = false;
  // wall clock (no audio, or before audio starts)
  int64_t clock_base_pts = 0, clock_base_at = 0;
  bool clock_running = false;
  int64_t last_decoded_pts = -1;
  int width = 0, height = 0;
  int total_frames = 0, dropped_frames = 0;
  bool skipping = false;

  // render thread
  AVFrame* shown = nullptr;
  uint32_t tex[3] = {0, 0, 0};
  int tex_w[3] = {0, 0, 0}, tex_h[3] = {0, 0, 0};
  int64_t shown_pts = -1;
  SbDecodeTargetInfo shown_info = {};

  int64_t MediaTime();  // under mu
  void Worker();
  bool OpenDecoders(const SbPlayerCreationParam* p, std::string* why);
  void DecodeVideoOne();
  void DecodeAudioOne();
  void Flush();
  void Status(SbPlayerState s);
  void Fail(const char* msg);
};

namespace {

void* WorkerMain(void* p) {
  pthread_setname_np(pthread_self(), "vitayt_player");
  static_cast<SbPlayerPrivate*>(p)->Worker();
  return nullptr;
}

}  // namespace

void SbPlayerPrivate::Status(SbPlayerState s) {
  state = s;
  int t = ticket;
  pthread_mutex_unlock(&mu);
  status(this, ctx, s, t);
  pthread_mutex_lock(&mu);
}

void SbPlayerPrivate::Fail(const char* msg) {
  PLOG("player: error: %s", msg);
  pthread_mutex_unlock(&mu);
  error(this, ctx, kSbPlayerErrorDecode, msg);
  pthread_mutex_lock(&mu);
}

int64_t SbPlayerPrivate::MediaTime() {
  int64_t t;
  if (has_audio && g_audio_owner == this && state == kSbPlayerStatePresenting && AudioOutClock(&t))
    return std::max(t, seek_to);
  if (!clock_running) return clock_base_pts;
  return clock_base_pts + static_cast<int64_t>((NowUs() - clock_base_at) * rate);
}

bool SbPlayerPrivate::OpenDecoders(const SbPlayerCreationParam* p, std::string* why) {
  if (p->video_stream_info.codec != kSbMediaVideoCodecNone) {
    if (p->video_stream_info.codec != kSbMediaVideoCodecH264) { *why = "video codec not H.264"; return false; }
    const AVCodec* c = avcodec_find_decoder(AV_CODEC_ID_H264);
    vdec = c ? avcodec_alloc_context3(c) : nullptr;
    if (!vdec) { *why = "no H.264 decoder"; return false; }
    vdec->thread_count = 1;  // S4: a second thread never helped (cpu1 offline)
    vdec->pkt_timebase = AVRational{1, 1000000};
    if (avcodec_open2(vdec, c, nullptr) < 0) { *why = "avcodec_open2(h264) failed"; return false; }
    has_video = true;
    width = p->video_stream_info.frame_width;
    height = p->video_stream_info.frame_height;
  }
  const SbMediaAudioStreamInfo& a = p->audio_stream_info;
  if (a.codec != kSbMediaAudioCodecNone) {
    AVCodecID id = a.codec == kSbMediaAudioCodecAac ? AV_CODEC_ID_AAC
                   : a.codec == kSbMediaAudioCodecOpus ? AV_CODEC_ID_OPUS : AV_CODEC_ID_NONE;
    if (id == AV_CODEC_ID_NONE) { *why = "audio codec not AAC/Opus"; return false; }
    const AVCodec* c = avcodec_find_decoder(id);
    adec = c ? avcodec_alloc_context3(c) : nullptr;
    if (!adec) { *why = "no audio decoder"; return false; }
    adec->pkt_timebase = AVRational{1, 1000000};
    adec->sample_rate = a.samples_per_second;
    av_channel_layout_default(&adec->ch_layout, a.number_of_channels ? a.number_of_channels : 2);
    if (a.audio_specific_config_size && a.audio_specific_config) {
      adec->extradata = static_cast<uint8_t*>(av_mallocz(a.audio_specific_config_size + AV_INPUT_BUFFER_PADDING_SIZE));
      memcpy(adec->extradata, a.audio_specific_config, a.audio_specific_config_size);
      adec->extradata_size = a.audio_specific_config_size;
    }
    if (avcodec_open2(adec, c, nullptr) < 0) { *why = "avcodec_open2(audio) failed"; return false; }
    has_audio = true;
  }
  scratch = av_frame_alloc();
  return has_audio || has_video;
}

void SbPlayerPrivate::Flush() {  // under mu
  for (auto* p : vq) av_packet_free(&p);
  for (auto* p : aq) av_packet_free(&p);
  vq.clear();
  aq.clear();
  for (auto* f : frames) av_frame_free(&f);
  frames.clear();
  if (vdec) avcodec_flush_buffers(vdec);
  if (adec) avcodec_flush_buffers(adec);
  if (g_audio_owner == this) { AudioOutPause(true); AudioOutFlush(); }
  v_need = a_need = false;
  v_eos_in = a_eos_in = false;
  v_drained = !has_video;
  a_drained = !has_audio;
  v_flushing = false;
  eos_sent = false;
  clock_running = false;
  last_decoded_pts = -1;
  skipping = false;
}

// Decodes one packet (or drains at EOS). Called with mu held; drops it
// around the decoder call.
void SbPlayerPrivate::DecodeVideoOne() {
  AVPacket* pkt = nullptr;
  if (!vq.empty()) { pkt = vq.front(); vq.pop_front(); }
  else if (v_eos_in && !v_flushing) v_flushing = true;
  else return;
  // Behind schedule: skip non-reference frames until caught up.
  int64_t now = MediaTime();
  bool late = state == kSbPlayerStatePresenting && last_decoded_pts >= 0 && last_decoded_pts < now - 150000;
  if (late != skipping) {
    skipping = late;
    vdec->skip_frame = late ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;
    vdec->skip_loop_filter = late ? AVDISCARD_ALL : AVDISCARD_DEFAULT;
  }
  pthread_mutex_unlock(&mu);
  int r = avcodec_send_packet(vdec, pkt);  // null packet = drain
  if (pkt) av_packet_free(&pkt);
  std::deque<AVFrame*> got;
  bool drained = false;
  for (;;) {
    int rr = avcodec_receive_frame(vdec, scratch);
    if (rr == AVERROR_EOF) { drained = true; break; }
    if (rr < 0) break;
    AVFrame* f = av_frame_alloc();
    av_frame_move_ref(f, scratch);
    got.push_back(f);
  }
  pthread_mutex_lock(&mu);
  if (r < 0 && r != AVERROR(EAGAIN) && r != AVERROR_EOF) {
    static int logged = 0;
    if (logged++ < 10) PLOG("player: h264 decode error %d (skipped)", r);
  }
  for (AVFrame* f : got) {
    int64_t pts = f->best_effort_timestamp != AV_NOPTS_VALUE ? f->best_effort_timestamp : f->pts;
    f->pts = pts;
    total_frames++;
    if (pts < seek_to && !(frames.empty() && !shown)) {  // before the seek point: not shown
      av_frame_free(&f);
      continue;
    }
    last_decoded_pts = pts;
    width = f->width;
    height = f->height;
    auto it = frames.end();
    while (it != frames.begin() && (*(it - 1))->pts > pts) --it;  // keep pts order
    frames.insert(it, f);
  }
  if (drained) v_drained = true;
}

void SbPlayerPrivate::DecodeAudioOne() {
  AVPacket* pkt = nullptr;
  bool drain = false;
  if (!aq.empty()) { pkt = aq.front(); aq.pop_front(); }
  else if (a_eos_in) drain = true;
  else return;
  bool owner = g_audio_owner == this;
  pthread_mutex_unlock(&mu);
  avcodec_send_packet(adec, pkt);
  if (pkt) av_packet_free(&pkt);
  bool drained = false;
  for (;;) {
    int rr = avcodec_receive_frame(adec, scratch);
    if (rr == AVERROR_EOF) { drained = true; break; }
    if (rr < 0) break;
    if (!swr) {
      AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
      if (swr_alloc_set_opts2(&swr, &stereo, AV_SAMPLE_FMT_S16, kAudioOutRate, &scratch->ch_layout,
                              static_cast<AVSampleFormat>(scratch->format), scratch->sample_rate, 0, nullptr) < 0 ||
          swr_init(swr) < 0) {
        PLOG("player: swresample init failed");
        swr_free(&swr);
        break;
      }
      PLOG("player: audio %d Hz %d ch format %d -> 48000 Hz stereo S16", scratch->sample_rate,
           scratch->ch_layout.nb_channels, scratch->format);
    }
    int out_max = swr_get_out_samples(swr, scratch->nb_samples);
    pcm.resize(std::max(out_max, 1) * 2);
    uint8_t* out = reinterpret_cast<uint8_t*>(pcm.data());
    int n = swr_convert(swr, &out, out_max, const_cast<const uint8_t**>(scratch->extended_data), scratch->nb_samples);
    int64_t pts = scratch->best_effort_timestamp != AV_NOPTS_VALUE ? scratch->best_effort_timestamp : scratch->pts;
    av_frame_unref(scratch);
    if (n <= 0 || !owner) continue;
    // Drop audio before the seek point (the stream starts at a keyframe).
    int skip = 0;
    if (pts < seek_to) skip = std::min<int64_t>(n, (seek_to - pts) * kAudioOutRate / 1000000);
    int16_t* p = pcm.data() + skip * 2;
    int left = n - skip;
    int64_t at = pts + int64_t(skip) * 1000000 / kAudioOutRate;
    while (left > 0) {  // ring full: wait for the speaker (bounded)
      int w = AudioOutWrite(p, left, at);
      p += w * 2;
      left -= w;
      at += int64_t(w) * 1000000 / kAudioOutRate;
      if (left > 0) usleep(10000);
      pthread_mutex_lock(&mu);
      bool stop = quit || seek_pending;
      pthread_mutex_unlock(&mu);
      if (stop) break;
    }
  }
  pthread_mutex_lock(&mu);
  if (drain) a_drained = true;  // EOS: the decoder was drained above
  (void)drained;
}

void SbPlayerPrivate::Worker() {
  pthread_mutex_lock(&mu);
  if (!initialized_sent) { initialized_sent = true; Status(kSbPlayerStateInitialized); }
  while (!quit) {
    if (seek_pending) {
      seek_pending = false;
      Flush();
      Status(kSbPlayerStatePrerolling);
      seeking_once = true;
      PLOG("player: seek to %.3f s (ticket %d)", seek_to / 1e6, ticket);
    }
    if (!seeking_once) { pthread_cond_wait(&cv, &mu); continue; }
    int t = ticket;
    // ask for more data where there is room
    if (has_video && !v_need && !v_eos_in && vq.size() < kMaxVideoPackets) {
      v_need = true;
      pthread_mutex_unlock(&mu);
      decoder_status(this, ctx, kSbMediaTypeVideo, kSbPlayerDecoderStateNeedsData, t);
      pthread_mutex_lock(&mu);
      continue;
    }
    if (has_audio && !a_need && !a_eos_in && aq.size() < kMaxAudioPackets) {
      a_need = true;
      pthread_mutex_unlock(&mu);
      decoder_status(this, ctx, kSbMediaTypeAudio, kSbPlayerDecoderStateNeedsData, t);
      pthread_mutex_lock(&mu);
      continue;
    }
    bool worked = false;
    // audio first: an underrun is audible, a late frame mostly isn't
    if (has_audio && !a_drained && (!aq.empty() || a_eos_in) &&
        (g_audio_owner != this || AudioOutQueuedFrames() < kAudioOutRate)) {
      DecodeAudioOne();
      worked = true;
    }
    if (has_video && !v_drained && (!vq.empty() || v_eos_in) && frames.size() < kMaxFrames) {
      DecodeVideoOne();
      worked = true;
    }
    // preroll -> presenting
    if (state == kSbPlayerStatePrerolling) {
      bool v_ready = !has_video || !frames.empty() || v_drained;
      bool a_ready = !has_audio || g_audio_owner != this || a_drained || AudioOutQueuedFrames() >= kPrerollAudioFrames;
      if (v_ready && a_ready) {
        clock_base_pts = seek_to;
        clock_base_at = NowUs();
        clock_running = rate > 0;
        if (g_audio_owner == this && rate > 0) AudioOutPause(false);
        PLOG("player: presenting at %.3f s (%zu frames, %d audio frames queued)", seek_to / 1e6, frames.size(),
             g_audio_owner == this ? AudioOutQueuedFrames() : 0);
        Status(kSbPlayerStatePresenting);
      }
    }
    // end of stream: everything decoded and played out
    if (state == kSbPlayerStatePresenting && !eos_sent && v_drained && a_drained && frames.empty() &&
        (g_audio_owner != this || AudioOutQueuedFrames() == 0)) {
      eos_sent = true;
      PLOG("player: end of stream");
      Status(kSbPlayerStateEndOfStream);
    }
    if (!worked) {
      struct timespec ts;
      clock_gettime(CLOCK_MONOTONIC, &ts);
      ts.tv_nsec += 5 * 1000000;
      if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
      pthread_cond_timedwait(&cv, &mu, &ts);
    }
  }
  pthread_mutex_unlock(&mu);
}

// ---------------------------------------------------------------- render thread
namespace {

void UploadPlane(const SbGlesInterface* gl, SbPlayerPrivate* p, int i, const uint8_t* data, int stride, int w, int h) {
  if (!p->tex[i]) {
    gl->glGenTextures(1, &p->tex[i]);
    gl->glBindTexture(SB_GL_TEXTURE_2D, p->tex[i]);
    gl->glTexParameteri(SB_GL_TEXTURE_2D, SB_GL_TEXTURE_MIN_FILTER, SB_GL_LINEAR);
    gl->glTexParameteri(SB_GL_TEXTURE_2D, SB_GL_TEXTURE_MAG_FILTER, SB_GL_LINEAR);
    gl->glTexParameteri(SB_GL_TEXTURE_2D, SB_GL_TEXTURE_WRAP_S, SB_GL_CLAMP_TO_EDGE);
    gl->glTexParameteri(SB_GL_TEXTURE_2D, SB_GL_TEXTURE_WRAP_T, SB_GL_CLAMP_TO_EDGE);
  } else {
    gl->glBindTexture(SB_GL_TEXTURE_2D, p->tex[i]);
  }
  // ES2 has no UNPACK_ROW_LENGTH: the texture is |stride| wide and the
  // decode target's content region crops it to |w|.
  if (p->tex_w[i] != stride || p->tex_h[i] != h) {
    gl->glTexImage2D(SB_GL_TEXTURE_2D, 0, SB_GL_ALPHA, stride, h, 0, SB_GL_ALPHA, SB_GL_UNSIGNED_BYTE, data);
    p->tex_w[i] = stride;
    p->tex_h[i] = h;
  } else {
    gl->glTexSubImage2D(SB_GL_TEXTURE_2D, 0, 0, 0, stride, h, SB_GL_ALPHA, SB_GL_UNSIGNED_BYTE, data);
  }
  SbDecodeTargetInfoPlane& pl = p->shown_info.planes[i];
  pl.texture = p->tex[i];
  pl.gl_texture_target = SB_GL_TEXTURE_2D;
  pl.gl_texture_format = SB_GL_ALPHA;
  pl.width = stride;
  pl.height = h;
  // Cobalt reads the region in GL texture space (rows counted from the
  // bottom), so top = h and bottom = 0. It only matters once the region is
  // smaller than the texture (480p: 854 px rows padded to the stride); with
  // top = 0 those videos played upside down.
  pl.content_region = {0.f, static_cast<float>(h), static_cast<float>(w), 0.f};
}

void Upload(SbPlayerPrivate* p, AVFrame* f) {
  const SbGlesInterface* gl = RealGles();
  int32_t old_tex = 0, old_active = 0, old_align = 4;
  gl->glGetIntegerv(SB_GL_ACTIVE_TEXTURE, &old_active);
  gl->glActiveTexture(SB_GL_TEXTURE0);
  gl->glGetIntegerv(SB_GL_TEXTURE_BINDING_2D, &old_tex);
  gl->glGetIntegerv(SB_GL_UNPACK_ALIGNMENT, &old_align);
  gl->glPixelStorei(SB_GL_UNPACK_ALIGNMENT, 1);
  int cw = (f->width + 1) / 2, ch = (f->height + 1) / 2;
  UploadPlane(gl, p, 0, f->data[0], f->linesize[0], f->width, f->height);
  UploadPlane(gl, p, 1, f->data[1], f->linesize[1], cw, ch);
  UploadPlane(gl, p, 2, f->data[2], f->linesize[2], cw, ch);
  gl->glPixelStorei(SB_GL_UNPACK_ALIGNMENT, old_align);
  gl->glBindTexture(SB_GL_TEXTURE_2D, old_tex);
  gl->glActiveTexture(old_active);
  p->shown_info.format = kSbDecodeTargetFormat3PlaneYUVI420;
  p->shown_info.is_opaque = true;
  p->shown_info.width = f->width;
  p->shown_info.height = f->height;
}

struct DeleteCtx { uint32_t tex[3]; };
void DeleteTextures(void* c) {
  auto* d = static_cast<DeleteCtx*>(c);
  for (uint32_t t : d->tex)
    if (t) RealGles()->glDeleteTextures(1, &t);
}

}  // namespace

bool PlayerIsPlaying() { return g_playing > 0; }

// A video is really moving: some player has rate > 0 and a new frame was shown
// in the last 3 s. A rate > 0 alone stays set at the end of a video and while a
// stream is stuck buffering.
bool PlayerFramesMoving() {
  if (g_playing <= 0) return false;
  int64_t t = g_last_video_frame_us;
  return t && NowUs() - t < 3000000;
}

// A video player is open and has shown a picture: full-screen playback,
// paused or not (YouTube destroys the player when the video is left). Also
// for 2 s after one closes: a quality change replaces the player, and the
// page shouldn't jump out of the letterbox and back meanwhile.
bool PlayerVideoActive() {
  if (g_showing > 0) return true;
  int64_t t = g_last_shown_destroyed_us;
  return t && NowUs() - t < 2000000;
}

// ---------------------------------------------------------------- Starboard API
extern "C" {

SbPlayerOutputMode SbPlayerGetPreferredOutputMode(const SbPlayerCreationParam* p) {
  return p && p->drm_system == kSbDrmSystemInvalid ? kSbPlayerOutputModeDecodeToTexture : kSbPlayerOutputModeInvalid;
}

SbPlayer SbPlayerCreate(SbWindow, const SbPlayerCreationParam* param, SbPlayerDeallocateSampleFunc dealloc,
                        SbPlayerDecoderStatusFunc decoder_status, SbPlayerStatusFunc status, SbPlayerErrorFunc error,
                        void* ctx, SbDecodeTargetGraphicsContextProvider* provider) {
  if (!param || !dealloc || !decoder_status || !status || !error) return kSbPlayerInvalid;
  PLOG("player: create video=%d (%s %dx%d) audio=%d (%s %u Hz %u ch) mode=%d drm=%p", param->video_stream_info.codec,
       param->video_stream_info.mime ? param->video_stream_info.mime : "", param->video_stream_info.frame_width,
       param->video_stream_info.frame_height, param->audio_stream_info.codec,
       param->audio_stream_info.mime ? param->audio_stream_info.mime : "", param->audio_stream_info.samples_per_second,
       param->audio_stream_info.number_of_channels, param->output_mode, (void*)param->drm_system);
  MediaPlayerCreated(param->drm_system != kSbDrmSystemInvalid);
  if (param->drm_system != kSbDrmSystemInvalid || param->output_mode != kSbPlayerOutputModeDecodeToTexture) {
    PLOG("player: refused: needs DRM or punch-out");
    return kSbPlayerInvalid;
  }
  auto* p = new SbPlayerPrivate;
  p->dealloc = dealloc;
  p->decoder_status = decoder_status;
  p->status = status;
  p->error = error;
  p->ctx = ctx;
  p->provider = provider;
  std::string why;
  if (!p->OpenDecoders(param, &why)) {
    PLOG("player: refused: %s", why.c_str());
    avcodec_free_context(&p->vdec);
    avcodec_free_context(&p->adec);
    av_frame_free(&p->scratch);
    delete p;
    return kSbPlayerInvalid;
  }
  if (p->has_audio) {
    if (AudioOutOpen()) {
      AudioOutFlush();
      AudioOutPause(true);
      g_audio_owner = p;
    } else {
      PLOG("player: no audio output: playing video only");
    }
  }
  pthread_condattr_t a;
  pthread_condattr_init(&a);
  pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
  pthread_cond_init(&p->cv, &a);
  pthread_condattr_destroy(&a);
  p->v_drained = !p->has_video;
  p->a_drained = !p->has_audio;
  pthread_create(&p->worker, nullptr, WorkerMain, p);
  return p;
}

void SbPlayerDestroy(SbPlayer p) {
  if (!p) return;
  pthread_mutex_lock(&p->mu);
  p->quit = true;
  pthread_cond_signal(&p->cv);
  pthread_mutex_unlock(&p->mu);
  pthread_join(p->worker, nullptr);
  if (p->counted_playing) g_playing--;
  if (p->counted_showing) {
    g_showing--;
    g_last_shown_destroyed_us = NowUs();
  }
  if (g_audio_owner == p) {
    AudioOutPause(true);
    AudioOutFlush();
    g_audio_owner = nullptr;
  }
  p->status(p, p->ctx, kSbPlayerStateDestroyed, p->ticket);
  pthread_mutex_lock(&p->mu);
  p->Flush();
  pthread_mutex_unlock(&p->mu);
  if (p->shown) av_frame_free(&p->shown);
  if ((p->tex[0] || p->tex[1] || p->tex[2]) && p->provider && p->provider->gles_context_runner) {
    DeleteCtx d = {{p->tex[0], p->tex[1], p->tex[2]}};
    SbDecodeTargetRunInGlesContext(p->provider, DeleteTextures, &d);
  }
  avcodec_free_context(&p->vdec);
  avcodec_free_context(&p->adec);
  swr_free(&p->swr);
  av_frame_free(&p->scratch);
  PLOG("player: destroyed (%d frames decoded, %d dropped, %lld audio underruns)", p->total_frames, p->dropped_frames,
       (long long)AudioOutUnderruns());
  delete p;
}

void SbPlayerSeek(SbPlayer p, int64_t seek_to, int ticket) {
  if (!p) return;
  pthread_mutex_lock(&p->mu);
  p->seek_to = seek_to;
  p->ticket = ticket;
  p->seek_pending = true;
  pthread_cond_signal(&p->cv);
  pthread_mutex_unlock(&p->mu);
}

void SbPlayerWriteSamples(SbPlayer p, SbMediaType type, const SbPlayerSampleInfo* infos, int count) {
  if (!p || !infos) return;
  for (int i = 0; i < count; i++) {
    AVPacket* pkt = CopyPacket(infos[i]);
    p->dealloc(p, p->ctx, infos[i].buffer);  // copied: Cobalt may reuse it now
    if (!pkt) continue;
    pthread_mutex_lock(&p->mu);
    (type == kSbMediaTypeVideo ? p->vq : p->aq).push_back(pkt);
    pthread_mutex_unlock(&p->mu);
  }
  pthread_mutex_lock(&p->mu);
  (type == kSbMediaTypeVideo ? p->v_need : p->a_need) = false;
  pthread_cond_signal(&p->cv);
  pthread_mutex_unlock(&p->mu);
}

int SbPlayerGetMaximumNumberOfSamplesPerWrite(SbPlayer, SbMediaType) { return 1; }

void SbPlayerWriteEndOfStream(SbPlayer p, SbMediaType type) {
  if (!p) return;
  pthread_mutex_lock(&p->mu);
  if (type == kSbMediaTypeVideo) { p->v_eos_in = true; p->v_need = false; }
  else { p->a_eos_in = true; p->a_need = false; }
  pthread_cond_signal(&p->cv);
  pthread_mutex_unlock(&p->mu);
}

void SbPlayerSetBounds(SbPlayer, int, int, int, int, int) {}  // decode-to-texture: Cobalt places it

bool SbPlayerSetPlaybackRate(SbPlayer p, double rate) {
  if (!p) return false;
  if (rate != 0.0 && rate != 1.0) return false;  // no time-stretching yet
  pthread_mutex_lock(&p->mu);
  int64_t now_media = p->MediaTime();
  p->rate = rate;
  if ((rate > 0) != p->counted_playing) {
    PLOG("player: playback rate %.1f", rate);
    p->counted_playing = rate > 0;
    g_playing += rate > 0 ? 1 : -1;
  }
  p->clock_base_pts = now_media;
  p->clock_base_at = NowUs();
  p->clock_running = rate > 0 && p->state == kSbPlayerStatePresenting;
  if (g_audio_owner == p) AudioOutPause(rate == 0 || p->state != kSbPlayerStatePresenting);
  pthread_mutex_unlock(&p->mu);
  return true;
}

void SbPlayerSetVolume(SbPlayer p, double volume) {
  if (!p) return;
  p->volume = static_cast<float>(volume);
  if (g_audio_owner == p) AudioOutSetVolume(p->volume);
}

void SbPlayerGetInfo(SbPlayer p, SbPlayerInfo* out) {
  if (!p || !out) return;
  memset(out, 0, sizeof *out);
  pthread_mutex_lock(&p->mu);
  out->current_media_timestamp = p->MediaTime();
  out->duration = SB_PLAYER_NO_DURATION;
  out->frame_width = p->width;
  out->frame_height = p->height;
  out->is_paused = p->rate == 0;
  out->volume = p->volume;
  out->total_video_frames = p->total_frames;
  out->dropped_video_frames = p->dropped_frames;
  out->playback_rate = p->rate;
  pthread_mutex_unlock(&p->mu);
}

SbDecodeTarget SbPlayerGetCurrentFrame(SbPlayer p) {
  if (!p || !p->has_video) return kSbDecodeTargetInvalid;
  pthread_mutex_lock(&p->mu);
  int64_t now = p->MediaTime();
  AVFrame* pick = nullptr;
  // newest frame that is due; frames passed over are dropped
  while (!p->frames.empty() && (p->frames.front()->pts <= now || (!p->shown && !pick))) {
    if (pick) { av_frame_free(&pick); p->dropped_frames++; }
    pick = p->frames.front();
    p->frames.pop_front();
    if (!p->shown) break;  // first frame after a seek: show it right away
  }
  pthread_cond_signal(&p->cv);  // room for the decoder
  pthread_mutex_unlock(&p->mu);
  if (pick) {
    g_last_video_frame_us = NowUs();
    if (!p->counted_showing) { p->counted_showing = true; g_showing++; }
    if (p->shown) av_frame_free(&p->shown);
    p->shown = pick;
    p->shown_pts = pick->pts;
    if (GlContextCurrent()) Upload(p, pick);
  }
  if (!p->shown || !p->tex[0]) return kSbDecodeTargetInvalid;
  auto* t = new SbDecodeTargetPrivate;
  t->info = p->shown_info;
  return t;
}

bool SbPlayerGetAudioConfiguration(SbPlayer p, int index, SbMediaAudioConfiguration* out) {
  if (!p || index != 0 || !out) return false;
  return SbMediaGetAudioConfiguration(0, out);
}

void SbDecodeTargetRelease(SbDecodeTarget t) { delete t; }

bool SbDecodeTargetGetInfo(SbDecodeTarget t, SbDecodeTargetInfo* out) {
  if (!t || !out) return false;
  *out = t->info;
  return true;
}

}  // extern "C"
