/* S4 decode-bench: how fast can the TouchPad decode YouTube-style H.264 in
 * software (FFmpeg 6.1, NEON)? The PDK exposes no hardware decoder, so this
 * sets the realistic resolution ceiling for a Cobalt SbPlayer on webOS.
 *
 * Decodes every .mp4 in the app's clips/ directory (Big Buck Bunny H.264, 360p/720p/1080p,
 * 30 fps) under several configurations and reports decode fps vs. the clip's
 * own frame rate. Realtime needs >= ~1.25x headroom, because the UI, audio,
 * JS and GPU upload also need CPU.
 *
 * Pass criterion for the port: 480p30 realtime. 480p cost is estimated as
 * (854*480)/(640*360) = 1.78x the 360p per-frame cost; it's reported below.
 */
#include "spike.h"

#include <dirent.h>
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
#include <sys/resource.h>

typedef struct {
  const char* name;
  int threads;
  int thread_type;     /* FF_THREAD_FRAME / FF_THREAD_SLICE */
  int skip_loop_filter;/* 1 = AVDISCARD_ALL for the deblocking filter (lower quality, faster) */
  int fast;            /* AV_CODEC_FLAG2_FAST */
} Config;

static const Config kConfigs[] = {
    {"1 thread", 1, 0, 0, 0},
    {"2 threads frame", 2, FF_THREAD_FRAME, 0, 0},
    {"2 threads slice", 2, FF_THREAD_SLICE, 0, 0},
    {"2t frame + fast", 2, FF_THREAD_FRAME, 0, 1},
    {"2t frame + skip deblock", 2, FF_THREAD_FRAME, 1, 1},
};

static double cpu_seconds(void) {
  struct rusage ru;
  getrusage(RUSAGE_SELF, &ru);
  return ru.ru_utime.tv_sec + ru.ru_stime.tv_sec + (ru.ru_utime.tv_usec + ru.ru_stime.tv_usec) / 1e6;
}

/* Returns decode fps (or -1). Fills *src_fps and *height.
 * quiet: 1 = log nothing, 0 = log the decode line, 2 = also log clip info. */
static double bench(const char* path, const Config* c, double* src_fps, int* height, int quiet) {
  AVFormatContext* fmt = NULL;
  if (avformat_open_input(&fmt, path, NULL, NULL) < 0) { LOG("cannot open %s", path); return -1; }
  avformat_find_stream_info(fmt, NULL);
  int vs = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
  if (vs < 0) { avformat_close_input(&fmt); return -1; }
  AVStream* st = fmt->streams[vs];
  const AVCodec* codec = avcodec_find_decoder(st->codecpar->codec_id);
  AVCodecContext* ctx = avcodec_alloc_context3(codec);
  avcodec_parameters_to_context(ctx, st->codecpar);
  ctx->thread_count = c->threads;
  if (c->thread_type) ctx->thread_type = c->thread_type;
  if (c->skip_loop_filter) ctx->skip_loop_filter = AVDISCARD_ALL;
  if (c->fast) ctx->flags2 |= AV_CODEC_FLAG2_FAST;
  if (avcodec_open2(ctx, codec, NULL) < 0) { LOG("avcodec_open2 failed"); return -1; }
  *src_fps = av_q2d(st->avg_frame_rate);
  *height = ctx->height;
  if (quiet == 2)
    INFO("clip", "%s: %dx%d %s profile=%s level=%d %.2f fps bitrate=%lld kbps", path, ctx->width, ctx->height,
         codec->name, avcodec_profile_name(codec->id, ctx->profile), ctx->level, *src_fps,
         (long long)(fmt->bit_rate / 1000));

  /* Read all packets first so file I/O isn't timed. */
  int cap = 4096, n = 0;
  AVPacket** pkts = malloc(sizeof(*pkts) * cap);
  AVPacket* p = av_packet_alloc();
  while (av_read_frame(fmt, p) >= 0) {
    if (p->stream_index == vs && n < cap) { pkts[n++] = p; p = av_packet_alloc(); }
    else av_packet_unref(p);
  }
  av_packet_free(&p);

  AVFrame* fr = av_frame_alloc();
  int frames = 0;
  double cpu0 = cpu_seconds(), t0 = spike_now_ms();
  for (int i = 0; i <= n; i++) {
    avcodec_send_packet(ctx, i < n ? pkts[i] : NULL);  /* NULL = flush */
    while (avcodec_receive_frame(ctx, fr) == 0) frames++;
  }
  double ms = spike_now_ms() - t0, cpu = cpu_seconds() - cpu0;
  double fps = frames * 1000.0 / ms;
  if (quiet != 1)
    INFO("decode", "%-24s %4dp: %3d frames in %7.0f ms = %6.1f fps (%.2fx realtime), CPU %.0f%%", c->name,
         *height, frames, ms, fps, fps / *src_fps, 100.0 * cpu / (ms / 1000.0));
  for (int i = 0; i < n; i++) av_packet_free(&pkts[i]);
  free(pkts);
  av_frame_free(&fr);
  avcodec_free_context(&ctx);
  avformat_close_input(&fmt);
  return fps;
}

