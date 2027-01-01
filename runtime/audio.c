/* SwitchRecomp by MZ Labs, Copyright 2026 MZ Labs. AGPL-3.0, see LICENSE.txt and NOTICE.txt.
   Initial audren software mixer. Wire layouts verified against switchbrew/libnx
   audren.h. PCM 8/16/24/32/float and Nintendo DSP ADPCM; simple mix graphs.
   Voice/submix biquads, auxiliary rings and buffer mix effects are supported. Reverb,
   effects, splitters and surround virtualization remain incomplete. */
#include "audio.h"
#include "audio_limit.h"
#include "audio_queue.h"
#include "audio_effects.h"
#include "audio_reverb.h"
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>
/* the limiter's wire layout (dkb-pc-recomp audren.h AudrenLimiterParam; MacNativeGames, MIT) */
typedef struct {
  uint8_t input[6], output[6];
  uint16_t channel_max, channels;
  int32_t sample_rate, lookahead_max, attack_time, release_time, lookahead;
  float attack, release, threshold, input_gain, output_gain;
  int32_t delay_min, delay_max;
  uint8_t status, statistics_enabled, statistics_reset, reserved;
} LimiterParam;
_Static_assert(sizeof(LimiterParam) == 68, "limiter effect wire layout");
#include <math.h>
#include <limits.h>
#if defined(_WIN32)
#include <mmsystem.h>
#else
#include <dlfcn.h>
#endif
static u32 rd32(const u8* p) {
  u32 v;
  memcpy(&v, p, 4);
  return v;
}
static u64 rd64(const u8* p) {
  u64 v;
  memcpy(&v, p, 8);
  return v;
}
static i16 rd16(const u8* p) {
  i16 v;
  memcpy(&v, p, 2);
  return v;
}
static float rdf(const u8* p) {
  float v;
  memcpy(&v, p, 4);
  return isfinite(v) ? v : 0;
}
static float gain(const u8* p) {
  float v = rdf(p);
  return v < 0 ? 0 : v > 16 ? 16 : v;
}
static int accessible(u64 a, u64 n, u32 perm) {
  if(!a || a >= AS_SIZE || n > AS_SIZE - a) return 0;
  while(n) {
    MemBlock b;
    mem_query(a, &b);
    if((b.perm & perm) != perm || a < b.addr || a - b.addr >= b.size) return 0;
    u64 k = b.size - (a - b.addr);
    if(k > n) k = n;
    a += k;
    n -= k;
  }
  return 1;
}
static int readable(u64 a, u64 n) {
  return accessible(a, n, PERM_R);
}
/* audout buffers already come as interleaved PCM16, audren voices don't */
int swr_audio_read_pcm16(u64 address, unsigned frames, unsigned channels, float volume, float* stereo) {
  if(frames > SWR_AUDIO_FRAMES || !channels || channels > 6) return 0;
  memset(stereo, 0, (size_t)frames * 2 * sizeof(float));
  u64 bytes = (u64)frames * channels * 2;
  if(!readable(address, bytes)) return 0;
  const u8* p = GP(address);
  if(!isfinite(volume)) volume = 0;
  for(unsigned f = 0; f < frames; f++) {
    float ch[6] = {0};
    for(unsigned j = 0; j < channels; j++) ch[j] = rd16(p + ((u64)f * channels + j) * 2) / 32768.f;
    float l = ch[0], r = channels > 1 ? ch[1] : ch[0];
    if(channels == 6) {
      l += .70710678f * (ch[2] + ch[4]) + .5f * ch[3];
      r += .70710678f * (ch[2] + ch[5]) + .5f * ch[3];
    }
    stereo[f * 2] = l * volume;
    stereo[f * 2 + 1] = r * volume;
  }
  return 1;
}
/* the output backend keeps every queued buffer until the device lets go of it */
static float host_gain = 1.f;
static PMutex host_lock, queue_lock;
static int host_ready, host_tried;
/* SWR_AUDIO_QUEUE_MS: how far ahead the output worker may queue into SDL (default 50 ms). The 5 s output line also says how long playback
   starved (the game's audio arrived late: faded to silence) and the longest gap between two blocks of the game's audio */
static volatile u64 submit_gap_max, submit_last;
/* aux returns read before the game had written them (its write index in the return header not past our read): a gap in that mix's sound */
static volatile u64 aux_blocks, aux_short;
/* voice gaps: a voice kept playing with nothing queued, then got more (a stream the game fed late): counted and the first ones logged */
static volatile u64 vgap_n, vgap_ms_total;
static unsigned vgap_logged;
static SwrAudioQueue output_queue;
/* sources (2026-12-11): each producer (an audio renderer, an AudioOut session, a Switch 2 audio stream) gets its own queue and the
   output worker MIXES them. one shared queue appended the sources one after the other: Sports Resort's opening movie sound (its
   own stream) and the renderer together made 2 s of sound a second, the 1 s queue filled, both producers waited for room at half
   speed and the game's sound thread starved its stream loader (the announcer, the first-launch menu). a source with nothing
   queued for 500 ms leaves the mix. SWR_AUDIO_QUEUE_OLD=1: one queue, appended, up to 1 s, producers wait for room (as before) */
#define AQ_SRC 8
typedef struct {
  const void* key;
  SwrAudioQueue q;
  u64 last;
  int used;
} AqSource;
static AqSource aq_src[AQ_SRC];
static int aq_old = -1;
static int aq_old_mode(void) {
  if(aq_old < 0) {
    const char* e = getenv("SWR_AUDIO_QUEUE_OLD");
    aq_old = e && *e == '1';
  }
  return aq_old;
}
/* queue_lock held. NULL when every slot is taken: the caller falls back to the shared queue */
static SwrAudioQueue* aq_source(const void* key) {
  static unsigned said;
  for(int i = 0; i < AQ_SRC; i++)
    if(aq_src[i].used && aq_src[i].key == key) return &aq_src[i].q;
  for(int i = 0; i < AQ_SRC; i++) {
    AqSource* a = &aq_src[i];
    if(a->used) continue;
    if(!a->q.pcm && !swr_aq_init(&a->q, 48000)) return NULL;
    {
      float* keep = a->q.pcm;
      unsigned cap = a->q.capacity;
      memset(&a->q, 0, sizeof a->q);
      a->q.pcm = keep;
      a->q.capacity = cap;
      a->q.rate = 1;
    }
    a->key = key;
    a->used = 1;
    if(said++ < 40) LOG("audio: source %p joins the mix (slot %d)\n", key, i);
    return &a->q;
  }
  return NULL;
}
static int host_stop, worker_running;
int g_opt_audio_slowdown = 1;
static int audio_stopping(void) {
  return __atomic_load_n(&host_stop, __ATOMIC_ACQUIRE) || g_quit;
}
#if defined(_WIN32)
#define HOST_N 16
static HWAVEOUT device;
static WAVEHDR hdr[HOST_N];
static i16 host_pcm[HOST_N][SWR_AUDIO_FRAMES * 2];
static unsigned host_next;
static void device_close(void) {
  if(!device) return;
  waveOutReset(device);
  for(int i = 0; i < HOST_N; i++) waveOutUnprepareHeader(device, &hdr[i], sizeof hdr[i]);
  waveOutClose(device);
  device = NULL;
}
static int host_open(void) {
  WAVEFORMATEX f;
  memset(&f, 0, sizeof f);
  f.wFormatTag = WAVE_FORMAT_PCM;
  f.nChannels = 2;
  f.nSamplesPerSec = 48000;
  f.wBitsPerSample = 16;
  f.nBlockAlign = 4;
  f.nAvgBytesPerSec = 192000;
  MMRESULT r = waveOutOpen(&device, WAVE_MAPPER, &f, 0, 0, CALLBACK_NULL);
  if(r) {
    WARN("audio: waveOutOpen failed (%u), keeping audio timing without output\n", (unsigned)r);
    return 0;
  }
  for(int i = 0; i < HOST_N; i++) {
    memset(&hdr[i], 0, sizeof hdr[i]);
    hdr[i].lpData = (LPSTR)host_pcm[i];
    hdr[i].dwBufferLength = sizeof host_pcm[i];
    if(waveOutPrepareHeader(device, &hdr[i], sizeof hdr[i])) {
      device_close();
      return 0;
    }
  }
  LOG("audio: Windows waveOut, 48000 Hz stereo PCM16 enabled\n");
  return 1;
}
#else
/* SDL2 is optional and loaded at run time, same as the linux controller backend */
typedef struct {
  int freq;
  u16 format;
  u8 channels, silence;
  u16 samples, padding;
  u32 size;
  void (*callback)(void*, u8*, int);
  void* userdata;
} AudioSpec;
static void* sdl_lib;
static u32 device;
static struct {
  int (*init)(u32);
  u32 (*open)(const char*, int, const AudioSpec*, AudioSpec*, int);
  void (*pause)(u32, int);
  int (*queue)(u32, const void*, u32);
  u32 (*queued)(u32);
  void (*close)(u32);
  const char* (*error)(void);
} sdl;
static void device_close(void) {
  if(device) sdl.close(device);
  device = 0;
}
static int host_open(void) {
  sdl_lib = dlopen("libSDL2-2.0.so.0", RTLD_NOW | RTLD_LOCAL);
  if(!sdl_lib) sdl_lib = dlopen("libSDL2.so", RTLD_NOW | RTLD_LOCAL);
  if(!sdl_lib) {
    WARN("audio: SDL2 not available\n");
    return 0;
  }
#define SYM(field, name)                          \
  do {                                            \
    *(void**)(&sdl.field) = dlsym(sdl_lib, name); \
    if(!sdl.field) return 0;                      \
  } while(0)
  SYM(init, "SDL_InitSubSystem");
  SYM(open, "SDL_OpenAudioDevice");
  SYM(pause, "SDL_PauseAudioDevice");
  SYM(queue, "SDL_QueueAudio");
  SYM(queued, "SDL_GetQueuedAudioSize");
  SYM(close, "SDL_CloseAudioDevice");
  SYM(error, "SDL_GetError");
#undef SYM
  AudioSpec want = {0};
  want.freq = 48000;
  want.format = 0x8010;
  want.channels = 2;
  want.samples = 1024;
  if(sdl.init(0x10) || (device = sdl.open(NULL, 0, &want, NULL, 0)) == 0) {
    WARN("audio: SDL2 output failed: %s\n", sdl.error());
    return 0;
  }
  sdl.pause(device, 0);
  LOG("audio: SDL2, 48000 Hz stereo PCM16 enabled\n");
  return 1;
}
#endif
/* the last REPORT_RING_S seconds of what was played, as written to the device (after the gain), for a report's audio.wav (runtime/report.c) */
#define REPORT_RING_S 20
static i16 g_ring[48000 * REPORT_RING_S * 2];
static u64 g_ring_pos;   /* frames written so far; host_write writes it under host_lock */
static void ring_put(const i16* pcm, unsigned frames) {
  const u64 cap = 48000ull * REPORT_RING_S;
  for(unsigned f = 0; f < frames; f++) {
    u64 i = (g_ring_pos + f) % cap;
    g_ring[i * 2] = pcm[f * 2];
    g_ring[i * 2 + 1] = pcm[f * 2 + 1];
  }
  g_ring_pos += frames;
}
/* the last `seconds` (at most REPORT_RING_S) as a 48 kHz stereo 16-bit WAV; -> the seconds written, -1 on an error */
int swr_audio_dump_wav(const char* path, unsigned seconds) {
  const u64 cap = 48000ull * REPORT_RING_S;
  if(seconds > REPORT_RING_S) seconds = REPORT_RING_S;
  i16* buf = (i16*)malloc(cap * 4);
  if(!buf) return -1;
  pm_lock(&host_lock);
  u64 have = g_ring_pos < cap ? g_ring_pos : cap, n = 48000ull * seconds;
  if(n > have) n = have;
  for(u64 k = 0; k < n; k++) {
    u64 i = (g_ring_pos - n + k) % cap;
    buf[k * 2] = g_ring[i * 2];
    buf[k * 2 + 1] = g_ring[i * 2 + 1];
  }
  pm_unlock(&host_lock);
  FILE* f = fopen(path, "wb");
  if(!f) {
    free(buf);
    return -1;
  }
  u32 data = (u32)(n * 4), v32;
  u16 v16;
  fwrite("RIFF", 1, 4, f);
  v32 = 36 + data;
  fwrite(&v32, 4, 1, f);
  fwrite("WAVEfmt ", 1, 8, f);
  v32 = 16;
  fwrite(&v32, 4, 1, f);
  v16 = 1;
  fwrite(&v16, 2, 1, f);
  v16 = 2;
  fwrite(&v16, 2, 1, f);
  v32 = 48000;
  fwrite(&v32, 4, 1, f);
  v32 = 48000 * 4;
  fwrite(&v32, 4, 1, f);
  v16 = 4;
  fwrite(&v16, 2, 1, f);
  v16 = 16;
  fwrite(&v16, 2, 1, f);
  fwrite("data", 1, 4, f);
  fwrite(&data, 4, 1, f);
  fwrite(buf, 4, (size_t)n, f);
  int ok = !ferror(f);
  fclose(f);
  free(buf);
  return ok ? (int)(n / 48000) : -1;
}
/* SWR_AUDIO_ZERO_LOG=1: each run of exact-zero output of 2 ms or more after the first sound. A player that stops its voice
   (Mario Tennis Fever's movie sound when the picture falls behind) leaves exact zeros; quiet music does not. Measured on what
   goes to the device, after the sources are mixed (before the pause-menu volume), so one silent source under another's
   sound is not a silence */
