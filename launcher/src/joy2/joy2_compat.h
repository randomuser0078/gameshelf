/* What joy2_proto.h (nxnative's switch2_proto.h) takes from nxnative's dm_input.h and stick_deadzone.h, for this runtime: the npad button
   bits, the stick range and the round dead zone. MIT, (c) nxnative contributors (LICENSE-nxnative.txt beside this file). The dead zone's
   environment override is left out: this runtime has its own setting per controller (pad_tune.h). */
#ifndef JOY2_COMPAT_H
#define JOY2_COMPAT_H
#include <math.h>
#include <stdint.h>
enum {
  DM_BTN_A = 1u << 0, DM_BTN_B = 1u << 1, DM_BTN_X = 1u << 2, DM_BTN_Y = 1u << 3,
  DM_BTN_LS = 1u << 4, DM_BTN_RS = 1u << 5, DM_BTN_L = 1u << 6, DM_BTN_R = 1u << 7,
  DM_BTN_ZL = 1u << 8, DM_BTN_ZR = 1u << 9, DM_BTN_PLUS = 1u << 10, DM_BTN_MINUS = 1u << 11,
  DM_BTN_LEFT = 1u << 12, DM_BTN_UP = 1u << 13, DM_BTN_RIGHT = 1u << 14, DM_BTN_DOWN = 1u << 15,
  DM_BTN_LSL = 1u << 24, DM_BTN_LSR = 1u << 25, DM_BTN_RSL = 1u << 26, DM_BTN_RSR = 1u << 27,
};
#define DM_BTN_GL (1ull << 61) /* the back buttons: no npad bit */
#define DM_BTN_GR (1ull << 62)
#define DM_STICK_MAX 32767
static inline float stick_deadzone_for(int right, float own) { (void)right; return own; }
static inline void stick_deadzone_apply_f(float x, float y, float dz, float* ox, float* oy) {
  float k = 1.f, r = hypotf(x, y);
  if(dz >= 1.f || (dz > 0.f && r <= dz)) { *ox = *oy = 0.f; return; }
  if(dz > 0.f) k = (r - dz) / ((1.f - dz) * r);
  *ox = fmaxf(-1.f, fminf(1.f, x * k));
  *oy = fmaxf(-1.f, fminf(1.f, y * k));
}
#endif
