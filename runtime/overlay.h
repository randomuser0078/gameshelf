/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the GNU Affero General Public License v3.0, see LICENSE.txt and NOTICE.txt.
   Forks and derived works have to keep the credit to SwitchRecomp by MZ Labs and the startup screen. */
/* The in-game overlay (overlay.c, 2026-12-06): an FPS counter, a pause menu and a keyboard for the game's text prompts, drawn over
   the game's picture by the Vulkan present (runtime/nvn/vk/vk_present.c). Only with renderer=vulkan; elsewhere every call below
   says "not here" and the old behaviour stays (Esc quits, the zenity text box). ini overlay=0 turns it off. */
#ifndef SWR_OVERLAY_H
#define SWR_OVERLAY_H
#include <stdint.h>

/* keys the overlay understands, from the backend (the backend maps its own key codes) */
enum {
  OVK_NONE,
  OVK_UP,
  OVK_DOWN,
  OVK_LEFT,
  OVK_RIGHT,
  OVK_ENTER,
  OVK_ESC,
  OVK_BACK,
  OVK_DEL,
  OVK_TAB,
  OVK_HOME,
  OVK_END,
  OVK_SHIFT
};
enum { OVL_PAGE_MAIN, OVL_PAGE_SETTINGS, OVL_PAGE_CONTROLS, OVL_PAGE_QUIT, OVL_PAGE_PLAYERS, OVL_PAGE_AV, OVL_PAGE_TUNE, OVL_PAGE_PAIR, OVL_PAGE_CHEATS, OVL_PAGE_CHEATPICK, OVL_PAGE_CASK, OVL_PAGE_INPUT, OVL_PAGE_KBM, OVL_PAGE_TIP, OVL_PAGES };

/* main.c */
void ovl_init(const char* title);
void ovl_ini(const char* key, const char* value);   /* overlay, overlay_fps */
/* backend (main thread unless said) */
int ovl_ready(void);                          /* the Vulkan present draws the overlay */
int ovl_modal(void);                          /* the pause menu or the keyboard is open: the game gets no input */
int ovl_paused(void);                         /* the game is held (pause menu) or waits for text (keyboard) */
#define OVL_HAS_TIP 1
void ovl_tip_skate(void);                      /* any thread: the game reads the Joy-Con 2 mouse and the player has none: the "how to play" page opens once */
void ovl_menu(int page);                       /* open the pause menu on a page (Esc: main, F1: controls) */
void ovl_fps_cycle(void);                      /* F6: off, FPS, FPS + frame graph */
int ovl_key(int key, uint32_t ch);            /* a key press: key = OVK_*, or OVK_NONE with ch = a typed character. 1 = taken */
void ovl_pad(uint64_t* b, int32_t* lx, int32_t* ly, int32_t* rx,
             int32_t* ry);   /* after each poll: while modal the pad drives it, the game gets nothing */
void ovl_home(void);                           /* the controller's Home / Guide button (any thread) */
void ovl_home_seat(int seat);                  /* the same, from that player's controller: the menu's header shows its battery */
/* pausing by itself (b22, 2026-12-10). The backend reports, the overlay decides (ini pause_on_disconnect, default on;
   pause_on_focus_loss, default off) and opens the menu from ovl_pad, on the main thread:
   ovl_controller(0): the controller in use went away (the backend only says so for one that was used and connected for a while);
   paused after a 3 s grace, so a pad that drops out and comes straight back does not stop the game. ovl_controller(1): one connected.
   ovl_focus(0 / 1): the window lost / got the keyboard focus; paused after 0.5 s out of focus (a focus flicker is no pause). Any thread */
void ovl_controller(int connected);
void ovl_focus(int focused);
/* the mouse while the overlay is open (2026-12-09): x, y in window pixels of a ww x wh window; button 0 = a move, 1 left, 2 middle, 3 right,
   4 / 5 the wheel up / down (X11 numbers); down = pressed */
void ovl_mouse(int x, int y, int ww, int wh, int button, int down);
/* rebinding on the Controls page: 1 while it waits for a key (the backend then hands every key press to ovl_capture_key, by its key_map
   name), 2 while it waits for a controller button (read through backend_pad_physical) */
int ovl_capturing(void);
void ovl_capture_key(const char* name);
/* plat_text_input (the game's thread): the in-game keyboard. Returns the length typed, -1 = keep the default, -2 = no overlay here */
int ovl_text_input(const uint16_t* def, uint16_t* out, int max);