static void zero_log(const float* samples, unsigned frames) {
  static int on = -1;
  static u64 run, heard, runs;
  if(on < 0) {
    const char* e = getenv("SWR_AUDIO_ZERO_LOG");
    on = e && *e == '1';
  }
  if(!on) return;
  for(unsigned f = 0; f < frames; f++) {
    int z = samples[f * 2] == 0.0f && samples[f * 2 + 1] == 0.0f;
    if(z) {
      if(heard) run++;
    } else {
      if(run >= 96) {
        runs++;
        if(runs <= 200) LOG("audio: zero run %llu: %.1f ms (ended now)\n", (unsigned long long)runs, run / 48.0);
      }
      run = 0;
      heard = 1;
    }
  }
}
static int limit_old(void) {
  static int old = -1;
  if(old < 0) {
    const char* e = getenv("SWR_AUDIO_LIMIT_OLD");
    old = e && *e == '1';
  }
  return old;
}
static void host_write(const float* samples, unsigned frames) {
  if(!frames || frames > SWR_AUDIO_FRAMES) return;
  zero_log(samples, frames);
  pm_lock(&host_lock);
  if(!host_tried) {
    host_tried = 1;
    host_ready = host_open();
  }
  if(!host_ready) {
    pm_unlock(&host_lock);
    return;
  }
#if defined(_WIN32)
  unsigned k = host_next;
  WAVEHDR* h = &hdr[k];
  /* the output worker holds on to this packet until the device has a free slot */
  while((h->dwFlags & WHDR_INQUEUE) && !(h->dwFlags & WHDR_DONE) && !audio_stopping()) plat_sleep_ns(1000000);
  if(audio_stopping()) {
    pm_unlock(&host_lock);
    return;
  }
  i16* dst = host_pcm[k];
#else
  {
    static u32 cap;
    if(!cap) {
      const char* e = getenv("SWR_AUDIO_QUEUE_MS");
      int ms = e ? atoi(e) : 50;
      if(ms < 10) ms = 10;
      if(ms > 500) ms = 500;
      cap = (u32)(48000 * 4 / 1000 * ms);
      if(e) LOG("audio: output queue %d ms\n", ms);
    }
    while(sdl.queued(device) > cap && !audio_stopping()) plat_sleep_ns(1000000);
  }
  if(audio_stopping()) {
    pm_unlock(&host_lock);
    return;
  }
  i16 dst[SWR_AUDIO_FRAMES * 2];
#endif
  float limit[SWR_AUDIO_FRAMES];
  if(limit_old()) {
    host_gain = swr_audio_gain(samples, frames, host_gain);
    for(unsigned i = 0; i < frames; i++) limit[i] = host_gain;
  } else {
    static SwrLimiter lim;
    static unsigned said;
    float before = lim.gain > 0 ? lim.gain : 1.f;
    swr_audio_limit(&lim, samples, frames, limit);
    if(lim.gain < .9f && before >= .9f && said++ < 40) LOG("audio: the mix is over full scale, turned down to %.2f for a moment\n", lim.gain);
  }
  /* the player's volume (pause menu, b23), eased over the packet so a change never clicks */
  extern float swr_ovl_audio_gain(void);
  static float vol_now = -1;
  float vol_to = swr_ovl_audio_gain(), vol_from = vol_now < 0 ? vol_to : vol_now;
  vol_now = vol_to;
  for(unsigned i = 0; i < frames * 2; i++) {
    float vol = vol_from + (vol_to - vol_from) * (float)(i >> 1) / (float)frames;
    float x = samples[i] * limit[i >> 1] * vol;
    if(!isfinite(x)) x = 0;
    if(x > 1) x = 1;
    if(x < -1) x = -1;
    dst[i] = (i16)lrintf(x * 32767);
  }
  /* the pause menu: silence (swr_ovl_audio_gain is 0 then; the game's audio keeps time underneath) */
  ring_put(dst, frames);
#if defined(_WIN32)
  h->dwBufferLength = frames * 4;
  MMRESULT r;
  unsigned errors = 0;
  while((r = waveOutWrite(device, h, sizeof *h)) != 0 && !audio_stopping()) {
    if(!errors++) WARN("audio: device write error %u, retaining packet until the device accepts it\n", (unsigned)r);
    plat_sleep_ns(5000000);
  }
  if(!r) host_next = (k + 1) % HOST_N;
#else
  while(sdl.queue(device, dst, frames * 4) != 0 && !audio_stopping()) plat_sleep_ns(5000000);
#endif
  pm_unlock(&host_lock);
}
/* playback has its own worker on the real clock, bursts of rendering or IPC can't overflow the device ring or pick
   which parts you hear */
static void audio_output_worker(void* unused) {
  (void)unused;
  u64 next = plat_ns();
  while(!audio_stopping()) {
    u64 now = plat_ns();
    if(now < next) {
      u64 left = next - now;
      plat_sleep_ns((i64)(left > 1000000 ? 1000000 : left));
      continue;
    }
    float pcm[SWR_AUDIO_FRAMES * 2];
    pm_lock(&queue_lock);
    swr_aq_render(&output_queue, pcm, SWR_AUDIO_FRAMES, g_opt_audio_slowdown);
    {
      static unsigned said;
      u64 t = plat_ns();
      for(int i = 0; i < AQ_SRC; i++) {
        AqSource* a = &aq_src[i];
        if(!a->used) continue;
        if(!a->q.count && t - a->last > 500000000ull) {
          a->used = 0;
          if(said++ < 40) LOG("audio: source %p leaves the mix (slot %d)\n", a->key, i);
          continue;
        }
        float part[SWR_AUDIO_FRAMES * 2];
        swr_aq_render(&a->q, part, SWR_AUDIO_FRAMES, g_opt_audio_slowdown);
        for(unsigned j = 0; j < SWR_AUDIO_FRAMES * 2; j++) pcm[j] += part[j];
      }
      if(limit_old()) /* the limiter needs to see how far over the peaks are: cut off here, it could not turn them down */
        for(unsigned j = 0; j < SWR_AUDIO_FRAMES * 2; j++) pcm[j] = pcm[j] < -1 ? -1 : pcm[j] > 1 ? 1 : pcm[j];
    }
    pm_unlock(&queue_lock);
    host_write(pcm, SWR_AUDIO_FRAMES);
    next += 5000000ull;
    /* scheduling a late device packet never moves the source cursor */
    now = plat_ns();
    if(now > next + 20000000ull) next = now;
  }
  __atomic_store_n(&worker_running, 0, __ATOMIC_RELEASE);
}
static void audio_shutdown(void) {
  __atomic_store_n(&host_stop, 1, __ATOMIC_RELEASE);
  while(__atomic_load_n(&worker_running, __ATOMIC_ACQUIRE)) plat_sleep_ns(1000000);
  pm_lock(&host_lock);
  device_close();
  pm_unlock(&host_lock);
  pm_lock(&queue_lock);
  swr_aq_free(&output_queue);
  for(int i = 0; i < AQ_SRC; i++) {
    swr_aq_free(&aq_src[i].q);
    aq_src[i].used = 0;
  }
  pm_unlock(&queue_lock);
}
void swr_audio_init(void) {
  pm_init(&host_lock);
  pm_init(&queue_lock);
  host_tried = 1;
  host_ready = host_open();
  if(host_ready && swr_aq_init(&output_queue, 48000)) {
    __atomic_store_n(&worker_running, 1, __ATOMIC_RELEASE);
    if(plat_thread(audio_output_worker, NULL, 256 * 1024)) {
      __atomic_store_n(&worker_running, 0, __ATOMIC_RELEASE);
      WARN("audio: output worker could not start, using synchronous playback\n");
    } else
      LOG("audio: lossless output queue, adaptive smooth slowdown enabled (F1)\n");
  }
  atexit(audio_shutdown);
}
void swr_audio_submit_at(const float* samples, unsigned frames, u64 sample_end) {
  swr_audio_submit_src(NULL, samples, frames, sample_end);
}
void swr_audio_submit_src(const void* src, const float* samples, unsigned frames, u64 sample_end) {
  if(!frames || frames > SWR_AUDIO_FRAMES || audio_stopping()) return;
  {
    u64 now = plat_ns();
    if(submit_last && now - submit_last > submit_gap_max) submit_gap_max = now - submit_last;
    submit_last = now;
  }
  /* the mixed output, measured: every 5 s of sound the log gets its RMS and peak (full scale = 1), so "is there sound"
     can be read from a log. one renderer / AudioOut submits at a time here, a second one's blocks land in the same sums */
  {
    static double sq[2];
    static float peak;
    static unsigned n, silent, lines;
    for(unsigned f = 0; f < frames; f++) {
      float l = samples[f * 2], r = samples[f * 2 + 1];
      sq[0] += (double)l * l;
      sq[1] += (double)r * r;
      float m = fabsf(l) > fabsf(r) ? fabsf(l) : fabsf(r);
      if(m > peak) peak = m;
    }
    n += frames;
    if(n >= 48000 * 5) {
      double l = sqrt(sq[0] / n), r = sqrt(sq[1] / n);
      int quiet = l < 1e-5 && r < 1e-5;
      /* silence is said once, then every minute; sound every 5 s for the first 5 minutes, then every minute */
      if(quiet ? (silent++ % 12 == 0) : (silent = 0, lines < 60 || lines % 12 == 0)) {
        static u64 st_total, tr_total;
        u64 d, trd;
        {
          char buf[256];
          int n = 0, srcs = 0;
          buf[0] = 0;
          pm_lock(&queue_lock);
          /* the queues' counters only grow while a source is in the mix: count what each added since the last line */
          static u64 st_seen[AQ_SRC + 1], tr_seen[AQ_SRC + 1];
          SwrAudioQueue* qs[AQ_SRC + 1];
          qs[0] = &output_queue;
          for(int i = 0; i < AQ_SRC; i++) qs[i + 1] = aq_src[i].used ? &aq_src[i].q : NULL;
          for(int i = 0; i <= AQ_SRC; i++) {
            SwrAudioQueue* x = qs[i];
            if(!x) {
              st_seen[i] = tr_seen[i] = 0;   /* a free slot starts again from a reset queue */
              continue;
            }
            if(x->starved < st_seen[i] || x->trimmed < tr_seen[i]) st_seen[i] = tr_seen[i] = 0;
            st_total += x->starved - st_seen[i];
            tr_total += x->trimmed - tr_seen[i];
            st_seen[i] = x->starved;
            tr_seen[i] = x->trimmed;
            if(i && n < (int)sizeof buf - 40) {
              n += snprintf(buf + n, sizeof buf - n, "%s%.0f/%.0f", srcs ? ", " : "", x->count / 48.0, x->peak / 48.0);
              srcs++;
            }
            x->peak = x->count;
          }
          pm_unlock(&queue_lock);
          static u64 st_last, tr_last;
          d = st_total - st_last;
          trd = tr_total - tr_last;
          st_last = st_total;
          tr_last = tr_total;
          LOG("audio: output sources %d, queued now/peak ms: %s; dropped %.0f ms (last 5 s)\n", srcs, srcs ? buf : "-", trd / 48.0);
        }
        u64 st = st_total;
        LOG("audio: output, last %.0f s: RMS %.5f / %.5f (%.1f / %.1f dBFS), peak %.4f; starved %.0f ms (%.0f so far), longest gap between game blocks %.0f ms, aux returns not ready %llu of %llu, voice gaps %llu (%llu ms)\n",
            n / 48000.0, l, r, l > 0 ? 20 * log10(l) : -200.0, r > 0 ? 20 * log10(r) : -200.0, (double)peak, d / 48.0, st / 48.0,
            submit_gap_max / 1e6, (unsigned long long)aux_short, (unsigned long long)aux_blocks, (unsigned long long)vgap_n,
            (unsigned long long)vgap_ms_total);
        submit_gap_max = 0;
        aux_short = aux_blocks = 0;
        vgap_n = vgap_ms_total = 0;
      }
      lines++;
      sq[0] = sq[1] = 0;
      peak = 0;
      n = 0;
    }
  }
#if defined(SWR_RECORD_AUDIO)
  /* the recording keeps the original samples on the game/video timeline. only what you hear live gets stretched,
     F7 never encodes the slowed down audio */
  {
    extern void rec_audio(const float*, unsigned, u64);
    rec_audio(samples, frames, sample_end);
  }
#endif
  if(!host_ready) return;
  if(!__atomic_load_n(&worker_running, __ATOMIC_ACQUIRE)) {
    host_write(samples, frames);
    return;
  }
  unsigned done = 0;
  while(done < frames && !audio_stopping()) {
    pm_lock(&queue_lock);
    if(audio_stopping()) {
      pm_unlock(&queue_lock);
      break;
    }
    /* latency cap: a catch up burst can't play faster than real time, so past 150 ms queued the oldest goes, down to 100 ms */
    SwrAudioQueue* q = aq_old_mode() ? NULL : aq_source(src);
    if(!q) q = &output_queue;
    unsigned accepted = swr_aq_push(q, samples + done * 2, frames - done);
    if(!aq_old_mode()) {
      if(q->count > 7200) swr_aq_trim(q, 4800);
      for(int i = 0; i < AQ_SRC; i++)
        if(&aq_src[i].q == q) aq_src[i].last = plat_ns();
    }
    pm_unlock(&queue_lock);
    done += accepted;
    if(done < frames) plat_sleep_ns(1000000);
  }
}
#define NV 4096
#define NM 64
#define NC 24
#define NF SWR_AUDIO_FRAMES
typedef struct {
  u64 addr, size, context, context_size;
  i32 start, end;
  u8 loop, slot, eos;
  u8 repeating;    /* e6: the buffer's first pass is over and it plays its repeat region (rstart..rend) */
  i32 rstart, rend; /* the repeat region (wave buffer +0x30 / +0x34), -1 when there is none to honor */
} Wave;
typedef struct {
  i64 frame;
  i16 h0, h1, seed0, pcm[14], previous[14];
} Adpcm;
typedef struct {
  float x1, x2, y1, y2;
} BiquadState;
typedef struct {
  Wave q[4];
  u32 nq, consumed;
  u64 played;
  double pos, fraction;
  i16 carry0, carry1;
  u8 carry_valid;
  unsigned defer_blocks;
  u32 dry;
  u8 busy[4], seen[4], sent[4], was_playing, was_logged, signal_logged, unrouted_logged;
  u64 signature[4], accepted_update[4];
  Adpcm ad;
  BiquadState filter[2][6];
} Voice;
/* effect DSP state (audio_effects.c / audio_reverb.c, MIT; the limiter below from the same source): the game's parameters arrive
   once per update (fx_update), the mix runs them once per quantum */
