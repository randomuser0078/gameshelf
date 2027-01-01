/* the made-up backend, controllers and cheats of ovl_looks_test.c */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "overlay_test_stubs.h"
#include "overlay.h"
#include "bt_pair.h"
int disp = 1, cheat[40];
static int mm = 1, sens = 120, inv, cam, keyp = 1, maxp = 4, joy = 1;
int backend_fullscreen_get(void) { return disp == 2; }
int backend_display_mode_get(void) { return disp; }
void backend_display_mode_set(int m) { disp = m; }
int backend_mouse_mode_get(void) { return mm; }
void backend_mouse_mode_set(int m) { mm = m; }
int backend_mouse_sens_get(void) { return sens; }
void backend_mouse_sens_set(int m) { sens = m; }
int backend_mouse_invert_get(void) { return inv; }
void backend_mouse_invert_set(int m) { inv = m; }
int mcam_get_native(void) { return cam; }
void mcam_set_native(int m) { cam = m; }
int backend_key_rebind(void) { return 1; }
int backend_players_max(void) { return maxp; }
void backend_players_max_set(int m) { maxp = m; }
int backend_keyboard_player(void) { return keyp; }
void backend_keyboard_player_set(int m) { keyp = m; }
int backend_joycons_get(void) { return joy; }
void backend_joycons_set(int m) { joy = m; }
int backend_player_name(int s, char* b, int n) { if(s > 1) return 0; snprintf(b, (size_t)n, "%s", s ? "Xbox Wireless Controller" : "Joy-Cons"); return 1; }
int backend_pad_battery(int s, int* p, int* c, int* l) { (void)s; *p = 64; *c = 0; *l = 0; return 1; }
static PadTune T = {.id = "x", .dz = {21, 15}, .sens = {100, 130}, .rumble = 80, .gyro = 100};
int backend_tune_get(int s, PadTune* o) { if(s) return 0; *o = T; return 1; }
void backend_tune_set(int s, const PadTune* t) { (void)s; T = *t; }
int backend_tune_motion(int s) { (void)s; return 1; }
int backend_tune_live(int s, int32_t ax[6], uint64_t* pb) { (void)s; ax[0] = 20000; ax[1] = -9000; *pb = 1; return 1; }
int backend_tune_kind(int s, uint32_t* x) { (void)s; *x = 0; return 'p'; }
int vkp_modes(void) { return 7; }
int bt_available(void) { return 1; }
int bt_devices(bt_device* o, int max) {
  (void)max;
  memset(o, 0, 2 * sizeof *o);
  strcpy(o[0].name, "Pro Controller"), strcpy(o[0].path, "/a"), strcpy(o[0].address, "AA"), o[0].paired = o[0].connected = 1;
  strcpy(o[1].name, "DualSense Wireless Controller"), strcpy(o[1].path, "/b"), strcpy(o[1].address, "BB"), o[1].seen = 1;
  return 2;
}
int bt_poll(void) { return 1; }
int cheats_enabled(void) { return 1; }
int cheats_rows(void) { return 24; }
const char* cheats_row_label(int i) {
  static const char* L[] = {"PLAYER", "Invincible", "Never run out of magic", "A cheat with a rather long name that has to be cut somewhere", "Jump height", "Get item", "ITEMS", "All songs"};
  static char b[40];
  if(i < 8) return L[i];
  snprintf(b, sizeof b, "Cheat number %d", i);
  return b;
}
int cheats_row_kind(int i) { return i == 0 || i == 6 ? 2 : i == 7 ? 3 : i == 9 ? 1 : 0; }
int cheats_row_is_pick(int i) { return i == 4 || i == 5; }
int cheats_row_searchable(int i) { return i == 5; }
int cheats_row_state(int i) { return cheat[i]; }
const char* cheats_row_value(int i) { return i == 4 ? "Double" : i == 5 ? "Hookshot" : cheat[i] ? "On" : "Off"; }
void cheats_row_change(int i, int d) { (void)d; cheat[i] = !cheat[i]; }
int cheats_found(void) { return 10; }
int cheats_found_scrolls(void) { return 1; }
void cheats_found_pos(int* o, int* w, int* a) { *o = 40; *w = 10; *a = 340; }
const char* cheats_found_label(int k) { static char b[40]; snprintf(b, sizeof b, "Item name %d", k + 41); return b; }
int cheats_found_mark(int k) { return k == 2; }
const char* cheats_found_tag(int k) { return k & 1 ? "Weapon" : NULL; }

void bt_open(void) {}
void bt_close(void) {}
void bt_message(char* b, size_t n, int* bad) { if(n) b[0] = 0; if(bad) *bad = 0; }
void bt_pair(const char* p) { (void)p; }
void bt_connect(const char* p) { (void)p; }
void bt_disconnect(const char* p) { (void)p; }
void bt_repair(const char* p) { (void)p; }
void bt_forget(const char* p) { (void)p; }
