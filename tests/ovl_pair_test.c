/* b44: the pause menu's Add a controller page, offline, with a made-up Bluetooth module (no bus, no adapter, nothing paired or
   forgotten). overlay.c is compiled into this file, so its rows and presses are called directly.
     gcc -std=gnu11 -O1 -g -DOVL_TEST -Itests/ovl_stubs -Iruntime -o /tmp/ovl_pair_test tests/ovl_pair_test.c -lm -lpthread
   What it holds (the defects of the first hidden test, 2026-12-14):
     - the page goes on asking the module while the game is held and nothing changes on screen (it took a silent page for a closed one)
     - the Players page gets its row once Bluetooth has answered, without another key press
     - a paired controller is only ever connected by a press, also when the search sees it; Pair again (which forgets it) needs a
       refused connect first and then a second press on the same row, and moving away, a changed list or 8 s take the question back */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
uint64_t test_now = 5000000000ull;
volatile int g_quit;
int g_opt_fps = 0;
#include "../runtime/overlay.c"

/* ---- the made-up module */
static bt_device F[8];
static int Fn, Favail, Fgen = 1, Fseen_gen, n_open, n_close, n_poll;
static char calls[512];
static void called(const char* what, const char* path) { snprintf(calls + strlen(calls), sizeof calls - strlen(calls), "%s:%s ", what, path); }
int bt_available(void) { return Favail; }
void bt_open(void) { n_open++; }
void bt_close(void) { n_close++; }
int bt_poll(void) { n_poll++; int r = Fgen != Fseen_gen; Fseen_gen = Fgen; return r; }
int bt_devices(bt_device* out, int max) { int n = Fn < max ? Fn : max; memcpy(out, F, sizeof *out * (size_t)n); return n; }
void bt_message(char* buf, size_t n, int* bad) { if(n) buf[0] = 0; if(bad) *bad = 0; }
void bt_pair(const char* p) { called("pair", p); }
void bt_connect(const char* p) { called("connect", p); }
void bt_disconnect(const char* p) { called("disconnect", p); }
void bt_repair(const char* p) { called("repair", p); }
void bt_forget(const char* p) { called("forget", p); }

static int fails;
#define CHECK(c) do { if(!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while(0)
static void dev(int i, const char* name, const char* addr, int paired, int connected, int seen, int refused) {
  memset(&F[i], 0, sizeof F[i]);
  snprintf(F[i].name, sizeof F[i].name, "%s", name);
  snprintf(F[i].address, sizeof F[i].address, "%s", addr);
  snprintf(F[i].path, sizeof F[i].path, "/org/bluez/hci0/dev_%d", i);
  F[i].paired = paired, F[i].connected = connected, F[i].seen = seen, F[i].refused = refused;
  F[i].wants_pair = paired && !connected && seen;
  Fgen++;
}
static void tick(double seconds) { /* the held game: the present thread asks every 8 ms, nothing is drawn */
  for(double t = 0; t < seconds; t += .008) { test_now += 8000000ull; swr_ovl_needs_present(); }
}
static int has(int page, int row) { int r[ROWS_MAX], n = rows(page, r); for(int i = 0; i < n; i++) if(r[i] == row) return 1; return 0; }
static const char* val(int i) { static char b[64]; const char* v = row_value(R_BT0 + i, b, sizeof b); return v ? v : ""; }
static void press(int i) { g_sel[OVL_PAGE_PAIR] = i; calls[0] = 0; row_activate(R_BT0 + i, 0); }