typedef struct {
  u8 config[0xc0];
  BiquadState filter[6];
  int aux_logged;
  float m_in, m_out;
  unsigned m_blocks;
  unsigned type;
  u8 wire[0xa0];
  AudioEffectDsp* dsp;
  Reverb3d* rv;
  Reverb3dParam rparam;
  int rpending, failed;
  float* ldelay;
  float detector[6], compression[6], peak[6], minimum[6];
  int position[6], ldelay_max, lchannels;
} Effect;
/* splitters (a voice or mix sent to several mixes, each with its own volumes) and the mixes as the game last sent them.
   since REV7 an update holds only the mixes that changed (after a 0x20-byte header with their count), and a splitter
   update only what changed too, so both are kept here between updates. layouts as yuzu's audio_core reads them
   (MixInfo::InParameter / InDirtyParameter, SplitterContext::Update; GPL-2.0-or-later, yuzu Emulator Project) */
#define NSPL 512
#define NSD 4096
#define SPLD 64
typedef struct {
  u32 n;
  i32 dest[SPLD];
} Split;
typedef struct {
  u8 in_use;
  i32 mix;
  float vol[NC];
  u8 bq_en[2];
  float bq_b[2][3], bq_a[2][2], bq_z[2][2];
} SplitDest;   /* bq: the destination's two filters (REV12+) */
/* A splitter destination's filters (REV12+: Q14, REV15+: float), on the one channel it carries, before its volumes (mkw-recomp runtime/audio/
   audio_mixer.c splitter_filter, MIT; the denominators come with their sign, as the voice biquads). SWR_AUDIO_SPLIT_FILTER=0: not applied */
static int split_filter_on(void) {
  static int on = -1;
  if(on < 0) {
    const char* e = getenv("SWR_AUDIO_SPLIT_FILTER");
    on = !(e && *e == '0');
  }
  return on;
}
static const float* split_filter(SplitDest* d, const float* in, float* tmp, unsigned n) {
  if(!split_filter_on() || (!d->bq_en[0] && !d->bq_en[1])) return in;
  memcpy(tmp, in, n * sizeof *tmp);
  for(int f = 0; f < 2; f++)
    if(d->bq_en[f]) {
      float* z = d->bq_z[f];
      const float* b = d->bq_b[f];
      const float* a = d->bq_a[f];
      for(unsigned k = 0; k < n; k++) {
        float x = tmp[k], y = b[0] * x + z[0];
        z[0] = b[1] * x + a[0] * y + z[1];
        z[1] = b[2] * x + a[1] * y;
        tmp[k] = y;
      }
    }
  return tmp;
}
typedef struct {
  Voice v[NV];
  float* mix;
  u32 mix_cap;
  u64 updates, last_diag, ipc_serial;
  int logged;
  u8 (*mixtab)[0x930];
  u8 mix_used[NM];
  unsigned nmix;
  Split* split;
  SplitDest* sdst;
  u32 sdd_size;
  int route_logged;
  Effect* effects;
  Effect** effect_order;
  u32 neffects, update_blocks;
  int effect_log, v2_logged, revision;
} AudioState;
static AudioState* audio_state(SvcObj* o) {
  AudioState* a = (AudioState*)(uintptr_t)o->u[4];
  if(!a) {
    a = calloc(1, sizeof *a);
    o->u[4] = (u64)(uintptr_t)a;
  }
  return a;
}
void swr_audio_begin_update(SvcObj* o, unsigned blocks) {
  AudioState* a = audio_state(o);
  if(a) {
    a->update_blocks = blocks;
    a->ipc_serial++;
  }
}
/* audio_fx.h: a parameter the effect code cannot take (their rt_fatal) returns to fx_try's caller; that effect then passes its
   sound through until the game sends it as new */
__thread jmp_buf* audio_fx_jmp;
static __thread const char* fx_why;
_Noreturn void audio_fx_fatal(const char* why) {
  fx_why = why;
  if(audio_fx_jmp) longjmp(*audio_fx_jmp, 1);
  WARN("audio: effect DSP: %s outside a guarded call\n", why);
  abort();
}
#define FX_TRY(e, ...)                                                                                                  \
  do {                                                                                                                  \
    jmp_buf fx_jb;                                                                                                      \
    jmp_buf* fx_prev = audio_fx_jmp;                                                                                    \
    audio_fx_jmp = &fx_jb;                                                                                              \
    if(!setjmp(fx_jb)) {                                                                                                \
      __VA_ARGS__;                                                                                                      \
    } else {                                                                                                            \
      (e)->failed = 1;                                                                                                  \
      WARN("audio: effect type %u turned off: %s (its sound passes through)\n", (e)->config[0], fx_why ? fx_why : "?"); \
    }                                                                                                                   \
    audio_fx_jmp = fx_prev;                                                                                             \
  } while(0)
void swr_audio_set_revision(SvcObj* o, int revision) {
  AudioState* a = audio_state(o);
  if(a) a->revision = revision;
}
static void fx_free(Effect* e) {
  audio_effect_free(e->dsp);
  e->dsp = NULL;
  audio_reverb_free(e->rv);
  e->rv = NULL;
  free(e->ldelay);
  e->ldelay = NULL;
}
/* dkb-pc-recomp audio_mixer.c audio_mixer_update_effects (MacNativeGames, MIT): new parameters into the effect's DSP state */
static void fx_update(AudioState* a, Effect* e, const u8* cfg) {
  unsigned type = cfg[0], is_new = cfg[1], enabled = cfg[2];
  const u8* sp = cfg + 0x20;
  int rev = a->revision;
  if(is_new || e->type != type) {
    if(e->dsp) {
      static int nn;
      if(nn++ < 200) LOG("audio: effect type %u (mix %u) reset: %s\n", type, rd32(cfg + 4), is_new ? "marked new" : "type changed");
    }
    audio_effect_free(e->dsp);
    e->dsp = NULL;
    e->failed = 0;
  }
  if(e->failed) return;
  FX_TRY(e, {
    if(type == 3 || type == 4 || type == 9) {
      unsigned status, channels;
      int dim;
      if(type == 3) {
        AudrenDelayParam q, o;
        memcpy(&q, sp, sizeof q);
        memcpy(&o, e->wire, sizeof o);
        status = q.status;
        channels = q.channels;
        dim = q.channels != o.channels || q.sample_rate != o.sample_rate || q.delay_max != o.delay_max;
      } else if(type == 4) {
        AudrenReverbParam q, o;
        memcpy(&q, sp, sizeof q);
        memcpy(&o, e->wire, sizeof o);
        status = q.status;
        channels = q.channels;
        dim = q.channels != o.channels || q.sample_rate != o.sample_rate;
      } else {
        AudrenCompressorParam q, o;
        memcpy(&q, sp, sizeof q);
        memcpy(&o, e->wire, sizeof o);
        status = q.status;
        channels = q.channels;
        dim = q.channels != o.channels;
      }
      if(status == 0 || dim) {
        if(e->dsp) {
          static int nr;
          if(nr++ < 200)
            LOG("audio: effect type %u (mix %u) reset: %s\n", type, rd32(cfg + 4),
                status == 0 ? "parameters sent as new (status 0)" : "channel count or rate changed");
        }
        audio_effect_free(e->dsp);
        e->dsp = NULL;
      }
      if(enabled && channels) {
        if(!e->dsp)
          e->dsp = audio_effect_create(type, sp, (unsigned)rev);
        else
          audio_effect_update(e->dsp, sp);
      }
    } else if(e->dsp) {
      audio_effect_free(e->dsp);
      e->dsp = NULL;
    }
    if(type != 5 || is_new) {
      audio_reverb_free(e->rv);
      e->rv = NULL;
      e->rpending = 1;
    }
    if(type == 7) {
      LimiterParam q;
      memcpy(&q, sp, sizeof q);
      unsigned channels = q.channels, status = q.status;
      i32 dmax = q.delay_max;
      if(is_new || !e->ldelay || status == 0 || (int)channels != e->lchannels || dmax != e->ldelay_max) {
        if(e->ldelay) {
          static int nl;
          if(nl++ < 200)
            LOG("audio: limiter (mix %u) reset: %s\n", rd32(cfg + 4),
                is_new        ? "marked new"
                : status == 0 ? "parameters sent as new (status 0)"
                              : "dimensions changed");
        }
        free(e->ldelay);
        e->ldelay = NULL;
        e->ldelay_max = dmax;
        e->lchannels = (int)channels;
        memset(e->detector, 0, sizeof e->detector);
        memset(e->position, 0, sizeof e->position);
        memset(e->peak, 0, sizeof e->peak);
        for(int c = 0; c < 6; c++) e->compression[c] = e->minimum[c] = 1;
        if(enabled) {
          if(channels < 1 || channels > 6 || dmax < 1 || dmax > 192000) audio_fx_fatal("limiter delay dimensions");
          e->ldelay = calloc((size_t)channels * (size_t)dmax, sizeof(float));
          if(!e->ldelay) audio_fx_fatal("limiter delay allocation");
        }
      }
      if(q.statistics_reset) {
        memset(e->peak, 0, sizeof e->peak);
        for(int c = 0; c < 6; c++) e->minimum[c] = 1;
      }
    } else if(e->ldelay) {
      free(e->ldelay);
      e->ldelay = NULL;
    }
    if(type == 5) {
      Reverb3dParam q;
      memcpy(&q, sp, sizeof q);
      if(e->rv && q.sample_rate != e->rparam.sample_rate) {
        audio_reverb_free(e->rv);
        e->rv = NULL;
      }
      if(memcmp(&q, &e->rparam, 72) || q.status < 2) e->rpending = 1;
      e->rparam = q;
    }
  });
  memcpy(e->wire, sp, sizeof e->wire);
  e->type = type;
}
static int effect_compare(const void* x, const void* y) {
  const Effect* a = *(Effect* const*)x;
  const Effect* b = *(Effect* const*)y;
  u32 ao = rd32(a->config + 0x18), bo = rd32(b->config + 0x18);
  return ao < bo ? -1 : ao > bo ? 1 : (a > b) - (a < b);
}
void swr_audio_configure_effects(SvcObj* o, const u8* data, u32 count, u32 stride) {
  if(count > 4096 || (count && (!data || stride < 0xc0))) return;
  AudioState* a = audio_state(o);
  if(!a) return;
  if(a->neffects != count) {
    Effect* effects = count ? calloc(count, sizeof *effects) : NULL;
    Effect** order = count ? calloc(count, sizeof *order) : NULL;
    if(count && (!effects || !order)) {
      free(effects);
      free(order);
      return;
    }
    for(u32 i = 0; i < a->neffects; i++) fx_free(&a->effects[i]);
    free(a->effects);
    free(a->effect_order);
    a->effects = effects;
    a->effect_order = order;
    a->neffects = count;
  }
  for(u32 i = 0; i < count; i++) {
    Effect* e = &a->effects[i];
    const u8* p = data + i * stride;
    if(p[1] || p[0] != e->config[0] || p[2] != e->config[2]) memset(e->filter, 0, sizeof e->filter);
    fx_update(a, e, p);
    memcpy(e->config, p, 0xc0);
    a->effect_order[i] = e;
  }
  if(count) qsort(a->effect_order, count, sizeof *a->effect_order, effect_compare);
}
static float biquad(BiquadState* h, const float* c, float x) {
  float y = c[0] * x + c[1] * h->x1 + c[2] * h->x2 + c[3] * h->y1 + c[4] * h->y2;
  if(!isfinite(y)) {
    memset(h, 0, sizeof *h);
    y = 0;
  }
  h->x2 = h->x1;
  h->x1 = x;
  h->y2 = h->y1;
  h->y1 = y;
  return y;
}
/* aux effects swap signed PCM through shared rings in guest memory. each ring has two 0x40 byte headers and then
   int32 samples in planar blocks of 240 per channel. the renderer owns send.write and return.read in the second
   header, the game's first header and the other fields stay as they are. samples are PCM16 amplitude inside 32
   bits, not float bits and not full scale PCM32 */
