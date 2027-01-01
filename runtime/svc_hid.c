/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the GNU Affero General Public License v3.0, see LICENSE.txt and NOTICE.txt.
   Forks and derived works have to keep the credit to SwitchRecomp by MZ Labs and the startup screen. */
/* hid. games read the shared memory directly, so we fill it in the real layout (17 entry LIFOs) */
#include "rt.h"
#include "hid_layout.h"
#include "imu_ring.h"
#include <math.h>
#include <sys/stat.h>

KShmem* kshmem_new(u64 size, const char* name);
u8* kshmem_ptr(KShmem* s);
static KShmem* g_hid_shm;
PadState g_pad;
static u64 g_samp;
static u32 g_style_supported = 0x7F;
/* Switch 2 SDKs have a Joy-Con 2 form of each Joy-Con style: bits 12, 13 and 14 for JoyDual, JoyLeft and JoyRight (not documented; inferred
   as in nxnative's hle_hid.c from Welcome Tour's tests). Nintendo Switch Sports Resort's Skateboarding takes only 0x1002 (Handheld and
   the Joy-Con 2 pair): with only FullKey or JoyDual on offer it asked for its controllers again at every frame (the controller applet,
   answered at once) and no input reached it. Where a game takes a Joy-Con 2 form and not the plain one, the player's Joy-Cons, and any
   controller shown as Joy-Cons, count as Joy-Con 2: the npad shows both bits (as nxnative shows a real Joy-Con 2; the game's own
   style test, main+0x3917a08, takes bit 2 or bit 12) and its mouse sensors read connected (hid_jcms_state). A game that takes the plain
   form sees what it saw before. style_sup: the game's styles with a Joy-Con 2 form read as its plain one too.
   SWR_HID_JOY2=0: off */
static int joy2_on(void) {
  static int on = -1;
  if(on < 0) on = !getenv("SWR_HID_JOY2") || atoi(getenv("SWR_HID_JOY2"));
  return on;
}
static u32 style_sup(void) { return joy2_on() ? g_style_supported | (g_style_supported >> 10 & 0x1c) : g_style_supported; }
static u32 style_shown(u32 st) {
  u32 two = (st & 0x1c) << 10;
  if(!joy2_on() || !two || !(g_style_supported & two) || (g_style_supported & st & 0x1c)) return st;
  return st | two;
}
/* The Joy-Con 2 mouse sensor (nn::hid::GetJcmsState / GetJcmsStates, answered here for kernel.c's hooks). A handle is the npad in
   byte 0 and the Joy-Con in byte 1 (0 left, 1 right); a state is 32 bytes: the sampling number at 8, the movement at 0x10 and 0x14,
   attributes at 0x18 (bit 0 connected, bit 1 on a surface), the layout nxnative found; states come newest first. Sports Resort's
   Skateboarding counts the connected sensors of every npad before it lets the player in (main+0x400900: GetJcmsState of both
   Joy-Cons, attributes bit 0) and with none asked for the controllers again without end; the sport itself is played by sliding a
   Joy-Con 2 on the table like a mouse.
   An npad shown as Joy-Con 2 (style_shown) reads both sensors connected. Player 1's right one (the left one for a lone left Joy-Con)
   lies on a surface (lifted while R is held: Skateboarding's jump) and moves with the captured PC mouse (its raw counts, about a Joy-Con 2's own scale: nxnative measured some
   6,000 counts for a slow 10 cm slide) or, with no mouse captured, with the right stick (full tilt = jcms_stick counts a second).
   One state is made at each input poll (jcms_tick), 16 are kept.
   SWR_JCMS_STICK=<counts a second> (default 9000), SWR_JCMS_TEST=dx,dy[,seconds] (counts added at every poll, from that long after the start: for tests) */
volatile int g_jcms_mouse_dx, g_jcms_mouse_dy, g_jcms_mouse_on; /* from the backend: the captured mouse's counts since the last poll */
/* player 1 holds a real Joy-Con 2 (joy2_seat.h): its own mouse sensor's counts come in g_jcms_mouse_dx / dy, and lifted is what the sensor says */
volatile int g_jcms_real_on, g_jcms_real_up;
static volatile char g_single[SWR_PLAYERS];
static struct {
  i64 samp;
  i32 dx, dy;
  int up; /* lifted off the surface (R held) */
} g_jring[16];
static i64 g_jcms_n;       /* states made so far; the newest is g_jring[(n - 1) % 16] */
static volatile int g_jcms_lock;
static void jcms_tick(void) {
  static u64 last;
  static double fx, fy, stick = -1;
  static int tdx, tdy;
  static double tafter;
  if(stick < 0) {
    const char* e = getenv("SWR_JCMS_STICK");
    stick = e && atof(e) > 0 ? atof(e) : 9000.0;
    e = getenv("SWR_JCMS_TEST");
    if(e) sscanf(e, "%d,%d,%lf", &tdx, &tdy, &tafter);
  }
  u64 now = plat_ns();
  double dt = last ? (double)(now - last) / 1e9 : 0;
  last = now;
  if(dt > 0.05) dt = 0.05;
  int mx = __atomic_exchange_n(&g_jcms_mouse_dx, 0, __ATOMIC_RELAXED), my = __atomic_exchange_n(&g_jcms_mouse_dy, 0, __ATOMIC_RELAXED);
  if(g_jcms_mouse_on || g_jcms_real_on) {
    fx += mx;
    fy += my;
  } else { /* the stick: up = away from the player, as a mouse pushed forward (its y grows towards the player) */
    fx += g_pad.rx / 32767.0 * stick * dt;
    fy -= g_pad.ry / 32767.0 * stick * dt;
  }
  if(tdx || tdy) { /* SWR_JCMS_TEST=dx,dy[,seconds]: from that long after the first poll on */
    static u64 t0;
    if(!t0) t0 = now;
    if((double)(now - t0) / 1e9 >= tafter) {
      fx += tdx;
      fy += tdy;
    }
  }
  i32 dx = (i32)fx, dy = (i32)fy;
  fx -= dx;
  fy -= dy;
  while(__atomic_exchange_n(&g_jcms_lock, 1, __ATOMIC_ACQUIRE)) {}
  i64 n = ++g_jcms_n;
  g_jring[(n - 1) % 16].samp = n;
  g_jring[(n - 1) % 16].dx = dx;
  g_jring[(n - 1) % 16].dy = dy;
  g_jring[(n - 1) % 16].up = g_jcms_real_on ? g_jcms_real_up != 0 : (g_pad.buttons >> 7 & 1) != 0;
  __atomic_store_n(&g_jcms_lock, 0, __ATOMIC_RELEASE);
}
/* up to max states of that sensor at out, newest first. Returns how many, or -1 when the npad is not shown as Joy-Con 2 (the SDK's
   own reading is then left alone) */
int hid_jcms_state(u32 handle, u8* out, int max) {
  u32 id = handle & 0xff, side = handle >> 8 & 0xff;
  if(!g_hid_shm || id > 7 || side > 1 || max < 1) return -1;
  u32 shown = 0;
  memcpy(&shown, kshmem_ptr(g_hid_shm) + HO_HidSharedMemory_npad + id * HS_HidNpadSharedMemoryEntry + HO_HidNpadInternalState_style_set, 4);
  if(!(shown & (1u << 12 | 1u << (13 + side)))) return -1;
  if(id == 0 && !g_jcms_real_on) { /* the sport reads the mouse every frame and the player holds no Joy-Con 2: once it has done so for a second, how it is played here */
    static u64 since, last;
    static int told;
    u64 now = plat_ns();
    if(now - last > 500000000ull) since = now;
    last = now;
    if(!told && now - since > 1000000000ull) {
      told = 1;
      void ovl_tip_skate(void);
      ovl_tip_skate();
    }
  }
  int moves = id == 0 && side == (g_single[0] == 'L' ? 0u : 1u), k = 0;
  while(__atomic_exchange_n(&g_jcms_lock, 1, __ATOMIC_ACQUIRE)) {}
  for(; k < max && k < 16 && g_jcms_n - k > 0; k++) {
    u8* o = out + k * 32;
    i64 n = g_jcms_n - k;
    u32 attr = moves && !g_jring[(n - 1) % 16].up ? 3 : 1;
    memset(o, 0, 32);
    memcpy(o + 8, &n, 8);
    if(moves) memcpy(o + 0x10, &g_jring[(n - 1) % 16].dx, 8);
    memcpy(o + 0x18, &attr, 4);
  }
  __atomic_store_n(&g_jcms_lock, 0, __ATOMIC_RELEASE);
  return k;
}
/* NpadAttribute bits of a controller's state */
enum { HID_ATTR_CONNECTED = 1u << 0, HID_ATTR_WIRED = 1u << 1, HID_ATTR_LEFT_CONN = 1u << 2, HID_ATTR_LEFT_WIRED = 1u << 3,
       HID_ATTR_RIGHT_CONN = 1u << 4, HID_ATTR_RIGHT_WIRED = 1u << 5 };
static KEvent* g_style_ev[10];
/* DisconnectNpad on No1 (the game drops a controller it does not want): No1 then reads disconnected, as on the console, unless the input
   goes to it (docked, or SWR_PAD_BOTH: a controller in use reconnects). Ocarina of Time in handheld mode disconnects No1 and, while No1
   still read connected (idle), kept asking again and never started area music (c14, 2026-12-09).
   SWR_HID_DISCONNECT_OLD=1: ignored, as before */
static volatile int g_no1_gone;
static void no1_setup(void);

static void lifo_push(u8* lifo, u32 esize, const void* state, u32 ssize, u64 samp) {
  /* lifo header: unused, buffer_count, tail, count. entries: {u64 sampling_number; state}. the entry's sampling
     number is the state's one shifted left by one. SDK 20+ readers (nn::hid::GetNpadStates in tomodachi life:
     living the dream) retry until it matches, older SDKs only check that it doesn't change while they copy the
     state */
  u64 cnt = 17, tail, count, tag = samp << 1;
  memcpy(&tail, lifo + 0x10, 8);
  memcpy(&count, lifo + 0x18, 8);
  tail = (tail + 1) % cnt;
  u8* e = lifo + 0x20 + tail * esize;
  memcpy(e, &tag, 8);
  memcpy(e + 8, state, ssize);
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  memcpy(lifo + 8, &cnt, 8);
  memcpy(lifo + 0x10, &tail, 8);
  if(count < 16) count++;
  memcpy(lifo + 0x18, &count, 8);
}

