/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the GNU Affero General Public License v3.0, see LICENSE.txt and NOTICE.txt.
   Forks and derived works have to keep the credit to SwitchRecomp by MZ Labs and the startup screen. */
/* X11 + GLX 4.3 backend, the linux version of backend_win32.c (wayland desktops run it through XWayland).
   controllers come from SDL2, loaded at run time like XInput on windows. F1 help F3 screenshot F4 fps limit F5
   trace F8 full res screenshot F11/Alt+Enter fullscreen F12 report (runtime/report.c) Esc quit. the Xvfb tests run on this too (screenshots,
   scripted input) */
#include "rt.h"
#include "pad_layout.h"
#include "pad_tune.h"
#include "pad_name.h"
#include "pad_battery.h"
#include "key_map.h"
#include "overlay.h"
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/XKBlib.h>
#include <X11/keysym.h>
#include <GL/glx.h>
#include <dlfcn.h>
#include <time.h>
#include <pthread.h>
#include <unistd.h>
#include <math.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/time.h>

static Display* dpy;
static Window win;
static Atom wm_delete, a_state, a_fs;
static Cursor g_blank;
static volatile int g_ww = 1280, g_wh = 720;
static int g_fullscreen = 0, g_want_fs = 1;
/* display mode (2026-12-06, ini display_mode): 2 fullscreen (the window manager's: the whole screen, its bar hidden), 1 borderless window
   (no title bar, maximized: fills the screen beside the bar), 0 windowed (a normal window). g_fullscreen = (mode 2). The old ini key
   fullscreen=0/1 still decides when display_mode is not set, and is kept in step for older runtimes */
static int g_dmode = -1, g_wmode = 0, g_want_mode = -1;
static Atom a_maxv, a_maxh, a_motif;
static int g_seconds = 0, g_maxframes = -1;
static char g_shot[1024];
static u64 g_start;
static u64 g_press = 0, g_press_at = 0, g_press_len = 300;
static char g_script[8192];
static char g_title[256];
static volatile int g_shot_req;
static u64 keys_held;
/* mouse-look (ini mouse_right_stick=1, as on Windows): a left click in the window captures the pointer (hidden, grabbed, warped back to the
   centre after each move, which XWayland turns into a pointer lock), F2 or leaving the window lets it go. Its movement is the right stick with
   backend_win32.c's scale (mouse_sensitivity, mouse_invert); while captured left = ZR, right = ZL, middle = right stick click */
static int g_mouse_mode, g_mouse_invert, g_mouse_sens = 100, g_mcap, g_mdx, g_mdy;
static u64 g_mouse_time, g_mbtn;
static i32 g_mouse_rx, g_mouse_ry;
#include "mouse_pan.h"
#include "mouse_raw.h"
/* ini mouse_input: raw (default: the mouse's own counts, mouse_raw.h) or pointer (the desktop pointer's movement, the way before
   2026-12-28, also what is used when raw motion is not available) */
static int g_raw_op, g_raw_off;
/* the Joy-Con 2 mouse sensor (svc_hid.c jcms_tick) moves with the captured mouse: its raw counts, else the pointer's movement */
extern volatile int g_jcms_mouse_dx, g_jcms_mouse_dy, g_jcms_mouse_on;
static void jcms_mouse(int dx, int dy) {
  __atomic_fetch_add(&g_jcms_mouse_dx, dx, __ATOMIC_RELAXED);
  __atomic_fetch_add(&g_jcms_mouse_dy, dy, __ATOMIC_RELAXED);
}
/* The pointer way counted 8.5 (slow) to 17 (fast) times the mouse's own counts on the PC it was tuned on (2026-12-28, Splatoon's log:
   desktop acceleration, a 2x screen scale and the out-of-date centre). Panning, the speed scheme and the native camera were tuned on
   those counts, so raw counts are multiplied for them; the even mode is tuned on raw counts, so the pointer's are divided for it. */
#define MOUSE_POINTER_PER_RAW 12
static double g_raw_x, g_raw_y;
/* what both ways counted while the mouse was captured, a line every 5 s of use (the first 60): |raw| and |pointer| sums, events */
static struct { double raw, ptr; int raw_n, ptr_n, peak, lines; u64 since; } g_mstat;
static void mouse_stat(u64 now, int counts_this_poll) {
  if(counts_this_poll > g_mstat.peak) g_mstat.peak = counts_this_poll;
  if(!g_mstat.since) g_mstat.since = now;
  if(now - g_mstat.since < 5000000000ull) return;
  if((g_mstat.raw_n || g_mstat.ptr_n) && g_mstat.lines < 60) {
    g_mstat.lines++;
    LOG("mouse: 5 s: raw %.0f counts in %d events, pointer %.0f in %d events (pointer / raw %.2f), most in one poll %d, using %s\n", g_mstat.raw,
        g_mstat.raw_n, g_mstat.ptr, g_mstat.ptr_n, g_mstat.raw > 0 ? g_mstat.ptr / g_mstat.raw : 0.0, g_mstat.peak,
        g_raw_op && !g_raw_off ? "raw" : "pointer");
  }
  g_mstat.raw = g_mstat.ptr = 0;
  g_mstat.raw_n = g_mstat.ptr_n = g_mstat.peak = 0;
  g_mstat.since = now;
}
#include "splash_img.h"   /* the SwitchRECOMP startup screen: startup_screen() */
static int g_mouse_speed, g_mouse_even = 1;
/* ini mouse_stick: even (the default, mouse_pan.h), classic (panning, the default until 2026-12-28) or speed (the old scheme below).
   "pan" was what every ini said as the written default, not a choice: it reads as even */
static MousePan g_mpan;
extern int g_opt_fps;
extern void swr_focus_changed(int focused); /* svc_core.c (b22) */
/* vibration: the HID service's two motor amplitudes (0..1), sent to the controller by the pad thread (SDL_GameControllerRumble) */
/* g_rum_pk_*: the strongest value since the pad thread last looked, so a pulse of one 5 ms step between two looks is not lost */
/* b25: one set per player (seat) */
static volatile float g_rum_low[SWR_PLAYERS], g_rum_high[SWR_PLAYERS], g_rum_pk_low[SWR_PLAYERS], g_rum_pk_high[SWR_PLAYERS];
void backend_vibration_set_player(int p, float low, float high) {
  if(p < 0 || p >= SWR_PLAYERS) return;
  low = low < 0 ? 0 : low > 1 ? 1 : low;
  high = high < 0 ? 0 : high > 1 ? 1 : high;
  g_rum_low[p] = low;
  g_rum_high[p] = high;
  if(low > g_rum_pk_low[p]) g_rum_pk_low[p] = low;
  if(high > g_rum_pk_high[p]) g_rum_pk_high[p] = high;
}
void backend_vibration_set(float low, float high) {
  backend_vibration_set_player(0, low, high);
}
void backend_haptic_set(int p, const float v[2][4]); /* joy2_seat.h: HD rumble */
void backend_vibration_stop(void) {
  for(int p = 0; p < SWR_PLAYERS; p++) g_rum_low[p] = g_rum_high[p] = g_rum_pk_low[p] = g_rum_pk_high[p] = 0;
  static const float none[2][4];
  for(int p = 0; p < SWR_PLAYERS; p++) backend_haptic_set(p, none);
}
/* HD rumble -> a pad's rumble motors (dkb-pc-recomp's rumble_motor): HD rumble is felt at low amplitudes an ordinary motor hardly turns at,
   so the amplitude goes through a curve and a strength, and every pulse is held at least rumble_min_ms so the motor spins up at all.
   Splatoon Raiders: a dive is ~0.11 on the low band (felt), a shot ~0.05 on the high band (not felt at 130 %), and walking keeps the low
   band at ~0.06, so the high band (the small motor) gets its own, stronger gain. Live switches (swrctl set NAME VALUE, else NXRT_VK_NAME):
   rumble_strength (percent, low band, default 130; 0 = no rumble), rumble_high (percent, high band, default 300), rumble_curve (exponent
   x100, default 60), rumble_min_ms (default 50) */
extern int vkc_int(const char* name, int def);
static u16 rum_motor(float a, int high) {
  int st = vkc_int("rumble_strength", 130), hi = vkc_int("rumble_high", 300), cv = vkc_int("rumble_curve", 60);
  float curve = cv < 20 ? 0.2f : cv > 150 ? 1.5f : cv / 100.f, strength = (high ? (st > 0 ? hi : 0) : st) / 100.f;
  {
    static int said;
    if(!said++)
      LOG("controllers: rumble strength %d%% (high band %d%%), curve %.2f (swrctl set rumble_strength / rumble_high / rumble_curve / rumble_min_ms)\n",
          st, hi, curve);
  }
  if(!(a > 0) || !(strength > 0)) return 0;
  float v = powf(a > 1 ? 1 : a, curve) * strength * 65535.f + 0.5f;
  return v >= 65535.f ? 65535 : (u16)v;
}
void hid_vibration_flush(void) {}
void backend_controller_shutdown(void) {}

/* button_layout / button_map (pad_layout.h), same as backend_win32.c: SDL reports by position, this maps to the guest */
static PadMap g_padmap = {{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15}, PAD_SWITCH, 0};
static char g_pad_layout[32] = "switch", g_pad_buttons[512], g_pad_desc[400];
static volatile int g_pad_dirty = 1;
/* keyboard bindings (key_map.h), set by backend_ini, rebuilt in key_map_update */
static KeyMap g_keymap;
static char g_key_map[2048];
static volatile int g_key_dirty = 1;
/* the INI only stores the strings; the table is rebuilt on the input thread (video_init, then video_poll), so a live
   reload that changes both keys logs once, after both, and the poll never reads a half-written table */
static void pad_layout_update(void) {
  if(!__atomic_exchange_n(&g_pad_dirty, 0, __ATOMIC_ACQ_REL)) return;
  char err[160], d[400];
  PadMap m;
  int bad = pad_map_build(&m, g_pad_layout, g_pad_buttons, err, sizeof err);
  g_padmap = m;
  if(bad) LOG("controllers: %s; %d setting(s) ignored\n", err, bad);
  pad_map_describe(&m, d, sizeof d);
  if(strcmp(d, g_pad_desc)) {
    strcpy(g_pad_desc, d);
    LOG("controllers: button layout %s\n", d);
  }
}

static void seats_from_ini(const char* v);
static void tune_from_ini(const char* v);
void backend_players_max_set(int n);
void backend_keyboard_player_set(int p);
void backend_ini(const char* k, const char* v) {
  if(!strcmp(k, "fullscreen"))
    g_want_fs = atoi(v);
  else if(!strcmp(k, "display_mode"))
    g_want_mode = !strcmp(v, "fullscreen") ? 2 : !strcmp(v, "borderless") ? 1 : !strcmp(v, "windowed") ? 0 : -1;
  else if(!strcmp(k, "mouse_right_stick"))
    g_mouse_mode = atoi(v) != 0;
  else if(!strcmp(k, "mouse_sensitivity")) {
    double n = atof(v);
    if(!(n > 0)) n = 1;
    if(n < .1) n = .1;
    if(n > 5) n = 5;
    g_mouse_sens = (int)(n * 100 + .5);
  } else if(!strcmp(k, "mouse_invert"))
    g_mouse_invert = atoi(v) & 3;
  else if(!strcmp(k, "mouse_input"))
    g_raw_off = !strcmp(v, "pointer");
  else if(!strcmp(k, "mouse_stick"))
    g_mouse_speed = !strcmp(v, "speed"), g_mouse_even = !g_mouse_speed && strcmp(v, "classic") != 0;
  else if(!strcmp(k, "mouse_camera")) {
    extern void mcam_set_native(int);
    mcam_set_native(!strcmp(v, "native"));
  } else if(!strcmp(k, "seconds"))
    g_seconds = atoi(v);
  else if(!strcmp(k, "frames"))
    g_maxframes = atoi(v);
  else if(!strcmp(k, "shot"))
    strncpy(g_shot, v, 1023);
  else if(!strcmp(k, "press"))
    g_press = strtoull(v, NULL, 16);
  else if(!strcmp(k, "press_at"))
    g_press_at = strtoull(v, NULL, 10);
  else if(!strcmp(k, "press_len"))
    g_press_len = strtoull(v, NULL, 10);
  else if(!strcmp(k, "script"))
    strncpy(g_script, v, 8191);
  else if(!strcmp(k, "players"))
    seats_from_ini(v);
  else if(!strcmp(k, "pad_tuning"))
    tune_from_ini(v);
  else if(!strcmp(k, "max_players"))
    backend_players_max_set(atoi(v));
  else if(!strcmp(k, "keyboard_player"))
    backend_keyboard_player_set(atoi(v));
  else if(!strcmp(k, "button_layout")) {
    snprintf(g_pad_layout, sizeof g_pad_layout, "%s", v);
    __atomic_store_n(&g_pad_dirty, 1, __ATOMIC_RELEASE);
  } else if(!strcmp(k, "button_map")) {
    snprintf(g_pad_buttons, sizeof g_pad_buttons, "%s", v);
    __atomic_store_n(&g_pad_dirty, 1, __ATOMIC_RELEASE);
  } else if(!strcmp(k, "key_map")) {
    snprintf(g_key_map, sizeof g_key_map, "%s", v);
    __atomic_store_n(&g_key_dirty, 1, __ATOMIC_RELEASE);
  } else if(!strcmp(
                k, "renderer")) { /* opengl (default), vulkan (the NVN layer, runtime/nvn) or eden (edenvk.h); as backend_win32.c */
    {
      static int set_nvn;
      int nv = !strcmp(v, "vulkan");
#ifdef SWR_HAVE_NVN
      if(nv && !getenv("SWR_GPU")) {
        setenv("SWR_GPU", "nvn", 1);
        if(!getenv("NXRT_GFX")) setenv("NXRT_GFX", "vulkan", 1);
        set_nvn = 1;
      } else if(!nv && set_nvn) {
        unsetenv("SWR_GPU");
        set_nvn = 0;
      }
#else
      if(nv) v = "eden";   /* built without the NVN layer: Eden's renderer */
#endif
    }
    extern int g_edenvk_want;
    g_edenvk_want = !strcmp(v, "eden");
  }
}

/* renderer=vulkan: what the Vulkan surface is made from (1 = Xlib) */
int backend_vk_window(void** display, void** surface, int* w, int* h) {
  /* its own connection: the Vulkan driver's WSI and GLX on one Display from two threads ended in "XIO: fatal IO error 11" */
  static Display* vdpy;
  if(!vdpy) vdpy = XOpenDisplay(NULL);
  if(!vdpy) return 0;
  *display = vdpy;
  *surface = (void*)(uintptr_t)win;
  *w = g_ww;
  *h = g_wh;
  return 1;
}

int video_has_gl(void) {
  return 1;
}

/* ---------------------------------------------------------------- SDL2 game controllers, loaded dynamically */
typedef void SDLGC;
typedef struct {
  u8 d[16];
} SDLGUID;
static struct {
  int (*Init)(u32);
  int (*SetHint)(const char*, const char*);
  int (*NumJoysticks)(void);
  int (*IsGameController)(int);
  SDLGC* (*Open)(int);
  int (*Attached)(SDLGC*);
  void (*Close)(SDLGC*);
  void (*Update)(void);
  u8 (*Button)(SDLGC*, int);
  i16 (*Axis)(SDLGC*, int);
  const char* (*Name)(SDLGC*);
  /* optional (SDL 2.0.9 / 2.0.14+): rumble and motion sensors */
  void (*PumpEvents)(void);
  int (*Rumble)(SDLGC*, u16, u16, u32);
  int (*HasSensor)(SDLGC*, int);
  int (*SetSensorEnabled)(SDLGC*, int, int);
  int (*GetSensorData)(SDLGC*, int, float*, int);
  /* optional (b25, several controllers): SDL 2.0.6 / 2.0.12 / 2.0.14 */
  int (*DeviceInstance)(int);
  SDLGUID (*DeviceGUID)(int);
  const char* (*Serial)(SDLGC*);
  void (*SetPlayerIndex)(SDLGC*, int);
  /* optional (SDL 2.24): the device path, for the controller's own name (pad_name.h) */
  const char* (*Path)(SDLGC*);
  /* optional (SDL 2.0.12): the controller's type, for the live test's drawing (backend_tune_kind) */
  int (*GetType)(SDLGC*);
  /* optional (b33): every motion reading, each with its sensor time (SDL_CONTROLLERSENSORUPDATE, timestamp_us: SDL 2.26) */
  int (*PeepEvents)(void*, int, int, u32, u32);
  /* optional (b39): a hint that wins over the environment (SDL_HINT_OVERRIDE = 2), for Joy-Cons in pairs or one per player */
  int (*SetHintPri)(const char*, const char*, int);
} sdl;