static void aux_effect(Effect* e, float* mix, unsigned buffers) {
  const u8* v = e->config + 0x20;
  unsigned channels = rd32(v + 0x30), capacity = rd32(v + 0x38);
  if(!channels || channels > NC) return;
  float input[NC][NF];
  for(unsigned c = 0; c < channels; c++)
    for(unsigned f = 0; f < NF; f++) input[c][f] = v[c] < buffers ? mix[v[c] * NF + f] : 0;
  u64 send = rd64(v + 0x40), ret = rd64(v + 0x50);
  int valid = capacity >= channels * NF && capacity <= (1u << 24) && accessible(send, 0x80 + (u64)capacity * 4, PERM_R | PERM_W) &&
              accessible(ret, 0x80 + (u64)capacity * 4, PERM_R | PERM_W);
  if(!e->config[2]) {
    if(valid) {
      memset(GP(send) + 0x40, 0, 12);
      memset(GP(ret) + 0x40, 0, 12);
    }
    for(unsigned c = 0; c < channels; c++)
      if(v[24 + c] < buffers) memcpy(mix + v[24 + c] * NF, input[c], sizeof input[c]);
    return;
  }
  if(!valid) {
    if(!e->aux_logged) {
      WARN("audio: auxiliary ring unavailable; preserving dry signal (channels=%u samples=%u)\n", channels, capacity);
      e->aux_logged = 1;
    }
    return;
  }
  u8* sh = GP(send) + 0x40;
  u8* rh = GP(ret) + 0x40;
  u32 write = rd32(sh + 4), read = rd32(rh);
  {
    u32 gw = rd32(GP(ret) + 4);
    u32 avail = (gw + capacity - read) % capacity;
    aux_blocks++;
    if(avail < channels * NF) aux_short++;
  }
  if(write >= capacity || read >= capacity) {
    if(!e->aux_logged) {
      WARN("audio: auxiliary ring offset outside storage\n");
      e->aux_logged = 1;
    }
    return;
  }
  u8* sd = GP(send) + 0x80;
  const u8* rd = GP(ret) + 0x80;
  /* copy all channels before writing the remapped outputs, if not a crossed mapping overwrites the next channel's
     send data */
  for(unsigned c = 0; c < channels; c++)
    for(unsigned f = 0; f < NF; f++) {
      u32 offset = c * NF + f, wi = (write + offset) % capacity, ri = (read + offset) % capacity;
      double scaled = (double)input[c][f] * 32768.0;
      i32 pcm = !isfinite(scaled) ? 0 : scaled >= INT_MAX ? INT_MAX : scaled <= INT_MIN ? INT_MIN : (i32)scaled;
      memcpy(sd + (u64)wi * 4, &pcm, 4);
      if(v[24 + c] < buffers) mix[v[24 + c] * NF + f] = (i32)rd32(rd + (u64)ri * 4) / 32768.f;
    }
  u32 next_write = (write + channels * NF) % capacity, next_read = (read + channels * NF) % capacity;
  __atomic_thread_fence(__ATOMIC_RELEASE);
  memcpy(sh + 4, &next_write, 4);
  memcpy(rh, &next_read, 4);
  if(!e->aux_logged) {
    LOG("audio: auxiliary guest DSP exchange active (%u channels, %u samples)\n", channels, capacity);
    e->aux_logged = 1;
  }
}
/* delay (3), standard reverb (4), 3D reverb (5), limiter (7), compressor (9): dkb-pc-recomp audio_mixer.c mix_simple_effect /
   mix_effects / mix_limiter (MacNativeGames, MIT). REV11+ six-channel resources are L,R,C,LFE,BL,BR; the DSP code keeps the
   legacy order. Until 2026-11-24 these passed their sound through untouched ("DSP not implemented"): Donkey Kong Bananza's
   compressor on the mix ahead of the output, its cave reverb and echo were missing, the game sounded muted */
static void fx_mix(AudioState* a, Effect* e, float* mix, unsigned buffers) {
  const u8* p = e->config;
  const u8* v = p + 0x20;
  unsigned type = p[0], enabled = p[2];
  int rev = a->revision;
  static const unsigned map6[6] = {0, 1, 4, 5, 2, 3};
  float *in[6] = {0}, *out[6] = {0};
  unsigned channels;
  if(type == 5)
    channels = e->rparam.channels;
  else
    channels = rd16(v + 14);
  if(channels < 1 || channels > 6) return;
  const u8* io = type == 5 ? (const u8*)e->rparam.input : v;
  const u8* oo = type == 5 ? (const u8*)e->rparam.output : v + 6;
  for(unsigned c = 0; c < channels; c++) {
    unsigned idx = c;
    if(channels == 6 && ((type == 3 && rev < 11) || ((type == 4 || type == 5) && rev >= 11))) idx = map6[c];
    if(io[idx] >= buffers || oo[idx] >= buffers) return;
    in[c] = mix + io[idx] * NF;
    out[c] = mix + oo[idx] * NF;
  }
  if(!enabled || e->failed) {
    for(unsigned c = 0; c < channels; c++)
      if(in[c] != out[c]) memmove(out[c], in[c], NF * sizeof(float));
    return;
  }
  /* meter (SWR_AUDIO_FX_METER=1): peak into and out of a limiter or compressor, logged every 5 s per effect */
  static int meter = -1;
  if(meter < 0) meter = getenv("SWR_AUDIO_FX_METER") != NULL;
  float pin = 0;
  if(meter && (type == 7 || type == 9))
    for(unsigned c = 0; c < channels; c++)
      for(unsigned k = 0; k < NF; k++) {
        float x = fabsf(in[c][k]);
        if(x > pin) pin = x;
      }
  if(type == 5) {
    FX_TRY(e, {
      if(!e->rv)
        e->rv = audio_reverb_create(&e->rparam);
      else if(e->rpending)
        audio_reverb_update(e->rv, &e->rparam);
      e->rpending = 0;
      audio_reverb_process(e->rv, in, out, NF);
    });
  } else if(type == 7) {
    if(!e->ldelay) return;
    LimiterParam q;
    memcpy(&q, v, sizeof q);
    float input_gain = q.input_gain, attack = q.attack, release = q.release, threshold = q.threshold, output_gain = q.output_gain;
    i32 dmin = q.delay_min;
    int stats = q.statistics_enabled;
    if(dmin < 1 || dmin > e->ldelay_max) return;
    for(unsigned c = 0; c < channels && (int)c < e->lchannels; c++)
      for(unsigned k = 0; k < NF; k++) {
        float x = (in[c][k] * (32768.f / 32767.f)) * input_gain, level = fabsf(x);
        float co = level > e->detector[c] ? attack : release;
        e->detector[c] += co * (level - e->detector[c]);
        float att = e->detector[c] > threshold ? threshold / e->detector[c] : 1;
        co = e->compression[c] > att ? attack : release;
        e->compression[c] += co * (att - e->compression[c]);
        int slot = (int)c * e->ldelay_max + e->position[c];
        out[c][k] = e->ldelay[slot] * e->compression[c] * output_gain * (32767.f / 32768.f);
        e->ldelay[slot] = x;
        e->position[c] = (e->position[c] + 1) % dmin;
        if(stats) {
          e->peak[c] = fmaxf(e->peak[c], level);
          e->minimum[c] = fminf(e->minimum[c], e->compression[c]);
        }
      }
  } else {
    if(!e->dsp) {
      for(unsigned c = 0; c < channels; c++)
        if(in[c] != out[c]) memmove(out[c], in[c], NF * sizeof(float));
      if(meter && type == 9) {
        static int said;
        if(said++ < 4) LOG("audio: compressor (mix %u) has no DSP state: passed through uncompressed\n", rd32(p + 4));
      }
      return;
    }
    FX_TRY(e, audio_effect_process(e->dsp, in, out, NF));
  }
  if(meter && (type == 7 || type == 9)) {
    float po = 0;
    for(unsigned c = 0; c < channels; c++)
      for(unsigned k = 0; k < NF; k++) {
        float x = fabsf(out[c][k]);
        if(x > po) po = x;
      }
    if(pin > e->m_in) e->m_in = pin;
    if(po > e->m_out) e->m_out = po;
    if(++e->m_blocks >= 1000) {
      LOG("audio: %s (mix %u), last 5 s: peak in %.3f, out %.3f%s\n", type == 7 ? "limiter" : "compressor", rd32(p + 4),
          (double)e->m_in, (double)e->m_out, type == 9 && !e->dsp ? " (no DSP)" : "");
      e->m_in = e->m_out = 0;
      e->m_blocks = 0;
    }
  }
}
/* Capture buffer (effect type 8): the mix's chosen buffers into a ring in guest memory that the game reads back (PCM16 amplitude in int32,
   as aux sends). The ring has the game's header at +0 and the renderer's at +0x40 (read, write, lost count, total count), samples from +0x80.
   Mario Kart World routes its menu sounds (the kart change click among them) to mix 5, whose only effect is this capture: unfilled, they
   came out silent whenever their direct route to the final mix was off. Ported from mkw-recomp runtime/audio/audio_mixer.c mix_capture
   (MIT; adapted from MacNativeGames games/totk/runtime/audio_mixer.c, MIT). SWR_AUDIO_CAPTURE=0: off (as before) */
static void capture_counter_add(u32 cpu, u8* dsp, u32 count) {
  u32 d = rd32(dsp), previous = d - cpu, next = d + count;
  u32 r = next - cpu < previous ? cpu - 1 : next;
  memcpy(dsp, &r, 4);
}
static void capture_effect(Effect* e, float* mix, unsigned buffers) {
  {
    static int on = -1;
    if(on < 0) {
      const char* x = getenv("SWR_AUDIO_CAPTURE");
      on = !(x && *x == '0');
    }
    if(!on) return;
  }
  const u8* v = e->config + 0x20;
  unsigned channels = rd32(v + 0x30), capacity = rd32(v + 0x38);
  u64 send = rd64(v + 0x40);
  if(!send || !capacity || !channels || channels > 24 || capacity > (1u << 24)) return;
  if(!accessible(send, 0x80 + (u64)capacity * 4, PERM_R | PERM_W)) {
    if(!e->aux_logged) {
      WARN("audio: capture ring unavailable (channels=%u samples=%u)\n", channels, capacity);
      e->aux_logged = 1;
    }
    return;
  }
  u8* base = GP(send);
  u8* dsp = base + 0x40;
  u8* data = base + 0x80;
  if(!e->config[2]) {
    memset(dsp, 0, 8);
    memset(dsp + 12, 0, 4);
    return;
  }
  u32 wr = rd32(dsp + 4), total = channels * NF;
  for(unsigned c = 0; c < channels; c++) {
    if(v[c] >= buffers) continue;
    float* in = mix + v[c] * NF;
    u64 at = (u64)wr + (u64)c * NF;
    for(unsigned f = 0; f < NF; f++) {
      double x = trunc((double)in[f] * 32768.0);
      i32 val = !isfinite(x) ? 0 : x > INT_MAX ? INT_MAX : x < INT_MIN ? INT_MIN : (i32)x;
      in[f] = val / 32768.f;
      if(at <= capacity) {
        u32 i = (u32)((at + f) % capacity);
        memcpy(data + (u64)i * 4, &val, 4);
      }
    }
  }
  if((u64)wr + (u64)(channels - 1) * NF <= capacity) {
    u32 diff = rd32(dsp + 12) - rd32(base + 12);
    if(diff >= capacity) capture_counter_add(rd32(base + 8), dsp + 8, total);
    u32 nw = (wr + total) % capacity;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    memcpy(dsp + 4, &nw, 4);
    capture_counter_add(rd32(base + 12), dsp + 12, total);
  }
  if(!e->aux_logged) {
    LOG("audio: capture effect active (%u channels, %u samples)\n", channels, capacity);
    e->aux_logged = 1;
  }
}
/* effects run inside the submix that owns them, before routing to the next mix. wire fields only: effect header
   0x20, buffer mixer: in[24],out[24],gain[24],count */
