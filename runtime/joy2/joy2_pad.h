/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the GNU Affero General Public License v3.0, see LICENSE.txt and NOTICE.txt.
   Forks and derived works have to keep the credit to SwitchRecomp by MZ Labs and the startup screen. */
/* Switch 2 Joy-Cons as the controllers backend_x11.c already knows (2026-12-30): what one Joy-Con 2's reports hold (J2Half), and a pair or
   a lone one answered as SDL answers for Switch 1 Joy-Cons, so every seat, menu and game path made for those works unchanged:
     a pair ('J')      SDL's combined Joy-Con controller, buttons by position, each half's own motion
     one alone (L, R)  SDL's "mini-gamepad": lying sideways, rail on top (backend_x11.c backend_seat_single turns it upright again)
   No Bluetooth, no threads: joy2_seat.h feeds it, tests/joy2_pad_test.c replays real recordings through it. */
#ifndef JOY2_PAD_H
#define JOY2_PAD_H
#include "joy2_proto.h"

#define J2_Q 64
typedef struct { float acc[3], gyro[3]; uint64_t t_us; } J2Sample; /* the console's frame, held upright: G (the pull of gravity), turns a second */
typedef struct {
  int right, have;
  s2_dev dev; /* the last report and the stick calibration */
  s2_clock clock;
  float acc[3], gyro[3]; /* the last sample */
  J2Sample q[J2_Q];      /* the samples not yet taken, oldest at qh */
  unsigned qh, qn, dropped, lost, reports, repeats;
  int mouse_have, mouse_up, mouse_seen, mouse_was_down; /* the mouse sensor: it reports, it is lifted */
  int16_t mx, my;
  int32_t mouse_dx, mouse_dy; /* slid on a surface since last taken (x right, y toward the player) */
} J2Half;

/* one report of this Joy-Con (dev->r), arrived at arrival_ns */
static inline void j2half_feed(J2Half* h, const s2_dev* dev, uint64_t arrival_ns) {
  unsigned lost = 0;
  int repeat = h->have && h->clock.have && dev->r.clock_ms == h->clock.ms; /* the same report again: its buttons count, its motion was taken */
  uint64_t t = s2_clock_sample(&h->clock, dev->r.clock_ms, arrival_ns, &lost);
  h->lost += lost;
  h->reports++;
  h->dev = *dev;
  h->have = 1;
  if(s2_mouse_present(&dev->r)) {
    int down = s2_mouse_on_surface(&dev->r);
    if(h->mouse_seen && down && h->mouse_was_down) { /* only what it slid while it lay on something */
      h->mouse_dx += s2_mouse_delta(dev->r.mouse_x, h->mx);
      h->mouse_dy += s2_mouse_delta(dev->r.mouse_y, h->my);
    }
    h->mx = dev->r.mouse_x;
    h->my = dev->r.mouse_y;
    h->mouse_seen = h->mouse_have = 1;
    h->mouse_was_down = down;
    h->mouse_up = !down;
  }
  if(repeat) { h->repeats++; return; }
  float rot[3];
  J2Sample s;
  s2_motion(dev->r.raw, s2_map_pair, NULL, S2_GYRO_RAD, s.acc, rot);
  for(int i = 0; i < 3; i++) s.gyro[i] = rot[i] / 6.2831853f;
  s.t_us = t / 1000;
  memcpy(h->acc, s.acc, sizeof h->acc);
  memcpy(h->gyro, s.gyro, sizeof h->gyro);
  if(h->qn == J2_Q) { h->qh = (h->qh + 1) % J2_Q; h->qn--; h->dropped++; }
  h->q[(h->qh + h->qn++) % J2_Q] = s;
}

typedef struct { char kind; const J2Half *l, *r; } J2View; /* 'J': both; 'L' / 'R': that one alone (the other NULL) */

/* a lone Joy-Con's upright vector as SDL gives it for the sideways hold (svc_hid.c single_turn undoes exactly this) */
static inline void j2_sideways(char kind, float* v) {
  float x = v[0], y = v[1];
  v[0] = kind == 'L' ? -y : y;
  v[1] = kind == 'L' ? x : -x;
}
/* SDL's sensor values (SDL_SENSOR_ACCEL 1 / GYRO 2, a pair's halves 3 4 left, 5 6 right): X right, Y up, Z toward the player, m/s2 and
   rad/s; what backend_x11.c turns back into the console's frame. 0 = answered, as SDL */
