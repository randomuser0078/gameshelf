/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the GNU Affero General Public License v3.0, see LICENSE.txt and NOTICE.txt.
   Forks and derived works have to keep the credit to SwitchRecomp by MZ Labs and the startup screen. */
/* The in-game overlay (overlay.h, 2026-12-06): FPS counter, pause menu, keyboard. Our own code; the look follows Game Shelf
   (black stage, red #dc1f26, Noto Sans).

   How it works. Everything is drawn on the CPU into one canvas the size of the window (premultiplied RGBA8) by the present
   thread, inside swr_ovl_compose, and only when something changed; vk_present.c uploads the changed rectangle and blends the
   canvas over the game's picture in its present pass. The darkening behind a menu is a number for that pass (no pixels), so it
   fades for free. Input comes from the main thread (ovl_key / ovl_pad, from the backend's poll) and only changes the state
   under g_lk; the drawing reads a copy of it.
   Pause: the game's thread waits in nvnWindowAcquireTexture (swr_ovl_hold) while the menu is open, the way a long vsync
   would hold it, and the present thread keeps showing the last frame with the menu over it (swr_ovl_needs_present). The
   keyboard is modal the same way: the game's thread waits in plat_text_input for the text. */
#include "version.h"
#ifndef OVL_TEST
#include "rt.h"
#else
#include "overlay_test_stubs.h"
#endif
#include "overlay.h"
#include <math.h>
#include <stdatomic.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <time.h>

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "../third_party/stb/stb_truetype.h"
#include "overlay_fonts.h"
#include "overlay_look_fonts.h"
#include "overlay_icons.h"
#include "bind_edit.h"
#include "bt_pair.h"
#ifndef _WIN32
#include "pad_battery.h"
#endif
#define SWR_OVL_PLAYERS 4 /* rt.h SWR_PLAYERS */

/* ------------------------------------------------------------------ state (g_lk) */
enum { M_NONE, M_MENU, M_KEYS };
static PMutex g_lk;
static int g_lk_init;
static volatile int g_enabled = 1;          /* ini overlay=0: off */
static volatile int g_ready;                /* the Vulkan present has asked for the overlay */
static volatile int g_mode;                 /* M_* */
static volatile float g_shold;               /* the live controller test: South held towards ending it, 0..1 (draw_live_card's ring) */
static volatile int g_tlive;                 /* the tuning page's live controller test is running (R_TLIVE) */
static int g_tip_on = 1, g_tip_shown;       /* the "how to play" page (tip_text below): ini skate_tip; shown already this run */
static volatile int g_tip_req;
static int g_fp_note = 1;                   /* ini first_play_note (b19, first_play_note below) */
static volatile int g_fps_mode;             /* the ini value: 0 off, 1 FPS, 2 FPS + graph, 3 minimal (the number only), 4 full (b27) */
static const int FPS_ORDER[5] = {0, 3, 1, 2, 4};   /* what F6 and the menu step through */
static int fps_pos(int m) {
  for(int i = 0; i < 5; i++)
    if(FPS_ORDER[i] == m) return i;
  return 0;
}
static volatile int g_home_req;             /* the Home button, from the pad thread */
static volatile int g_home_seat = -1;       /* whose controller it was (ovl_home_seat), -1: not said */
static int g_menu_seat = -1;                /* the player whose controller opened the menu (the header shows its battery), -1: the keyboard / by itself */
/* pausing by itself (b22): the settings, the reports from the backend and why the menu is open */
enum { WHY_NONE, WHY_PAD, WHY_PAD_BACK, WHY_FOCUS, WHY_ASK }; /* WHY_ASK (b39): the game's controller applet wants more players */
static volatile int g_clock24; /* ini clock_24h: the menu's clock, 0 = 12-hour (the default) */
static volatile int g_pause_pad = 1, g_pause_focus = 0; /* ini pause_on_disconnect, pause_on_focus_loss */
/* Sound and picture (b23): ini volume (0..100), mute, background_audio (0 the same, 1 quieter, 2 silent), present_mode (0 vsync,
   1 fast = mailbox, 2 off = immediate). g_unfocused: the window has not got the focus (g_unfocus_ns is cleared once it is seen) */
static volatile int g_volume = 100, g_mute = 0, g_bg_audio = 1, g_present = 0, g_unfocused;
__attribute__((weak)) void vkp_set_mode(int mode) { (void)mode; } /* nvn/vk/vk_present.c (vulkan only) */
__attribute__((weak)) int vkp_modes(void) { return 0; }           /* the modes the screen offers, 1 << mode; 0 not known */
__attribute__((weak)) uint64_t vkp_pipeline_misses(void) { return 0; } /* nvn/vk/vk_pipe.c: pipelines queued by draws so far (b19) */
static int present_offered(int m) { /* Vsync: a mode the screen lacks is left out (Fast falls back to On, Off as well) */
  int k = vkp_modes();
  return !m || !k || (k >> m & 1);
}
static uint64_t g_pad_lost_ns, g_unfocus_ns;  /* when the controller went away / the focus left (0: not now); __atomic */
static volatile int g_pad_back_req;           /* a controller connected */
static int g_why;                             /* why the menu opened by itself (WHY_*), WHY_NONE when opened by the player */
static int g_ask_min;                         /* WHY_ASK: the players the game asks for at least */
static volatile unsigned g_rev = 1;         /* bumped on every change the canvas has to show */
static char g_title[128] = "Game";
static uint64_t g_t_start;
static int g_page, g_sel[OVL_PAGES], g_last_pad;    /* menu page, the selected row per page, the last input was a pad */
static uint64_t g_open_ns;                  /* when the menu or keyboard opened (fade) */
static uint64_t g_suppress;                 /* buttons held when a menu closed: the game gets them only after a release */
/* the same for the inputs that do not come through ovl_pad (2026-12-30): players 2..4, and any player's lone upright Joy-Con, which the game reads
   straight from its seat. All bits at the close, then what each is still holding */
static _Atomic uint64_t g_suppress_seat[2][SWR_OVL_PLAYERS];
static void suppress_seats(void) {
  for(int i = 0; i < 2 * SWR_OVL_PLAYERS; i++) atomic_store(&g_suppress_seat[i / SWR_OVL_PLAYERS][i % SWR_OVL_PLAYERS], ~0ull);
}
uint64_t ovl_suppress_seat(int lone, int seat, uint64_t b) {
  if(seat < 0 || seat >= SWR_OVL_PLAYERS) return b;
  _Atomic uint64_t* p = &g_suppress_seat[!!lone][seat];
  if(!atomic_load(p) || g_mode != M_NONE) return b;
  return b & ~(atomic_fetch_and(p, b) & b);
}
static int g_shot_in;                       /* presents until the screenshot the menu asked for */
static char g_toast[96];
static uint64_t g_toast_until;
/* keyboard */
static uint32_t g_kb_text[512];
static int g_kb_len, g_kb_caret, g_kb_max, g_kb_shift, g_kb_row, g_kb_col;
static volatile int g_kb_done;              /* 1 OK, 2 cancel */
/* the mouse (2026-12-09): the areas the last drawing made clickable, in canvas pixels. Drawn into g_hit_new by the present thread, then
   published to g_hit under g_lk for the main thread's ovl_mouse. A later area lies on top of an earlier one */
enum { H_ROW, H_DEC, H_INC, H_CELL, H_KEY, H_KBOT, H_CARD, H_UP, H_DOWN, H_TAB, H_SUGG };
typedef struct {
  float x0, y0, x1, y1;
  int kind, a, b;
} Hit;
enum { HIT_MAX = 160 };
static Hit g_hit[HIT_MAX], g_hit_new[HIT_MAX];
static int g_nhit, g_nhit_new;
static int g_mouse; /* the last input was the mouse */
static int CW, CH; /* the canvas size (the drawing code below) */
/* The looks (2026-12-31): Game Shelf's Options > Settings > Look, passed as SWR_LOOK (with the game's colours in SWR_LOOK_ACCENT and
   SWR_LOOK_DEEP). They only draw differently (overlay_looks.h); rows, values and input are the same code. Classic (the default,
   anything unknown) is drawn exactly as before there were looks */
enum { LK_CLASSIC, LK_LAYERS, LK_DIAL, LK_CLEAN, LK_CINEMA, LK_GLASS };
static int lk_id(void) {
  static int v = -1;
  if(v < 0) {
    const char* e = getenv("SWR_LOOK");
    v = !e ? 0 : !strcmp(e, "layers") ? LK_LAYERS : !strcmp(e, "dial") ? LK_DIAL : !strcmp(e, "clean") ? LK_CLEAN : !strcmp(e, "cinema") ? LK_CINEMA : !strcmp(e, "glass") ? LK_GLASS : 0;
  }
  return v;
}
static int g_hit_slant; /* the areas of g_hit lie on Layers' slant: lk_unslant() turns the pointer into them */
static int lk_moving(uint64_t now);
static void lk_unslant(float* x, float* y);
/* the Controls page (2026-12-09): this game's bindings as the ini has them (read when the page opens, changed only here), the column
   (0 keyboard, 1 controller), the first row shown, and the wait for a key or a button (g_cap 1 / 2) for action g_cap_act */
static char g_b_layout[32] = "switch", g_b_bmap[512], g_b_kmap[2048];
/* 2026-12-28: the page's changes wait for Apply, as in Game Shelf's Controls panel: g_b_* is what the page shows, g_s_* what the game
   uses (the ini). OVL_PAGE_CASK asks "apply?" when the page is left with changes; g_cask_close: the menu was closing, so it closes after
   the answer */
static char g_s_bmap[512], g_s_kmap[2048];
static int g_cask_close;
#define PAGE_YN(p) ((p) == OVL_PAGE_QUIT || (p) == OVL_PAGE_CASK) /* a question with two buttons side by side */
#define PAGE_YN_H(p) (PAGE_YN(p) && !lk_id()) /* (a look has them one above the other: up and down answer too) */
static int g_ccol, g_cscroll, g_cvis = 12;
static volatile int g_cap;
static int g_cap_act, g_cap_armed, g_cap_release;
static uint64_t g_cap_until;
/* frame times (the present thread only) */
enum { FT_N = 240 };
static float g_ft[FT_N];
static uint64_t g_ft_t[FT_N];
enum { HITCH_N = 64 };                      /* b27: the last hitches (frame_time), for the Full view's last 10 s */
static uint64_t g_hitch_t[HITCH_N];
static float g_hitch_ms[HITCH_N];
static int g_hitch_i;
static int g_ft_n, g_ft_i;
static uint64_t g_last_game_ns;
static float g_fps_shown, g_ms_shown, g_low_shown;
static uint64_t g_fps_at;

static void lk(void) {
  if(!g_lk_init) {
    pm_init(&g_lk);
    g_lk_init = 1;
  }
  pm_lock(&g_lk);
}
static void ulk(void) {
  pm_unlock(&g_lk);
}
static void changed(void) {
  __atomic_add_fetch(&g_rev, 1, __ATOMIC_RELEASE);
}

/* ------------------------------------------------------------------ backend defaults (a backend without these: the rows hide) */
__attribute__((weak)) int backend_fullscreen_get(void) {
  return -1;
}
__attribute__((weak)) void backend_fullscreen_set(int on) {
  (void)on;
}
/* 0 windowed, 1 borderless window, 2 fullscreen; -1: this backend has no display modes (the Fullscreen row instead) */
__attribute__((weak)) int backend_display_mode_get(void) {
  return -1;
}
__attribute__((weak)) void backend_display_mode_set(int m) {
  (void)m;
}
__attribute__((weak)) int backend_mouse_mode_get(void) {
  return -1;
}
__attribute__((weak)) void backend_mouse_mode_set(int on) {
  (void)on;
}
/* the mouse's sensitivity in percent (10..500) and its inversion (bit 0 left / right, bit 1 up / down); -1: not in this backend */
__attribute__((weak)) int backend_mouse_sens_get(void) {
  return -1;
}
__attribute__((weak)) void backend_mouse_sens_set(int percent) {
  (void)percent;
}
__attribute__((weak)) int backend_mouse_invert_get(void) {
  return -1;
}
__attribute__((weak)) void backend_mouse_invert_set(int bits) {
  (void)bits;
}
/* the game's profile (profile.c); a build without it has no per-game hints */
__attribute__((weak)) const char* profile_str(const char* key, const char* def) {
  (void)key;
  return def;
}
__attribute__((weak)) void backend_screenshot(void) {}
__attribute__((weak)) int backend_players_max(void) {
  return -1;
}
__attribute__((weak)) void backend_players_max_set(int n) {
  (void)n;
}
__attribute__((weak)) int backend_keyboard_player(void) {
  return -1;
}
__attribute__((weak)) void backend_keyboard_player_set(int p) {
  (void)p;
}
__attribute__((weak)) int backend_player_name(int seat, char* out, int n) {
  (void)seat;
  if(n > 0) out[0] = 0;
  return 0;
}
__attribute__((weak)) int backend_pad_battery(int seat, int* percent, int* charging, int* low) {
  (void)seat;
  *percent = -1;
  *charging = *low = 0;
  return 0;
}
__attribute__((weak)) void backend_player_claim(int seat) {
  (void)seat;
}
__attribute__((weak)) int backend_player_claiming(void) {
  return 0;
}
/* b24 (a backend without controller tuning: no controller, so the page shows only "No controller connected") */
__attribute__((weak)) int backend_tune_get(int seat, PadTune* out) {
  (void)seat;
  (void)out;
  return 0;
}
__attribute__((weak)) void backend_tune_set(int seat, const PadTune* t) {
  (void)seat;
  (void)t;
}
__attribute__((weak)) int backend_tune_motion(int seat) {
  (void)seat;
  return 0;
}
__attribute__((weak)) void backend_tune_rumble_test(int seat) {
  (void)seat;
}
__attribute__((weak)) int backend_tune_live(int seat, int32_t ax[6], uint64_t* pb) {
  (void)seat;
  (void)ax;
  (void)pb;
  return 0;
}
__attribute__((weak)) int backend_tune_s2(int seat) {
  (void)seat;
  return 0;
}
__attribute__((weak)) int backend_tune_kind(int seat, uint32_t* xheld) {
  (void)seat;
  *xheld = 0;
  return 'g';
}
__attribute__((weak)) void backend_overlay_opened(void) {}
__attribute__((weak)) int backend_joycons_get(void) { /* b39: no Joy-Cons row */
  return -1;
}
__attribute__((weak)) void backend_seat_kinds(char out[4]) {
  memset(out, 0, 4);
}
__attribute__((weak)) void backend_joycons_set(int paired) {
  (void)paired;
}
__attribute__((weak)) int backend_joycons_busy(void) {
  return 0;
}
__attribute__((weak)) int mcam_get_native(void) {
  return -1;
}
__attribute__((weak)) void backend_ini(const char* k, const char* v) {
  (void)k;
  (void)v;
}
__attribute__((weak)) int backend_key_rebind(void) {
  return 0;
}
__attribute__((weak)) uint64_t backend_pad_physical(void) {
  return 0;
}
__attribute__((weak)) void ini_copy(const char* k, const char* def, char* out, int n) {
  (void)k;
  snprintf(out, (size_t)n, "%s", def);
}
__attribute__((weak)) void mcam_set_native(int on) {
  (void)on;
}
__attribute__((weak)) void ini_set(const char* k, const char* v) {
  (void)k;
  (void)v;
}
extern int g_opt_fps;

/* the game's name as Game Shelf shows it: its games.json, the entry whose "exe" ends in this program's name (a check's copy of the
   game has the same name). A small scanner: strings with their escapes, members of the objects one level inside the list */
static int json_str(const char** pp, char* out, int n) {
  const char* p = *pp;
  if(*p != '"') return 0;
  p++;
  int k = 0;
  while(*p && *p != '"') {
    uint32_t c = (unsigned char)*p++;
    if(c == '\\' && *p) {
      char e = *p++;
      c = e == 'n' ? '\n' : e == 't' ? '\t' : e;
      if(e == 'u') {
        c = (uint32_t)strtoul((char[5]){p[0], p[1], p[2], p[3], 0}, NULL, 16);
        p += 4;
      }
      if(c >= 0x80) {
        if(c < 0x800) {
          if(k < n - 3) {
            out[k++] = (char)(0xC0 | c >> 6);
            out[k++] = (char)(0x80 | (c & 63));
          }
        } else if(k < n - 4) {
          out[k++] = (char)(0xE0 | c >> 12);
          out[k++] = (char)(0x80 | ((c >> 6) & 63));
          out[k++] = (char)(0x80 | (c & 63));
        }
        continue;
      }
    }
    if(k < n - 1) out[k++] = (char)c;
  }
  out[k] = 0;
  *pp = *p ? p + 1 : p;
  return 1;
}
static void title_from_shelf(const char* exe) {
  if(!exe || !*exe) return;
  char path[1200];
  const char *x = getenv("XDG_DATA_HOME"), *h = getenv("HOME");
  if(x && *x)
    snprintf(path, sizeof path, "%s/gameshelf/games.json", x);
  else if(h)
    snprintf(path, sizeof path, "%s/.local/share/gameshelf/games.json", h);
  else
    return;
  FILE* f = fopen(path, "rb");
  if(!f) return;
  char* b = (char*)malloc(1 << 20);
  size_t n = b ? fread(b, 1, (1 << 20) - 1, f) : 0;
  fclose(f);
  if(!b) return;
  b[n] = 0;
  int depth = 0;
  char key[64] = "", t[128] = "", e[1024] = "", v[1024];
  int want_val = 0;
  for(const char* p = b; *p;) {
    if(*p == '"') {
      if(!json_str(&p, v, sizeof v)) break;
      if(depth == 3 && want_val) {
        if(!strcmp(key, "title"))
          snprintf(t, sizeof t, "%s", v);
        else if(!strcmp(key, "exe"))
          snprintf(e, sizeof e, "%s", v);
        want_val = 0;
      } else if(depth == 3) {
        snprintf(key, sizeof key, "%s", v);
      }
      continue;
    }
    if(*p == ':')
      want_val = 1;
    else if(*p == ',')
      want_val = 0;
    else if(*p == '{' || *p == '[') {
      depth++;
      if(depth == 3) {
        t[0] = e[0] = 0;
      }
      want_val = 0;
    } else if(*p == '}' || *p == ']') {
      if(depth == 3 && t[0] && e[0]) {
        const char* base = strrchr(e, '/');
        base = base ? base + 1 : e;
        if(!strcmp(base, exe)) {
          snprintf(g_title, sizeof g_title, "%s", t);
          break;
        }
      }
      depth--;
    }
    p++;
  }
  free(b);
}
void ovl_init(const char* title) {
  if(!g_lk_init) {
    pm_init(&g_lk);
    g_lk_init = 1;
  }
  if(title && *title) snprintf(g_title, sizeof g_title, "%s", title);
  const char* exe = getenv("SWR_GAME");
#ifndef OVL_TEST
  if(!exe || !*exe) exe = g_exename;
#endif
  title_from_shelf(exe);
  g_t_start = plat_ns();
}
void ovl_ini(const char* k, const char* v) {
  if(!strcmp(k, "overlay"))
    g_enabled = atoi(v) != 0;
  else if(!strcmp(k, "overlay_fps")) {
    int m = atoi(v);
    g_fps_mode = m < 0 ? 0 : m > 4 ? 4 : m;
    changed();
  } else if(!strcmp(k, "pause_on_disconnect"))
    g_pause_pad = atoi(v) != 0;
  else if(!strcmp(k, "skate_tip"))
    g_tip_on = atoi(v) != 0;
  else if(!strcmp(k, "first_play_note"))
    g_fp_note = atoi(v) != 0;
  else if(!strcmp(k, "pause_on_focus_loss"))
    g_pause_focus = atoi(v) != 0;
  else if(!strcmp(k, "clock_24h"))
    g_clock24 = atoi(v) != 0;
  else if(!strcmp(k, "volume")) {
    int x = atoi(v);
    g_volume = x < 0 ? 0 : x > 100 ? 100 : x;
  } else if(!strcmp(k, "mute"))
    g_mute = atoi(v) != 0;
  else if(!strcmp(k, "background_audio")) {
    int x = atoi(v);
    g_bg_audio = x < 0 ? 0 : x > 2 ? 2 : x;
  } else if(!strcmp(k, "present_mode")) {
    g_present = !strcmp(v, "fast") ? 1 : !strcmp(v, "off") ? 2 : 0;
    vkp_set_mode(g_present);
  }
}
/* the game's sound level (audio.c, its own final mix, never the game's renderer): 0 with the menu open or muted; the volume on a
   square curve (50% sounds about half as loud); a third of it, or nothing, while another window has the focus */
static volatile int g_search_row; /* (defined below) the cheat whose list the keyboard searches, else -1 */
/* the game waits: the menu is open, or the keyboard the menu opened to search a cheat's list (a keyboard the GAME asked for
   holds only the game's asking thread, as on the console) */
static int game_held(void) {
  int m = g_mode;
  return m == M_MENU || (m == M_KEYS && g_search_row >= 0);
}
float swr_ovl_audio_gain(void) {
  if(game_held() || g_mute) return 0;
  float g = (float)g_volume / 100.f;
  g *= g;
  if(g_unfocused && g_bg_audio) g = g_bg_audio == 2 ? 0 : g * 0.3f;
  { /* said, so a log tells "the game got quiet" from "its window lost the focus" (b52); one thread asks, once a packet */
    static float was = -1;
    static unsigned said;
    if(g != was && was >= 0 && said++ < 60) LOG("audio: output volume %.2f -> %.2f (window %s, background sound setting %d)\n", was, g, g_unfocused ? "in the background" : "in front", g_bg_audio);
    was = g;
  }
  return g;
}
int ovl_ready(void) {
  return g_enabled && g_ready;
}
int ovl_modal(void) {
  return g_mode != M_NONE;
}
int ovl_paused(void) {
  return g_mode != M_NONE;
}
int swr_ovl_muted(void) {
  return game_held();
}

static int g_toast_warn; /* the note is a warning: an amber dot */
static void toast_for(const char* s, uint64_t ns) {
  snprintf(g_toast, sizeof g_toast, "%s", s);
  g_toast_until = plat_ns() + ns;
  g_toast_warn = 0;
  changed();
}
static void toast(const char* s) {
  toast_for(s, 1800000000ull);
}

/* b19: the first-play note. The first time an area is drawn its graphics pipelines are compiled (on the async threads, the draws
   skipped meanwhile), which shows as stutter. Once a session, past the first 15 s, a second with 6 or more such misses says so,
   so the stutter isn't taken for a bug. ini first_play_note=0 turns it off; SWR_FIRST_PLAY_NOTE=0 too (the checks and Add Game's
   test run set it, so a screenshot never has it; SWR_NO_DIALOGS can't serve: Game Shelf sets it on every Play) */
static void first_play_note(uint64_t now) {
  static int off = -1, shown;
  static uint64_t t0, win_t, win_n;
  if(off < 0) {
    const char* e = getenv("SWR_FIRST_PLAY_NOTE");
    off = e && *e == '0';
  }
  if(off || shown || !g_fp_note) return;
  uint64_t n = vkp_pipeline_misses();
  if(!t0) {
    t0 = win_t = now;
    win_n = n;
    return;
  }
  if(now - win_t < 1000000000ull) return;
  uint64_t d = n - win_n;
  win_t = now;
  win_n = n;
  if(now - t0 < 15000000000ull || d < 6 || g_mode != M_NONE) return;
  shown = 1;
  toast_for("First time here: graphics are being built, so it may stutter. It gets smoother.", 6000000000ull);
  LOG("overlay: first-play note shown (%llu pipelines queued in the last second; first_play_note=0 turns it off)\n", (unsigned long long)d);
}

/* runtime/cheats.c: the Cheats page's rows. Weak defaults: the tests build overlay.c without it */
__attribute__((weak)) int cheats_enabled(void) { return 0; }
__attribute__((weak)) int cheats_rows(void) { return 0; }
__attribute__((weak)) int cheats_any_on(void) { return 0; }
__attribute__((weak)) const char* cheats_row_label(int i) { (void)i; return ""; }
__attribute__((weak)) const char* cheats_row_value(int i) { (void)i; return ""; }
__attribute__((weak)) void cheats_row_change(int i, int d) { (void)i; (void)d; }
/* a long pick list (cheats.c): searched by name with the keyboard, the names found are the rows of OVL_PAGE_CHEATPICK */
__attribute__((weak)) int cheats_row_searchable(int i) { (void)i; return 0; }
__attribute__((weak)) int cheats_row_state(int i) { (void)i; return 0; }
__attribute__((weak)) int cheats_row_is_pick(int i) { (void)i; return 0; }
__attribute__((weak)) void cheats_row_off(int i) { (void)i; }
__attribute__((weak)) int cheats_search(int i, const char* q) { (void)i; (void)q; return 0; }
__attribute__((weak)) int cheats_suggest(int i, const char* q, const char** out, int max) { (void)i; (void)q; (void)out; (void)max; return 0; }
__attribute__((weak)) int cheats_found(void) { return 0; }
__attribute__((weak)) int cheats_found_more(void) { return 0; }
__attribute__((weak)) const char* cheats_found_label(int k) { (void)k; return ""; }
__attribute__((weak)) int cheats_found_take(int k) { (void)k; return 0; }
/* a give cheat (Get Item): its row opens the list page with its categories, a category its things; a thing is given when chosen */
__attribute__((weak)) int cheats_row_is_give(int i) { (void)i; return 0; }
__attribute__((weak)) int cheats_give_open(int i) { (void)i; return 0; }
__attribute__((weak)) int cheats_found_back(void) { return 0; }
__attribute__((weak)) int cheats_found_row(void) { return -1; }
__attribute__((weak)) const char* cheats_found_title(void) { return "Pick one"; }
__attribute__((weak)) const char* cheats_notice(void) { return ""; }
/* the one-time question before a game's first cheat is shown on the list page; notes under rows */
__attribute__((weak)) int cheats_asking(void) { return 0; }
__attribute__((weak)) int cheats_row_kind(int i) { (void)i; return 0; }   /* 0 a switch, 1 a list to open, 2 a heading, 3 a plain action */
__attribute__((weak)) int cheats_row_hidden(int i) { (void)i; return 0; } /* a row of a menu cheat's list, not of the page */
__attribute__((weak)) int cheats_found_state(int k) { (void)k; return -1; }
__attribute__((weak)) int cheats_on_count(void) { return 0; }
/* a pick cheat's own page (its switch, the search, its whole list scrolling) */
__attribute__((weak)) int cheats_found_scrolls(void) { return 0; }
__attribute__((weak)) int cheats_found_mark(int k) { (void)k; return 0; }
__attribute__((weak)) int cheats_found_scroll(int d) { (void)d; return 0; }
__attribute__((weak)) void cheats_found_pos(int* off, int* win, int* all) { *off = *win = *all = 0; }
__attribute__((weak)) int cheats_found_sel(void) { return -1; }
__attribute__((weak)) const char* cheats_found_tag(int k) { (void)k; return NULL; }
__attribute__((weak)) int cheats_search_exact(int i, const char* q) { return cheats_search(i, q); }
__attribute__((weak)) int cheats_qty_max(void) { return 0; }
__attribute__((weak)) int cheats_qty_give(int n) { (void)n; return 0; }
__attribute__((weak)) void cheats_qty_cancel(void) {}
/* the keyboard's strip of matching names: they can be highlighted (row -1 of the keyboard) and chosen, by pad, keys or mouse */
static int g_sugg_n, g_kb_exact, g_kb_qty; /* names shown; a name was chosen from the strip; the keyboard asks "how many" */
static char g_sugg[12][64];
__attribute__((weak)) const char* cheats_found_note(int k) { (void)k; return NULL; }
__attribute__((weak)) const char* cheats_row_note(int i) { (void)i; return NULL; }
static volatile int g_search_row = -1;      /* the cheat whose list the keyboard is searching (the keyboard was opened from the menu) */
static char g_search_text[64];