static void mix_effects(AudioState* a, unsigned index, unsigned id, unsigned buffers) {
  float* mix = a->mix + index * NC * NF;
  for(u32 n = 0; n < a->neffects; n++) {
    Effect* e = a->effect_order[n];
    const u8* p = e->config;
    const u8* v = p + 0x20;
    if(rd32(p + 4) != id) continue;
    if(p[0] == 1 && p[2]) {
      u32 count = rd32(v + 0x90);
      if(count > 24) continue;
      for(u32 k = 0; k < count; k++) {
        unsigned src = v[k], dst = v[24 + k];
        float volume = rdf(v + 48 + k * 4);
        if(src >= buffers || dst >= buffers) continue;
        for(unsigned f = 0; f < NF; f++) mix[dst * NF + f] += mix[src * NF + f] * volume;
      }
    } else if(p[0] == 2) {
      aux_effect(e, mix, buffers);
    } else if(p[0] == 8) {
      capture_effect(e, mix, buffers);
    } else if(p[0] == 3 || p[0] == 4 || p[0] == 9 || p[0] == 5 || p[0] == 7) {
      fx_mix(a, e, mix, buffers);
    } else if(p[0] == 6) {
      /* REV15+ (Donkey Kong Bananza, Mario Kart World): 4 bytes of padding, then float numerator[3] (+16) and denominator[2] (+28), channels
         at +36, status at +37 (dkb-pc-recomp audio_effects.h AudrenBiquadEffectV2, MIT). Read as the older fixed-point form (int16 / 16384 from
         +12, channels at +22) the coefficients were garbage: the filter blew up now and then (DKB: mix 13's compressor saw peaks of 10.8, heard as
         short very loud bursts) */
      int v2 = a->revision >= 15;
      unsigned count = v2 ? v[36] : v[0x16], status = v2 ? v[37] : v[0x17];
      if(!count || count > 6) continue;
      float coeff[5];
      if(v2) {
        for(int k = 0; k < 5; k++) coeff[k] = rdf(v + 16 + k * 4);
      } else
        for(int k = 0; k < 5; k++) coeff[k] = rd16(v + 12 + k * 2) / 16384.f;
      int finite = 1;
      for(int k = 0; k < 5; k++)
        if(!isfinite(coeff[k])) finite = 0;
      if(status == 0)
        memset(e->filter, 0, sizeof e->filter); /* parameters sent as new: the filter starts from rest (dkb-pc-recomp) */
      if(!finite) {
        static int said;
        if(said++ < 4) WARN("audio: biquad effect with non-finite coefficients: passed through\n");
        continue;
      }
      float input[6][NF];
      for(unsigned k = 0; k < count; k++)
        for(unsigned f = 0; f < NF; f++) input[k][f] = v[k] < buffers ? mix[v[k] * NF + f] : 0;
      for(unsigned k = 0; k < count; k++)
        if(v[6 + k] < buffers)
          for(unsigned f = 0; f < NF; f++) mix[v[6 + k] * NF + f] = p[2] ? biquad(&e->filter[k], coeff, input[k][f]) : input[k][f];
    }
  }
}
void swr_audio_destroy(SvcObj* o) {
  AudioState* a = (AudioState*)(uintptr_t)o->u[4];
  if(a) {
    free(a->mix);
    free(a->effects);
    free(a->effect_order);
    free(a->mixtab);
    free(a->split);
    free(a->sdst);
    free(a);
  }
  o->u[4] = 0;
}
/* once per RequestUpdate: the splitter section and the mix section into the kept tables */
void swr_audio_update_routing(SvcObj* o, const u8* spl, u32 spl_size, const u8* mixes, u32 mixes_size) {
  AudioState* a = audio_state(o);
  if(!a) return;
  if(!a->mixtab) {
    a->mixtab = calloc(NM, 0x930);
    a->split = calloc(NSPL, sizeof(Split));
    a->sdst = calloc(NSD, sizeof(SplitDest));
    if(!a->mixtab || !a->split || !a->sdst) return;
  }
  const u32 SNDH = 0x48444E53, SNDI = 0x49444E53, SNDD = 0x44444E53;
  unsigned ninfo = 0, ndest = 0;
  if(spl_size >= 0x20 && rd32(spl) == SNDH) {
    /* By the header's counts (SNDH: infos, destinations), as mkw-recomp runtime/audio/audio_mixer.c splitters_update (MIT): an info is 16 bytes,
       its destination ids, then 12 reserved bytes; a destination is 0x70 bytes (REV12+: 0x90, REV15+: 0xa8, two biquads before the in-use flag).
       Scanning for the records' magic words instead read stale bytes in an info's reserved tail as a destination ("SNDD" + id) whose volumes
       overlapped the next info: a volume of 804069 (the word "SNDI" as a float) into Donkey Kong Bananza's final mix, heard as very loud bursts */
    u32 ni = rd32(spl + 4), nd = rd32(spl + 8), off = 0x20;
    int rev = a->revision;
    u32 dsz = rev >= 15 ? 0xa8 : rev >= 12 ? 0x90 : 0x70, use_at = rev >= 15 ? 0x9c : rev >= 12 ? 0x84 : 0x6c;
    if(!a->sdd_size) {
      a->sdd_size = dsz;
      LOG("audio: splitter destinations of %#x bytes (REV%d)\n", dsz, rev);
    }
    int bad = 0;
    for(u32 i = 0; i < ni && !bad; i++) {
      if(off + 16 > spl_size || rd32(spl + off) != SNDI) {
        bad = 1;
        break;
      }
      u32 id = rd32(spl + off + 4), n = rd32(spl + off + 12);
      if(n > 4096 || off + 16 + 4ull * n > spl_size) {
        bad = 1;
        break;
      }
      if(id < NSPL) {
        Split* sp = &a->split[id];
        sp->n = n > SPLD ? SPLD : n;
        for(u32 k = 0; k < sp->n; k++) sp->dest[k] = (i32)rd32(spl + off + 16 + 4 * k);
      }
      ninfo++;
      off += 16 + 4 * n + 12;
    }
    for(u32 i = 0; i < nd && !bad; i++) {
      if(off + dsz > spl_size || rd32(spl + off) != SNDD) {
        bad = 1;
        break;
      }
      u32 id = rd32(spl + off + 4);
      if(id < NSD) {
        SplitDest* d = &a->sdst[id];
        i32 om = d->mix;
        u8 ou = d->in_use;
        d->mix = (i32)rd32(spl + off + 0x68);
        d->in_use = spl[off + use_at] != 0;
        for(int k = 0; k < NC; k++) {
          float x = rdf(spl + off + 8 + k * 4);
          d->vol[k] = isfinite(x) ? x : 0;
        }
        for(int f = 0; f < 2; f++) {
          u8 en = 0;
          float b[3] = {0}, aa[2] = {0};
          if(rev >= 15) {
            u32 q = off + 0x6c + f * 0x18;
            en = spl[q];
            for(int j = 0; j < 3; j++) b[j] = rdf(spl + q + 4 + j * 4);
            for(int j = 0; j < 2; j++) aa[j] = rdf(spl + q + 16 + j * 4);
          } else if(rev >= 12) {
            u32 q = off + 0x6c + f * 0x0c;
            en = spl[q];
            for(int j = 0; j < 3; j++) b[j] = rd16(spl + q + 2 + j * 2) / 16384.f;
            for(int j = 0; j < 2; j++) aa[j] = rd16(spl + q + 8 + j * 2) / 16384.f;
          }
          for(int j = 0; j < 3; j++)
            if(!isfinite(b[j])) en = 0;
          for(int j = 0; j < 2; j++)
            if(!isfinite(aa[j])) en = 0;
          if(!en || !d->bq_en[f] || !d->in_use) memset(d->bq_z[f], 0, sizeof d->bq_z[f]);
          if(en && !d->bq_en[f]) {
            static unsigned nf;
            if(nf++ < 12)
              LOG("audio: splitter destination %u filter %d on: %.4f %.4f %.4f / %.4f %.4f (mix %d)\n", id, f, (double)b[0],
                  (double)b[1], (double)b[2], (double)aa[0], (double)aa[1], d->mix);
          }
          d->bq_en[f] = en;
          memcpy(d->bq_b[f], b, sizeof b);
          memcpy(d->bq_a[f], aa, sizeof aa);
        }
        {
          static int trace = -1, nt;
          if(trace < 0) {
            const char* e = getenv("SWR_AUDIO_SPLIT_TRACE");
            trace = !e ? 0 : atoi(e) > 1 ? atoi(e) : 3000;
          } /* SWR_AUDIO_SPLIT_TRACE: every change of a destination's use or mix */
          if(trace && (om != d->mix || ou != d->in_use) && nt < trace) {
            nt++;
            LOG("audio: splitter destination %u: use %d->%d, mix %d->%d, vol %.2f %.2f\n", id, ou, d->in_use, om, d->mix,
                (double)d->vol[0], (double)d->vol[1]);
          }
        }
      }
      ndest++;
      off += dsz;
    }
    if(bad) {
      static int said;
      if(said++ < 4)
        WARN(
            "audio: splitter section of %u bytes does not match its header (%u infos, %u destinations; stopped at %#x, REV%d): the rest is left as it was\n",
            spl_size, ni, nd, off, rev);
    }
  }
  /* mixes: the whole list, or (the section is 0x20 bytes longer than a whole number of mixes) the changed ones */
  const u8* p = mixes;
  u32 n = 0;
  int dirty = 0;
  if(mixes_size >= 0x20 && mixes_size % 0x930 == 0x20) {
    dirty = 1;
    n = rd32(mixes + 4);
    if(n > (mixes_size - 0x20) / 0x930) n = (mixes_size - 0x20) / 0x930;
    p = mixes + 0x20;
  } else if(mixes_size && mixes_size % 0x930 == 0) {
    n = mixes_size / 0x930;
    memset(a->mix_used, 0, sizeof a->mix_used);
  }
  for(u32 i = 0; i < n; i++) {
    const u8* m = p + (size_t)i * 0x930;
    u32 id = rd32(m + 0x10);
    if(id >= NM) continue;
    if(m[0xc]) {
      memcpy(a->mixtab[id], m, 0x930);
      a->mix_used[id] = 1;
    } else if(dirty)
      a->mix_used[id] = 0;
  }
  a->nmix = 0;
  for(unsigned i = 0; i < NM; i++)
    if(a->mix_used[i]) a->nmix = i + 1;
  if(!a->route_logged && (n || ninfo || ndest)) {
    a->route_logged = 1;
    LOG("audio: mix section %u bytes (%s, %u in this update), splitter section %u bytes (%u splitters, %u destinations in this update)\n",
        mixes_size, dirty ? "changed mixes only" : "every mix", n, spl_size, ninfo, ndest);
  }
}
static void ad_reset(Voice* v, int restart) {
  v->ad.frame = v->nq ? (i64)v->q[0].start / 14 - 1 : -1;
  v->ad.h0 = (!restart && v->carry_valid) ? v->carry0 : 0;
  v->ad.h1 = (!restart && v->carry_valid) ? v->carry1 : 0;
  memset(v->ad.pcm, 0, sizeof v->ad.pcm);
  memset(v->ad.previous, 0, sizeof v->ad.previous);
  if(v->nq && v->q[0].context_size >= 6 && readable(v->q[0].context, 6)) {
    const u8* p = GP(v->q[0].context);
    v->ad.h0 = rd16(p + 2);
    v->ad.h1 = rd16(p + 4);
  }
  v->ad.seed0 = v->ad.h0;
}
/* SWR_AUDIO_VOICE_TRACE=0,1,...: wave buffers taken / finished and state changes of those voice ids (below 64) */
static int g_vt_cur = -1;
static u64 g_vt_mask;
static int g_vt_init;
static void vt_pick(u32 id) {
  if(!g_vt_init) {
    g_vt_init = 1;
    const char* e = getenv("SWR_AUDIO_VOICE_TRACE");
    while(e && *e) {
      long n = strtol(e, (char**)&e, 10);
      if(n >= 0 && n < 64) g_vt_mask |= 1ull << n;
      while(*e == ',') e++;
      if(*e && (*e < '0' || *e > '9')) break;
    }
  }
  g_vt_cur = id < 64 && (g_vt_mask >> id & 1) ? (int)id : -1;
}
/* a finished wave buffer marked end of stream (wave buffer byte 0x19) sets the voice's played sample count back to 0, as the renderer
   does (yuzu DecodeFromWaveBuffers, EndWaveBuffer: `if(wavebuffer.stream_ended) played_samples = 0`). Mario Tennis Fever's movie
   sound marks every 14,336-sample buffer so and reads its position as buffers consumed x length + played: with the count running on,
   it saw the sound twice as far along as it was and paused the voices half the time (0.3 s on, 0.3 s off). SWR_AUDIO_EOS_RESET=0: off */