/* npad index: 0..7 = No1..No8, 8 = Handheld (0x20), 9 = Other (0x10) */
static void npad_setup(u8* base, int idx, u32 style, u32 devtype) {
  u8* e = base + HO_HidSharedMemory_npad + idx * HS_HidNpadSharedMemoryEntry;
  u32 shown = style_shown(style);
  memcpy(e + HO_HidNpadInternalState_style_set, &shown, 4);
  u32 jam = 0;
  memcpy(e + HO_HidNpadInternalState_joy_assignment_mode, &jam, 4);
  u32 col[3] = {1, 0xFF323232u, 0xFF0A0A0A};
  memcpy(e + HO_HidNpadInternalState_full_key_color, col, 12);
  u32 jc[5] = {1, 0xFF3C3C3Cu, 0xFF0A0A0A, 0xFF3C3C3Cu, 0xFF0A0A0A};
  memcpy(e + HO_HidNpadInternalState_joy_color, jc, 20);
  memcpy(e + HO_HidNpadInternalState_device_type, &devtype, 4);
  u64 props = (1ull << 0) | (1ull << 1) | (1ull << 2) | (1ull << 3) | (1ull << 11) |
              (1ull << 12); /* charging, powered, dual joy... + abxy + plus/minus */
  memcpy(e + HO_HidNpadInternalState_system_properties, &props, 8);
  u32 bat[3] = {4, 4, 4};
  memcpy(e + HO_HidNpadInternalState_battery_level, bat, 12);
  u32 fattr = 0;
  memcpy(e + HO_HidNpadInternalState_applet_footer_ui_attribute, &fattr, 4);
  u8 ftype = idx == 8 ? 4 : 3;
  e[HO_HidNpadInternalState_applet_footer_ui_type] = ftype;   /* handheld / pro controller */
}

/* input recording and replay, for reproducing a play session (harness: tools/plza_probe.py).
   SWR_INPUT_RECORD=<file>: every change of the pad (buttons, sticks) is appended as "<ms> <buttons hex> <lx> <ly> <rx> <ry>",
     ms counted from the first sample.
   SWR_INPUT_REPLAY=<file>: once that file exists (it can be written while the game runs), its lines replace the pad from
     that moment, each state held until the next line's ms; after the last line the pad goes back to the real input.
     Written again (another time or size), it is played again from the start.
   Lines starting with # are comments.
   SWR_INPUT_CLOCK=frames: both count guest frames (NVN presents, or the vi images without NVN) instead of ms, so a replay stays in
     step with the game when loads or shader builds take a different time from the recorded run (mp4-recomp's SWR_TEST_SCRIPT idea).
     A recording made in this mode starts with "# clock frames"; a replay file with that line is read as frames whatever the setting.
   SWR_INPUT_REPLAY_EXIT=1: the game exits (code 0) once the replay finished, for unattended runs. */
typedef struct {
  u32 ms;
  PadState p;
} InRec;
uint64_t nxrt_nvn_presents(void) __attribute__((weak));
static u64 in_frames(void) {
  extern int g_frames;
  u64 n = nxrt_nvn_presents ? nxrt_nvn_presents() : 0;
  return n ? n : (u64)g_frames;
}
static void input_record_replay(void) {
  static int init, fclk, rfclk, rexit;
  static FILE* rec;
  static const char* rpath;
  static InRec* rp;
  static int rn, ri;
  static u64 rt0, rec_t0, next_check, rstamp;
  static PadState last;
  if(!init) {
    init = 1;
    const char* c = getenv("SWR_INPUT_CLOCK");
    fclk = c && !strcmp(c, "frames");
    rexit = getenv("SWR_INPUT_REPLAY_EXIT") && atoi(getenv("SWR_INPUT_REPLAY_EXIT"));
    const char* e = getenv("SWR_INPUT_RECORD");
    if(e && *e) {
      rec = fopen(e, "a");
      if(rec) {
        setvbuf(rec, NULL, _IOLBF, 4096);
        if(fclk) fprintf(rec, "# clock frames\n");
        LOG("input: recording to %s (%s)\n", e, fclk ? "guest frames" : "ms");
      }
    }
    rpath = getenv("SWR_INPUT_REPLAY");
    if(rpath && !*rpath) rpath = NULL;
  }
  u64 now = plat_ns(), fr = in_frames();
  if(rpath && now >= next_check) {
    next_check = now + 200000000ull;   /* the replay file is looked at 5 times a second */
    struct stat st;
    u64 stamp = stat(rpath, &st) ? 0 : ((u64)st.st_mtime << 24) ^ (u64)st.st_size ^ 1;
    FILE* f = stamp && stamp != rstamp ? fopen(rpath, "rb") : NULL;
    if(f) {
      char line[256];
      int cap = 0;
      rstamp = stamp;
      free(rp);
      rp = NULL;
      rn = 0;
      rfclk = fclk;
      while(fgets(line, sizeof line, f)) {
        if(!strncmp(line, "# clock frames", 14)) {
          rfclk = 1;
          continue;
        }
        if(line[0] == '#' || line[0] == '\n' || line[0] == '\r') continue;
        unsigned ms;
        unsigned long long bt;
        int lx, ly, rx, ry;
        int n = sscanf(line, "%u %llx %d %d %d %d", &ms, &bt, &lx, &ly, &rx, &ry);
        if(n < 2) continue;
        if(n < 6) lx = ly = rx = ry = 0;
        if(rn == cap) {
          cap = cap ? cap * 2 : 256;
          rp = realloc(rp, sizeof *rp * cap);
        }
        memset(&rp[rn], 0, sizeof rp[rn]);
        rp[rn].ms = ms;
        rp[rn].p.buttons = bt;
        rp[rn].p.lx = lx;
        rp[rn].p.ly = ly;
        rp[rn].p.rx = rx;
        rp[rn].p.ry = ry;
        rn++;
      }
      fclose(f);
      static int loads;
      rt0 = rfclk ? (loads++ ? fr : 0) : now;   /* frames: a file there from boot counts from guest frame 0, like its recording */
      ri = 0;
      if(!rp) {
        rp = calloc(1, sizeof *rp);
      }
      LOG("input: replaying %d states from %s (%u %s, from guest frame %llu)\n", rn, rpath, rn ? rp[rn - 1].ms : 0,
          rfclk ? "frames" : "ms", (unsigned long long)fr);
    }
  }
  if(rp && ri >= 0) {
    u32 el = rfclk ? (u32)(fr - rt0) : (u32)((now - rt0) / 1000000ull);
    while(ri + 1 < rn && rp[ri + 1].ms <= el) ri++;
    if(rn && el >= rp[0].ms) {
      if(ri == rn - 1 && el > rp[ri].ms + (rfclk ? 6 : 100)) {
        ri = -1;
        LOG("input: replay finished at guest frame %llu\n", (unsigned long long)fr);
        if(rexit) {
          fflush(NULL);
          _exit(0);
        }
      } else {
        int t = g_pad.touch, tx = g_pad.tx, ty = g_pad.ty;
        g_pad = rp[ri].p;
        g_pad.touch = t;
        g_pad.tx = tx;
        g_pad.ty = ty;
      }
    }
  }
  if(rec && memcmp(&g_pad, &last, sizeof last)) {
    if(!rec_t0) rec_t0 = now;
    last = g_pad;
    fprintf(rec, "%llu %llx %d %d %d %d\n", fclk ? (unsigned long long)fr : (unsigned long long)((now - rec_t0) / 1000000ull),
            (unsigned long long)g_pad.buttons, g_pad.lx, g_pad.ly, g_pad.rx, g_pad.ry);
  }
}

PadMotion g_motion;
/* b25 local multiplayer (2026-12-10): players 2..4 are No2..No4 (index 1..3; [0] unused, player 1 stays g_pad / g_motion and the
   No1 / Handheld logic below). The backend fills them. A player shows on its npad only once the game has said, through
   SetSupportedNpadIdType, that it takes that npad: a game that never asks (single-player) sees one controller, as before */
PadState g_padx[SWR_PLAYERS];
PadMotion g_motionx[SWR_PLAYERS];
volatile int g_padx_on[SWR_PLAYERS];
static u32 g_ids_supported;    /* SetSupportedNpadIdType: bit n = No(n+1) */
static int g_px_shown[SWR_PLAYERS]; /* the npad shows a connected controller */
int swr_players_connected(void) { /* player 1 always, and players 2..4 the backend has (the controller applet's answer) */
  int n = 1;
  for(int p = 1; p < SWR_PLAYERS; p++) n += g_padx_on[p] != 0;
  return n;
}
int swr_players_wanted(void) {     /* how many players the game takes (1 = only No1), for the backend and the controller applet */
  int n = 1;
  while(n < SWR_PLAYERS && (g_ids_supported >> n & 1)) n++;
  return n;
}

/* b38: one Joy-Con per player (2026-12-12: two Joy-Cons each its own player, Nintendo Switch Sports Resort said "this sport is
   played with one Joy-Con per player, please reconnect"). A console shows a lone Joy-Con held upright (Single assignment) in the
   style the game takes for it: JoyLeft / JoyRight if it takes those, else a JoyDual npad with only that half connected
   (IsLeftConnected or IsRightConnected); its own buttons (Down/Up/Left/Right, SL, SR, L, ZL, Minus on the left one; A/B/X/Y, SL, SR,
   R, ZR, Plus on the right one) and its stick in its own slot, its motion upright. Sports Resort takes Handheld | JoyDual (0x6) and
   asks for upright Joy-Cons (SetNpadJoyHoldType Vertical) before it asks for players; we showed both Joy-Cons as whole pairs,
   their buttons and motion turned sideways (SDL's lone Joy-Con reading).
   Shown so once the game has asked for upright Joy-Cons (and then for the rest of the run, as a console keeps a Joy-Con's assignment
   whatever the hold type): a game that never asks, or holds them sideways, sees a lone Joy-Con as before. The backend gives a seat's
   lone Joy-Con upright (backend_seat_single). SWR_JOY_SINGLE=0: off, as before */