/* the backend's side, for the menu (weak defaults in overlay.c) */
int backend_fullscreen_get(void);
void backend_fullscreen_set(int on);
int backend_mouse_mode_get(void);
void backend_mouse_mode_set(int on);
int backend_mouse_sens_get(void); /* percent, 10..500; -1: not in this backend */
void backend_mouse_sens_set(int percent);
int backend_mouse_invert_get(void); /* bit 0 left / right, bit 1 up / down; -1: not in this backend */
void backend_mouse_invert_set(int bits);
void backend_screenshot(void);
void backend_overlay_opened(void); /* let the mouse go, forget held keys */
void backend_ini(const char* key, const char* value); /* a setting changed now (key_map, button_map: the tables are rebuilt) */
int backend_key_rebind(void); /* 1: keys are named as key_map names them (X11), so the Controls page can rebind them */
uint64_t
backend_pad_physical(void); /* the controller's buttons by position (pad_layout.h bits, extras at 48+), before the layout */
void ini_copy(const char* key, const char* def, char* out, int n); /* main.c: a setting's current value */
/* the Players page (b25, local multiplayer; weak defaults in overlay.c: -1 / nothing = no Players page). Seats 0..3 = players 1..4 */
int backend_players_max(void);                     /* max_players: how many controllers play (1..4) */
void backend_players_max_set(int n);
int backend_keyboard_player(void);                 /* keyboard_player: 0 = off, 1..4 */
void backend_keyboard_player_set(int p);
int backend_player_name(int seat, char* out, int n); /* 1 + the controller's name when one sits there */
/* 1 + the battery of the seat's controller when the kernel knows it (Bluetooth): percent 0..100, on a charger, running low */
int backend_pad_battery(int seat, int* percent, int* charging, int* low);
void backend_player_claim(int seat);               /* the next controller to press a button moves to this seat (-1: stop waiting) */
int backend_player_claiming(void);                 /* still waiting: seat + 1, else 0 */
/* b39: Joy-Cons in pairs or one per player, switched while the game runs (weak defaults in overlay.c: -1 = no Joy-Cons row) */
int backend_joycons_get(void);                     /* -1 no Joy-Con connected, 1 in pairs, 0 one per player */
void backend_joycons_set(int paired);
int backend_joycons_busy(void);                    /* 1 while SDL forms them again */
int ovl_players_prompt(int min_players);           /* the game's thread: the Players page until the menu closes (1), 0 = not shown */
/* the Controller tuning page (b24; weak defaults in overlay.c: 0 = no controller, no page). PadTune: pad_tune.h */
#include "pad_tune.h"
int backend_tune_get(int seat, PadTune* out);      /* 1 + the seat's controller's tuning when one sits there */
void backend_tune_set(int seat, const PadTune* t); /* t->id must be the seat's controller (as backend_tune_get gave it) */
int backend_tune_motion(int seat);                 /* 1: that controller has motion sensors */
void backend_tune_rumble_test(int seat);           /* a short rumble at the controller's strength */
int backend_tune_live(int seat, int32_t ax[6], uint64_t* pb); /* its raw sticks / triggers (SDL: y down) and buttons by position */
int backend_tune_s2(int seat); /* 1: the Joy-Con in the seat is a Switch 2 one (drawn as such) */
int backend_tune_kind(int seat, uint32_t* xheld); /* its type for the live test's drawing ('p' 'x' 's' 'J' 'L' 'R' 'g'), Home / Capture */
/* tests (SWR_OVL_SCRIPT pad2:HEX .. pad4:HEX): buttons for player seat + 1 for one poll, read by the backend */
uint64_t ovl_script_player(int seat);
uint64_t ovl_suppress_seat(int lone, int seat, uint64_t b); /* b without the buttons still held from before a menu closed */

/* the present thread (runtime/nvn/vk/vk_present.c declares these weak: the NVN layer also builds without the runtime) */
typedef struct {
  const uint32_t* px;
  int w, h, stride; /* the whole canvas, premultiplied RGBA8 (R in the low byte), stride in pixels */
  int x0, y0, x1, y1; /* the part changed since the last compose (x1 <= x0: nothing to upload) */
  int draw; /* anything to draw at all */
  float dim, alpha; /* the game picture darkened by dim (0..1); the canvas shown at alpha */
  float shift; /* the game picture moved right by this many pixels (Clean's pause menu; 0 otherwise) */
  float glass[6]; /* Glass's pause menu: the pane the game shows through out of focus (x0, y0, x1, y1, corner radius, blur radius, in pixels); all 0 otherwise */
} swr_ovl_frame;
int swr_ovl_compose(int w, int h, int game_frame, swr_ovl_frame* f);
int swr_ovl_needs_present(void); /* paused and something changed: the present thread shows the last frame again */
int swr_ovl_wait_ms(void); /* how long the present thread may sleep before asking again */
void swr_ovl_hold(void); /* the game's nvnWindowAcquireTexture: waits here while the pause menu is open */
void swr_ovl_no_glass(void); /* the graphics chip could not make the blur: the pane is drawn darker */
int swr_ovl_muted(void); /* audio: silence while paused */
#endif
