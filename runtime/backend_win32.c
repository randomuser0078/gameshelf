/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the GNU Affero General Public License v3.0, see LICENSE.txt and NOTICE.txt.
   Forks and derived works have to keep the credit to SwitchRecomp by MZ Labs and the startup screen. */
/* win32 backend: window, WGL, keyboard, XInput and native Windows joystick input.
   F1 help  F3 screenshot  F4 fps limit  F11 fullscreen  Esc quit */
#include "rt.h"
#include "audio.h"
#include <windows.h>
#include <math.h>
#include <mmsystem.h>  /* timeBeginPeriod (windows.h leaves it out with WIN32_LEAN_AND_MEAN) */
#include "controller_sony_win32.h"
#include "pad_layout.h"
/* Startup splash: broken and disabled in the turbo fork. Build with -DSWR_STARTUP_SPLASH to re-enable. */
#ifdef SWR_STARTUP_SPLASH
#include "splash_img.h"
#endif

static HWND g_hwnd;
static HDC g_hdc;
static HGLRC g_ctx, g_wctx[3];
static volatile int g_wnext;
static volatile int g_ww = 1280, g_wh = 720;
static u64 keys_held;
static int g_fullscreen = 0, g_want_fs = 1;
/* display mode (2026-12-06, ini display_mode, as backend_x11.c): 2 fullscreen (no frame, the whole monitor), 1 borderless window (no frame,
   the monitor's work area: the taskbar stays), 0 windowed. g_fullscreen = (mode 2); fullscreen=0/1 decides when display_mode is not set */
static int g_dmode = 0, g_wmode = 0, g_want_mode = -1;
static WINDOWPLACEMENT g_wp = {sizeof(WINDOWPLACEMENT)};

static int g_seconds = 0;
static char g_shot[1024];
static u64 g_start;
static volatile int g_shot_req;
static char g_script[8192];
static HANDLE g_ready;
static volatile LONG g_mouse_mode, g_mouse_invert, g_mouse_dx, g_mouse_dy;
static volatile LONG g_mouse_sensitivity = 100; /* F1 scale, curved: 10% = 5x, 500% = 1250x */
static int g_controls_open;
static u64 g_mouse_time;
static i32 g_mouse_rx, g_mouse_ry;
#include "mouse_pan.h"
static int g_mouse_speed;
static MousePan g_mpan;   /* ini mouse_stick: pan (default, mouse_pan.h) or speed (the old scheme) */
static void mouse_capture(void) {
  int active = g_mouse_mode && !g_controls_open && GetForegroundWindow() == g_hwnd && !IsIconic(g_hwnd);
  if(active) {
    RECT r;
    GetClientRect(g_hwnd, &r);
    MapWindowPoints(g_hwnd, NULL, (POINT*)&r, 2);
    ClipCursor(&r);
  } else
    ClipCursor(NULL);
  InterlockedExchange(&g_mouse_dx, 0);
  InterlockedExchange(&g_mouse_dy, 0);
}

extern int g_opt_fps;

static int g_ls_mode = 0;
static char g_ls_path[1024];

/* button_layout / button_map (pad_layout.h): every pad path below reports by position, this maps to the guest */
static PadMap g_padmap = {{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15}, PAD_SWITCH, 0};
static char g_pad_layout[32] = "switch", g_pad_buttons[512], g_pad_desc[400];
static volatile int g_pad_dirty = 1;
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

void backend_ini(const char* k, const char* v) {
  if(!strcmp(k, "fullscreen"))
    g_want_fs = atoi(v);
  else if(!strcmp(k, "display_mode"))
    g_want_mode = !strcmp(v, "fullscreen") ? 2 : !strcmp(v, "borderless") ? 1 : !strcmp(v, "windowed") ? 0 : -1;
  else if(!strcmp(k, "lossless_scaling"))
    g_ls_mode = atoi(v);
  else if(!strcmp(k, "lossless_path"))
    strncpy(g_ls_path, v, 1023);
  else if(!strcmp(k, "seconds"))
    g_seconds = atoi(v);
  else if(!strcmp(k, "shot"))
    strncpy(g_shot, v, 1023);
  else if(!strcmp(k, "audio_slowdown"))
    g_opt_audio_slowdown = atoi(v) != 0;
  else if(!strcmp(k, "mouse_right_stick"))
    g_mouse_mode = atoi(v) != 0;
  else if(!strcmp(k, "mouse_sensitivity")) {
    double n = atof(v);
    if(!(n > 0)) n = 1;
    if(n < .1) n = .1;
    if(n > 5) n = 5;
    g_mouse_sensitivity = (LONG)(n * 100 + .5);
  } else if(!strcmp(k, "mouse_invert"))
    g_mouse_invert = atoi(v) & 3;
  else if(!strcmp(k, "mouse_stick"))
    g_mouse_speed = !strcmp(v, "speed");
  else if(!strcmp(k, "mouse_camera")) {
    extern void mcam_set_native(int);
    mcam_set_native(!strcmp(v, "native"));
  } else if(!strcmp(k, "button_layout")) {
    snprintf(g_pad_layout, sizeof g_pad_layout, "%s", v);
    __atomic_store_n(&g_pad_dirty, 1, __ATOMIC_RELEASE);
  } else if(!strcmp(k, "button_map")) {
    snprintf(g_pad_buttons, sizeof g_pad_buttons, "%s", v);
    __atomic_store_n(&g_pad_dirty, 1, __ATOMIC_RELEASE);
  } else if(!strcmp(k, "script"))
    strncpy(g_script, v, 8191);
  else if(!strcmp(k, "renderer")) {   /* opengl (default), vulkan (the NVN layer, runtime/nvn) or eden (edenvk.h) */
    {
      static int set_nvn;
      int nv = !strcmp(v, "vulkan");
#ifdef SWR_HAVE_NVN
      if(nv && !getenv("SWR_GPU")) {
        _putenv("SWR_GPU=nvn");
        if(!getenv("NXRT_GFX")) _putenv("NXRT_GFX=vulkan");
        set_nvn = 1;
      } else if(!nv && set_nvn) {
        _putenv("SWR_GPU=");
        set_nvn = 0;
      }
#else
      if(nv) v = "eden";   /* built without the NVN layer: Eden's renderer */
#endif
    }
    extern int g_edenvk_want;
    static int set_ww;
    g_edenvk_want = !strcmp(v, "eden");
    /* Vulkan needs to know which guest pages the CPU wrote: guest memory gets reserved with write tracking (read before
       mem_init); a later renderer line that isn't vulkan takes it back */
    if(g_edenvk_want) {
      if(!getenv("SWR_WW")) {
        _putenv("SWR_WW=1");
        set_ww = 1;
      }
    } else if(set_ww) {
      _putenv("SWR_WW=");
      set_ww = 0;
    }
  }
}

/* renderer=vulkan: the window the Vulkan surface is made on (2 = Win32) */
int backend_vk_window(void** display, void** surface, int* w, int* h) {
  *display = NULL;
  *surface = (void*)g_hwnd;
  *w = g_ww;
  *h = g_wh;
  return g_hwnd ? 2 : 0;
}

int video_has_gl(void) {
  return 1;
}

void win_fatal_box(const char* msg) {
  const char* e = getenv("SWR_NO_DIALOGS"); /* unattended runs (the check script): the log only, as on Linux (plat_message) */
  if(e && *e && *e != '0') return;
  MessageBoxA(g_hwnd, msg, "SwitchRecomp", MB_OK | MB_ICONERROR);
}

/* ---------------------------------------------------------------- XInput, loaded dynamically */
typedef struct {
  WORD wButtons;
  BYTE bLeftTrigger, bRightTrigger;
  SHORT sThumbLX, sThumbLY, sThumbRX, sThumbRY;
} XGP;

typedef struct {
  DWORD dwPacketNumber;
  XGP Gamepad;
} XST;

typedef DWORD(WINAPI* XGetState)(DWORD, XST*);
static XGetState xget;
static UINT g_joy_id = UINT_MAX;
static JOYCAPSA g_joy_caps;
static u64 g_joy_next_scan;
static int g_pad_source;
static i32 dz(i32 v);