static int g_eos_reset = -1;
static void pop_wave(Voice* v) {
  if(!v->nq) return;
  if(g_eos_reset < 0) {
    const char* e = getenv("SWR_AUDIO_EOS_RESET");
    g_eos_reset = !(e && *e == '0');
  }
  if(g_eos_reset && v->q[0].eos) v->played = 0;
  if(g_vt_cur >= 0)
    LOG("vtrace: voice %d finished slot %u (%d..%d), %u left, consumed %u, played %llu\n", g_vt_cur, v->q[0].slot, v->q[0].start,
        v->q[0].end, v->nq - 1, v->consumed + 1, (unsigned long long)v->played);
  v->busy[v->q[0].slot] = 0;
  v->consumed++;
  v->nq--;
  memmove(v->q, v->q + 1, v->nq * sizeof(Wave));
  ad_reset(v, 0);
}
static float ad_sample(Voice* v, const Wave* w, i64 sample, const i16* co) {
  i64 target = sample / 14;
  Adpcm* a = &v->ad;
  if(target == a->frame - 1 && a->frame >= 1) return a->previous[sample % 14] / 32768.f;
  if(target < a->frame) ad_reset(v, 1);
  while(a->frame < target) {
    i64 f = a->frame + 1;
    u64 at = (u64)f * 8;
    if(at + 2 > w->size) return 0; /* a partial last frame (header + at least one byte) is decoded too */
    const u8* p = GP(w->addr) + at;
    unsigned pred = p[0] >> 4, shift = p[0] & 15;
    if(pred >= 8) return 0;
    int nsamp = w->size - at >= 8 ? 14 : (int)(w->size - at - 1) * 2;
    memcpy(a->previous, a->pcm, sizeof a->pcm);
    int first = (i64)w->start > f * 14 ? (int)((i64)w->start - f * 14) : 0;
    for(int i = first; i < 14; i++) {
      if(i >= nsamp) {
        a->pcm[i] = 0;
        continue;
      }
      int nib = (p[1 + i / 2] >> (i % 2 ? 0 : 4)) & 15;
      if(nib >= 8) nib -= 16;
      i64 x = (i64)nib * (1 << shift) * 2048 + (i64)co[pred * 2] * a->h0 + (i64)co[pred * 2 + 1] * a->h1 + 1024;
      x >>= 11;
      if(x > 32767) x = 32767;
      if(x < -32768) x = -32768;
      a->h1 = a->h0;
      a->h0 = (i16)x;
      a->pcm[i] = (i16)x;
    }
    a->frame = f;
  }
  return a->pcm[sample % 14] / 32768.f;
}
/* keep the predictor right at the end of the wave, partial last ADPCM frame included. the decoder may have read
   one sample ahead for SRC */
static void normalize(Voice* v, unsigned format, const i16* co) {
  while(v->nq) {
    Wave* w = &v->q[0];
    double len = (double)w->end - w->start;
    if(v->pos + 1e-8 < len) return;
    if(v->pos < len) v->pos = len;
    if(w->loop) {
      if(w->rstart >= 0 && !w->repeating) {   /* e6: from now on the repeat region */
        v->pos -= len;
        w->repeating = 1;
        w->start = w->rstart;
        w->end = w->rend;
        len = (double)w->end - w->start;
      }
      v->pos = fmod(v->pos, len);
      ad_reset(v, 1);
      return;
    }
    if(format == 6) {
      i16 last1 = w->end - w->start > 1 ? (i16)lrintf(ad_sample(v, w, w->end - 2, co) * 32768.f) : v->ad.seed0;
      i16 last0 = (i16)lrintf(ad_sample(v, w, w->end - 1, co) * 32768.f);
      v->carry0 = last0;
      v->carry1 = last1;
      v->carry_valid = 1;
    }
    v->pos -= len;
    pop_wave(v);
  }
}
static float sample(Voice* v, const Wave* w, i64 n, unsigned channel, unsigned channels, unsigned format, const i16* co) {
  if(n < w->start) n = w->start;
  if(n >= w->end) n = w->end - 1;
  if(format == 6) return channels == 1 ? ad_sample(v, w, n, co) : 0;
  unsigned bytes = format == 1 ? 1 : format == 2 ? 2 : format == 3 ? 3 : 4;
  u64 index = (u64)n * channels + channel;
  if(index >= w->size / bytes) return 0;
  const u8* p = GP(w->addr) + index * bytes;
  switch(format) {
    case 1: return (i8)*p / 128.f;
    case 2: return rd16(p) / 32768.f;
    case 3: {
      i32 x = (i32)((u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16));
      if(x & 0x800000) x -= 0x1000000;
      return x / 8388608.f;
    }
    case 4: return (i32)rd32(p) / 2147483648.f;
    case 5: return rdf(p);
    default: return 0;
  }
}
static void queue_waves(Voice* v, const u8* vi, unsigned channels, unsigned format, u64 ipc_serial) {
  int head = rd16(vi + 0x40);
  if(head < 0 || head > 3) head = 0;
  for(int j = 0; j < 4; j++) {
    int k = (head + j) % 4;
    const u8* p = vi + 0x60 + k * 0x38;
    u64 addr = rd64(p), size = rd64(p + 8);
    i32 start = (i32)rd32(p + 0x10), end = (i32)rd32(p + 0x14);
    u8 sent = p[0x1a];
    u64 sig = addr ^ (size * 31) ^ ((u64)(u32)start << 32) ^ (u32)end;
    if(addr && size && !sent && !v->busy[k] &&
       (!v->seen[k] || v->accepted_update[k] != ipc_serial || v->sent[k] || v->signature[k] != sig) && v->nq < 4) {
      /* DSP-ADPCM: 8-byte frames of 14 samples; a partial last frame holds 2 samples per byte after its header. Counting whole frames only
         turned away most of Donkey Kong Bananza's ADPCM sounds (end 1-12 samples past whole frames): punches on rocks were silent */
      u64 capacity = format == 6 ? (size / 8) * 14 + (size % 8 > 1 ? (size % 8 - 1) * 2 : 0)
                                 : size / (channels * (format == 1   ? 1
                                                       : format == 2 ? 2
                                                       : format == 3 ? 3
                                                                     : 4));
      if(start >= 0 && (u64)start < capacity && (u64)end > capacity)
        end = (i32)capacity; /* past its data: what there is plays (dkb-pc-recomp plays to the data's end too), not nothing */
      int ok_range = start >= 0 && end > start, ok_cap = (u64)end <= capacity, ok_size = size <= (128ull << 20),
          ok_read = ok_size && readable(addr, size);
      if(!(ok_range && ok_cap && ok_size &&
           ok_read)) { /* a wave buffer turned away is a sound never heard: say which check, for the first 200 */
        static unsigned rejected;
        if(rejected < 200) {
          rejected++;
          LOG("audio: wave buffer turned away (%s%s%s%s): fmt=%u channels=%u addr=%#llx size=%llu samples=%d..%d capacity=%llu loop=%u\n",
              ok_range ? "" : "range ", ok_cap ? "" : "end past data ", ok_size ? "" : "too big ",
              ok_read || !ok_size ? "" : "not readable", format, channels, (unsigned long long)addr, (unsigned long long)size,
              start, end, (unsigned long long)capacity, p[0x18]);
        }
      }
      if(ok_range && ok_cap && ok_size && ok_read) {
        if(g_vt_cur >= 0)
          LOG("vtrace: voice %d took slot %d addr %#llx samples %d..%d loop %u end of stream %u, %u queued\n", g_vt_cur, k,
              (unsigned long long)addr, start, end, p[0x18], p[0x19], v->nq + 1);
        Wave* w = &v->q[v->nq++];
        w->addr = addr;
        w->size = size;
        w->start = start;
        w->end = end;
        w->loop = p[0x18];
        w->eos = p[0x19];
        /* e6 (2026-12-16): a looping buffer plays start..end once, then repeats its region loop_start..loop_end (+0x30, +0x34)
           when that region is set and inside the data; otherwise the whole wave, as before. We always repeated the whole
           wave. As the console's decoder does (Eglantine's DecodeFromWaveBuffers, through dkb-pc-recomp fb0aabe6; facts only).
           SWR_AUDIO_REPEAT_REGION=0: the whole wave again */
        w->repeating = 0;
        w->rstart = w->rend = -1;
        {
          static int on = -1;
          if(on < 0) on = !getenv("SWR_AUDIO_REPEAT_REGION") || atoi(getenv("SWR_AUDIO_REPEAT_REGION")) != 0;
          i32 rs = (i32)rd32(p + 0x30), re = (i32)rd32(p + 0x34);
          if(on && w->loop && rs >= 0 && re > rs && (u64)re <= capacity && !(rs == start && re == end)) {
            w->rstart = rs;
            w->rend = re;
            static int said;
            if(said < 8) {
              said++;
              LOG("audio: a looping wave buffer repeats %d..%d after its first pass %d..%d (format %u, loop count %d)%s\n", rs, re, start,
                  end, format, (int)rd32(p + 0x1c), said == 8 ? " (no more of these lines)" : "");
            }
          }
        }
        w->slot = (u8)k;
        w->context = rd64(p + 0x20);
        w->context_size = rd64(p + 0x28);
        v->busy[k] = 1;
        v->accepted_update[k] = ipc_serial;
        if(v->nq == 1) ad_reset(v, 0);
      }
    }
    v->seen[k] = 1;
    v->sent[k] = sent;
    v->signature[k] = sig;
  }
}
/* REV15 (Switch 2) sends 0x188-byte voices: float biquads and shifted wave-buffer fields. convert each one into
   the legacy 0x170 layout the mixer already reads, then mix as usual. layouts match Eglantine's
   VoiceInfo::InParameter2 (GPL-3.0-or-later, Copyright Eden Emulator Project / yuzu Emulator Project) */
static void voice_v2_to_legacy(const u8* s, u8* d) {
  memcpy(d, s, 0x24); /* id, node_id, is_new, in_use, play_state, format, rate, priority, sort, channels, pitch, volume */
  for(int f = 0; f < 2; f++) {
    const u8* sf = s + 0x24 + f * 0x18;
    u8* df = d + 0x24 + f * 0x0c;
    df[0] = sf[0]; /* enabled */
    const float* num = (const float*)(sf + 4);
    const float* den = (const float*)(sf + 0x10);
    for(int j = 0; j < 3; j++) {
      float x = num[j] * 16384.0f;
      if(!isfinite(x)) x = 0;
      if(x > 32767) x = 32767;
      if(x < -32768) x = -32768;
      i16 q = (i16)lrintf(x);
      memcpy(df + 2 + j * 2, &q, 2);
    }
    for(int j = 0; j < 2; j++) {
      float x = den[j] * 16384.0f;
      if(!isfinite(x)) x = 0;
      if(x > 32767) x = 32767;
      if(x < -32768) x = -32768;
      i16 q = (i16)lrintf(x);
      memcpy(df + 8 + j * 2, &q, 2);
    }
  }
  memcpy(d + 0x3c, s + 0x54, 4); /* wave_buffer_count */
  {
    u32 w = rd32(s + 0x58) & 3;
    memcpy(d + 0x40, &w, 2);
  } /* wave_buffer_index (u32 -> u16) */
  memset(d + 0x42, 0, 6);
  memcpy(d + 0x48, s + 0x60, 8); /* src_data_address */
  memcpy(d + 0x50, s + 0x68, 8); /* src_data_size */
  memcpy(d + 0x58, s + 0x70, 4); /* mix_id */
  memcpy(d + 0x5c, s + 0x74, 4); /* splitter_id */
  memcpy(d + 0x60, s + 0x78, 4 * 0x38); /* wave_buffer_internal[4]: same 0x38 records */
  memcpy(d + 0x140, s + 0x158, 6 * 4); /* channel_resource_ids */
  d[0x158] = s[0x170]; /* clear_voice_drop */
  d[0x159] = s[0x171]; /* flush_buffer_count */
  d[0x15a] = 0;
  d[0x15b] = 0;
  d[0x15c] = s[0x174]; /* flags */
  d[0x15d] = 0;
  d[0x15e] = s[0x176]; /* src_quality */
  memset(d + 0x15f, 0, 0x11);
}

/* routing only knows the legacy 0x930 byte mixes. other layouts get a straight stereo mix so you still hear the
   first sounds, and it says so in the log */