/* ------------------------------------------------------------------ the menu's rows */
enum {
  R_RESUME,
  R_SETTINGS,
  R_CONTROLS,
  R_SHOT,
  R_QUIT, /* main */
  R_FPS,
  R_LIMIT,
  R_FULLSCREEN,
  R_MOUSE,
  R_MCAM,
  R_BACK, /* settings */
  R_QUIT_YES,
  R_QUIT_NO,
  R_DISPLAY, /* settings: replaces R_FULLSCREEN where the backend has it */
  R_CRESET,
  R_CAPPLY,
  R_CCANCEL,
  R_CASK_YES,
  R_CASK_NO,
  R_PAUSE_PAD,
  R_PAUSE_FOCUS, /* settings (b22) */
  R_PLAYERS,     /* main (b25) */
  R_PL0,         /* players: R_PL0 + seat 0..3 */
  R_PL1,
  R_PL2,
  R_PL3,
  R_KBP,
  R_MAXP,
  R_AV,      /* main (b23): Sound and picture */
  R_VOL,
  R_MUTE,
  R_BGA,
  R_PRESENT,
  R_TUNE, /* main (b24): Controller tuning */
  R_TSEAT,
  R_TDZL,
  R_TSL,
  R_TIL,
  R_TDZR,
  R_TSR,
  R_TIR,
  R_TRUM,
  R_TGY,
  R_TGI,
  R_TRESET,
  R_TLIVE, /* tuning: the live controller test */
  R_JOYC,  /* players (b39): Joy-Cons in pairs or one per player */
  R_PAIR,  /* players (b44): Add a controller (Bluetooth) */
  R_BT0,   /* the Add a controller page: R_BT0 + i = the i-th controller Bluetooth knows or sees (g_bt) */
  R_BT1,
  R_BT2,
  R_BT3,
  R_BT4,
  R_BT5,
  R_BT6,
  R_BT7,
  R_CHEATS, /* main: Cheats (runtime/cheats.c; the row is there only with ini cheats=1) */
  R_CH0,    /* the Cheats page: R_CH0 + i = the i-th cheat of the game's table */
  R_CH1,
  R_CH2,
  R_CH3,
  R_CH4,
  R_CH5,
  R_CH6,
  R_CH7,
  R_CH8,
  R_CH9,
  R_CH10,
  R_CH11,
  R_CH12,
  R_CH13,
  R_CH14,
  R_CH15,
  R_CH16,
  R_CH17,
  R_CH18,
  R_CH19,
  R_CH20,
  R_CH21,
  R_CH22,
  R_CH23,
  R_CH24,
  R_CH25,
  R_CH26,
  R_CH27,
  R_CH28,
  R_CH29,
  R_CH30,
  R_CH31,
  R_CH32,
  R_CH33,
  R_CH34,
  R_CH35,
  R_CH36,
  R_CH37,
  R_CH38,
  R_CH39,
  R_CLOCK, /* settings: the menu's clock, 12-hour or 24-hour */
  R_MSENS, /* settings: the mouse's sensitivity and inversion, under R_MOUSE */
  R_MINV,
  /* the menu's order of 2026-12-28: Input settings (keyboard and mouse, controller, players), Sound and picture, Settings */
  R_INPUT,
  R_KBM,
  R_PADPAGE,
  R_KEYBINDS,
  R_PADBINDS,
  R_HSOUND, /* headings: never the chosen row (row_is_head) */
  R_HPICTURE,
  R_HMOUSE,
  R_HKEYS,
  R_HBUTTONS,
  R_HTUNE,
  R_RESTART, /* main: before Quit; asks on the Quit page (g_restart_ask) */
  R_HTIP, /* (after the rows above: their names are looked up by number, row_label) */
  R_TIP1, /* the "how to play" page (OVL_PAGE_TIP): four lines that are read, never chosen, and its two answers */
  R_TIP2,
  R_TIP3,
  R_TIP4,
  R_TIP_OK,
  R_TIP_NEVER,
  R_CBIND
}; /* controls: reset; R_CBIND + i = bind_edit.h action i (last) */
enum { ROWS_MAX = 48 };
/* b44 Add a controller: what bt_pair.c (the launcher's pairing, in C) knew when the page was last drawn. The module does its BlueZ
   calls on its own thread, so nothing here waits. The frame tick (ovl_frame) polls it while the page shows and closes it when the
   page is left by any way */
enum { BT_ROWS = 8 };
static bt_device g_bt[BT_ROWS];
static int g_bt_n, g_bt_page;
static char g_bt_msg[BT_MSG_LEN];
static int g_bt_avail = -1; /* Bluetooth is there, as last asked by the menu's tick (bt_tick): the Players row follows it */
/* Pair again forgets the controller first, so it is asked: the first press on a refused controller arms this (its address, the row,
   until when), the second press on the same row does it. Moving away, leaving the page or 8 s end it */
static char g_bt_ask[18];
static int g_bt_ask_sel;
static uint64_t g_bt_ask_until;
static int bt_asked(const bt_device* d) { return g_bt_ask[0] && !strcmp(g_bt_ask, d->address); }
/* On since 2026-12-15 (a test with real controllers: search, Pair, Connect, Disconnect from the page). SWR_BT_PAIR=0 takes the
   page away, and then nothing of bt_pair.c runs at all */
static int bt_switch(void) {
  static int on = -1;
  if(on < 0) {
    const char* e = getenv("SWR_BT_PAIR");
    on = !(e && *e == '0');
  }
  return on;
}
static int bt_page_on(void) { return bt_switch() && g_bt_avail > 0; }
static int g_bt_batt[BT_ROWS]; /* a connected controller's battery, percent; -1: the kernel has none for it */
static void bt_snap(void) { /* g_lk held */
  g_bt_n = bt_devices(g_bt, BT_ROWS);
  if(g_bt_n < 0) g_bt_n = 0;
  for(int i = 0; i < BT_ROWS; i++) {
    g_bt_batt[i] = -1;
#ifndef _WIN32
    PadBattery b;
    if(i < g_bt_n && g_bt[i].connected && pad_battery_one("/sys", g_bt[i].address, &b)) g_bt_batt[i] = b.percent;
#endif
  }
}
/* the keyboard's player as it really plays (backend_x11.c kb_player_now): keyboard_player, player 1 past max_players */
static int kb_player(void) {
  int k = backend_keyboard_player(), mx = backend_players_max();
  return mx > 0 && k > mx ? 1 : k;
}
/* b24 Controller tuning: the seat whose controller the page tunes (the first one connected when the page opens; the Controller row steps
   through the others) */
static int g_tseat;
static int tune_cur(PadTune* t) {
  return backend_tune_get(g_tseat, t);
}
static void tune_first_seat(void) {
  PadTune t;
  for(int s = 0; s < SWR_OVL_PLAYERS; s++)
    if(backend_tune_get(s, &t)) {
      g_tseat = s;
      return;
    }
  g_tseat = 0;
}
/* The bindings page (the look of 2026-12-28): one list in the order of the controller's parts, a heading over each part. A row's
   place in the list is its index in rows(); the headings are lines of the list only, never chosen */
typedef struct {
  int at; /* the first row under it */
  const char* name;
} CGroup;
static const signed char C_ORDER_KB[BE_ACTIONS] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 16, 17, 18, 19, 14, 20, 21, 22, 23, 15};
static const CGroup C_GROUPS_KB[] = {{0, "FACE BUTTONS"}, {4, "SHOULDER BUTTONS"}, {8, "PLUS AND MINUS"},
                                     {10, "D-PAD"},       {14, "LEFT STICK"},      {19, "RIGHT STICK"}};
static const CGroup C_GROUPS_PAD[] = {{0, "FACE BUTTONS"}, {4, "SHOULDER BUTTONS"}, {8, "PLUS AND MINUS"}, {10, "D-PAD"}, {14, "STICKS"}};
static int c_ngroups(void) {
  return g_ccol ? 5 : 6;
}
static const CGroup* c_groups(void) {
  return g_ccol ? C_GROUPS_PAD : C_GROUPS_KB;
}
static int c_action_at(int i) {
  return g_ccol ? i : C_ORDER_KB[i];
}
static int rows(int page, int* r) {
  int n = 0;
  if(page == OVL_PAGE_MAIN) {
    r[n++] = R_RESUME;
    r[n++] = R_INPUT;
    r[n++] = R_AV;
    r[n++] = R_SETTINGS;
    if(cheats_enabled()) r[n++] = R_CHEATS;
    r[n++] = R_SHOT;
    r[n++] = R_RESTART;
    r[n++] = R_QUIT;
  } else if(page == OVL_PAGE_INPUT) {
    r[n++] = R_KBM;
    if(backend_players_max() > 0) r[n++] = R_PADPAGE;
    if(backend_players_max() > 0) r[n++] = R_PLAYERS;
    r[n++] = R_BACK;
  } else if(page == OVL_PAGE_KBM) {
    if(backend_mouse_mode_get() >= 0) {
      r[n++] = R_HMOUSE;
      r[n++] = R_MOUSE;
      if(backend_mouse_sens_get() >= 0) r[n++] = R_MSENS;
      if(backend_mouse_invert_get() >= 0) r[n++] = R_MINV;
      if(mcam_get_native() >= 0) r[n++] = R_MCAM;
      r[n++] = R_HKEYS;
    }
    r[n++] = R_KEYBINDS;
    r[n++] = R_BACK;
  } else if(page == OVL_PAGE_SETTINGS) {
    r[n++] = R_PAUSE_PAD;
    r[n++] = R_PAUSE_FOCUS;
    r[n++] = R_CLOCK;
    r[n++] = R_BACK;
  } else if(page == OVL_PAGE_CONTROLS) {
    /* b43: one kind at a time, as Game Shelf's Controls panel (g_ccol: 1 = the Controller tab, 0 = Keyboard); the sticks' directions
       have keys only */
    for(int i = 0; i < (g_ccol ? BE_PAD_ACTIONS : BE_ACTIONS); i++) r[n++] = R_CBIND + c_action_at(i);
    r[n++] = R_CAPPLY; /* the C_TAIL rows under the list, always in view */
    r[n++] = R_CCANCEL;
    r[n++] = R_CRESET;
    r[n++] = R_BACK;
  } else if(page == OVL_PAGE_TIP) {
    r[n++] = R_HTIP;
    for(int i = R_TIP1; i <= R_TIP_NEVER; i++) r[n++] = i;
  } else if(page == OVL_PAGE_CASK) {
    r[n++] = R_CASK_YES;
    r[n++] = R_CASK_NO;
  } else if(page == OVL_PAGE_PLAYERS) {
    int mx = backend_players_max();
    for(int i = 0; i < mx && i < 4; i++) r[n++] = R_PL0 + i;
    if(backend_joycons_get() >= 0) r[n++] = R_JOYC;
    r[n++] = R_KBP;
    r[n++] = R_MAXP;
    if(bt_page_on()) r[n++] = R_PAIR; /* (no Bluetooth, no BlueZ, Windows: the row is not there) */
    r[n++] = R_BACK;
  } else if(page == OVL_PAGE_PAIR) {
    for(int i = 0; i < g_bt_n && i < BT_ROWS; i++) r[n++] = R_BT0 + i;
    r[n++] = R_BACK;
  } else if(page == OVL_PAGE_AV) {
    r[n++] = R_HSOUND;
    r[n++] = R_VOL;
    r[n++] = R_MUTE;
    r[n++] = R_BGA;
    r[n++] = R_HPICTURE;
    if(backend_display_mode_get() >= 0)
      r[n++] = R_DISPLAY;
    else if(backend_fullscreen_get() >= 0)
      r[n++] = R_FULLSCREEN;
    r[n++] = R_LIMIT;
    if(vkp_modes()) r[n++] = R_PRESENT; /* Vulkan's window only (the GL path has no say over it) */
    r[n++] = R_FPS;
    r[n++] = R_BACK;
  } else if(page == OVL_PAGE_TUNE) {
    PadTune t;
    r[n++] = R_HBUTTONS;
    r[n++] = R_PADBINDS;
    r[n++] = R_HTUNE;
    r[n++] = R_TSEAT;
    if(tune_cur(&t)) {
      r[n++] = R_TDZL;
      r[n++] = R_TSL;
      r[n++] = R_TIL;
      r[n++] = R_TDZR;
      r[n++] = R_TSR;
      r[n++] = R_TIR;
      r[n++] = R_TRUM;
      if(backend_tune_motion(g_tseat)) {
        r[n++] = R_TGY;
        r[n++] = R_TGI;
      }
      r[n++] = R_TLIVE;
      r[n++] = R_TRESET;
    }
    r[n++] = R_BACK;
  } else if(page == OVL_PAGE_CHEATS) {
    for(int i = 0; i < cheats_rows() && n < ROWS_MAX - 1; i++)
      if(!cheats_row_hidden(i)) r[n++] = R_CH0 + i;
    r[n++] = R_BACK;
  } else if(page == OVL_PAGE_CHEATPICK) {
    for(int i = 0; i < cheats_found() && i < 39 && n < ROWS_MAX - 1; i++) r[n++] = R_CH0 + i;
    r[n++] = R_BACK;
  } else if(page == OVL_PAGE_QUIT) {
    r[n++] = R_QUIT_NO;
    r[n++] = R_QUIT_YES;
  }
  return n;
}
/* Restart game: the Quit page asks, with its own words; Yes ends the game with exit code 85, which tools/run-game answers by starting
   it again as a new session (a save snapshot, the checked runtime, a new log) */
static int g_restart_ask;
volatile int g_restart;
/* the "how to play" page: Sports Resort's Skateboarding is made for the Joy-Con 2's mouse; without one it is played this way (svc_hid.c
   jcms_tick). Shown once a run when the sport starts, until "Don't remind me again" (ini skate_tip=0) */
static const char* tip_text(int r, int value) {
  switch(r) {
    case R_HTIP: return "SKATEBOARDING ON THIS CONTROLLER";
    case R_TIP1: return value ? "Pull the right stick down" : "Push off";
    case R_TIP2: return value ? "Hold R, let go to land" : "Jump";
    case R_TIP3: return value ? "Tilt the controller" : "Turn";
    case R_TIP4: return value ? "Hold ZR" : "Brake";
    case R_TIP_OK: return value ? NULL : "Okay";
    case R_TIP_NEVER: return value ? NULL : "Don't remind me again";
  }
  return NULL;
}
#define ROW_TIP(r) ((r) >= R_TIP1 && (r) <= R_TIP4)
static const char* row_label(int r) {
  if(r == R_HTIP || (r >= R_TIP1 && r <= R_TIP_NEVER)) return tip_text(r, 0);
  if(r == R_RESTART) return "Restart game";
  if(r == R_QUIT_YES && g_restart_ask) return "Restart";
  static const char* L[] = {"Resume",
                            "Settings",
                            "Controls",
                            "Take a screenshot",
                            "Quit game",
                            "Performance overlay",
                            "Frame-rate limit",
                            "Fullscreen",
                            "Mouse controls the camera",
                            "Mouse camera (this game)",
                            "Back",
                            "Quit",
                            "Keep playing",
                            "Display",
                            "Reset this game's controls",
                            "Apply",
                            "Cancel changes",
                            "Yes",
                            "No",
                            "Pause when the controller disconnects",
                            "Pause when the window loses focus",
                            "Players",
                            "Player 1",
                            "Player 2",
                            "Player 3",
                            "Player 4",
                            "Keyboard and mouse",
                            "Controllers that play",
                            "Sound and picture",
                            "Volume",
                            "Mute",
                            "Sound in the background",
                            "Vsync",
                            "Controller tuning",
                            "Controller",
                            "Left stick dead zone",
                            "Left stick sensitivity",
                            "Invert left stick",
                            "Right stick dead zone",
                            "Right stick sensitivity",
                            "Invert right stick",
                            "Rumble",
                            "Motion sensitivity",
                            "Invert motion",
                            "Reset this controller",
                            "Live controller test",
                            "Joy-Cons",
                            "Add a controller",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "Cheats",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "",
                            "Clock",
                            "Mouse sensitivity",
                            "Invert mouse",
                            "Input settings",
                            "Keyboard and mouse",
                            "Controller",
                            "Key bindings",
                            "Button bindings",
                            "SOUND",
                            "PICTURE",
                            "MOUSE",
                            "KEYBOARD",
                            "BUTTONS",
                            "TUNING"};
  if(r == R_CHEATS && cheats_on_count() > 0) {
    static char lb[32];
    snprintf(lb, sizeof lb, "Cheats \xc2\xb7 %d on", cheats_on_count());
    return lb;
  }
  if(r >= R_CH0 && r <= R_CH39) return g_page == OVL_PAGE_CHEATPICK ? cheats_found_label(r - R_CH0) : cheats_row_label(r - R_CH0);
  if(r >= R_BT0 && r <= R_BT7) {
    const bt_device* d = &g_bt[r - R_BT0];
    return r - R_BT0 >= g_bt_n ? "" : d->name[0] ? d->name : d->address;
  }
  if(r == R_CRESET) return g_ccol ? "Reset controller to defaults" : "Reset keyboard to defaults";
  return r >= R_CBIND ? BE_ACTION_LABEL[r - R_CBIND] : L[r];
}
static const char* row_value(int r, char* buf, int n) {
  if(r >= R_TIP1 && r <= R_TIP_NEVER) return tip_text(r, 1);
  if(r >= R_CH0 && r <= R_CH39) return g_page == OVL_PAGE_CHEATPICK ? NULL : cheats_row_value(r - R_CH0); /* a found name: chosen, no arrows */
  switch(r) {
    case R_FPS:
      return g_fps_mode == 0   ? "Off"
             : g_fps_mode == 3 ? "Minimal"
             : g_fps_mode == 1 ? "FPS"
             : g_fps_mode == 2 ? "FPS + frame graph"
                               : "Full (CPU, GPU, hitches)";
    case R_LIMIT:
      if(g_opt_fps > 60) { /* ini fps_limit=120 / 144 ...: shown as it is (left / right go on to 60, 30, unlimited) */
        snprintf(buf, (size_t)n, "%d FPS", g_opt_fps);
        return buf;
      }
      return g_opt_fps == 30 ? "30 FPS" : g_opt_fps ? "60 FPS" : "Unlimited";
    case R_VOL: snprintf(buf, (size_t)n, "%d%%%s", g_volume, g_mute ? " (muted)" : ""); return buf;
    case R_MUTE: return g_mute ? "On" : "Off";
    case R_BGA: return g_bg_audio == 2 ? "Silent" : g_bg_audio ? "Quieter" : "The same";
    case R_PRESENT: return !present_offered(g_present) ? "On" : g_present == 2 ? "Off" : g_present ? "Fast" : "On";
    case R_FULLSCREEN: return backend_fullscreen_get() ? "On" : "Off";
    case R_DISPLAY: {
      int m = backend_display_mode_get();
      return m == 2 ? "Fullscreen" : m == 1 ? "Borderless window" : "Windowed";
    }
    case R_MOUSE: return backend_mouse_mode_get() ? "On" : "Off";
    case R_MSENS: snprintf(buf, (size_t)n, "%d%%", backend_mouse_sens_get()); return buf;
    case R_MINV: {
      static const char* const INV[4] = {"Off", "Left and right", "Up and down", "Both"};
      return INV[backend_mouse_invert_get() & 3];
    }
    case R_MCAM: return mcam_get_native() ? "Direct" : "Like a stick";
    case R_PAUSE_PAD: return g_pause_pad ? "On" : "Off";
    case R_PAUSE_FOCUS: return g_pause_focus ? "On" : "Off";
    case R_CLOCK: return g_clock24 ? "24-hour" : "12-hour";
    case R_PL0:
    case R_PL1:
    case R_PL2:
    case R_PL3: {
      int seat = r - R_PL0;
      if(g_cap == 3 && g_cap_act == seat) return "Press a button…";
      char nm[64];
      int kb = kb_player() == seat + 1;
      if(backend_player_name(seat, nm, sizeof nm))
        snprintf(buf, (size_t)n, "%s%s", nm, kb ? " + keyboard" : "");
      else
        snprintf(buf, (size_t)n, "%s", kb ? "Keyboard" : seat ? "Nobody" : "No controller");
      return buf;
    }
    case R_BT0:
    case R_BT1:
    case R_BT2:
    case R_BT3:
    case R_BT4:
    case R_BT5:
    case R_BT6:
    case R_BT7: {
      if(r - R_BT0 >= g_bt_n) return NULL;
      const bt_device* d = &g_bt[r - R_BT0];
      if(!d->busy && d->connected && g_bt_batt[r - R_BT0] >= 0) { /* its battery, as Game Shelf's Add controller shows it */
        snprintf(buf, (size_t)n, "Connected \xc2\xb7 %d%%", g_bt_batt[r - R_BT0]);
        return buf;
      }
      return d->busy        ? "Working\xe2\x80\xa6"
             : d->connected ? "Connected"
             : !d->paired   ? "Ready to pair"
             : bt_asked(d)  ? "Press again to confirm"
             : d->refused   ? "Pair again\xe2\x80\xa6"
                            : "Paired, not connected";
    }
    case R_JOYC: {
      int j = backend_joycons_get();
      snprintf(buf, (size_t)n, "%s%s", j > 0 ? "In pairs" : "One per player", backend_joycons_busy() ? " (connecting…)" : "");
      return buf;
    }
    case R_KBP: {
      int k = kb_player();
      if(k <= 0) return "Off";
      snprintf(buf, (size_t)n, "Player %d", k);
      return buf;
    }
    case R_MAXP: {
      int m = backend_players_max();
      if(m <= 1) return "1 (only Player 1)";
      snprintf(buf, (size_t)n, "Up to %d", m);
      return buf;
    }
    case R_TSEAT: {
      char nm[64];
      if(!backend_player_name(g_tseat, nm, sizeof nm)) return "No controller connected";
      snprintf(buf, (size_t)n, "Player %d: %s", g_tseat + 1, nm);
      return buf;
    }
    case R_TDZL:
    case R_TDZR:
    case R_TSL:
    case R_TSR:
    case R_TIL:
    case R_TIR:
    case R_TRUM:
    case R_TGY:
    case R_TGI: {
      PadTune t;
      if(!tune_cur(&t)) return "";
      static const char* INV[4] = {"Off", "Left and right", "Up and down", "Both"};
      int k = r == R_TDZR || r == R_TSR || r == R_TIR;
      if(r == R_TDZL || r == R_TDZR)
        snprintf(buf, (size_t)n, "%d%%%s", t.dz[k], t.dz[k] == PT_DZ_DEF ? " (default)" : "");
      else if(r == R_TSL || r == R_TSR || r == R_TGY) {
        int v = r == R_TGY ? t.gyro : t.sens[k];
        snprintf(buf, (size_t)n, "%d%%%s", v, v == 100 ? " (default)" : "");
      } else if(r == R_TRUM) {
        if(!t.rumble) return "Off";
        snprintf(buf, (size_t)n, "%d%%%s", t.rumble, t.rumble == 100 ? " (default)" : "");
      } else
        return INV[(r == R_TGI ? t.ginv : t.inv[k]) & 3];
      return buf;
    }
  }
  (void)buf;
  (void)n;
  return NULL;
}
static const char* row_note(int r) {
  if(r == R_TIP_OK) return "Back to the game";
  if(r == R_TIP_NEVER) return "This is not shown again for this game";
  if(r >= R_CH0 && r <= R_CH39 && g_page == OVL_PAGE_CHEATPICK) return cheats_found_note(r - R_CH0);
  if(r >= R_CH0 && r <= R_CH39 && g_page == OVL_PAGE_CHEATS && cheats_row_note(r - R_CH0)) return cheats_row_note(r - R_CH0);
  if(r >= R_CH0 && r <= R_CH39 && g_page == OVL_PAGE_CHEATS && cheats_row_is_give(r - R_CH0)) return "Select it to pick a category, then the thing to get";
  if(r >= R_CH0 && r <= R_CH39 && g_page == OVL_PAGE_CHEATS && cheats_row_searchable(r - R_CH0))
    return "Select it to choose from the list or search by name";
  if(r >= R_BT0 && r <= R_BT7 && r - R_BT0 < g_bt_n) {
    const bt_device* d = &g_bt[r - R_BT0];
    return d->busy                         ? "One moment\xe2\x80\xa6"
           : d->no_driver                  ? "Linux has no driver for this controller: it connects but cannot play"
           : d->connected                  ? "Choose it to disconnect it (it stays paired)"
           : !d->paired                    ? "Choose it to pair it"
           : bt_asked(d)                   ? "This forgets it on this PC, then pairs it fresh. Keep it in pairing mode. Move away to cancel"
           : d->refused                    ? "It did not accept this PC. Choose it to pair it again"
                                           : "Choose it to connect it (turn it on first)";
  }
  switch(r) {
    case R_RESUME:
      return g_why == WHY_PAD        ? "Reconnect your controller, or resume and play on the keyboard"
             : g_why == WHY_PAD_BACK ? "Your controller is back"
             : g_why == WHY_ASK      ? "The game gets the players connected now"
                                     : "Back to the game";
    case R_SETTINGS: return "Pausing, the clock";
    case R_AV: return "Volume, display, frame rate";
    case R_INPUT: return backend_players_max() > 0 ? "Keyboard, mouse, controllers, players" : "Keyboard and mouse";
    case R_KBM: return backend_mouse_mode_get() >= 0 ? "Mouse camera, key bindings" : "Key bindings";
    case R_PADPAGE: return "Button bindings, dead zones, rumble, motion";
    case R_KEYBINDS: return "Which key does what. Fixed: Esc menu, F2 frees the mouse, F3 screenshot, F11 fullscreen";
    case R_PADBINDS: return "Which button does what";
    case R_CHEATS: return cheats_rows() ? "A save made with cheats on keeps what they changed" : "This game has no cheats table for its version";
    case R_VOL: return "Left and right change it by 10%";
    case R_MUTE: return "This game only, not your computer";
    case R_BGA: return "While another window has the focus";
    case R_PRESENT:
      return !present_offered(g_present) || !g_present ? "Smooth, no tearing"
             : g_present == 2                          ? "Least delay; the picture can tear"
                                                       : "Less delay, no tearing";
    case R_CONTROLS: return "Keyboard and controller";
#ifndef OVL_TEST
    case R_SHOT: return g_gp.layout == 2 ? "Saved in the game's Screenshots folder, without this menu" : "Saved in the captures folder, without this menu";
#else
    case R_SHOT: return "Saved in the captures folder, without this menu";
#endif
    case R_QUIT: return "Progress since your last save is lost";
    case R_RESTART: return "Closes the game and starts it again. Progress since your last save is lost";
    case R_FPS: return "F6 switches it in game too";
    case R_LIMIT: return "F4 switches it in game too";
    case R_FULLSCREEN: return "F11 or Alt+Enter in game";
    case R_DISPLAY: return "F11 or Alt+Enter turns fullscreen on and off";
    case R_MOUSE: return "Click the game to capture the mouse, F2 lets it go";
    case R_MSENS: return profile_str("mouse_hint", "Left and right change it by 10%");
    case R_MINV: return profile_str("mouse_hint", "Which way the camera turns when the mouse moves");
    case R_MCAM: return "Direct: the mouse turns the camera itself";
    case R_PAUSE_PAD: return "After 3 seconds without it";
    case R_PAUSE_FOCUS: return "When you switch to another window";
    case R_PLAYERS: return "Who plays with which controller";
    case R_PL0:
    case R_PL1:
    case R_PL2:
    case R_PL3: return "Choose, then press a button on the controller for this player";
    case R_JOYC: return "Left and right switch; they reconnect in a second (this run)";
    case R_PAIR: return "Pair a Bluetooth controller without leaving the game";
    case R_BACK: return g_page == OVL_PAGE_PAIR ? "Put the controller in pairing mode: it appears here in a few seconds" : NULL;
    case R_KBP: return "The player the keyboard and mouse control";
    case R_MAXP: return "1: one controller, as a single-player game";
    case R_TUNE: return "Dead zones, sensitivity, rumble, motion";
    case R_TSEAT: return "Left and right pick another";
    case R_TDZL:
    case R_TDZR: return "Raise it if the game moves on its own";
    case R_TSL:
    case R_TSR: return "Above 100%: full tilt before the edge";
    case R_TIL:
    case R_TIR: return "Flips the stick for this controller";
    case R_TRUM: return "A short rumble shows the strength";
    case R_TGY: return "How far aiming turns when you tilt the controller";
    case R_TGI: return "Flips turning or tilting";
    case R_TRESET: return "Back to how it came";
    case R_TLIVE: return "Try the sticks and buttons; hold South to end it";
  }
  return NULL;
}

extern int g_frames;
static volatile int g_ft_reset; /* back from a pause: the frame times start over (the pause is no frame time) */
static int c_ask(int closing);
static void menu_close(uint64_t held) {
  if(c_ask(1)) return; /* the Controls page has changes not applied: the question first */
  g_cap = 0;
  g_tlive = 0;
  g_ft_reset = 1;
  g_mode = M_NONE;
  g_why = WHY_NONE;
  g_suppress = held;
  suppress_seats();
  changed();
  LOG("overlay: menu closed, the game goes on (frame %d)\n", g_frames);
}
static void set_fps_mode(int m) {
  g_fps_mode = m < 0 ? 0 : m > 4 ? 4 : m;
  char v[4];
  snprintf(v, sizeof v, "%d", g_fps_mode);
  ini_set("overlay_fps", v);
  changed();
}