char backend_seat_single(int s, u64* buttons, i32* x, i32* y) __attribute__((weak));
static int g_hold_upright;                     /* the game asked for upright Joy-Cons (SetNpadJoyHoldType Vertical) */
/* g_single (declared above): npad p shows a lone Joy-Con: 'L' / 'R', 0 = not */
static u32 g_single_style[SWR_PLAYERS];        /* and in which style: JoyLeft (bit 3) / JoyRight (bit 4) / JoyDual (bit 2) */
static int single_on(void) {
  static int on = -1;
  if(on < 0) on = !getenv("SWR_JOY_SINGLE") || atoi(getenv("SWR_JOY_SINGLE"));
  return on;
}
/* the style player p's lone Joy-Con is shown in now (0: none, shown as before), its kind in *kind, its upright state in *btn, *x, *y */
static u32 single_style(int p, char* kind, u64* btn, i32* x, i32* y) {
  *kind = 0;
  if(!single_on() || !g_hold_upright || !backend_seat_single) return 0;
  u64 bb = 0;
  i32 xx = 0, yy = 0;
  char k = backend_seat_single(p, &bb, &xx, &yy);
  if(k != 'L' && k != 'R') return 0;
  u32 own = k == 'L' ? 1u << 3 : 1u << 4;
  u32 st = (style_sup() & own) ? own : (style_sup() & (1u << 2)) ? 1u << 2 : 0;
  if(!st) return 0;
  *kind = k;
  if(btn) {
    *btn = bb;
    *x = xx;
    *y = yy;
  }
  return st;
}
static void npad_setup_single(u8* base, int idx, char k, u32 style) {
  npad_setup(base, idx, style, k == 'L' ? 1u << 4 : 1u << 5); /* device: JoyLeft / JoyRight */
  u8* e = base + HO_HidSharedMemory_npad + idx * HS_HidNpadSharedMemoryEntry;
  u32 jam = 1; /* NpadJoyAssignmentMode Single */
  memcpy(e + HO_HidNpadInternalState_joy_assignment_mode, &jam, 4);
  /* footer: JoyDual left / right only (6 / 7), JoyLeft / JoyRight upright (9 / 11) */
  e[HO_HidNpadInternalState_applet_footer_ui_type] = style == 1u << 2 ? (k == 'L' ? 6 : 7) : (k == 'L' ? 9 : 11);
}
/* a lone Joy-Con's state: its buttons, the stick-direction bits, its stick in its own slot, only its half connected */
static void single_state(u8* st, char k, u64 btn, i32 x, i32 y) {
  memset(st, 0, 0x28);
  int sh = k == 'L' ? 16 : 20;
  if(x < -16000) btn |= 1ull << sh;
  if(y > 16000) btn |= 1ull << (sh + 1);
  if(x > 16000) btn |= 1ull << (sh + 2);
  if(y < -16000) btn |= 1ull << (sh + 3);
  memcpy(st + HO_HidNpadCommonState_sampling_number, &g_samp, 8);
  memcpy(st + HO_HidNpadCommonState_buttons, &btn, 8);
  i32 s4[4] = {k == 'L' ? x : 0, k == 'L' ? y : 0, k == 'R' ? x : 0, k == 'R' ? y : 0};
  memcpy(st + HO_HidNpadCommonState_analog_stick_l, s4, 16);
  u32 a = HID_ATTR_CONNECTED | (k == 'L' ? HID_ATTR_LEFT_CONN : HID_ATTR_RIGHT_CONN);
  memcpy(st + HO_HidNpadCommonState_attributes, &a, 4);
}
/* a lone Joy-Con's state into npad entry e: the lifo of its style gets it, full key, JoyDual (unless that is the style) and the
   JoyLeft / JoyRight lifos get "none" (sampling number only, not connected) */
static void single_push(u8* e, char k, u32 style, const u8* st, const u8* none) {
  u32 own = style == 1u << 2 ? HO_HidNpadInternalState_joy_dual_lifo
          : k == 'L'         ? HO_HidNpadInternalState_joy_left_lifo
                             : HO_HidNpadInternalState_joy_right_lifo;
  static const u32 all[4] = {HO_HidNpadInternalState_full_key_lifo, HO_HidNpadInternalState_joy_dual_lifo,
                             HO_HidNpadInternalState_joy_left_lifo, HO_HidNpadInternalState_joy_right_lifo};
  for(int i = 0; i < 4; i++) lifo_push(e + all[i], HS_HidNpadCommonStateAtomicStorage, all[i] == own ? st : none, 0x28, g_samp);
}
/* SDL turns a lone Joy-Con's motion for the sideways hold (SDL_hidapi_switch.c SendSensorUpdate, "mini-gamepad mode"); turned back
   upright in the six-axis axes: left x = sideways y, y = -sideways x; right x = -sideways y, y = sideways x (z stays) */
static void single_turn(char k, float* v) {
  float a = v[0], b = v[1];
  v[0] = k == 'L' ? b : -b;
  v[1] = k == 'L' ? -a : a;
}
static void single_motion(char k, const PadMotion* in, PadMotion* out) {
  *out = *in;
  single_turn(k, out->acc);
  single_turn(k, out->gyro);
  single_turn(k, out->rot);
}

/* the six-axis direction matrix turned by (wx, wy, wz) radians in the controller's own frame (right-multiplied, Rodrigues), then made
   orthonormal again */
static void six_turn(float* dir, float wx, float wy, float wz) {
  float th = sqrtf(wx * wx + wy * wy + wz * wz);
  if(th <= 1e-9f) return;
  float kx = wx / th, ky = wy / th, kz = wz / th, c = cosf(th), sn = sinf(th), t = 1 - c;
  float R[9] = {t * kx * kx + c,       t * kx * ky - sn * kz, t * kx * kz + sn * ky, t * kx * ky + sn * kz, t * ky * ky + c,
                t * ky * kz - sn * kx, t * kx * kz - sn * ky, t * ky * kz + sn * kx, t * kz * kz + c};
  float o[9];
  for(int r = 0; r < 3; r++)
    for(int k = 0; k < 3; k++) o[r * 3 + k] = dir[r * 3] * R[k] + dir[r * 3 + 1] * R[3 + k] + dir[r * 3 + 2] * R[6 + k];
  for(int r = 0; r < 3; r++) {
    float* v = o + r * 3;
    for(int q = 0; q < r; q++) {
      float* u = o + q * 3;
      float d = v[0] * u[0] + v[1] * u[1] + v[2] * u[2];
      v[0] -= d * u[0];
      v[1] -= d * u[1];
      v[2] -= d * u[2];
    }
    float n = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if(n > 1e-6f) {
      v[0] /= n;
      v[1] /= n;
      v[2] /= n;
    }
  }
  memcpy(dir, o, sizeof o);
}
/* the six-axis state of one controller (b25: one per player; player 1's is the same code and numbers as before) */
typedef struct {
  float ang[3], dir[9];
  u64 last_ns;
} SixState;
#define SIX_REST {{0, 0, 0}, {1, 0, 0, 0, 1, 0, 0, 0, 1}, 0}
static SixState g_six[SWR_PLAYERS] = {SIX_REST, SIX_REST, SIX_REST, SIX_REST};
static void six_fill(SixState* st, const PadMotion* m, u8* six, int log, u64 now, u64 samp) {
  memset(six, 0, HS_HidSixAxisSensorState);
  float *ang = st->ang, *dir = st->dir;
  static int gyro_old = -1;
  if(gyro_old < 0) gyro_old = getenv("SWR_GYRO_OLD") && atoi(getenv("SWR_GYRO_OLD"));
  {
    u64 dt_ns = st->last_ns && now > st->last_ns && now - st->last_ns < 200000000ull ? now - st->last_ns : 0;
    st->last_ns = now;
    memcpy(six, &dt_ns, 8);
    memcpy(six + 8, &samp, 8);
    float acc[3] = {0, 0, -1}, gyr[3] = {0, 0, 0};
    if(m->on) {
      memcpy(acc, m->acc, 12);
      memcpy(gyr, m->gyro, 12);
      float dt = (float)dt_ns * 1e-9f, turn[3]; /* this step's turn, in turns about each axis */
      if(!gyro_old && m->rot_ns) {
        float rs = (float)m->rot_ns * 1e-9f;
        for(int i = 0; i < 3; i++) {
          turn[i] = m->rot[i];
          gyr[i] = turn[i] / rs;
        }
      } else
        for(int i = 0; i < 3; i++) turn[i] = gyr[i] * dt;
      for(int i = 0; i < 3; i++) {
        ang[i] += turn[i];
        if(gyro_old) ang[i] -= floorf(ang[i]);
      }
      /* direction: rotated by this step's turn, then pulled gently towards the measured gravity: row 2 is "up" in the controller's frame
         (at rest, flat: 0 0 1; acceleration = -up). The pull compares with the direction after the turn (the accelerometer reading is
         as new as the turn's end), and only while the controller is near 1 G (not while it is being swung) */
      six_turn(dir, turn[0] * 6.2831853f, turn[1] * 6.2831853f, turn[2] * 6.2831853f);
      if(!gyro_old && dt > 0) {
        float n = sqrtf(acc[0] * acc[0] + acc[1] * acc[1] + acc[2] * acc[2]);
        if(n > 0.9f && n < 1.1f) {
          float m[3] = {-acc[0] / n, -acc[1] / n, -acc[2] / n}, *up = dir + 6, c = dt < 1.0f ? dt / 1.0f : 1.0f;
          /* turning by v = c (m x up) moves up towards m (with right-multiplication, up' = up + up x v) */
          six_turn(dir, c * (m[1] * up[2] - m[2] * up[1]), c * (m[2] * up[0] - m[0] * up[2]), c * (m[0] * up[1] - m[1] * up[0]));
        }
      }
    }
    memcpy(six + HO_HidSixAxisSensorState_acceleration, acc, 12);
    memcpy(six + HO_HidSixAxisSensorState_acceleration + 12, gyr, 12); /* angular_velocity */
    memcpy(six + HO_HidSixAxisSensorState_acceleration + 24, ang, 12); /* angle */
    {
      static int said;
      if(log && m->on && !said++)
        LOG("hid: six-axis sensor from the controller (acc %.2f %.2f %.2f G)%s\n", acc[0], acc[1], acc[2],
            gyro_old ? " (SWR_GYRO_OLD: one reading per poll, angle wrapped)" : "");
    }
  }
  /* the direction as the console hands it (and the emulators, yuzu / Eden): the matrix taking the world to the controller, its third
     column the world's up seen from the controller. dir is kept the other way round (its third ROW is that up), so it goes out
     transposed. Handed out untransposed, Ocarina's gyro aim went up when the pad tipped down (2026-12-06, an 8BitDo in Switch mode;
     left/right was right: the game turns by the angular velocity, tilts by this matrix). SWR_GYRO_DIR_ROWS=1: untransposed, as before */
  {
    static int rows = -1;
    if(rows < 0) rows = getenv("SWR_GYRO_DIR_ROWS") && atoi(getenv("SWR_GYRO_DIR_ROWS"));
    float d[9];
    for(int r = 0; r < 3; r++)
      for(int c = 0; c < 3; c++) d[r * 3 + c] = rows ? dir[r * 3 + c] : dir[c * 3 + r];
    memcpy(six + HO_HidSixAxisSensorState_direction, d, 36);
  }
  u32 sattr = 1;
  memcpy(six + HO_HidSixAxisSensorState_attributes, &sattr, 4);
}
/* b33: each Joy-Con of a pair its own six-axis states. A console fills the left and the right Joy-Con's six-axis lifos from each one's
   own sensor, about 200 states a second; Nintendo Switch Sports Resort reads both every frame (16 states each, its controller manager
   main+0x3917990) and swings the racket from them: proven 2026-12-12 in a hidden Tennis match, the serve follows a swing in these
   states. Both lifos used to get the pair's one motion (SDL's, its right half) once a frame. Now, while SDL reads the halves apart
   (backend: hid_imu_sample side 0 / 1, from the pad thread), each half's readings queue here and every frame hid_update puts each one
   into its own lifo (the angle and direction integrated per half, by the sensor's own times). Other controllers, and a pair whose
   halves have not been read for half a second, keep the old way exactly. SWR_SIX_SIDES=0: the old way always */