int swr_audio_mix(SvcObj* o, const u8* voices, u32 count, u32 stride, const u8* resources, u32 resources_size, const u8* mixes,
                  u32 mixes_size, const u8* sinks, u32 sinks_size, u8* status, float* stereo) {
  memset(stereo, 0, NF * 2 * sizeof(float));
  if(count > NV || (stride < 0x170 && stride != 0x188)) return 0;
  AudioState* a = audio_state(o);
  if(!a) return 0;
  swr_audio_update_routing(
      o, NULL, 0, mixes,
      mixes_size); /* the mixes come from the kept table, index = mix ID (the same bytes again in a catch-up block change nothing) */
  unsigned nm = a->mixtab ? a->nmix : 0;
  int map[NM];
  const u8* mi[NM];
  unsigned nbuf[NM];
  memset(mi, 0, sizeof mi);
  memset(nbuf, 0, sizeof nbuf);
  for(int i = 0; i < NM; i++) map[i] = -1;
  for(unsigned i = 0; i < nm; i++) {
    const u8* p = a->mixtab[i];
    u32 nb = rd32(p + 8);
    if(a->mix_used[i] && nb > 0 && nb <= NC) {
      map[i] = (int)i;
      mi[i] = p;
      nbuf[i] = nb;
    }
  }
  if(nm) {
    u32 cap = nm * NC * NF;
    if(a->mix_cap < cap) {
      float* t = realloc(a->mix, (size_t)cap * 4);
      if(!t) return 0;
      a->mix = t;
      a->mix_cap = cap;
    }
    memset(a->mix, 0, (size_t)cap * 4);
  }
  int active = 0;
  const int v2 = stride == 0x188;
  if(v2 && !a->v2_logged) {
    a->v2_logged = 1;
    LOG("audio: REV15 voices, converting 0x188 -> legacy 0x170 per update\n");
  }
  for(u32 i = 0; i < count; i++) {
    u8 legacy[0x170];
    const u8* vi;
    if(v2) {
      voice_v2_to_legacy(voices + i * stride, legacy);
      vi = legacy;
    } else
      vi = voices + i * stride;
    u32 id = rd32(vi);
    if(id >= NV) continue;
    Voice* v = &a->v[id];
    vt_pick(id);
    if(g_vt_cur >= 0) {
      static u8 last[64][4];
      u8 now[4] = {vi[8], vi[9], vi[0xa], (u8)rd16(vi + 0x40)};
      if(memcmp(last[id], now, 4)) {
        memcpy(last[id], now, 4);
        LOG("vtrace: voice %u new %u in use %u state %u head %u; queued %u\n", id, now[0], now[1], now[2], now[3], v->nq);
      }
    }
    if(vi[8]) memset(v, 0, sizeof *v);
    unsigned channels = rd32(vi + 0x18), format = vi[0xb];
    if(!channels || channels > 6) channels = 1;
    if(vi[9]) {
      int was_empty = !v->nq, was_stopped = !v->was_playing;
      queue_waves(v, vi, channels, format, a->ipc_serial);
      if(vi[0xa] == 0 && !vi[8]) {
        if(!v->nq)
          v->dry++;
        else if(v->dry) {
          if(v->dry <= 400) {
            vgap_n++;
            vgap_ms_total += v->dry * 5;
            if(vgap_logged < 40) {
              vgap_logged++;
              LOG("audio: voice %u gap: %u ms playing with nothing queued (format %u, %u channels, %u queued now)\n", id,
                  v->dry * 5, format, channels, v->nq);
            }
          }
          v->dry = 0;
        }
      } else
        v->dry = 0;
      /* catch up quanta are time from before this IPC, a new sound can't get played during that time even if other
         voices are playing */
      if(v->nq && vi[0xa] == 0 && (vi[8] || was_empty || was_stopped))
        v->defer_blocks = a->update_blocks > 1 ? a->update_blocks - 1 : 0;
      /* 0x158..0x16f is just padding in the legacy voice layout (REV1, puyo uses it). reading 0x159 as a drop
         command threw away clips depending on whatever junk the SDK left there */
      if(vi[0xa] == 1 && v->was_playing) {
        while(v->nq) pop_wave(v);
        v->pos = 0;
        v->played = 0;
        v->fraction = 0;
        v->carry_valid = 0;
        ad_reset(v, 1);
        memset(v->filter, 0, sizeof v->filter);
      }
      v->was_playing = vi[0xa] != 1;
      int deferred = 0;
      if(vi[0xa] == 0 && v->nq && o->u[3] == 0 && v->defer_blocks) {
        v->defer_blocks--;
        deferred = 1;
        active++;
      }
      if(vi[0xa] == 0 && v->nq && o->u[3] == 0 && !deferred) {
        u32 rate = rd32(vi + 0xc);
        if(!rate || rate > 192000) rate = 48000;
        float pitch = rdf(vi + 0x1c);
        if(!(pitch > 0) || pitch > 8) pitch = 1;
        double step = (double)rate * pitch / 48000;
        float vol = gain(vi + 0x20);
        i16 co[16] = {0};
        u64 extra = rd64(vi + 0x48), esz = rd64(vi + 0x50);
        if(format == 6 && esz >= 32 && readable(extra, 32)) memcpy(co, GP(extra), 32);
        if(format < 1 || format > 6 || (format == 6 && channels != 1)) {
          static int warned;
          if(warned < 8 && ++warned) WARN("audio: unsupported voice format %u, channels %u (timing preserved)\n", format, channels);
          vol = 0;
        }
        int dest = rd32(vi + 0x58) < NM ? map[rd32(vi + 0x58)] : -1;
        float routing[6][NC];
        memset(routing, 0, sizeof routing);
        for(unsigned ch = 0; ch < channels; ch++) {
          u32 cid = rd32(vi + 0x140 + ch * 4);
          if(dest >= 0 && cid < resources_size / 0x70 && resources[cid * 0x70 + 0x64])
            for(unsigned k = 0; k < nbuf[dest]; k++) routing[ch][k] = rdf(resources + cid * 0x70 + 4 + k * 4);
          else if(dest >= 0) {
            routing[ch][ch < nbuf[dest] ? ch : 0] = channels == 1 ? 0.70710678f : 1;
            if(channels == 1 && nbuf[dest] > 1) routing[ch][1] = 0.70710678f;
          }
        }
        {
          static int gm = -1;
          if(gm < 0) gm = getenv("SWR_AUDIO_FX_METER") != NULL; /* big gains: a voice's channel resource volumes */
          if(gm && dest >= 0)
            for(unsigned ch = 0; ch < channels; ch++)
              for(unsigned k = 0; k < nbuf[dest]; k++)
                if(fabsf(routing[ch][k]) > 4.0f || !isfinite(routing[ch][k])) {
                  static unsigned ng;
                  if(ng++ < 40) {
                    u32 cid = rd32(vi + 0x140 + ch * 4);
                    LOG("audio: big gain: voice %u channel %u -> mix %d buffer %u = %g (channel resource %u)\n", id, ch,
                        rd32(vi + 0x58), k, (double)routing[ch][k], cid);
                  }
                  break;
                }
        }
        {
          static unsigned starts;
          static int start_cap = -1;
          if(start_cap < 0) {
            const char* e = getenv("SWR_AUDIO_LOG_STARTS");
            start_cap = e && atoi(e) > 0 ? atoi(e) : 128;
          }
          if(!v->was_logged && starts < (unsigned)start_cap) {
            Wave* w = &v->q[0];
            LOG("audio: voice %u start fmt=%u channels=%u rate=%u volume=%.3f queued=%u samples=%d..%d bytes=%llu mix=%d\n", id,
                format, channels, rate, (double)vol, v->nq, w->start, w->end, (unsigned long long)w->size, dest);
            if(format == 6) {
              const u8* raw = GP(w->addr);
              LOG("audio: ADPCM params=%llu readable=%d co=%d,%d,%d,%d first=%02x%02x%02x%02x%02x%02x%02x%02x reserved159=%u\n",
                  (unsigned long long)esz, readable(extra, 32), co[0], co[1], co[2], co[3], raw[0], raw[1], raw[2], raw[3], raw[4],
                  raw[5], raw[6], raw[7], vi[0x159]);
            }
            starts++;
            v->was_logged = 1;
          }
        }
        /* the renderer stores signed Q14 feedback with the sign already in it, so the denominator terms get added.
           subtracting them makes low pass filters blow up. history is kept per voice, channel and filter stage */
        float coeff[2][5];
        int enabled[2];
        for(int stage = 0; stage < 2; stage++) {
          const u8* p = vi + 0x24 + stage * 12;
          enabled[stage] = p[0] != 0;
          for(int j = 0; j < 5; j++) coeff[stage][j] = rd16(p + 2 + j * 2) / 16384.f;
          if(!enabled[stage]) memset(v->filter[stage], 0, sizeof v->filter[stage]);
        }
        static unsigned signal_traces;
        static int sig_cap = -1;
        if(sig_cap < 0) {
          const char* e = getenv("SWR_AUDIO_LOG_STARTS");
          sig_cap = e && atoi(e) > 0 ? atoi(e) : 128;
        } /* SWR_AUDIO_LOG_STARTS also lifts the signal / route lines */
        int track = !v->signal_logged && signal_traces < (unsigned)sig_cap;
        float source_peak = 0, filter_peak = 0;
        active++;
        /* decode and filter once into a short planar block and route whole blocks after that, games usually use 2
           of a submix's 24 channels. channel and voice accumulation order stays the same, signed gains included */
        float decoded[6][NF];
        unsigned produced = 0;
        static int hvm = -1;
        if(hvm < 0) hvm = getenv("SWR_AUDIO_FX_METER") != NULL;
        float hv_src = 0, hv_flt = 0; /* hot voice meter */
        for(unsigned f = 0; f < NF; f++) {
          normalize(v, format, co);
          if(!v->nq) break;
          Wave* w = &v->q[0];
          i64 n = w->start + (i64)v->pos;
          float frac = (float)(v->pos - floor(v->pos));
          for(unsigned ch = 0; ch < channels; ch++) {
            float x = sample(v, w, n, ch, channels, format, co);
            if(frac > 0) x += (sample(v, w, n + 1, ch, channels, format, co) - x) * frac;
            if(track && fabsf(x) > source_peak) source_peak = fabsf(x);
            if(hvm && fabsf(x) > hv_src) hv_src = fabsf(x);
            for(int stage = 0; stage < 2; stage++)
              if(enabled[stage]) {
                x = biquad(&v->filter[stage][ch], coeff[stage], x);
              }
            if(track && fabsf(x) > filter_peak) filter_peak = fabsf(x);
            if(hvm) {
              float y = fabsf(x);
              if(y > hv_flt) hv_flt = y;
            }
            decoded[ch][f] = x * vol;
          }
          produced++;
          if(hvm && f == NF - 1 && hv_flt * fabsf(vol) > 1.0f) {
            static unsigned nh;
            if(nh++ < 60)
              LOG("audio: hot voice %u: format %u, %u ch, rate %u, pitch %.2f, volume %.3f, source peak %.3f, after filters %.3f; filters %d/%d: %.3f %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f %.3f\n",
                  id, format, channels, rate, (double)pitch, (double)vol, (double)hv_src, (double)hv_flt, enabled[0], enabled[1],
                  (double)coeff[0][0], (double)coeff[0][1], (double)coeff[0][2], (double)coeff[0][3], (double)coeff[0][4],
                  (double)coeff[1][0], (double)coeff[1][1], (double)coeff[1][2], (double)coeff[1][3], (double)coeff[1][4]);
          }
          v->pos += step;
          v->fraction += step;
          u64 advance = (u64)(v->fraction + 1e-9);
          v->played += advance;
          v->fraction -= advance;
        }
        normalize(v, format, co);
        u32 sid = rd32(vi + 0x5c);
        const Split* sp = dest < 0 && nm && sid < NSPL && a->split[sid].n ? &a->split[sid] : NULL;
        for(unsigned ch = 0; ch < channels; ch++) {
          int routed = 0;
          if(dest >= 0) {
            for(unsigned k = 0; k < nbuf[dest]; k++) {
              float g = routing[ch][k];
              if(g == 0) continue;
              float* dst = a->mix + (dest * NC + k) * NF;
              for(unsigned f = 0; f < produced; f++) dst[f] += decoded[ch][f] * g;
            }
          } else if(sp) { /* channel ch of N goes to the splitter's destinations ch, ch+N, ch+2N... */
            for(unsigned j = ch; j < sp->n; j += channels) {
              i32 did = sp->dest[j];
              if(did < 0 || did >= NSD) continue;
              const SplitDest* d = &a->sdst[did];
              if(!d->in_use || d->mix < 0 || d->mix >= NM || map[d->mix] < 0) continue;
              int dm = map[d->mix];
              routed = 1;
              {
                static int gm2 = -1;
                if(gm2 < 0) gm2 = getenv("SWR_AUDIO_FX_METER") != NULL;
                if(gm2)
                  for(unsigned k = 0; k < nbuf[dm]; k++)
                    if(fabsf(d->vol[k]) > 4.0f || !isfinite(d->vol[k])) {
                      static unsigned ng2;
                      if(ng2++ < 40)
                        LOG("audio: big gain: voice %u via splitter destination %d -> mix %d buffer %u = %g\n", id, did, d->mix, k,
                            (double)d->vol[k]);
                      break;
                    }
              }
              float ftmp[NF];
              const float* srcp = split_filter((SplitDest*)d, decoded[ch], ftmp, produced);
              for(unsigned k = 0; k < nbuf[dm]; k++) {
                float g = d->vol[k];
                if(g == 0) continue;
                float* dst = a->mix + (dm * NC + k) * NF;
                for(unsigned f = 0; f < produced; f++) dst[f] += srcp[f] * g;
              }
            }
          }
          if(dest < 0 && !routed && nm && map[0] >= 0) {
            /* mixes are known and this voice reaches none: no mix named, and a splitter without a destination in use.
               Ocarina of Time plays its opening's sound on such voices (splitters 13 to 17 are sent with 0 destinations;
               why is open: a console would not be silent there). Kept audible in the final mix, front left and right */
            int fm = map[0];
            if(!v->unrouted_logged) {
              v->unrouted_logged = 1;
              static int said;
              if(said < 8) {
                said++;
                LOG("audio: voice %u names no mix and its splitter %d has no destination in use (%u listed): played in the final mix\n",
                    id, (i32)sid, sid < NSPL ? a->split[sid].n : 0);
              }
            }
            if(channels == 1) {
              for(unsigned k = 0; k < 2 && k < nbuf[fm]; k++) {
                float* dst = a->mix + (fm * NC + k) * NF;
                for(unsigned f = 0; f < produced; f++) dst[f] += decoded[ch][f] * .70710678f;
              }
            } else {
              float* dst = a->mix + (fm * NC + (ch < nbuf[fm] ? ch : 0)) * NF;
              for(unsigned f = 0; f < produced; f++) dst[f] += decoded[ch][f];
            }
          }
          if(dest >= 0 || sp || nm) {
          } else if(channels == 1) {
            for(unsigned f = 0; f < produced; f++) {
              float x = decoded[ch][f] * .70710678f;
              stereo[f * 2] += x;
              stereo[f * 2 + 1] += x;
            }
          } else {
            unsigned side = ch == 1 || ch == 5 ? 1 : 0;
            for(unsigned f = 0; f < produced; f++) stereo[f * 2 + side] += decoded[ch][f];
          }
        }
        if(track && source_peak > .00001f) {
          float route = dest < 0 ? 1 : 0;
          for(unsigned ch = 0; ch < channels; ch++)
            if(dest >= 0)
              for(unsigned k = 0; k < nbuf[dest]; k++)
                if(fabsf(routing[ch][k]) > route) route = fabsf(routing[ch][k]);
          LOG("audio: voice %u signal source=%.5f filtered=%.5f volume=%.4f route_peak=%.4f played=%llu mix=%d\n", id,
              (double)source_peak, (double)filter_peak, (double)vol, (double)route, (unsigned long long)v->played, dest);
          if(dest < 0) {
            char t[600];
            int o = 0;
            u32 sid2 = rd32(vi + 0x5c);
            const Split* s2 = sid2 < NSPL ? &a->split[sid2] : NULL; /* where a splitter voice goes */
            o += snprintf(t + o, sizeof t - o, "splitter %d, %u destinations:", (i32)sid2, s2 ? s2->n : 0);
            for(u32 j = 0; s2 && j < s2->n && j < 8 && o < 520; j++) {
              i32 did = s2->dest[j];
              const SplitDest* d = did >= 0 && did < NSD ? &a->sdst[did] : NULL;
              if(!d) {
                o += snprintf(t + o, sizeof t - o, " [%d ?]", did);
                continue;
              }
              o += snprintf(t + o, sizeof t - o, " [%d use%d mix%d(map %d) vol %.2f %.2f %.2f %.2f]", did, d->in_use, d->mix,
                            d->mix >= 0 && d->mix < NM ? map[d->mix] : -9, (double)d->vol[0], (double)d->vol[1], (double)d->vol[2],
                            (double)d->vol[3]);
            }
            LOG("audio: voice %u route: %s\n", id, t);
          }
          v->signal_logged = 1;
          signal_traces++;
        }
      }
    } else {
      /* an entry not in use is skipped, as the renderer does (yuzu InfoUpdater::UpdateVoices: `if(!in_use) continue`): its voice is left
         as it is and its status untouched. Free entries carry whatever id their memory holds, often 0, and resetting the voice of that
         id emptied a live voice's wave buffers every update: Mario Tennis Fever's movie sound (voices 0 and 1, streamed DSP-ADPCM) lost
         its left channel after the first buffer and went silent ~10 s in. A voice used again comes with is_new, which clears it.
         SWR_AUDIO_FREE_RESETS=1: as before */
      static int old = -1;
      if(old < 0) {
        const char* e = getenv("SWR_AUDIO_FREE_RESETS");
        old = e && *e == '1';
      }
      if(old) {
        v->nq = 0;
        v->pos = 0;
        v->carry_valid = 0;
        memset(v->filter, 0, sizeof v->filter);
        memset(v->busy, 0, sizeof v->busy);
      } else
        continue;
    }
    memcpy(status + i * 16, &v->played, 8);
    memcpy(status + i * 16 + 8, &v->consumed, 4);
  }
  int diagnostic = active && (!a->logged || a->updates - a->last_diag >= 400);
  /* mixes that feed others go first, whatever order they come in */
  /* a mix goes to another mix (0x924) or, with none named, through a splitter (0x928): destination j takes the mix's
     buffer j % buffers into its own mix with its own volumes */
  int incoming[NM] = {0}, done[NM] = {0};
  for(unsigned i = 0; i < nm; i++)
    if(mi[i]) {
      u32 id = rd32(mi[i] + 0x924), sid = rd32(mi[i] + 0x928);
      if(id < NM && map[id] >= 0) {
        if(map[id] != (int)i) incoming[map[id]]++;
      } else if(sid < NSPL)
        for(u32 j = 0; j < a->split[sid].n; j++) {
          i32 did = a->split[sid].dest[j];
          if(did < 0 || did >= NSD) continue;
          const SplitDest* d = &a->sdst[did];
          if(d->in_use && d->mix >= 0 && d->mix < NM && map[d->mix] >= 0 && map[d->mix] != (int)i) incoming[map[d->mix]]++;
        }
    }
  for(unsigned pass = 0; pass < nm; pass++)
    for(unsigned i = 0; i < nm; i++)
      if(mi[i] && !done[i] && incoming[i] <= 0) {
        done[i] = 1;
        if(o->u[3] == 0) mix_effects(a, i, rd32(mi[i] + 0x10), nbuf[i]);
        {
          static int meter = -1;
          static float mpk[NM];
          static unsigned mblk;
          if(meter < 0)
            meter = getenv("SWR_AUDIO_FX_METER") != NULL; /* per-mix peak after its effects, mixes over 1.0 logged every 5 s */
          if(meter) {
            u32 mid = rd32(mi[i] + 0x10);
            if(mid < NM) {
              float pk = 0;
              for(unsigned c = 0; c < nbuf[i]; c++)
                for(unsigned f = 0; f < NF; f++) {
                  float x = fabsf(a->mix[(i * NC + c) * NF + f]);
                  if(x > pk) pk = x;
                }
              if(pk > mpk[mid]) mpk[mid] = pk;
            }
            if(mid == rd32(mi[0] + 0x10) && ++mblk >= 1000) {
              mblk = 0;
              char t[400];
              int o2 = 0;
              for(unsigned m = 0; m < NM && o2 < 360; m++)
                if(mpk[m] > 1.0f) o2 += snprintf(t + o2, sizeof t - o2, " mix %u: %.2f", m, (double)mpk[m]);
              if(o2) LOG("audio: mixes over full scale, last 5 s:%s\n", t);
              memset(mpk, 0, sizeof mpk);
            }
          }
        }
        u32 id = rd32(mi[i] + 0x924), sid = rd32(mi[i] + 0x928);
        int dst = id < NM ? map[id] : -1;
        float volume = gain(mi[i]);
        if(dst >= 0 && dst != (int)i) {
          for(unsigned sc = 0; sc < nbuf[i]; sc++)
            for(unsigned dc = 0; dc < nbuf[dst]; dc++) {
              float g = rdf(mi[i] + 0x24 + (sc * NC + dc) * 4) * volume;
              if(g == 0) continue;
              {
                static int gm3 = -1;
                if(gm3 < 0) gm3 = getenv("SWR_AUDIO_FX_METER") != NULL;
                if(gm3 && (fabsf(g) > 4.0f || !isfinite(g))) {
                  static unsigned ng3;
                  if(ng3++ < 40)
                    LOG("audio: big gain: mix %u buffer %u -> mix %u buffer %u = %g (volume %g)\n", rd32(mi[i] + 0x10), sc,
                        rd32(mi[dst] + 0x10), dc, (double)g, (double)volume);
                }
              }
              for(unsigned f = 0; f < NF; f++) a->mix[(dst * NC + dc) * NF + f] += a->mix[(i * NC + sc) * NF + f] * g;
            }
          incoming[dst]--;
        } else if(dst < 0 && sid < NSPL)
          for(u32 j = 0; j < a->split[sid].n; j++) {
            i32 did = a->split[sid].dest[j];
            if(did < 0 || did >= NSD) continue;
            const SplitDest* d = &a->sdst[did];
            if(!d->in_use || d->mix < 0 || d->mix >= NM || map[d->mix] < 0 || map[d->mix] == (int)i) continue;
            int dm = map[d->mix];
            unsigned sc = j % nbuf[i];
            float mtmp[NF];
            const float* msrc = split_filter((SplitDest*)d, a->mix + (i * NC + sc) * NF, mtmp, NF);
            for(unsigned dc = 0; dc < nbuf[dm]; dc++) {
              float g = d->vol[dc] * volume;
              if(g == 0) continue;
              {
                static int gm4 = -1;
                if(gm4 < 0) gm4 = getenv("SWR_AUDIO_FX_METER") != NULL;
                if(gm4 && (fabsf(g) > 4.0f || !isfinite(g))) {
                  static unsigned ng4;
                  if(ng4++ < 40)
                    LOG("audio: big gain: mix %u buffer %u via splitter destination %d -> mix %d buffer %u = %g\n",
                        rd32(mi[i] + 0x10), sc, did, d->mix, dc, (double)g);
                }
              }
              for(unsigned f = 0; f < NF; f++) a->mix[(dm * NC + dc) * NF + f] += msrc[f] * g;
            }
            incoming[dm]--;
          }
      }
  int final = map[0];
  if(final >= 0) {
    float downmix[4] = {1.f, .70710678f, .5f, .70710678f};
    unsigned inputs[6] = {0, 1, 2, 3, 4, 5}, ninput = nbuf[final];
    if(ninput > 6) ninput = 6;
    for(unsigned k = 0; k < sinks_size / 0x140; k++) {
      const u8* p = sinks + k * 0x140;
      unsigned n = rd32(p + 0x120);
      if(p[0] == 1 && p[1] && n > 0 && n <= 6) {
        ninput = n;
        for(unsigned j = 0; j < n; j++) inputs[j] = p[0x124 + j];
        if(p[0x12b])
          for(int j = 0; j < 4; j++) downmix[j] = rdf(p + 0x12c + j * 4);
        break;
      }
    }
    for(unsigned j = 0; j < ninput; j++)
      if(inputs[j] >= nbuf[final]) inputs[j] = 0;
    float volume = gain(mi[final]);
    for(unsigned f = 0; f < NF; f++) {
      float ch[6] = {0};
      for(unsigned j = 0; j < ninput; j++) ch[j] = a->mix[(final * NC + inputs[j]) * NF + f];
      float l = ch[0], r = ninput > 1 ? ch[1] : ch[0];
      /* device sinks can give 5.1 even if the PC outputs stereo. keep the center (dialogue, jingles) and the rear
         channels instead of only taking the first pair. order: FL FR FC LFE BL BR */
      if(ninput == 6) {
        l = downmix[0] * ch[0] + downmix[1] * ch[2] + downmix[2] * ch[3] + downmix[3] * ch[4];
        r = downmix[0] * ch[1] + downmix[1] * ch[2] + downmix[2] * ch[3] + downmix[3] * ch[5];
      }
      stereo[f * 2] += l * volume;
      stereo[f * 2 + 1] += r * volume;
    }
    if(diagnostic) {
      a->last_diag = a->updates;
      {
        float peaks[6] = {0};
        for(unsigned j = 0; j < ninput; j++)
          for(unsigned f = 0; f < NF; f++) {
            float x = fabsf(a->mix[(final * NC + inputs[j]) * NF + f]);
            if(x > peaks[j]) peaks[j] = x;
          }
        LOG("audio: sink inputs=%u final_buffers=%u peaks=%.4f %.4f %.4f %.4f %.4f %.4f volume=%.3f\n", ninput, nbuf[final],
            (double)peaks[0], (double)peaks[1], (double)peaks[2], (double)peaks[3], (double)peaks[4], (double)peaks[5],
            (double)volume);
      }
    }
  }
  if(diagnostic) {
    for(unsigned i = 0; i < nm; i++)
      if(mi[i]) {
        float peak = 0;
        for(unsigned k = 0; k < nbuf[i]; k++)
          for(unsigned f = 0; f < NF; f++) {
            float x = fabsf(a->mix[(i * NC + k) * NF + f]);
            if(x > peak) peak = x;
          }
        LOG("audio: bus %u peak=%.5f volume=%.4f next=%u\n", rd32(mi[i] + 0x10), (double)peak, (double)gain(mi[i]),
            rd32(mi[i] + 0x924));
      }
  }
  if(active && !a->effect_log) {
    a->effect_log = 1;
    for(unsigned i = 0; i < nm; i++)
      if(mi[i]) {
        u32 msid = rd32(mi[i] + 0x928);
        char t[400];
        int o = 0;
        if(msid < NSPL)
          for(u32 j = 0; j < a->split[msid].n && j < 8 && o < 340; j++) {
            i32 did = a->split[msid].dest[j];
            const SplitDest* d = did >= 0 && did < NSD ? &a->sdst[did] : NULL;
            if(d)
              o += snprintf(t + o, sizeof t - o, " [%d use%d mix%d vol %.2f %.2f %.2f %.2f]", did, d->in_use, d->mix,
                            (double)d->vol[0], (double)d->vol[1], (double)d->vol[2], (double)d->vol[3]);
          }
        LOG("audio: mix id=%u buffers=%u volume=%.4f destination=%u splitter=%d (%u destinations)%s\n", rd32(mi[i] + 0x10), nbuf[i],
            (double)gain(mi[i]), rd32(mi[i] + 0x924), (i32)msid, msid < NSPL ? a->split[msid].n : 0, t);
      }
    for(u32 i = 0; i < a->neffects; i++) {
      const u8* e = a->effects[i].config;
      if(e[0])
        LOG("audio: effect %u type=%u enabled=%u mix=%u order=%u%s\n", i, e[0], e[2], rd32(e + 4), rd32(e + 0x18),
            (e[0] >= 1 && e[0] <= 9) ? "" : " (DSP not implemented)");
    }
  }
  if(active && !a->logged) {
    a->logged = 1;
    LOG("audio: audren mixer active (%d voices, %u mixes), PCM/DSP-ADPCM, %s\n", active, nm,
        nm ? "mix routing" : "direct stereo fallback");
  }
  if(a->update_blocks) a->update_blocks--;
  a->updates++;
  return active;
}