/* ------------------------------------------------------------------ the Controls page: rebinding (2026-12-09) */
/* this game's bindings, as the ini has them now (the main thread: ovl_menu, row_activate) */
static void bind_load(void) {
  ini_copy("button_layout", "switch", g_b_layout, sizeof g_b_layout);
  if(!g_b_layout[0]) snprintf(g_b_layout, sizeof g_b_layout, "switch");
  ini_copy("button_map", "", g_b_bmap, sizeof g_b_bmap);
  ini_copy("key_map", "", g_b_kmap, sizeof g_b_kmap);
  snprintf(g_s_bmap, sizeof g_s_bmap, "%s", g_b_bmap);
  snprintf(g_s_kmap, sizeof g_s_kmap, "%s", g_b_kmap);
}
/* a new value: kept in the game's ini (Game Shelf takes it as this game's own controls when the game ends) and used at once */
static void bind_store(const char* k, const char* v) {
  ini_set(k, v);
  backend_ini(k, v);
  LOG("overlay: %s=%s\n", k, v);
}
/* changes on the page that Apply has not taken yet */
static int c_pending(void) {
  return strcmp(g_b_bmap, g_s_bmap) || strcmp(g_b_kmap, g_s_kmap);
}
static void c_apply(void) {
  if(strcmp(g_b_bmap, g_s_bmap)) bind_store("button_map", g_b_bmap);
  if(strcmp(g_b_kmap, g_s_kmap)) bind_store("key_map", g_b_kmap);
  snprintf(g_s_bmap, sizeof g_s_bmap, "%s", g_b_bmap);
  snprintf(g_s_kmap, sizeof g_s_kmap, "%s", g_b_kmap);
}
static void c_drop(void) {
  snprintf(g_b_bmap, sizeof g_b_bmap, "%s", g_s_bmap);
  snprintf(g_b_kmap, sizeof g_b_kmap, "%s", g_s_kmap);
}
/* leaving the Controls page (closing = with the whole menu) with changes not applied: the question page instead -> 1 */
static int c_ask(int closing) {
  if(g_mode != M_MENU || g_page != OVL_PAGE_CONTROLS || !c_pending()) return 0;
  if(g_cap) {
    if(g_cap == 3) backend_player_claim(-1);
    g_cap = 0;
    g_cap_release = 1;
  }
  g_cask_close = closing;
  g_page = OVL_PAGE_CASK;
  g_sel[g_page] = 0;
  changed();
  return 1;
}
static void cap_stop(void) {
  if(g_cap == 3) backend_player_claim(-1);
  if(g_cap) {
    g_cap = 0;
    g_cap_release = 1;
    changed();
  }
}
static int cap_start(int action, int col) {
  if(col == 1 && action >= BE_PAD_ACTIONS) {
    toast("The stick itself moves it: pick the keyboard column");
    return 0;
  }
  if(col == 0 && !backend_key_rebind()) {
    toast("Keys can be changed in Game Shelf: Options, Controls");
    return 0;
  }
  g_cap = col ? 2 : 1;
  g_cap_act = action;
  g_cap_armed = 0;
  g_cap_until = plat_ns() + 8000000000ull;
  changed();
  return 1;
}
static void cap_key(const char* name) { /* g_lk held */
  int a = g_cap_act;
  char out[2048], lab[64], was[64] = "";
  if(!strcmp(name, "Escape")) {
    cap_stop();
    return;
  }
  if(be_key_reserved(name)) {
    char t[96];
    snprintf(t, sizeof t, "%s is kept for the menu: pick another key", be_key_label(name, lab, sizeof lab));
    toast(t);
    return;
  }
  for(int i = 0; i < BE_ACTIONS; i++) {
    char k[256];
    if(i == a || !be_keys_of(g_b_kmap, i, k, sizeof k)) continue;
    for(char* p = k; *p;) {
      char* e = strchr(p, ' ');
      size_t L = e ? (size_t)(e - p) : strlen(p);
      if(L == strlen(name) && !strncmp(p, name, L)) {
        snprintf(was, sizeof was, "%s", BE_ACTION_LABEL[i]);
        break;
      }
      p += L;
      while(*p == ' ') p++;
    }
  }
  /* several keys per action (2026-12-28): a new key is added to the action, a key it already has is taken off */
  char t[160], had[8];
  int more = be_keys_of(g_b_kmap, a, had, sizeof had) > 0, rc = be_key_bind(g_b_kmap, a, name, out, sizeof out);
  if(!rc) {
    toast("That key can't be used");
    return;
  }
  if(rc == 3) {
    snprintf(t, sizeof t, "%s already has %d keys: press one of them to take it off first", BE_ACTION_LABEL[a], BE_KEYS_MAX);
    toast(t);
    return;
  }
  snprintf(g_b_kmap, sizeof g_b_kmap, "%s", out);
  be_key_label(name, lab, sizeof lab);
  if(rc == 2)
    snprintf(t, sizeof t, "%s no longer does %s", lab, BE_ACTION_LABEL[a]);
  else if(was[0])
    snprintf(t, sizeof t, "%s %s %s (taken from %s)", more ? lab : BE_ACTION_LABEL[a], more ? "now does" : "is now",
             more ? BE_ACTION_LABEL[a] : lab, was);
  else if(more)
    snprintf(t, sizeof t, "%s now does %s too", lab, BE_ACTION_LABEL[a]);
  else
    snprintf(t, sizeof t, "%s is now %s", BE_ACTION_LABEL[a], lab);
  toast(t);
  cap_stop();
}
static void cap_button(int ph) { /* g_lk held: physical bit 0..15 or 48 + extra */
  int a = g_cap_act;
  char out[512];
  int was = ph < 16 ? be_pad_button_of(g_b_layout, g_b_bmap, BE_ACTION[a]) : -1;
  int old_g = -1;
  if(ph < 16) {
    int to[16], x[PAD_EXTRAS];
    be_pad_full(g_b_layout, g_b_bmap, to, x);
    old_g = to[ph];
  }
  if(!be_pad_bind(g_b_layout, g_b_bmap, BE_ACTION[a], ph, out, sizeof out)) {
    cap_stop();
    return;
  }
  snprintf(g_b_bmap, sizeof g_b_bmap, "%s", out);
  char t[128];
  if(ph >= 16)
    snprintf(t, sizeof t, "%s %s %s", be_pad_label(g_b_layout, ph),
             be_pad_extras_of(out, BE_ACTION[a]) & (1u << (ph - PAD_EXTRA_SHIFT)) ? "now also does" : "no longer does",
             BE_ACTION_LABEL[a]);
  else if(was >= 0 && was != ph && old_g >= 0 && old_g != be_guest(BE_ACTION[a])) {
    int i;
    for(i = 0; i < BE_PAD_ACTIONS && strcmp(BE_ACTION[i], PAD_GUEST[old_g]); i++);
    snprintf(t, sizeof t, "%s is now %s \xc2\xb7 %s moved to %s", BE_ACTION_LABEL[a], be_pad_label(g_b_layout, ph),
             i < BE_PAD_ACTIONS ? BE_ACTION_LABEL[i] : PAD_GUEST[old_g], be_pad_label(g_b_layout, was));
  } else
    snprintf(t, sizeof t, "%s is now %s", BE_ACTION_LABEL[a], be_pad_label(g_b_layout, ph));
  toast(t);
  cap_stop();
}
/* the open tab only, as Game Shelf's two reset buttons; kept by Apply like any other change */
static void bind_reset(void) {
  if(g_ccol)
    g_b_bmap[0] = 0;
  else
    g_b_kmap[0] = 0;
  toast(!c_pending() ? (g_ccol ? "The controller buttons are the defaults already" : "The keyboard keys are the defaults already")
        : g_ccol     ? "The controller buttons are back to the defaults: choose Apply to keep them"
                     : "The keyboard keys are back to the defaults: choose Apply to keep them");
}
/* b43, the Controls page's layout: the actions of the open tab in two columns, row by row (action i is in line i / 2, column i % 2),
   then Reset and Back on lines of their own. The page scrolls by lines */
static int c_na(void) {
  return g_ccol ? BE_PAD_ACTIONS : BE_ACTIONS;
}
/* the list's line of row i: the rows before it and the headings down to its own */
static int c_line(int i) {
  int l = i;
  for(int g = 0; g < c_ngroups(); g++)
    if(c_groups()[g].at <= i) l++;
  return l;
}
enum { C_TAIL = 4 }; /* Apply, Cancel, Reset, Back: the bar under the list, they do not scroll with it */
static int c_glines(void) { /* the lines of the list */
  return c_na() + c_ngroups();
}
static int c_gvis(void) { /* the list's lines in view */
  int n = c_glines();
  return g_cvis > n ? n : g_cvis < 1 ? 1 : g_cvis;
}
static void cscroll_clamp(void) {
  if(g_cscroll > c_glines() - c_gvis()) g_cscroll = c_glines() - c_gvis();
  if(g_cscroll < 0) g_cscroll = 0;
}
/* keeps the selected row of the bindings page in view, with its heading when it is the first under it */
static void cscroll_follow(void) {
  int i = g_sel[OVL_PAGE_CONTROLS], v = c_gvis();
  if(i < c_na()) { /* (the bar under the list is always in view) */
    int l = c_line(i), first = l;
    for(int g = 0; g < c_ngroups(); g++)
      if(c_groups()[g].at == i) first = l - 1;
    if(first < g_cscroll) g_cscroll = first;
    if(l >= g_cscroll + v) g_cscroll = l - v + 1;
  }
  cscroll_clamp();
}
/* up 1, down 2, left 3, right 4: the list is one column; the bar under it reads Back, Reset, Cancel, Apply from the left
   (rows na + 3, na + 2, na + 1, na) */
static void cnav(int dir) {
  int na = c_na(), *s = &g_sel[OVL_PAGE_CONTROLS];
  if(*s > na + C_TAIL - 1) *s = na + C_TAIL - 1;
  if(*s < na) {
    if(dir == 1)
      *s = *s > 0 ? *s - 1 : na;
    else if(dir == 2)
      *s = *s + 1 < na ? *s + 1 : na; /* past the last row: Apply */
  } else if(dir == 1)
    *s = na - 1;
  else if(dir == 2)
    *s = 0;
  else if(dir == 3 && *s < na + C_TAIL - 1)
    ++*s;
  else if(dir == 4 && *s > na)
    --*s;
  cscroll_follow();
}
int ovl_capturing(void) {
  return g_mode == M_MENU ? g_cap : 0;
}
void ovl_capture_key(const char* name) {
  if(!name || !*name || g_mode != M_MENU) return;
  lk();
  if(g_cap == 1)
    cap_key(name);
  else if(g_cap == 2 && !strcmp(name, "Escape"))
    cap_stop();
  ulk();
  changed();
}

/* a row's value one step left (-1) or right (+1); settings take effect at once and are kept in the ini */
/* the scrolling list of a pick cheat's page: moving past its last (first) shown row scrolls it instead -> 1 the move is done */
static int pick_scroll(int dir) {
  if(g_page != OVL_PAGE_CHEATPICK || !cheats_found_scrolls()) return 0;
  int s = g_sel[g_page], first = cheats_found_scrolls(), last = cheats_found() - 1;
  if(dir > 0 && s == last && last >= first) return cheats_found_scroll(1);
  if(dir < 0 && s == first && last >= first) return cheats_found_scroll(-1);
  return 0;
}
/* a heading of the Cheats page is a row that is never the chosen one: the selection steps over it */
static int rows(int page, int* r);
static int row_is_head(int r) {
  if((r >= R_HSOUND && r <= R_HTUNE) || r == R_HTIP || ROW_TIP(r)) return 1;
  return g_page == OVL_PAGE_CHEATS && r >= R_CH0 && r <= R_CH39 && cheats_row_kind(r - R_CH0) == 2;
}
/* where Back and Esc lead */
static int page_parent(int page) {
  switch(page) {
    case OVL_PAGE_PAIR: return OVL_PAGE_PLAYERS;
    case OVL_PAGE_CHEATPICK: return OVL_PAGE_CHEATS;
    case OVL_PAGE_CONTROLS:
    case OVL_PAGE_CASK: return g_ccol ? OVL_PAGE_TUNE : OVL_PAGE_KBM;
    case OVL_PAGE_KBM:
    case OVL_PAGE_TUNE: return OVL_PAGE_INPUT;
    case OVL_PAGE_PLAYERS: return g_why == WHY_ASK ? OVL_PAGE_MAIN : OVL_PAGE_INPUT; /* (the game's own prompt opened it: no way through the menu) */
    default: return OVL_PAGE_MAIN;
  }
}
/* a row that opens a page of its own: an arrow at its right */
static int row_opens(int r) {
  return r == R_INPUT || r == R_AV || r == R_SETTINGS || r == R_CHEATS || r == R_KBM || r == R_PADPAGE || r == R_PLAYERS || r == R_KEYBINDS ||
         r == R_PADBINDS || r == R_PAIR;
}
static void sel_skip(int dir) {
  int r[ROWS_MAX], n = rows(g_page, r);
  int* s = &g_sel[g_page];
  if(n <= 0) return;
  if(*s >= n) *s = n - 1;
  for(int k = 0; k < n && row_is_head(r[*s]); k++) *s = (*s + (dir < 0 ? n - 1 : 1)) % n;
}
static void row_change(int r, int d) {
  if(r >= R_CH0 && r <= R_CH39) {
    if(g_page != OVL_PAGE_CHEATPICK && !cheats_row_searchable(r - R_CH0)) { /* (a long pick list changes on its own page only) */
      cheats_row_change(r - R_CH0, d);
      const char* said = cheats_notice();
      if(said[0]) toast(said);
      if(cheats_asking()) { g_page = OVL_PAGE_CHEATPICK; g_sel[OVL_PAGE_CHEATPICK] = 0; } /* the first cheat of this game: asked once */
    }
    changed();
    return;
  }
  switch(r) {
    case R_FPS: set_fps_mode(FPS_ORDER[(fps_pos(g_fps_mode) + d + 5) % 5]); break;
    case R_LIMIT: {
      static const int ORDER[3] = {1, 30, 0}; /* 60, 30, unlimited */
      int i = g_opt_fps == 30 ? 1 : g_opt_fps ? 0 : 2;
      g_opt_fps = ORDER[(i + d + 3) % 3];
      char v[4];
      snprintf(v, sizeof v, "%d", g_opt_fps);
      ini_set("fps_limit", v);
      break;
    }
    case R_FULLSCREEN: backend_fullscreen_set(!backend_fullscreen_get()); break;
    case R_DISPLAY: {
      static const int ORDER[3] = {2, 1, 0};
      int m = backend_display_mode_get(), i = m == 2 ? 0 : m == 1 ? 1 : 2; /* Fullscreen, Borderless, Windowed */
      backend_display_mode_set(ORDER[(i + d + 3) % 3]);
      break;
    }
    case R_MOUSE: {
      int on = !backend_mouse_mode_get();
      backend_mouse_mode_set(on);
      ini_set("mouse_right_stick", on ? "1" : "0");
      break;
    }
    case R_MSENS: {
      int x = backend_mouse_sens_get() + d * 10;
      x = x < 10 ? 10 : x > 500 ? 500 : x;
      backend_mouse_sens_set(x);
      char v[8];
      snprintf(v, sizeof v, "%d.%02d", x / 100, x % 100);
      ini_set("mouse_sensitivity", v);
      break;
    }
    case R_MINV: {
      int x = (backend_mouse_invert_get() + (d < 0 ? 3 : 1)) & 3;
      backend_mouse_invert_set(x);
      char v[4];
      snprintf(v, sizeof v, "%d", x);
      ini_set("mouse_invert", v);
      break;
    }
    case R_MCAM: {
      int on = !mcam_get_native();
      mcam_set_native(on);
      ini_set("mouse_camera", on ? "native" : "stick");
      break;
    }
    case R_JOYC: { /* either way switches: two settings */
      int j = backend_joycons_get();
      if(j < 0) return;
      backend_joycons_set(!j);
      toast(!j ? "Joy-Cons in pairs: each pair is one player" : "One Joy-Con per player: each one is a player");
      LOG("overlay: Joy-Cons %s (Players page)\n", !j ? "in pairs" : "one per player");
      break;
    }
    case R_KBP: {
      int mx = backend_players_max() < 1 ? 1 : backend_players_max();
      int k = (kb_player() + d + mx + 1) % (mx + 1); /* Off, 1..the players that play */
      backend_keyboard_player_set(k);
      char v[4];
      snprintf(v, sizeof v, "%d", k);
      ini_set("keyboard_player", v);
      break;
    }
    case R_MAXP: {
      int m = backend_players_max() + d;
      m = m < 1 ? SWR_OVL_PLAYERS : m > SWR_OVL_PLAYERS ? 1 : m;
      backend_players_max_set(m);
      char v[4];
      snprintf(v, sizeof v, "%d", m);
      ini_set("max_players", v);
      g_sel[OVL_PAGE_PLAYERS] = m + 1; /* the rows above it changed: the selection stays on this row */
      break;
    }
    case R_VOL: {
      int x = g_volume + d * 10;
      g_volume = x < 0 ? 0 : x > 100 ? 100 : x;
      char v[8];
      snprintf(v, sizeof v, "%d", g_volume);
      ini_set("volume", v);
      break;
    }
    case R_MUTE:
      g_mute = !g_mute;
      ini_set("mute", g_mute ? "1" : "0");
      break;
    case R_BGA:
      g_bg_audio = (g_bg_audio + d + 3) % 3;
      ini_set("background_audio", g_bg_audio == 2 ? "2" : g_bg_audio ? "1" : "0");
      break;
    case R_PRESENT:
      if(!present_offered(g_present)) g_present = 0; /* (shown as On) */
      do g_present = (g_present + d + 3) % 3;
      while(!present_offered(g_present));
      vkp_set_mode(g_present);
      ini_set("present_mode", g_present == 2 ? "off" : g_present ? "fast" : "vsync");
      break;
    case R_PAUSE_PAD:
      g_pause_pad = !g_pause_pad;
      ini_set("pause_on_disconnect", g_pause_pad ? "1" : "0");
      break;
    case R_CLOCK:
      g_clock24 = !g_clock24;
      ini_set("clock_24h", g_clock24 ? "1" : "0");
      break;
    case R_PAUSE_FOCUS:
      g_pause_focus = !g_pause_focus;
      ini_set("pause_on_focus_loss", g_pause_focus ? "1" : "0");
      break;
    case R_TSEAT: { /* the next (or previous) seat with a controller */
      PadTune t;
      for(int i = 1; i <= SWR_OVL_PLAYERS; i++) {
        int s = ((g_tseat + d * i) % SWR_OVL_PLAYERS + SWR_OVL_PLAYERS) % SWR_OVL_PLAYERS;
        if(backend_tune_get(s, &t)) {
          g_tseat = s;
          break;
        }
      }
      break;
    }
    case R_TDZL:
    case R_TDZR:
    case R_TSL:
    case R_TSR:
    case R_TIL:
    case R_TIR:
    case R_TRUM:
    case R_TGY:
    case R_TGI: {
      PadTune t;
      if(!tune_cur(&t)) return;
      int k = r == R_TDZR || r == R_TSR || r == R_TIR;
      if(r == R_TDZL || r == R_TDZR) {
        int v = t.dz[k] + d * 2;
        if((t.dz[k] - PT_DZ_DEF) * (v - PT_DZ_DEF) < 0) v = PT_DZ_DEF; /* (odd: stops on the default on the way past) */
        t.dz[k] = v;
      } else if(r == R_TSL || r == R_TSR)
        t.sens[k] += d * 10;
      else if(r == R_TIL || r == R_TIR)
        t.inv[k] = (t.inv[k] + d + 4) % 4;
      else if(r == R_TRUM)
        t.rumble += d * 10;
      else if(r == R_TGY)
        t.gyro += d * 25;
      else
        t.ginv = (t.ginv + d + 4) % 4;
      pt_fix(&t);
      backend_tune_set(g_tseat, &t);
      if(r == R_TRUM) backend_tune_rumble_test(g_tseat);
      break;
    }
    default: return;
  }
  changed();
}
/* the keyboard, opened from the Cheats page to search a long list: the menu comes back with the names found (the game stays held) */
static void search_thread(void* a) {
  (void)a;
  while(!g_kb_done && !g_quit) plat_sleep_ns(5000000);
  lk();
  int ok = g_kb_done == 1, k = 0, row = g_search_row;
  for(int i = 0; ok && i < g_kb_len && k < (int)sizeof g_search_text - 1; i++)
    if(g_kb_text[i] >= 32 && g_kb_text[i] < 127) g_search_text[k++] = (char)g_kb_text[i];
  g_search_text[k] = 0;
  while(k > 0 && g_search_text[k - 1] == ' ') g_search_text[--k] = 0;
  if(g_kb_qty) { /* "how many": the list page it came from is still there */
    int q = atoi(g_search_text), mx = cheats_qty_max(), bad = ok && k && q < 1;
    g_kb_qty = 0;
    if(ok && !bad) cheats_qty_give(k ? (q > mx ? mx : q) : 0);
    else cheats_qty_cancel();
    g_ft_reset = 1;
    g_page = OVL_PAGE_CHEATPICK;
    g_mode = M_MENU;
    g_search_row = -1;
    ulk();
    const char* said = cheats_notice();
    if(bad) toast("Type a number");
    else if(ok && said[0]) toast(said);
    changed();
    return;
  }
  int n = ok && row >= 0 ? (g_kb_exact ? cheats_search_exact(row, g_search_text) : cheats_search(row, g_search_text)) : 0;
  g_kb_exact = 0;
  g_ft_reset = 1;
  g_page = (ok && n) || cheats_found_scrolls() ? OVL_PAGE_CHEATPICK : OVL_PAGE_CHEATS; /* a pick cheat's page stays, also when the search was cancelled */
  g_mode = M_MENU; /* the menu first, then the search is over: the game stays held all the way (game_held) */
  g_search_row = -1;
  if(ok && n) g_sel[OVL_PAGE_CHEATPICK] = cheats_found_scrolls() && cheats_found() > 2 ? 2 : 0;
  ulk();
  const char* said2 = cheats_notice();
  if(said2[0]) toast(said2);
  else if(ok && !n) toast("No name has that text");
  else if(ok && cheats_found_more()) toast("More names match: search again with more letters");
  LOG("overlay: cheat search \"%s\": %d names\n", g_search_text, n);
  changed();
}
static void search_open(int row) { g_kb_qty = g_kb_exact = 0; g_sugg_n = 0; /* (the menu's lock is held by the caller's caller? no: called from row_activate, as the other rows) */
  g_search_row = row;
  g_kb_max = 16;
  g_kb_len = g_kb_caret = 0;
  g_kb_shift = 0;
  g_kb_row = 1;
  g_kb_col = 0;
  g_kb_done = 0;
  g_mode = M_KEYS;
  g_open_ns = plat_ns();
  plat_thread(search_thread, NULL, 1u << 20);
  changed();
}
static void search_open(int row);
/* a stackable thing was chosen: the keyboard asks how many (empty = as many as can be carried) */
static void qty_open(int row) {
  search_open(row);
  g_kb_qty = 1;
  g_kb_max = 4;
  g_kb_row = 0; /* the digits */
}
static void row_activate(int r, uint64_t held) {
  if(r >= R_CH0 && r <= R_CH39) {
    if(g_page == OVL_PAGE_CHEATPICK) {
      int rc = cheats_found_take(r - R_CH0);
      const char* said = cheats_notice();
      if(said[0]) toast(said);
      if(rc == 2) { search_open(cheats_found_row()); return; }
      if(rc == 3) { qty_open(cheats_found_row()); return; }
      if(rc == 0) g_page = OVL_PAGE_CHEATS;
      else if(g_sel[OVL_PAGE_CHEATPICK] >= cheats_found() || !said[0]) g_sel[OVL_PAGE_CHEATPICK] = 0; /* a new list: from its top; a given thing: stay on it */
      { int ps = cheats_found_sel(); if(rc && ps >= 0) g_sel[OVL_PAGE_CHEATPICK] = ps; } /* a pick cheat's lists: on the opened list's first name, on the chosen name */
      changed();
    } else if(cheats_row_is_give(r - R_CH0)) {
      if(cheats_give_open(r - R_CH0)) { g_page = OVL_PAGE_CHEATPICK; g_sel[OVL_PAGE_CHEATPICK] = 0; }
      changed();
    } else if(cheats_row_searchable(r - R_CH0)) { /* a long pick list: its own page (switch, search, the whole list) */
      if(cheats_give_open(r - R_CH0)) { g_page = OVL_PAGE_CHEATPICK; g_sel[OVL_PAGE_CHEATPICK] = 0; }
      changed();
    }
    else
      row_change(r, 1);
    return;
  }
  switch(r) {
    case R_RESUME: menu_close(held); break;
    case R_SETTINGS:
      g_page = OVL_PAGE_SETTINGS;
      g_sel[g_page] = 0;
      break;
    case R_INPUT:
    case R_KBM:
    case R_AV:
      g_page = r == R_INPUT ? OVL_PAGE_INPUT : r == R_KBM ? OVL_PAGE_KBM : OVL_PAGE_AV;
      g_sel[g_page] = 0;
      sel_skip(1); /* past the first heading */
      break;
    case R_CHEATS:
      g_page = OVL_PAGE_CHEATS;
      g_sel[g_page] = 0;
      sel_skip(1); /* past the first heading */
      break;
    case R_CONTROLS:
    case R_KEYBINDS:
    case R_PADBINDS:
      g_page = OVL_PAGE_CONTROLS;
      g_ccol = r == R_CONTROLS ? g_last_pad != 0 : r == R_PADBINDS; /* one kind a page: the keyboard's keys or the controller's buttons */
      g_sel[g_page] = 0;
      g_cscroll = 0;
      bind_load();
      break;
    case R_CRESET: bind_reset(); break;
    case R_CAPPLY:
      if(!c_pending()) {
        toast("Nothing to apply: no control was changed");
        break;
      }
      c_apply();
      toast("Applied: the game uses these controls now");
      break;
    case R_CCANCEL:
      if(!c_pending()) {
        toast("Nothing to cancel: no control was changed");
        break;
      }
      c_drop();
      toast("Changes dropped: the controls are as they were");
      break;
    case R_CASK_YES:
    case R_CASK_NO:
      if(r == R_CASK_YES)
        c_apply();
      else
        c_drop();
      toast(r == R_CASK_YES ? "Applied: the game uses these controls now" : "Changes dropped: the controls are as they were");
      g_page = page_parent(OVL_PAGE_CASK);
      if(g_cask_close) menu_close(held);
      break;
    case R_PLAYERS:
      g_page = OVL_PAGE_PLAYERS;
      g_sel[g_page] = 0;
      break;
    case R_PAIR: /* the search starts here and ends when the page is left (ovl_frame) */
      g_page = OVL_PAGE_PAIR;
      g_sel[g_page] = 0;
      g_bt_msg[0] = 0;
      g_bt_ask[0] = 0;
      bt_open();
      bt_snap();
      LOG("overlay: Add a controller page opened (Bluetooth search on)\n");
      break;
    case R_BT0:
    case R_BT1:
    case R_BT2:
    case R_BT3:
    case R_BT4:
    case R_BT5:
    case R_BT6:
    case R_BT7: { /* one press does what the row offers, as the launcher's pairing panel */
      if(r - R_BT0 >= g_bt_n) break;
      const bt_device* d = &g_bt[r - R_BT0];
      if(d->busy) break;
      /* a paired controller is only ever connected here. Pair again (which forgets it first) is offered only after it refused a
         connect on this page, and done only on a second press on the same row (2026-12-14: one press on a guess removed a pairing) */
      int again = d->paired && !d->connected && d->refused, yes = again && bt_asked(d);
      LOG("overlay: Add a controller: %s %s\n", d->connected ? "disconnect" : yes ? "pair again (confirmed)" : again ? "pair again asked" : d->paired ? "connect" : "pair", d->name);
      g_bt_ask[0] = 0;
      if(d->connected)
        bt_disconnect(d->path);
      else if(yes)
        bt_repair(d->path);
      else if(again) {
        snprintf(g_bt_ask, sizeof g_bt_ask, "%s", d->address);
        g_bt_ask_sel = g_sel[OVL_PAGE_PAIR];
        g_bt_ask_until = plat_ns() + 8000000000ull;
      } else if(d->paired)
        bt_connect(d->path);
      else
        bt_pair(d->path);
      break;
    }
    case R_TUNE:
    case R_PADPAGE:
      g_page = OVL_PAGE_TUNE;
      g_sel[g_page] = 0;
      sel_skip(1);
      tune_first_seat();
      break;
    case R_TLIVE: { /* starts the test; the live overlay's End live test button (a click on this row) ends it */
      PadTune t;
      if(g_tlive || tune_cur(&t)) {
        g_tlive = !g_tlive;
        changed();
      }
      break;
    }
    case R_TRESET: {
      PadTune t;
      if(tune_cur(&t)) {
        char id[PT_ID];
        memcpy(id, t.id, sizeof id);
        pt_default(&t, id);
        backend_tune_set(g_tseat, &t);
        toast("Controller back to how it came");
      }
      break;
    }
    case R_PL0:
    case R_PL1:
    case R_PL2:
    case R_PL3:
      g_cap = 3;
      g_cap_act = r - R_PL0;
      g_cap_armed = 0;
      g_cap_until = plat_ns() + 10000000000ull;
      backend_player_claim(g_cap_act);
      break;
    case R_SHOT:
      menu_close(held);
      g_shot_in = 3;
      break;
    case R_QUIT:
    case R_RESTART:
      g_restart_ask = r == R_RESTART;
      g_page = OVL_PAGE_QUIT;
      g_sel[g_page] = 0;
      break;
    case R_QUIT_YES:
      LOG("overlay: %s from the pause menu\n", g_restart_ask ? "restart" : "quit");
      g_restart = g_restart_ask;
      g_quit = 1;
      break;
    case R_TIP_NEVER:
      g_tip_on = 0;
      ini_set("skate_tip", "0");
      toast("Not shown again for this game");
      menu_close(held);
      break;
    case R_TIP_OK:
    case R_QUIT_NO: menu_close(held); break; /* "Keep playing": straight back to the game */
    case R_BACK:
      if(g_page == OVL_PAGE_CHEATPICK && cheats_found_back()) { int ps = cheats_found_sel(); g_sel[OVL_PAGE_CHEATPICK] = ps >= 0 ? ps : 0; break; }
      if(c_ask(0)) break;
      g_page = page_parent(g_page); break;
    default:
      if(r >= R_CBIND) {
        cap_start(r - R_CBIND, g_ccol);
        return;
      }
      row_change(r, 1);
      return;
  }
  changed();
}
static void menu_back(uint64_t held) {
  if(g_cap) {
    cap_stop();
    return;
  }
  if(g_page == OVL_PAGE_TUNE && g_tlive) { /* Esc or a right click ends the live test first */
    g_tlive = 0;
    changed();
    return;
  }
  if(g_page == OVL_PAGE_MAIN || g_page == OVL_PAGE_TIP)
    menu_close(held);
  else {
    if(g_page == OVL_PAGE_CHEATPICK && cheats_found_back()) { int ps = cheats_found_sel(); g_sel[OVL_PAGE_CHEATPICK] = ps >= 0 ? ps : 0; }
    else if(c_ask(0)) return;
    else if(g_page == OVL_PAGE_CASK) g_page = OVL_PAGE_CONTROLS; /* Esc on the question: back to the page, the changes still there */
    else g_page = page_parent(g_page);
    changed();
  }
}