static int cmp_str(const void* a, const void* b) { return strcmp(*(char* const*)a, *(char* const*)b); }

int main(void) {
  spike_log_open("s4");
  spike_chdir_self();
  INFO("ffmpeg", "%s", av_version_info());
  INFO("cpu.online", "%ld", sysconf(_SC_NPROCESSORS_ONLN));
  {
    FILE* f = fopen("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", "r");
    char b[32] = "?";
    if (f) { if (!fgets(b, sizeof b, f)) strcpy(b, "?"); fclose(f); }
    b[strcspn(b, "\n")] = 0;
    INFO("cpu0.cur_freq_khz", "%s", b);
    f = fopen("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor", "r");
    strcpy(b, "?");
    if (f) { if (!fgets(b, sizeof b, f)) strcpy(b, "?"); fclose(f); }
    b[strcspn(b, "\n")] = 0;
    INFO("cpu0.governor", "%s", b);
  }
  av_log_set_level(AV_LOG_ERROR);

  char* files[16];
  int nf = 0;
  DIR* d = opendir("clips");
  struct dirent* e;
  while (d && (e = readdir(d)) && nf < 16)
    if (strstr(e->d_name, ".mp4")) {
      files[nf] = malloc(strlen(e->d_name) + 8);
      sprintf(files[nf++], "clips/%s", e->d_name);
    }
  if (d) closedir(d);
  qsort(files, nf, sizeof *files, cmp_str);
  if (!nf) { RESULT("clips.found", 0, "no clips/*.mp4 in app dir"); return spike_finish(); }

  /* warm-up: page in code and file data */
  double sf; int h;
  bench(files[0], &kConfigs[1], &sf, &h, 1);

  double best360 = 0;
  for (int i = 0; i < nf; i++) {
    double best = 0, src = 30;
    int height = 0;
    const char* best_name = "";
    for (unsigned c = 0; c < sizeof kConfigs / sizeof *kConfigs; c++) {
      bench(files[i], &kConfigs[c], &src, &height, 1);  /* warm-up run, not reported */
      double fps = bench(files[i], &kConfigs[c], &src, &height, c == 0 ? 2 : 0);
      /* best "full quality" config: exclude skip-deblock */
      if (!kConfigs[c].skip_loop_filter && fps > best) { best = fps; best_name = kConfigs[c].name; }
      spike_sync();
    }
    char key[48];
    snprintf(key, sizeof key, "decode.%dp_realtime", height);
    RESULT(key, best >= src * 1.25, "best full-quality %.1f fps (%s) vs %.0f fps source, need >= %.1f", best, best_name,
           src, src * 1.25);
    if (height == 360) best360 = best;
  }
  if (best360 > 0) {
    double est480 = best360 / ((854.0 * 480) / (640.0 * 360));
    RESULT("decode.480p_estimated", est480 >= 30 * 1.25, "~%.1f fps (extrapolated from 360p by pixel count)", est480);
  }
  return spike_finish();
}