static inline int j2_sensor(const J2View* v, int sensor, float out[3]) {
  const J2Half* h = sensor == 3 || sensor == 4 ? v->l : sensor == 5 || sensor == 6 ? v->r : v->r ? v->r : v->l;
  if(sensor < 1 || sensor > 6 || !h || !h->have || (sensor > 2 && v->kind != 'J')) return -1;
  float c[3];
  memcpy(c, sensor & 1 ? h->acc : h->gyro, sizeof c);
  if(v->kind != 'J') j2_sideways(v->kind, c);
  if(sensor & 1) { out[0] = -c[0] * 9.80665f; out[1] = -c[2] * 9.80665f; out[2] = c[1] * 9.80665f; }
  else { out[0] = c[0] * 6.2831853f; out[1] = c[2] * 6.2831853f; out[2] = -c[1] * 6.2831853f; }
  return 0;
}
/* SDL_GameControllerButton numbers: 0 south, 1 east, 2 west, 3 north, 4 Back, 5 Guide, 6 Start, 7 / 8 stick clicks, 9 / 10 shoulders, 11..14 Up Down
   Left Right, 15 Misc1 (Capture), 16..19 paddles (a pair's rail buttons, as SDL: right SR, left SL, right SL, left SR) */
static inline int j2_button(const J2View* v, int b) {
  uint32_t L = v->l && v->l->have ? v->l->dev.r.buttons : 0, R = v->r && v->r->have ? v->r->dev.r.buttons : 0;
  if(v->kind == 'J') {
    static const uint32_t m[20] = {S2_B, S2_A, S2_Y, S2_X, S2_MINUS, S2_HOME, S2_PLUS, S2_LSTICK, S2_RSTICK, S2_L, S2_R, S2_UP, S2_DOWN, S2_LEFT, S2_RIGHT, S2_CAPTURE,
                                   S2_SR_R, S2_SL_L, S2_SL_R, S2_SR_L};
    return b >= 0 && b < 20 && ((L | R) & m[b]) != 0;
  }
  if(v->kind == 'L') {
    static const uint32_t m[20] = {S2_LEFT, S2_DOWN, S2_UP, S2_RIGHT, 0, S2_CAPTURE, S2_MINUS, S2_LSTICK, 0, S2_SL_L, S2_SR_L, 0, 0, 0, 0, 0, 0, S2_L, 0, S2_ZL};
    return b >= 0 && b < 20 && (L & m[b]) != 0;
  }
  static const uint32_t m[20] = {S2_A, S2_X, S2_B, S2_Y, 0, S2_HOME, S2_PLUS, S2_RSTICK, 0, S2_SL_R, S2_SR_R, 0, 0, 0, 0, 0, S2_R, 0, S2_ZR, 0};
  return b >= 0 && b < 20 && (R & m[b]) != 0;
}
/* SDL_GameControllerAxis: 0 1 the left stick (y down), 2 3 the right one, 4 5 the triggers (ZL, ZR: all or nothing) */
static inline int j2_axis(const J2View* v, int a) {
  int32_t st[2] = {0, 0};
  int val = 0;
  if(v->kind == 'J') {
    if(a == 4) return v->l && v->l->have && (v->l->dev.r.buttons & S2_ZL) ? 32767 : 0;
    if(a == 5) return v->r && v->r->have && (v->r->dev.r.buttons & S2_ZR) ? 32767 : 0;
    const J2Half* h = a < 2 ? v->l : v->r;
    if(a < 0 || a > 3 || !h || !h->have) return 0;
    s2_joy_stick(&h->dev, h->right, st);
    val = a & 1 ? -st[1] : st[0];
  } else {
    const J2Half* h = v->kind == 'L' ? v->l : v->r;
    if(a < 0 || a > 1 || !h || !h->have) return 0;
    s2_joy_stick(&h->dev, h->right, st);
    /* upright (x, y up) to the sideways pad's axes: left x = -y, y(down) = -x; right x = y, y(down) = x */
    val = v->kind == 'L' ? (a ? -st[0] : -st[1]) : (a ? st[0] : st[1]);
  }
  return val > 32767 ? 32767 : val < -32768 ? -32768 : val;
}
#endif