#define SIXQ 64
typedef struct {
  float acc[3], gyro[3];
  u64 t_ns;
} SixSample;
static struct {
  SixSample s[SIXQ];
  u32 head, n;
} g_sixq[SWR_PLAYERS][2];
static u64 g_sixq_seen[SWR_PLAYERS]; /* plat_ns of the last half reading queued */
static PMutex g_sixq_mutex;
static SixState g_six_side[SWR_PLAYERS][2] = {{SIX_REST, SIX_REST}, {SIX_REST, SIX_REST}, {SIX_REST, SIX_REST}, {SIX_REST, SIX_REST}};
static u64 g_six_samp[SWR_PLAYERS][2]; /* the last sampling number put into the joy-dual left / right six-axis lifo */
static int six_sides_on(void) {
  static int on = -1;
  if(on < 0) on = !getenv("SWR_SIX_SIDES") || atoi(getenv("SWR_SIX_SIDES"));
  return on;
}
static void six_side_queue(int p, int side, const float acc[3], const float gyro[3], u64 t_ns) {
  if(!six_sides_on()) return;
  pm_lock(&g_sixq_mutex);
  __typeof__(&g_sixq[0][0]) q = &g_sixq[p][side];
  SixSample* x = &q->s[(q->head + q->n) % SIXQ];
  if(q->n == SIXQ) q->head = (q->head + 1) % SIXQ; /* full (the game's frames stopped): the oldest goes */
  else q->n++;
  memcpy(x->acc, acc, 12);
  memcpy(x->gyro, gyro, 12);
  x->t_ns = t_ns;
  g_sixq_seen[p] = plat_ns();
  pm_unlock(&g_sixq_mutex);
}
/* the joy-dual left and right six-axis lifos of player p's npad entry e: each half's queued readings (1 = done), or 0: no halves read
   lately, the caller pushes the one motion as before */
static int six_sides_push(int p, u8* e) {
  if(!six_sides_on()) return 0;
  SixSample got[2][SIXQ];
  u32 n[2];
  pm_lock(&g_sixq_mutex);
  u64 seen = g_sixq_seen[p];
  for(int sd = 0; sd < 2; sd++) {
    __typeof__(&g_sixq[0][0]) q = &g_sixq[p][sd];
    n[sd] = q->n;
    for(u32 i = 0; i < q->n; i++) got[sd][i] = q->s[(q->head + i) % SIXQ];
    q->head = (q->head + q->n) % SIXQ;
    q->n = 0;
  }
  pm_unlock(&g_sixq_mutex);
  u64 now = plat_ns();
  if(!seen || now - seen > 500000000ull) return 0;
  static const u32 off[2] = {HO_HidNpadInternalState_joy_dual_left_six_axis_sensor_lifo, HO_HidNpadInternalState_joy_dual_right_six_axis_sensor_lifo};
  for(int sd = 0; sd < 2; sd++)
    for(u32 i = 0; i < n[sd]; i++) {
      PadMotion m;
      memset(&m, 0, sizeof m);
      m.on = 1;
      memcpy(m.acc, got[sd][i].acc, 12);
      memcpy(m.gyro, got[sd][i].gyro, 12);
      u8 six[HS_HidSixAxisSensorState];
      u64 samp = g_six_samp[p][sd] + 1 > g_samp ? g_six_samp[p][sd] + 1 : g_samp;
      six_fill(&g_six_side[p][sd], &m, six, 0, got[sd][i].t_ns, samp);
      if(n[sd] - i > 16) continue; /* the lifo holds 16: only the newest go in (all of them turn the angle) */
      lifo_push(e + off[sd], HS_HidSixAxisSensorStateAtomicStorage, six, sizeof six, samp);
      g_six_samp[p][sd] = samp;
    }
  return 1;
}
/* player p's joy-dual left and right six-axis lifos: each half its own (six_sides_push), else the one motion six, as before, with the
   frame's sampling number; past what the halves put in, if they did, so the numbers only go up (the state carries the same number as
   its lifo entry: SDK 20+ readers retry until they match) */