static void sdl_load(void) {
  void* h = dlopen("libSDL2-2.0.so.0", RTLD_NOW | RTLD_LOCAL);
  if(!h) h = dlopen("libSDL2.so", RTLD_NOW | RTLD_LOCAL);
  if(!h) {
    LOG("controllers: SDL2 not found (install libsdl2), keyboard only\n");
    return;
  }
  void** f[] = {(void**)&sdl.Init,   (void**)&sdl.SetHint,  (void**)&sdl.NumJoysticks, (void**)&sdl.IsGameController,
                (void**)&sdl.Open,   (void**)&sdl.Attached, (void**)&sdl.Close,        (void**)&sdl.Update,
                (void**)&sdl.Button, (void**)&sdl.Axis,     (void**)&sdl.Name};
  const char* n[] = {"SDL_Init",
                     "SDL_SetHint",
                     "SDL_NumJoysticks",
                     "SDL_IsGameController",
                     "SDL_GameControllerOpen",
                     "SDL_GameControllerGetAttached",
                     "SDL_GameControllerClose",
                     "SDL_GameControllerUpdate",
                     "SDL_GameControllerGetButton",
                     "SDL_GameControllerGetAxis",
                     "SDL_GameControllerName"};
  for(int i = 0; i < 11; i++) {
    *f[i] = dlsym(h, n[i]);
    if(!*f[i]) {
      memset(&sdl, 0, sizeof sdl);
      return;
    }
  }
  *(void**)&sdl.PumpEvents = dlsym(h, "SDL_PumpEvents");
  *(void**)&sdl.Rumble = dlsym(h, "SDL_GameControllerRumble");
  *(void**)&sdl.HasSensor = dlsym(h, "SDL_GameControllerHasSensor");
  *(void**)&sdl.SetSensorEnabled = dlsym(h, "SDL_GameControllerSetSensorEnabled");
  *(void**)&sdl.GetSensorData = dlsym(h, "SDL_GameControllerGetSensorData");
  *(void**)&sdl.DeviceInstance = dlsym(h, "SDL_JoystickGetDeviceInstanceID");
  *(void**)&sdl.DeviceGUID = dlsym(h, "SDL_JoystickGetDeviceGUID");
  *(void**)&sdl.Serial = dlsym(h, "SDL_GameControllerGetSerial");
  *(void**)&sdl.SetPlayerIndex = dlsym(h, "SDL_GameControllerSetPlayerIndex");
  *(void**)&sdl.Path = dlsym(h, "SDL_GameControllerPath");
  *(void**)&sdl.GetType = dlsym(h, "SDL_GameControllerGetType");
  *(void**)&sdl.PeepEvents = dlsym(h, "SDL_PeepEvents");
  *(void**)&sdl.SetHintPri = dlsym(h, "SDL_SetHintWithPriority");
  /* buttons by position like on windows, also for nintendo controllers that SDL would map by label */
  sdl.SetHint("SDL_GAMECONTROLLER_USE_BUTTON_LABELS", "0");
  sdl.SetHint("SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS", "1");
  if(sdl.Init(0x2000 /* SDL_INIT_GAMECONTROLLER */)) {
    memset(&sdl, 0, sizeof sdl);
    return;
  }
}

/* (the stick dead zone moved to pad_tune.h pt_stick, b24: untuned it is the same per-axis 7000) */

/* The controller lives on a thread of its own: SDL's start (it enumerates USB through libusb and the kernel) took 38 s once on this
   laptop with an 8BitDo receiver plugged in, and the game's window, audio and first frame waited for it. The thread opens the first game
   controller (again after a disconnect, looking once a second), reads it every 2 ms into a snapshot the input poll copies, drives the
   rumble from the HID service's motor values and reads the gyro and accelerometer for the game's six-axis sensor (svc_hid.c). The
   motion is in the Switch's axes and units: acceleration in G, angular velocity in turns a second (the SDL -> Switch axis swap of
   yuzu's SDL driver). SWR_MOTION=0: no motion (the sensor reads a controller at rest, as before) */
static pthread_mutex_t g_padlk = PTHREAD_MUTEX_INITIALIZER;
/* b25 local multiplayer (2026-12-10): up to SWR_PLAYERS controllers, each in a seat (seat = player - 1). A controller that connects takes
   the seat it had last time (ini players=, by SDL GUID + serial) if that seat is free, else the first free seat nobody else had, else the
   first free one. ini max_players (1..4, default 4; 1 = one controller, as before) and keyboard_player (0 = off, 1..4, default 1: the
   keyboard and mouse play as that player, together with that seat's controller). The pause menu's Players page moves a controller to
   another seat (the two swap): backend_player_claim. Seat 0 is player 1 (g_pad, as before); seats 1..3 fill g_padx (svc_hid.c) */
typedef struct {
  int on;
  u64 pb;
  i32 ax[6];
  int motion;
  float acc[3], gyro[3], rot[3];
  u64 rot_ns;
  PadTune tune; /* b24: its controller's tuning (the sticks are tuned in pad_poll_seat) */
  u32 xb;       /* the extra buttons held (SDL numbers as bits: 5 Home / Guide, 15 Capture / Share), for the live test */
} PadSnap;
static PadSnap g_padsnap[SWR_PLAYERS];
/* b33: one sensor's samples for the game's Npad IMU (svc_hid.c hid_imu_sample): the readings of one sensor time joined, and the gyro's
   own rest offset learnt while the controller lies still (imu_rest.h) */
#include "imu_rest.h"
typedef struct {
  float acc[3], gyro[3];
  u64 acc_t, gyro_t, sent_t; /* sensor times, us */
  u64 seen_ns;               /* b53: when its last reading came (plat_ns) */
  ImuRest rest;
} ImuSide;
typedef struct {
  SDLGC* gc;
  int inst;          /* SDL instance id */
  char id[72];       /* GUID (hex) + serial: what seats are remembered by */
  u64 on_ns, gyro_last, rt, hold_until;
  int used, motion; /* used: played with since it connected (b22: only then does losing it pause the game) */
  float rl, rh, hl, hh;
  u32 xheld, xseen; /* the extra buttons (Guide, Capture, paddles) */
  int combo_held;   /* Plus + Minus were both down at the last read (the pause menu pair) */
  char addr[40];    /* its Bluetooth address ("a,b": a Joy-Con pair's two), "" on a cable or not known yet: whose battery to read */
  u64 batt_ns;      /* when its battery was last read (0: read it now) */
  PadTune tune;     /* b24: this controller's tuning, looked up again when the table changes (tune_ver) */
  int tune_ver;
  int halves;       /* b33: a Joy-Con pair whose halves SDL reads apart (ACCEL_L / GYRO_L / ACCEL_R / GYRO_R) */
  /* b53: the motion watch (imu_watch): lost = which sides went silent (bit 0 left, 1 right, 2 the whole), since when, the tries so far
     and when the next one is due; read_fail = SDL refused the last sensor read (seat_read) */
  int lost, heal_n, read_fail, stall_done;
  u64 lost_ns, heal_at;
  /* the motion's pulse (imu_watch, once a minute into the log): readings SDL gave and samples handed to the game since the last line */
  u32 beat_ev, beat_sent;
  u64 beat_ns;
  ImuSide imu[3];   /* b33: the motion samples being put together: [0] left half, [1] right half, [2] the whole controller */
} Seat;
static Seat g_seat[SWR_PLAYERS];                  /* the pad thread's */
/* b33: a motion sample is put together from SDL's accelerometer and gyro readings of the same sensor time (they come as two events) */
static void imu_side_feed(int s, int side, ImuSide* m, int gyro, const float* d, u64 t_us);
static int j2_is(void* g); /* joy2_seat.h */
static char g_seat_id[SWR_PLAYERS][72];           /* remembered (ini players=), under g_padlk */
static char g_seat_name[SWR_PLAYERS][64];         /* the controller in each seat, "" = none, under g_padlk (the menu reads it) */
static char g_seat_kind[SWR_PLAYERS];              /* its type for the live test's drawing (backend_tune_kind), under g_padlk */
/* the battery of the controller in each seat (pad_battery.h: the kernel's reading for its Bluetooth address), read by the pad thread
   when it connects and every 20 s; g_seat_batt_on: one is known. Under g_padlk (the menu and the low-battery note read them) */
static PadBattery g_seat_batt[SWR_PLAYERS];
static int g_seat_batt_on[SWR_PLAYERS];
static volatile int g_max_players = SWR_PLAYERS, g_kb_player = 1;
static volatile int g_claim;                      /* the menu waits for a button: seat + 1 */
static volatile int g_seats_dirty;                /* players= changed: the main thread writes the ini */
static int kb_player_now(void);
static int g_test_players;                        /* SWR_TEST_PLAYERS=N: players 2..N connected with no controller (tests) */
/* b39 (2026-12-12): Joy-Cons in pairs or one per player, switched while the game runs (the Players page's Joy-Cons row, and the
   controller applet's prompt). SDL forms its Joy-Con controllers again when SDL_JOYSTICK_HIDAPI_COMBINE_JOY_CONS changes (tried on this
   PC with sdl2-compat 2.32 / SDL 3.4: the two halves become one "Joy-Con (L/R)" within a second, and part again; parting, the halves come
   back in either order, up to ~1.5 s apart). Game Shelf sets the variable in the environment, and SDL keeps an environment value over a
   plain SDL_SetHint (tried: nothing happened), so the change is made at override priority. For REGROUP_NS after it the Joy-Cons SDL takes
   away are no disconnect (no pause) and the ones it brings take the seats the old ones had: a pair the lowest of its halves' seats; when
   a pair parts, its left Joy-Con the pair's seat and the right one the next free seat. The choice lasts this run: the next start follows
   Game Shelf's Separate / Combine again */
#define REGROUP_NS 6000000000ull
static volatile int g_joy_paired = -1;            /* what SDL was told: 1 pairs, 0 one per player (-1: the pad thread has not started) */
static volatile int g_joy_want = -1;              /* the menu's choice (any thread), made by the pad thread */
static volatile u64 g_regroup_until;              /* the pad thread's; read by backend_joycons_get */
static int g_regroup_seat[SWR_PLAYERS], g_regroup_n; /* the seats the regrouped Joy-Cons take, lowest first (pad thread) */
static volatile int g_regroup_expect;             /* the Joy-Con controllers SDL should bring: pairs (min of lefts and rights), or 2 a pair */
static int joy_kind(char k) {
  return k == 'L' || k == 'R' || k == 'J';
}
/* b24 controller tuning (pad_tune.h): ini pad_tuning=, by controller id; under g_padlk. g_tune_ver changes with the table, so each seat
   looks its controller up again; g_tune_dirty: the menu changed it, the main thread writes the ini. g_rum_test: a short test rumble
   (the menu's Rumble row) until this time (ns) */
static PadTune g_tune_tab[PT_MAX];
static int g_tune_n;
static volatile int g_tune_ver = 1, g_tune_dirty;
static volatile u64 g_rum_test[SWR_PLAYERS];
static void tune_from_ini(const char* v) {
  pthread_mutex_lock(&g_padlk);
  g_tune_n = pt_parse(v, g_tune_tab, PT_MAX);
  g_tune_ver++;
  pthread_mutex_unlock(&g_padlk);
  if(g_tune_n) LOG("controllers: tuning for %d controller(s)\n", g_tune_n);
}

static void seats_from_ini(const char* v) { /* players=ID|ID|ID|ID */
  pthread_mutex_lock(&g_padlk);
  memset(g_seat_id, 0, sizeof g_seat_id);
  for(int s = 0; s < SWR_PLAYERS && v && *v; s++) {
    const char* e = strchr(v, '|');
    size_t n = e ? (size_t)(e - v) : strlen(v);
    if(n >= sizeof g_seat_id[s]) n = sizeof g_seat_id[s] - 1;
    memcpy(g_seat_id[s], v, n);
    v = e ? e + 1 : NULL;
  }
  pthread_mutex_unlock(&g_padlk);
}
static void seat_close(int s, const char* why) {
  Seat* t = &g_seat[s];
  if(!t->gc) return;
  sdl.Close(t->gc);
  /* b22: a controller in use, connected for 10 s or more, is gone: the overlay pauses if it stays gone (3 s). The 10 s leave out a
     receiver that re-enumerates just after it is opened (8BitDo, below); an unused pad (someone on the keyboard) pauses nothing */
  if(!strcmp(why, "disconnected") && t->used && plat_ns() - t->on_ns >= 10000000000ull) ovl_controller(0);
  memset(t, 0, sizeof *t);
  pthread_mutex_lock(&g_padlk);
  memset(&g_padsnap[s], 0, sizeof g_padsnap[s]);
  g_seat_name[s][0] = 0;
  g_seat_kind[s] = 0;
  g_seat_batt_on[s] = 0;
  pthread_mutex_unlock(&g_padlk);
  LOG("controllers: player %d %s\n", s + 1, why);
}
static void seat_led(int s) {
  if(g_seat[s].gc && sdl.SetPlayerIndex) sdl.SetPlayerIndex(g_seat[s].gc, s);
}
/* a newly opened controller: its seat (see above), or -1 when every seat up to max_players is taken */
static int seat_pick(const char* id) {
  int mx = g_max_players, pick = -1;
  pthread_mutex_lock(&g_padlk);
  for(int s = 0; s < mx && pick < 0; s++)
    if(!g_seat[s].gc && id[0] && !strcmp(g_seat_id[s], id)) pick = s;
  for(int s = 0; s < mx && pick < 0; s++)
    if(!g_seat[s].gc && !g_seat_id[s][0]) pick = s;
  if(pick < 0) { /* every free seat belongs to someone: the first one whose controller is not here */
    for(int s = 0; s < mx && pick < 0; s++)
      if(!g_seat[s].gc) pick = s;
  }
  if(pick >= 0 && id[0] && strcmp(g_seat_id[pick], id)) {
    for(int s = 0; s < SWR_PLAYERS; s++)
      if(!strcmp(g_seat_id[s], id)) g_seat_id[s][0] = 0; /* one seat per controller */
    snprintf(g_seat_id[pick], sizeof g_seat_id[pick], "%s", id);
    g_seats_dirty = 1;
  }
  pthread_mutex_unlock(&g_padlk);
  return pick;
}
/* b39: a regrouped Joy-Con's seat (pad thread): kind 'J' or 'L' the seats the old Joy-Cons had, lowest first; 'R' (or an 'L' with
   those taken) the first free seat from the lowest of them up that is not one of them, else any free one of them. -1: no regroup now */