/* ---------------------------------------------------------------- vibration (XInputSetState) */
typedef struct {
  WORD wLeftMotorSpeed, wRightMotorSpeed;
} XVIB;
typedef DWORD(WINAPI* XSetState)(DWORD, XVIB*);
static XSetState xset;
static DWORD g_xuser = (DWORD)~0;                    /* the XInput user index that owns input */
static volatile LONG g_vib_dirty;
static WORD g_vib_left, g_vib_right;
static u64 g_vib_last;
static CRITICAL_SECTION g_vib_lock;
static INIT_ONCE g_vib_once = INIT_ONCE_STATIC_INIT;
static int g_vib_accept, g_controller_shutdown;
static BOOL CALLBACK vibration_init(PINIT_ONCE once, PVOID arg, PVOID* ctx) {
  (void)once;
  (void)arg;
  (void)ctx;
  InitializeCriticalSection(&g_vib_lock);
  return TRUE;
}
static void vibration_lock(void) {
  InitOnceExecuteOnce(&g_vib_once, vibration_init, NULL, NULL);
  EnterCriticalSection(&g_vib_lock);
}
static void controllers_shutdown_locked(void) {
  g_controller_shutdown = 1;
  g_vib_accept = 0;
  sony_close(&g_sony);
  if(xset && g_xuser != (DWORD)~0) {
    XVIB v = {0};
    xset(g_xuser, &v);
  }
  g_xuser = (DWORD)~0;
  g_vib_left = g_vib_right = 0;
}
static void controllers_shutdown(void) {
  vibration_lock();
  controllers_shutdown_locked();
  LeaveCriticalSection(&g_vib_lock);
}
/* immediate exits outside the window thread (fatal(), the NVN renderer's die/exit paths, the crash handler) call this
   before _exit/ExitProcess/TerminateProcess, which skip atexit. bounded: if another thread holds the controller lock
   (possibly the crashing one) it gives up after ~200 ms instead of hanging the exit. */
void backend_controller_shutdown(void) {
  InitOnceExecuteOnce(&g_vib_once, vibration_init, NULL, NULL);
  for(int i = 0; i < 200; i++) {
    if(TryEnterCriticalSection(&g_vib_lock)) {
      controllers_shutdown_locked();
      LeaveCriticalSection(&g_vib_lock);
      return;
    }
    Sleep(1);
  }
}

static void xinput_load(void) {
  vibration_lock();
  LeaveCriticalSection(&g_vib_lock);
  atexit(controllers_shutdown);
  const char* dl[] = {"xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll"};
  for(int i = 0; i < 3 && !xget; i++) {
    HMODULE h = LoadLibraryA(dl[i]);
    if(h) {
      xget = (XGetState)GetProcAddress(h, "XInputGetState");
      if(!xset) xset = (XSetState)GetProcAddress(h, "XInputSetState");
      if(xget) break;
    }
  }
}

void backend_vibration_set(float low, float high) {
  if(!isfinite(low) || low < 0) low = 0;
  if(low > 1) low = 1;
  if(!isfinite(high) || high < 0) high = 0;
  if(high > 1) high = 1;
  WORD l = (WORD)(low * 65535.0f + 0.5f), r = (WORD)(high * 65535.0f + 0.5f);
  vibration_lock();
  if(!g_vib_accept || g_controller_shutdown) l = r = 0;
  if(l != g_vib_left || r != g_vib_right) {
    g_vib_left = l;
    g_vib_right = r;
    InterlockedExchange(&g_vib_dirty, 1);
  }
  LeaveCriticalSection(&g_vib_lock);
}

/* a24: the Windows backend reads one controller (players 2-4, b25, are the X11 backend's so far): player 1's rumble goes to it */
void backend_vibration_set_player(int player, float low, float high) {
  if(player == 0) backend_vibration_set(low, high);
}
void backend_vibration_stop(void) {
  vibration_lock();
  if(g_vib_left || g_vib_right) {
    g_vib_left = 0;
    g_vib_right = 0;
    InterlockedExchange(&g_vib_dirty, 1);
  }
  LeaveCriticalSection(&g_vib_lock);
}

/* called from the frontend poll: flushes at most one physical write per frame, stop always goes out immediately */
void hid_vibration_flush(void) {
  vibration_lock();
  int dirty = InterlockedExchange(&g_vib_dirty, 0);
  if(!dirty) {
    LeaveCriticalSection(&g_vib_lock);
    return;
  }
  XVIB v;
  v.wLeftMotorSpeed = g_vib_left;
  v.wRightMotorSpeed = g_vib_right;
  u64 now = plat_ns();
  if((v.wLeftMotorSpeed || v.wRightMotorSpeed) && now - g_vib_last < 15000000ull) {
    InterlockedExchange(&g_vib_dirty, 1);
    LeaveCriticalSection(&g_vib_lock);
    return;
  }
  static int unrouted;
  if(g_sony.h && g_sony.writable && !g_sony.output_failed)
    sony_write(&g_sony, v.wLeftMotorSpeed >> 8, v.wRightMotorSpeed >> 8, 1, 0);
  else if(g_sony.h) {
    if((v.wLeftMotorSpeed || v.wRightMotorSpeed) && unrouted++ < 4)
      LOG("controllers: rumble low=%u high=%u dropped: the Sony controller is %s\n", v.wLeftMotorSpeed, v.wRightMotorSpeed,
          g_sony.writable ? "in output-error state" : "open read-only");
  } else if(xset && g_xuser != (DWORD)~0) {
    DWORD r = xset(g_xuser, &v);
    static int errors;
    if(r && errors++ < 8)
      LOG("controllers: XInput output failed user=%lu error=%lu\n", (unsigned long)g_xuser, (unsigned long)r);
    else if(getenv("SWR_CONTROLLER_TRACE"))
      LOG("controllers: XInput output user=%lu low=%u high=%u status=%lu\n", (unsigned long)g_xuser, v.wLeftMotorSpeed,
          v.wRightMotorSpeed, (unsigned long)r);
  }
  g_vib_last = now;
  LeaveCriticalSection(&g_vib_lock);
}

static i32 joy_axis(DWORD value, DWORD min, DWORD max, int invert) {
  if(max <= min) return 0;
  i64 middle = ((i64)min + max) / 2, span = ((i64)max - min) / 2;
  i64 out = ((i64)value - middle) * 32767 / span;
  if(out > 32767) out = 32767;
  if(out < -32767) out = -32767;
  if(invert) out = -out;
  return (i32)out;
}

static int joy_open(void) {
  JOYINFOEX state;
  memset(&state, 0, sizeof state);
  state.dwSize = sizeof state;
  state.dwFlags = JOY_RETURNALL;
  UINT count = joyGetNumDevs();
  for(UINT id = 0; id < count; id++)
    if(joyGetPosEx(id, &state) == JOYERR_NOERROR) {
      JOYCAPSA caps;
      memset(&caps, 0, sizeof caps);
      if(joyGetDevCapsA(id, &caps, sizeof caps) != JOYERR_NOERROR) continue;
      g_joy_id = id;
      g_joy_caps = caps;
      return 1;
    }
  return 0;
}

/* positional mask (pad_layout.h). WinMM numbers PlayStation face buttons square, cross, circle, triangle, and generic
   DirectInput pads also put the bottom button at 1 and the right one at 2. Sony only swaps the Options/Create order. */
static u64 joy_buttons(DWORD x, int sony) {
  u64 b = 0;
  if(x & (1u << 2)) b |= 1ull << 0;
  if(x & (1u << 1)) b |= 1ull << 1;
  if(x & (1u << 3)) b |= 1ull << 2;
  if(x & (1u << 0)) b |= 1ull << 3;
  if(x & (1u << 10)) b |= 1ull << 4;
  if(x & (1u << 11)) b |= 1ull << 5;
  if(x & (1u << 4)) b |= 1ull << 6;
  if(x & (1u << 5)) b |= 1ull << 7;
  if(x & (1u << 6)) b |= 1ull << 8;
  if(x & (1u << 7)) b |= 1ull << 9;
  if(x & (1u << (sony ? 9 : 8))) b |= 1ull << 10;
  if(x & (1u << (sony ? 8 : 9))) b |= 1ull << 11;
  return b;
}