static void six_dual_push(int p, u8* e, const u8* six) {
  if(six_sides_push(p, e)) return;
  static const u32 off[2] = {HO_HidNpadInternalState_joy_dual_left_six_axis_sensor_lifo, HO_HidNpadInternalState_joy_dual_right_six_axis_sensor_lifo};
  for(int sd = 0; sd < 2; sd++) {
    u64 samp = g_six_samp[p][sd] + 1 > g_samp ? g_six_samp[p][sd] + 1 : g_samp;
    g_six_samp[p][sd] = samp;
    u8 st[HS_HidSixAxisSensorState];
    memcpy(st, six, sizeof st);
    memcpy(st + 8, &samp, 8);
    lifo_push(e + off[sd], HS_HidSixAxisSensorStateAtomicStorage, st, sizeof st, samp);
  }
}
static void players_update(u8* b, const u8* z);
static u32 px_style(u32* dev);
static void single_six(int p, char k, u8* e, const PadMotion* m);
static void no1_plain(u8* b);
/* b38: each lone Joy-Con's upright motion integrated on its own (the sideways one keeps g_six) */
static SixState g_six_single[SWR_PLAYERS] = {SIX_REST, SIX_REST, SIX_REST, SIX_REST};
/* b38: an npad whose lone Joy-Con changed (shown upright now, or no longer) is set up again and its style event signaled */
static void single_restyle(u8* b) {
  for(int p = 0; p < SWR_PLAYERS; p++) {
    int shown = p == 0 || g_px_shown[p];
    char k = 0;
    u32 st = shown ? single_style(p, &k, NULL, NULL, NULL) : 0;
    if(k == g_single[p] && st == g_single_style[p]) continue;
    g_single[p] = k;
    g_single_style[p] = st;
    if(!shown) continue;
    if(k)
      npad_setup_single(b, p, k, st);
    else if(p == 0)
      no1_plain(b);
    else {
      u32 dev = 0, sty = px_style(&dev);
      npad_setup(b, p, sty, dev);
    }
    g_six_single[p] = (SixState)SIX_REST;
    if(g_style_ev[p]) kevent_signal(g_style_ev[p]);
    LOG("hid: player %d: %s\n", p + 1,
        !k ? "a lone Joy-Con shown as before (sideways)"
           : st == 1u << 2 ? (k == 'L' ? "one Joy-Con (L), upright (a Joy-Con pair with only its left half)"
                                       : "one Joy-Con (R), upright (a Joy-Con pair with only its right half)")
                           : (k == 'L' ? "one Joy-Con (L), upright" : "one Joy-Con (R), upright"));
  }
}
/* the players the game can see now: No1 and each of No2..No4 shown (the controller applet's answer, kernel.c) */
/* the controller applet: the mode asked for (at least mn players) takes Joy-Cons in pairs only and they are held one each (pair_ask.h) */
#include "pair_ask.h"
int hid_pair_needed(int mn) {
  extern void backend_seat_kinds(char out[SWR_PLAYERS]);
  char plays[SWR_PLAYERS], kind[SWR_PLAYERS];
  backend_seat_kinds(kind);
  for(int p = 0; p < SWR_PLAYERS; p++) plays[p] = p == 0 || g_px_shown[p];
  return pair_ask(style_sup(), mn, plays, kind, SWR_PLAYERS);
}
int swr_players_shown(void) {
  int n = 1;
  for(int p = 1; p < SWR_PLAYERS; p++) n += g_px_shown[p] != 0;
  return n;
}
void hid_update(void) {
  if(!g_hid_shm) return;
  input_record_replay();
  u8* b = kshmem_ptr(g_hid_shm);
  g_samp++;
  jcms_tick();
  single_restyle(b);
  u8 st[0x28];
  memset(st, 0, sizeof st);
  u64 btn = g_pad.buttons;
  /* sticks also set the stick-direction button bits, like hw */
  if(g_pad.lx < -16000) btn |= 1ull << 16;
  if(g_pad.ly > 16000) btn |= 1ull << 17;
  if(g_pad.lx > 16000) btn |= 1ull << 18;
  if(g_pad.ly < -16000) btn |= 1ull << 19;
  if(g_pad.rx < -16000) btn |= 1ull << 20;
  if(g_pad.ry > 16000) btn |= 1ull << 21;
  if(g_pad.rx > 16000) btn |= 1ull << 22;
  if(g_pad.ry < -16000) btn |= 1ull << 23;
  memcpy(st + HO_HidNpadCommonState_sampling_number, &g_samp, 8);
  memcpy(st + HO_HidNpadCommonState_buttons, &btn, 8);
  {
    static int trace = -1;
    static u64 last;
    if(trace < 0) trace = getenv("SWR_CONTROLLER_TRACE") && atoi(getenv("SWR_CONTROLLER_TRACE"));
    if(trace && last != btn) {
      last = btn;
      LOG("hid: shared memory No1/Handheld sample=%llu buttons=%016llx\n", (unsigned long long)g_samp, (unsigned long long)btn);
    }
  }
  i32 s4[4] = {g_pad.lx, g_pad.ly, g_pad.rx, g_pad.ry};
  memcpy(st + HO_HidNpadCommonState_analog_stick_l, s4, 16);
  u32 attr = 1;
  memcpy(st + HO_HidNpadCommonState_attributes, &attr, 4);   /* IsConnected */
  /* the input goes to one device, as on the console: docked, No1 (pro / dual joycon) and the Handheld slot reads nothing attached; in
     handheld mode the Handheld slot and No1 reads idle. Both at once made Splatoon Raiders' control guide flip between the Pro Controller
     and the handheld console at every input (it shows the device that was used last). SWR_PAD_BOTH=1: both, as before */
  u8* e0 = b + HO_HidSharedMemory_npad;
  u8* eh = b + HO_HidSharedMemory_npad + 8 * HS_HidNpadSharedMemoryEntry;
  static int both = -1;
  if(both < 0) both = getenv("SWR_PAD_BOTH") && atoi(getenv("SWR_PAD_BOTH"));
  extern int g_opt_docked;
  int to_no1 = both || g_opt_docked, to_hh = both || !g_opt_docked;
  u8 idle[0x28];
  memset(idle, 0, sizeof idle);
  memcpy(idle + HO_HidNpadCommonState_sampling_number, &g_samp, 8);
  memcpy(idle + HO_HidNpadCommonState_attributes, &attr, 4);
  u8 gone[0x28];
  memset(gone, 0, sizeof gone);
  memcpy(gone + HO_HidNpadCommonState_sampling_number, &g_samp, 8);
  const u8* no1_idle = g_no1_gone ? gone : idle; /* (g_no1_gone: the game disconnected No1) */
  /* the Joy-Con halves (2026-12-10): a dual Joy-Con state says both halves are connected (IsLeftConnected | IsRightConnected), the
     Handheld one also that both are wired to the console, as nxnative's host answers (dm/host/hle_hid.c ATTR_*). With IsConnected
     alone Nintendo Switch Sports Resort never took player 1 at its title: the island fly-overs went on and A did nothing */
  u8 st_jd[0x28], idle_jd[0x28], st_hh[0x28];
  memcpy(st_jd, st, sizeof st_jd);
  memcpy(idle_jd, no1_idle, sizeof idle_jd);
  memcpy(st_hh, st, sizeof st_hh);
  /* b33 experiment: SWR_JOYDUAL_SIDES=L / R: No1's Joy-Con pair reads only that half connected (a single Joy-Con held upright, as
     Switch Sports is played) */
  static int jd_sides = -1;
  if(jd_sides < 0) {
    const char* e = getenv("SWR_JOYDUAL_SIDES");
    jd_sides = e && (*e == 'L' || *e == 'l') ? 1 : e && (*e == 'R' || *e == 'r') ? 2 : 3;
  }
  { u32 a_jd = HID_ATTR_CONNECTED | (jd_sides & 1 ? HID_ATTR_LEFT_CONN : 0) | (jd_sides & 2 ? HID_ATTR_RIGHT_CONN : 0),
        a_hh = HID_ATTR_CONNECTED | HID_ATTR_LEFT_CONN | HID_ATTR_RIGHT_CONN | HID_ATTR_WIRED | HID_ATTR_LEFT_WIRED | HID_ATTR_RIGHT_WIRED;
    memcpy(st_jd + HO_HidNpadCommonState_attributes, &a_jd, 4);
    if(!g_no1_gone) memcpy(idle_jd + HO_HidNpadCommonState_attributes, &a_jd, 4);
    memcpy(st_hh + HO_HidNpadCommonState_attributes, &a_hh, 4); }
  /* b38: player 1's lone Joy-Con, upright: its own state in its style's lifo (JoyDual with one half, or JoyLeft / JoyRight), and the
     npad's other lifos read nothing connected (a console writes only the lifo of the npad's style; they showed a whole pair and a Pro
     Controller with the sideways reading before, which a game that looks there takes for two Joy-Cons on player 1) */
  char k0 = g_single[0];
  u8 st_s[0x28];
  if(k0) {
    char kk = 0;
    u64 sb = 0;
    i32 sx = 0, sy = 0;
    single_style(0, &kk, &sb, &sx, &sy);
    if(kk != k0) sb = 0, sx = sy = 0;
    single_state(st_s, k0, sb, sx, sy);
    single_push(e0, k0, g_single_style[0], st_s, gone);
  } else {
    lifo_push(e0 + HO_HidNpadInternalState_full_key_lifo, HS_HidNpadCommonStateAtomicStorage, to_no1 ? st : no1_idle, 0x28, g_samp);
    lifo_push(e0 + HO_HidNpadInternalState_joy_dual_lifo, HS_HidNpadCommonStateAtomicStorage, to_no1 ? st_jd : idle_jd, 0x28, g_samp);
  }
  lifo_push(e0 + HO_HidNpadInternalState_handheld_lifo, HS_HidNpadCommonStateAtomicStorage, both ? st_hh : gone, 0x28, g_samp);
  lifo_push(eh + HO_HidNpadInternalState_handheld_lifo, HS_HidNpadCommonStateAtomicStorage, to_hh ? st_hh : gone, 0x28, g_samp);
  lifo_push(eh + HO_HidNpadInternalState_full_key_lifo, HS_HidNpadCommonStateAtomicStorage, both ? st : gone, 0x28, g_samp);
  /* unused npads still need a sampling number, the SDK looks at it */
  u8 z[0x28];
  memset(z, 0, sizeof z);
  memcpy(z, &g_samp, 8);
  for(int i = 1; i < 10; i++) {
    if(i == 8 || (i < SWR_PLAYERS && g_px_shown[i])) continue;
    u8* e = b + HO_HidSharedMemory_npad + i * HS_HidNpadSharedMemoryEntry;
    lifo_push(e + HO_HidNpadInternalState_full_key_lifo, HS_HidNpadCommonStateAtomicStorage, z, 0x28, g_samp);
  }
  players_update(b, z);
  /* six-axis: the controller's gyro and accelerometer when the backend has them (g_motion), else at rest, gravity down. The angle (turns)
     and the direction matrix are integrated from the angular velocity, as the console's sensor fusion reports them; delta_time in ns.
     2026-12-06 (gyro aiming "sometimes accurate, sometimes not"), SWR_GYRO_OLD=1 for the old way:
     - the turn is the backend's sum of every reading since the last poll (g_motion.rot), so a frame of 300 ms gets the turn really made in
       it, not the last reading times 300 ms; the angular velocity reported is that turn over its time;
     - the angle is a running total, as on the console (it was wrapped to 0..1 turn: a step below 0 read as almost a whole turn);
     - the direction is pulled gently (over about a second) towards the gravity the accelerometer measures, so it does not drift away
       from the acceleration reported beside it (only while the controller is near 1 G: not while it is being swung) */
  u8 six[HS_HidSixAxisSensorState];
  six_fill(&g_six[0], &g_motion, six, 1, plat_ns(), g_samp);
  lifo_push(e0 + HO_HidNpadInternalState_full_key_six_axis_sensor_lifo, HS_HidSixAxisSensorStateAtomicStorage, six, sizeof six,
            g_samp);
  if(k0) /* b38: a lone Joy-Con's motion upright, into the Joy-Con lifos */
    single_six(0, k0, e0, &g_motion);
  else
    six_dual_push(0, e0, six);
  lifo_push(eh + HO_HidNpadInternalState_handheld_six_axis_sensor_lifo, HS_HidSixAxisSensorStateAtomicStorage, six, sizeof six,
            g_samp);
  /* touch */
  u8 ts[HS_HidTouchScreenState];
  memset(ts, 0, sizeof ts);
  memcpy(ts, &g_samp, 8);
  if(g_pad.touch) {
    u32 cnt = 1;
    memcpy(ts + HO_HidTouchScreenState_count, &cnt, 4);
    u8* t = ts + HO_HidTouchScreenState_touches;
    u64 dt = 0;
    memcpy(t, &dt, 8);
    u32 attr2 = 0, fid = 0;
    memcpy(t + 8, &attr2, 4);
    memcpy(t + 12, &fid, 4);
    u32 xy[4] = {(u32)g_pad.tx, (u32)g_pad.ty, 20, 20};
    memcpy(t + 16, xy, 16);
  }
  lifo_push(b + HO_HidSharedMemory_touchscreen + HO_HidTouchScreenSharedMemoryFormat_lifo, HS_HidTouchScreenStateAtomicStorage, ts,
            sizeof ts, g_samp);
  /* keyboard/mouse/debug pad: only bump the counters */
  u8 kb[HS_HidKeyboardState];
  memset(kb, 0, sizeof kb);
  memcpy(kb, &g_samp, 8);
  lifo_push(b + HO_HidSharedMemory_keyboard, 8 + HS_HidKeyboardState, kb, sizeof kb, g_samp);
  u8 ms[HS_HidMouseState];
  memset(ms, 0, sizeof ms);
  memcpy(ms, &g_samp, 8);
  lifo_push(b + HO_HidSharedMemory_mouse, 8 + HS_HidMouseState, ms, sizeof ms, g_samp);
  u8 dp[HS_HidDebugPadState];
  memset(dp, 0, sizeof dp);
  memcpy(dp, &g_samp, 8);
  lifo_push(b + HO_HidSharedMemory_debug_pad, 8 + HS_HidDebugPadState, dp, sizeof dp, g_samp);
}

/* b25: players 2..4 on No2..No4. A player that connects (and the game takes) gets its npad set up as No1 is (one style: a Pro
   Controller if the game takes it, else dual Joy-Cons) and the npad's style event signaled; one that leaves, style 0 */
static u32 px_style(u32* dev) {
  if((g_style_supported & 1) || !(style_sup() & (1u << 2))) {
    *dev = 1u << 0;
    return 1u << 0;
  }
  *dev = (1u << 4) | (1u << 5);
  return 1u << 2;
}
static void players_update(u8* b, const u8* z) {
  for(int p = 1; p < SWR_PLAYERS; p++) {
    int want = g_padx_on[p] && (g_ids_supported >> p & 1);
    if(want != g_px_shown[p]) {
      g_px_shown[p] = want;
      char k = 0;
      u32 sst = want ? single_style(p, &k, NULL, NULL, NULL) : 0;
      g_single[p] = k;
      g_single_style[p] = sst;
      g_six_single[p] = (SixState)SIX_REST;
      if(k)
        npad_setup_single(b, p, k, sst); /* b38: a lone Joy-Con, upright */
      else {
        u32 dev = 0, style = want ? px_style(&dev) : 0;
        npad_setup(b, p, style, dev);
      }
      if(g_style_ev[p]) kevent_signal(g_style_ev[p]);
      LOG("hid: player %d %s (No%d)\n", p + 1, want ? "connected" : "disconnected", p + 1);
    }
    u8* e = b + HO_HidSharedMemory_npad + p * HS_HidNpadSharedMemoryEntry;
    if(!want) {
      lifo_push(e + HO_HidNpadInternalState_joy_dual_lifo, HS_HidNpadCommonStateAtomicStorage, z, 0x28, g_samp);
      continue;
    }
    const PadState* q = &g_padx[p];
    u8 st[0x28];
    memset(st, 0, sizeof st);
    u64 btn = q->buttons;
    if(q->lx < -16000) btn |= 1ull << 16;
    if(q->ly > 16000) btn |= 1ull << 17;
    if(q->lx > 16000) btn |= 1ull << 18;
    if(q->ly < -16000) btn |= 1ull << 19;
    if(q->rx < -16000) btn |= 1ull << 20;
    if(q->ry > 16000) btn |= 1ull << 21;
    if(q->rx > 16000) btn |= 1ull << 22;
    if(q->ry < -16000) btn |= 1ull << 23;
    memcpy(st + HO_HidNpadCommonState_sampling_number, &g_samp, 8);
    memcpy(st + HO_HidNpadCommonState_buttons, &btn, 8);
    i32 s4[4] = {q->lx, q->ly, q->rx, q->ry};
    memcpy(st + HO_HidNpadCommonState_analog_stick_l, s4, 16);
    u32 attr = 1;
    memcpy(st + HO_HidNpadCommonState_attributes, &attr, 4);
    char kp = g_single[p];
    if(kp) { /* b38: a lone Joy-Con, upright: its state in its style's lifo, nothing connected in the others */
      char kk = 0;
      u64 sb = 0;
      i32 sx = 0, sy = 0;
      single_style(p, &kk, &sb, &sx, &sy);
      if(kk != kp) sb = 0, sx = sy = 0;
      u8 st_s[0x28];
      single_state(st_s, kp, sb, sx, sy);
      single_push(e, kp, g_single_style[p], st_s, z);
    } else {
      lifo_push(e + HO_HidNpadInternalState_full_key_lifo, HS_HidNpadCommonStateAtomicStorage, st, 0x28, g_samp);
      attr = HID_ATTR_CONNECTED | HID_ATTR_LEFT_CONN | HID_ATTR_RIGHT_CONN;   /* the dual Joy-Con state: both halves connected (No1's note) */
      memcpy(st + HO_HidNpadCommonState_attributes, &attr, 4);
      lifo_push(e + HO_HidNpadInternalState_joy_dual_lifo, HS_HidNpadCommonStateAtomicStorage, st, 0x28, g_samp);
    }
    u8 six[HS_HidSixAxisSensorState];
    six_fill(&g_six[p], &g_motionx[p], six, 0, plat_ns(), g_samp);
    lifo_push(e + HO_HidNpadInternalState_full_key_six_axis_sensor_lifo, HS_HidSixAxisSensorStateAtomicStorage, six, sizeof six,
              g_samp);
    if(kp)
      single_six(p, kp, e, &g_motionx[p]);
    else
      six_dual_push(p, e, six);
  }
}