void ovl_tip_skate(void) {
  if(g_tip_on && !g_tip_shown) __atomic_store_n(&g_tip_req, 1, __ATOMIC_RELAXED);
}
void ovl_menu(int page) {
  if(!ovl_ready()) return;
  lk();
  if(g_mode == M_NONE) {
    g_mode = M_MENU;
    g_open_ns = plat_ns();
    g_why = WHY_NONE;
    g_menu_seat = -1;
    for(int i = 0; i < OVL_PAGES; i++) g_sel[i] = 0;
    LOG("overlay: pause menu, the game waits (frame %d)\n", g_frames);
    backend_overlay_opened();
  }
  if(g_mode == M_MENU) {
    g_page = page;
    g_sel[page] = 0;
    g_cap = 0;
    if(page == OVL_PAGE_CONTROLS) {
      g_ccol = g_last_pad != 0;
      g_cscroll = 0;
      bind_load();
    }
  }
  ulk();
  changed();
}
void ovl_fps_cycle(void) {
  if(!g_enabled) return;
  lk();
  set_fps_mode(FPS_ORDER[(fps_pos(g_fps_mode) + 1) % 5]);
  ulk();
}
void ovl_home(void) {
  g_home_seat = -1;
  g_home_req = 1;
}
void ovl_home_seat(int seat) {
  g_home_seat = seat;
  g_home_req = 1;
}
void ovl_controller(int connected) {
  if(connected) {
    __atomic_store_n(&g_pad_lost_ns, 0, __ATOMIC_RELAXED);
    g_pad_back_req = 1;
  } else
    __atomic_store_n(&g_pad_lost_ns, plat_ns() | 1, __ATOMIC_RELAXED);
}
void ovl_focus(int focused) {
  g_unfocused = !focused;
  if(focused)
    __atomic_store_n(&g_unfocus_ns, 0, __ATOMIC_RELAXED);
  else if(!__atomic_load_n(&g_unfocus_ns, __ATOMIC_RELAXED))
    __atomic_store_n(&g_unfocus_ns, plat_ns() | 1, __ATOMIC_RELAXED);
}
/* ovl_pad (main thread): the reports above, once their wait is over. The menu opens only when nothing is open (the keyboard, or the
   menu the player opened, stays as it is) */
static void pause_by_itself(void) {
  uint64_t now = plat_ns(), t;
  int why = WHY_NONE;
  t = __atomic_load_n(&g_pad_lost_ns, __ATOMIC_RELAXED);
  if(t && now - t >= 3000000000ull) {
    __atomic_store_n(&g_pad_lost_ns, 0, __ATOMIC_RELAXED);
    if(g_pause_pad) why = WHY_PAD;
    LOG("overlay: the controller is gone for 3 s%s\n", g_pause_pad ? "" : " (pause_on_disconnect=0: no pause)");
  }
  t = __atomic_load_n(&g_unfocus_ns, __ATOMIC_RELAXED);
  if(t && now - t >= 500000000ull) {
    __atomic_store_n(&g_unfocus_ns, 0, __ATOMIC_RELAXED);
    if(g_pause_focus && why == WHY_NONE) why = WHY_FOCUS;
  }
  if(why != WHY_NONE && g_mode == M_NONE) {
    ovl_menu(OVL_PAGE_MAIN);
    if(g_mode == M_MENU) {
      lk();
      g_why = why;
      ulk();
      changed();
      LOG("overlay: paused by itself (%s)\n", why == WHY_PAD ? "controller disconnected" : "window lost focus");
    }
  }
  if(__atomic_load_n(&g_tip_req, __ATOMIC_RELAXED) && g_mode == M_NONE) {
    __atomic_store_n(&g_tip_req, 0, __ATOMIC_RELAXED);
    if(g_tip_on && !g_tip_shown) {
      ovl_menu(OVL_PAGE_TIP);
      if(g_mode == M_MENU) {
        int r[ROWS_MAX], n = rows(OVL_PAGE_TIP, r);
        lk();
        g_tip_shown = 1;
        for(int i = 0; i < n; i++)
          if(r[i] == R_TIP_OK) g_sel[OVL_PAGE_TIP] = i;
        ulk();
        changed();
        LOG("overlay: how to play Skateboarding without a Joy-Con 2 (once a run; skate_tip=0 ends it)\n");
      }
    }
  }
  if(g_pad_back_req) {
    g_pad_back_req = 0;
    if(g_mode == M_MENU && g_why == WHY_PAD) {
      lk();
      g_why = WHY_PAD_BACK;
      ulk();
      changed();
      LOG("overlay: the controller is back\n");
    }
  }
}

static uint32_t utf8_next(const char** s);
static uint32_t utf8_next_pub(const char** s) {
  return utf8_next(s);
}
/* ------------------------------------------------------------------ keyboard state */
static const char* KB_ROWS[2][4] = {{"1234567890-", "qwertyuiop/", "asdfghjkl'@", "zxcvbnm,.?!"},
                                    {"1234567890_", "QWERTYUIOP\\", "ASDFGHJKL\"#", "ZXCVBNM;:&*"}};
enum { KB_COLS = 11, KB_ROWS_N = 5, KB_BOTTOM = 4 }; /* row 4: Shift, Space, Backspace, OK */
static void kb_insert(uint32_t c) {
  if(c < 32 || c == 127 || g_kb_len >= g_kb_max || g_kb_len >= (int)(sizeof g_kb_text / 4) - 1) return;
  memmove(g_kb_text + g_kb_caret + 1, g_kb_text + g_kb_caret, (size_t)(g_kb_len - g_kb_caret) * 4);
  g_kb_text[g_kb_caret++] = c;
  g_kb_len++;
}
static void kb_backspace(void) {
  if(g_kb_caret > 0) {
    memmove(g_kb_text + g_kb_caret - 1, g_kb_text + g_kb_caret, (size_t)(g_kb_len - g_kb_caret) * 4);
    g_kb_caret--;
    g_kb_len--;
  }
}
static void kb_delete(void) {
  if(g_kb_caret < g_kb_len) {
    memmove(g_kb_text + g_kb_caret, g_kb_text + g_kb_caret + 1, (size_t)(g_kb_len - g_kb_caret - 1) * 4);
    g_kb_len--;
  }
}
static void kb_press(void) { /* the selected key */
  if(g_kb_row < 0) { /* a name of the strip: it becomes the text and the search is that name */
    if(g_kb_col >= 0 && g_kb_col < g_sugg_n) {
      int k = 0;
      for(const char* c = g_sugg[g_kb_col]; *c && k < 63; c++) g_kb_text[k++] = (unsigned char)*c;
      g_kb_len = g_kb_caret = k;
      g_kb_exact = 1;
      g_kb_done = 1;
    }
    return;
  }
  if(g_kb_row < KB_BOTTOM) {
    kb_insert((unsigned char)KB_ROWS[g_kb_shift ? 1 : 0][g_kb_row][g_kb_col]);
    if(g_kb_shift == 1) g_kb_shift = 0;
    return;
  }
  int k = g_kb_col * 4 / KB_COLS; /* the bottom row's four wide keys share the 11 columns */
  if(k == 0)
    g_kb_shift = g_kb_shift ? 0 : 1;
  else if(k == 1)
    kb_insert(' ');
  else if(k == 2)
    kb_backspace();
  else
    g_kb_done = 1;
}

/* ------------------------------------------------------------------ input */
int ovl_key(int key, uint32_t ch) {
  if(!ovl_ready() || g_mode == M_NONE) return 0;
  lk();
  g_last_pad = 0;
  if(g_mode == M_KEYS) {
    switch(key) {
      case OVK_ENTER:
        if(g_kb_row < 0) kb_press(); /* a highlighted name of the strip */
        else g_kb_done = 1;
        break;
      case OVK_UP: /* onto the strip of names (Down leaves it) */
        if(g_sugg_n > 0 && g_kb_row >= 0) g_kb_row = -1, g_kb_col = 0;
        break;
      case OVK_DOWN:
        if(g_kb_row < 0) g_kb_row = 1, g_kb_col = 0;
        break;
      case OVK_ESC: g_kb_done = 2; break;
      case OVK_BACK: kb_backspace(); break;
      case OVK_DEL: kb_delete(); break;
      case OVK_LEFT:
        if(g_kb_row < 0 && g_sugg_n > 0) g_kb_col = (g_kb_col + g_sugg_n - 1) % g_sugg_n;
        else if(g_kb_caret > 0) g_kb_caret--;
        break;
      case OVK_RIGHT:
        if(g_kb_row < 0 && g_sugg_n > 0) g_kb_col = (g_kb_col + 1) % g_sugg_n;
        else if(g_kb_caret < g_kb_len) g_kb_caret++;
        break;
      case OVK_HOME: g_kb_caret = 0; break;
      case OVK_END: g_kb_caret = g_kb_len; break;
      case OVK_NONE:
        if(ch) kb_insert(ch);
        break;
      default: break;
    }
  } else {
    int r[ROWS_MAX], n = rows(g_page, r);
    int* s = &g_sel[g_page];
    if(*s >= n) *s = n - 1;
    if(g_cap) {
      if(key == OVK_ESC) cap_stop();
      ulk();
      changed();
      return 1;
    } /* waiting for a button: Esc cancels */
    if(g_page == OVL_PAGE_CONTROLS && (key == OVK_LEFT || key == OVK_RIGHT || key == OVK_UP || key == OVK_DOWN || key == OVK_TAB)) {
      if(key == OVK_TAB)
        cnav(2); /* (one kind a page since 2026-12-28: Tab steps down, as on the other pages) */
      else
        cnav(key == OVK_UP ? 1 : key == OVK_DOWN ? 2 : key == OVK_LEFT ? 3 : 4);
      g_mouse = 0;
      ulk();
      changed();
      return 1;
    }
    switch(key) {
      case OVK_UP:
        if(pick_scroll(-1)) break;
        *s = (*s + n - 1) % n; sel_skip(-1); break;
      case OVK_DOWN:
      case OVK_TAB:
        if(pick_scroll(1)) break;
        *s = (*s + 1) % n; sel_skip(1); break;
      case OVK_LEFT:
        if(PAGE_YN(g_page))
          *s = 0;
        else
          row_change(r[*s], -1);
        break;
      case OVK_RIGHT:
        if(PAGE_YN(g_page))
          *s = 1;
        else
          row_change(r[*s], 1);
        break;
      case OVK_ENTER: row_activate(r[*s], 0); break;
      case OVK_ESC:
      case OVK_BACK: menu_back(0); break;
      default: break;
    }
    if(g_page == OVL_PAGE_CONTROLS) cscroll_follow();
  }
  g_mouse = 0;
  ulk();
  changed();
  return 1;
}

/* pad bits as the game sees them (HidNpadButton): A 0 B 1 X 2 Y 3 L 6 R 7 + 10 - 11, D-pad left 12 up 13 right 14 down 15,
   left stick as buttons 16..19 (left up right down) */
/* SWR_OVL_SCRIPT="s:action,s:action,...": tests drive the overlay with nobody at the keys, s = seconds since the start. Actions:
   menu controls esc up down left right enter fps0 fps1 fps2, kb (opens the keyboard on a thread of its own, default "Link"),
   type:TEXT (typed characters), pad:HEX (one pad poll with those buttons held, then released), key:NAME (the key awaited on the
   Controls page, by its key_map name), mouse:X:Y:BUTTON (canvas pixels; button 0 a move, 1 left click, 3 right, 4 / 5 the wheel),
   padoff / padon / focusout / focusin (as the backend reports them: pausing by itself, b22), pad2:HEX .. pad4:HEX (players 2..4, b25),
   ask:N (b39: the controller applet's "the game asks for N players" Players page, on a thread of its own) */
static volatile uint64_t g_script_px[4]; /* pad2:HEX .. pad4:HEX */
uint64_t ovl_script_player(int seat) {
  if(seat < 1 || seat > 3) return 0;
  return __atomic_exchange_n(&g_script_px[seat], 0, __ATOMIC_RELAXED);
}
int ovl_players_prompt(int mn);
static void ask_thread(void* a) {
  int r = ovl_players_prompt((int)(intptr_t)a);
  LOG("overlay: script players prompt returned %d\n", r);
}
static void kb_thread(void* a) {
  (void)a;
  static const uint16_t d[] = {'L', 'i', 'n', 'k', 0};
  uint16_t out[64];
  int n = ovl_text_input(d, out, 12);
  char u[64];
  int k = 0;
  for(int i = 0; i < n && k < 60; i++) u[k++] = out[i] < 128 ? (char)out[i] : '?';
  u[k] = 0;
  LOG("overlay: script keyboard returned %d \"%s\"\n", n, u);
}
static void script_step(uint64_t* b) {
  static const char* sp;
  static int init;
  static uint64_t pad_hold;
  if(!init) {
    init = 1;
    sp = getenv("SWR_OVL_SCRIPT");
    if(sp && !*sp) sp = NULL;
    if(sp) LOG("overlay: test script %s\n", sp);
  }
  if(pad_hold) {
    *b |= pad_hold;
    pad_hold = 0;
    return;
  }
  if(!sp || !*sp) return;
  double at = strtod(sp, NULL);
  if((plat_ns() - g_t_start) / 1e9 < at) return;
  const char* c = strchr(sp, ':');
  if(!c) {
    sp = NULL;
    return;
  }
  c++;
  const char* e = strchr(c, ',');
  size_t n = e ? (size_t)(e - c) : strlen(c);
  char a[96];
  if(n >= sizeof a) n = sizeof a - 1;
  memcpy(a, c, n);
  a[n] = 0;
  sp = e ? e + 1 : NULL;
  LOG("overlay: script %s (keys %d: row %d col %d, names %d)\n", a, g_mode == M_KEYS, g_kb_row, g_kb_col, g_sugg_n);
  if(!strcmp(a, "menu"))
    ovl_menu(OVL_PAGE_MAIN);
  else if(!strcmp(a, "controls"))
    ovl_menu(OVL_PAGE_CONTROLS);
  else if(!strcmp(a, "esc"))
    ovl_key(OVK_ESC, 0);
  else if(!strcmp(a, "up"))
    ovl_key(OVK_UP, 0);
  else if(!strcmp(a, "down"))
    ovl_key(OVK_DOWN, 0);
  else if(!strcmp(a, "left"))
    ovl_key(OVK_LEFT, 0);
  else if(!strcmp(a, "right"))
    ovl_key(OVK_RIGHT, 0);
  else if(!strcmp(a, "enter"))
    ovl_key(OVK_ENTER, 0);
  else if(!strcmp(a, "tab"))
    ovl_key(OVK_TAB, 0);
  else if(!strncmp(a, "fps", 3)) {
    lk();
    set_fps_mode(atoi(a + 3));
    ulk();
  } else if(!strcmp(a, "kb"))
    plat_thread(kb_thread, NULL, 1u << 20);
  else if(!strncmp(a, "ask:", 4)) /* b39: the controller applet's prompt, as the game's thread would open it */
    plat_thread(ask_thread, (void*)(intptr_t)atoi(a + 4), 1u << 20);
  else if(!strncmp(a, "type:", 5)) {
    const char* t = a + 5;
    while(*t) ovl_key(OVK_NONE, utf8_next_pub(&t));
  } else if(!strncmp(a, "pad:", 4)) {
    *b |= strtoull(a + 4, NULL, 16);
    pad_hold = 0;
  } else if(!strncmp(a, "key:", 4))
    ovl_capture_key(a + 4); /* a key by its key_map name, as the backend hands it while one is awaited */
  else if(!strncmp(a, "pad", 3) && a[3] >= '2' && a[3] <= '4' && a[4] == ':')
    g_script_px[a[3] - '1'] = strtoull(a + 5, NULL, 16);
  else if(!strcmp(a, "padoff"))
    ovl_controller(0);
  else if(!strcmp(a, "padon"))
    ovl_controller(1);
  else if(!strcmp(a, "focusout"))
    ovl_focus(0);
  else if(!strcmp(a, "focusin"))
    ovl_focus(1);
  else if(!strncmp(a, "mouse:", 6)) {
    int x = 0, y = 0, bt = 0;
    sscanf(a + 6, "%d:%d:%d", &x, &y, &bt);
    ovl_mouse(x, y, CW, CH, bt, bt != 0);
  } /* canvas pixels */
}

/* A controller's battery running low is said once, in a note that goes by itself (in the game or over the menu): when it gets low,
   and again only after it was charged or 10 minutes later for a controller that reconnects. Looked at once a second (the backend reads
   the kernel every 20 s), from 8 s after the start. SWR_BATTERY_NOTE=0 turns it off; unset, SWR_FIRST_PLAY_NOTE=0 does too (the
   checks set that one so a picture never has a note in it) */
static void battery_watch(void) {
  static int off = -1, was_low[SWR_OVL_PLAYERS];
  static uint64_t next, said[SWR_OVL_PLAYERS];
  if(off < 0) {
    const char* e = getenv("SWR_BATTERY_NOTE");
    const char* f = getenv("SWR_FIRST_PLAY_NOTE");
    off = e && *e ? *e == '0' : f && *f == '0'; /* (SWR_BATTERY_NOTE=1 keeps it on in a check: the note's own test) */
  }
  uint64_t now = plat_ns();
  if(off || now < next || !g_ready || now - g_t_start < 8000000000ull) return; /* (not over the start-up screen) */
  next = now + 1000000000ull;
  for(int s = 0; s < SWR_OVL_PLAYERS; s++) {
    int pct = -1, chg = 0, low = 0;
    low = backend_pad_battery(s, &pct, &chg, &low) && low;
    if(low && !was_low[s] && (!said[s] || now - said[s] >= 600000000000ull)) {
      char m[96], nm[64];
      int many = 0;
      for(int i = 0; i < SWR_OVL_PLAYERS; i++) many += backend_player_name(i, nm, sizeof nm);
      if(many > 1) snprintf(m, sizeof m, "Player %d's controller battery is low (%d%%)", s + 1, pct);
      else snprintf(m, sizeof m, "Controller battery is low (%d%%)", pct);
      lk();
      toast_for(m, 5000000000ull);
      g_toast_warn = 1;
      ulk();
      said[s] = now | 1;
      LOG("overlay: %s\n", m);
    }
    was_low[s] = low;
  }
}

#define PB(n) (1ull << (n))
void ovl_pad(uint64_t* b, int32_t* lx, int32_t* ly, int32_t* rx, int32_t* ry) {
  if(!g_enabled) return;
  script_step(b);
  if(g_home_req) {
    g_home_req = 0;
    if(g_mode == M_MENU) {
      lk();
      menu_close(*b);
      ulk();
    } else if(g_mode == M_NONE) {
      int seat = g_home_seat;
      ovl_menu(OVL_PAGE_MAIN);
      if(g_mode == M_MENU) g_menu_seat = seat;
    }
  }
  pause_by_itself();
  battery_watch();
  if(g_mode == M_NONE) {
    if(g_suppress) {
      g_suppress &= *b;
      *b &= ~g_suppress;
    } /* the press that closed the menu stays out of the game until let go */
    return;
  }
  if(g_mode == M_MENU && g_page == OVL_PAGE_PLAYERS) { /* b39: controllers that come and go (Joy-Cons regrouping) show at once */
    static uint32_t sig_was;
    uint32_t sig = 2166136261u;
    char nm[64];
    for(int i = 0; i < SWR_OVL_PLAYERS; i++) {
      if(!backend_player_name(i, nm, sizeof nm)) nm[0] = 0;
      for(const char* c = nm; *c; c++) sig = (sig ^ (uint8_t)*c) * 16777619u;
      sig = (sig ^ (uint32_t)(i + 1)) * 16777619u;
    }
    sig = (sig ^ (uint32_t)(backend_joycons_get() + 2) ^ (uint32_t)backend_joycons_busy() << 4) * 16777619u;
    if(sig != sig_was) {
      sig_was = sig;
      changed();
    }
  }
  static uint64_t prev;
  static uint64_t rep_at;
  static int rep_dir;
  uint64_t cur = *b, down;
  /* the live controller test (the tuning page's Live controller test row): every button and stick only shows in the test, and
     holding South (by position) for 1 s ends it, with a ring filling round South. The press that ended it keeps South out until
     let go (it would go back as B) */
  {
    static int block = 0;
    static uint64_t since;
    int south = (backend_pad_physical() >> 1) & 1, live = g_mode == M_MENU && g_page == OVL_PAGE_TUNE && g_tlive;
    if(!south) block = 0;
    if(south && block) cur &= ~0xfull;
    float h = 0;
    if(live) {
      if(south && !block) {
        uint64_t t = plat_ns();
        if(!since) since = t;
        h = (t - since) / 1e9f;
        if(h >= 1) {
          h = 0;
          since = 0;
          block = 1;
          g_tlive = 0;
          cur &= ~0xfull; /* this frame too: the test is off now, and South's B would go back */
          changed();
        }
      } else
        since = 0;
    } else {
      since = 0;
      if(g_tlive && !(g_mode == M_MENU && g_page == OVL_PAGE_TUNE)) g_tlive = 0; /* the page or menu left another way */
    }
    if(h != g_shold) {
      g_shold = h;
      changed();
    }
  }
  if(g_mode == M_MENU && g_page == OVL_PAGE_TUNE && g_tlive) {
    /* the live test: nothing acts (the buttons and sticks are what is being tried), and it is drawn again whenever its controller
       moves */
    cur = 0;
    int32_t ax[6];
    uint64_t pb;
    static int32_t last[9];
    if(backend_tune_live(g_tseat, ax, &pb)) {
      uint32_t xb;
      int kind = backend_tune_kind(g_tseat, &xb); /* a different controller: its drawing */
      int32_t q[9] = {ax[0] >> 9, ax[1] >> 9, ax[2] >> 9, ax[3] >> 9, ax[4] >> 10, ax[5] >> 10, (int32_t)(pb ^ (pb >> 32)), (int32_t)xb, kind};
      if(memcmp(q, last, sizeof q)) {
        memcpy(last, q, sizeof q);
        changed();
      }
    }
  }
  down = cur & ~prev;
  prev = cur;
  /* rebinding (2026-12-09): waiting for a button, the next one pressed (by position, so a swap reads right) is taken, once every button
     was let go first; after it, nothing counts until all are let go again (the held button may do something else now) */
  if(g_mode == M_MENU && g_cap) {
    uint64_t ph = backend_pad_physical();
    static uint64_t pprev;
    uint64_t pdown = ph & ~pprev;
    pprev = ph;
    lk();
    if(g_cap == 2 && !g_cap_armed) {
      if(!ph) g_cap_armed = 1;
    } else if(g_cap == 2 && pdown) {
      int bit = -1;
      for(int i = 0; i < 16 && bit < 0; i++)
        if(pdown & (1ull << i)) bit = i;
      for(int i = 0; i < PAD_EXTRAS && bit < 0; i++)
        if(pdown & (1ull << (PAD_EXTRA_SHIFT + i))) bit = PAD_EXTRA_SHIFT + i;
      if(bit >= 0) cap_button(bit);
    }
    if(g_cap == 3 && !backend_player_claiming()) { /* a controller took the seat (the backend swapped it in) */
      char nm[64], t[96];
      if(backend_player_name(g_cap_act, nm, sizeof nm))
        snprintf(t, sizeof t, "Player %d: %s", g_cap_act + 1, nm);
      else
        snprintf(t, sizeof t, "Player %d", g_cap_act + 1);
      cap_stop();
      toast(t);
    }
    if(g_cap && plat_ns() > g_cap_until) {
      toast(g_cap >= 2 ? "No button pressed: nothing changed" : "No key pressed: nothing changed");
      cap_stop();
    }
    ulk();
    changed();
    *b = 0;
    *lx = *ly = *rx = *ry = 0;
    return;
  }
  if(g_cap_release) {
    if(cur || backend_pad_physical()) {
      *b = 0;
      *lx = *ly = *rx = *ry = 0;
      return;
    }
    g_cap_release = 0;
    down = 0;
  }
  int dir = (cur & (PB(13) | PB(17)))   ? 1
            : (cur & (PB(15) | PB(19))) ? 2
            : (cur & (PB(12) | PB(16))) ? 3
            : (cur & (PB(14) | PB(18))) ? 4
                                        : 0;
  uint64_t now = plat_ns();
  int fire = 0;
  if(dir && dir != rep_dir) {
    fire = dir;
    rep_at = now + 380000000ull;
  } else if(dir && now >= rep_at) {
    fire = dir;
    rep_at = now + 110000000ull;
  }
  rep_dir = dir;
  { /* the right stick scrolls a pick cheat's list (up PB(21), down PB(23)), a name every 60 ms while it is held */
    static uint64_t rs_at;
    int rd = (cur & PB(21)) ? -1 : (cur & PB(23)) ? 1 : 0;
    if(rd && now >= rs_at && g_mode == M_MENU && g_page == OVL_PAGE_CHEATPICK) {
      lk();
      int moved = cheats_found_scrolls() ? cheats_found_scroll(rd) : 0;
      ulk();
      rs_at = now + 60000000ull;
      if(moved) changed();
    }
  }
  if(down || fire) {
    lk();
    g_last_pad = 1;
    if(g_mode == M_KEYS) {
      int strip = g_sugg_n > 0; /* the names above the keys are a row of their own (-1), between the bottom row and the top one */
      if(fire == 1) {
        if(g_kb_row < 0) g_kb_row = KB_BOTTOM, g_kb_col = 0;
        else if(g_kb_row == 0 && strip) g_kb_row = -1, g_kb_col = 0;
        else g_kb_row = (g_kb_row + KB_ROWS_N - 1) % KB_ROWS_N;
      } else if(fire == 2) {
        if(g_kb_row < 0) g_kb_row = 0, g_kb_col = 0;
        else if(g_kb_row == KB_BOTTOM && strip) g_kb_row = -1, g_kb_col = 0;
        else g_kb_row = (g_kb_row + 1) % KB_ROWS_N;
      } else if(g_kb_row < 0) {
        if(strip && fire == 3) g_kb_col = (g_kb_col + g_sugg_n - 1) % g_sugg_n;
        if(strip && fire == 4) g_kb_col = (g_kb_col + 1) % g_sugg_n;
      } else if(fire == 3) {
        if(g_kb_row == KB_BOTTOM) {
          int k = g_kb_col * 4 / KB_COLS;
          k = (k + 3) % 4;
          g_kb_col = (k * KB_COLS + 3) / 4;
        } else
          g_kb_col = (g_kb_col + KB_COLS - 1) % KB_COLS;
      } else if(fire == 4) {
        if(g_kb_row == KB_BOTTOM) {
          int k = g_kb_col * 4 / KB_COLS;
          k = (k + 1) % 4;
          g_kb_col = (k * KB_COLS + 3) / 4;
        } else
          g_kb_col = (g_kb_col + 1) % KB_COLS;
      }
      if(down & PB(0)) kb_press();
      if(down & PB(1)) kb_backspace();
      if(down & PB(2)) g_kb_shift = g_kb_shift ? 0 : 1;
      if(down & PB(3)) kb_insert(' ');
      if(down & PB(6)) {
        if(g_kb_caret > 0) g_kb_caret--;
      }
      if(down & PB(7)) {
        if(g_kb_caret < g_kb_len) g_kb_caret++;
      }
      if(down & PB(10)) g_kb_done = 1;
      if(down & PB(11)) g_kb_done = 2;
    } else {
      int r[ROWS_MAX], n = rows(g_page, r);
      int* s = &g_sel[g_page];
      if(*s >= n) *s = n - 1;
      if(PAGE_YN(g_page)) {
        if(fire == 3)
          *s = 0;
        else if(fire == 4)
          *s = 1;
      } else if(g_page == OVL_PAGE_CONTROLS) {
        if(fire) cnav(fire);
      } else if(fire == 3 || fire == 4)
        row_change(r[*s], fire == 3 ? -1 : 1);
      if(fire == 1 && !PAGE_YN_H(g_page) && g_page != OVL_PAGE_CONTROLS && !pick_scroll(-1)) { *s = (*s + n - 1) % n; sel_skip(-1); }
      if(fire == 2 && !PAGE_YN_H(g_page) && g_page != OVL_PAGE_CONTROLS && !pick_scroll(1)) { *s = (*s + 1) % n; sel_skip(1); }
      if(down & PB(0))
        row_activate(r[*s], cur);
      else if(down & PB(1))
        menu_back(cur);
      else if(down & PB(10))
        menu_close(cur); /* + resumes, as on the console's menus */
      if(g_page == OVL_PAGE_CONTROLS) cscroll_follow();
    }
    g_mouse = 0;
    ulk();
    changed();
  }
  *b = 0;
  *lx = *ly = *rx = *ry = 0;
}