/* XInput by position like a Switch pad: right (xbox B) = A position, bottom (xbox A) = B, top (Y) = X, left (X) = Y */
static u64 xinput_buttons(WORD x, BYTE lt, BYTE rt) {
  u64 b = 0;
  if(x & 0x2000) b |= 1 << 0;
  if(x & 0x1000) b |= 1 << 1;
  if(x & 0x8000) b |= 1 << 2;
  if(x & 0x4000) b |= 1 << 3;
  if(x & 0x0040) b |= 1 << 4;
  if(x & 0x0080) b |= 1 << 5;
  if(x & 0x0100) b |= 1 << 6;
  if(x & 0x0200) b |= 1 << 7;
  if(lt > 60) b |= 1 << 8;
  if(rt > 60) b |= 1 << 9;
  if(x & 0x0010) b |= 1 << 10;
  if(x & 0x0020) b |= 1 << 11;
  if(x & 0x0004) b |= 1 << 12;
  if(x & 0x0001) b |= 1 << 13;
  if(x & 0x0008) b |= 1 << 14;
  if(x & 0x0002) b |= 1 << 15;
  return b;
}

static int joy_poll(u64* buttons, i32* lx, i32* ly, i32* rx, i32* ry) {
  JOYINFOEX state;
  memset(&state, 0, sizeof state);
  state.dwSize = sizeof state;
  state.dwFlags = JOY_RETURNALL;
  if(g_joy_id == UINT_MAX) {
    u64 now = plat_ns();
    if(now < g_joy_next_scan) return 0;
    g_joy_next_scan = now + 1000000000ull;
    if(!joy_open()) return 0;
  }
  if(joyGetPosEx(g_joy_id, &state) != JOYERR_NOERROR) {
    g_joy_id = UINT_MAX;
    return 0;
  }
  DWORD x = state.dwButtons;
  *buttons |= joy_buttons(x, g_joy_caps.wMid == 0x054c);
  if(state.dwPOV != JOY_POVCENTERED) {
    DWORD pov = state.dwPOV;
    if(pov >= 31500 || pov <= 4500) *buttons |= 1ull << 13;
    if(pov >= 4500 && pov <= 13500) *buttons |= 1ull << 14;
    if(pov >= 13500 && pov <= 22500) *buttons |= 1ull << 15;
    if(pov >= 22500 && pov <= 31500) *buttons |= 1ull << 12;
  }
  i32 left_x = dz(joy_axis(state.dwXpos, g_joy_caps.wXmin, g_joy_caps.wXmax, 0));
  i32 left_y = dz(joy_axis(state.dwYpos, g_joy_caps.wYmin, g_joy_caps.wYmax, 1));
  /* Sony's DirectInput layout exposes the right stick as Z / R and the analog triggers as U / V. */
  i32 right_x = dz(joy_axis(state.dwZpos, g_joy_caps.wZmin, g_joy_caps.wZmax, 0));
  i32 right_y = dz(joy_axis(state.dwRpos, g_joy_caps.wRmin, g_joy_caps.wRmax, 1));
  if(!*lx && !*ly) {
    *lx = left_x;
    *ly = left_y;
  }
  if(!*rx && !*ry) {
    *rx = right_x;
    *ry = right_y;
  }
  return 1;
}

static void pad_source(int source) {
  if(source == g_pad_source) return;
  if(source == 1)
    LOG("controllers: XInput controller connected\n");
  else if(source == 2)
    LOG("controllers: native Windows controller connected (vendor %04x product %04x, %u axes, %u buttons)\n", g_joy_caps.wMid,
        g_joy_caps.wPid, g_joy_caps.wNumAxes, g_joy_caps.wNumButtons);
  else if(source == 3)
    LOG("controllers: player 1 using Sony native-HID (%s, L1/R1=L/R, L3/R3=stick clicks)\n",
        g_padmap.layout == PAD_XBOX ? "xbox layout: Cross=A Circle=B Square=X Triangle=Y"
                                    : "switch layout: Circle=A Cross=B Triangle=X Square=Y");
  else if(g_pad_source)
    LOG("controllers: disconnected\n");
  g_pad_source = source;
}

