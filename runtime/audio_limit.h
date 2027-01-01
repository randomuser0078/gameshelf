/* SwitchRecomp by MZ Labs, Copyright 2026 MZ Labs. AGPL-3.0, see LICENSE.txt and NOTICE.txt. */
#ifndef SWR_AUDIO_LIMIT_H
#define SWR_AUDIO_LIMIT_H
#include <math.h>
/* stereo linked peak limiter, fast attack and 100ms release. the headroom goes in before converting so loud mixer
   peaks don't get flattened */
static inline float swr_audio_gain(const float* pcm, unsigned frames, float previous) {
  float peak = 0;
  for(unsigned i = 0; i < frames * 2; i++)
    if(isfinite(pcm[i]) && fabsf(pcm[i]) > peak) peak = fabsf(pcm[i]);
  float ceiling = peak > .95f ? .95f / peak : 1.f;
  float released = 1.f - (1.f - previous) * expf(-(float)frames / 4800.f);
  return ceiling < released ? ceiling : released;
}
/* the same limiter with a gain for every frame (2026-12-30). The one above holds one gain for a whole 5 ms packet, so it steps at the packet's edge,
   and it only ever saw peaks already cut off at 1. Here the gain eases down over the 1 ms before a peak (inside the packet; a peak at its very start
   drops at once), holds 10 ms and comes back over 100 ms. Below 0.95 it is exactly 1: the sound is untouched. SWR_AUDIO_LIMIT_OLD=1: the old one */
typedef struct {
  float gain; /* 0 at the start = 1 */
  unsigned hold;
} SwrLimiter;
enum { SWR_LIMIT_HOLD = 480, SWR_LIMIT_ATTACK = 48 };
static inline void swr_audio_limit(SwrLimiter* s, const float* pcm, unsigned frames, float* gain) {
  float g = s->gain > 0 ? s->gain : 1.f, need = 1.f;
  /* backwards: the most each frame may have so that the peaks after it are met in time */
  for(unsigned i = frames; i-- > 0;) {
    float l = fabsf(pcm[i * 2]), r = fabsf(pcm[i * 2 + 1]), m = 0;
    if(isfinite(l)) m = l;
    if(isfinite(r) && r > m) m = r;
    float ceiling = m > .95f ? .95f / m : 1.f, eased = need + 1.f / SWR_LIMIT_ATTACK;
    need = ceiling < eased ? ceiling : eased;
    gain[i] = need;
  }
  for(unsigned i = 0; i < frames; i++) {
    if(gain[i] <= g && gain[i] < 1.f) {
      g = gain[i];
      s->hold = SWR_LIMIT_HOLD;
    } else if(s->hold)
      s->hold--;
    else if(g < 1.f) {
      g += (1.f - g) * (1.f / 4800.f);
      if(g > .9995f) g = 1.f; /* nearer than this the steps are too small for a float */
      if(g > gain[i]) g = gain[i];
    }
    gain[i] = g;
  }
  s->gain = g;
}
#endif
