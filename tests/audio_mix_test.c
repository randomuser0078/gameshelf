/* the limiter (audio_limit.h) and the 6-channel 3D reverb (audio_reverb.c, its cases after totk-pc-recomp's audio_reverb_check, MIT).
   gcc -std=gnu11 -Iruntime tests/audio_mix_test.c -lm */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "audio_limit.h"
#include "../runtime/audio_reverb.c"
_Noreturn void audio_fx_fatal(const char* w) { (void)w; abort(); }
static int bad, all;
#define CHECK(c, w) do { all++; if(!(c)) { bad++; printf("FAIL %d: %s\n", __LINE__, w); } } while(0)
enum { F = 240 };
static float worst, step;
static SwrLimiter L;
static float run(const float* p, float prev) {
  float g[F];
  swr_audio_limit(&L, p, F, g);
  for(int i = 0; i < F; i++) {
    float a = fabsf(p[2 * i]) > fabsf(p[2 * i + 1]) ? fabsf(p[2 * i]) : fabsf(p[2 * i + 1]);
    if(a * g[i] > worst) worst = a * g[i];
    if(fabsf(g[i] - prev) > step) step = fabsf(g[i] - prev);
    prev = g[i];
  }
  return prev;
}
int main(void) {
  float p[F * 2], g[F], last = 1;
  for(int i = 0; i < F * 2; i++) p[i] = (i % 7 - 3) * .3f;
  swr_audio_limit(&L, p, F, g);
  int one = 1;
  for(int i = 0; i < F; i++) one &= g[i] == 1.f;
  CHECK(one, "under 0.95 the sound is untouched");
  memset(p, 0, sizeof p); p[2 * 150] = 2.f; p[2 * 60 + 1] = -1.2f;
  last = run(p, last);
  CHECK(worst <= .9501f, "peaks end at 0.95"); CHECK(step < .03f, "the gain eases, no step"); CHECK(last < .48f, "held after the peak");
  memset(p, 0, sizeof p);
  for(int b = 0; b < 20; b++) last = run(p, last);
  CHECK(last > .7f && last < .9f, "about 100 ms to come back");
  for(int b = 0; b < 300; b++) last = run(p, last);
  CHECK(last == 1.f, "back to exactly 1");
  srand(4); worst = 0;
  for(int b = 0; b < 4000; b++) { for(int i = 0; i < F * 2; i++) p[i] = (rand() / (float)RAND_MAX * 2 - 1) * (b % 50 < 10 ? 3.f : .8f); p[7] = b % 9 ? p[7] : NAN; last = run(p, last); }
  CHECK(worst <= .9501f && last > 0, "never over, whatever comes");

  Reverb3dParam q = {.sample_rate = 48000, .channels = 6, .decay_time = 1, .hf_decay_ratio = 1, .hf_reference = 5000, .reverb_gain = -12000, .density = 50, .diffusion = 50, .dry_gain = .25f};
  float io[6][8], *pio[6];
  for(int c = 0; c < 6; c++) { pio[c] = io[c]; for(int k = 0; k < 8; k++) io[c][k] = 4; }
  Reverb3d* r = audio_reverb_create(&q);
  audio_reverb_process(r, pio, pio, 1);
  CHECK(fabsf(io[4][0] - 1) < 1e-4f, "the centre is written, not added to itself");
  audio_reverb_free(r);
  static const int map[20] = {4, 0, 0, 1, 1, 1, 1, 2, 2, 2, 1, 1, 1, 0, 0, 0, 0, 3, 3, 3};
  q.dry_gain = 0;
  for(int t = 0; t < 20; t++) {
    r = audio_reverb_create(&q);
    for(int i = 0; i < 20; i++) r->early_time[i] = 2;
    r->early_time[t] = 1;
    r->pre.data[(r->pre.write + r->pre.cap - 1) % (r->pre.cap + 1)] = 1;
    float in[6] = {0}, out[6] = {0}, *pi[6], *po[6];
    for(int c = 0; c < 6; c++) { pi[c] = &in[c]; po[c] = &out[c]; }
    audio_reverb_process(r, pi, po, 1);
    int ok = 1;
    for(int c = 0; c < 6; c++) ok &= fabsf(out[c] - (c == map[t] || c == 5 ? early_gains[t] : 0)) < 1e-5f;
    CHECK(ok, "each reflection in its channel and the LFE");
    audio_reverb_free(r);
  }
  printf("audio_mix_test: %d checks, %d failed\n", all, bad);
  return bad != 0;
}