/* b38: a lone Joy-Con's six-axis states: its motion turned upright, integrated on its own, into both JoyDual halves' lifos (as the
   one motion went before; the game reads the half it shows) and its own JoyLeft / JoyRight lifo */
static void single_six(int p, char k, u8* e, const PadMotion* m) {
  PadMotion up;
  single_motion(k, m, &up);
  u8 six[HS_HidSixAxisSensorState];
  six_fill(&g_six_single[p], &up, six, 0, plat_ns(), g_samp);
  six_dual_push(p, e, six);
  lifo_push(e + (k == 'L' ? HO_HidNpadInternalState_joy_left_six_axis_sensor_lifo : HO_HidNpadInternalState_joy_right_six_axis_sensor_lifo),
            HS_HidSixAxisSensorStateAtomicStorage, six, sizeof six, g_samp);
}

static int hid_applet_res(SvcObj* o, IpcCtx* c) {
  if(c->cmd == 0) {
    out_copy_h(c, h_new(&g_hid_shm->o));
    return 0;
  }
  return stub_ok(o, c);
}

/* vibration. the game activates handles through IActiveVibrationDeviceList, then sends values per handle.
   we aggregate both LRA sides to the two host motors: low-frequency -> left, high-frequency -> right.
   handle byte order and inline command 201 follow libnx services/hid.c and services/hid.h. */
static struct {
  float low, lowf, high, highf;
  u8 active;
} g_vib[2]; /* device 0=left, 1=right */
static u8 g_vib_permission = 1, g_vib_list_created;
static int g_vib_trace;
static PMutex g_vib_mutex;

static int vib_side(u32 h) {
  u32 dev = (h >> 16) & 0xFF, id = (h >> 8) & 0xFF, style = h & 0xFF;
  if((h >> 24) || dev > 1 || (id != 0 && id != 0x20)) return -1;
  if(id == 0x20) {
    if(style != 4) return -1;
  } else if(style != 3 && style != 5 && !(style == 6 && dev == 0) && !(style == 7 && dev == 1))
    return -1;
  return (int)dev;
}

/* b25: a vibration handle of players 2..4 (npad id 1..3): the player, else 0. Their rumble goes straight to their controller */
static int vib_player(u32 h) {
  u32 dev = (h >> 16) & 0xFF, id = (h >> 8) & 0xFF, style = h & 0xFF;
  if((h >> 24) || dev > 1 || id < 1 || id >= SWR_PLAYERS) return 0;
  if(style != 3 && style != 5 && !(style == 6 && dev == 0) && !(style == 7 && dev == 1)) return 0;
  return (int)id;
}
static float g_vibx[SWR_PLAYERS][2][2]; /* [player][side][low, high] */
/* HD rumble (2026-12-30): the game's own values, each side's two strengths and their frequencies, to a backend whose controller can play
   them (joy2_seat.h: the Switch 2 Joy-Cons); every other controller gets the two motor strengths below, as before */
__attribute__((weak)) void backend_haptic_set(int player, const float v[2][4]) { (void)player, (void)v; }
static float g_vibhd[SWR_PLAYERS][2][4];
static void vib_hd_store(int pl, int side, const float v[4]) {
  float* o = g_vibhd[pl][side];
  for(int j = 0; j < 4; j += 2) {
    o[j] = isfinite(v[j]) ? (v[j] < 0 ? 0 : v[j] > 1 ? 1 : v[j]) : 0;
    o[j + 1] = isfinite(v[j + 1]) ? v[j + 1] : j ? 320.f : 160.f;
  }
}
/* after a call's values are in: both sides at once, so the two halves of one moment stay together */
static void vib_hd_commit(unsigned players) {
  if(!g_vib_permission) return;
  for(int p = 0; p < SWR_PLAYERS; p++)
    if(players >> p & 1) backend_haptic_set(p, g_vibhd[p]);
}
static void vibx_store(int pl, u32 h, const u8* p) {
  float v[4];
  memcpy(v, p, 16);
  int side = (h >> 16) & 1;
  vib_hd_store(pl, side, v);
  g_vibx[pl][side][0] = isfinite(v[0]) ? (v[0] < 0 ? 0 : v[0] > 1 ? 1 : v[0]) : 0;
  g_vibx[pl][side][1] = isfinite(v[2]) ? (v[2] < 0 ? 0 : v[2] > 1 ? 1 : v[2]) : 0;
  if(!g_vib_permission) return;
  float lo = fmaxf(g_vibx[pl][0][0], g_vibx[pl][1][0]), hi = fmaxf(g_vibx[pl][0][1], g_vibx[pl][1][1]);
  extern void backend_vibration_set_player(int player, float low, float high);
  backend_vibration_set_player(pl, lo, hi);
}

static void vib_store(int side, const u8* p) {
  if(side < 0 || side > 1) return;
  float v[4];
  memcpy(v, p, 16);
  for(int j = 0; j < 4; j++)
    if(!isfinite(v[j])) v[j] = j & 1 ? (j == 1 ? 160.f : 320.f) : 0;
  if(v[0] < 0) v[0] = 0;
  if(v[0] > 1) v[0] = 1;
  if(v[2] < 0) v[2] = 0;
  if(v[2] > 1) v[2] = 1;
  g_vib[side].low = v[0];
  g_vib[side].lowf = v[1];
  g_vib[side].high = v[2];
  g_vib[side].highf = v[3];
  if(g_vib[side].active) vib_hd_store(0, side, v);
}

static void vib_aggregate(void) {
  if(!g_vib_permission) return;
  float low = 0, high = 0;
  for(int s = 0; s < 2; s++)
    if(g_vib[s].active) {
      if(g_vib[s].low > low) low = g_vib[s].low;
      if(g_vib[s].high > high) high = g_vib[s].high;
    }
  extern void backend_vibration_set(float low, float high);
  backend_vibration_set(low, high);
}

static void vib_stop(void) {
  for(int s = 0; s < 2; s++) g_vib[s].low = g_vib[s].high = 0;
  memset(g_vibhd, 0, sizeof g_vibhd);
  extern void backend_vibration_stop(void);
  backend_vibration_stop();
}

/* 206 and Switch 2's 214: X-buffer 0 = handles, X-buffer 1 = 16-byte values. returns the pair count, -1 if malformed. */
static int vib_values(IpcCtx* c) {
  u64 ha, hs, va, vs;
  if(!buf_xs(c, 0, &ha, &hs) || !buf_xs(c, 1, &va, &vs) || !ha || !va || hs < 4 || vs < 16) return -1;
  u32 n = (u32)(hs / 4);
  if(n > (vs / 16)) n = (u32)(vs / 16);
  if(n > 256) n = 256;
  unsigned hd = 0;
  for(u32 k = 0; k < n; k++) {
    const u8* hp = (const u8*)GP(ha + (u64)k * 4);
    const u8* vp = (const u8*)GP(va + (u64)k * 16);
    u32 h;
    memcpy(&h, hp, 4);
    int side = vib_side(h), pl = side < 0 ? vib_player(h) : 0;
    if(side >= 0 && g_vib_permission) vib_store(side, vp), hd |= 1;
    if(pl) vibx_store(pl, h, vp), hd |= 1u << pl;
  }
  vib_hd_commit(hd);
  vib_aggregate();
  return (int)n;
}

static int hid_vibration_list(SvcObj* o, IpcCtx* c) {
  if(c->cmd == 0) {
    u32 h = in32(c, 0);
    int side = vib_side(h);
    pm_lock(&g_vib_mutex);
    if(side >= 0) g_vib[side].active = 1;
    pm_unlock(&g_vib_mutex);
    static int said;
    if(said++ < 8) LOG("hid: vibration activate handle=%08x side=%d\n", h, side);
  }
  (void)o;
  return 0;
} /* IActiveVibrationDeviceList: 0 ActivateVibrationDevice */

/* b33 Npad IMU (Switch 2 SDKs; research/b33/findings.md, from the game's own sdk module). nn::hid::EnableNpadImu hands the hid service
   (cmd 320: PID, one copy handle = transfer memory over the game's buffer, raw {aruid, size}) a buffer the SERVICE writes and the
   SDK's sensor fusion reads (GetNpadImuSamples -> UpdateSensorFusion -> nn::imu). Rings of 0x288 bytes: 16 samples of 0x28, then a u64
   write index (tail) at +0x280; the reader keeps its own read index and copies while read != tail. Ring per npad and sensor device:
   device 0 (left Joy-Con / a whole controller) buf + npad * 0x288, device 1 (right Joy-Con) buf + 0x1950 + npad * 0x288, Handheld
   buf + 0x32a0. A sample: i64 sampling number (from 1, +1 a sample), i64 ns since the previous one, float acc[3] in m/s^2 (face up:
   z -9.8), float gyro[3] in rad/s. The fusion assumes 200 Hz (gaps bridged at 5 ms a sample). Without it (stub, before b33) the game
   ran but never got a sample, so Nintendo Switch Sports Resort could not be played. The backend feeds each controller's own samples
   as SDL reads them (200 Hz from Joy-Cons; each half of a pair its own): hid_imu_sample. SWR_IMU=0: off (cmd 320 answered, no
   samples, as before) */