static void set_display_mode(int m) {
  if(m < 0 || m > 2 || m == g_dmode) return;
  DWORD st = GetWindowLong(g_hwnd, GWL_STYLE);
  if(g_dmode == 0) GetWindowPlacement(g_hwnd, &g_wp);   /* leaving the framed window: where it was, to go back to */
  if(m == 0) {
    SetWindowLong(g_hwnd, GWL_STYLE, st | WS_OVERLAPPEDWINDOW);
    SetWindowPlacement(g_hwnd, &g_wp);
    SetWindowPos(g_hwnd, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
  } else {
    MONITORINFO mi = {sizeof mi};
    if(GetMonitorInfo(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTOPRIMARY), &mi)) {
      RECT r = m == 2 ? mi.rcMonitor : mi.rcWork;
      SetWindowLong(g_hwnd, GWL_STYLE, st & ~WS_OVERLAPPEDWINDOW);
      SetWindowPos(g_hwnd, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    }
  }
  if((m == 2) != (g_dmode == 2)) ShowCursor(m == 2 ? FALSE : TRUE);
  g_dmode = m;
  g_fullscreen = m == 2;
  if(m != 2) g_wmode = m;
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

/* optional: launch the lossless scaling app next to the game (lossless_scaling=1). this path doesn't touch its
   dll, the app just captures our window */
static int file_exists_(const char* p) {
  DWORD a = GetFileAttributesA(p);
  return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static int ls_find(char* out) {
  if(g_ls_path[0] && file_exists_(g_ls_path)) {
    strcpy(out, g_ls_path);
    return 1;
  }
  static char libs[10][600];
  int nl = 0;
  typedef LONG(WINAPI * RGV)(HKEY, LPCSTR, LPCSTR, DWORD, LPDWORD, PVOID, LPDWORD);
  HMODULE a = LoadLibraryA("advapi32.dll");
  RGV rgv = a ? (RGV)GetProcAddress(a, "RegGetValueA") : NULL;
  char sp[600];
  DWORD sz = sizeof sp;
  if(rgv && rgv(HKEY_CURRENT_USER, "Software\\Valve\\Steam", "SteamPath", 0x0000ffff, NULL, sp, &sz) == 0 && sp[0]) {
    strncpy(libs[nl], sp, 599);
    libs[nl][599] = 0;
    nl++;
  }
  strcpy(libs[nl++], "C:\\Program Files (x86)\\Steam");
  strcpy(libs[nl++], "C:\\Program Files\\Steam");
  {
    char vdf[700];
    snprintf(vdf, sizeof vdf, "%s\\steamapps\\libraryfolders.vdf", libs[0]);
    FILE* f = fopen(vdf, "r");
    if(f) {
      char ln[800];
      while(fgets(ln, sizeof ln, f) && nl < 10) {
        char* p = strstr(ln, "\"path\"");
        if(!p) continue;
        p = strchr(p + 6, '"');
        if(!p) continue;
        p++;
        char* e = strchr(p, '"');
        if(!e) continue;
        *e = 0;
        int k = 0;
        for(char* q = p; *q && k < 599; q++) {
          if(q[0] == '\\' && q[1] == '\\') q++;
          libs[nl][k++] = *q;
        }
        libs[nl][k] = 0;
        nl++;
      }
      fclose(f);
    }
  }
  for(int i = 0; i < nl; i++) {
    char c[800];
    snprintf(c, sizeof c, "%s\\steamapps\\common\\Lossless Scaling\\LosslessScaling.exe", libs[i]);
    for(char* q = c; *q; q++)
      if(*q == '/') *q = '\\';
    if(file_exists_(c)) {
      strcpy(out, c);
      return 1;
    }
  }
  return 0;
}

static void ls_launch(void) {
  if(!g_ls_mode) return;
  if(FindWindowA(NULL, "Lossless Scaling")) {
    LOG("lossless scaling: already running\n");
    return;
  }
  char p[1024];
  if(!ls_find(p)) {
    LOG("lossless scaling: not found (install it from Steam, or set lossless_path=C:\\...\\LosslessScaling.exe in the .ini)\n");
    return;
  }
  char dir[1024];
  strcpy(dir, p);
  char* sl = strrchr(dir, '\\');
  if(sl) *sl = 0;
  STARTUPINFOA si;
  memset(&si, 0, sizeof si);
  si.cb = sizeof si;
  si.dwFlags = STARTF_USESHOWWINDOW;
  si.wShowWindow = SW_SHOWMINNOACTIVE;
  PROCESS_INFORMATION pi;
  if(CreateProcessA(p, NULL, NULL, NULL, FALSE, 0, NULL, dir, &si, &pi)) {
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    LOG("lossless scaling: started (%s)\n", p);
  } else
    LOG("lossless scaling: could not open %s (error %lu)\n", p, (unsigned long)GetLastError());
  SetForegroundWindow(g_hwnd);
}

/* window title update for lsfg on/off, posted from the GPU thread */
static char g_title[256];

void backend_lsfg_state(int on, int mult) {
  if(g_hwnd) PostMessageA(g_hwnd, WM_APP + 7, (WPARAM)on, (LPARAM)mult);
}

/* F7 recording state in the title bar */
volatile int g_rec_toggle;

void backend_rec_state(int on) {
  if(g_hwnd) PostMessageA(g_hwnd, WM_APP + 8, (WPARAM)on, 0);
}

/* F1: controls and the mouse/audio options, drawn like the recompiler's settings page (same colors and layout: light
   gray page, rows with the value in cyan, cyan frame on the selected row, button hints at the bottom). the options
   get saved in the game's ini */
#define CW_W 760
#define CW_H 620
#define CW_ROW 46
#define CW_LIST_Y 84
#define CW_NOPT 4
static const char* inversion_names[] = {"Normal", "Left / right inverted", "Up / down inverted", "Both inverted"};
static const char* const cw_keys[][2] = {{"D-Pad", "Arrows"},
                                         {"Left stick", "W A S D"},
                                         {"Right stick", "I J K L (or the mouse)"},
                                         {"A  B  X  Y", "X/Space  Z  C  V"},
                                         {"L  R  ZL  ZR", "Q  E  1  3"},
                                         {"+  -", "Enter  Backspace"},
                                         {"Controller", "Xbox / Sony / WinMM"}};
static const char* const cw_fkeys[][2] = {{"F1", "This page"},        {"F3", "Screenshot"},    {"F4", "FPS limit on/off"},
                                          {"F5", "Diagnostic trace"}, {"F7", "Record video"},  {"F8", "Full resolution capture"},
                                          {"F11", "Fullscreen"},      {"Esc", "Quit the game"}};
static int cw_sel;
static HFONT cw_font(int px, int weight) {
  return CreateFontA(-px, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                     DEFAULT_PITCH, "Segoe UI");
}
static void cw_value(int i, char* o, size_t n) {
  switch(i) {
    case 0: snprintf(o, n, "%s", g_mouse_mode ? "Mouse" : "I J K L keys"); break;
    case 1: snprintf(o, n, "%s", inversion_names[g_mouse_invert & 3]); break;
    case 2:
      snprintf(o, n, "%s%ld%%%s", g_mouse_sensitivity > 10 ? "<  " : "", g_mouse_sensitivity,
               g_mouse_sensitivity < 500 ? "  >" : "");
      break;
    default: snprintf(o, n, "%s", g_opt_audio_slowdown ? "On" : "Off");
  }
}
static void cw_change(int i, int dir) {
  extern void ini_set(const char*, const char*);
  char value[8];
  if(i == 0) {
    g_mouse_mode = !g_mouse_mode;
    snprintf(value, sizeof value, "%ld", g_mouse_mode);
    ini_set("mouse_right_stick", value);
  } else if(i == 1) {
    g_mouse_invert = (g_mouse_invert + (dir < 0 ? 3 : 1)) & 3;
    snprintf(value, sizeof value, "%ld", g_mouse_invert);
    ini_set("mouse_invert", value);
  } else if(i == 2) {
    LONG n = dir == 0 ? 100 : g_mouse_sensitivity + dir * 10;
    if(n < 10) n = 10;
    if(n > 500) n = 500;
    g_mouse_sensitivity = n;
    snprintf(value, sizeof value, "%.2f", n / 100.0);
    ini_set("mouse_sensitivity", value);
  } else {
    g_opt_audio_slowdown = !g_opt_audio_slowdown;
    ini_set("audio_slowdown", g_opt_audio_slowdown ? "1" : "0");
  }
}
static void cw_rect(HDC dc, int x, int y, int w, int h, COLORREF c) {
  RECT r = {x, y, x + w, y + h};
  HBRUSH b = CreateSolidBrush(c);
  FillRect(dc, &r, b);
  DeleteObject(b);
}
static void cw_text(HDC dc, HFONT f, const char* t, int x, int y, int w, int h, UINT fmt, COLORREF c) {
  RECT r = {x, y, x + w, y + h};
  SelectObject(dc, f);
  SetTextColor(dc, c);
  DrawTextA(dc, t, -1, &r, fmt | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
}
/* a round button hint like the recompiler's bottom bar: dark circle with the letter, then the action */
static int cw_hint(HDC dc, HFONT fl, HFONT ft, int right, int y, const char* key, const char* what) {
  SIZE sz;
  SelectObject(dc, ft);
  GetTextExtentPoint32A(dc, what, (int)strlen(what), &sz);
  int x = right - sz.cx;
  cw_text(dc, ft, what, x, y - 16, sz.cx + 2, 32, DT_LEFT, RGB(45, 45, 45));
  HBRUSH b = CreateSolidBrush(RGB(45, 45, 45));
  HPEN pn = (HPEN)GetStockObject(NULL_PEN);
  SelectObject(dc, b);
  SelectObject(dc, pn);
  int cx = x - 24;
  Ellipse(dc, cx - 14, y - 14, cx + 15, y + 15);
  DeleteObject(b);
  cw_text(dc, fl, key, cx - 14, y - 15, 29, 29, DT_CENTER, RGB(255, 255, 255));
  return cx - 30;
}
static void cw_paint(HWND h) {
  PAINTSTRUCT ps;
  HDC wdc = BeginPaint(h, &ps);
  HDC dc = CreateCompatibleDC(wdc);
  HBITMAP bm = CreateCompatibleBitmap(wdc, CW_W, CW_H);
  HGDIOBJ obm = SelectObject(dc, bm);
  SetBkMode(dc, TRANSPARENT);
  HFONT fh = cw_font(30, FW_NORMAL), fb = cw_font(21, FW_NORMAL), fs = cw_font(17, FW_NORMAL), fk = cw_font(16, FW_SEMIBOLD);
  const COLORREF bg = RGB(235, 235, 235), text = RGB(45, 45, 45), dim = RGB(130, 130, 130), accent = RGB(8, 175, 200),
                 sep = RGB(205, 205, 205);
  cw_rect(dc, 0, 0, CW_W, CW_H, bg);
  cw_text(dc, fh, "Controls", 40, 18, 500, 48, DT_LEFT, text);
  cw_rect(dc, 20, 66, CW_W - 40, 1, text);
  static const char* const names[CW_NOPT] = {"Right stick", "Mouse direction", "Mouse sensitivity", "Smooth audio slowdown"};
  for(int i = 0; i < CW_NOPT; i++) {
    int y = CW_LIST_Y + i * CW_ROW;
    char v[64];
    cw_value(i, v, sizeof v);
    if(i) cw_rect(dc, 40, y, CW_W - 80, 1, sep);
    cw_text(dc, fb, names[i], 64, y, 360, CW_ROW, DT_LEFT, text);
    cw_text(dc, fb, v, CW_W - 380, y, 316, CW_ROW, DT_RIGHT, accent);
  }
  { /* the selected row: cyan frame with round corners, like the recompiler's cursor */
    int y = CW_LIST_Y + cw_sel * CW_ROW;
    HPEN pn = CreatePen(PS_SOLID, 4, accent);
    SelectObject(dc, pn);
    SelectObject(dc, GetStockObject(NULL_BRUSH));
    RoundRect(dc, 38, y - 1, CW_W - 38, y + CW_ROW + 2, 10, 10);
    DeleteObject(pn);
  }
  int ky = CW_LIST_Y + CW_NOPT * CW_ROW + 22;
  cw_text(dc, fs, "KEYBOARD", 64, ky, 300, 24, DT_LEFT, dim);
  cw_text(dc, fs, "KEYS", 410, ky, 300, 24, DT_LEFT, dim);
  for(int i = 0; i < 7; i++) {
    int y = ky + 28 + i * 28;
    cw_text(dc, fs, cw_keys[i][0], 64, y, 120, 28, DT_LEFT, text);
    cw_text(dc, fs, cw_keys[i][1], 170, y, 220, 28, DT_LEFT, accent);
  }
  for(int i = 0; i < 8; i++) {
    int y = ky + 28 + i * 28;
    cw_text(dc, fs, cw_fkeys[i][0], 410, y, 50, 28, DT_LEFT, accent);
    cw_text(dc, fs, cw_fkeys[i][1], 460, y, 260, 28, DT_LEFT, text);
  }
  cw_rect(dc, 30, CW_H - 60, CW_W - 60, 1, text);
  int x = cw_hint(dc, fk, fb, CW_W - 40, CW_H - 30, "A", "Change");
  cw_hint(dc, fk, fb, x - 20, CW_H - 30, "B", "Back");
  cw_text(dc, fs, "Esc or F1: back to the game", 40, CW_H - 46, 300, 32, DT_LEFT, dim);
  BitBlt(wdc, 0, 0, CW_W, CW_H, dc, 0, 0, SRCCOPY);
  DeleteObject(fh);
  DeleteObject(fb);
  DeleteObject(fs);
  DeleteObject(fk);
  SelectObject(dc, obm);
  DeleteObject(bm);
  DeleteDC(dc);
  EndPaint(h, &ps);
}
static LRESULT CALLBACK controls_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
  switch(m) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: cw_paint(h); return 0;
    case WM_KEYDOWN:
      if(w == VK_ESCAPE || w == VK_F1 || w == VK_BACK || w == 'Z') {
        DestroyWindow(h);
        return 0;
      }
      if(w == VK_UP || w == 'W') {
        if(cw_sel > 0) cw_sel--;
      } else if(w == VK_DOWN || w == 'S') {
        if(cw_sel < CW_NOPT - 1) cw_sel++;
      } else if(w == VK_LEFT || w == 'A')
        cw_change(cw_sel, -1);
      else if(w == VK_RIGHT || w == 'D' || w == VK_RETURN || w == VK_SPACE || w == 'X')
        cw_change(cw_sel, +1);
      else if(w == 'R' && cw_sel == 2)
        cw_change(2, 0);
      InvalidateRect(h, NULL, FALSE);
      return 0;
    case WM_MOUSEMOVE:
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN: {
      int x = (short)LOWORD(l), y = (short)HIWORD(l), i = (y - CW_LIST_Y) / CW_ROW;
      if(y >= CW_LIST_Y && i >= 0 && i < CW_NOPT && x >= 38 && x < CW_W - 38) {
        if(i != cw_sel) {
          cw_sel = i;
          InvalidateRect(h, NULL, FALSE);
        }
        /* sensitivity: the left half lowers it, the right half raises it */
        if(m != WM_MOUSEMOVE) {
          cw_change(i, m == WM_RBUTTONDOWN ? -1 : i == 2 && x < CW_W / 2 ? -1 : +1);
          InvalidateRect(h, NULL, FALSE);
        }
      } else if(m == WM_LBUTTONDOWN && y > CW_H - 60)
        DestroyWindow(h);
      return 0;
    }
    case WM_CLOSE: DestroyWindow(h); return 0;
  }
  return DefWindowProcA(h, m, w, l);
}
static void show_controls(void) {
  int fs = g_fullscreen;
  g_controls_open = 1;
  keys_held = 0;
  mouse_capture();
  if(fs) set_fullscreen(0);
  HINSTANCE hi = GetModuleHandle(NULL);
  WNDCLASSA wc = {0};
  wc.lpfnWndProc = controls_proc;
  wc.hInstance = hi;
  wc.hCursor = LoadCursor(NULL, IDC_ARROW);
  wc.hbrBackground = NULL;
  wc.lpszClassName = "SwitchRecompControls";
  RegisterClassA(&wc);
  RECT parent;
  GetWindowRect(g_hwnd, &parent);
  RECT r = {0, 0, CW_W, CW_H};
  AdjustWindowRect(&r, WS_CAPTION | WS_SYSMENU, FALSE);
  int ww = r.right - r.left, wh = r.bottom - r.top, x = (parent.left + parent.right - ww) / 2,
      y = (parent.top + parent.bottom - wh) / 2;
  if(x < 0) x = 0;
  if(y < 0) y = 0;
  HWND h =
      CreateWindowA(wc.lpszClassName, "SwitchRecomp - Controls", WS_CAPTION | WS_SYSMENU, x, y, ww, wh, g_hwnd, NULL, hi, NULL);
  EnableWindow(g_hwnd, FALSE);
  ShowWindow(h, SW_SHOW);
  SetFocus(h);
  MSG msg;
  while(IsWindow(h) && GetMessageA(&msg, NULL, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageA(&msg);
  }
  EnableWindow(g_hwnd, TRUE);
  SetForegroundWindow(g_hwnd);
  if(fs) set_fullscreen(1);
  g_controls_open = 0;
  keys_held = 0;
  mouse_capture();
}
static u64 keymap(WPARAM k) {
  switch(k) {
    case 'X':
    case VK_SPACE: return 1ull << 0;
    case 'Z': return 1ull << 1;
    case 'C': return 1ull << 2;
    case 'V': return 1ull << 3;
    case 'Q': return 1ull << 6;
    case 'E': return 1ull << 7;
    case '1': return 1ull << 8;
    case '3': return 1ull << 9;
    case VK_RETURN: return 1ull << 10;
    case VK_BACK: return 1ull << 11;
    case VK_LEFT: return 1ull << 12;
    case VK_UP: return 1ull << 13;
    case VK_RIGHT: return 1ull << 14;
    case VK_DOWN: return 1ull << 15;
    /* stick keys, turned into axes later */
    case 'A': return 1ull << 40;
    case 'W': return 1ull << 41;
    case 'D': return 1ull << 42;
    case 'S': return 1ull << 43;
    case 'J': return 1ull << 44;
    case 'I': return 1ull << 45;
    case 'L': return 1ull << 46;
    case 'K': return 1ull << 47;
  }
  return 0;
}

#ifdef SWR_STARTUP_SPLASH
static u8* g_startup_px;
static void startup_end(void) {
  free(g_startup_px);
  g_startup_px = NULL;
}
#else
static void startup_end(void) {}
#endif
static void startup_paint(HWND h) {
  PAINTSTRUCT ps;
  HDC dc = BeginPaint(h, &ps);
#ifdef SWR_STARTUP_SPLASH
  if(g_startup_px) {
    RECT r;
    GetClientRect(h, &r);
    FillRect(dc, &r, (HBRUSH)GetStockObject(BLACK_BRUSH));
    struct {
      BITMAPINFOHEADER hdr;
      RGBQUAD colors[256];
    } bi = {0};
    bi.hdr.biSize = sizeof bi.hdr;
    bi.hdr.biWidth = SPLASH_W;
    bi.hdr.biHeight = -SPLASH_H;
    bi.hdr.biPlanes = 1;
    bi.hdr.biBitCount = 8;
    bi.hdr.biCompression = BI_RGB;
    bi.hdr.biClrUsed = 256;
    for(int i = 0; i < 256; i++) bi.colors[i].rgbRed = bi.colors[i].rgbGreen = bi.colors[i].rgbBlue = (BYTE)i;
    int ww = r.right, wh = r.bottom, dw = ww, dh = ww * SPLASH_H / SPLASH_W;
    if(dh > wh) {
      dh = wh;
      dw = wh * SPLASH_W / SPLASH_H;
    }
    SetStretchBltMode(dc, HALFTONE);
    SetBrushOrgEx(dc, 0, 0, NULL);
    StretchDIBits(dc, (ww - dw) / 2, (wh - dh) / 2, dw, dh, 0, 0, SPLASH_W, SPLASH_H, g_startup_px, (BITMAPINFO*)&bi,
                  DIB_RGB_COLORS, SRCCOPY);
  }
#else
  {
    RECT r;
    GetClientRect(h, &r);
    FillRect(dc, &r, (HBRUSH)GetStockObject(BLACK_BRUSH));
  }
#endif
  EndPaint(h, &ps);
}

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
  switch(m) {
    case WM_PAINT: startup_paint(h); return 0;
    case WM_ERASEBKGND: return 1; /* the startup painter or renderer owns the whole client area */
    case WM_APP + 9: startup_end(); return 0; /* retire GDI before renderer handoff */
    case WM_CLOSE:
      LOG("window: closed by the user or the system\n");
      controllers_shutdown();
      g_quit = 1;
      return 0;
    case WM_ENDSESSION:
      if(w) controllers_shutdown();
      break;
    case WM_QUERYENDSESSION: LOG("window: Windows is logging off / shutting down\n"); break;
    case WM_POWERBROADCAST:
      if(w == PBT_APMSUSPEND)
        LOG("window: the PC is going to sleep\n");
      else if(w == PBT_APMRESUMEAUTOMATIC)
        LOG("window: the PC resumed from sleep\n");
      break;
    case WM_MOVE: mouse_capture(); break;
    case WM_SETFOCUS: mouse_capture(); return 0;
    case WM_SIZE:
      mouse_capture();
      g_ww = LOWORD(l);
      g_wh = HIWORD(l);
      if(g_ww < 1) g_ww = 1;
      if(g_wh < 1) g_wh = 1;
      {
        extern void nvn_window_resized(int, int);
        nvn_window_resized(g_ww, g_wh);
      }
      return 0;
    case WM_SYSKEYDOWN:
      if(w == VK_RETURN) {
        if(!(l & (1 << 30))) toggle_fullscreen();
        return 0;
      }
      if(w == VK_F4) break; /* let Alt+F4 through */
  /* fallthrough */
    case WM_KEYDOWN:
      /* a held key auto repeats (bit 30), the one shot actions below only fire on the first press or holding F7
       would start and stop the recording every frame */
      if((l & (1 << 30)) &&
         (w == VK_ESCAPE || w == VK_F1 || w == VK_F3 || w == VK_F4 || w == VK_F5 || w == VK_F7 || w == VK_F8 || w == VK_F11))
        return 0;
      if(w == VK_ESCAPE) {
        controllers_shutdown();
        g_quit = 1;
        return 0;
      }
      if(w == VK_F11) {
        toggle_fullscreen();
        return 0;
      }
      if(w == VK_F1) {
        show_controls();
        return 0;
      }
      if(w == VK_F3) {
        g_shot_req = 1;
        return 0;
      }
      if(w == VK_F7) {
        g_rec_toggle = 1;
        return 0;
      }
      if(w == VK_F8) {
        extern volatile int g_shot8_req;
        g_shot8_req = 1;
        return 0;
      }
      if(w == VK_F5) {
        extern void gpu_gl_dump_rts(void);
        extern void kernel_dump_threads(void);
        extern __thread FILE* g_log_redirect;
        CreateDirectoryA("captures", NULL);
        FILE* f = fopen("captures/threads.txt", "w");   /* written next to the trace */
        if(f) {
          g_log_redirect = f;
          kernel_dump_threads();
          g_log_redirect = NULL;
          fclose(f);
        }
        kernel_dump_threads();
        gpu_gl_dump_rts();
        return 0;
      }
      if(w == VK_F4) {
        g_opt_fps = g_opt_fps == 0 ? 1 : 0;
        char t[64];
        snprintf(t, sizeof t, "FPS limit: %s", g_opt_fps == 0 ? "unlimited" : "60");
        SetWindowTextA(h, t);
        {
          extern void ini_set(const char*, const char*);
          char v[8];
          snprintf(v, sizeof v, "%d", g_opt_fps);
          ini_set("fps_limit", v);
        }
        return 0;
      }
      keys_held |= keymap(w);
      return 0;
    case WM_SYSKEYUP:
    case WM_KEYUP: keys_held &= ~keymap(w); return 0;
    case WM_KILLFOCUS:
      keys_held = 0;
      ClipCursor(NULL);
      InterlockedExchange(&g_mouse_dx, 0);
      InterlockedExchange(&g_mouse_dy, 0);
      return 0;
    case WM_INPUT: {
      RAWINPUT raw;
      UINT size = sizeof raw;
      if(g_mouse_mode && !g_controls_open && GetForegroundWindow() == h &&
         GetRawInputData((HRAWINPUT)l, RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER)) == sizeof raw &&
         raw.header.dwType == RIM_TYPEMOUSE && !(raw.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) {
        InterlockedExchangeAdd(&g_mouse_dx, raw.data.mouse.lLastX);
        InterlockedExchangeAdd(&g_mouse_dy, raw.data.mouse.lLastY);
      }
      break;
    }
    case WM_APP + 8: {
      char t[300];
      if(w)
        snprintf(t, sizeof t, "%s  |  RECORDING (F7 to stop)", g_title);
      else
        snprintf(t, sizeof t, "%s  |  Video saved in the recordings folder", g_title);
      SetWindowTextA(h, t);
      return 0;
    }
    case WM_APP + 7: {
      char t[160];
      if(w)
        snprintf(t, sizeof t, "%s  |  LSFG ON x%d (frame generation)", g_title, (int)l);
      else
        snprintf(t, sizeof t, "%s  |  LSFG standby", g_title);
      SetWindowTextA(h, t);
      return 0;
    }
    case WM_SETCURSOR:
      if((g_fullscreen || (g_mouse_mode && !g_controls_open && GetForegroundWindow() == h)) && LOWORD(l) == HTCLIENT) {
        SetCursor(NULL);
        return TRUE;
      }
      break;
  }
  return DefWindowProcA(h, m, w, l);
}

static char g_title[256];

/* window + message pump on their own thread so nothing stalls them */
static void win_thread(void* arg) {
  (void)arg;
  HINSTANCE hi = GetModuleHandle(NULL);
  WNDCLASSA wc = {0};
  wc.style = CS_OWNDC;
  wc.lpfnWndProc = wndproc;
  wc.hInstance = hi;
  wc.hCursor = LoadCursor(NULL, IDC_ARROW);
  wc.hIcon = LoadIcon(hi, MAKEINTRESOURCE(1));
  if(!wc.hIcon) wc.hIcon = LoadIcon(NULL, IDI_APPLICATION);
  wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
  wc.lpszClassName = "SwitchRecompWnd";
  RegisterClassA(&wc);
  RECT r = {0, 0, 1280, 720};
  AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
#ifdef SWR_STARTUP_SPLASH
  g_startup_px = malloc(SPLASH_W * SPLASH_H);
  if(!g_startup_px) fatal("Could not allocate the startup screen.");
  splash_unpack(g_startup_px);
#endif
  g_hwnd = CreateWindowA("SwitchRecompWnd", g_title, WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT,
                         r.right - r.left, r.bottom - r.top, NULL, NULL, hi, NULL);
  UpdateWindow(g_hwnd);
  RAWINPUTDEVICE rid = {1, 2, 0, g_hwnd};
  RegisterRawInputDevices(&rid, 1, sizeof rid);
  g_hdc = GetDC(g_hwnd);
  PIXELFORMATDESCRIPTOR pfd = {sizeof pfd, 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, PFD_TYPE_RGBA, 32};
  pfd.cDepthBits = 24;
  pfd.cStencilBits = 8;
  pfd.iLayerType = PFD_MAIN_PLANE;
  SetPixelFormat(g_hdc, ChoosePixelFormat(g_hdc, &pfd), &pfd);
  set_display_mode(g_want_mode >= 0 ? g_want_mode : g_want_fs ? 2 : 0);
  RedrawWindow(g_hwnd, NULL, NULL, RDW_INVALIDATE | RDW_UPDATENOW);
  ls_launch();
  mouse_capture();
  SetEvent(g_ready);
  MSG msg;
  while(GetMessageA(&msg, NULL, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageA(&msg);
  }
  controllers_shutdown();
  g_quit = 1;
}

void video_init(const char* title) {
  snprintf(g_title, sizeof g_title, "%s - SwitchRecomp  (F1 help)", title);
  xinput_load();
  timeBeginPeriod(1);
  pad_layout_update();
  g_ready = CreateEventA(NULL, TRUE, FALSE, NULL);
  _beginthread(win_thread, 1 << 20, NULL);
  WaitForSingleObject(g_ready, INFINITE);
  g_start = plat_ns();
  if(getenv("SWR_REC")) g_rec_toggle = 1;
  { /* under proton the driver is mesa, glthread has to be turned on from the steam launch options */
    HMODULE nt = GetModuleHandleA("ntdll.dll");
    if(nt && GetProcAddress(nt, "wine_get_version"))
      LOG("Proton/Wine detected: for more FPS put   mesa_glthread=true %%command%%   in the game's Steam launch options (moves the OpenGL driver work to another core)\n");
  }
  {
    extern int g_gpu_nvn;
    extern void nvn_window_set(void*);
    /* the window thread keeps pumping while native Vulkan's notice is visible. OpenGL has splash_play(1.0) when SWR_STARTUP_SPLASH is built in. */
    if(g_gpu_nvn) Sleep(1000);
    SendMessageA(g_hwnd, WM_APP + 9, 0, 0);
    if(g_gpu_nvn) {
      nvn_window_set(g_hwnd);
      return;
    }
  }
  extern void gpu_gl_start(void);
  gpu_gl_start();
}

/* ---------------------------------------------------------------- GL, GPU thread */
typedef HGLRC(WINAPI* CCA)(HDC, HGLRC, const int*);
typedef BOOL(WINAPI* SWI)(int);

int backend_gl_create(void) {
  HGLRC tmp = wglCreateContext(g_hdc);
  if(!tmp) return 0;
  wglMakeCurrent(g_hdc, tmp);
  CCA cca = (CCA)wglGetProcAddress("wglCreateContextAttribsARB");
  static const int vers[4][2] = {{4, 6}, {4, 5}, {4, 4}, {4, 3}};
  for(int i = 0; i < 4 && !g_ctx && cca; i++) {
    int ca[] = {0x2091, vers[i][0], 0x2092, vers[i][1], 0x9126, 0x00000001, 0};
    g_ctx = cca(g_hdc, NULL, ca);
    if(g_ctx)
      for(int k = 0; k < 3; k++) g_wctx[k] = cca(g_hdc, g_ctx, ca);
  }   /* shared contexts for the shader compile threads */
  wglMakeCurrent(NULL, NULL);
  wglDeleteContext(tmp);
  if(!g_ctx) {
    fatal("Your graphics card does not support OpenGL 4.3.\nPlease update your GPU driver.");
    return 0;
  }
  wglMakeCurrent(g_hdc, g_ctx);
  SWI si = (SWI)wglGetProcAddress("wglSwapIntervalEXT");
  extern int g_opt_vsync;
  if(si) si(g_opt_vsync ? 1 : 0);
  return 1;
}

void* backend_gl_proc(const char* n) {
  void* p = (void*)wglGetProcAddress(n);
  if(!p || p == (void*)1 || p == (void*)2 || p == (void*)3 || p == (void*)-1) {
    static HMODULE gl;
    if(!gl) gl = LoadLibraryA("opengl32.dll");
    p = (void*)GetProcAddress(gl, n);
  }
  return p;
}

void backend_gl_swap(void) {
  SwapBuffers(g_hdc);
}

/* each compile thread takes the next shared context */
int backend_gl_worker_current(void) {
  int k = __atomic_fetch_add(&g_wnext, 1, __ATOMIC_ACQ_REL);
  return k < 3 && g_wctx[k] && wglMakeCurrent(g_hdc, g_wctx[k]);
}

void backend_window_size(int* w, int* h) {
  *w = g_ww;
  *h = g_wh;
}

void video_present_rgba(const u32* px, int w, int h, int stride) {
  extern void gpu_gl_present_cpu(const u32*, int, int, int);
  gpu_gl_present_cpu(px, w, h, stride);
}

static i32 axis(u64 b, int neg, int pos) {
  return ((b >> pos) & 1 ? 32767 : 0) - ((b >> neg) & 1 ? 32767 : 0);
}

static i32 dz(i32 v) {
  return (v > -7000 && v < 7000) ? 0 : v;
}

/* opt-in test input, independent of window focus like --script. the caller waits for the id acknowledgement
   and the hold to finish before sending another request. no key messages or foreground-window changes. */
static u64 probe_buttons(void) {
  static int init;
  static const char* path;
  static u64 next, until, held;
  if(!init) {
    path = getenv("SWR_INPUT_FILE");
    init = 1;
  }
  if(!path || !*path) return 0;
  u64 now = plat_ns();
  if(now >= next && now >= until) {
    next = now + 10000000ull;
    FILE* f = fopen(path, "rb");
    if(f) {
      char id[64] = {0};
      unsigned long long mask = 0;
      unsigned ms = 0;
      int n = fscanf(f, "%63s %llx %u", id, &mask, &ms);
      fclose(f);
      if(n == 3 && ms > 0 && ms <= 10000 && !(mask & ~0xffffull)) {
        held = mask;
        until = now + (u64)ms * 1000000ull;
        LOG("input probe: id=%s buttons=%llx hold=%u ms\n", id, mask, ms);
        char ack[1100];
        snprintf(ack, sizeof ack, "%s.ack", path);
        remove(path);
        f = fopen(ack, "wb");
        if(f) {
          fprintf(f, "%s\n", id);
          fclose(f);
        }
      } else {
        LOG("input probe: invalid request\n");
        remove(path);
      }
    }
  }
  return now < until ? held : 0;
}

void video_poll(void) {
  static int probe_only = -1;
  if(probe_only < 0) probe_only = getenv("SWR_INPUT_FILE") && getenv("SWR_INPUT_EXCLUSIVE") && atoi(getenv("SWR_INPUT_EXCLUSIVE"));
  int focused = !probe_only && GetForegroundWindow() == g_hwnd && !g_controls_open;
  static int background = -1, native = -1, trace = -1;
  if(background < 0) {
    background = getenv("SWR_CONTROLLER_BACKGROUND") && atoi(getenv("SWR_CONTROLLER_BACKGROUND"));
    native = !(getenv("SWR_NO_SONY_HID") && atoi(getenv("SWR_NO_SONY_HID")));
    trace = getenv("SWR_CONTROLLER_TRACE") && atoi(getenv("SWR_CONTROLLER_TRACE"));
  }
  int pad_active = !probe_only && !g_controls_open && (focused || background);
  u64 k = focused ? keys_held : 0, b = k & 0xFFFFull;
  i32 lx = axis(k, 40, 42), ly = axis(k, 43, 41), rx = axis(k, 44, 46), ry = axis(k, 47, 45);
  if(g_mouse_mode) {
    u64 now = plat_ns();
    u64 elapsed = now - g_mouse_time;
    if(!focused) {
      g_mouse_rx = g_mouse_ry = 0;
      g_mouse_time = now;
      mouse_pan_reset(&g_mpan, now);
    } else if(
        !g_mouse_speed) { /* panning (mouse_pan.h); mouse_camera=native: the game's camera takes the motion while it is the player's (mouse_cam.c) */
      LONG dx = InterlockedExchange(&g_mouse_dx, 0), dy = InterlockedExchange(&g_mouse_dy, 0);
      int x, y;
      extern int mcam_take(int, int, u32, int, int, int, int);
      if(mcam_take((int)dx, (int)dy, (u32)b, rx, ry, (int)g_mouse_sensitivity, (int)g_mouse_invert)) {
        dx = dy = 0;
        mouse_pan_reset(&g_mpan, now);
      }
      mouse_pan_read(&g_mpan, (int)dx, (int)dy, g_mouse_sensitivity / 100.0, now, &x, &y);
      g_mouse_rx = x;
      g_mouse_ry = y;
      g_mouse_time = now;
    } else if(elapsed >= 8000000ull) { /* mouse_stick=speed, the old scheme */
      LONG dx = InterlockedExchange(&g_mouse_dx, 0), dy = InterlockedExchange(&g_mouse_dy, 0);
      double sensitivity = 5.0 * pow(250.0, (g_mouse_sensitivity - 10) / 490.0); /* 10% = 5x, 100% ~ 14x, 500% = 1250x */
      double scale = 32767.0 * 500000.0 * sensitivity / (double)elapsed;
      double x = dx * scale, y = -dy * scale;
      g_mouse_rx = (i32)(x > 32767 ? 32767 : x < -32767 ? -32767 : x);
      g_mouse_ry = (i32)(y > 32767 ? 32767 : y < -32767 ? -32767 : y);
      g_mouse_time = now;
    }
    rx = (g_mouse_invert & 1) ? -g_mouse_rx : g_mouse_rx;
    ry = (g_mouse_invert & 2) ? -g_mouse_ry : g_mouse_ry;
  }
  int source = 0;
  DWORD user = (DWORD)~0;
  u64 pb = 0; /* pad buttons by position, mapped once below */
  vibration_lock();
  pad_active = pad_active && !g_controller_shutdown;
  g_vib_accept = pad_active;
  {
    static int active = -1;
    if(active != pad_active) {
      active = pad_active;
      LOG("controllers: input %s (focus=%d background=%d exclusive-probe=%d controls=%d)\n", active ? "enabled" : "suppressed",
          focused, background, probe_only, g_controls_open);
    }
  }
  if(xget && pad_active) {
    for(DWORD i = 0; i < 4; i++) {
      XST s;
      if(xget(i, &s)) continue;
      XGP* g = &s.Gamepad;
      WORD x = g->wButtons;
      user = i;
      pb |= xinput_buttons(x, g->bLeftTrigger, g->bRightTrigger);
      if(!lx && !ly) {
        lx = dz(g->sThumbLX);
        ly = dz(g->sThumbLY);
      }
      if(!rx && !ry) {
        rx = dz(g->sThumbRX);
        ry = dz(g->sThumbRY);
      }
      source = 1;
      break;
    }
  }
  if(!pad_active || source == 1) sony_close(&g_sony);
  if(pad_active && !source && native) {
    static u64 next;
    static unsigned scans;
    if(!g_sony.h && plat_ns() >= next) {
      next = plat_ns() + 1000000000ull;
      if(sony_open(&g_sony, 1, scans++ < 4)) {
        g_vib_left = g_vib_right = 0;
        InterlockedExchange(&g_vib_dirty, 1);
        if(g_sony.writable && g_sony.model == SONY_DS5) sony_write(&g_sony, 0, 0, 0, 1);
      }
    }
    if(sony_poll(&g_sony)) {
      pb |= g_sony.state.buttons;
      if(!lx && !ly) {
        lx = g_sony.state.lx;
        ly = g_sony.state.ly;
      }
      if(!rx && !ry) {
        rx = g_sony.state.rx;
        ry = g_sony.state.ry;
      }
    }
    if(g_sony.h) source = 3;
  }
  if(pad_active && !source && joy_poll(&pb, &lx, &ly, &rx, &ry)) source = 2;
  pad_layout_update();
  b |= pad_map_apply(&g_padmap, pb);
  if(user != g_xuser) {
    if(xset && g_xuser != (DWORD)~0) {
      XVIB zero = {0};
      xset(g_xuser, &zero);
    }
    g_xuser = user;
    g_vib_left = g_vib_right = 0;
    InterlockedExchange(&g_vib_dirty, 1);
  }
  { /* SWR_CONTROLLER_SELFTEST=1: once a rumble-capable pad is active, low motor then high motor for 0.5 s each.
       goes through the same flush/throttle/device-write path as the game's HID vibration requests. */
    static int selftest = -1;
    static u64 start;
    if(selftest < 0) selftest = getenv("SWR_CONTROLLER_SELFTEST") && atoi(getenv("SWR_CONTROLLER_SELFTEST"));
    if(selftest && pad_active && (source == 1 || (source == 3 && g_sony.writable))) {
      u64 now = plat_ns();
      if(!start) {
        start = now;
        LOG("controllers: self-test: lights on, low motor 0.5 s, high motor 0.5 s, stop\n");
      }
      WORD l = 0, r = 0;
      u64 t = now - start;
      if(t < 500000000ull)
        l = 0x8000;
      else if(t < 1000000000ull)
        r = 0x8000;
      else {
        selftest = 0;
        LOG("controllers: self-test finished\n");
      }
      if(l != g_vib_left || r != g_vib_right) {
        g_vib_left = l;
        g_vib_right = r;
        InterlockedExchange(&g_vib_dirty, 1);
      }
    }
  }
  if(!pad_active) backend_vibration_stop();
  if(pad_active) pad_source(source);
  hid_vibration_flush();
  LeaveCriticalSection(&g_vib_lock);
  /* stick-as-button bits 16..23 */
  if(lx < -16000) b |= 1ull << 16;
  if(ly > 16000) b |= 1ull << 17;
  if(lx > 16000) b |= 1ull << 18;
  if(ly < -16000) b |= 1ull << 19;
  if(rx < -16000) b |= 1ull << 20;
  if(ry > 16000) b |= 1ull << 21;
  if(rx > 16000) b |= 1ull << 22;
  if(ry < -16000) b |= 1ull << 23;
  if(g_script[0]) { /* test input like the X11 backend: "ms:hex,ms:hex,..." holds those buttons for 300 ms */
    u64 el = (plat_ns() - g_start) / 1000000ull;
    const char* p = g_script;
    while(*p) {
      u64 t = strtoull(p, (char**)&p, 10);
      if(*p != ':') break;
      p++;
      u64 m = strtoull(p, (char**)&p, 16);
      if(el >= t && el < t + 300) b |= m;
      if(*p == ',') p++;
    }
  }
  g_pad.buttons = b | probe_buttons();
  g_pad.lx = lx;
  g_pad.ly = ly;
  g_pad.rx = rx;
  g_pad.ry = ry;
  if(trace) {
    static u64 last;
    if(last != g_pad.buttons) {
      last = g_pad.buttons;
      LOG("controllers: g_pad buttons=%016llx source=%d focus=%d sticks=%d,%d,%d,%d\n", (unsigned long long)last, source, focused,
          lx, ly, rx, ry);
    }
  }
}

void frontend_frame(void) {
  if(g_quit) controllers_shutdown();
  extern u64 gpu_gl_screenshot(const char* path);
  if(g_shot_req) {
    g_shot_req = 0;
    char p[GAME_PATHS_N + 64];
    SYSTEMTIME t;
    GetLocalTime(&t);
    CreateDirectoryA(g_gp.shots, NULL); /* b45: captures/ in the working folder, or the game's Screenshots folder */
    snprintf(p, sizeof p, "%sscreenshot_%04d%02d%02d_%02d%02d%02d", g_gp.shots, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute,
             t.wSecond);
    gpu_gl_screenshot(p);
  }
  if(g_seconds && plat_ns() - g_start >= (u64)g_seconds * 1000000000ull) {
    u64 h = gpu_gl_screenshot(g_shot[0] ? g_shot : NULL);
    fprintf(stderr, "\nframes=%d hash=%016llx\n", g_frames, (unsigned long long)h);
    extern void save_hints(void);
    save_hints();
    {
      extern void gpu_gl_rec_finish(void);
      gpu_gl_rec_finish();
    }
    controllers_shutdown();
    fflush(NULL);
    ExitProcess(0);
  }
}

int backend_glq_ok(void) {
  return 1;
} /* GL calls go through glq */