int main(void) {
  setenv("SWR_BT_PAIR", "1", 1);
  ovl_init("Test game");
  swr_ovl_frame f;
  swr_ovl_compose(1920, 1080, 1, &f);
  ovl_menu(0);
  g_page = OVL_PAGE_PLAYERS;
  /* the Players page before Bluetooth answered, then after: the row comes by itself, and a selection on Back stays on Back */
  int r[ROWS_MAX], n = rows(OVL_PAGE_PLAYERS, r);
  CHECK(!has(OVL_PAGE_PLAYERS, R_PAIR));
  g_sel[OVL_PAGE_PLAYERS] = n - 1;
  unsigned rev = g_rev;
  Favail = 1;
  tick(.5);
  CHECK(has(OVL_PAGE_PLAYERS, R_PAIR));
  CHECK(g_rev != rev);
  n = rows(OVL_PAGE_PLAYERS, r);
  CHECK(r[g_sel[OVL_PAGE_PLAYERS]] == R_BACK);
  CHECK(n_open == 0 && n_poll == 0); /* nothing searches before the page is opened */

  /* the page: opened once, asked the whole time it shows with nothing changing (10 s; the module gives up after 6 s of silence) */
  dev(0, "Pro Controller", "AA:00:00:00:00:01", 1, 1, 0, 0);
  dev(1, "Joy-Con (R)", "AA:00:00:00:00:02", 1, 0, 1, 0); /* paired, asleep, and the search sees it: the case that lost its pairing */
  dev(2, "8BitDo Pro 3", "AA:00:00:00:00:03", 0, 0, 1, 0);
  Fn = 3;
  row_activate(R_PAIR, 0);
  CHECK(g_page == OVL_PAGE_PAIR && n_open == 1);
  int p0 = n_poll;
  uint64_t t0 = test_now, worst = 0, last = test_now;
  for(int i = 0; i < 1250; i++) {
    test_now += 8000000ull;
    int before = n_poll;
    swr_ovl_needs_present();
    if(n_poll != before) { if(test_now - last > worst) worst = test_now - last; last = test_now; }
  }
  printf("  held 10 s: %d polls, longest gap %.2f s\n", n_poll - p0, (double)worst / 1e9);
  CHECK(test_now - t0 >= 9900000000ull && n_poll - p0 >= 30 && worst < 1000000000ull);
  CHECK(g_bt_n == 3 && n_close == 0);

  /* a press does what is safe: connected -> disconnect, paired -> connect (also when seen), new -> pair. Never repair, never forget */
  CHECK(!strcmp(val(0), "Connected") && !strcmp(val(1), "Paired, not connected") && !strcmp(val(2), "Ready to pair"));
  press(1); CHECK(!strcmp(calls, "connect:/org/bluez/hci0/dev_1 "));
  press(1); CHECK(!strcmp(calls, "connect:/org/bluez/hci0/dev_1 ")); /* a second press: still only a connect */
  press(2); CHECK(!strcmp(calls, "pair:/org/bluez/hci0/dev_2 "));
  press(0); CHECK(!strcmp(calls, "disconnect:/org/bluez/hci0/dev_0 "));

  /* it refused the connect: Pair again is offered, the first press only asks */
  dev(1, "Joy-Con (R)", "AA:00:00:00:00:02", 1, 0, 1, 1);
  tick(.5);
  CHECK(!strcmp(val(1), "Pair again\xe2\x80\xa6"));
  press(1); CHECK(!calls[0] && !strcmp(val(1), "Press again to confirm"));
  /* moving away takes the question back */
  g_sel[OVL_PAGE_PAIR] = 2; tick(.5);
  CHECK(!strcmp(val(1), "Pair again\xe2\x80\xa6"));
  press(2); CHECK(!strcmp(calls, "pair:/org/bluez/hci0/dev_2 ")); /* (and the other row's press was its own action) */
  /* so does waiting */
  press(1); CHECK(!calls[0] && !strcmp(val(1), "Press again to confirm"));
  tick(9);
  CHECK(!strcmp(val(1), "Pair again\xe2\x80\xa6"));
  /* so does the list moving under it: the row is another controller's now */
  press(1); CHECK(!calls[0] && !strcmp(val(1), "Press again to confirm"));
  bt_device keep = F[1]; F[1] = F[2]; F[2] = keep; Fgen++;
  tick(.5);
  CHECK(!g_bt_ask[0]);
  press(1); CHECK(!strcmp(calls, "pair:/org/bluez/hci0/dev_2 ")); /* row 1 is the 8BitDo now: paired, never repaired */
  keep = F[1]; F[1] = F[2]; F[2] = keep; Fgen++;
  tick(.5);
  /* the question, then yes on the same row: now, and only now, it is paired again */
  press(1); CHECK(!calls[0]);
  tick(1);
  g_sel[OVL_PAGE_PAIR] = 1; calls[0] = 0; row_activate(R_BT0 + 1, 0);
  CHECK(!strcmp(calls, "repair:/org/bluez/hci0/dev_1 "));
  press(1); CHECK(!calls[0]); /* (and the next press asks afresh) */
  CHECK(!strstr(calls, "forget"));

  /* leaving the page ends the search: by Back while held, and seen at the next drawn frame */
  menu_back(0);
  CHECK(g_page == OVL_PAGE_PLAYERS);
  tick(.5);
  CHECK(n_close == 1 && !g_bt_ask[0]);
  /* and the menu closing with the page open */
  row_activate(R_PAIR, 0);
  tick(.5);
  menu_close(0);
  test_now += 16000000ull;
  swr_ovl_compose(1920, 1080, 1, &f);
  CHECK(n_close == 2 && n_open == 2);

  printf(fails ? "FAILED (%d)\n" : "pass (0 failed)\n", fails);
  return fails != 0;
}