/* the mouse (2026-12-09, main thread): a move highlights what is under the pointer, a left click does what Enter / A would, a click on
   a value's arrows steps it, a right click goes back, the wheel scrolls the Controls page (moves the selection elsewhere). While a
   key or button is awaited, a click cancels */
static int hit_at(float x, float y) {
  if(g_hit_slant) lk_unslant(&x, &y);
  for(int i = g_nhit - 1; i >= 0; i--)
    if(x >= g_hit[i].x0 && x < g_hit[i].x1 && y >= g_hit[i].y0 && y < g_hit[i].y1) return i;
  return -1;
}
void ovl_mouse(int x, int y, int ww, int wh, int button, int down) {
  if(!ovl_ready() || g_mode == M_NONE) return;
  if(button && !down) return;
  float fx = ww > 0 && CW > 0 ? (x + .5f) * CW / ww : x, fy = wh > 0 && CH > 0 ? (y + .5f) * CH / wh : y;
  lk();
  int was_mouse = g_mouse;
  g_mouse = 1;
  g_last_pad = 0;
  int hi = hit_at(fx, fy);
  Hit h = hi >= 0 ? g_hit[hi] : (Hit){0, 0, 0, 0, -1, 0, 0};
  int r[ROWS_MAX], n = g_mode == M_MENU ? rows(g_page, r) : 0, act = 0;
  if(g_mode == M_KEYS) {
    if(h.kind == H_KEY) {
      g_kb_row = h.a;
      g_kb_col = h.b;
    } else if(h.kind == H_SUGG) {
      g_kb_row = -1;
      g_kb_col = h.a;
    } else if(h.kind == H_KBOT) {
      g_kb_row = KB_BOTTOM;
      g_kb_col = (h.a * KB_COLS + 3) / 4;
    }
    if(button == 1 && (h.kind == H_KEY || h.kind == H_KBOT || h.kind == H_SUGG)) kb_press();
    act = 1;
  } else if(g_cap) {
    if(button == 1 || button == 3) {
      cap_stop();
      act = 1;
    }
  } else if(button == 0) {
    if((!lk_id() || g_page == OVL_PAGE_CONTROLS) && (h.kind == H_ROW || h.kind == H_DEC || h.kind == H_INC || h.kind == H_CELL) && h.a < n && !row_is_head(r[h.a])) {
      if(g_sel[g_page] != h.a || (h.kind == H_CELL && g_ccol != h.b)) {
        g_sel[g_page] = h.a;
        if(h.kind == H_CELL) g_ccol = h.b;
        act = 1;
      }
    }
  } else if(button == 1) {
    if(h.kind == H_ROW && h.a < n && row_is_head(r[h.a])) {
    } else if(h.kind == H_ROW && h.a < n) {
      int was = g_sel[g_page];
      g_sel[g_page] = h.a;
      if(h.b == 1 && was != h.a) { /* a look's row with a value: the first click only chooses it */
      } else
        row_activate(r[h.a], 0);
    } else if((h.kind == H_DEC || h.kind == H_INC) && h.a < n) {
      g_sel[g_page] = h.a;
      row_change(r[h.a], h.kind == H_DEC ? -1 : 1);
    } else if(h.kind == H_CELL && h.a < n) {
      g_sel[g_page] = h.a;
      g_ccol = h.b;
      cap_start(r[h.a] - R_CBIND, h.b);
    } else if(h.kind == H_UP || h.kind == H_DOWN) {
      g_cscroll += h.kind == H_UP ? -3 : 3;
      cscroll_clamp();
    }
    act = 1;
  } else if(button == 3) {
    menu_back(0);
    act = 1;
  } else if(button == 4 || button == 5) {
    if(g_page == OVL_PAGE_CONTROLS) {
      g_cscroll += button == 4 ? -1 : 1;
      cscroll_clamp();
    } else if(g_page == OVL_PAGE_CHEATPICK && cheats_found_scrolls()) { /* the wheel scrolls the list, three names a notch */
      cheats_found_scroll(button == 4 ? -3 : 3);
    } else if(n && !PAGE_YN_H(g_page)) {
      int* s = &g_sel[g_page];
      *s = button == 4 ? (*s > 0 ? *s - 1 : 0) : (*s < n - 1 ? *s + 1 : n - 1);
      if(lk_id()) sel_skip(button == 4 && *s ? -1 : 1);
    }
    act = 1;
  }
  ulk();
  if(act || !was_mouse) changed();
}

/* b39: the game's controller applet asks for at least mn players and fewer are here (a Joy-Con pair is one player): as the console's
   applet screen stays up until enough controllers are in, the Players page opens with "The game asks for N players" and the Joy-Cons
   row chosen, and the game's thread waits here until the player closes the menu (any way). 1: it was shown, 0: no overlay or something
   else is open (the caller answers at once). mn 0: enough players, but the mode takes Joy-Cons in pairs and they are held one each */
int ovl_players_prompt(int mn) {
  if(!ovl_ready()) return 0;
  lk();
  int idle = g_mode == M_NONE;
  ulk();
  if(!idle) return 0;
  ovl_menu(OVL_PAGE_PLAYERS);
  lk();
  if(g_mode != M_MENU) {
    ulk();
    return 0;
  }
  g_why = WHY_ASK;
  g_ask_min = mn;
  {
    int r[ROWS_MAX], n = rows(OVL_PAGE_PLAYERS, r);
    for(int i = 0; i < n; i++)
      if(r[i] == R_JOYC) g_sel[OVL_PAGE_PLAYERS] = i;
  }
  ulk();
  changed();
  if(mn) LOG("overlay: the game asks for %d players: the Players page waits for the player\n", mn);
  else LOG("overlay: the game takes Joy-Cons in pairs only: the Players page waits for the player to combine them\n");
  while(g_mode == M_MENU && !g_quit) plat_sleep_ns(10000000);
  return 1;
}
/* the game's thread: the keyboard, until OK or cancel */
int ovl_text_input(const uint16_t* def, uint16_t* out, int max) {
  if(!ovl_ready() || max < 1) return -2;
  lk();
  if(g_mode != M_NONE) {
    ulk();
    return -2;
  }
  if(max > 500) max = 500;
  g_kb_max = max;
  g_kb_len = 0;
  for(int i = 0; def && def[i] && g_kb_len < max; i++) g_kb_text[g_kb_len++] = def[i];
  g_kb_caret = g_kb_len;
  g_kb_shift = 0;
  g_kb_row = 1;
  g_kb_col = 0;
  g_kb_done = 0;
  g_mode = M_KEYS;
  g_open_ns = plat_ns();
  ulk();
  changed();
  backend_overlay_opened();
  LOG("overlay: keyboard open (up to %d characters)\n", max);
  while(!g_kb_done && !g_quit) plat_sleep_ns(5000000);
  lk();
  int ok = g_kb_done == 1, n = 0;
  if(ok)
    for(int i = 0; i < g_kb_len && n < max; i++)
      if(g_kb_text[i] < 0x10000) out[n++] = (uint16_t)g_kb_text[i];
  out[n] = 0;
  g_ft_reset = 1;
  g_mode = M_NONE;
  g_suppress = ~0ull; /* whatever is held (the OK press) stays out of the game until let go */
  suppress_seats();
  ulk();
  changed();
  LOG("overlay: keyboard %s (%d characters)\n", ok ? "OK" : "cancelled: the default text", n);
  return ok && n > 0 ? n : -1;
}

void swr_ovl_hold(void) {
  if(!game_held()) return;
  while(game_held() && !g_quit) plat_sleep_ns(4000000);
}

/* ------------------------------------------------------------------ drawing: the canvas */
static uint32_t* C;
static int CW, CH; /* canvas, premultiplied RGBA8 */
static float S = 1; /* UI scale: 1 at 1080 lines */
typedef struct {
  int x0, y0, x1, y1;
} rect;
static rect g_drawn, g_dirty; /* what the last drawing covered; the part to upload */
static void r_add(rect* a, int x0, int y0, int x1, int y1) {
  if(x0 < 0) x0 = 0;
  if(y0 < 0) y0 = 0;
  if(x1 > CW) x1 = CW;
  if(y1 > CH) y1 = CH;
  if(x1 <= x0 || y1 <= y0) return;
  if(a->x1 <= a->x0) {
    a->x0 = x0;
    a->y0 = y0;
    a->x1 = x1;
    a->y1 = y1;
    return;
  }
  if(x0 < a->x0) a->x0 = x0;
  if(y0 < a->y0) a->y0 = y0;
  if(x1 > a->x1) a->x1 = x1;
  if(y1 > a->y1) a->y1 = y1;
}

/* colours: 0xAARRGGBB, straight alpha */
static inline void blend(uint32_t* p, uint32_t c, float cov) {
  float a = (float)(c >> 24) / 255.f * cov;
  if(a <= 0.f) return;
  float r = (float)((c >> 16) & 255) * a, g = (float)((c >> 8) & 255) * a, bl = (float)(c & 255) * a, k = 1.f - a;
  uint32_t d = *p;
  float dr = (float)(d & 255), dg = (float)((d >> 8) & 255), db = (float)((d >> 16) & 255), da = (float)(d >> 24);
  int nr = (int)(r + dr * k + .5f), ng = (int)(g + dg * k + .5f), nb = (int)(bl + db * k + .5f),
      na = (int)(a * 255.f + da * k + .5f);
  *p = (uint32_t)(nr > 255 ? 255 : nr) | (uint32_t)(ng > 255 ? 255 : ng) << 8 | (uint32_t)(nb > 255 ? 255 : nb) << 16 |
       (uint32_t)(na > 255 ? 255 : na) << 24;
}
/* full coverage, integer: c premultiplied (R low byte), a its alpha */
static inline void blend_pm(uint32_t* p, uint32_t pm, unsigned a) {
  if(a >= 255) {
    *p = pm;
    return;
  }
  uint32_t d = *p, k = 255 - a;
  uint32_t rb = ((d & 0x00ff00ffu) * k + 0x00800080u), ag = (((d >> 8) & 0x00ff00ffu) * k + 0x00800080u);
  rb = ((rb + ((rb >> 8) & 0x00ff00ffu)) >> 8) & 0x00ff00ffu;
  ag = ((ag + ((ag >> 8) & 0x00ff00ffu)) >> 8) & 0x00ff00ffu;
  *p = pm + (rb | ag << 8);
}
static inline uint32_t premul(uint32_t c) {
  unsigned a = c >> 24, r = (c >> 16) & 255, g = (c >> 8) & 255, b = c & 255;
  return (r * a + 127) / 255 | ((g * a + 127) / 255) << 8 | ((b * a + 127) / 255) << 16 | a << 24;
}
static uint32_t alpha_mul(uint32_t c, float k) {
  int a = (int)((c >> 24) * k + .5f);
  return (c & 0xffffff) | (uint32_t)(a > 255 ? 255 : a) << 24;
}

/* Light Mode (2026-12-16): Game Shelf's Options > Appearance, passed as SWR_APPEARANCE=light by the shelf. The same rule
   as the shelf's Theme.qml c(): every colour's lightness turned over (black <-> white), a red or pink turned blue, alpha kept;
   applied where colours reach the canvas (rrect, text, tri), so the colours below stay written as Dark Mode's. Shadows
   (shadow()) stay dark. Dark Mode (the default, anything but "light") passes every colour through untouched. */
static int th_is_light(void) {
  static int v = -1;
  if(v < 0) {
    const char* e = getenv("SWR_APPEARANCE");
    v = e && !strcmp(e, "light");
  }
  return v;
}
static uint32_t th_light(uint32_t c) {
  float r = (float)((c >> 16) & 255) / 255.f, g = (float)((c >> 8) & 255) / 255.f, b = (float)(c & 255) / 255.f;
  float mx = fmaxf(r, fmaxf(g, b)), mn = fminf(r, fminf(g, b)), l = (mx + mn) / 2, d = mx - mn, h = 0, s = 0;
  if(d > 1e-6f) {
    s = l > .5f ? d / (2 - mx - mn) : d / (mx + mn);
    h = mx == r ? (g - b) / d + (g < b ? 6 : 0) : mx == g ? (b - r) / d + 2 : (r - g) / d + 4;
    h *= 60;
    if(s >= .2f && (h <= 22 || h >= 330)) h = 214;   /* red and pink -> blue */
  }
  l = 1 - l;
  float q = l < .5f ? l * (1 + s) : l + s - l * s, pp = 2 * l - q, rgb[3];
  for(int i = 0; i < 3; i++) {
    float t = h / 360.f + (1 - i) / 3.f;   /* r: +1/3, g: 0, b: -1/3 */
    if(t < 0) t += 1;
    if(t > 1) t -= 1;
    rgb[i] = t < 1 / 6.f ? pp + (q - pp) * 6 * t : t < .5f ? q : t < 2 / 3.f ? pp + (q - pp) * (2 / 3.f - t) * 6 : pp;
  }
  if(d <= 1e-6f) rgb[0] = rgb[1] = rgb[2] = l;
  return (c & 0xff000000u) | (uint32_t)(rgb[0] * 255 + .5f) << 16 | (uint32_t)(rgb[1] * 255 + .5f) << 8 | (uint32_t)(rgb[2] * 255 + .5f);
}
static int g_lk_style; /* 1: a tool page (bindings, live test, keyboard, a note) in the look's colours and font; 2: the look's own drawing, colours as given */
static uint32_t lk_tint(uint32_t c);
static inline uint32_t th(uint32_t c) {
  if(g_lk_style) return g_lk_style == 2 ? c : lk_tint(c);
  return th_is_light() ? th_light(c) : c;
}

/* a filled rounded rectangle, anti-aliased corners; coordinates in pixels */
static void rrect(float fx, float fy, float fw, float fh, float rad, uint32_t c) {
  c = th(c);
  int x0 = (int)floorf(fx), y0 = (int)floorf(fy), x1 = (int)ceilf(fx + fw), y1 = (int)ceilf(fy + fh);
  if(rad > fw / 2) rad = fw / 2;
  if(rad > fh / 2) rad = fh / 2;
  r_add(&g_drawn, x0, y0, x1, y1);
  for(int y = y0 < 0 ? 0 : y0; y < y1 && y < CH; y++) {
    float py = y + .5f;
    float vy = py < fy + rad ? fy + rad - py : py > fy + fh - rad ? py - (fy + fh - rad) : 0;
    float ey = fminf(py - fy + .5f, fy + fh - py + .5f);
    if(ey > 1) ey = 1;
    if(ey <= 0) continue;
    uint32_t* row = C + (size_t)y * CW;
    /* the row's inside (full coverage): one integer blend a pixel */
    int ia = (int)ceilf(fx + (vy > 0 ? rad : 0) + .5f), ib = (int)floorf(fx + fw - (vy > 0 ? rad : 0) - .5f);
    if(ey >= 1 && ib > ia) {
      if(ia < 0) ia = 0;
      if(ib > CW) ib = CW;
      uint32_t pm = premul(c);
      unsigned a = c >> 24;
      for(int x = ia; x < ib; x++) blend_pm(row + x, pm, a);
    } else
      ia = ib = 0;
    for(int x = x0 < 0 ? 0 : x0; x < x1 && x < CW; x++) {
      if(x == ia && ib > ia) {
        x = ib - 1;
        continue;
      }
      float px = x + .5f, cov = ey;
      float ex = fminf(px - fx + .5f, fx + fw - px + .5f);
      if(ex > 1) ex = 1;
      if(ex <= 0) continue;
      cov *= ex;
      if(vy > 0) {
        float vx = px < fx + rad ? fx + rad - px : px > fx + fw - rad ? px - (fx + fw - rad) : 0;
        if(vx > 0) {
          float d = sqrtf(vx * vx + vy * vy);
          float k = rad - d + .5f;
          if(k <= 0) continue;
          if(k < 1) cov = fminf(cov, k);
        }
      }
      blend(row + x, c, cov);
    }
  }
}
static void rrect_line(float x, float y, float w, float h, float rad, float t, uint32_t line, uint32_t fill) {
  rrect(x, y, w, h, rad, line);
  rrect(x + t, y + t, w - 2 * t, h - 2 * t, rad - t > 0 ? rad - t : 0, fill);
}
/* a small battery: an outline with its cap on the right, filled as far as it is charged (green on a charger, red when low, amber at a
   quarter or less) */
static void battery_glyph(float x, float y, float w, float h, int pct, int charging, int low) {
  float t = fmaxf(1, h / 8), cap = fmaxf(2, w / 10), bw = w - cap;
  uint32_t line = low ? 0xffff2a37u : 0xff8a8a92u, fill = charging ? 0xff3ccf7au : low ? 0xffff2a37u : pct <= 25 ? 0xfff5b041u : 0xffc8c8ccu;
  rrect_line(x, y, bw, h, h / 4, t, line, 0xff1b1b1eu);
  rrect(x + bw, y + h * 0.3f, cap, h * 0.4f, cap / 2, line);
  float in = bw - 4 * t, fw = in * (pct < 0 ? 0 : pct > 100 ? 100 : pct) / 100.0f;
  if(fw < 2 * t && pct > 0) fw = 2 * t;
  if(fw > 0) rrect(x + 2 * t, y + 2 * t, fw, h - 4 * t, t, fill);
}
/* a soft shadow: rounded rectangles growing outwards, each faint */
static void shadow(float x, float y, float w, float h, float rad, float spread, float dy, float strength) {
  float sy = y + dy, cx = x + w / 2, cy = sy + h / 2, hx = w / 2 - rad, hy = h / 2 - rad;
  int X0 = (int)floorf(x - spread), X1 = (int)ceilf(x + w + spread), Y0 = (int)floorf(sy - spread),
      Y1 = (int)ceilf(sy + h + spread);
  int cx0 = (int)ceilf(x + rad), cx1 = (int)floorf(x + w - rad), cy0 = (int)ceilf(y + rad),
      cy1 = (int)floorf(y + h - rad); /* the card covers this */
  r_add(&g_drawn, X0, Y0, X1, Y1);
  for(int yy = Y0 < 0 ? 0 : Y0; yy < Y1 && yy < CH; yy++) {
    uint32_t* row = C + (size_t)yy * CW;
    float qy = fabsf(yy + .5f - cy) - hy;
    for(int xx = X0 < 0 ? 0 : X0; xx < X1 && xx < CW; xx++) {
      if(yy >= cy0 && yy < cy1 && xx >= cx0 && xx < cx1) {
        xx = cx1 - 1;
        continue;
      }
      float qx = fabsf(xx + .5f - cx) - hx, ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
      float d = sqrtf(ox * ox + oy * oy) + fminf(fmaxf(qx, qy), 0) - rad;
      if(d >= spread) continue;
      float k = d <= 0 ? 1 : 1 - d / spread;
      k = k * k * strength;
      unsigned a = (unsigned)(k * 255 + .5f);
      if(a) blend_pm(row + xx, (uint32_t)a << 24, a);
    }
  }
}

/* ------------------------------------------------------------------ text */
enum { F_MED, F_BOLD, F_BARLOW, F_BARLOW_X, F_LEXEND, F_LEXEND_B, F_GEIST, F_GEIST_B, F_N };
static stbtt_fontinfo g_font[F_N];
static int g_font_ok;
typedef struct {
  uint32_t key;
  int size;
  int w, h, xo, yo;
  float adv;
  unsigned char* bmp;
} glyph;
enum { GC_N = 4096 };
static glyph g_gc[GC_N];
static int g_gc_used;
static void fonts_init(void) {
  if(g_font_ok) return;
  g_font_ok = stbtt_InitFont(&g_font[F_MED], g_ovl_font_medium, 0) && stbtt_InitFont(&g_font[F_BOLD], g_ovl_font_bold, 0) ? 1 : -1;
  if(g_font_ok < 0) LOG("overlay: the fonts did not load: no text\n");
  static const unsigned char* const LOOK[] = {g_lkf_barlow, g_lkf_barlow_x, g_lkf_lexend, g_lkf_lexend_b, g_lkf_geist, g_lkf_geist_b};
  for(int i = F_BARLOW; i < F_N; i++)
    if(lk_id() && !stbtt_InitFont(&g_font[i], LOOK[i - F_BARLOW], 0)) g_font[i] = g_font[i & 1];
}
/* the font (and size) a tool page's text gets in a look */
static int lk_font(int f, int* size) {
  static const int F0[6] = {F_MED, F_BARLOW, F_LEXEND, F_GEIST, F_LEXEND, F_GEIST};
  static const float K[6] = {1, 1.13f, .92f, 1, .92f, 1};
  if(g_lk_style != 1 || f > F_BOLD) return f;
  *size = (int)(*size * K[lk_id()] + .5f);
  return F0[lk_id()] + f;
}
static glyph* glyph_of(int f, int size, uint32_t cp) {
  f = lk_font(f, &size);
  uint32_t key = cp << 4 | (uint32_t)f;
  uint32_t h = (key * 2654435761u ^ (uint32_t)size * 40503u) & (GC_N - 1);
  for(int i = 0; i < GC_N; i++) {
    glyph* g = &g_gc[(h + i) & (GC_N - 1)];
    if(g->size == size && g->key == key) return g;
    if(!g->size) {
      if(g_gc_used > GC_N * 3 / 4) { /* full: start over */
        for(int k = 0; k < GC_N; k++) {
          free(g_gc[k].bmp);
        }
        memset(g_gc, 0, sizeof g_gc);
        g_gc_used = 0;
        g_lk_style |= 4; /* (the font is worked out already) */
        glyph* again = glyph_of(f, size, cp);
        g_lk_style &= 3;
        return again;
      }
      stbtt_fontinfo* fi = &g_font[f];
      float sc = stbtt_ScaleForMappingEmToPixels(fi, (float)size);
      int gi = stbtt_FindGlyphIndex(fi, (int)cp);
      if(!gi && f > F_BOLD && cp != ' ' && (gi = stbtt_FindGlyphIndex(&g_font[f & 1], (int)cp))) { /* what a look's font lacks */
        fi = &g_font[f & 1];
        sc = stbtt_ScaleForMappingEmToPixels(fi, (float)size);
      }
      if(!gi && cp != ' ') gi = stbtt_FindGlyphIndex(fi, '?');
      int adv, lsb;
      stbtt_GetGlyphHMetrics(fi, gi, &adv, &lsb);
      g->key = key;
      g->size = size;
      g->adv = adv * sc;
      g->bmp = stbtt_GetGlyphBitmap(fi, sc, sc, gi, &g->w, &g->h, &g->xo, &g->yo);
      g_gc_used++;
      return g;
    }
  }
  return NULL;
}
static uint32_t utf8_next(const char** s) {
  const unsigned char* p = (const unsigned char*)*s;
  uint32_t c = *p++;
  if(c >= 0xF0 && p[0] && p[1] && p[2]) {
    c = (c & 7) << 18 | (p[0] & 63u) << 12 | (p[1] & 63u) << 6 | (p[2] & 63u);
    p += 3;
  } else if(c >= 0xE0 && p[0] && p[1]) {
    c = (c & 15) << 12 | (p[0] & 63u) << 6 | (p[1] & 63u);
    p += 2;
  } else if(c >= 0xC0 && p[0]) {
    c = (c & 31) << 6 | (p[0] & 63u);
    p += 1;
  }
  *s = (const char*)p;
  return c;
}
static float text_w(int f, float size, const char* s) {
  if(g_font_ok <= 0) return 0;
  int sz = (int)(size + .5f);
  float w = 0;
  while(*s) {
    glyph* g = glyph_of(f, sz, utf8_next(&s));
    if(g) w += g->adv;
  }
  return w;
}
/* text at a baseline; returns its width */
static float text(int f, float size, float x, float y, uint32_t c, const char* s) {
  if(g_font_ok <= 0) return 0;
  c = th(c);
  int sz = (int)(size + .5f);
  float x0 = x;
  while(*s) {
    glyph* g = glyph_of(f, sz, utf8_next(&s));
    if(!g) continue;
    int gx = (int)floorf(x + .5f) + g->xo, gy = (int)floorf(y + .5f) + g->yo;
    r_add(&g_drawn, gx, gy, gx + g->w, gy + g->h);
    for(int j = 0; j < g->h; j++) {
      int yy = gy + j;
      if(yy < 0 || yy >= CH) continue;
      for(int i = 0; i < g->w; i++) {
        int xx = gx + i;
        if(xx < 0 || xx >= CW) continue;
        unsigned char a = g->bmp[j * g->w + i];
        if(a) blend(C + (size_t)yy * CW + xx, c, a / 255.f);
      }
    }
    x += g->adv;
  }
  return x - x0;
}
static float text_c(int f, float size, float cx, float y, uint32_t c, const char* s) {
  float w = text_w(f, size, s);
  text(f, size, cx - w / 2, y, c, s);
  return w;
}
static float text_r(int f, float size, float rx, float y, uint32_t c, const char* s) {
  float w = text_w(f, size, s);
  text(f, size, rx - w, y, c, s);
  return w;
}

/* ------------------------------------------------------------------ pieces of the look (Game Shelf's colours) */
#define RED 0xffdc1f26u
#define RED_HI 0xffff2a37u
#define INK 0xffececeeu
#define INK2 0xffc8c8ccu
#define MUTED 0xff8a8a92u
#define CARD 0xf2141416u
#define LINE 0xff2a2a2eu
#define ROW_SEL 0xff26262au
#define GREEN 0xff3ccf7au
#define AMBER 0xfff5b041u
#define PINK 0xffff4d58u

