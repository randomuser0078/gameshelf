/* The mouse as the game's own camera (g3; ini mouse_camera=native, default stick), for games whose profile hooks their player
   camera's update (Ocarina of Time: profiles/0400486024DEC000/patches.tsv, set mouse_camera). The captured mouse turns the camera's
   yaw and pitch in degrees: no dead zone, no curve, no smoothing, no top speed. Everywhere the game takes the camera for itself the
   mouse is the right stick as before (mouse_pan.h).

   Ocarina's facts (found by the Hookshot/Longshot projects for this build, e0f3ccfa; written here from their description): the player
   camera's update runs once a frame with the camera in x0; the camera holds its pitch limits at +0x178/+0x17c (degrees, about
   -85..89), its pitch at +0x18c (grows as the view tilts down), its yaw at +0x1a4 (falls as the view turns right, wrapped at 180)
   and its state at +0x204: 3 while it follows Link by itself, 4 while the player turns it; other states belong to the game.
   In state 3 the game eases the pitch back and swings the yaw behind Link as he walks. So the angles the mouse chose are kept here
   and written back before every update: the game's follow still runs inside a frame, but never adds up over frames.

   The mouse owns the camera only while (a) its update ran in the last 150 ms in state 3 or 4, and (b) the player holds none of
   ZR (aim), L, R (item wheel / lock-on), which give the right stick to the game. Starting points: the target restarts from the
   camera's own angles when it has none, when it is another camera, when the player's own right stick turns it this frame, when the
   update did not run for 150 ms (loads, other cameras), and when the angles the update left are far from what was written (the game
   placed the camera itself: a new map, a scripted turn). */
#include "rt.h"
#include <math.h>
#include <string.h>

enum { LIMITS_AT = 0x178, PITCH_AT = 0x18c, YAW_AT = 0x1a4, STATE_AT = 0x204 };
#define LIVE_NS 150000000ull
#define DEG_PER_COUNT 0.1
#define JUMP_YAW 25.0f     /* degrees between what was written and what the next update finds: the game placed the camera */
#define JUMP_PITCH 20.0f
#define NPAD_L (1u << 6)
#define NPAD_R (1u << 7)
#define NPAD_ZR (1u << 9)

static volatile int g_native;                 /* ini mouse_camera=native */
static volatile int g_pdx, g_pdy;             /* the mouse's motion for the camera, not yet applied */
static volatile int g_free = 1,
                    g_held;       /* from the controller's read: the player leaves the camera free / turns it with the stick */
static volatile int g_sens = 100, g_invert;   /* percent; bit 0 horizontal, bit 1 vertical */
static volatile u64 g_hook_ns;                /* the last update in state 3 or 4 (0: another state) */
static volatile u64 g_take_ns;                /* the last controller read with the mouse captured */
static u64 own_cam;
static float t_yaw, t_pitch, w_yaw, w_pitch;
static int t_ok;
static u64 applied, cams;

void mcam_set_native(int on) {
  g_native = on;
}

/* With every read of the controller while the mouse is captured: dx, dy its motion since the last read; buttons the player's
   (Npad bits); rx, ry the right stick from keys and pads (not the mouse). Returns 1 when the camera takes the motion (the caller
   leaves it out of the stick), 0 when it is the stick's. */
int mcam_take(int dx, int dy, u32 buttons, int rx, int ry, int sens, int invert) {
  if(!g_native) return 0;
  g_take_ns = plat_ns();
  g_sens = sens;
  g_invert = invert;
  g_free = !(buttons & (NPAD_ZR | NPAD_L | NPAD_R));
  g_held = rx > 6000 || rx < -6000 || ry > 6000 || ry < -6000;
  u64 h = g_hook_ns;
  if(!g_free || !h || plat_ns() - h >= LIVE_NS) return 0;
  if(dx) __atomic_add_fetch(&g_pdx, dx, __ATOMIC_RELAXED);
  if(dy) __atomic_add_fetch(&g_pdy, dy, __ATOMIC_RELAXED);
  return 1;
}

static float getf(u8* m, u64 a) {
  float f;
  memcpy(&f, m + a, 4);
  return f;
}
static void putf(u8* m, u64 a, float f) {
  memcpy(m + a, &f, 4);
}
static float wrap180(float x) {
  return (float)remainder((double)x, 360.0);
}

/* the camera's update, before it reads anything (the profile's hook, patches.c) */
static volatile int g_hooked; /* the game has the camera hook (its profile patches it in): the pause menu offers the setting */
int mcam_get_native(void) {
  return g_hooked ? g_native : -1;
}
void mcam_update(u8* m, u64 cam) {
  g_hooked = 1;
  if(!g_native || !cam) return;
  float lo = getf(m, cam + LIMITS_AT), hi = getf(m, cam + LIMITS_AT + 4), pitch = getf(m, cam + PITCH_AT),
        yaw = getf(m, cam + YAW_AT);
  u32 state;
  memcpy(&state, m + cam + STATE_AT, 4);
  if(!(isfinite(lo) && isfinite(hi) && lo < hi && lo >= -90.0f && hi <= 90.0f && isfinite(pitch) && isfinite(yaw) &&
       fabsf(yaw) <= 360.0f))
    return; /* not the camera this build was found with */
  if(state != 3 && state != 4) {
    g_hook_ns = 0;
    t_ok = 0;
    return;
  } /* the game's camera: the mouse is the stick at once */
  u64 now = plat_ns(), last = g_hook_ns;
  g_hook_ns = now;
  if(now - g_take_ns >= LIVE_NS) {
    t_ok = 0;
    return;
  } /* the mouse is not captured (F2, focus lost): the game's camera */
  if(!last || now - last >= LIVE_NS) t_ok = 0;
  if(!g_free) {
    t_ok = 0;
    __atomic_store_n(&g_pdx, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&g_pdy, 0, __ATOMIC_RELAXED);
    return;
  }
  if(t_ok && own_cam == cam && (fabsf(wrap180(yaw - w_yaw)) > JUMP_YAW || fabsf(pitch - w_pitch) > JUMP_PITCH)) t_ok = 0;
  if(!t_ok || own_cam != cam || g_held) {
    if(own_cam != cam && cams++ < 4) LOG("mouse camera: the player camera at %llx turns with the mouse\n", (unsigned long long)cam);
    own_cam = cam;
    t_yaw = yaw;
    t_pitch = pitch;
    t_ok = 1;
  }
  int dx = __atomic_exchange_n(&g_pdx, 0, __ATOMIC_RELAXED), dy = __atomic_exchange_n(&g_pdy, 0, __ATOMIC_RELAXED);
  if(dx || dy) {
    double k = DEG_PER_COUNT * g_sens / 100.0;
    if(g_invert & 1) dx = -dx;
    if(g_invert & 2) dy = -dy;
    t_yaw = wrap180((float)(t_yaw - dx * k));
    t_pitch = (float)(t_pitch + dy * k);
    if(t_pitch < lo) t_pitch = lo;
    if(t_pitch > hi) t_pitch = hi;
    if(applied++ % 4096 == 0)
      LOG("mouse camera: %llu moves; yaw %.1f pitch %.1f\n", (unsigned long long)applied, (double)t_yaw, (double)t_pitch);
  }
  if(!isfinite(t_yaw) || !isfinite(t_pitch)) {
    t_ok = 0;
    return;
  }
  putf(m, cam + YAW_AT, t_yaw);
  putf(m, cam + PITCH_AT, t_pitch);
  w_yaw = t_yaw;
  w_pitch = t_pitch;
}