static int regroup_pick(char kind) {
  if(!joy_kind(kind) || plat_ns() >= g_regroup_until) return -1;
  int mx = g_max_players, base = g_regroup_n ? g_regroup_seat[0] : 0;
  if(kind != 'R')
    for(int i = 0; i < g_regroup_n; i++)
      if(g_regroup_seat[i] < mx && !g_seat[g_regroup_seat[i]].gc) return g_regroup_seat[i];
  for(int k = 0; k < mx; k++) {
    int s = (base + k) % mx, mine = 0;
    for(int i = 0; i < g_regroup_n; i++) mine |= g_regroup_seat[i] == s;
    if(!g_seat[s].gc && !mine) return s;
  }
  for(int i = 0; i < g_regroup_n; i++)
    if(g_regroup_seat[i] < mx && !g_seat[g_regroup_seat[i]].gc) return g_regroup_seat[i];
  return -1;
}
static void seat_remember(int s, const char* id) { /* seat s is this controller's from now on (ini players=) */
  if(!id[0]) return;
  pthread_mutex_lock(&g_padlk);
  if(strcmp(g_seat_id[s], id)) {
    for(int i = 0; i < SWR_PLAYERS; i++)
      if(!strcmp(g_seat_id[i], id)) g_seat_id[i][0] = 0; /* one seat per controller */
    snprintf(g_seat_id[s], sizeof g_seat_id[s], "%s", id);
    g_seats_dirty = 1;
  }
  pthread_mutex_unlock(&g_padlk);
}
static void seat_swap(int a, int b) { /* the Players page: the controller in seat a and the one in seat b change places */
  Seat t = g_seat[a];
  g_seat[a] = g_seat[b];
  g_seat[b] = t;
  pthread_mutex_lock(&g_padlk);
  PadSnap q = g_padsnap[a];
  g_padsnap[a] = g_padsnap[b];
  g_padsnap[b] = q;
  char n[64], i[72];
  memcpy(n, g_seat_name[a], sizeof n);
  memcpy(g_seat_name[a], g_seat_name[b], sizeof n);
  memcpy(g_seat_name[b], n, sizeof n);
  char k = g_seat_kind[a];
  g_seat_kind[a] = g_seat_kind[b];
  g_seat_kind[b] = k;
  PadBattery pbt = g_seat_batt[a];
  g_seat_batt[a] = g_seat_batt[b];
  g_seat_batt[b] = pbt;
  int pbo = g_seat_batt_on[a];
  g_seat_batt_on[a] = g_seat_batt_on[b];
  g_seat_batt_on[b] = pbo;
  memcpy(i, g_seat_id[a], sizeof i);
  memcpy(g_seat_id[a], g_seat_id[b], sizeof i);
  memcpy(g_seat_id[b], i, sizeof i);
  g_seats_dirty = 1;
  pthread_mutex_unlock(&g_padlk);
  seat_led(a);
  seat_led(b);
  LOG("controllers: players %d and %d swapped\n", a + 1, b + 1);
}
static void dev_id(int idx, SDLGC* gc, char* out, size_t n) {
  out[0] = 0;
  if(!sdl.DeviceGUID) return;
  SDLGUID g = sdl.DeviceGUID(idx);
  size_t k = 0;
  for(int i = 0; i < 16 && k + 3 < n; i++) k += (size_t)snprintf(out + k, n - k, "%02x", g.d[i]);
  const char* ser = sdl.Serial ? sdl.Serial(gc) : NULL;
  if(ser && *ser && k + 2 < n) snprintf(out + k, n - k, "-%.24s", ser);
  /* every byte but letters, digits, '.', ':' and '-' is '_': what players= keeps (the shelf checks it), byte for byte as Game Shelf's
     Controls::deviceId (review 2026-12-10) */
  for(char* c = out; *c; c++)
    if(!((*c >= '0' && *c <= '9') || (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || *c == '.' || *c == ':' || *c == '-'))
      *c = '_';
}
/* the seat's controller's battery, from the kernel (pad thread: at connect, then every 20 s). Its Bluetooth address is looked for
   until found: SDL's serial or device path, and for SDL's combined Joy-Con pair the two Joy-Cons the kernel has (the second half's HID
   device can appear a moment after the pair does). A controller on a cable has no address and shows no battery */
static void seat_battery(int s) {
  Seat* t = &g_seat[s];
  t->batt_ns = plat_ns() | 1;
  if(j2_is(t->gc)) return; /* a Switch 2 Joy-Con: the kernel does not know it (joy2_seat.h: no battery yet) */
  if(!t->addr[0]) {
    char one[18];
    pthread_mutex_lock(&g_padlk);
    char kind = g_seat_kind[s];
    pthread_mutex_unlock(&g_padlk);
    if(pad_bt_address("/sys", sdl.Path ? sdl.Path(t->gc) : NULL, sdl.Serial ? sdl.Serial(t->gc) : NULL, one))
      snprintf(t->addr, sizeof t->addr, "%s", one);
    else if(kind == 'J')
      pad_joycon_pair_addresses("/sys", t->addr, sizeof t->addr);
    if(t->addr[0]) LOG("controllers: player %d is on Bluetooth (%s)\n", s + 1, t->addr);
  }
  PadBattery b = {-1, 0, 0, 0};
  int on = t->addr[0] && pad_battery("/sys", t->addr, &b);
  pthread_mutex_lock(&g_padlk);
  int was_on = g_seat_batt_on[s], was = g_seat_batt[s].percent, was_low = g_seat_batt[s].low;
  g_seat_batt[s] = b;
  g_seat_batt_on[s] = on;
  pthread_mutex_unlock(&g_padlk);
  if(on && (!was_on || was != b.percent || was_low != b.low))
    LOG("controllers: player %d battery %d%%%s%s%s\n", s + 1, b.percent, b.coarse ? " (a step, not a measurement)" : "",
        b.charging ? ", charging" : "", b.low ? ", low" : "");
}
/* a newly opened controller into seat s */
static void seat_take(int s, SDLGC* gc, int inst, const char* id, int want_motion) {
  Seat* t = &g_seat[s];
  memset(t, 0, sizeof *t);
  t->gc = gc;
  t->inst = inst;
  snprintf(t->id, sizeof t->id, "%s", id);
  t->rl = t->rh = -1;
  t->tune_ver = -1; /* b24: its tuning is looked up at the first read */
  pt_default(&t->tune, id);
  t->on_ns = plat_ns();
  t->motion = want_motion && sdl.HasSensor && sdl.SetSensorEnabled && sdl.GetSensorData && sdl.HasSensor(gc, 1) &&
              sdl.HasSensor(gc, 2) && !sdl.SetSensorEnabled(gc, 1, 1) && !sdl.SetSensorEnabled(gc, 2, 1);
  /* b33: a Joy-Con pair's halves apart (SDL 2.26: 3/4 ACCEL_L / GYRO_L, 5/6 ACCEL_R / GYRO_R), for the game's Npad IMU: in a pair the
     game reads each Joy-Con's own motion (two-handed sports). SDL's ACCEL / GYRO of a pair are its right half's */
  t->halves = t->motion && sdl.PeepEvents && sdl.HasSensor(gc, 3) && sdl.HasSensor(gc, 4) && sdl.HasSensor(gc, 5) && sdl.HasSensor(gc, 6) &&
              !sdl.SetSensorEnabled(gc, 3, 1) && !sdl.SetSensorEnabled(gc, 4, 1) && !sdl.SetSensorEnabled(gc, 5, 1) &&
              !sdl.SetSensorEnabled(gc, 6, 1);
  char nm[64];
  pad_own_name("/sys", sdl.Path ? sdl.Path(gc) : NULL, sdl.Name(gc) ? sdl.Name(gc) : "Controller", nm, sizeof nm);
  /* SDL_GameControllerType: 1/2 Xbox 360/One, 3/4/7 PlayStation 3/4/5, 5 Switch Pro, 11/12/13 Joy-Con left/right/pair (SDL 2.24) */
  int ty = sdl.GetType ? sdl.GetType(gc) : 0;
  char kind = ty == 1 || ty == 2 ? 'x' : ty == 3 || ty == 4 || ty == 7 ? 's' : ty == 5 ? 'p' : ty == 11 ? 'L' : ty == 12 ? 'R' : ty == 13 ? 'J' : 'g';
  /* a Joy-Con's name ends in which console it is from, S1 or S2 (2026-12-30: both kinds can sit at one game; joy2_seat.h) */
  if(joy_kind(kind) && strlen(nm) + 4 < sizeof nm) strcat(nm, j2_is(gc) ? " S2" : " S1");
  pthread_mutex_lock(&g_padlk);
  snprintf(g_seat_name[s], sizeof g_seat_name[s], "%s", nm);
  g_seat_kind[s] = kind;
  pthread_mutex_unlock(&g_padlk);
  seat_led(s);
  ovl_controller(1);
  LOG("controllers: player %d: %s (rumble %s, motion %s)\n", s + 1, nm, sdl.Rumble ? "yes" : "no",
      t->halves     ? "gyro + accelerometer, each Joy-Con its own"
      : t->motion   ? "gyro + accelerometer"
      : want_motion ? "none"
                    : "off (SWR_MOTION=0)");
}
static int seat_remembered_free(const char* id) { /* the seat this controller had, if it is free (within max_players), else -1 */
  int mx = g_max_players, r = -1;
  if(!id[0]) return -1;
  pthread_mutex_lock(&g_padlk);
  for(int s = 0; s < mx && r < 0; s++)
    if(!g_seat[s].gc && !strcmp(g_seat_id[s], id)) r = s;
  pthread_mutex_unlock(&g_padlk);
  return r;
}
/* The controllers that appeared since the last look are opened together, then seated: first those whose remembered seat is free (so the
   order SDL lists them in does not matter), then the others (seat_pick). After that Player 1 is never left empty while a controller is
   here: the lowest seated one moves up (a lone controller is Player 1, whatever seat it had in a game for two). Only when controllers
   arrive: one that disconnects mid-game moves nobody (review 2026-12-10) */
static void seat_first_filled(void) { /* Player 1 is never left empty while a controller is here (not while Joy-Cons regroup) */
  if(!g_seat[0].gc)
    for(int s = 1; s < SWR_PLAYERS; s++)
      if(g_seat[s].gc) {
        seat_swap(0, s);
        break;
      }
}
/* b39: the menu chose Joy-Cons in pairs (1) or one per player (0): SDL is told, and the seats its new controllers take are noted (pad thread) */
static void joy_regroup(int paired) {
  int n = 0, nl = 0, nr = 0;
  pthread_mutex_lock(&g_padlk);
  for(int s = 0; s < SWR_PLAYERS; s++) {
    char k = g_seat_kind[s];
    if(g_seat[s].gc && (paired ? k == 'L' || k == 'R' : k == 'J')) g_regroup_seat[n++] = s;
    nl += g_seat[s].gc && k == 'L';
    nr += g_seat[s].gc && k == 'R';
  }
  pthread_mutex_unlock(&g_padlk);
  g_regroup_expect = paired ? (nl < nr ? nl : nr) : 2 * n;
  g_regroup_n = n;
  g_regroup_until = plat_ns() + REGROUP_NS;
  const char* v = paired ? "1" : "0";
  int ok = sdl.SetHintPri ? sdl.SetHintPri("SDL_JOYSTICK_HIDAPI_COMBINE_JOY_CONS", v, 2) : sdl.SetHint("SDL_JOYSTICK_HIDAPI_COMBINE_JOY_CONS", v);
  g_joy_paired = paired;
  LOG("controllers: Joy-Cons %s now (%d controller%s regroup%s; SDL %s)\n", paired ? "in pairs" : "one per player", n, n == 1 ? "" : "s",
      n == 1 ? "s" : "", ok ? "took it" : "refused it");
}
static void seats_scan(int want_motion) {
  int mx = g_max_players, free = 0, nn = 0;
  struct {
    SDLGC* gc;
    int inst;
    char id[72];
    char kind; /* b39: 'L' 'R' 'J' for a Joy-Con (SDL 2.24 types 11 12 13), else 0 */
  } nw[SWR_PLAYERS];
  for(int s = 0; s < mx; s++) free += !g_seat[s].gc;
  for(int i = 0; i < sdl.NumJoysticks() && nn < free; i++) {
    if(!sdl.IsGameController(i)) continue;
    int inst = sdl.DeviceInstance ? sdl.DeviceInstance(i) : -1, open = 0;
    for(int s = 0; s < SWR_PLAYERS; s++)
      if(g_seat[s].gc && (inst < 0 || g_seat[s].inst == inst)) open = 1;
    for(int k = 0; k < nn; k++)
      if(inst < 0 || nw[k].inst == inst) open = 1;
    if(open) continue; /* without instance ids (old SDL) only one controller, as before */
    SDLGC* gc = sdl.Open(i);
    if(!gc) continue;
    nw[nn].gc = gc;
    nw[nn].inst = inst;
    dev_id(i, gc, nw[nn].id, sizeof nw[nn].id);
    {
      int ty = sdl.GetType ? sdl.GetType(gc) : 0;
      nw[nn].kind = ty == 11 ? 'L' : ty == 12 ? 'R' : ty == 13 ? 'J' : 0;
    }
    nn++;
  }
  if(!nn) return;
  for(int k = 0; k < nn; k++) { /* b39: Joy-Cons SDL formed again take the seats of the ones it took away */
    int s = regroup_pick(nw[k].kind);
    if(s < 0) continue;
    seat_remember(s, nw[k].id);
    seat_take(s, nw[k].gc, nw[k].inst, nw[k].id, want_motion);
    nw[k].gc = NULL;
  }
  for(int k = 0; k < nn; k++) {
    if(!nw[k].gc) continue;
    int s = seat_remembered_free(nw[k].id);
    if(s < 0) continue;
    seat_pick(nw[k].id); /* (the same seat: it only keeps the ids straight) */
    seat_take(s, nw[k].gc, nw[k].inst, nw[k].id, want_motion);
    nw[k].gc = NULL;
  }
  for(int k = 0; k < nn; k++) {
    if(!nw[k].gc) continue;
    int s = seat_pick(nw[k].id);
    if(s < 0) {
      sdl.Close(nw[k].gc);
      continue;
    }
    seat_take(s, nw[k].gc, nw[k].inst, nw[k].id, want_motion);
  }
  if(plat_ns() >= g_regroup_until) seat_first_filled();
}
/* one controller: its buttons, sticks, motion into its snapshot, and its rumble */
static void seat_read(int s) {
  Seat* t = &g_seat[s];
  SDLGC* g = t->gc;
  u64 pb = 0;
  i32 ax[6];
  for(unsigned i = 0; i < sizeof PAD_SDL / sizeof PAD_SDL[0]; i++)
    if(sdl.Button(g, PAD_SDL[i].sdl)) pb |= 1ull << PAD_SDL[i].bit;
  for(int x = 0; x < PAD_EXTRAS; x++)
    if(sdl.Button(g, PAD_EXTRA_SDL[x])) pb |= 1ull << (PAD_EXTRA_SHIFT + x); /* back paddles, touchpad: button_map */
  /* the buttons the game never gets (SDL 15 Misc1 = Capture / Share, 5 Guide, 16-19 paddles, 20 touchpad): each one's first press is
     logged, so a controller's extra buttons can be found; the report button (SWR_REPORT_BUTTON, SDL number, default 15; -1 none) asks for a report */
  {
    static int rb = -2;
    if(rb == -2) {
      const char* e = getenv("SWR_REPORT_BUTTON");
      rb = e ? atoi(e) : 15;
    }
    static const int extra[] = {5, 15, 16, 17, 18, 19, 20};
    for(unsigned i = 0; i < sizeof extra / sizeof extra[0]; i++) {
      int k = extra[i];
      int on = sdl.Button(g, k) != 0;
      u32 m = 1u << k;
      if(on && !(t->xheld & m) && k == 5) ovl_home_seat(s); /* Home / Guide: the pause menu (overlay.c), any player's */
      if(on && !(t->xheld & m)) {
        if(!(t->xseen & m)) {
          t->xseen |= m;
          LOG("controllers: player %d extra button %d pressed%s\n", s + 1, k, k == rb ? " (the report button)" : "");
        }
        if(k == rb) {
          extern void swr_report_request(const char*);
          swr_report_request("controller report button");
        }
      }
      t->xheld = on ? t->xheld | m : t->xheld & ~m;
    }
  }
  /* Plus + Minus together (SDL 6 Start + 4 Back) = the pause menu too: a controller with no Home button (Moonlight's on-screen
     one). Once per press of the pair; while both are down the game gets neither (the one pressed first has already reached it). */
  {
    int both = sdl.Button(g, 4) && sdl.Button(g, 6);
    if(both && !t->combo_held) {
      LOG("controllers: player %d Plus + Minus: the pause menu\n", s + 1);
      ovl_home_seat(s);
    }
    t->combo_held = both;
    if(both)
      for(unsigned i = 0; i < sizeof PAD_SDL / sizeof PAD_SDL[0]; i++)
        if(PAD_SDL[i].sdl == 4 || PAD_SDL[i].sdl == 6) pb &= ~(1ull << PAD_SDL[i].bit);
  }
  for(int i = 0; i < 6; i++) ax[i] = sdl.Axis(g, i);
  int moved = pb || abs(ax[0]) > 12000 || abs(ax[1]) > 12000 || abs(ax[2]) > 12000 || abs(ax[3]) > 12000 || ax[4] > 12000 ||
              ax[5] > 12000;
  if(moved) t->used = 1;
  /* the Players page waits for a button: this controller moves to that seat */
  {
    int c = g_claim;
    if(c && pb && !g_padsnap[s].pb) {
      g_claim = 0;
      if(c - 1 != s) {
        seat_swap(s, c - 1);
        s = c - 1;
        t = &g_seat[s];
      } else
        LOG("controllers: player %d stays\n", s + 1);
    }
  }
  float a[3] = {0, 0, 0}, w[3] = {0, 0, 0};
  /* b53: a refused sensor read used to switch the motion off for good, without a word. Now it is this poll only (the controller
     reads at rest), it is said once, and said again when the reads are back */
  int mo = t->motion;
  if(mo && (sdl.GetSensorData(g, 1, a, 3) || sdl.GetSensorData(g, 2, w, 3))) {
    mo = 0;
    a[0] = a[1] = a[2] = w[0] = w[1] = w[2] = 0;
    if(!t->read_fail) LOG("motion: player %d: SDL refused the sensor read; trying again every poll\n", s + 1);
    t->read_fail = 1;
  } else if(t->read_fail) {
    LOG("motion: player %d: the sensor reads are back\n", s + 1);
    t->read_fail = 0;
  }
  pthread_mutex_lock(&g_padlk);
  if(t->tune_ver != g_tune_ver) { /* b24: a new controller, or the tuning changed */
    t->tune = pt_find(g_tune_tab, g_tune_n, t->id);
    t->tune_ver = g_tune_ver;
  }
  /* b24 motion tuning, on the turn rate in SDL's frame (X right: tilting up and down, Y up: turning left and right); the
     accelerometer stays as measured, so the gravity pull (svc_hid.c) still levels the controller */
  if(mo && t->tune.gyro != 100) {
    float k = t->tune.gyro / 100.0f;
    for(int i = 0; i < 3; i++) w[i] *= k;
  }
  if(mo && (t->tune.ginv & 2)) w[0] = -w[0];
  if(mo && (t->tune.ginv & 1)) w[1] = -w[1];
  PadSnap* q = &g_padsnap[s];
  q->tune = t->tune;
  q->on = 1;
  q->pb = pb;
  q->xb = t->xheld;
  memcpy(q->ax, ax, sizeof ax);
  q->motion = mo;
  if(mo) {
    const float G = 9.80665f, T = 6.2831853f;
    /* SDL's frame (X right, Y up, Z towards the player) to the console's, as the emulators (yuzu, Eden) convert it: a pad lying face up
       reads (0, 0, -1) G. (2026-12-06: flipping axes here to fix inverted up/down in Ocarina made the aim unreliable; the cause was the
       direction matrix's layout, svc_hid.c) */
    q->acc[0] = -a[0] / G;
    q->acc[1] = a[2] / G;
    q->acc[2] = -a[1] / G;
    q->gyro[0] = w[0] / T;
    q->gyro[1] = -w[2] / T;
    q->gyro[2] = w[1] / T;
    /* the turn since the last read, summed until the game's next poll takes it (pad_poll): every reading counts, however long the
       game's frame (SWR_GYRO_OLD=1: not summed, one reading per poll as before 2026-12-06) */
    static int old = -1;
    if(old < 0) old = getenv("SWR_GYRO_OLD") && atoi(getenv("SWR_GYRO_OLD"));
    u64 now = plat_ns();
    u64 dt = t->gyro_last && now > t->gyro_last && now - t->gyro_last < 50000000ull ? now - t->gyro_last : 0;
    t->gyro_last = now;
    if(!old && dt) {
      float sc = (float)dt * 1e-9f;
      for(int i = 0; i < 3; i++) q->rot[i] += q->gyro[i] * sc;
      q->rot_ns += dt;
    }
  }
  pthread_mutex_unlock(&g_padlk);
  if(sdl.Rumble) {
    u64 now = plat_ns();
    int min_ms = vkc_int("rumble_min_ms", 50);
    float l = g_rum_pk_low[s], h = g_rum_pk_high[s];
    g_rum_pk_low[s] = g_rum_low[s];
    g_rum_pk_high[s] = g_rum_high[s]; /* the peak since the last look, then from the current value on */
    if(l > 0 || h > 0) {
      if(now >= t->hold_until || l >= t->hl) t->hl = l;
      if(now >= t->hold_until || h >= t->hh) t->hh = h;
      t->hold_until = now + (u64)min_ms * 1000000ull;
    } else if(now < t->hold_until) {
      l = t->hl;
      h = t->hh;
    } /* a pulse shorter than the minimum keeps playing */
    else
      t->hl = t->hh = 0;
    if(now < g_rum_test[s]) l = h = 0.5f; /* b24: the menu's test rumble */
    /* on a change, and again while it runs (each request lasts 150 ms, so a game that stops sending does not leave it buzzing) */
    if(l != t->rl || h != t->rh || ((l > 0 || h > 0) && now - t->rt > 100000000ull)) {
      int pc = t->tune.rumble; /* b24: this controller's rumble strength, on the motors' final values */
      sdl.Rumble(g, (u16)((u32)rum_motor(l, 0) * (u32)pc / 100u), (u16)((u32)rum_motor(h, 1) * (u32)pc / 100u),
                 (l > 0 || h > 0) && pc > 0 ? 150 : 0);
      t->rl = l;
      t->rh = h;
      t->rt = now;
    }
  }
}
/* The controllers live on a thread of their own: SDL's start (it enumerates USB through libusb and the kernel) took 38 s once on this
   laptop with an 8BitDo receiver plugged in, and the game's window, audio and first frame waited for it. The thread opens game
   controllers into seats (looking for new ones once a second), reads them every 2 ms into snapshots the input poll copies, drives each
   one's rumble from the HID service's motor values and reads its gyro and accelerometer for the game's six-axis sensor (svc_hid.c). The
   motion is in the Switch's axes and units: acceleration in G, angular velocity in turns a second (the SDL -> Switch axis swap of
   yuzu's SDL driver). SWR_MOTION=0: no motion (the sensor reads a controller at rest, as before) */
/* b33: SDL's motion readings, each one (a Joy-Con: 200 a second, three to a report), into the game's Npad IMU rings (svc_hid.c). SDL's
   frame to the console's and the gyro tuning as seat_read does for the six-axis state; then the gyro's rest offset is taken off */
typedef struct {
  u32 type, ts;
  i32 which, sensor;
  float data[3];
  u32 pad_;
  u64 ts_us;
  u8 rest_[16];
} SdlSensorEvent; /* SDL_ControllerSensorEvent inside the 56-byte SDL_Event (offsets checked against SDL 2.32's headers) */
static void imu_side_feed(int s, int side, ImuSide* m, int gyro, const float* d, u64 t_us) {
  if(gyro) {
    memcpy(m->gyro, d, 12);
    m->gyro_t = t_us;
  } else {
    memcpy(m->acc, d, 12);
    m->acc_t = t_us;
  }
  m->seen_ns = plat_ns();
  g_seat[s].beat_ev++;
  if(m->acc_t != m->gyro_t || m->acc_t == m->sent_t) return;
  m->sent_t = t_us;
  Seat* t = &g_seat[s];
  const float G = 9.80665f, T = 6.2831853f;
  float w[3] = {m->gyro[0], m->gyro[1], m->gyro[2]};
  if(t->tune.gyro != 100)
    for(int i = 0; i < 3; i++) w[i] *= t->tune.gyro / 100.0f;
  if(t->tune.ginv & 2) w[0] = -w[0];
  if(t->tune.ginv & 1) w[1] = -w[1];
  float acc[3] = {-m->acc[0] / G, m->acc[2] / G, -m->acc[1] / G}, gy[3] = {w[0] / T, -w[2] / T, w[1] / T};
  imu_rest_update(&m->rest, acc, gy);
  for(int i = 0; i < 3; i++) gy[i] -= m->rest.off[i];
  extern void hid_imu_sample(int p, int side, const float acc[3], const float gyro[3], u64 t_ns);
  hid_imu_sample(s, side, acc, gy, t_us * 1000ull);
  g_seat[s].beat_sent++;
}
#define EV_KINDS 6
static u32 g_ev_other, g_ev_kind[EV_KINDS], g_ev_kind_n[EV_KINDS]; /* pad thread: the non-motion events taken out since the last line */
static void imu_drain(void) {
  if(!sdl.PeepEvents) return;
  SdlSensorEvent ev[64];
  int n;
  while((n = sdl.PeepEvents(ev, 64, 2 /* SDL_GETEVENT */, 0x659, 0x659 /* SDL_CONTROLLERSENSORUPDATE */)) > 0)
    for(int i = 0; i < n; i++) {
      int s = 0;
      while(s < SWR_PLAYERS && !(g_seat[s].gc && g_seat[s].inst == ev[i].which)) s++;
      if(s == SWR_PLAYERS || !g_seat[s].motion) continue;
      Seat* t = &g_seat[s];
      int k = ev[i].sensor;
      if(k == 3 || k == 4 || k == 5 || k == 6) {
        if(t->halves) imu_side_feed(s, k >= 5, &t->imu[k >= 5], !(k & 1), ev[i].data, ev[i].ts_us);
      } else if((k == 1 || k == 2) && !t->halves)
        imu_side_feed(s, -1, &t->imu[2], k == 2, ev[i].data, ev[i].ts_us);
    }
  /* Every OTHER event SDL queued is taken out too (2026-12-29). Only the motion events were ever read, so the axis, button, battery and
     device events stayed in SDL's queue for good; it holds 65535, and once it is full SDL drops every new event, the motion ones with
     them: a Joy-Con pair's motion stopped about 134 s into Sports Resort while both Joy-Cons were still sending and the buttons (read
     as state, not as events) went on working. Nothing here needs those events: controllers that come and go are found by
     NumJoysticks / GetAttached. g_ev_other counts them, by type, for the motion watch's once-a-minute line */
  for(int half = 0; half < 2; half++)
    while((n = sdl.PeepEvents(ev, 64, 2 /* SDL_GETEVENT */, half ? 0x65a : 0, half ? 0xffff : 0x658)) > 0)
      for(int i = 0; i < n; i++) {
        g_ev_other++;
        int k = 0;
        while(k < EV_KINDS - 1 && g_ev_kind[k] && g_ev_kind[k] != ev[i].type) k++;
        g_ev_kind[k] = ev[i].type;
        g_ev_kind_n[k]++;
      }
}
/* b53: the motion watch. A controller's motion can stop while its buttons go on working: the Joy-Con falls back to its simple report
   (SDL's Switch driver then reads the buttons and has no way back to the full report), or its sensor is switched off and SDL's own
   re-enable does not get through. Until now only disconnecting and reconnecting brought it back. A resting controller still sends 200
   readings a second, so no reading at all for 2 s from a side that should send = lost: it is logged, and the sensors are switched off
   and on again through SDL (that sends the report mode and the sensor-on command again, what a reconnect does), at 2 s, 5 s, 8 s and
   then every 30 s. SWR_MOTION_WATCH=0: only the log, no tries. SWR_MOTION_TEST_STALL=<s>: a test, s seconds after a controller
   connects its sensors are switched off behind the watch's back once, to see the watch bring them back */
static void imu_sensors(Seat* t, int on) {
  for(int k = 1; k <= (t->halves ? 6 : 2); k++) sdl.SetSensorEnabled(t->gc, k, on);
}
static void imu_watch(void) {
  if(!sdl.PeepEvents || !sdl.SetSensorEnabled) return;
  static int heal = -1, stall = -1;
  if(heal < 0) heal = !getenv("SWR_MOTION_WATCH") || atoi(getenv("SWR_MOTION_WATCH"));
  if(stall < 0) stall = getenv("SWR_MOTION_TEST_STALL") ? atoi(getenv("SWR_MOTION_TEST_STALL")) : 0;
  u64 now = plat_ns();
  for(int s = 0; s < SWR_PLAYERS; s++) {
    Seat* t = &g_seat[s];
    if(!t->gc || !t->motion) continue;
    if(stall > 0 && !t->stall_done && now - t->on_ns >= (u64)stall * 1000000000ull) {
      t->stall_done = 1;
      imu_sensors(t, 0);
      LOG("motion: player %d: TEST: sensors switched off behind the watch (SWR_MOTION_TEST_STALL)\n", s + 1);
    }
    /* once a minute, one line: what came from SDL and what went to the game. A stop that the lines above do not explain (readings
       still coming, the game not moving) shows here: samples handed on or not, the game's motion buffer there or not (2026-12-29: a
       stop in Sports Resort's archery while both Joy-Cons were still sending) */
    if(!t->beat_ns) t->beat_ns = now;
    if(now - t->beat_ns >= 60000000000ull) {
      extern int hid_imu_state(unsigned long long* written);
      unsigned long long wr = 0;
      int buf = hid_imu_state(&wr);
      LOG("motion: player %d: last minute %u readings from SDL, %u samples handed on; the game's motion buffer is %s (%llu written since it was set)\n",
          s + 1, t->beat_ev, t->beat_sent, buf ? "set" : "not set", wr);
      if(g_ev_other) { /* (all controllers' together; once, at the first seat's line) */
        char kinds[160];
        int o = 0;
        kinds[0] = 0;
        for(int k = 0; k < EV_KINDS && g_ev_kind[k]; k++)
          o += snprintf(kinds + o, sizeof kinds - (size_t)o, "%s0x%x x %u", k ? ", " : "", g_ev_kind[k], g_ev_kind_n[k]);
        LOG("motion: %u other SDL events taken out of the queue since the last line (type x count: %s; the last one counts every further type)\n", g_ev_other, kinds);
        g_ev_other = 0;
        memset(g_ev_kind, 0, sizeof g_ev_kind);
        memset(g_ev_kind_n, 0, sizeof g_ev_kind_n);
      }
      t->beat_ev = t->beat_sent = 0;
      t->beat_ns = now;
    }
    int lost = 0;
    for(int k = t->halves ? 0 : 2; k < (t->halves ? 2 : 3); k++) {
      u64 seen = t->imu[k].seen_ns > t->on_ns ? t->imu[k].seen_ns : t->on_ns;
      if(now - seen >= 2000000000ull) lost |= 1 << k;
    }
    if(!lost) {
      if(t->lost) LOG("motion: player %d: readings are back after %.1f s (%d tries)\n", s + 1, (now - t->lost_ns) / 1e9, t->heal_n);
      t->lost = t->heal_n = 0;
      continue;
    }
    if(lost != t->lost) {
      if(!t->lost) { t->lost_ns = now; t->heal_at = now; t->heal_n = 0; }
      LOG("motion: player %d: no reading for 2 s from %s (buttons %s since it connected)%s\n", s + 1,
          lost == 1 ? "the left Joy-Con" : lost == 2 ? "the right Joy-Con" : lost == 3 ? "both Joy-Cons" : "the controller",
          t->used ? "used" : "not used", heal ? "" : "; watch is off, no tries");
      t->lost = lost;
    }
    if(!heal || now < t->heal_at) continue;
    u64 t0 = plat_ns();
    imu_sensors(t, 0);
    int bad = 0;
    for(int k = 1; k <= (t->halves ? 6 : 2); k++) bad |= sdl.SetSensorEnabled(t->gc, k, 1) != 0;
    t->heal_n++;
    t->heal_at = now + (t->heal_n < 3 ? 3000000000ull : 30000000000ull);
    LOG("motion: player %d: sensors switched off and on again (try %d, took %.0f ms%s)\n", s + 1, t->heal_n, (plat_ns() - t0) / 1e6,
        bad ? ", SDL refused" : "");
  }
}
/* b33 test switch SWR_IMU_FAKE=1: player 1 gets a resting Joy-Con pair's motion (both halves, 200 Hz: gravity face up plus a still
   sensor's noise, 0.003 G and 0.0005 turns/s) whatever is connected, for hidden runs without controllers. Off by default.
   SWR_IMU_FAKE=2 / 3: and the right / left Joy-Con swings for 300 ms every 3 s (a hidden Tennis match serves from it) */
static float imu_fake_noise(u32* st) {
  float u1 = ((*st = *st * 1664525u + 1013904223u) >> 8) * (1.0f / 16777216.0f) + 1e-7f;
  float u2 = ((*st = *st * 1664525u + 1013904223u) >> 8) * (1.0f / 16777216.0f);
  return sqrtf(-2.0f * logf(u1)) * cosf(6.2831853f * u2);
}
static void imu_fake(void) {
  static int on = -1;
  static u64 next;
  static u32 st = 12345;
  if(on < 0) on = getenv("SWR_IMU_FAKE") ? atoi(getenv("SWR_IMU_FAKE")) : 0;
  if(!on) return;
  u64 now = plat_ns();
  if(!next || now - next > 100000000ull) next = now;
  extern void hid_imu_sample(int p, int side, const float acc[3], const float gyro[3], u64 t_ns);
  for(; next <= now; next += 5000000ull)
    for(int side = 0; side < 2; side++) {
      float acc[3], gy[3];
      for(int i = 0; i < 3; i++) {
        acc[i] = (i == 2 ? -1.0f : 0.0f) + 0.003f * imu_fake_noise(&st);
        gy[i] = 0.0005f * imu_fake_noise(&st);
      }
      u64 ms = next / 1000000ull % 3000;
      if(on >= 2 && side == (on == 2) && ms < 300) {
        float k = ms < 150 ? 1.0f : -0.5f;
        const float sw_g[3] = {2.0f, 4.0f, 3.0f}, sw_a[3] = {2.5f, 1.5f, 0.0f};
        for(int i = 0; i < 3; i++) {
          gy[i] += sw_g[i] * k;
          acc[i] += sw_a[i] * k;
        }
      }
      hid_imu_sample(0, side, acc, gy, next);
    }
}
#include "joy2_seat.h" /* Switch 2 Joy-Cons over Bluetooth (SWR_JOY2_BLE=1): answered as SDL controllers */
static void* pad_thread(void* arg) {
  (void)arg;
  sdl_load();
  if(!sdl.Init) return NULL;
  j2_install();
  int want_motion = !getenv("SWR_MOTION") || atoi(getenv("SWR_MOTION"));
  u64 scan = 0;
  {
    const char* e = getenv("SDL_JOYSTICK_HIDAPI_COMBINE_JOY_CONS"); /* SDL's default: pairs */
    g_joy_paired = !(e && (!strcmp(e, "0") || !strcasecmp(e, "false")));
  }
  while(!g_quit) {
    /* events first: devices that come and go are only seen through them (an 8BitDo receiver re-enumerates twice, ~5 s apart, after SDL
       first opens it; without this the pad stayed "disconnected" for the rest of the run) */
    if(sdl.PumpEvents) sdl.PumpEvents();
    sdl.Update();
    int mx = g_max_players, any = 0;
    {
      int want = g_joy_want;
      if(want >= 0 && want != g_joy_paired) {
        joy_regroup(want);
        scan = 0; /* look for the new controllers at once */
      }
    }
    if(g_regroup_until && plat_ns() >= g_regroup_until) { /* the regroup is over: back to the usual seating */
      g_regroup_until = 0;
      seat_first_filled();
    }
    /* before the seats are looked at: a Switch 2 Joy-Con it forms again or loses is out of its seat before the new one looks for a seat
       (2026-12-30: after it, Combine / Separate in the pause menu found the old seats taken and moved Player 1 to Player 3) */
    j2_tick();
    for(int s = 0; s < SWR_PLAYERS; s++) {
      if(!g_seat[s].gc) continue;
      if(!sdl.Attached(g_seat[s].gc))
        seat_close(s, g_regroup_until && joy_kind(g_seat_kind[s]) ? "regrouped" : "disconnected");
      else if(s >= mx)
        seat_close(s, "let go (max_players)");
    }
    imu_drain();
    imu_watch();
    imu_fake();
    u64 now = plat_ns();
    if(now - scan >= (g_regroup_until ? 250000000ull : 1000000000ull)) { /* b39: quicker while Joy-Cons regroup */
      scan = now;
      seats_scan(want_motion);
    }
    for(int s = 0; s < SWR_PLAYERS; s++)
      if(g_seat[s].gc) {
        seat_read(s);
        any = 1;
        /* (seat_read can swap seats: the Players page) */
        if(g_seat[s].gc && (!g_seat[s].batt_ns || (now > g_seat[s].batt_ns && now - g_seat[s].batt_ns >= 20000000000ull))) seat_battery(s);
      }
    usleep(any ? 2000 : 20000);
  }
  return NULL;
}
static void pad_start(void) {
  static int started;
  if(started++) return;
  pthread_t t;
  if(pthread_create(&t, NULL, pad_thread, NULL) == 0) pthread_detach(t);
}

/* the buttons by position before the layout (pad_layout.h bits, extras at 48+), for the pause menu's rebinding (overlay.c) */
static u64 g_pad_phys;
u64 backend_pad_physical(void) {
  return g_pad_phys;
}
int backend_key_rebind(void) {
  return 1;
} /* key_map names are X11 key names: the Controls page can bind keys here */
/* one seat's controller into a player's input (b25: player 1 = seat 0 into g_pad as before; the others into g_padx) */
static void pad_poll_seat(int s, u64* b, i32* lx, i32* ly, i32* rx, i32* ry, PadMotion* mo) {
  pthread_mutex_lock(&g_padlk);
  PadSnap p = g_padsnap[s];
  memset(g_padsnap[s].rot, 0, sizeof g_padsnap[s].rot);
  g_padsnap[s].rot_ns = 0;
  pthread_mutex_unlock(&g_padlk);
  mo->on = p.on && p.motion;
  mo->rot_ns = 0;
  if(mo->on) {
    memcpy(mo->acc, p.acc, sizeof p.acc);
    memcpy(mo->gyro, p.gyro, sizeof p.gyro);
    memcpy(mo->rot, p.rot, sizeof p.rot);
    mo->rot_ns = p.rot_ns;
  }
  if(!p.on) return;
  /* by position (PAD_SDL in pad_layout.h), then button_layout / button_map */
  u64 pb = p.pb;
  if(p.ax[4] > 7700) pb |= 1ull << 8;
  if(p.ax[5] > 7700) pb |= 1ull << 9;
  g_pad_phys |= pb;
  *b |= pad_map_apply(&g_padmap, pb);
  /* SDL's Y axes point down, the Switch's up */
  i32 x = p.ax[0], y = -(i32)p.ax[1], x2 = p.ax[2], y2 = -(i32)p.ax[3];
  if(y > 32767) y = 32767;
  if(y2 > 32767) y2 = 32767;
  /* b24: each stick's dead zone, sensitivity and inverted axes (pad_tune.h; untuned = the old per-axis dead zone, exactly) */
  pt_stick(&p.tune, 0, &x, &y);
  pt_stick(&p.tune, 1, &x2, &y2);
  if(!*lx && !*ly) {
    *lx = x;
    *ly = y;
  }
  if(!*rx && !*ry) {
    *rx = x2;
    *ry = y2;
  }
}
/* b38: one Joy-Con on its own (SDL's Joy-Con (L) / (R), not combined into a pair) as the console reports it: held upright, its own
   buttons and stick. SDL reads a lone Joy-Con as a small sideways pad (its HIDAPI driver, "mini-gamepad mode": SDL 2.32
   SDL_hidapi_switch.c HandleMiniControllerStateL / R); turned back here by the Joy-Con's geometry (the left one lies turned a quarter
   anticlockwise, the right one clockwise, the SL / SR rail on top):
     left:  east = Down, south = Left, north = Right, west = Up, L / R shoulder = SL / SR, Start = Minus, left stick click, paddle 2 = L,
            paddle 4 = ZL; stick upright x = sideways y, upright y = -sideways x
     right: east = X, south = A, west = B, north = Y, L / R shoulder = SL / SR, Start = Plus, left stick click = right stick click,
            paddle 1 = R, paddle 3 = ZR; stick upright x = -sideways y, upright y = sideways x
   Returns 'L' / 'R' (seat s has a lone Joy-Con, its state in *buttons (the console's bits) and the stick in *x, *y, the Switch's axes,
   after this controller's stick tuning), 0 for anything else. The game's buttons, not the shelf's rebinding (button_map) */
char backend_seat_single(int s, u64* buttons, i32* x, i32* y) {
  if(s < 0 || s >= SWR_PLAYERS) return 0;
  pthread_mutex_lock(&g_padlk);
  char k = g_seat_kind[s];
  PadSnap p = g_padsnap[s];
  pthread_mutex_unlock(&g_padlk);
  if((k != 'L' && k != 'R') || !p.on) return 0;
  u64 pb = p.pb, b = 0;
#define B38(pos, bit) if(pb >> (pos) & 1) b |= 1ull << (bit)
  if(k == 'L') {
    B38(0, 15); B38(1, 12); B38(2, 14); B38(3, 13);   /* face positions -> Down, Left, Right, Up */
    B38(6, 24); B38(7, 25);                           /* SL, SR */
    B38(10, 11); B38(4, 4);                           /* Minus, stick click */
    B38(PAD_EXTRA_SHIFT + 1, 6); B38(PAD_EXTRA_SHIFT + 3, 8); /* L, ZL */
  } else {
    B38(0, 2); B38(1, 0); B38(3, 1); B38(2, 3);       /* face positions -> X, A, B, Y */
    B38(6, 26); B38(7, 27);                           /* SL, SR */
    B38(10, 10); B38(4, 5);                           /* Plus, stick click */
    B38(PAD_EXTRA_SHIFT + 0, 7); B38(PAD_EXTRA_SHIFT + 2, 9); /* R, ZR */
  }
#undef B38
  i32 sx = p.ax[0], sy = -(i32)p.ax[1];
  if(sy > 32767) sy = 32767;
  pt_stick(&p.tune, 0, &sx, &sy);
  if(k == 'L') {
    *x = sy;
    *y = sx == -32768 ? 32767 : -sx;
  } else {
    *x = sy == -32768 ? 32767 : -sy;
    *y = sx;
  }
  *buttons = ovl_suppress_seat(1, s, b);
  return k;
}
/* players 2..4 (b25): their seat's controller, the keyboard if keyboard_player names them, test players (SWR_TEST_PLAYERS) */
static void players_poll(u64 kb, i32 klx, i32 kly, i32 krx, i32 kry) {
  int kp = kb_player_now(), mx = g_max_players;
  static int init;
  if(!init++ && getenv("SWR_TEST_PLAYERS")) g_test_players = atoi(getenv("SWR_TEST_PLAYERS"));
  for(int s = 1; s < SWR_PLAYERS; s++) {
    u64 b = 0;
    i32 lx = 0, ly = 0, rx = 0, ry = 0;
    if(kp == s + 1) {
      b = kb;
      lx = klx;
      ly = kly;
      rx = krx;
      ry = kry;
    }
    pthread_mutex_lock(&g_padlk);
    int on = g_padsnap[s].on;
    pthread_mutex_unlock(&g_padlk);
    pad_poll_seat(s, &b, &lx, &ly, &rx, &ry, &g_motionx[s]);
    b = ovl_suppress_seat(0, s, b | ovl_script_player(s));
    on = s < mx && (on || kp == s + 1 || s < g_test_players);
    PadState q = {b, lx, ly, rx, ry, 0, 0, 0};
    g_padx[s] = q;
    if(on != g_padx_on[s]) {
      g_padx_on[s] = on;
      LOG("controllers: player %d %s\n", s + 1, on ? "plays" : "left");
    }
  }
}
/* b39: the Players page's Joy-Cons row (overlay.h): -1 while no Joy-Con is connected (nor regrouping), else 1 in pairs, 0 one per player */
int backend_joycons_get(void) {
  int any = 0;
  pthread_mutex_lock(&g_padlk);
  for(int s = 0; s < SWR_PLAYERS; s++) any |= joy_kind(g_seat_kind[s]);
  pthread_mutex_unlock(&g_padlk);
  if(!any && plat_ns() >= g_regroup_until) return -1;
  int w = g_joy_want;
  return w >= 0 ? w : g_joy_paired > 0;
}
void backend_seat_kinds(char out[SWR_PLAYERS]) { /* 'L' / 'R' / 'J' a Joy-Con or a pair in that seat, 0 anything else */
  pthread_mutex_lock(&g_padlk);
  for(int s = 0; s < SWR_PLAYERS; s++) out[s] = joy_kind(g_seat_kind[s]) ? g_seat_kind[s] : 0;
  pthread_mutex_unlock(&g_padlk);
}
void backend_joycons_set(int paired) {
  g_joy_want = paired ? 1 : 0;
}
int backend_joycons_busy(void) { /* still regrouping: SDL has not brought the Joy-Cons it should yet */
  int w = g_joy_want, have = 0;
  if(w >= 0 && w != g_joy_paired) return 1;
  if(plat_ns() >= g_regroup_until) return 0;
  pthread_mutex_lock(&g_padlk);
  for(int s = 0; s < SWR_PLAYERS; s++) have += g_joy_paired > 0 ? g_seat_kind[s] == 'J' : g_seat_kind[s] == 'L' || g_seat_kind[s] == 'R';
  pthread_mutex_unlock(&g_padlk);
  return have < g_regroup_expect;
}
/* the pause menu's Players page (overlay.h) */
int backend_players_max(void) {
  return g_max_players;
}
void backend_players_max_set(int n) {
  g_max_players = n < 1 ? 1 : n > SWR_PLAYERS ? SWR_PLAYERS : n;
}
int backend_keyboard_player(void) {
  return g_kb_player;
}
/* the player the keyboard really plays as: keyboard_player, or player 1 when that player is past max_players (the keyboard is never
   left playing for nobody; review 2026-12-10) */
static int kb_player_now(void) {
  int k = g_kb_player;
  return k > g_max_players ? 1 : k;
}
void backend_keyboard_player_set(int p) {
  g_kb_player = p < 0 ? 0 : p > SWR_PLAYERS ? SWR_PLAYERS : p;
}
int backend_player_name(int s, char* out, int n) {
  if(s < 0 || s >= SWR_PLAYERS || n <= 0) return 0;
  pthread_mutex_lock(&g_padlk);
  snprintf(out, (size_t)n, "%s", g_seat_name[s]);
  pthread_mutex_unlock(&g_padlk);
  return out[0] != 0;
}
/* the battery of the seat's controller (overlay.h): 1 + its percentage when the kernel knows one (a Bluetooth controller).
   SWR_TEST_BATTERY=N or N,low or N,charging: player 1 reads that, controller or not (tests: the menu's header and the note) */
int backend_pad_battery(int s, int* percent, int* charging, int* low) {
  static int tp = -2, tl, tc;
  if(tp == -2) {
    const char* e = getenv("SWR_TEST_BATTERY");
    tp = e && *e ? atoi(e) : -1;
    tl = e && strstr(e, "low") != NULL;
    tc = e && strstr(e, "charging") != NULL;
  }
  if(s < 0 || s >= SWR_PLAYERS) return 0;
  if(tp >= 0) {
    if(s) return 0; /* (player 1 only: one note) */
    *percent = tp > 100 ? 100 : tp;
    *charging = tc;
    *low = tl;
    return 1;
  }
  pthread_mutex_lock(&g_padlk);
  int on = g_seat_batt_on[s] && g_seat_name[s][0];
  *percent = g_seat_batt[s].percent;
  *charging = g_seat_batt[s].charging;
  *low = g_seat_batt[s].low;
  pthread_mutex_unlock(&g_padlk);
  return on;
}
void backend_player_claim(int s) {
  g_claim = s >= 0 && s < SWR_PLAYERS ? s + 1 : 0;
}
int backend_player_claiming(void) {
  return g_claim;
}
/* the pause menu's Controller tuning page (b24, overlay.h). The seat's controller is found by its remembered id (g_seat_id: the one in
   the seat while connected) */
int backend_tune_get(int s, PadTune* out) {
  if(s < 0 || s >= SWR_PLAYERS) return 0;
  pthread_mutex_lock(&g_padlk);
  int on = g_seat_name[s][0] && g_seat_id[s][0];
  if(on) *out = pt_find(g_tune_tab, g_tune_n, g_seat_id[s]);
  pthread_mutex_unlock(&g_padlk);
  return on;
}
void backend_tune_set(int s, const PadTune* t) {
  if(s < 0 || s >= SWR_PLAYERS) return;
  pthread_mutex_lock(&g_padlk);
  if(g_seat_id[s][0] && !strcmp(g_seat_id[s], t->id)) {
    PadTune u = *t;
    pt_fix(&u);
    g_tune_n = pt_put(g_tune_tab, g_tune_n, PT_MAX, &u);
    g_tune_ver++;
    g_tune_dirty = 1;
  }
  pthread_mutex_unlock(&g_padlk);
}
int backend_tune_motion(int s) {
  if(s < 0 || s >= SWR_PLAYERS) return 0;
  pthread_mutex_lock(&g_padlk);
  int m = g_padsnap[s].on && g_padsnap[s].motion;
  pthread_mutex_unlock(&g_padlk);
  return m;
}
void backend_tune_rumble_test(int s) {
  if(s >= 0 && s < SWR_PLAYERS) g_rum_test[s] = plat_ns() + 400000000ull;
}
/* the live test: the seat's sticks and triggers as SDL reads them (before tuning; SDL's y points down) and its buttons by position */
/* the live test's drawing: the controller's type ('p' Switch Pro, 'x' Xbox, 's' PlayStation, 'J' Joy-Con pair, 'L' / 'R' one Joy-Con,
   'g' any other; 0: none) and the extra buttons held (SDL numbers as bits: 5 Home, 15 Capture) */
int backend_tune_kind(int s, uint32_t* xheld) {
  if(s < 0 || s >= SWR_PLAYERS) return 0;
  pthread_mutex_lock(&g_padlk);
  int k = g_seat_kind[s];
  *xheld = g_padsnap[s].xb;
  pthread_mutex_unlock(&g_padlk);
  return k;
}
/* the seat's Joy-Con is a Switch 2 one (its name ends in " S2", seat_take): the live test draws those */
int backend_tune_s2(int s) {
  if(s < 0 || s >= SWR_PLAYERS) return 0;
  pthread_mutex_lock(&g_padlk);
  size_t n = strlen(g_seat_name[s]);
  int two = joy_kind(g_seat_kind[s]) && n > 3 && !strcmp(g_seat_name[s] + n - 3, " S2");
  pthread_mutex_unlock(&g_padlk);
  return two;
}
int backend_tune_live(int s, int32_t ax[6], uint64_t* pb) {
  if(s < 0 || s >= SWR_PLAYERS) return 0;
  pthread_mutex_lock(&g_padlk);
  int on = g_padsnap[s].on;
  for(int i = 0; i < 6; i++) ax[i] = g_padsnap[s].ax[i];
  *pb = g_padsnap[s].pb;
  pthread_mutex_unlock(&g_padlk);
  return on;
}

/* ---------------------------------------------------------------- window */
static void wm_state(int add, Atom a, Atom b) { /* EWMH: ask the window manager to add or remove one or two states */
  XEvent e;
  memset(&e, 0, sizeof e);
  e.xclient.type = ClientMessage;
  e.xclient.window = win;
  e.xclient.message_type = a_state;
  e.xclient.format = 32;
  e.xclient.data.l[0] = add ? 1 : 0;
  e.xclient.data.l[1] = (long)a;
  e.xclient.data.l[2] = (long)b;
  e.xclient.data.l[3] = 1;
  XSendEvent(dpy, DefaultRootWindow(dpy), False, SubstructureRedirectMask | SubstructureNotifyMask, &e);
}
static void motif_decor(int on) { /* _MOTIF_WM_HINTS: the title bar and frame on or off (window managers without them ignore it) */
  unsigned long h[5] = {2, 0, on ? 1ul : 0ul, 0, 0};
  XChangeProperty(dpy, win, a_motif, a_motif, 32, PropModeReplace, (unsigned char*)h, 5);
}
/* Hyprland (2026-12-07): Omarchy's window rules suppress every window's own maximize request, so the borderless window also asks
   Hyprland itself, over its IPC socket, to maximize (or un-maximize) this process's window (the only one it has). Elsewhere, or with
   SWR_HYPR_MAX=0, nothing is sent and the EWMH request stays the only one. Returns 1 when Hyprland answered "ok"; 1 s timeouts */
static int hypr_max(int on) {
  const char *sig = getenv("HYPRLAND_INSTANCE_SIGNATURE"), *rd = getenv("XDG_RUNTIME_DIR"), *off = getenv("SWR_HYPR_MAX");
  if(!sig || !*sig || !rd || !*rd || (off && !strcmp(off, "0"))) return 0;
  struct sockaddr_un a;
  memset(&a, 0, sizeof a);
  a.sun_family = AF_UNIX;
  if(snprintf(a.sun_path, sizeof a.sun_path, "%s/hypr/%s/.socket.sock", rd, sig) >= (int)sizeof a.sun_path) return 0;
  int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if(s < 0) return 0;
  struct timeval tv = {1, 0};
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
  char cmd[256], rep[64] = {0};
  int ok = 0;
  int n =
      snprintf(cmd, sizeof cmd, "dispatch hl.dsp.window.fullscreen({ mode = \"maximized\", action = \"%s\", window = \"pid:%d\" })",
               on ? "set" : "unset", (int)getpid());
  if(!connect(s, (struct sockaddr*)&a, sizeof a) && write(s, cmd, n) == n) {
    ssize_t r = read(s, rep, sizeof rep - 1);
    ok = r >= 2 && !strncmp(rep, "ok", 2);
  }
  close(s);
  return ok;
}
static void set_display_mode(int m) {
  if(m < 0 || m > 2 || m == g_dmode) return;
  if(m != 2) wm_state(0, a_fs, 0);
  /* Hyprland: the EWMH requests are sent (XSync) before its own, so it sees them in order */
  if(m != 1) {
    wm_state(0, a_maxv, a_maxh);
    if(g_dmode == 1) {
      XSync(dpy, False);
      hypr_max(0);
    }
  }
  motif_decor(m != 1);
  if(m == 1) {
    wm_state(1, a_maxv, a_maxh);
    XSync(dpy, False);
    if(hypr_max(1)) LOG("window: maximized by Hyprland\n");
  }
  if(m == 2) wm_state(1, a_fs, 0);
  if(m == 2)
    XDefineCursor(dpy, win, g_blank);
  else
    XUndefineCursor(dpy, win);
  XFlush(dpy);
  g_dmode = m;
  g_fullscreen = m == 2;
  if(m != 2) g_wmode = m;
  LOG("window: %s\n", m == 2 ? "fullscreen" : m == 1 ? "borderless window" : "windowed");
}
static void set_fullscreen(int on) {
  set_display_mode(on ? 2 : g_wmode);
}
/* the player's choice is kept in the ini, so the next start opens the same way (fullscreen= too, for an older runtime after a rollback) */
static void keep_display_mode(void) {
  extern void ini_set(const char*, const char*);
  ini_set("display_mode", g_dmode == 2 ? "fullscreen" : g_dmode == 1 ? "borderless" : "windowed");
  ini_set("fullscreen", g_fullscreen ? "1" : "0");
}
/* F11 / Alt+Enter: fullscreen on and off (off = the window kind last chosen, windowed or borderless). The controls window and the start
   go through set_fullscreen and are not choices */
static void toggle_fullscreen(void) {
  set_fullscreen(!g_fullscreen);
  keep_display_mode();
}

/* plat_text_input's entry box (plat.c): out of fullscreen while it is open, so the box shows over the game; the mouse is let go */
static void mouse_capture(int on);
void backend_modal(int on) {
  static int was;
  if(on) {
    was = g_fullscreen;
    if(g_mcap) mouse_capture(0);
    if(was) {
      set_fullscreen(0);
      usleep(250000);
    }
  } else {
    keys_held = 0;
    if(was) {
      set_fullscreen(1);
      was = 0;
    }
  }
}

static void set_title(const char* t) {
  XStoreName(dpy, win, t);
  XFlush(dpy);
}

/* the pause menu's settings (overlay.c), on this (the main) thread */
int backend_fullscreen_get(void) {
  return g_fullscreen;
}
void backend_fullscreen_set(int on) {
  if(on != g_fullscreen) toggle_fullscreen();
}
int backend_display_mode_get(void) {
  return g_dmode < 0 ? 0 : g_dmode;
}
void backend_display_mode_set(int m) {
  if(m >= 0 && m <= 2 && m != g_dmode) {
    set_display_mode(m);
    keep_display_mode();
  }
}
int backend_mouse_mode_get(void) {
  return g_mouse_mode;
}
void backend_mouse_mode_set(int on) {
  g_mouse_mode = on != 0;
  if(!on) mouse_capture(0);
}
int backend_mouse_sens_get(void) {
  return g_mouse_sens;
}
void backend_mouse_sens_set(int percent) {
  g_mouse_sens = percent < 10 ? 10 : percent > 500 ? 500 : percent;
}
int backend_mouse_invert_get(void) {
  return g_mouse_invert;
}
void backend_mouse_invert_set(int bits) {
  g_mouse_invert = bits & 3;
}
void backend_screenshot(void) {
  g_shot_req = 1;
}
static volatile int g_ovl_opened; /* from any thread (the keyboard opens on the game's): handled in video_poll */
void backend_overlay_opened(void) {
  g_ovl_opened = 1;
}
/* a key press for the open overlay: its keys, or the character typed (with Shift, AltGr...) */
static void ovl_key_event(XKeyEvent* e, KeySym k, int once) {
  int o = k == XK_Up || k == XK_KP_Up          ? OVK_UP
          : k == XK_Down || k == XK_KP_Down    ? OVK_DOWN
          : k == XK_Left || k == XK_KP_Left    ? OVK_LEFT
          : k == XK_Right || k == XK_KP_Right  ? OVK_RIGHT
          : k == XK_Return || k == XK_KP_Enter ? OVK_ENTER
          : k == XK_Escape                     ? OVK_ESC
          : k == XK_BackSpace                  ? OVK_BACK
          : k == XK_Delete                     ? OVK_DEL
          : k == XK_Tab                        ? OVK_TAB
          : k == XK_Home                       ? OVK_HOME
          : k == XK_End                        ? OVK_END
                                               : OVK_NONE;
  if(o != OVK_NONE) {
    if(once || (o != OVK_ENTER && o != OVK_ESC)) ovl_key(o, 0);
    return;
  } /* held Enter / Esc do not repeat */
  char buf[16];
  KeySym ks = 0;
  XLookupString(e, buf, sizeof buf, &ks, NULL);
  u32 cp = (ks >= 0x20 && ks <= 0xff) ? (u32)ks : (ks & 0xff000000) == 0x01000000 ? (u32)(ks & 0xffffff) : 0;
  if(cp) ovl_key(OVK_NONE, cp);
}

static const char* HELP =
    "SwitchRecomp - controls\n\n"
    "Controller: same as the Switch controller (buttons by position; button_layout=xbox in the .ini: by label).\n\n"
    "Keyboard (the default keys; key_map in the .ini or Game Shelf's Controls change them):\n"
    "  Arrows = D-Pad     W A S D = Left stick    I J K L = Right stick\n"
    "  Mouse (mouse_right_stick=1 in the .ini): click the window to capture it, F2 releases it;\n"
    "    moving = Right stick, left button = ZR, right button = ZL, middle = Right stick click\n"
    "    (key_map can give mouse buttons other actions: mouse_left:y, mouse_right, mouse_middle, mouse_back, mouse_forward)\n"
    "  X / Space = A    Z = B    C = X    V = Y\n"
    "  Q = L   E = R   1 = ZL   3 = ZR   Enter = +   Backspace = -\n\n"
    "F1 = this help   F2 = release / capture the mouse   F3 = screenshot   F4 = FPS limit 60 / unlimited   F5 = diagnostic dump (trace)   F6 = FPS counter\n"
    "F8 = instant full-resolution screenshot (PNG in the captures folder)\n"
    "F11 / Alt+Enter = fullscreen   F12 = report (also the controller's Capture / Share button)   Esc = quit";

/* The SwitchRECOMP startup screen (NOTICE.txt, additional term 1: every game built with SwitchRecomp shows it when it starts,
   the logo and the notice unchanged and readable). 2026-12-18: the Linux runtime showed none (the fork this grew from had
   switched it off). It is drawn once into the window, as it is (white on black, fitted to the window, never stretched), and
   stays until the game's first picture replaces it: the seconds a game spends loading with a black window anyway, so it
   costs no time. Plain X11, before any graphics context exists; a window that could not be drawn to just stays black. No switch turns it off. */
static void startup_screen(XVisualInfo* vi) {
  XWindowAttributes wa;
  int t = 0;
  XSync(dpy, False);
  while(XGetWindowAttributes(dpy, win, &wa) && wa.map_state != IsViewable && ++t < 50) usleep(10000);   /* up to 0.5 s for the map */
  if(wa.map_state != IsViewable || wa.width < 16 || wa.height < 16 || wa.width > 16384 || wa.height > 16384) return;
  int ww = wa.width, wh = wa.height, dw = ww, dh = (int)((long long)ww * SPLASH_H / SPLASH_W);
  if(dh > wh) {
    dh = wh;
    dw = (int)((long long)wh * SPLASH_W / SPLASH_H);
  }
  u8* src = malloc(SPLASH_W * SPLASH_H);
  u32* px = calloc((size_t)ww * wh, 4);
  if(!src || !px) {
    free(src);
    free(px);
    return;
  }
  splash_unpack(src);
  int ox = (ww - dw) / 2, oy = (wh - dh) / 2;
  for(int y = 0; y < wh; y++)
    for(int x = 0; x < ww; x++) {
      u32 v = 0;
      if(x >= ox && x < ox + dw && y >= oy && y < oy + dh) {   /* bilinear, so the small notice stays readable at any size */
        float fx = (x - ox + 0.5f) * SPLASH_W / dw - 0.5f, fy = (y - oy + 0.5f) * SPLASH_H / dh - 0.5f;
        if(fx < 0) fx = 0;
        if(fy < 0) fy = 0;
        int x0 = (int)fx, y0 = (int)fy, x1 = x0 + 1 < SPLASH_W ? x0 + 1 : x0, y1 = y0 + 1 < SPLASH_H ? y0 + 1 : y0;
        float ax = fx - x0, ay = fy - y0;
        float top = src[y0 * SPLASH_W + x0] * (1 - ax) + src[y0 * SPLASH_W + x1] * ax;
        float bot = src[y1 * SPLASH_W + x0] * (1 - ax) + src[y1 * SPLASH_W + x1] * ax;
        v = (u32)(top * (1 - ay) + bot * ay + 0.5f);
        if(v > 255) v = 255;
      }
      px[(size_t)y * ww + x] = 0xff000000u | v << 16 | v << 8 | v;
    }
  free(src);
  XImage* img = XCreateImage(dpy, vi->visual, (unsigned)vi->depth, ZPixmap, 0, (char*)px, (unsigned)ww, (unsigned)wh, 32, 0);
  if(!img) {
    free(px);
    return;
  }
  if(img->bits_per_pixel == 32 && img->byte_order == LSBFirst) {
    GC gc = XCreateGC(dpy, win, 0, NULL);
    XPutImage(dpy, win, gc, img, 0, 0, 0, 0, (unsigned)ww, (unsigned)wh);
    XFreeGC(dpy, gc);
    XSync(dpy, False);
    LOG("window: the SwitchRECOMP startup screen (%dx%d in %dx%d)\n", dw, dh, ww, wh);
  }
  XDestroyImage(img);   /* frees px too */
}

void video_init(const char* title) {
  snprintf(g_title, sizeof g_title, "%s - SwitchRecomp  (F1 help)", title);
  pad_layout_update();
  XInitThreads();
  /* let mesa run its own glthread so the driver work isn't on our GPU thread (deck, AMD/intel on linux) */
  if(!getenv("SWR_NO_GLTHREAD")) setenv("mesa_glthread", "true", 0);
  dpy = XOpenDisplay(NULL);
  if(!dpy) fatal("No X11 display (DISPLAY is not set). Start the game from a desktop session.");
  int scr = DefaultScreen(dpy);
  static int att[] = {GLX_X_RENDERABLE,
                      True,
                      GLX_DRAWABLE_TYPE,
                      GLX_WINDOW_BIT,
                      GLX_RENDER_TYPE,
                      GLX_RGBA_BIT,
                      GLX_RED_SIZE,
                      8,
                      GLX_GREEN_SIZE,
                      8,
                      GLX_BLUE_SIZE,
                      8,
                      GLX_ALPHA_SIZE,
                      8,
                      GLX_DEPTH_SIZE,
                      24,
                      GLX_DOUBLEBUFFER,
                      True,
                      None};
  int n = 0;
  GLXFBConfig* fc = glXChooseFBConfig(dpy, scr, att, &n);
  if(!fc || !n) fatal("Your graphics driver has no OpenGL support for this display (GLX).");
  XVisualInfo* vi = glXGetVisualFromFBConfig(dpy, fc[0]);
  XSetWindowAttributes swa;
  memset(&swa, 0, sizeof swa);
  swa.colormap = XCreateColormap(dpy, RootWindow(dpy, vi->screen), vi->visual, AllocNone);
  swa.background_pixel = BlackPixel(dpy, scr);
  swa.event_mask = KeyPressMask | KeyReleaseMask | StructureNotifyMask | FocusChangeMask | ButtonPressMask | ButtonReleaseMask |
                   PointerMotionMask;
  win = XCreateWindow(dpy, RootWindow(dpy, vi->screen), 0, 0, g_ww, g_wh, 0, vi->depth, InputOutput, vi->visual,
                      CWColormap | CWEventMask | CWBackPixel, &swa);
  XStoreName(dpy, win, g_title);
  {
    XClassHint ch = {(char*)"switchrecomp", (char*)"SwitchRecomp"};
    XSetClassHint(dpy, win, &ch);
  }
  wm_delete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
  XSetWMProtocols(dpy, win, &wm_delete, 1);
  a_state = XInternAtom(dpy, "_NET_WM_STATE", False);
  a_fs = XInternAtom(dpy, "_NET_WM_STATE_FULLSCREEN", False);
  a_maxv = XInternAtom(dpy, "_NET_WM_STATE_MAXIMIZED_VERT", False);
  a_maxh = XInternAtom(dpy, "_NET_WM_STATE_MAXIMIZED_HORZ", False);
  a_motif = XInternAtom(dpy, "_MOTIF_WM_HINTS", False);
  {
    static char none[8];
    XColor black;
    memset(&black, 0, sizeof black);
    Pixmap p = XCreateBitmapFromData(dpy, win, none, 8, 8);
    g_blank = XCreatePixmapCursor(dpy, p, p, &black, &black, 0, 0);
    XFreePixmap(dpy, p);
  }
  /* without this X11 sends a release before every auto-repeated press */
  XkbSetDetectableAutoRepeat(dpy, True, NULL);
  /* the start's display mode: the window manager reads the states when the window is mapped */
  {
    int m = g_want_mode >= 0 ? g_want_mode : g_want_fs ? 2 : 0;
    Atom st[2];
    int n = 0;
    if(m == 2)
      st[n++] = a_fs;
    else if(m == 1) {
      st[n++] = a_maxv;
      st[n++] = a_maxh;
      motif_decor(0);
    }
    if(n) XChangeProperty(dpy, win, a_state, XA_ATOM, 32, PropModeReplace, (unsigned char*)st, n);
    if(m == 2) XDefineCursor(dpy, win, g_blank);
    g_dmode = m;
    g_fullscreen = m == 2;
    if(m != 2) g_wmode = m;
    LOG("window: %s\n", m == 2 ? "fullscreen" : m == 1 ? "borderless window" : "windowed");
  }
  XMapWindow(dpy, win);
  {
    const char* why;
    g_raw_op = mouse_raw_init(dpy, &why);
    LOG("mouse: %s%s%s\n", g_raw_op ? "raw motion available (XInput 2)" : "no raw motion: ", why,
        g_raw_op && g_raw_off ? ", not used (mouse_input=pointer)" : "");
  }
  XFlush(dpy);
  /* fullscreen start (2026-12-08): Hyprland ignores _NET_WM_STATE set before the map, and EWMH says a mapped window must ask with a
     ClientMessage, so once the window is mapped (MapNotify, up to 2 s) the fullscreen request is sent again. Other window managers
     that already honoured the property just see the state they have. SWR_FS_REQUEST=0 = the property only, as before */
  if(g_dmode == 2 && !(getenv("SWR_FS_REQUEST") && !strcmp(getenv("SWR_FS_REQUEST"), "0"))) {
    XEvent me;
    int t = 0;
    while(!XCheckTypedWindowEvent(dpy, win, MapNotify, &me) && ++t < 200) usleep(10000);
    wm_state(1, a_fs, 0);
    XFlush(dpy);
    LOG("window: fullscreen asked after the map (%s, %d ms)\n", t < 200 ? "mapped" : "no MapNotify", t * 10);
  }
  /* borderless start on Hyprland: it knows the window a moment after the map (one 25 ms retry on the test machine); up to 2 s */
  if(g_dmode == 1 && getenv("HYPRLAND_INSTANCE_SIGNATURE") && !(getenv("SWR_HYPR_MAX") && !strcmp(getenv("SWR_HYPR_MAX"), "0"))) {
    int t = 0;
    XSync(dpy, False);
    while(!hypr_max(1) && ++t < 80) usleep(25000);
    LOG("window: %s by Hyprland (%d tries)\n", t < 80 ? "maximized" : "NOT maximized", t + 1);
  }
  startup_screen(vi);
  pad_start();
  g_start = plat_ns();
  extern void gpu_gl_start(void);
  gpu_gl_start();
}

/* GPU thread */
static GLXContext ctx, wctxs[3];
static GLXFBConfig wfc;
static volatile int g_wnext;

static int xerr_ignore(Display* d, XErrorEvent* e) {
  (void)d;
  (void)e;
  return 0;
}

int backend_gl_create(void) {
  int scr = DefaultScreen(dpy);
  static int att[] = {GLX_X_RENDERABLE,
                      True,
                      GLX_DRAWABLE_TYPE,
                      GLX_WINDOW_BIT,
                      GLX_RENDER_TYPE,
                      GLX_RGBA_BIT,
                      GLX_RED_SIZE,
                      8,
                      GLX_GREEN_SIZE,
                      8,
                      GLX_BLUE_SIZE,
                      8,
                      GLX_ALPHA_SIZE,
                      8,
                      GLX_DOUBLEBUFFER,
                      True,
                      None};
  int n = 0;
  GLXFBConfig* fc = glXChooseFBConfig(dpy, scr, att, &n);
  if(!fc || !n) return 0;
  typedef GLXContext (*CCA)(Display*, GLXFBConfig, GLXContext, Bool, const int*);
  CCA cca = (CCA)glXGetProcAddressARB((const GLubyte*)"glXCreateContextAttribsARB");
  static const int vers[4][2] = {{4, 6}, {4, 5}, {4, 4}, {4, 3}};
  int (*old)(Display*, XErrorEvent*) = XSetErrorHandler(xerr_ignore);
  for(int i = 0; i < 4 && !ctx && cca; i++) {
    int ca[] = {0x2091, vers[i][0], 0x2092, vers[i][1], 0x9126, 0x00000001, None};
    ctx = cca(dpy, fc[0], NULL, True, ca);
    XSync(dpy, False);
    if(ctx) {
      for(int k = 0; k < 3; k++) wctxs[k] = cca(dpy, fc[0], ctx, True, ca);
      XSync(dpy, False);
    }
  }
  wfc = fc[0];
  XSetErrorHandler(old);
  if(!ctx) {
    fatal("Your graphics driver does not support OpenGL 4.3.\nPlease update Mesa or your GPU driver.");
    return 0;
  }
  glXMakeCurrent(dpy, win, ctx);
  extern int g_opt_vsync;
  typedef void (*SIE)(Display*, GLXDrawable, int);
  typedef int (*SIM)(unsigned);
  SIE sie = (SIE)glXGetProcAddressARB((const GLubyte*)"glXSwapIntervalEXT");
  SIM sim = (SIM)glXGetProcAddressARB((const GLubyte*)"glXSwapIntervalMESA");
  if(sie)
    sie(dpy, win, g_opt_vsync ? 1 : 0);
  else if(sim)
    sim(g_opt_vsync ? 1 : 0);
  return 1;
}

void* backend_gl_proc(const char* n) {
  return (void*)glXGetProcAddressARB((const GLubyte*)n);
}

void backend_gl_swap(void) {
  glXSwapBuffers(dpy, win);
}

/* each compile thread takes the next shared context */
int backend_gl_worker_current(void) {
  int k = __atomic_fetch_add(&g_wnext, 1, __ATOMIC_ACQ_REL);
  GLXContext wctx = k < 3 ? wctxs[k] : NULL;
  if(!wctx) return 0;
  int pa[] = {GLX_PBUFFER_WIDTH, 4, GLX_PBUFFER_HEIGHT, 4, None};
  int (*old)(Display*, XErrorEvent*) = XSetErrorHandler(xerr_ignore);
  GLXPbuffer pb = glXCreatePbuffer(dpy, wfc, pa);
  XSync(dpy, False);
  XSetErrorHandler(old);
  if(pb && glXMakeContextCurrent(dpy, pb, pb, wctx)) return 1;
  return glXMakeContextCurrent(dpy, None, None, wctx) ? 1 : 0;
}

void backend_window_size(int* w, int* h) {
  *w = g_ww;
  *h = g_wh;
}

void video_present_rgba(const u32* px, int w, int h, int stride) {
  extern void gpu_gl_present_cpu(const u32*, int, int, int);
  gpu_gl_present_cpu(px, w, h, stride);
}

/* keys -> HidNpadButton bits (bits 40..47 = stick directions): ini key_map (key_map.h), empty = the default table, which
   matches backend_win32.c's fixed one. Rebuilt on the input thread like the pad table; held keys are let go on a change */
static unsigned long keysym_of(const char* n) {
  unsigned long m = key_mouse_code(n);
  if(m) return m;
  KeySym k = XStringToKeysym(n);
  return k == NoSymbol ? 0 : (unsigned long)k;
}
static void key_map_update(void) {
  if(!__atomic_exchange_n(&g_key_dirty, 0, __ATOMIC_ACQ_REL)) return;
  char err[160];
  KeyMap m;
  int bad = key_map_build(&m, g_key_map, keysym_of, err, sizeof err);
  g_keymap = m;
  keys_held = 0;
  if(bad) LOG("keyboard: %s; %d binding(s) ignored\n", err, bad);
  LOG("keyboard: %s, %d keys bound\n", g_key_map[0] ? "key_map from the ini" : "default keys", m.n);
}
static u64 keymap(KeySym k) {
  return key_map_lookup(&g_keymap, (unsigned long)k);
}

/* one-shot keys act on the first press only, not on auto-repeat */
static int key_once(KeySym k, int down) {
  static KeySym held[8];
  int i;
  for(i = 0; i < 8; i++)
    if(held[i] == k) break;
  if(!down) {
    if(i < 8) held[i] = 0;
    return 0;
  }
  if(i < 8) return 0;
  for(i = 0; i < 8; i++)
    if(!held[i]) {
      held[i] = k;
      break;
    }
  return 1;
}

static void mouse_center(void) {
  XWarpPointer(dpy, None, win, 0, 0, 0, 0, g_ww / 2, g_wh / 2);
  XFlush(dpy);
}
static void mouse_capture(int on) {
  if(on == g_mcap) return;
  if(on) {
    if(XGrabPointer(dpy, win, True, ButtonPressMask | ButtonReleaseMask | PointerMotionMask, GrabModeAsync, GrabModeAsync, win,
                    g_blank, CurrentTime) != GrabSuccess) {
      LOG("mouse: pointer grab refused\n");
      return;
    }
    XDefineCursor(dpy, win, g_blank);
    mouse_center();
  } else {
    XUngrabPointer(dpy, CurrentTime);
    if(!g_fullscreen) XUndefineCursor(dpy, win);
    XFlush(dpy);
  }
  g_mcap = on;
  g_raw_x = g_raw_y = 0;
  g_mdx = g_mdy = 0;
  g_mbtn = 0;
  g_mouse_rx = g_mouse_ry = 0;
  g_mouse_time = plat_ns();
  mouse_pan_reset(&g_mpan, g_mouse_time);
  static int n;
  if(n++ < 20) LOG("mouse: %s\n", on ? "captured (right stick; F2 releases)" : "released");
}

static void key_down(XKeyEvent* e) {
  KeySym k = XLookupKeysym(e, 0);
  int once = key_once(k, 1);
  if(k == XK_Return && (e->state & Mod1Mask)) {
    if(once) toggle_fullscreen();
    return;
  }
  /* the overlay (overlay.c): open, it takes every key but fullscreen and the report; Esc opens it, F1 shows its controls page */
  if(ovl_ready()) {
    if(k == XK_F11) {
      if(once) toggle_fullscreen();
      return;
    }
    if(k == XK_F12) {
      if(once) {
        extern void swr_report_request(const char*);
        swr_report_request("F12");
      }
      return;
    }
    if(ovl_capturing() == 1) {
      if(once) {
        const char* nm = XKeysymToString(k);
        ovl_capture_key(nm ? nm : "");
      }
      return;
    } /* rebinding: the next key */
    if(ovl_modal()) {
      ovl_key_event(e, k, once);
      return;
    }
    if(k == XK_Escape) {
      if(once) ovl_menu(OVL_PAGE_MAIN);
      return;
    }
    if(k == XK_F1) {
      if(once) ovl_menu(OVL_PAGE_CONTROLS);
      return;
    }
  }
  switch(k) {
    case XK_Escape: g_quit = 1; return;
    case XK_F11:
      if(once) toggle_fullscreen();
      return;
    case XK_F2:
      if(once && g_mouse_mode) mouse_capture(!g_mcap);
      return;
    case XK_F6:
      if(once) ovl_fps_cycle();
      return;
    case XK_F1:
      if(once) {
        LOG("%s\n", HELP);
        plat_message(HELP, 0, 0);
      }
      return;
    case XK_F3:
      if(once) g_shot_req = 1;
      return;
    case XK_F7:
      if(once) LOG("F7 video recording is only available on Windows\n");
      return;
    case XK_F8:
      if(once) {
        extern volatile int g_shot8_req;
        g_shot8_req = 1;
      }
      return;
    case XK_F5:
      if(once) {
        extern void gpu_gl_dump_rts(void);
        extern void kernel_dump_threads(void);
        extern __thread FILE* g_log_redirect;
        plat_mkdir("captures");
        FILE* f = fopen("captures/threads.txt", "w"); /* written next to the trace */
        if(f) {
          g_log_redirect = f;
          kernel_dump_threads();
          g_log_redirect = NULL;
          fclose(f);
        }
        kernel_dump_threads();
        gpu_gl_dump_rts();
      }
      return;
    case XK_F12:
      if(once) {
        extern void swr_report_request(const char*);
        swr_report_request("F12");
      }
      return;
    case XK_F4:
      if(once) {
        g_opt_fps = g_opt_fps == 0 ? 1 : 0;
        char t[300];
        snprintf(t, sizeof t, "%s  |  FPS limit: %s", g_title, g_opt_fps == 0 ? "unlimited" : "60");
        set_title(t);
        extern void ini_set(const char*, const char*);
        char v[8];
        snprintf(v, sizeof v, "%d", g_opt_fps);
        ini_set("fps_limit", v);
      }
      return;
  }
  keys_held |= keymap(k);
}

static i32 axis(u64 b, int neg, int pos) {
  return ((b >> pos) & 1 ? 32767 : 0) - ((b >> neg) & 1 ? 32767 : 0);
}

void video_poll(void) {
  key_map_update();
  if(g_ovl_opened) {
    g_ovl_opened = 0;
    keys_held = 0;
    mouse_capture(0);
  }
  /* the pointer shows while the pause menu or keyboard is open (fullscreen hides it otherwise), for clicking them (2026-12-09) */
  {
    static int shown;
    int m = ovl_modal();
    if(m != shown) {
      shown = m;
      if(m)
        XUndefineCursor(dpy, win);
      else if(g_dmode == 2 && !g_mcap)
        XDefineCursor(dpy, win, g_blank);
      XFlush(dpy);
    }
  }
  while(XPending(dpy)) {
    XEvent e;
    XNextEvent(dpy, &e);
    double rdx, rdy;
    if(e.type == GenericEvent) {
      if(mouse_raw_event(dpy, &e, g_raw_op, &rdx, &rdy) && g_mcap) {
        g_raw_x += rdx;
        g_raw_y += rdy;
        g_mstat.raw += fabs(rdx) + fabs(rdy);
        g_mstat.raw_n++;
      }
    } else if(e.type == KeyPress)
      key_down(&e.xkey);
    else if(e.type == KeyRelease) {
      KeySym k = XLookupKeysym(&e.xkey, 0);
      key_once(k, 0);
      keys_held &= ~keymap(k);
    } else if(e.type == FocusOut) {
      keys_held = 0;
      mouse_capture(0);
      /* b22: a real focus change only, not the grab / ungrab of capturing the mouse */
      if(e.xfocus.mode == NotifyNormal || e.xfocus.mode == NotifyWhileGrabbed) {
        ovl_focus(0);
        swr_focus_changed(0);
      }
    } else if(e.type == FocusIn) {
      if(e.xfocus.mode == NotifyNormal || e.xfocus.mode == NotifyWhileGrabbed) {
        ovl_focus(1);
        swr_focus_changed(1);
      }
    } else if(e.type == ButtonPress || e.type == ButtonRelease) {
      int dn = e.type == ButtonPress;
      unsigned bt = e.xbutton.button;
      u64 bound = keymap((KeySym)(KEY_MOUSE_BASE + bt)); /* key_map's mouse_left... (key_map.h) */
      if(ovl_capturing() == 1 && key_mouse_name((int)bt)) {
        if(dn) ovl_capture_key(key_mouse_name((int)bt));
      } /* rebinding: this button */
      else if(ovl_modal()) {
        ovl_mouse(e.xbutton.x, e.xbutton.y, g_ww, g_wh, (int)bt, dn);
      } /* the menu or keyboard is up: clicks go to it, not to capturing the mouse */
      else if(g_mouse_mode && !g_mcap && dn && bt == 1) {
        mouse_capture(1);
      } /* the click that captures does nothing else */
      else if(bound) {
        if(dn)
          keys_held |= bound;
        else
          keys_held &= ~bound;
      } else if(g_mcap) {
        u64 m = bt == 1 ? 1ull << 9 : bt == 3 ? 1ull << 8 : bt == 2 ? 1ull << 5 : 0;
        if(dn)
          g_mbtn |= m;
        else
          g_mbtn &= ~m;
      }
    } else if(e.type == MotionNotify && !g_mcap && ovl_modal())
      ovl_mouse(e.xmotion.x, e.xmotion.y, g_ww, g_wh, 0, 0);
    else if(e.type == MotionNotify && g_mcap) {
      int dx = e.xmotion.x - g_ww / 2, dy = e.xmotion.y - g_wh / 2;
      if(dx || dy) {
        if(!g_raw_op || g_raw_off) {
          g_mdx += dx;
          g_mdy += dy;
          jcms_mouse(dx, dy);
        }
        g_mstat.ptr += abs(dx) + abs(dy);
        g_mstat.ptr_n++;
        mouse_center(); /* (with raw motion too: the pointer stays in the window) */
      }
    } else if(e.type == ConfigureNotify) {
      int w = e.xconfigure.width > 0 ? e.xconfigure.width : 1, h = e.xconfigure.height > 0 ? e.xconfigure.height : 1;
      /* a new size tells the Vulkan side, as WM_SIZE does on Windows: NVIDIA's X11 swapchain does not report itself out of date when the
         window grows, so Super+F (the window manager's fullscreen) kept presenting the old size, shown black at 1 frame a second (2026-12-06) */
      if(w != g_ww || h != g_wh) {
        g_ww = w;
        g_wh = h;
        extern void nvn_window_resized(int, int);
        nvn_window_resized(w, h);
        LOG("window: %dx%d\n", w, h);
      }
    } else if(e.type == ClientMessage && (Atom)e.xclient.data.l[0] == wm_delete) {
      LOG("window: closed by the user\n");
      g_quit = 1;
    }
  }
  u64 k = keys_held, b = k & 0xFFFFull;
  i32 lx = axis(k, 40, 42), ly = axis(k, 43, 41), rx = axis(k, 44, 46), ry = axis(k, 47, 45);
  if(g_mcap && g_raw_op && !g_raw_off) { /* raw motion: whole counts now, the fraction stays for the next poll */
    int wx = (int)g_raw_x, wy = (int)g_raw_y;
    g_raw_x -= wx;
    g_raw_y -= wy;
    g_mdx += wx;
    g_mdy += wy;
    jcms_mouse(wx, wy);
  }
  g_jcms_mouse_on = g_mcap;
  if(g_mcap) mouse_stat(plat_ns(), abs(g_mdx) + abs(g_mdy));
  int raw_now = g_raw_op && !g_raw_off, old_scale = raw_now ? MOUSE_POINTER_PER_RAW : 1;
  if(g_mcap) { /* mouse_camera=native: the game's camera takes the motion while it is the player's (mouse_cam.c) */
    extern int mcam_take(int, int, u32, int, int, int, int);
    /* the native camera's 100%: 2.4 times its degrees a raw count (user-set in Ocarina of Time, 2026-12-28: 20% on raw counts x 12) */
    if(mcam_take(g_mdx, g_mdy, (u32)(b | g_mbtn), rx, ry, raw_now ? g_mouse_sens * MOUSE_POINTER_PER_RAW / 5 : g_mouse_sens / 5, g_mouse_invert)) {
      g_mdx = g_mdy = 0;
      mouse_pan_reset(&g_mpan, plat_ns());
    }
  }
  if(g_mcap && !g_mouse_speed) { /* panning (mouse_pan.h) */
    int x, y;
    if(g_mouse_even)
      mouse_even_read(&g_mpan, g_mdx, g_mdy, g_mouse_sens / 100.0 / (raw_now ? 1 : MOUSE_POINTER_PER_RAW), plat_ns(), &x, &y);
    else
      mouse_pan_read(&g_mpan, g_mdx * old_scale, g_mdy * old_scale, g_mouse_sens / 100.0, plat_ns(), &x, &y);
    g_mdx = g_mdy = 0;
    g_mouse_rx = x;
    g_mouse_ry = y;
    if(g_mouse_rx || g_mouse_ry) {
      rx = (g_mouse_invert & 1) ? -g_mouse_rx : g_mouse_rx;
      ry = (g_mouse_invert & 2) ? -g_mouse_ry : g_mouse_ry;
    }
    b |= g_mbtn;
  } else if(
      g_mcap) { /* mouse_stick=speed, the old scheme: the movement over the last >= 8 ms as a stick deflection, held until the next look */
    u64 now = plat_ns(), elapsed = now - g_mouse_time;
    if(elapsed >= 8000000ull) {
      double sensitivity = 5.0 * pow(250.0, (g_mouse_sens - 10) / 490.0),
             scale = 32767.0 * 500000.0 * sensitivity / (double)elapsed;
      double x = g_mdx * old_scale * scale, y = -g_mdy * old_scale * scale;
      g_mdx = g_mdy = 0;
      g_mouse_rx = (i32)(x > 32767 ? 32767 : x < -32767 ? -32767 : x);
      g_mouse_ry = (i32)(y > 32767 ? 32767 : y < -32767 ? -32767 : y);
      g_mouse_time = now;
    }
    if(g_mouse_rx || g_mouse_ry) {
      rx = (g_mouse_invert & 1) ? -g_mouse_rx : g_mouse_rx;
      ry = (g_mouse_invert & 2) ? -g_mouse_ry : g_mouse_ry;
    }
    b |= g_mbtn;
  }
  pad_layout_update();
  /* b25: the keyboard and mouse play as keyboard_player (default 1); player 1 also gets seat 0's controller, as before */
  u64 kb = b;
  i32 klx = lx, kly = ly, krx = rx, kry = ry;
  if(kb_player_now() != 1) {
    b = 0;
    lx = ly = rx = ry = 0;
  }
  g_pad_phys = 0;
  pad_poll_seat(0, &b, &lx, &ly, &rx, &ry, &g_motion);
  players_poll(kb, klx, kly, krx, kry);
  if(g_seats_dirty) { /* a controller took a new seat: remembered in the game's ini (main thread) */
    g_seats_dirty = 0;
    char v[SWR_PLAYERS * 73] = "";
    pthread_mutex_lock(&g_padlk);
    for(int s = 0; s < SWR_PLAYERS; s++) {
      if(s) strcat(v, "|");
      strcat(v, g_seat_id[s]);
    }
    pthread_mutex_unlock(&g_padlk);
    extern void ini_set(const char*, const char*);
    ini_set("players", v);
  }
  if(g_tune_dirty) { /* b24: the Controller tuning page changed a controller's tuning */
    g_tune_dirty = 0;
    char v[1000]; /* main.c keeps ini values up to 1023 bytes: whole entries only (pt_format stops before one that does not fit) */
    pthread_mutex_lock(&g_padlk);
    pt_format(g_tune_tab, g_tune_n, v, sizeof v);
    pthread_mutex_unlock(&g_padlk);
    extern void ini_set(const char*, const char*);
    ini_set("pad_tuning", v);
  }
  /* stick-as-button bits 16..23 */
  if(lx < -16000) b |= 1ull << 16;
  if(ly > 16000) b |= 1ull << 17;
  if(lx > 16000) b |= 1ull << 18;
  if(ly < -16000) b |= 1ull << 19;
  if(rx < -16000) b |= 1ull << 20;
  if(ry > 16000) b |= 1ull << 21;
  if(rx > 16000) b |= 1ull << 22;
  if(ry < -16000) b |= 1ull << 23;
  /* test input: --press=hex --press_at=ms, or --script=ms:hex,ms:hex,... */
  u64 el = (plat_ns() - g_start) / 1000000ull;
  {
    static u64 at = ~0ull;
    if(at == ~0ull) {
      const char* e = getenv("SWR_TDUMP_AT");
      at = e ? strtoull(e, NULL, 10) * 1000ull : 0;
    } /* tests: game thread dump at N s */
    if(at && el >= at) {
      static int n;
      const char* ev = getenv("SWR_TDUMP_EVERY");
      at = ev && ++n < 6 ? el + strtoull(ev, NULL, 10) * 1000ull : 0;
      extern void kernel_dump_threads(void);
      kernel_dump_threads();
    }
  }
  if(g_press && el >= g_press_at && el < g_press_at + g_press_len) b |= g_press;
  if(g_script[0]) {
    const char* p = g_script;
    while(*p) {
      u64 t = strtoull(p, (char**)&p, 10);
      if(*p != ':') break;
      p++;
      u64 m = strtoull(p, (char**)&p, 16);
      if(el >= t && el < t + g_press_len) b |= m;
      if(*p == ',') p++;
    }
  }
  if(ovl_modal()) /* b25: every player's controller drives the menu; none of them reaches the game meanwhile */
    for(int s = 1; s < SWR_PLAYERS; s++) {
      b |= g_padx[s].buttons;
      if(!lx && !ly) {
        lx = g_padx[s].lx;
        ly = g_padx[s].ly;
      }
      memset(&g_padx[s], 0, sizeof g_padx[s]);
    }
  ovl_pad(&b, &lx, &ly, &rx, &ry); /* the pause menu or keyboard open: the pad drives it and the game gets nothing */
  g_pad.buttons = b;
  g_pad.lx = lx;
  g_pad.ly = ly;
  g_pad.rx = rx;
  g_pad.ry = ry;
}

void frontend_frame(void) {
  extern u64 gpu_gl_screenshot(const char* path);
  if(g_shot_req) {
    g_shot_req = 0;
    char p[GAME_PATHS_N + 64];
    time_t now = time(NULL);
    struct tm t;
    localtime_r(&now, &t);
    plat_mkdir(g_gp.shots); /* b45: captures/ in the working folder, or the game's Screenshots folder */
    snprintf(p, sizeof p, "%sscreenshot_%04d%02d%02d_%02d%02d%02d", g_gp.shots, t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour,
             t.tm_min, t.tm_sec);
    gpu_gl_screenshot(p);
  }
  u64 el = plat_ns() - g_start;
  if((g_maxframes >= 0 && g_frames >= g_maxframes) || (g_seconds && el >= (u64)g_seconds * 1000000000ull)) {
    u64 h = gpu_gl_screenshot(g_shot[0] ? g_shot : NULL);
    fprintf(stderr, "\nframes=%d hash=%016llx\n", g_frames, (unsigned long long)h);
    extern void save_hints(void);
    save_hints();
    fflush(NULL);
    _exit(0);
  }
}

int backend_glq_ok(void) {
  return 1;
} /* GL calls go through glq */