/* a small filled triangle pointing left (dir -1) or right (+1): the font has no arrows */
static void tri(float cx, float cy, float sz, int dir, uint32_t c) {
  c = th(c);
  for(int y = (int)floorf(cy - sz); y <= (int)ceilf(cy + sz); y++) {
    float dy = fabsf(y + .5f - cy);
    if(dy > sz) continue;
    float len = (sz - dy) * 1.1f;
    float x0 = dir < 0 ? cx + sz * .55f - len : cx - sz * .55f, x1 = x0 + len;
    for(int x = (int)floorf(x0); x <= (int)ceilf(x1); x++) {
      if(x < 0 || x >= CW || y < 0 || y >= CH) continue;
      float cov = fminf(1, fminf(x + 1 - x0, x1 - x));
      if(cov > 0) blend(C + (size_t)y * CW + x, c, cov);
    }
    r_add(&g_drawn, (int)floorf(x0), y, (int)ceilf(x1) + 1, y + 1);
  }
}
/* a key cap or a pad button with its label: "A" in a circle for a pad, the key's name in a rounded box for a keyboard */
static float hint(float x, float y, const char* cap, int round, const char* what) {
  int arrows = !strcmp(cap, "<>");
  int pill = !g_lk_style; /* Classic: every cap a pill, as on the home screen */
  float sz = 15 * S, h = 26 * S, w = arrows ? 40 * S : round ? h : text_w(F_BOLD, sz, cap) + (pill ? 20 : 16) * S;
  if(w < h) w = h;
  rrect(x, y - h + 6 * S, w, h, round || pill ? h / 2 : 6 * S, pill ? 0xff303036u : 0xff3a3a40u);
  if(arrows) {
    tri(x + w / 2 - 8 * S, y - h / 2 + 6 * S, 5 * S, -1, INK);
    tri(x + w / 2 + 8 * S, y - h / 2 + 6 * S, 5 * S, 1, INK);
  } else
    text_c(F_BOLD, sz, x + w / 2, y - 2 * S, INK, cap);
  float tw = text(F_MED, 15 * S, x + w + 8 * S, y, MUTED, what);
  return w + 8 * S + tw + 26 * S;
}
static void hit(float x0, float y0, float x1, float y1, int kind, int a, int b) {
  if(g_nhit_new < HIT_MAX) g_hit_new[g_nhit_new++] = (Hit){x0, y0, x1, y1, kind, a, b};
}
/* the light of a lit line falling onto what is below it: strongest under the line's middle, gone at its ends and after h */
static void lit_fall(float x, float y, float w, float h, uint32_t c, float strength) {
  c = th(c);
  int x0 = (int)floorf(x), x1 = (int)ceilf(x + w), y0 = (int)floorf(y), y1 = (int)ceilf(y + h);
  r_add(&g_drawn, x0, y0, x1, y1);
  for(int yy = y0 < 0 ? 0 : y0; yy < y1 && yy < CH; yy++) {
    float v = 1 - (yy + .5f - y) / h;
    if(v <= 0) continue;
    v = v * v * strength;
    uint32_t* row = C + (size_t)yy * CW;
    for(int xx = x0 < 0 ? 0 : x0; xx < x1 && xx < CW; xx++) {
      float t = (xx + .5f - x) / w, k = fminf(t, 1 - t) / .3f;
      if(k <= 0) continue;
      if(k > 1) k = 1;
      blend(row + xx, c, v * k * k);
    }
  }
}
/* text with room between its letters (small capitals: a heading) */
static float text_sp(int f, float size, float x, float y, uint32_t c, const char* s, float sp) {
  float x0 = x;
  while(*s) {
    const char* a = s;
    utf8_next(&s);
    char one[8];
    size_t L = (size_t)(s - a) < sizeof one - 1 ? (size_t)(s - a) : sizeof one - 1;
    memcpy(one, a, L);
    one[L] = 0;
    x += text(f, size, x, y, c, one) + sp;
  }
  return x - x0 - sp;
}
/* how far along a number row is (volume, sensitivity, a dead zone...), -1 for any other row: the same figures as lk_scale's */
static float row_level(int r) {
  PadTune t;
  int k = r == R_TDZR || r == R_TSR;
  float v = -1;
  if(r == R_VOL) v = g_volume / 100.f;
  else if(r == R_MSENS) v = (backend_mouse_sens_get() - 10) / 490.f;
  else if((r == R_TDZL || r == R_TDZR || r == R_TSL || r == R_TSR || r == R_TRUM || r == R_TGY) && tune_cur(&t))
    v = r == R_TDZL || r == R_TDZR ? t.dz[k] / 50.f : r == R_TSL || r == R_TSR ? (t.sens[k] - 50) / 150.f : r == R_TRUM ? t.rumble / 100.f : (t.gyro - 25) / 275.f;
  return v < 0 ? -1 : v > 1 ? 1 : v;
}
static float g_card_y0, g_card_y1; /* the last card drawn: a toast goes below it (or above), not over it */
static void card(float x, float y, float w, float h) {
  hit(x, y, x + w, y + h, H_CARD, 0, 0);
  g_card_y0 = y;
  g_card_y1 = y + h;
  if(g_lk_style) { /* a look's plainer card */
    float rad = lk_id() == LK_LAYERS ? 0 : 28 * S;
    if(lk_id() == LK_DIAL) shadow(x, y, w, h, rad, 26 * S, 14 * S, 0.55f);
    rrect_line(x, y, w, h, rad, fmaxf(1, S), LINE, CARD);
    if(lk_id() == LK_LAYERS) rrect(x, y + h - 6 * S, w, 6 * S, 0, RED);
    return;
  }
  shadow(x, y, w, h, 18 * S, 26 * S, 14 * S, 0.55f);
  rrect_line(x, y, w, h, 18 * S, 1, LINE, CARD);
  /* the thin red line along the top, brightest in the middle (Game Shelf's panels) */
  float lx = x + 18 * S, lw = w - 36 * S;
  lit_fall(lx, y + 1 + 3 * S, lw, 56 * S, RED, .16f);
  for(int i = 0; i < 48; i++) {
    float t = (i + .5f) / 48, k = fminf(1, fminf(t, 1 - t) / .2f);
    rrect(lx + lw * i / 48, y + 1, lw / 48 + 1, 3 * S, 0, alpha_mul(RED, k));
  }
}
static void fmt_time(char* b, int n, uint64_t ns) {
  uint64_t s = ns / 1000000000ull;
  if(s >= 3600)
    snprintf(b, n, "%d:%02d:%02d", (int)(s / 3600), (int)(s / 60 % 60), (int)(s % 60));
  else
    snprintf(b, n, "%d:%02d", (int)(s / 60), (int)(s % 60));
}

/* ------------------------------------------------------------------ the FPS counter */
/* b27 the Full view's CPU and GPU: load (%) and temperature (C), -1 = not known. Sampled twice a second on a thread of its own, only
   while the Full view is on, so no file or driver read lands on a frame. CPU: /proc/stat (all cores) and the k10temp / coretemp /
   zenpower sensor. GPU: the game's chip (run-game's SWR_GPU_ID, vendor:device): NVIDIA through NVML (libnvidia-ml, loaded only then:
   asking it about a sleeping NVIDIA chip would wake it), AMD through amdgpu's sysfs; any other: not shown */
static volatile int g_cpu_pc = -1, g_cpu_c = -1, g_gpu_pc = -1, g_gpu_c = -1;
#if defined(__linux__) && !defined(OVL_TEST)
#include <dirent.h>
#include <dlfcn.h>
#include <pthread.h>
#include <unistd.h>
static int read_int(const char* path, long long* v) {
  FILE* f = fopen(path, "r");
  if(!f) return 0;
  int ok = fscanf(f, "%lli", v) == 1;
  fclose(f);
  return ok;
}
static void hwmon_find(const char* const* names, char* out, size_t n) { /* the first hwmon whose name is one of names: its temp1_input */
  DIR* d = opendir("/sys/class/hwmon");
  struct dirent* e;
  out[0] = 0;
  while(d && (e = readdir(d)) && !out[0]) {
    if(e->d_name[0] == '.') continue;
    char p[300], nm[64] = "";
    snprintf(p, sizeof p, "/sys/class/hwmon/%s/name", e->d_name);
    FILE* f = fopen(p, "r");
    if(!f) continue;
    if(fgets(nm, sizeof nm, f)) nm[strcspn(nm, "\n")] = 0;
    fclose(f);
    for(int i = 0; names[i]; i++)
      if(!strcmp(nm, names[i])) snprintf(out, n, "/sys/class/hwmon/%s/temp1_input", e->d_name);
  }
  if(d) closedir(d);
}
static void amd_find(unsigned dev, char* busy, char* temp, size_t n) { /* the amdgpu card with this device id */
  busy[0] = temp[0] = 0;
  for(int c = 0; c < 16 && !busy[0]; c++) {
    char p[300];
    long long v = 0, dv = 0;
    snprintf(p, sizeof p, "/sys/class/drm/card%d/device/vendor", c);
    if(!read_int(p, &v) || v != 0x1002) continue;
    snprintf(p, sizeof p, "/sys/class/drm/card%d/device/device", c);
    if(dev && (!read_int(p, &dv) || (unsigned)dv != dev)) continue;
    snprintf(busy, n, "/sys/class/drm/card%d/device/gpu_busy_percent", c);
    snprintf(p, sizeof p, "/sys/class/drm/card%d/device/hwmon", c);
    DIR* d = opendir(p);
    struct dirent* e;
    while(d && (e = readdir(d)))
      if(!strncmp(e->d_name, "hwmon", 5)) {
        snprintf(temp, n, "%s/%s/temp1_input", p, e->d_name);
        break;
      }
    if(d) closedir(d);
  }
}
typedef struct {
  unsigned int gpu, memory;
} NvmlUtil;
static void* perf_thread(void* arg) {
  (void)arg;
  static const char* const CPU_SENSORS[] = {"k10temp", "zenpower", "coretemp", NULL};
  char cpu_temp[300], amd_busy[300], amd_temp[300];
  hwmon_find(CPU_SENSORS, cpu_temp, sizeof cpu_temp);
  unsigned vendor = 0, device = 0;
  const char* id = getenv("SWR_GPU_ID");
  if(id) sscanf(id, "%x:%x", &vendor, &device);
  amd_busy[0] = amd_temp[0] = 0;
  if(vendor == 0x1002) amd_find(device, amd_busy, amd_temp, sizeof amd_busy);
  void* nv = NULL;
  void* nvdev = NULL;
  int (*nvUtil)(void*, NvmlUtil*) = NULL;
  int (*nvTemp)(void*, int, unsigned*) = NULL;
  if(vendor == 0x10de && (nv = dlopen("libnvidia-ml.so.1", RTLD_NOW | RTLD_LOCAL))) {
    int (*init)(void) = (int (*)(void))dlsym(nv, "nvmlInit_v2");
    int (*byIndex)(unsigned, void**) = (int (*)(unsigned, void**))dlsym(nv, "nvmlDeviceGetHandleByIndex_v2");
    nvUtil = (int (*)(void*, NvmlUtil*))dlsym(nv, "nvmlDeviceGetUtilizationRates");
    nvTemp = (int (*)(void*, int, unsigned*))dlsym(nv, "nvmlDeviceGetTemperature");
    if(!init || !byIndex || init() != 0 || byIndex(0, &nvdev) != 0) nvdev = NULL;
  }
  LOG("overlay: performance view: CPU sensor %s, GPU %04x:%04x via %s\n", cpu_temp[0] ? cpu_temp : "none", vendor, device,
      nvdev ? "NVML" : amd_busy[0] ? amd_busy : "nothing");
  long long prev_busy = -1, prev_all = 0;
  for(;;) {
    if(g_fps_mode != 4) {
      sleep(1);
      prev_busy = -1;
      continue;
    }
    FILE* f = fopen("/proc/stat", "r");
    long long u = 0, ni = 0, sy = 0, id_ = 0, io = 0, irq = 0, sirq = 0, st = 0;
    if(f) {
      if(fscanf(f, "cpu %lli %lli %lli %lli %lli %lli %lli %lli", &u, &ni, &sy, &id_, &io, &irq, &sirq, &st) == 8) {
        long long all = u + ni + sy + id_ + io + irq + sirq + st, busy = all - id_ - io;
        if(prev_busy >= 0 && all > prev_all) g_cpu_pc = (int)(100 * (busy - prev_busy) / (all - prev_all));
        prev_busy = busy;
        prev_all = all;
      }
      fclose(f);
    }
    long long v;
    g_cpu_c = cpu_temp[0] && read_int(cpu_temp, &v) ? (int)(v / 1000) : -1;
    if(nvdev) {
      NvmlUtil ut;
      unsigned t;
      g_gpu_pc = nvUtil && nvUtil(nvdev, &ut) == 0 ? (int)ut.gpu : -1;
      g_gpu_c = nvTemp && nvTemp(nvdev, 0, &t) == 0 ? (int)t : -1;
    } else if(amd_busy[0]) {
      g_gpu_pc = read_int(amd_busy, &v) ? (int)v : -1;
      g_gpu_c = amd_temp[0] && read_int(amd_temp, &v) ? (int)(v / 1000) : -1;
    }
    usleep(500000);
  }
  return NULL;
}
static void perf_start(void) {
  static int started;
  if(started) return;
  started = 1;
  pthread_t t;
  if(!pthread_create(&t, NULL, perf_thread, NULL)) pthread_detach(t);
}
#else
static void perf_start(void) {
#if defined(OVL_TEST) /* the offline screens: made-up readings, to see the layout */
  g_cpu_pc = 34, g_cpu_c = 71, g_gpu_pc = 62, g_gpu_c = 58;
#endif
}
#endif

static void draw_fps(int mode) {
  if(mode == 3) { /* minimal: the number alone, coloured by how fast */
    char a[16];
    snprintf(a, sizeof a, "%.0f", g_fps_shown);
    uint32_t col = g_fps_shown >= 55 ? GREEN : g_fps_shown >= 30 ? AMBER : PINK;
    float sz = 22 * S, aw = text_w(F_BOLD, sz, a), lw = text_w(F_BOLD, 10 * S, "FPS"), x = 18 * S, y = 18 * S, h = 34 * S,
          w = 12 * S + aw + 5 * S + lw + 12 * S;
    rrect(x, y, w, h, h / 2, 0xa0101012u);
    text(F_BOLD, sz, x + 12 * S, y + 25 * S, col, a);
    text(F_BOLD, 10 * S, x + 12 * S + aw + 5 * S, y + 24 * S, MUTED, "FPS");
    return;
  }
  float x = 18 * S, y = 18 * S, h = mode == 4 ? 140 * S : mode == 2 ? 92 * S : 54 * S, w = mode >= 2 ? 300 * S : 0;
  char a[32], b[48], c[48];
  snprintf(a, sizeof a, "%.0f", g_fps_shown);
  snprintf(b, sizeof b, "%.1f ms", g_ms_shown);
  snprintf(c, sizeof c, "1%% low %.0f", g_low_shown);
  float aw = text_w(F_BOLD, 30 * S, a), bw = text_w(F_MED, 13 * S, b), cw = text_w(F_MED, 13 * S, c);
  float tw = 16 * S + aw + 8 * S + text_w(F_BOLD, 13 * S, "FPS") + 16 * S + fmaxf(bw, cw) + 16 * S;
  if(w < tw) w = tw;
  uint32_t col = g_fps_shown >= 55 ? GREEN : g_fps_shown >= 30 ? AMBER : PINK;
  rrect(x, y, w, h, 12 * S, 0xc8101012u);
  rrect(x + 1, y + 1, 4 * S, 54 * S - 2, 2 * S, col);
  float bx = x + 16 * S, by = y + 38 * S;
  text(F_BOLD, 30 * S, bx, by, INK, a);
  text(F_BOLD, 13 * S, bx + aw + 6 * S, by, col, "FPS");
  float rx = bx + aw + 6 * S + text_w(F_BOLD, 13 * S, "FPS") + 16 * S;
  text(F_MED, 13 * S, rx, y + 24 * S, INK2, b);
  text(F_MED, 13 * S, rx, y + 41 * S, MUTED, c);
  if(mode >= 2) { /* the last 2 seconds of frame times: 0..50 ms, a line at 16.7 and 33.3 */
    float gx = x + 12 * S, gy = y + 58 * S, gw = w - 24 * S, gh = 26 * S;
    rrect(gx, gy, gw, gh, 4 * S, 0x80000000u);
    float l60 = gy + gh - gh * 16.7f / 50.f, l30 = gy + gh - gh * 33.3f / 50.f;
    rrect(gx, l60, gw, fmaxf(1, S), 0, 0x503ccf7au);
    rrect(gx, l30, gw, fmaxf(1, S), 0, 0x50f5b041u);
    int n = g_ft_n < 120 ? g_ft_n : 120;
    float bwid = gw / 120;
    for(int i = 0; i < n; i++) {
      float v = g_ft[(g_ft_i - n + i + FT_N) % FT_N];
      float hh = gh * fminf(v, 50.f) / 50.f;
      rrect(gx + gw - (n - i) * bwid, gy + gh - hh, bwid * .8f, hh, 0, v > 34 ? PINK : v > 18 ? AMBER : 0xc03ccf7au);
    }
  }
  if(mode == 4) { /* b27: CPU and GPU, then the hitches of the last 10 s */
    perf_start();
    char l1[96], l2[96], cpu[40], gpu[40];
    int cp = g_cpu_pc, cc = g_cpu_c, gp = g_gpu_pc, gc = g_gpu_c;
    if(cp < 0) snprintf(cpu, sizeof cpu, "CPU --");
    else if(cc < 0) snprintf(cpu, sizeof cpu, "CPU %d%%", cp);
    else snprintf(cpu, sizeof cpu, "CPU %d%%  %d\xc2\xb0" "C", cp, cc);
    if(gp < 0) snprintf(gpu, sizeof gpu, "GPU --");
    else if(gc < 0) snprintf(gpu, sizeof gpu, "GPU %d%%", gp);
    else snprintf(gpu, sizeof gpu, "GPU %d%%  %d\xc2\xb0" "C", gp, gc);
    snprintf(l1, sizeof l1, "%s     %s", cpu, gpu);
    uint64_t now = plat_ns();
    int hn = 0;
    float worst = 0;
    for(int i = 0; i < HITCH_N; i++)
      if(g_hitch_t[i] && now - g_hitch_t[i] < 10000000000ull) {
        hn++;
        if(g_hitch_ms[i] > worst) worst = g_hitch_ms[i];
      }
    if(hn) snprintf(l2, sizeof l2, "Hitches in 10 s: %d, worst %.0f ms", hn, worst);
    else snprintf(l2, sizeof l2, "No hitches in 10 s");
    text(F_MED, 13 * S, x + 14 * S, y + 112 * S, INK2, l1);
    text(F_MED, 13 * S, x + 14 * S, y + 130 * S, hn ? AMBER : MUTED, l2);
  }
}

/* ------------------------------------------------------------------ the pause menu */

static void draw_controls(float x, float w, float by, int sel, int last_pad, int n, const int* r);
static float controls_body(int n);
/* b24 the live test beside the Controller tuning rows: both sticks (the grey dot where the stick is, the red one what the game gets after
   the tuning; the shaded part is the dead zone: a cross untuned, as the old per-axis dead zone, round once tuned), the triggers and the
   buttons by their Switch position */
static void tune_stick(float cx, float cy, float rad, const PadTune* t, int k, int32_t sx, int32_t sy, const char* name) {
  rrect_line(cx - rad, cy - rad, 2 * rad, 2 * rad, rad, fmaxf(1, S), LINE, 0xff17171au);
  if(pt_stick_default(t, k)) {
    float d = rad * PT_LEGACY_DZ / 32767.f;
    rrect(cx - rad, cy - d, 2 * rad, 2 * d, 0, 0x33dc1f26u);
    rrect(cx - d, cy - rad, 2 * d, 2 * rad, 0, 0x33dc1f26u);
  } else if(t->dz[k] > 0) {
    float d = rad * t->dz[k] / 100.f;
    rrect(cx - d, cy - d, 2 * d, 2 * d, d, 0x33dc1f26u);
  }
  rrect(cx - rad, cy - fmaxf(.5f, S / 2), 2 * rad, fmaxf(1, S), 0, 0xff2a2a2eu);
  rrect(cx - fmaxf(.5f, S / 2), cy - rad, fmaxf(1, S), 2 * rad, 0, 0xff2a2a2eu);
  /* SDL's y points down (as the screen); the tuning works in the Switch's (y up) */
  int32_t gx = sx, gy = sy <= -32767 ? 32767 : -sy;
  if(gy > 32767) gy = 32767;
  pt_stick(t, k, &gx, &gy);
  float rx = cx + rad * sx / 32767.f, ry = cy + rad * sy / 32767.f, tx = cx + rad * gx / 32767.f, ty = cy - rad * gy / 32767.f;
  float d1 = 7 * S, d2 = 9 * S;
  rrect(rx - d1, ry - d1, 2 * d1, 2 * d1, d1, 0xff6a6a72u);
  rrect(tx - d2 / 2 - 2 * S, ty - d2 / 2 - 2 * S, d2 + 4 * S, d2 + 4 * S, d2 / 2 + 2 * S, 0xff0b0b0cu);
  rrect(tx - d2 / 2, ty - d2 / 2, d2, d2, d2 / 2, RED_HI);
  text_c(F_MED, 13 * S, cx, cy + rad + 20 * S, MUTED, name);
}
#include "ctl_draw.h"
/* b24 the live controller test (2026-12-11): over the whole window, as Game Shelf's: the controller drawn as its kind with every press
   lit (ctl_draw.h), the sticks with this tuning beside it, a box for each of its buttons lit with it, and hold South to end it. The
   pad does nothing else meanwhile (ovl_pad); Esc / a right click / End live test end it too */