static PMutex g_imu_mutex;
static u64 g_imu_buf;                           /* guest address of the game's buffer, 0 = off */
static u64 g_imu_num[IMU_RINGS], g_imu_t[IMU_RINGS]; /* per ring: the last sampling number and sample time */
static int g_imu_log;
static void imu_ring_put(int ring, const float acc[3], const float gyro[3], u64 t_ns) {
  u64 dt = g_imu_t[ring] && t_ns > g_imu_t[ring] && t_ns - g_imu_t[ring] < 100000000ull ? t_ns - g_imu_t[ring] : 5000000ull;
  g_imu_t[ring] = t_ns;
  imu_ring_write(GP(g_imu_buf + imu_ring_off(ring)), (i64)++g_imu_num[ring], dt, acc, gyro);
}
/* one motion sample of player p (0..3) from the backend: side 0 the left Joy-Con, 1 the right one, -1 a whole controller (both
   devices get it: a game that shows it as a Joy-Con pair reads either half). acc in G, gyro in turns a second, the six-axis state's
   axes (PadMotion); t_ns the sensor's own time */
void hid_imu_sample(int p, int side, const float acc[3], const float gyro[3], u64 t_ns) {
  if(p < 0 || p >= SWR_PLAYERS) return;
  float acc_up[3], gyro_up[3];
  char k = g_single[p];
  if(side < 0 && k) { /* b38: a lone Joy-Con shown upright: its motion upright too */
    memcpy(acc_up, acc, 12);
    memcpy(gyro_up, gyro, 12);
    single_turn(k, acc_up);
    single_turn(k, gyro_up);
    acc = acc_up;
    gyro = gyro_up;
  }
  if(side == 0 || side == 1) six_side_queue(p, side, acc, gyro, t_ns); /* the classic six-axis states, each half its own */
  if(!g_imu_buf) return;
  pm_lock(&g_imu_mutex);
  if(g_imu_buf && (p == 0 || g_px_shown[p])) {
    if(side <= 0) imu_ring_put(p, acc, gyro, t_ns);
    if(side != 0) imu_ring_put(10 + p, acc, gyro, t_ns);
    extern int g_opt_docked;
    static int both = -1;
    if(both < 0) both = getenv("SWR_PAD_BOTH") && atoi(getenv("SWR_PAD_BOTH"));
    if(p == 0 && (both || !g_opt_docked)) imu_ring_put(20, acc, gyro, t_ns);
    if(g_imu_log > 0 && g_imu_num[side == 1 ? 10 + p : p] % (u64)g_imu_log == 1) {
      int r = side == 1 ? 10 + p : p;
      LOG("hid: imu p%d side %d #%llu acc %+.3f %+.3f %+.3f G gyro %+.4f %+.4f %+.4f turns/s (write index %llu)\n", p + 1, side,
          (unsigned long long)g_imu_num[r], acc[0], acc[1], acc[2], gyro[0], gyro[1], gyro[2],
          (unsigned long long)(gr64(g_imu_buf + imu_ring_off(r) + 0x280)));
      /* SWR_IMU_PEEK=<guest address of the SDK's Npad IMU state> (a diagnostic: Nintendo Switch Sports Resort v65536, sdk module base
         + 0x1056c48): the buffer the SDK holds (+8) and its read index of this ring (+0x10 + npad * 8, device 1 +0x60 + npad * 8) */
      static u64 peek = 1;
      if(peek == 1) peek = getenv("SWR_IMU_PEEK") ? strtoull(getenv("SWR_IMU_PEEK"), NULL, 0) : 0;
      if(peek) {
        char ix[96];
        int k = 0;
        for(int i = 0; i < IMU_RINGS; i++) k += snprintf(ix + k, sizeof ix - (size_t)k, "%llx", (unsigned long long)(gr64(peek + 0x10 + (u64)i * 8) & 15));
        LOG("hid: imu sdk state: buffer 0x%llx, read index %llu (all rings: %s)\n", (unsigned long long)gr64(peek + 8),
            (unsigned long long)gr64(peek + (side == 1 ? 0x60 : 0x10) + (u64)p * 8), ix);
      }
    }
  }
  pm_unlock(&g_imu_mutex);
}
/* the motion watch's once-a-minute line (backend): 1 when the game has a motion buffer, and how many samples went into it since */
int hid_imu_state(unsigned long long* written) {
  pm_lock(&g_imu_mutex);
  int on = g_imu_buf != 0;
  u64 n = 0;
  for(int i = 0; i < IMU_RINGS; i++) n += g_imu_num[i];
  pm_unlock(&g_imu_mutex);
  *written = n;
  return on;
}
static void imu_enable(IpcCtx* c) {
  static int off = -1;
  if(off < 0) {
    off = getenv("SWR_IMU") && !atoi(getenv("SWR_IMU"));
    g_imu_log = getenv("SWR_IMU_LOG") ? atoi(getenv("SWR_IMU_LOG")) : 0;
  }
  KTmem* t = c->ncopy > 0 ? (KTmem*)h_get_type(c->copy_h[0], KO_TMEM) : NULL;
  if(!t || t->size < IMU_USED) {
    LOG("hid: EnableNpadImu without a usable buffer (%s, size 0x%llx): no motion samples\n", t ? "too small" : "no transfer memory",
        t ? (unsigned long long)t->size : 0ull);
    return;
  }
  pm_lock(&g_imu_mutex);
  memset(GP(t->addr), 0, IMU_USED);
  memset(g_imu_num, 0, sizeof g_imu_num);
  memset(g_imu_t, 0, sizeof g_imu_t);
  g_imu_buf = off ? 0 : t->addr;
  pm_unlock(&g_imu_mutex);
  LOG("hid: EnableNpadImu: buffer 0x%llx, 0x%llx bytes%s\n", (unsigned long long)t->addr, (unsigned long long)t->size,
      off ? " (SWR_IMU=0: no samples)" : "");
}
static void imu_disable(void) {
  pm_lock(&g_imu_mutex);
  int was = g_imu_buf != 0;
  g_imu_buf = 0;
  pm_unlock(&g_imu_mutex);
  if(was) LOG("hid: DisableNpadImu\n");
}

static u64 g_hold_type = 0, g_comm_mode = 0, g_handheld_mode = 0;

