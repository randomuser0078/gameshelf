/* runtime/joy2/joy2_pad.h on REAL recordings (tools/joy2/joy2_probe.py: 8 bytes arrival ns, 1 byte length, the report), a right and a left Joy-Con 2:
   gcc -std=gnu11 -fsanitize=address,undefined -Iruntime/joy2 tests/joy2_pad_test.c -lm -o x && ./x RIGHT.reports LEFT.reports
   and, with no recordings, on made-up reports only. */
#include <stdio.h>
#include <math.h>
#include "joy2_pad.h"
static int fails, checks;
#define CK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %d: ", __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)
static void rep(uint8_t* d, uint32_t ms, uint32_t buttons, const int16_t raw[6]) {
  memset(d, 0, 63); memcpy(d, &ms, 4); memcpy(d + 4, &buttons, 4);
  uint32_t a = 2048 | 2048 << 12; d[10] = a; d[11] = a >> 8; d[12] = a >> 16; d[13] = a; d[14] = a >> 8; d[15] = a >> 16;
  memcpy(d + 0x30, raw, 12);
}
static void feed(J2Half* h, s2_dev* dev, const uint8_t* d, uint64_t t) { CK(s2_report_parse(d, 63, &dev->r), "parse"); dev->have = 1; j2half_feed(h, dev, t); }
static void made_up(void) {
  J2Half L = {0}, R = {.right = 1}; s2_dev dl = {0}, dr = {0}; uint8_t d[63]; float o[3];
  s2_cal_default(&dl.cal[0]); s2_cal_default(&dr.cal[0]);
  int16_t flat[6] = {0, 0, 4096, 0, 0, 0};   /* lying face up: raw z up */
  rep(d, 1000, S2_A | S2_ZR | S2_HOME, flat); feed(&R, &dr, d, 5000000);
  rep(d, 1000, S2_LEFT | S2_ZL | S2_CAPTURE | S2_SL_L, flat); feed(&L, &dl, d, 5000000);
  J2View J = {'J', &L, &R}, lone_l = {'L', &L, NULL}, lone_r = {'R', NULL, &R};
  CK(j2_button(&J, 1) && !j2_button(&J, 0) && j2_button(&J, 13) && j2_button(&J, 5) && j2_button(&J, 15) && j2_button(&J, 17), "pair buttons");
  CK(j2_axis(&J, 4) == 32767 && j2_axis(&J, 5) == 32767 && j2_axis(&J, 0) == 0 && j2_axis(&J, 3) == 0, "pair triggers and resting sticks");
  CK(j2_button(&lone_r, 0) && j2_button(&lone_r, 18) && j2_button(&lone_r, 5) && !j2_button(&lone_r, 1), "a right one alone: A is south, ZR paddle 3");
  CK(j2_button(&lone_l, 0) && j2_button(&lone_l, 19) && j2_button(&lone_l, 9) && j2_button(&lone_l, 5), "a left one alone: Left is south, ZL paddle 4, SL the left shoulder");
  /* face up: the console reads gravity 0 0 -1; backend_x11.c makes that from SDL's values as (-a0, a2, -a1) / G */
  CK(!j2_sensor(&J, 5, o) && fabsf(-o[0] / 9.80665f) < 1e-4f && fabsf(o[2] / 9.80665f) < 1e-4f && fabsf(-o[1] / 9.80665f + 1) < 1e-4f, "face up %f %f %f", o[0], o[1], o[2]);
  CK(j2_sensor(&lone_r, 5, o) == -1 && !j2_sensor(&lone_r, 1, o), "one alone has no halves");
  /* a turn about each raw axis lands on the same console axis (the pair's map is the identity for rotation), in turns a second */
  for (int ax = 0; ax < 3; ax++) {
    int16_t raw[6] = {0, 0, 4096, 0, 0, 0}; raw[3 + ax] = (int16_t)lrintf(360.f / S2_GYRO_DPS);   /* one turn a second */
    rep(d, 1010 + (uint32_t)ax * 10, 0, raw); feed(&R, &dr, d, 15000000 + (uint64_t)ax * 10000000);
    CK(fabsf(R.gyro[ax] - 1) < 2e-3f && fabsf(R.gyro[(ax + 1) % 3]) < 1e-6f, "turn about %d: %f %f %f", ax, R.gyro[0], R.gyro[1], R.gyro[2]);
    float c[3]; CK(!j2_sensor(&J, 6, o), "gyro"); c[0] = o[0] / 6.2831853f; c[1] = -o[2] / 6.2831853f; c[2] = o[1] / 6.2831853f;   /* backend_x11.c's way back */
    CK(fabsf(c[ax] - 1) < 2e-3f, "through SDL's frame, axis %d: %f %f %f", ax, c[0], c[1], c[2]);
  }
  /* one alone: what SDL gives sideways, svc_hid.c's single_turn makes upright again */
  int16_t tilt[6] = {1000, 2000, 3000, 500, 600, 700}; rep(d, 1100, 0, tilt); feed(&R, &dr, d, 100000000); rep(d, 1100, 0, tilt); L.clock.have = 0; feed(&L, &dl, d, 100000000);
  for (int k = 0; k < 2; k++) {
    const J2Half* h = k ? &R : &L; J2View v = {k ? 'R' : 'L', k ? NULL : &L, k ? &R : NULL};
    CK(!j2_sensor(&v, 1, o), "accel"); float c[3] = {-o[0] / 9.80665f, o[2] / 9.80665f, -o[1] / 9.80665f}, a = c[0], b = c[1];
    c[0] = k ? -b : b; c[1] = k ? a : -a;   /* single_turn */
    CK(fabsf(c[0] - h->acc[0]) < 1e-4f && fabsf(c[1] - h->acc[1]) < 1e-4f && fabsf(c[2] - h->acc[2]) < 1e-4f, "%c alone upright again: %f %f %f", v.kind, c[0], c[1], c[2]);
  }
  CK(R.qn == 5 && L.qn == 2 && R.q[R.qh].t_us == 5000, "samples kept: %u %u", R.qn, L.qn);
  rep(d, 1100, S2_B, tilt); feed(&R, &dr, d, 101000000); CK(R.qn == 5 && R.repeats == 1 && j2_button(&lone_r, 2), "a repeated report: its buttons, no second sample");
  /* sticks: a lone one's stick turned as backend_seat_single expects (left: x = sy, y = -sx; right: x = -sy, y = sx, with sy = -axis 1) */
  uint32_t up = 2048 | (2048 + 1100) << 12; memset(d + 10, 0, 6); d[10] = up; d[11] = up >> 8; d[12] = up >> 16; d[13] = up; d[14] = up >> 8; d[15] = up >> 16;
  uint32_t ms = 1200; memcpy(d, &ms, 4); feed(&R, &dr, d, 200000000); feed(&L, &dl, d, 200000000);
  CK(j2_axis(&J, 1) < -25000 && j2_axis(&J, 3) < -25000 && abs(j2_axis(&J, 0)) < 2000, "pair: stick up is SDL's y negative: %d %d", j2_axis(&J, 1), j2_axis(&J, 3));
  { int sx = j2_axis(&lone_l, 0), sy = -j2_axis(&lone_l, 1); CK(-sx > 25000 && abs(sy) < 2000, "left alone, up: x %d y %d", sy, -sx); }
  { int sx = j2_axis(&lone_r, 0), sy = -j2_axis(&lone_r, 1); CK(sx > 25000 && abs(-sy) < 2000, "right alone, up: x %d y %d", -sy, sx); }
  /* the mouse: counts only while it lies on a surface, the counters wrap */
  J2Half M = {.right = 1}; s2_dev dm = {0}; int16_t z[6] = {0};
  struct { int16_t x, y; uint16_t s; } st[] = {{32760, 10, 150}, {-32764, 30, 150}, {-32764, 30, 3200}, {900, 900, 3200}, {900, 900, 150}, {910, 890, 150}};
  for (unsigned i = 0; i < 6; i++) { rep(d, 2000 + i * 8, 0, z); memcpy(d + 0x10, &st[i].x, 2); memcpy(d + 0x12, &st[i].y, 2); uint16_t q = 1600; memcpy(d + 0x14, &q, 2); memcpy(d + 0x16, &st[i].s, 2); feed(&M, &dm, d, 300000000 + i * 8000000ull); }
  CK(M.mouse_have && !M.mouse_up && M.mouse_dx == 12 + 10 && M.mouse_dy == 20 - 10, "mouse travel %d %d", M.mouse_dx, M.mouse_dy);
  for (int i = 0; i < 80; i++) { rep(d, 3000 + (uint32_t)i * 8, 0, z); feed(&M, &dm, d, 400000000 + (uint64_t)i * 8000000); }
  CK(M.qn == J2_Q && M.dropped == 6 + 80 - J2_Q, "the oldest samples go when nobody takes them: %u dropped", M.dropped);
}
static void recording(const char* path, int right, uint32_t expect) {
  FILE* f = fopen(path, "rb"); if (!f) { printf("no recording %s\n", path); fails++; return; }
  J2Half h = {.right = right}; s2_dev dev = {0}; s2_cal_default(&dev.cal[0]);
  uint64_t t, last_us = 0; uint8_t n, d[255]; uint32_t seen = 0; unsigned total = 0, back = 0, n_s = 0; double g_sum = 0, t0 = 0, t1 = 0; int minx = 0, maxx = 0, miny = 0, maxy = 0;
  J2View v = {right ? 'R' : 'L', right ? NULL : &h, right ? &h : NULL}, pair = {'J', right ? NULL : &h, right ? &h : NULL};
  long travel = 0;
  while (fread(&t, 8, 1, f) == 1 && fread(&n, 1, 1, f) == 1 && fread(d, 1, n, f) == n) {
    if (!s2_report_parse(d, n, &dev.r)) continue;
    dev.have = 1; j2half_feed(&h, &dev, t); total++;
    for (int b = 0; b < 20; b++) if (j2_button(&pair, b)) seen |= 1u << b;
    if (j2_axis(&pair, right ? 5 : 4)) seen |= 1u << 20;
    int x = j2_axis(&pair, right ? 2 : 0), y = j2_axis(&pair, right ? 3 : 1); if (x < minx) minx = x; if (x > maxx) maxx = x; if (y < miny) miny = y; if (y > maxy) maxy = y;
    (void)v;
    while (h.qn) { J2Sample s = h.q[h.qh]; h.qh = (h.qh + 1) % J2_Q; h.qn--;
      if (s.t_us <= last_us) back++; last_us = s.t_us; if (!n_s) t0 = (double)s.t_us; t1 = (double)s.t_us; n_s++;
      g_sum += sqrt((double)s.acc[0] * s.acc[0] + (double)s.acc[1] * s.acc[1] + (double)s.acc[2] * s.acc[2]); }
    travel += labs((long)h.mouse_dx) + labs((long)h.mouse_dy); h.mouse_dx = h.mouse_dy = 0;
  }
  fclose(f);
  double rate = n_s / ((t1 - t0) / 1e6);
  printf("%s: %u reports, %u samples (%.1f a second), %u lost by its clock, %u repeats, mean pull %.2f G, stick x %d..%d y %d..%d, buttons 0x%06x, mouse travel %ld\n",
         right ? "right" : "left", total, n_s, rate, h.lost, h.repeats, g_sum / n_s, minx, maxx, miny, maxy, seen, travel);
  CK(total > 5000 && n_s + h.repeats == total, "samples %u of %u", n_s, total);
  CK(!back, "%u sample times not after the one before", back);
  CK(rate > 100 && rate < 140, "rate %.1f", rate);
  CK(g_sum / n_s > 0.9 && g_sum / n_s < 1.5, "mean pull %.2f G (a swung controller: a little over 1)", g_sum / n_s);
  CK((seen & expect) == expect, "buttons seen 0x%06x, expected 0x%06x", seen, expect);
  CK(minx < -30000 && maxx > 30000 && miny < -30000 && maxy > 30000, "the stick reaches its edges");
  CK(h.mouse_have && travel > 5000, "mouse travel %ld", travel);
}
int main(int c, char** a) {
  made_up();
  if (c == 3) {   /* 2026-12-30: right A B X Y R ZR Plus Home SL SR; left L ZL Minus Capture, the four arrows, SL SR */
    recording(a[1], 1, 1u << 0 | 1u << 1 | 1u << 2 | 1u << 3 | 1u << 6 | 1u << 5 | 1u << 10 | 1u << 16 | 1u << 18 | 1u << 20);
    recording(a[2], 0, 1u << 4 | 1u << 15 | 1u << 9 | 1u << 11 | 1u << 12 | 1u << 13 | 1u << 14 | 1u << 17 | 1u << 19 | 1u << 20);
  }
  printf("%d checks, %d failed\n", checks, fails); return fails != 0;
}