static void draw_live_card(int last_pad, float fade) {
  PadTune t;
  int32_t ax[6] = {0, 0, 0, 0, 0, 0};
  uint64_t pb = 0;
  uint32_t xb = 0;
  int have = tune_cur(&t) && backend_tune_live(g_tseat, ax, &pb);
  int kind = have ? backend_tune_kind(g_tseat, &xb) : 'g';
  if(!kind) kind = 'g';
  g_ct_two = have && backend_tune_s2(g_tseat);
  if(ax[4] > 7700) pb |= 1ull << 8; /* the triggers count from 7700, as in the game */
  if(ax[5] > 7700) pb |= 1ull << 9;
  rrect(0, 0, (float)CW, (float)CH, 0, alpha_mul(0xd9000000u, fade));
  float w = fminf(CW - 60 * S, 1180 * S), pad = 32 * S, iw = w - 2 * pad, side = 170 * S;
  float dw = iw - side - 24 * S, dh = fminf(dw * 400 / 600, CH - 430 * S);
  if(dh < 200 * S) dh = 200 * S;
  /* the boxes: this kind's buttons ([shown, bits, extra bits]) */
  typedef struct {
    const char* n;
    uint64_t m;
    uint32_t x;
  } Box;
  static const Box ALL[] = {{"North", CB_X, 0}, {"East", CB_A, 0}, {"South", CB_B, 0}, {"West", CB_Y, 0}, {"Up", CB_UP, 0},
                            {"Down", CB_DOWN, 0}, {"Left", CB_LEFT, 0}, {"Right", CB_RIGHT, 0}, {"L", CB_L, 0}, {"R", CB_R, 0},
                            {"ZL", CB_ZL, 0}, {"ZR", CB_ZR, 0}, {"LS", CB_LS, 0}, {"RS", CB_RS, 0}, {"+", CB_PLUS, 0},
                            {"-", CB_MINUS, 0}, {"Home", 0, CX_HOME}};
  Box B[24];
  int nb = 0;
  if(kind == 'L' || kind == 'R') {
    Box one[] = {{"North", CB_X, 0}, {"East", CB_A, 0}, {"South", CB_B, 0}, {"West", CB_Y, 0}, {"SL", CB_L, 0}, {"SR", CB_R, 0},
                 {"Stick", CB_LS | CB_RS, 0}, {kind == 'L' ? "-" : "+", CB_PLUS | CB_MINUS, 0},
                 {kind == 'L' ? "Capture" : "Home", 0, CX_HOME | CX_CAPTURE}};
    memcpy(B, one, sizeof one);
    nb = sizeof one / sizeof one[0];
  } else {
    memcpy(B, ALL, sizeof ALL);
    nb = sizeof ALL / sizeof ALL[0];
    if(kind == 'p' || kind == 'J') B[nb++] = (Box){"Capture", 0, CX_CAPTURE};
    if(kind == 's') B[nb++] = (Box){"Touchpad", CB_TOUCH, 0};
    if(kind == 'x' || kind == 'g') B[nb++] = (Box){"Paddles", 0xfull << PAD_EXTRA_SHIFT, 0};
  }
  float bh = 32 * S, gap = 8 * S, rows_h = bh, cx0 = 0;
  for(int i = 0; i < nb; i++) { /* how many rows of boxes */
    float cw = fmaxf(44 * S, text_w(F_BOLD, 14 * S, B[i].n) + 22 * S);
    if(cx0 > 0 && cx0 + cw > iw) {
      cx0 = 0;
      rows_h += bh + gap;
    }
    cx0 += cw + gap;
  }
  float head = 92 * S, foot = 64 * S, h = pad + head + dh + 20 * S + rows_h + 20 * S + 60 * S + foot;
  float x = (CW - w) / 2, y = (CH - h) / 2 + (1 - fade) * 24 * S;
  if(y < 20 * S) y = 20 * S;
  card(x, y, w, h);
  float px = x + pad, top = y + pad;
  char nm[64] = "", title[96];
  if(!backend_player_name(g_tseat, nm, sizeof nm)) snprintf(nm, sizeof nm, "Controller");
  snprintf(title, sizeof title, "Live test: %s", nm);
  text(F_BOLD, 26 * S, px, top + 28 * S, INK, title);
  text(F_MED, 14 * S, px, top + 56 * S, MUTED,
       "Press buttons and move the sticks: they light up on the controller and in the boxes below. Nothing else happens while the test runs.");
  { /* End live test: a click on the Live controller test row (it toggles) */
    const char* e = "End live test";
    float ew = text_w(F_BOLD, 15 * S, e) + 32 * S, eh = 38 * S, ex = x + w - pad - ew, ey = top;
    int r[ROWS_MAX], n = rows(OVL_PAGE_TUNE, r);
    for(int i = 0; i < n; i++)
      if(r[i] == R_TLIVE) hit(ex, ey, ex + ew, ey + eh, H_ROW, i, 0);
    rrect_line(ex, ey, ew, eh, 10 * S, fmaxf(1, S), 0xff2e2e33u, 0xff1b1b1eu);
    text_c(F_BOLD, 15 * S, ex + ew / 2, ey + 25 * S, INK2, e);
  }
  float dy = top + head;
  if(have)
    ctl_draw(kind, px, dy, dw, dh, pb, xb, ax);
  else
    text(F_MED, 15 * S, px, dy + 30 * S, MUTED, "Connect a controller to try it here");
  { /* the sticks as the game gets them with this tuning */
    float sx = px + dw + 24 * S, rad = fminf(56 * S, (dh - 90 * S) / 4);
    text(F_BOLD, 14 * S, sx, dy + 18 * S, INK2, "With this tuning");
    if(have) {
      tune_stick(sx + side / 2, dy + 40 * S + rad, rad, &t, 0, ax[0], ax[1], "Left stick");
      tune_stick(sx + side / 2, dy + 40 * S + 3 * rad + 40 * S, rad, &t, 1, ax[2], ax[3], "Right stick");
    }
  }
  { /* the boxes */
    float bx = px, by = dy + dh + 20 * S;
    for(int i = 0; i < nb; i++) {
      float cw = fmaxf(44 * S, text_w(F_BOLD, 14 * S, B[i].n) + 22 * S);
      if(bx > px && bx + cw > px + iw) {
        bx = px;
        by += bh + gap;
      }
      int on = (pb & B[i].m) || (xb & B[i].x);
      rrect_line(bx, by, cw, bh, 8 * S, fmaxf(1, S), on ? 0x00000000u : 0xff2e2e33u, on ? RED : 0xff17171au);
      text_c(F_BOLD, 14 * S, bx + cw / 2, by + 21 * S, on ? 0xffffffffu : MUTED, B[i].n);
      bx += cw + gap;
    }
  }
  { /* hold South to end the test: the four face buttons, South lit, a ring round it that fills as it is held */
    float gx = px + 30 * S, gy = dy + dh + 20 * S + rows_h + 20 * S + 24 * S, d = 15 * S, r = 6.5f * S, ring = 11 * S;
    static const float off[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}}; /* north, east, south, west */
    for(int i = 0; i < 4; i++) {
      float cx = gx + off[i][0] * d, cy = gy + off[i][1] * d;
      rrect(cx - r, cy - r, 2 * r, 2 * r, r, i == 2 ? (g_shold > 0 ? RED_HI : INK) : 0xff3a3a40u);
    }
    float sx = gx, sy = gy + d, hh = g_shold;
    for(int k = 0; k < 48; k++) { /* the ring: dots, clockwise from the top; the held share red */
      float a = k / 48.f * 6.2831853f, ddx = sinf(a) * ring, ddy = -cosf(a) * ring, dr = 1.6f * S;
      rrect(sx + ddx - dr, sy + ddy - dr, 2 * dr, 2 * dr, dr, k < hh * 48 ? RED_HI : 0xff2e2e33u);
    }
    text(F_MED, 15 * S, gx + d + ring + 14 * S, gy + 5 * S, INK2, "Hold South to end live test");
  }
  /* footer */
  float fy = y + h - 26 * S, fx = px;
  rrect(x + 24 * S, y + h - foot, w - 48 * S, fmaxf(1, S), 0, LINE);
  if(g_mouse)
    fx += hint(fx, fy, "Right-click", 0, "End live test");
  else if(last_pad)
    fx += hint(fx, fy, "Hold South", 0, "End live test");
  else
    fx += hint(fx, fy, "Esc", 0, "End live test");
  text_r(F_MED, 12 * S, x + w - 36 * S, fy, 0xff55555cu, "Game Shelf " GS_VERSION " · SwitchRecomp");
}
/* the menu's header: what page this is (or why the menu opened), the clock, the battery of the controller in use */
static const char* menu_sub(int page) {
  if(page == OVL_PAGE_TIP) return "How to play";
  static char askb[64];
  if(g_ask_min) snprintf(askb, sizeof askb, "The game asks for %d players", g_ask_min);
  else snprintf(askb, sizeof askb, "Combine the Joy-Cons to play"); /* a mode for a pair (kernel.c hid_pair_needed) */
  return page == OVL_PAGE_SETTINGS                       ? "Settings"
                    : page == OVL_PAGE_INPUT                        ? "Input settings"
                    : page == OVL_PAGE_KBM                          ? "Keyboard and mouse"
                    : page == OVL_PAGE_CONTROLS || page == OVL_PAGE_CASK ? (g_ccol ? "Button bindings" : "Key bindings")
                    : page == OVL_PAGE_QUIT                         ? (g_restart_ask ? "Restart" : "Quit")
                    : page == OVL_PAGE_PLAYERS && g_why == WHY_ASK  ? askb
                    : page == OVL_PAGE_PLAYERS                      ? "Players"
                    : page == OVL_PAGE_PAIR                         ? "Add a controller"
                    : g_why == WHY_ASK                              ? askb
                    : page == OVL_PAGE_AV       ? "Sound and picture"
                    : page == OVL_PAGE_TUNE     ? "Controller"
                    : page == OVL_PAGE_CHEATS   ? "Cheats"
                    : page == OVL_PAGE_CHEATPICK ? cheats_found_title()
                    : g_why == WHY_PAD          ? "Controller disconnected"
                    : g_why == WHY_PAD_BACK     ? "Controller connected"
                                                : "Paused";
}
static void menu_clock(char* clk, int n) {
  time_t now = time(NULL);
  struct tm tm;
#ifdef _WIN32
  localtime_s(&tm, &now);
#else
  localtime_r(&now, &tm);
#endif
    if(g_clock24) strftime(clk, (size_t)n, "%H:%M", &tm);
  else snprintf(clk, (size_t)n, "%d:%02d %s", tm.tm_hour % 12 ? tm.tm_hour % 12 : 12, tm.tm_min, tm.tm_hour < 12 ? "AM" : "PM");
}
static int menu_battery(char* bt, int n, int* ppct, int* pchg, int* plow) {
  int seat = g_menu_seat >= 0 ? g_menu_seat : kb_player() > 0 ? kb_player() - 1 : 0, pct = -1, chg = 0, low = 0;
  if(!backend_pad_battery(seat, &pct, &chg, &low)) return 0;
  char nm[64];
  int many = 0;
  for(int i = 0; i < SWR_OVL_PLAYERS; i++) many += backend_player_name(i, nm, sizeof nm);
  if(many > 1) snprintf(bt, (size_t)n, "Player %d \xc2\xb7 %d%%%s", seat + 1, pct, chg ? " \xc2\xb7 charging" : "");
  else snprintf(bt, (size_t)n, "%d%%%s", pct, chg ? " \xc2\xb7 charging" : "");
  *ppct = pct;
  *pchg = chg;
  *plow = low;
  return 1;
}
static void draw_menu(int page, int sel, int last_pad, float fade) {
  if(page == OVL_PAGE_TUNE && g_tlive) {
    draw_live_card(last_pad, fade);
    return;
  }
  float w = (page == OVL_PAGE_CONTROLS ? 1020 : 760) * S;
  if(w > CW - 40 * S) w = CW - 40 * S;
  float x = (CW - w) / 2;
  int r[ROWS_MAX], n = rows(page, r);
  float head = 112 * S, rowh = 62 * S, foot = 64 * S;
  float body = page == OVL_PAGE_CONTROLS ? controls_body(0) : PAGE_YN(page) ? 176 * S : n * rowh + 20 * S;
  float h = head + body + foot, y = (CH - h) / 2 + (1 - fade) * 24 * S;
  if(page == OVL_PAGE_CONTROLS) y -= 30 * S; /* up a little: the toast's place below */
  if(y < 20 * S) y = 20 * S;
  card(x, y, w, h);
  /* header: the game, "Paused" and the time played */
  float px = x + 36 * S, reserve = 200 * S;
  const char* sub = menu_sub(page);
  rrect(px, y + 30 * S, text_w(F_BOLD, 12 * S, sub) + 30 * S, 24 * S, 12 * S, 0x33dc1f26u);
  rrect(px + 10 * S, y + 39 * S, 7 * S, 7 * S, 3.5f * S, RED_HI);
  text(F_BOLD, 12 * S, px + 22 * S, y + 47 * S, 0xffffb3b8u, sub);
  {
    char t[32], u[64];
    fmt_time(t, sizeof t, plat_ns() - g_t_start);
    snprintf(u, sizeof u, "Played %s", t);
    char clk[16];
    menu_clock(clk, sizeof clk);
    float rw = fmaxf(text_r(F_BOLD, 22 * S, x + w - 36 * S, y + 50 * S, INK, clk),
                     text_r(F_MED, 13 * S, x + w - 36 * S, y + 72 * S, MUTED, u));
    { /* the battery of the controller that opened the menu (the keyboard's player's, else player 1's, when no controller did) */
      int pct, chg, low;
      char bt[64];
      if(menu_battery(bt, sizeof bt, &pct, &chg, &low)) {
        uint32_t ink = low ? RED_HI : MUTED;
        float tw = text_r(F_MED, 13 * S, x + w - 36 * S, y + 94 * S, ink, bt);
        battery_glyph(x + w - 36 * S - tw - 32 * S, y + 83 * S, 24 * S, 12 * S, pct, chg, low);
        rw = fmaxf(rw, tw + 32 * S);
      }
    }
    reserve = rw + 36 * S + 36 * S + 24 * S;
  }
  {
    char t[128];
    snprintf(t, sizeof t, "%s", g_title);
    size_t L = strlen(t); /* too long: cut at a character boundary and end with an ellipsis */
    while(L > 1 && text_w(F_BOLD, 30 * S, t) > w - reserve) {
      do L--;
      while(L > 0 && ((unsigned char)g_title[L] & 0xC0) == 0x80);
      memcpy(t, g_title, L);
      strcpy(t + L, "…");
    }
    text(F_BOLD, 30 * S, px, y + 92 * S, INK, t);
  }
  rrect(x + 24 * S, y + head, w - 48 * S, fmaxf(1, S), 0, LINE);
  float by = y + head + 10 * S;
  if(page == OVL_PAGE_CONTROLS) {
    draw_controls(x, w, by, sel, last_pad, n, r);
  } else if(PAGE_YN(page)) {
    char t[200];
    int ask = page == OVL_PAGE_CASK;
    snprintf(t, sizeof t, g_restart_ask ? "Restart %s?" : "Quit %s?", g_title);
    text(F_BOLD, 22 * S, px, by + 40 * S, INK, ask ? "Would you like to apply these settings?" : t);
    text(F_MED, 15 * S, px, by + 68 * S, MUTED,
         ask ? "You changed controls and did not apply them. No drops the changes." : "Progress since your last save is lost.");
    float bw = 180 * S, bh = 46 * S, bx2 = x + w - 36 * S - bw, bx1 = bx2 - 14 * S - bw, byy = by + 92 * S;
    for(int i = 0; i < 2; i++) {
      int on = sel == i, quit = r[i] == R_QUIT_YES || r[i] == R_CASK_YES;
      float bx = i ? bx2 : bx1;
      hit(bx, byy, bx + bw, byy + bh, H_ROW, i, 0);
      uint32_t fill = quit ? (on ? RED_HI : 0xff3a0a0eu) : (on ? 0xff3a3a40u : 0xff1b1b1eu);
      if(on) rrect(bx - 3 * S, byy - 3 * S, bw + 6 * S, bh + 6 * S, 13 * S, quit ? 0x66dc1f26u : 0x66ececeeu);
      rrect_line(bx, byy, bw, bh, 10 * S, 1, on ? 0x00000000u : 0xff2e2e33u, fill);
      text_c(F_BOLD, 16 * S, bx + bw / 2, byy + 29 * S, on || quit ? 0xffffffffu : INK2, row_label(r[i]));
    }
  } else {
    float full = w, lvoff = 0; /* lvoff: where the number rows' tracks end, clear of the page's widest number with its arrows */
    for(int i = 0; i < n; i++)
      if(row_level(r[i]) >= 0) {
        char vb[64];
        const char* v = row_value(r[i], vb, sizeof vb);
        if(v) lvoff = fmaxf(lvoff, text_w(F_MED, 17 * S, v));
      }
    lvoff += 34 * S + 2 * text_w(F_BOLD, 18 * S, "‹") + 22 * S;
    for(int i = 0; i < n; i++) {
      float ry = by + i * rowh;
      int on = i == sel;
      int ck = page == OVL_PAGE_CHEATS && r[i] >= R_CH0 && r[i] <= R_CH39 ? cheats_row_kind(r[i] - R_CH0) : 0;
      if((r[i] >= R_HSOUND && r[i] <= R_HTUNE) || r[i] == R_HTIP) ck = 2;
      if(ck == 2) { /* a heading: small capitals low in its row, a rule after them */
        float hw = text_sp(F_BOLD, 12 * S, px, ry + rowh - 12 * S, 0xff8a8a94u, row_label(r[i]), 1.8f * S);
        rrect(px + hw + 12 * S, ry + rowh - 17 * S, x + w - 40 * S - (px + hw + 12 * S), fmaxf(1, S), 0, LINE);
        continue;
      }
      hit(x + 18 * S, ry + 4 * S, x + w - 18 * S, ry + rowh - 4 * S, H_ROW, i, 0);
      int chosen = page == OVL_PAGE_CHEATPICK && r[i] >= R_CH0 && r[i] <= R_CH39 && cheats_found_mark(r[i] - R_CH0);
      if(chosen) rrect(x + 18 * S - 2 * S, ry + 4 * S - 2 * S, w - 36 * S + 4 * S, rowh - 8 * S + 4 * S, 14 * S, RED); /* a red frame: the row's own fill goes over its middle */
      if(chosen && !on) rrect(x + 18 * S, ry + 4 * S, w - 36 * S, rowh - 8 * S, 12 * S, 0xff1d1416u);
      if(on) {
        rrect_line(x + 18 * S, ry + 4 * S, w - 36 * S, rowh - 8 * S, 12 * S, fmaxf(1, S), 0xff37373du, ROW_SEL);
        rrect(x + 15 * S, ry + 11 * S, 10 * S, rowh - 22 * S, 5 * S, 0x2edc1f26u);
        rrect(x + 18 * S, ry + 14 * S, 4 * S, rowh - 28 * S, 2 * S, RED_HI);
      }
      const char* note = row_note(r[i]);
      char vb[64];
      const char* val = row_value(r[i], vb, sizeof vb);
      float ty = note && on ? ry + 30 * S : ry + 39 * S;
      text(F_MED, 19 * S, px, ty, on ? 0xffffffffu : INK2, row_label(r[i]));
      if(note && on) text(F_MED, 13 * S, px, ty + 20 * S, MUTED, note);
      if(r[i] == R_QUIT && !on) { /* a quiet red dot marks the one that ends the game */
        rrect(px - 16 * S, ry + 30 * S, 6 * S, 6 * S, 3 * S, 0x99dc1f26u);
      }
      if(!val && row_opens(r[i])) text_r(F_BOLD, 18 * S, x + w - 40 * S, ry + 39 * S, on ? RED_HI : 0xff4a4a52u, "›");
      if(val) {
        float vx = x + w - 40 * S, vy = ry + 39 * S;
        int pl = (r[i] >= R_PL0 && r[i] <= R_PL3) || (r[i] >= R_BT0 && r[i] <= R_BT7); /* chosen with A / Enter, no arrows */
        float lv = row_level(r[i]);
        if(lv >= 0 && w > 620 * S) { /* a number: a fine track left of it, filled as far as it goes */
          float tw2 = 132 * S, tx = vx - lvoff - tw2, tyy = ry + rowh / 2 - 2 * S;
          rrect(tx, tyy, tw2, 4 * S, 2 * S, on ? 0xff45454cu : 0xff2c2c31u);
          if(lv > 0) rrect(tx, tyy, fmaxf(4 * S, tw2 * lv), 4 * S, 2 * S, on ? RED_HI : 0xff8a8a92u);
          if(on) rrect(tx + tw2 * lv - 6 * S, tyy - 4 * S, 12 * S, 12 * S, 6 * S, 0xffffffffu);
        }
        if(page == OVL_PAGE_CHEATS && r[i] >= R_CH0 && r[i] <= R_CH39 && ck == 1) { /* a list to open, no switch */
          text_r(F_BOLD, 18 * S, vx, vy, on ? RED_HI : 0xff4a4a52u, "›");
        } else if(page == OVL_PAGE_CHEATS && r[i] >= R_CH0 && r[i] <= R_CH39 && cheats_row_searchable(r[i] - R_CH0)) { /* a long pick list: opened like a list; what is chosen, if anything */
          if(cheats_row_state(r[i] - R_CH0)) {
            float nw = text_w(F_MED, 17 * S, val);
            text_r(F_MED, 17 * S, vx, vy, on ? 0xffffffffu : INK, val);
            text_r(F_MED, 15 * S, vx - nw - 8 * S, vy, MUTED, "Selected:");
          } else
            text_r(F_BOLD, 18 * S, vx, vy, on ? RED_HI : 0xff4a4a52u, "›");
        } else if(ck == 3) { /* a plain action: nothing at the right */
        } else if(page == OVL_PAGE_CHEATS && r[i] >= R_CH0 && r[i] <= R_CH39 && !cheats_row_is_pick(r[i] - R_CH0)) { /* a slide switch (a pick cheat steps through its list like the other option rows: the arrows below) */
          int st = cheats_row_state(r[i] - R_CH0);
          float sw = 54 * S, shh = 28 * S, sx = vx - sw, sy = ry + rowh / 2 - shh / 2, kn = shh - 6 * S;
          rrect(sx, sy, sw, shh, shh / 2, st ? RED : 0xff3a3a40u);
          rrect(st ? sx + sw - kn - 3 * S : sx + 3 * S, sy + 3 * S, kn, kn, kn / 2, st ? 0xffffffffu : 0xffa0a0a8u);
          if(st && cheats_row_is_pick(r[i] - R_CH0)) text_r(F_MED, 17 * S, sx - 16 * S, vy, on ? INK : MUTED, val);
        } else if(on && pl)
          text_r(F_MED, 17 * S, vx, vy, INK, val);
        else if(on) {
          text_r(F_BOLD, 18 * S, vx, vy, RED_HI, "›");
          float vw = text_r(F_MED, 17 * S, vx - 22 * S, vy, INK, val);
          text_r(F_BOLD, 18 * S, vx - 22 * S - vw - 12 * S, vy, RED_HI, "‹");
          float lx = vx - 22 * S - vw - 12 * S - text_w(F_BOLD, 18 * S, "‹"); /* the arrows: a click steps the value that way */
          hit(lx - 12 * S, ry + 4 * S, lx + text_w(F_BOLD, 18 * S, "‹") + 8 * S, ry + rowh - 4 * S, H_DEC, i, 0);
          hit(vx - text_w(F_BOLD, 18 * S, "›") - 8 * S, ry + 4 * S, vx + 14 * S, ry + rowh - 4 * S, H_INC, i, 0);
        } else
          text_r(F_MED, 17 * S, vx, vy, ROW_TIP(r[i]) ? INK : MUTED, val);
      } else if(page == OVL_PAGE_CHEATPICK && r[i] >= R_CH0 && r[i] <= R_CH39 && cheats_found_mark(r[i] - R_CH0)) { /* the chosen name (boxed above) */
        float cw = text_r(F_BOLD, 13 * S, x + w - 44 * S, ry + 38 * S, RED_HI, "CHOSEN");
        const char* tag = cheats_found_tag(r[i] - R_CH0); /* its types stay beside it */
        if(tag) text_r(F_MED, 15 * S, x + w - 44 * S - cw - 16 * S, ry + 38 * S, on ? INK : MUTED, tag);
      } else if(page == OVL_PAGE_CHEATPICK && r[i] >= R_CH0 && r[i] <= R_CH39 && cheats_found_state(r[i] - R_CH0) >= 0) { /* a switch in a list */
        int st = cheats_found_state(r[i] - R_CH0);
        float vx = x + w - 40 * S, sw = 54 * S, shh = 28 * S, sx = vx - sw, sy = ry + rowh / 2 - shh / 2, kn = shh - 6 * S;
        rrect(sx, sy, sw, shh, shh / 2, st ? RED : 0xff3a3a40u);
        rrect(st ? sx + sw - kn - 3 * S : sx + 3 * S, sy + 3 * S, kn, kn, kn / 2, st ? 0xffffffffu : 0xffa0a0a8u);
      } else if(page == OVL_PAGE_CHEATPICK && r[i] >= R_CH0 && r[i] <= R_CH39 && cheats_found_tag(r[i] - R_CH0)) { /* a name's types, a list's count */
        text_r(F_MED, 15 * S, x + w - 44 * S, ry + 38 * S, on ? INK : MUTED, cheats_found_tag(r[i] - R_CH0));
      } else if(r[i] == R_SETTINGS || r[i] == R_CONTROLS || r[i] == R_PLAYERS || r[i] == R_TUNE || r[i] == R_PAIR || r[i] == R_CHEATS)
        text_r(F_BOLD, 18 * S, x + w - 40 * S, ry + 39 * S, on ? INK : 0xff4a4a52u, "›");
    }
    if(page == OVL_PAGE_CHEATPICK && cheats_found_scrolls()) { /* where the window is in the whole list */
      int off, win, all;
      cheats_found_pos(&off, &win, &all);
      if(all > win) {
        float ty0 = by + 2 * rowh + 8 * S, th = win * rowh - 16 * S, kh2 = fmaxf(24 * S, th * win / all), ky2 = ty0 + (th - kh2) * off / (float)(all - win);
        rrect(x + w - 14 * S, ty0, 4 * S, th, 2 * S, 0xff26262bu);
        rrect(x + w - 14 * S, ky2, 4 * S, kh2, 2 * S, 0xff6a6a74u);
      }
    }
    w = full;
  }
  /* footer: the buttons for this device */
  float fy = y + h - 26 * S, fx = px;
  rrect(x + 24 * S, y + h - foot, w - 48 * S, fmaxf(1, S), 0, LINE);
  if(g_cap) {
    fx += hint(fx, fy, "Esc", 0, "Cancel");
    if(g_cap >= 2) text(F_MED, 15 * S, fx, fy, MUTED, "or wait");
  } else if(g_mouse) {
    fx += hint(fx, fy, "Click", 0, page == OVL_PAGE_CONTROLS ? "Change" : "Choose");
    fx += hint(fx, fy, "Right-click", 0, page == OVL_PAGE_MAIN || page == OVL_PAGE_TIP ? "Resume" : "Back");
    if(page == OVL_PAGE_CONTROLS) fx += hint(fx, fy, "Wheel", 0, "Scroll");
  } else if(last_pad) {
    fx += hint(fx, fy, "A", 1, page == OVL_PAGE_CONTROLS ? "Change" : "Choose");
    fx += hint(fx, fy, "B", 1, page == OVL_PAGE_MAIN || page == OVL_PAGE_TIP ? "Resume" : "Back");
    if(page == OVL_PAGE_SETTINGS || page == OVL_PAGE_TUNE || page == OVL_PAGE_AV || page == OVL_PAGE_KBM) fx += hint(fx, fy, "<>", 0, "Change");
  } else {
    fx += hint(fx, fy, "Enter", 0, page == OVL_PAGE_CONTROLS ? "Change" : "Choose");
    fx += hint(fx, fy, "Esc", 0, page == OVL_PAGE_MAIN || page == OVL_PAGE_TIP ? "Resume" : "Back");
    if(page == OVL_PAGE_SETTINGS || page == OVL_PAGE_TUNE || page == OVL_PAGE_AV || page == OVL_PAGE_KBM) fx += hint(fx, fy, "<>", 0, "Change");
  }
  text_r(F_MED, 12 * S, x + w - 36 * S, fy, 0xff55555cu, "Game Shelf " GS_VERSION " · SwitchRecomp");
}

/* the bindings page: every action of one kind (the keyboard's keys or the controller's buttons), this game's own; the list scrolls
   when the window is short. Enter / A / a click on a row waits for the new key or button (g_cap) */
enum { CROW = 40, CBAR = 70 };
static float controls_body(int n) {
  (void)n;
  float avail = CH - 40 * S - 112 * S - 64 * S - CBAR * S - 20 * S - 64 * S; /* (64: room below the card for a toast) */
  int v = (int)(avail / (CROW * S)), nl = c_glines();
  if(v > nl) v = nl;
  if(v < 6) v = 6;
  g_cvis = v;
  return v * CROW * S + CBAR * S + 20 * S;
}
/* one key or button as a small cap; returns its width */
static float chip(float x, float y, const char* t, int on, int hot) {
  float cw = text_w(F_BOLD, 14 * S, t) + 20 * S;
  rrect_line(x, y, cw, 26 * S, 7 * S, fmaxf(1, S), hot ? RED_HI : on ? 0xff5a5a62u : 0xff3a3a40u, hot ? 0xff3a0a0eu : 0xff1b1b1eu);
  text(F_BOLD, 14 * S, x + 10 * S, y + 18.5f * S, hot ? 0xffffb3b8u : INK, t);
  return cw;
}
/* what action a has, as caps from x to at most xmax: its keys (col 0) or its button and the extra buttons that do it too (col 1);
   waiting: the cap that asks for the new one */
static void chips(int col, int a, float x, float y, float xmax, int on, int waiting) {
  char names[8][64];
  int nn = 0;
  if(col == 0) {
    char k[512];
    if(be_keys_of(g_b_kmap, a, k, sizeof k))
      for(char* p = k; *p && nn < 8;) {
        char* e = strchr(p, ' ');
        if(e) *e = 0;
        char lab[64];
        snprintf(names[nn], sizeof names[nn], "%s", be_key_label(p, lab, sizeof lab));
        nn++;
        if(!e) break;
        p = e + 1;
      }
  } else {
    int ph = be_pad_button_of(g_b_layout, g_b_bmap, BE_ACTION[a]);
    unsigned xm = be_pad_extras_of(g_b_bmap, BE_ACTION[a]);
    if(ph >= 0) snprintf(names[nn++], sizeof names[0], "%s", be_pad_label(g_b_layout, ph));
    for(int i = 0; i < PAD_EXTRAS && nn < 8; i++)
      if(xm & (1u << i)) snprintf(names[nn++], sizeof names[0], "%s", be_pad_label(g_b_layout, PAD_EXTRA_SHIFT + i));
  }
  const char* ask = col ? "Press a button\xe2\x80\xa6" : "Press a key\xe2\x80\xa6";
  float askw = waiting ? text_w(F_BOLD, 14 * S, ask) + 20 * S + 6 * S : 0;
  if(!nn && !waiting) {
    text(F_MED, 14 * S, x + 2 * S, y + 18.5f * S, 0xff6a6a72u, "Not set");
    return;
  }
  for(int i = 0; i < nn; i++) {
    float cw = text_w(F_BOLD, 14 * S, names[i]) + 20 * S;
    char more[16];
    snprintf(more, sizeof more, "+%d", nn - i);
    float morew = i + 1 < nn ? text_w(F_BOLD, 14 * S, more) + 20 * S + 6 * S : 0; /* room kept for the "+2" cap */
    if(x + cw + morew + askw > xmax && i > 0) {
      x += chip(x, y, more, on, 0) + 6 * S;
      break;
    }
    x += chip(x, y, names[i], on, 0) + 6 * S;
  }
  if(waiting) chip(x, y, ask, on, 1);
}
static void ctl_draw(int kind, float x, float y, float w, float h, uint64_t pb, uint32_t xb, const int32_t ax[6]);
/* the controller with one action shown on it: the keyboard's page shows the Switch's controller (the button the game gets), the
   controller's page the player's own with the button that does the action now */