static int hid_dispatch(SvcObj* o, IpcCtx* c) {
  switch(c->cmd) {
    case 0: out_obj(c, svcobj_new("IAppletResource", hid_applet_res, 0)); return 0;
    case 40: out_copy_h(c, h_new(&kevent_new("xpad id", 0)->o)); return 0; /* AcquireXpadIdEventHandle */
    case 55:
    case 59: out64(c, 0); return 0; /* GetXpadIds: none */
    case 58:
    case 62: out_copy_h(c, h_new(&kshmem_new(0x1000, "hid lifo")->o)); return 0;
    case 68:
    case 82: out8(c, 1); return 0; /* IsSixAxisSensorFusionEnabled / AtRest */
    case 69:
    case 70:
    case 71:
    case 72:
    case 73:
    case 74:
    case 75:
    case 76:
    case 77:
    case 78:
    case 79:
    case 80:
    case 81:
    case 83:
    case 84:
    case 85:
    case 86:
    case 88: { /* GetSixAxisSensorIcInformation (2026-12-10): the motion chip's ranges, 0xC8 bytes of floats. an empty buffer and
                  Nintendo Switch Sports Resort set terminate result 0x2a2 and aborted as soon as a sport was picked. a Joy-Con's
                  documented chip: gyro 2000 dps, accelerometer 8 G, with their calibration windows */
      u64 a = 0, s = 0;
      buf_out(c, 0, &a, &s);
      if(a && s >= 0xC8) {
        static const float ic[50] = {
            2000.0f,                                                                     /* angular rate, dps */
            -10.0f,  -10.0f,  -10.0f,  10.0f,   10.0f,   10.0f,                          /* gyro zero window */
            0.95f,   -0.003f, -0.003f, -0.003f, 0.95f,   -0.003f, -0.003f, -0.003f, 0.95f, /* gyro scale low */
            1.05f,   0.003f,  0.003f,  0.003f,  1.05f,   0.003f,  0.003f,  0.003f,  1.05f, /* gyro scale high */
            8.0f,                                                                        /* acceleration range, G */
            -0.0612f, -0.0612f, -0.0612f, 0.0612f, 0.0612f, 0.0612f,                     /* accel zero window */
            0.95f,   -0.016f, -0.016f, -0.016f, 0.95f,   -0.016f, -0.016f, -0.016f, 0.95f, /* accel scale low */
            1.05f,   0.016f,  0.016f,  0.016f,  1.05f,   0.016f,  0.016f,  0.016f,  1.05f};
        memcpy(GP(a), ic, sizeof ic);
      }
      return 0;
    }
    case 87:
    case 89:
      if(c->cmd == 71 || c->cmd == 73 || c->cmd == 79 || c->cmd == 84 || c->cmd == 86) {
        out32(c, 0);
        out32(c, 0);
      }
      return 0;
    case 320: imu_enable(c); return 0; /* EnableNpadImu (b33) */
    case 321: imu_disable(); return 0;  /* DisableNpadImu */
    case 100: { /* SetSupportedNpadStyleSet */
      /* only a change sets No1 up again and signals its style event (2026-12-10, as nxnative's host: "a change of supported
         styles signals the npad's style event"). Nintendo Switch Sports Resort sets the same styles (0x6) hundreds of times;
         each call re-signalled, read by the game as player 1's controller changing. SWR_HID_STYLE_EVERY=1: every call, as before */
      u32 v = in32(c, 0);
      static int every = -1;
      if(every < 0) every = getenv("SWR_HID_STYLE_EVERY") && atoi(getenv("SWR_HID_STYLE_EVERY"));
      static int set_once;
      int changed = !set_once || v != g_style_supported;
      set_once = 1;
      if(changed) LOG("hid: the game takes styles %x (was %x)\n", v, g_style_supported); /* b38: every change, the ipc log stops at 12 */
      g_style_supported = v;
      if(changed || every) no1_setup();
      return 0;
    }
    case 101: out32(c, g_style_supported); return 0;
    case 106: {
      u32 id = in32(c, 0);
      int i = id == 0x20 ? 8 : id == 0x10 ? 9 : (int)(id & 7);
      if(!g_style_ev[i]) {
        g_style_ev[i] = kevent_new("npad style", 0);
        kobj_ref(&g_style_ev[i]->o);
        kevent_signal(g_style_ev[i]);
      }
      out_copy_h(c, h_new(&g_style_ev[i]->o));
      return 0;
    }
    case 107: {
      u32 id = in32(c, 0);
      static int legacy = -1;
      if(legacy < 0) legacy = getenv("SWR_HID_DISCONNECT_OLD") && atoi(getenv("SWR_HID_DISCONNECT_OLD")); /* DisconnectNpad */
      if(id == 0 && !legacy && !g_no1_gone) {
        g_no1_gone = 1;
        LOG("hid: the game disconnected No1 (it reads disconnected while no input goes to it)\n");
        if(g_style_ev[0]) kevent_signal(g_style_ev[0]);
      }
      return 0;
    }
    case 108: {
      u32 id = in32(c, 0);
      u64 led = id < 8 ? (1ull << id) : 0;
      out64(c, led);
      return 0;
    } /* GetPlayerLedPattern */
    case 120:
      g_hold_type = in64(c, 8);
      if(g_hold_type == 0 && !g_hold_upright && single_on()) { /* b38: Vertical: lone Joy-Cons are shown upright from now on */
        g_hold_upright = 1;
        LOG("hid: the game holds Joy-Cons upright: a lone Joy-Con is shown as one, upright\n");
        if(g_hid_shm) single_restyle(kshmem_ptr(g_hid_shm));
      }
      return 0;
    case 121: out64(c, g_hold_type); return 0; /* GetNpadJoyHoldType */
    case 127: g_handheld_mode = in64(c, 8); return 0;
    case 128: out64(c, g_handheld_mode); return 0; /* GetNpadHandheldActivationMode */
    case 129: out32(c, 0); return 0; /* GetNpadFullKeyGripColor... */
    case 133:
    case 134:
    case 135:
    case 136:
    case 137:
    case 138: out8(c, 0); return 0;
    case 200: {
      u32 h = in32(c, 0);
      u32 dev = (h >> 16) & 0xFF;
      out32(c, 1);
      out32(c, dev == 0 ? 1 : 2);
      return 0;
    } /* GetVibrationDeviceInfo: LRA, left/right */
    case 201: { /* SendVibrationValue: handle, inline four floats, padding, aruid (libnx hid.c). */
      u32 h = in32(c, 0);
      int side = vib_side(h);
      if(side >= 0 && g_vib_permission && c->raw_size >= 20) {
        vib_store(side, c->raw + 4);
        vib_aggregate();
        vib_hd_commit(1);
      } else if(side < 0 && vib_player(h) && c->raw_size >= 20) {
        vibx_store(vib_player(h), h, c->raw + 4);
        vib_hd_commit(1u << vib_player(h));
      }
      static int said;
      if(said++ < 8)
        LOG("hid: vibration single handle=%08x side=%d raw=%u active=%d permitted=%d\n", h, side, c->raw_size,
            side >= 0 ? g_vib[side].active : 0, g_vib_permission);
      return 0;
    }
    case 202: {
      float v[4] = {0.f, 160.f, 0.f, 320.f};
      int side = vib_side(in32(c, 0));
      if(side >= 0 && g_vib[side].active) {
        v[0] = g_vib[side].low;
        v[1] = g_vib[side].lowf;
        v[2] = g_vib[side].high;
        v[3] = g_vib[side].highf;
      }
      outbytes(c, v, 16);
      return 0;
    } /* GetActualVibrationValue */
    case 203:
      g_vib_list_created = 1;
      out_obj(c, svcobj_new("IActiveVibrationDeviceList", hid_vibration_list, 0));
      return 0;
    case 204: {
      u8 p = in8(c, 0);
      g_vib_permission = p != 0;
      if(!p) vib_stop();
      return 0;
    } /* PermitVibration */
    case 205: out8(c, g_vib_permission); return 0; /* IsVibrationPermitted */
    case 206:
    case 214: { /* SendVibrationValues / Switch 2 SendVibrationValuesInMode (raw u64 mode + aruid, same buffers).
      Switch 2 games (Mario Kart World, Donkey Kong Bananza) send all their rumble through 214, every frame. */
      int n = vib_values(c);
      static int said;
      if(n >= 0 &&
         (said++ < 8 || (g_vib_trace && (g_vib[0].low > 0 || g_vib[0].high > 0 || g_vib[1].low > 0 || g_vib[1].high > 0))))
        LOG("hid: vibration batch cmd=%u mode=%u count=%d active=%d,%d low=%.3f,%.3f high=%.3f,%.3f permitted=%d\n", c->cmd,
            c->cmd == 214 && c->raw_size >= 4 ? in32(c, 0) : 0, n, g_vib[0].active, g_vib[1].active, g_vib[0].low, g_vib[1].low,
            g_vib[0].high, g_vib[1].high, g_vib_permission);
      return 0;
    }
    case 213: { /* SendVibrationValueInMode (17.0.0+): 0x18 raw bytes then aruid; the value is at 0x08 and the handle at
      0x04 (mode first) or 0x00. a mode never passes as a handle, so the first offset with a valid handle wins. */
      if(c->raw_size >= 0x18) {
        u32 h = in32(c, 4);
        int side = vib_side(h);
        if(side < 0) {
          h = in32(c, 0);
          side = vib_side(h);
        }
        if(side >= 0 && g_vib_permission) {
          vib_store(side, c->raw + 8);
          vib_aggregate();
          vib_hd_commit(1);
        }
        static int said;
        if(said++ < 8) LOG("hid: vibration in-mode handle=%08x side=%d raw=%u\n", h, side, c->raw_size);
      }
      return 0;
    }
    case 211:
    case 220: {
      u32 h = in32(c, 0);
      int side = vib_side(h), pl = vib_player(h);
      out8(c, side >= 0 || (pl && g_px_shown[pl]));
      return 0;
    } /* IsVibrationDeviceMounted / Switch 2 IsOunceVibrationDeviceMounted */
    case 208: {
      u64 v = 0;
      outbytes(c, &v, 8);
      return 0;
    } /* GetActualVibrationGcErmCommand: 8-byte Stop */
    case 400: out8(c, 0); return 0; /* IsUsbFullKeyControllerEnabled */
    case 1000: g_comm_mode = in64(c, 8); return 0;
    case 1001: out64(c, g_comm_mode); return 0;
    case 1003: out8(c, 0); return 0;
    case 102: { /* SetSupportedNpadIdType: an X buffer of u32 npad ids (b25: players 2..4 show only on npads the game takes) */
      u64 a, n;
      if(buf_xs(c, 0, &a, &n) && a && n >= 4) {
        u32 m = 0;
        for(u64 k = 0; k + 4 <= n && k < 64; k += 4) {
          u32 id;
          memcpy(&id, GP(a + k), 4);
          if(id < 8) m |= 1u << id;
        }
        if(m != g_ids_supported) {
          g_ids_supported = m;
          LOG("hid: the game takes npads %02x (players up to %d)\n", m, swr_players_wanted());
        }
      }
      return 0;
    }
    case 103:
    case 104:
    case 109:
    case 122:
    case 123:
    case 124:
    case 125:
    case 126:
    case 130:
    case 131:
    case 132:
    case 207:
    case 209:
    case 210:
    case 212:
    case 1002:
    case 1004:
    case 300:
    case 301:
    case 302:
    case 303:
    case 304:
    case 305:
    case 306:
    case 307:
    case 308:
    case 309:
    case 310:
    case 311:
    case 312:
    case 313:
    case 314:
    case 315:
    case 316:
    case 317:
    case 60:
    case 61:
    case 63:
    case 64:
    case 65:
    case 66:
    case 67:
    case 91:
    case 1:
    case 11:
    case 21:
    case 31:
    case 32:
    case 51:
    case 56: return 0;
  }
  return stub_ok(o, c);
}

static int hid_disp(SvcObj* o, IpcCtx* c) {
  int vibration = c->cmd >= 200 && c->cmd <= 220;
  if(vibration) pm_lock(&g_vib_mutex);
  int r = hid_dispatch(o, c);
  if(vibration) pm_unlock(&g_vib_mutex);
  return r;
}

static SvcObj* new_hid(void) {
  return svcobj_new("hid", hid_disp, 0);
}

static int hidsys_disp(SvcObj* o, IpcCtx* c) {
  (void)o;
  (void)c;
  return 0;
}

static SvcObj* new_hidsys(void) {
  return svcobj_new("hid:sys", hidsys_disp, 0);
}

/* No1 is one controller so it gets exactly one style bit: a pro controller if the game takes it, if not dual
   joycons. two bits at once (FullKey|JoyDual) never happens on hw and nn::hid::GetVibrationDeviceHandles aborts on
   it (kirby and the forgotten land at boot) */
static void no1_plain(u8* b) {
  if((g_style_supported & 1) || !(style_sup() & (1u << 2)))
    npad_setup(b, 0, 1u << 0, 1u << 0); /* FullKey, device: Pro Controller */
  else
    npad_setup(b, 0, 1u << 2, (1u << 4) | (1u << 5)); /* JoyDual, devices: left + right Joy-Con */
}
static void no1_setup(void) {
  if(!g_hid_shm) return;
  u8* b = kshmem_ptr(g_hid_shm);
  char k = 0;
  u32 st = single_style(0, &k, NULL, NULL, NULL); /* b38: a lone Joy-Con, upright */
  g_single[0] = k;
  g_single_style[0] = st;
  if(k)
    npad_setup_single(b, 0, k, st);
  else
    no1_plain(b);
  if(g_style_ev[0]) kevent_signal(g_style_ev[0]);
}

void svc_hid_init(void) {
  pm_init(&g_vib_mutex);
  pm_init(&g_imu_mutex);
  g_vib_trace = getenv("SWR_CONTROLLER_TRACE") && atoi(getenv("SWR_CONTROLLER_TRACE"));
  g_hid_shm = kshmem_new(0x40000, "hid");
  kobj_ref(&g_hid_shm->o);
  u8* b = kshmem_ptr(g_hid_shm);
  no1_setup();
  {
    extern int g_opt_docked;
    int both = getenv("SWR_PAD_BOTH") && atoi(getenv("SWR_PAD_BOTH"));
    if(both || !g_opt_docked)
      npad_setup(b, 8, 1u << 1, (1u << 2) | (1u << 3)); /* Handheld */
    else
      npad_setup(b, 8, 0, 0); /* docked: no console attached */
  }
  hid_update();
  hid_update();
  svc_register("hid", new_hid);
  svc_register("hid:sys", new_hidsys);
}