static void controls_picture(int a, float x, float y, float w, float h) {
  int kind = 'p';
  g_ct_two = 0;
  uint64_t pb = 0;
  uint32_t xb = 0;
  int32_t ax[6] = {0, 0, 0, 0, 0, 0};
  static const int BIT[16] = {0, 1, 2, 3, 6, 7, 8, 9, 10, 11, 13, 15, 12, 14, 4, 5}; /* action -> the pad's bit, by position */
  if(g_ccol) {
    PadTune t;
    if(tune_cur(&t)) kind = backend_tune_kind(g_tseat, &xb), g_ct_two = backend_tune_s2(g_tseat);
    xb = 0;
    if(a >= 0) {
      int ph = be_pad_button_of(g_b_layout, g_b_bmap, BE_ACTION[a]);
      if(ph >= 0) pb |= 1ull << ph;
      if(ph == 8) ax[4] = 32767;
      if(ph == 9) ax[5] = 32767;
      pb |= (uint64_t)be_pad_extras_of(g_b_bmap, BE_ACTION[a]) << PAD_EXTRA_SHIFT;
    }
  } else if(a >= 0 && a < 16) {
    pb = 1ull << BIT[a];
    if(a == 6) ax[4] = 32767;
    if(a == 7) ax[5] = 32767;
  } else if(a >= 16) { /* a stick's direction: the stick pushed that way (SDL: y down) */
    int st = a >= 20, d = (a - 16) & 3;
    ax[st * 2 + (d < 2)] = d == 0 || d == 2 ? -32767 : 32767;
  }
  ctl_draw(kind, x, y, w, h, pb, xb, ax);
}
/* text cut to width w with an ellipsis */
static void text_fit(int f, float size, float x, float y, float w, uint32_t c, const char* s) {
  char t[256];
  snprintf(t, sizeof t, "%s", s);
  size_t L = strlen(t);
  while(L > 1 && text_w(f, size, t) > w) {
    do L--;
    while(L > 0 && ((unsigned char)s[L] & 0xC0) == 0x80);
    memcpy(t, s, L);
    strcpy(t + L, "\xe2\x80\xa6");
  }
  text(f, size, x, y, c, t);
}
static void draw_controls(float x, float w, float by, int sel, int last_pad, int n, const int* r) {
  (void)last_pad;
  static const char* const SHORT[BE_ACTIONS] = {"A",  "B",    "X",    "Y",     "L",           "R",           "ZL", "ZR",   "Plus (+)", "Minus (\xe2\x88\x92)", "Up", "Down",
                                                "Left", "Right", "Stick press", "Stick press", "Up", "Down", "Left", "Right",    "Up",                   "Down", "Left", "Right"};
  float rh = CROW * S, lx = x + 18 * S, lw = (w - 36 * S) * .56f, rx = lx + lw + 20 * S, rw = x + w - 30 * S - rx;
  int na = c_na(), nl = c_glines(), v = c_gvis(), top = g_cscroll, pend = c_pending();
  if(top > nl - v) top = nl - v;
  if(top < 0) top = 0;
  float listw = lw - 16 * S, ph = v * rh;
  /* the list */
  for(int k = 0; k < v; k++) {
    int line = top + k, head = -1, before = 0;
    float ry = by + k * rh;
    for(int g = 0; g < c_ngroups(); g++) {
      int hl = c_groups()[g].at + g;
      if(hl == line) head = g;
      if(hl <= line) before++;
    }
    if(head >= 0) { /* small capitals low in the line, a rule after them */
      const char* t = c_groups()[head].name;
      float hw = text_w(F_BOLD, 12.5f * S, t);
      text(F_BOLD, 12.5f * S, lx + 18 * S, ry + rh - 10 * S, 0xff8a8a94u, t);
      rrect(lx + 18 * S + hw + 12 * S, ry + rh - 15 * S, listw - 18 * S - hw - 24 * S, fmaxf(1, S), 0, LINE);
      continue;
    }
    int i = line - before;
    if(i < 0 || i >= na) continue;
    int on = i == sel, a = r[i] - R_CBIND, waiting = g_cap && g_cap_act == a && g_cap == g_ccol + 1;
    if(on) {
      rrect(lx, ry + 2 * S, listw, rh - 4 * S, 10 * S, ROW_SEL);
      rrect(lx, ry + 10 * S, 4 * S, rh - 20 * S, 2 * S, RED);
    }
    const char* lab = g_ccol && a >= 14 ? BE_ACTION_LABEL[a] : SHORT[a];
    text(F_MED, 17 * S, lx + 18 * S, ry + 26 * S, on ? 0xffffffffu : INK2, lab);
    chips(g_ccol, a, lx + listw * .40f, ry + 7 * S, lx + listw - 10 * S, on, waiting);
    hit(lx, ry + 2 * S, lx + listw, ry + rh - 2 * S, H_CELL, i, g_ccol);
  }
  if(nl > v) { /* the scroll bar, and the strips above and below the list to click */
    float sx = lx + lw - 10 * S, sy = by + 4 * S, sh = ph - 8 * S, th2 = sh * v / nl, ty2 = sy + (sh - th2) * top / (nl - v);
    rrect(sx, sy, 4 * S, sh, 2 * S, 0xff26262au);
    rrect(sx, ty2, 4 * S, th2, 2 * S, 0xff6a6a72u);
    if(top > 0) hit(lx, by - 12 * S, lx + lw, by, H_UP, 0, 0);
    if(top + v < nl) hit(lx, by + ph, lx + lw, by + ph + 10 * S, H_DOWN, 0, 0);
  }
  /* beside it: what is chosen, on the controller and in words */
  rrect(rx - 10 * S, by + 8 * S, fmaxf(1, S), ph - 16 * S, 0, LINE);
  {
    int a = sel < na ? r[sel] - R_CBIND : -1, rr = sel >= na && sel < n ? r[sel] : R_BACK, waiting = a >= 0 && g_cap && g_cap_act == a;
    char title[64];
    const char *l1 = "", *l2 = "";
    if(a >= 0) {
      if(a < 8)
        snprintf(title, sizeof title, "%s button", BE_ACTION_LABEL[a]);
      else if(a < 10)
        snprintf(title, sizeof title, "%s button", SHORT[a]);
      else
        snprintf(title, sizeof title, "%s", BE_ACTION_LABEL[a]);
      if(waiting)
        l1 = g_ccol ? "Press the button on your controller now." : "Press a key or a mouse button now.", l2 = "Esc cancels.";
      else if(!g_ccol && !backend_key_rebind())
        l1 = "On this system the keys are changed in Game Shelf.";
      else if(g_ccol)
        l1 = "Choose it, then press the button that should do this.", l2 = "The picture shows the button that does it now.";
      else
        l1 = "Choose it to add a key: an action can have up to 4.", l2 = "Choosing a key it already has takes that key off.";
    } else if(rr == R_CAPPLY) {
      snprintf(title, sizeof title, "Apply");
      l1 = pend ? "The game uses your new controls from now on." : "Nothing was changed yet.", l2 = "They are kept for this game only.";
    } else if(rr == R_CCANCEL) {
      snprintf(title, sizeof title, "Cancel changes");
      l1 = pend ? "Puts the controls back as they were before your changes." : "Nothing was changed yet.";
    } else if(rr == R_CRESET) {
      snprintf(title, sizeof title, "Reset to defaults");
      l1 = g_ccol ? "Every button goes back to what it was at the start." : "Every key goes back to what it was at the start.", l2 = "It still waits for Apply.";
    } else {
      snprintf(title, sizeof title, "Back");
      l1 = "Returns to the page before.", l2 = pend ? "You are asked first whether to apply your changes." : "";
    }
    float texth = 86 * S, dh = ph - texth - 8 * S;
    if(dh > rw * 400 / 600) dh = rw * 400 / 600;
    float dy = by + (ph - texth - dh) / 2;
    if(dh > 60 * S) controls_picture(a, rx, dy, rw, dh);
    float ty = dy + dh + 30 * S;
    text_c(F_BOLD, 20 * S, rx + rw / 2, ty, 0xffffffffu, title);
    if(*l1) text_c(F_MED, 14 * S, rx + rw / 2, ty + 26 * S, waiting ? 0xffffb3b8u : MUTED, l1);
    if(*l2) text_c(F_MED, 14 * S, rx + rw / 2, ty + 46 * S, MUTED, l2);
  }
  /* the bar under both: Back at the left; Reset, Cancel and Apply at the right */
  {
    float ty = by + ph + 10 * S, byy = ty + 14 * S, bh = 42 * S, right = x + w - 30 * S;
    rrect(x + 24 * S, ty, w - 48 * S, fmaxf(1, S), 0, LINE);
    static const char* const LAB[C_TAIL] = {"Apply", "Cancel changes", "Reset to defaults", "Back"};
    float bxs[C_TAIL], bws[C_TAIL];
    for(int t = 0; t < 3; t++) { /* from the right: Apply, Cancel, Reset */
      bws[t] = text_w(F_BOLD, 15 * S, LAB[t]) + 40 * S;
      right -= bws[t];
      bxs[t] = right;
      right -= 10 * S;
    }
    bws[3] = text_w(F_BOLD, 15 * S, LAB[3]) + 40 * S;
    bxs[3] = lx;
    for(int t = 0; t < C_TAIL; t++) {
      int i = na + t, on = i == sel, strong = t == 0 && pend, dim = (t == 0 || t == 1) && !pend;
      uint32_t fill = strong ? (on ? RED_HI : RED) : (on ? 0xff3a3a40u : 0xff1b1b1eu);
      if(on) rrect(bxs[t] - 3 * S, byy - 3 * S, bws[t] + 6 * S, bh + 6 * S, 13 * S, strong ? 0x66dc1f26u : 0x66ececeeu);
      rrect_line(bxs[t], byy, bws[t], bh, 10 * S, 1, on || strong ? 0x00000000u : 0xff2e2e33u, fill);
      text_c(F_BOLD, 15 * S, bxs[t] + bws[t] / 2, byy + 27 * S,
             strong ? 0xffffffffu : dim ? (on ? INK2 : 0xff6a6a72u) : t == 2 ? (on ? 0xffffb3b8u : 0xffd08a90u) : on ? 0xffffffffu : INK2, LAB[t]);
      hit(bxs[t], byy, bxs[t] + bws[t], byy + bh, H_ROW, i, 0);
    }
    if(pend) { /* what is waiting, said beside Back */
      float sx = bxs[3] + bws[3] + 22 * S;
      rrect(sx, byy + bh / 2 - 4 * S, 8 * S, 8 * S, 4 * S, 0xfff0b429u);
      text(F_MED, 14 * S, sx + 16 * S, byy + 26 * S, 0xfff0b429u, "Changes not applied yet");
    }
  }
}

/* ------------------------------------------------------------------ the keyboard */
static void draw_keys(int last_pad, float fade, int caret_on) {
  float w = fminf(1180 * S, CW - 60 * S), x = (CW - w) / 2;
  float kh = 64 * S, gap = 8 * S, pad = 28 * S;
  float h = 150 * S + KB_ROWS_N * (kh + gap) + 56 * S, y = CH - h - 30 * S + (1 - fade) * 40 * S;
  card(x, y, w, h);
  float px = x + pad;
  text(F_BOLD, 13 * S, px, y + 36 * S, MUTED, g_kb_qty ? "HOW MANY? (LEAVE EMPTY FOR AS MANY AS YOU CAN CARRY)" : g_search_row >= 0 ? "SEARCH BY NAME" : "THE GAME ASKS YOU TO TYPE");
  {
    char c[32];
    snprintf(c, sizeof c, "%d / %d", g_kb_len, g_kb_max);
    text_r(F_MED, 14 * S, x + w - pad, y + 36 * S, g_kb_len >= g_kb_max ? PINK : MUTED, c);
  }
  /* the text field */
  float fx = px, fy = y + 52 * S, fw = w - 2 * pad, fh = 70 * S;
  rrect_line(fx, fy, fw, fh, 12 * S, 2 * S, RED, 0xff0e0e10u);
  char u8[2048];
  int n = 0, caret_at = 0;
  for(int i = 0; i < g_kb_len && n < (int)sizeof u8 - 5; i++) {
    if(i == g_kb_caret) caret_at = n;
    uint32_t c = g_kb_text[i];
    if(c < 0x80)
      u8[n++] = (char)c;
    else if(c < 0x800) {
      u8[n++] = (char)(0xC0 | c >> 6);
      u8[n++] = (char)(0x80 | (c & 63));
    } else {
      u8[n++] = (char)(0xE0 | c >> 12);
      u8[n++] = (char)(0x80 | ((c >> 6) & 63));
      u8[n++] = (char)(0x80 | (c & 63));
    }
  }
  if(g_kb_caret >= g_kb_len) caret_at = n;
  u8[n] = 0;
  float tsz = 30 * S, tx = fx + 22 * S, ty = fy + 46 * S;
  if(n)
    text(F_MED, tsz, tx, ty, 0xffffffffu, u8);
  else
    text(F_MED, tsz, tx, ty, 0xff4a4a52u, "Type here");
  {
    char pre[2048];
    memcpy(pre, u8, (size_t)caret_at);
    pre[caret_at] = 0;
    float cx = tx + text_w(F_MED, tsz, pre);
    if(caret_on) rrect(cx + 1 * S, fy + 16 * S, 2.5f * S, fh - 32 * S, 1 * S, RED_HI);
  }
  /* a search of a cheat's list: the names that match what is typed so far, in a strip above the keyboard */
  if(g_search_row < 0 || g_kb_qty) g_sugg_n = 0;
  if(g_search_row >= 0 && !g_kb_qty) {
    char q[64];
    int k = 0;
    for(int i = 0; i < g_kb_len && k < (int)sizeof q - 1; i++)
      if(g_kb_text[i] >= 32 && g_kb_text[i] < 127) q[k++] = (char)g_kb_text[i];
    while(k > 0 && q[k - 1] == ' ') k--;
    q[k] = 0;
    if(!k) {
      g_sugg_n = 0;
      if(g_kb_row < 0) g_kb_row = 0, g_kb_col = 0;
    }
    if(k) {
      const char* nm[12];
      int all = cheats_suggest(g_search_row, q, nm, 12), shown = 0;
      float sh = 60 * S, sy = y - sh - 12 * S, cx = px, right = x + w - pad;
      card(x, sy, w, sh);
      if(!all) text(F_MED, 17 * S, px, sy + 37 * S, MUTED, "No name has that text");
      for(int i = 0; i < all && i < 12; i++) {
        float cw = text_w(F_MED, 18 * S, nm[i]) + 28 * S;
        if(cx + cw > right - (i + 1 < all ? 110 * S : 0)) break;
        int on = g_kb_row < 0 && g_kb_col == i;
        hit(cx, sy + 8 * S, cx + cw, sy + 52 * S, H_SUGG, i, 0);
        if(on) rrect(cx - 3 * S, sy + 9 * S, cw + 6 * S, 42 * S, 21 * S, 0x99dc1f26u);
        rrect(cx, sy + 12 * S, cw, 36 * S, 18 * S, on || (i == 0 && all == 1) ? RED : 0xff2c2c32u);
        text(F_MED, 18 * S, cx + 14 * S, sy + 37 * S, 0xffffffffu, nm[i]);
        snprintf(g_sugg[i], sizeof g_sugg[i], "%s", nm[i]);
        cx += cw + 10 * S;
        shown++;
      }
      g_sugg_n = shown;
      if(g_kb_row < 0 && !shown) g_kb_row = 0, g_kb_col = 0;
      if(g_kb_row < 0 && g_kb_col >= shown) g_kb_col = shown - 1;
      if(!all) g_sugg_n = 0;
      if(all > shown && shown) {
        char more[32];
        snprintf(more, sizeof more, "+%d more", all - shown);
        text_r(F_MED, 15 * S, right, sy + 36 * S, MUTED, more);
      }
    }
  }
  /* keys */
  float ky = fy + fh + 22 * S, kw = (w - 2 * pad - (KB_COLS - 1) * gap) / KB_COLS;
  for(int r = 0; r < KB_BOTTOM; r++)
    for(int c = 0; c < KB_COLS; c++) {
      int on = (last_pad || g_mouse) && r == g_kb_row && c == g_kb_col;
      float kx = px + c * (kw + gap), yy = ky + r * (kh + gap);
      hit(kx, yy, kx + kw, yy + kh, H_KEY, r, c);
      if(on) rrect(kx - 3 * S, yy - 3 * S, kw + 6 * S, kh + 6 * S, 13 * S, 0x99dc1f26u);
      rrect(kx, yy, kw, kh, 10 * S, on ? 0xff3a3a40u : 0xff222226u);
      char s[2] = {KB_ROWS[g_kb_shift ? 1 : 0][r][c], 0};
      text_c(F_MED, 24 * S, kx + kw / 2, yy + kh / 2 + 9 * S, on ? 0xffffffffu : INK, s);
    }
  {
    const char* lab[4] = {g_kb_shift ? "Shift (on)" : "Shift", "Space", "Delete", "OK"};
    const char* cap[4] = {last_pad ? "X" : "", last_pad ? "Y" : "", last_pad ? "B" : "", last_pad ? "+" : "Enter"};
    float bw4 = (w - 2 * pad - 3 * gap) / 4, yy = ky + KB_BOTTOM * (kh + gap);
    for(int k = 0; k < 4; k++) {
      int on = (last_pad || g_mouse) && g_kb_row == KB_BOTTOM && g_kb_col * 4 / KB_COLS == k;
      float kx = px + k * (bw4 + gap);
      hit(kx, yy, kx + bw4, yy + kh, H_KBOT, k, 0);
      uint32_t fill = k == 3 ? (on ? RED_HI : RED) : k == 0 && g_kb_shift ? 0xff4a4a52u : on ? 0xff3a3a40u : 0xff222226u;
      if(on) rrect(kx - 3 * S, yy - 3 * S, bw4 + 6 * S, kh + 6 * S, 13 * S, k == 3 ? 0x99ffffffu : 0x99dc1f26u);
      rrect(kx, yy, bw4, kh, 10 * S, fill);
      float lw = text_w(F_BOLD, 18 * S, lab[k]), cw = *cap[k] ? text_w(F_BOLD, 13 * S, cap[k]) + 26 * S : 0,
            sx = kx + (bw4 - lw - cw) / 2;
      text(F_BOLD, 18 * S, sx, yy + kh / 2 + 7 * S, 0xffffffffu, lab[k]);
      if(*cap[k]) {
        float cx = sx + lw + 12 * S, ch = 22 * S, cww = text_w(F_BOLD, 13 * S, cap[k]) + 12 * S;
        if(cww < ch) cww = ch;
        rrect(cx, yy + kh / 2 - ch / 2, cww, ch, last_pad && k < 3 ? ch / 2 : 5 * S, 0x40ffffffu);
        text_c(F_BOLD, 13 * S, cx + cww / 2, yy + kh / 2 + 5 * S, 0xffffffffu, cap[k]);
      }
    }
  }
  float hy = y + h - 22 * S;
  float hx = px;
  if(last_pad) {
    hx += hint(hx, hy, "A", 1, "Type");
    hx += hint(hx, hy, "L R", 0, "Move");
    hx += hint(hx, hy, "-", 1, "Cancel");
  } else {
    hx += hint(hx, hy, "Enter", 0, "OK");
    hx += hint(hx, hy, "Esc", 0, "Cancel");
    hx += hint(hx, hy, "<>", 0, "Move");
    text(F_MED, 15 * S, hx, hy, MUTED, "or use a controller");
  }
}

#include "overlay_looks.h"

/* ------------------------------------------------------------------ the present thread's side */
static void frame_time(uint64_t now) {
  if(g_ft_reset) {
    g_ft_reset = 0;
    g_ft_n = 0;
    g_last_game_ns = 0;
  }
  if(g_last_game_ns) {
    float ms = (float)((now - g_last_game_ns) / 1e6);
    if(ms < 1000) {
      /* b27: a hitch is a frame over twice the usual (the mean shown, twice a second) and over 25 ms */
      if(ms > 25 && g_ms_shown > 0 && ms > 2 * g_ms_shown) {
        g_hitch_t[g_hitch_i] = now;
        g_hitch_ms[g_hitch_i] = ms;
        g_hitch_i = (g_hitch_i + 1) % HITCH_N;
      }
      g_ft[g_ft_i] = ms;
      g_ft_t[g_ft_i] = now;
      g_ft_i = (g_ft_i + 1) % FT_N;
      if(g_ft_n < FT_N) g_ft_n++;
    }
  }
  g_last_game_ns = now;
}
static int stats_update(uint64_t now) { /* twice a second: FPS over the last second, mean frame time, the 1% low */
  if(now - g_fps_at < 500000000ull) return 0;
  g_fps_at = now;
  int n = 0;
  float sum = 0, worst[FT_N];
  int nw = 0;
  for(int i = 0; i < g_ft_n; i++) {
    int k = (g_ft_i - 1 - i + FT_N) % FT_N;
    if(now - g_ft_t[k] > 1000000000ull) break;
    n++;
    sum += g_ft[k];
  }
  for(int i = 0; i < g_ft_n && i < 200; i++) worst[nw++] = g_ft[(g_ft_i - 1 - i + FT_N) % FT_N];
  float mx = 0;
  for(int k = 0; k < nw && k < (nw + 99) / 100; k++) {
    int bi = -1;
    float bv = -1;
    for(int i = 0; i < nw; i++)
      if(worst[i] > bv) {
        bv = worst[i];
        bi = i;
      }
    if(bi >= 0) {
      mx = bv;
      worst[bi] = -1;
    }
  }
  g_fps_shown = sum > 0 ? 1000.f * n / sum : 0;
  g_ms_shown = n ? sum / n : 0;
  g_low_shown = mx > 0 ? 1000.f / mx : 0;
  if(g_last_game_ns && now - g_last_game_ns > 1000000000ull) {
    g_fps_shown = 0;
  }
  return 1;
}

static unsigned g_drawn_rev;
static int g_drawn_mode = M_NONE, g_drawn_fps = 0;
static int g_caret_on;
static uint64_t g_caret_at;
static int g_toast_shown;

/* b44: the menu's Bluetooth side, about four times a second while the menu is up (swr_ovl_needs_present: the present thread asks every
   8 ms while the game is held; the first version polled from the drawing, which only runs when something changed, so the module took
   the silent page for a closed one after 6 s and ended its search) and with every drawn frame (now = 1), which is also where a page
   left by any way (Back, Resume, the menu closing by itself) ends its search */
static void bt_tick(int now_) {
  static uint64_t next;
  if(!bt_switch()) return;
  uint64_t now = plat_ns();
  if(!now_ && now < next) return;
  next = now + 250000000ull;
  lk();
  int menu = g_mode == M_MENU;
  if(menu) { /* the Players page's row: there once Bluetooth has answered (the first answer comes some milliseconds after the ask) */
    int r[ROWS_MAX], was = rows(OVL_PAGE_PLAYERS, r), a = bt_available();
    if(a != g_bt_avail) {
      g_bt_avail = a;
      if(g_sel[OVL_PAGE_PLAYERS] == was - 1) g_sel[OVL_PAGE_PLAYERS] = rows(OVL_PAGE_PLAYERS, r) - 1; /* on Back: stays on Back */
      changed();
    }
  }
  if(menu && g_page == OVL_PAGE_PAIR) {
    g_bt_page = 1;
    if(g_bt_ask[0] && (g_sel[OVL_PAGE_PAIR] != g_bt_ask_sel || now > g_bt_ask_until)) {
      g_bt_ask[0] = 0;
      changed();
    }
    if(bt_poll()) {
      char m[BT_MSG_LEN];
      int bad = 0;
      bt_snap();
      bt_message(m, sizeof m, &bad);
      if(m[0] && strcmp(m, g_bt_msg)) toast_for(m, 5000000000ull);
      snprintf(g_bt_msg, sizeof g_bt_msg, "%s", m);
      int r[ROWS_MAX], n = rows(OVL_PAGE_PAIR, r);
      if(g_sel[OVL_PAGE_PAIR] >= n) g_sel[OVL_PAGE_PAIR] = n - 1;
      /* the list moved under a question: the row may be another controller's now, so the question is off */
      if(g_bt_ask[0] && (g_bt_ask_sel >= g_bt_n || strcmp(g_bt[g_bt_ask_sel].address, g_bt_ask))) g_bt_ask[0] = 0;
      changed();
    }
  } else if(g_bt_page) {
    g_bt_page = 0;
    g_bt_ask[0] = 0;
    bt_close();
    LOG("overlay: Add a controller page left (Bluetooth search off)\n");
  }
  ulk();
}

int swr_ovl_compose(int w, int h, int game_frame, swr_ovl_frame* f) {
  memset(f, 0, sizeof *f);
  if(!g_enabled) return 0;
  g_ready = 1;
  bt_tick(1); /* (before the early return below: a page left with nothing more to draw still ends its search here) */
  uint64_t now = plat_ns();
  if(game_frame) {
    frame_time(now);
    first_play_note(now);
    {
      static int told; /* cheats on at start: said once, a few seconds in */
      static uint64_t t0;
      if(!t0) t0 = now;
      if(!told && now - t0 > 4000000000ull && g_mode == M_NONE) {
        told = 1;
        if(cheats_any_on()) toast_for("Cheats are on", 4000000000ull);
      }
    }
  }
  if(g_shot_in && game_frame && !--g_shot_in) {
    backend_screenshot();
    toast("Screenshot saved");
  }
  int mode = g_mode, fps = g_fps_mode, toast_on = g_toast_until > now;
  if(mode == M_NONE && !fps && !toast_on && g_drawn.x1 <= g_drawn.x0 && g_drawn_mode == M_NONE && !g_toast_shown)
    return 0; /* nothing shown, nothing left on the canvas */
  if(w != CW || h != CH || !C) {
    free(C);
    C = (uint32_t*)calloc((size_t)w * h, 4);
    if(!C) {
      CW = CH = 0;
      return 0;
    }
    CW = w;
    CH = h;
    g_drawn = (rect){0, 0, 0, 0};
    g_dirty = (rect){0, 0, w, h};
    g_drawn_rev = 0;
  }
  S = CH / 1080.f;
  if(S < .6f) S = .6f;
  if(CW < 900 * S) S = CW / 900.f;
  fonts_init();
  int redraw = g_drawn_rev != g_rev || mode != g_drawn_mode || fps != g_drawn_fps || toast_on != g_toast_shown;
  if(fps && mode == M_NONE && stats_update(now)) redraw = 1; /* frozen while paused: the last numbers of play stay */
  if(fps == 2 && game_frame) redraw = 1;
  float fade = 1;
  if(mode != M_NONE) {
    uint64_t el = now - g_open_ns;
    fade = el >= 160000000ull ? 1 : el / 160e6f;
    if(fade < 1) redraw = 1;
    if(mode == M_MENU && lk_moving(now)) redraw = 1;
  }
  if(mode == M_KEYS && now >= g_caret_at) {
    g_caret_on = !g_caret_on;
    g_caret_at = now + 530000000ull;
    redraw = 1;
  }
  if(redraw) {
    unsigned rev = __atomic_load_n(&g_rev, __ATOMIC_ACQUIRE);
    /* clear what was drawn last time, draw again, upload both */
    rect old = g_drawn;
    for(int y = old.y0; y < old.y1; y++) memset(C + (size_t)y * CW + old.x0, 0, (size_t)(old.x1 - old.x0) * 4);
    g_drawn = (rect){0, 0, 0, 0};
    g_nhit_new = 0;
    lk();
    int page = g_page, sel = g_sel[g_page], pad = g_last_pad;
    ulk();
    float ease = 1 - (1 - fade) * (1 - fade);
    if(fps) draw_fps(fps);
    g_hit_slant_new = 0;
    if(lk_id()) g_lk_style = 1;
    if(mode == M_MENU && lk_id()) {
      if(page == OVL_PAGE_CONTROLS) lk();
      draw_look(page, sel, pad, now);
      if(page == OVL_PAGE_CONTROLS) ulk();
    } else if(mode == M_MENU) {
      if(page == OVL_PAGE_CONTROLS) {
        lk();
        draw_menu(page, sel, pad, ease);
        ulk();
      } else
        draw_menu(page, sel, pad, ease);
    } else if(mode == M_KEYS) {
      lk();
      draw_keys(pad, ease, g_caret_on);
      ulk();
    }
    if(toast_on) {
      float tw = text_w(F_MED, 16 * S, g_toast) + 48 * S, tx = (CW - tw) / 2, ty = CH - 120 * S;
      if(mode != M_NONE) {
        ty = g_card_y1 + 14 * S;
        if(ty + 44 * S > CH - 6 * S) ty = g_card_y0 - 58 * S;
        if(ty < 6 * S) ty = g_card_y1 - 52 * S;
      }
      rrect(tx, ty, tw, 44 * S, 22 * S, 0xe0141416u);
      rrect(tx + 16 * S, ty + 18 * S, 8 * S, 8 * S, 4 * S, g_toast_warn ? AMBER : GREEN);
      text(F_MED, 16 * S, tx + 32 * S, ty + 28 * S, INK, g_toast);
    }
    g_lk_style = 0;
    lk();
    g_hit_slant = g_hit_slant_new;
    memcpy(g_hit, g_hit_new, sizeof(Hit) * (size_t)g_nhit_new);
    g_nhit = g_nhit_new;
    ulk();
    r_add(&g_dirty, old.x0, old.y0, old.x1, old.y1);
    r_add(&g_dirty, g_drawn.x0, g_drawn.y0, g_drawn.x1, g_drawn.y1);
    g_drawn_rev = rev;
    g_drawn_mode = mode;
    g_drawn_fps = fps;
    g_toast_shown = toast_on;
  }
  f->px = C;
  f->w = CW;
  f->h = CH;
  f->stride = CW;
  f->x0 = g_dirty.x0;
  f->y0 = g_dirty.y0;
  f->x1 = g_dirty.x1;
  f->y1 = g_dirty.y1;
  g_dirty = (rect){0, 0, 0, 0};
  f->draw = g_drawn.x1 > g_drawn.x0 || mode != M_NONE;
  f->dim = mode == M_MENU ? .62f * fade : mode == M_KEYS ? .5f * fade : 0;
  f->alpha = mode != M_NONE ? (fade < 1 ? .35f + .65f * fade : 1) : 1;
  if(mode == M_MENU && lk_id()) { /* a look paints its own darkness; Clean moves the game's picture into its window */
    f->dim = 0;
    f->alpha = fade;
    f->shift = g_lk_shift;
    memcpy(f->glass, g_lk_glass, sizeof f->glass);
  }
  return f->draw || f->x1 > f->x0;
}

void swr_ovl_no_glass(void) {
  g_lk_noglass = 1;
  changed();
}
int swr_ovl_needs_present(void) {
  if(!g_enabled || g_mode == M_NONE) return 0;
  bt_tick(0);
  uint64_t now = plat_ns();
  return g_drawn_rev != g_rev || g_mode != g_drawn_mode || now - g_open_ns < 200000000ull || (g_mode == M_MENU && lk_moving(now)) ||
         (g_mode == M_KEYS && now >= g_caret_at);
}
int swr_ovl_wait_ms(void) {
  return g_enabled && (g_mode != M_NONE || g_shot_in) ? 8 : 100;
}
