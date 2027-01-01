/* 2026-12-31: the pause menu's looks, offline: every page drawn without a game, made-up settings, controllers, cheats.
     gcc -std=gnu11 -O2 -DOVL_TEST -Itests/ovl_stubs -Iruntime -o /tmp/ovl_looks tests/ovl_looks_test.c tests/ovl_looks_fakes.c -lm -lpthread
     SWR_LOOK=dial SWR_LOOK_ACCENT=#f0a81c /tmp/ovl_looks draw OUTDIR W H     one .rgba a page (float dim, alpha, shift, 0, then pixels)
     SWR_LOOK=dial /tmp/ovl_looks drive                                       the input, checked; time and size of a drawing
   -DOVL_SRC='"/other/overlay.c"': another version, to compare Classic byte for byte */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
uint64_t test_now = 5000000000ull;
volatile int g_quit;
int g_opt_fps = 1;
time_t test_time(time_t* t) { if(t) *t = 1798750920; return 1798750920; }
#define time(x) test_time(x)
#ifndef OVL_SRC
#define OVL_SRC "../runtime/overlay.c"
#endif
#include OVL_SRC
#undef time
extern int disp, cheat[40]; /* ovl_looks_fakes.c */
static int W, H;
static swr_ovl_frame f;
static void settle(void) { for(int i = 0; i < 90; i++) { test_now += 16000000ull; swr_ovl_compose(W, H, 0, &f); if(i > 1 && !swr_ovl_needs_present()) break; } }
static void shot(const char* dir, const char* name) {
  changed();
  settle();
  char p[512];
  snprintf(p, sizeof p, "%s/%s.rgba", dir, name);
  FILE* o = fopen(p, "wb");
  float hdr[4] = {f.dim, f.alpha, 0, 0};
#ifdef R_LOOKS
  hdr[2] = f.shift;
#endif
  fwrite(hdr, 4, 4, o);
  fwrite(f.px, 4, (size_t)W * H, o);
  fclose(o);
}
static void at(int page, int row) {
  int r[ROWS_MAX], n = rows(page, r);
  g_page = page;
  g_sel[page] = 0;
  for(int i = 0; i < n; i++) if(r[i] == row) g_sel[page] = i;
}
static int fails;
#define CHECK(c) ((c) ? (void)0 : (void)(printf("FAIL line %d: %s\n", __LINE__, #c), fails++))
static int cur(void) { int r[ROWS_MAX]; rows(g_page, r); return r[g_sel[g_page]]; }
static void pad(uint64_t b) { int32_t z[4] = {0}; for(int i = 0; i < 2; i++) { uint64_t x = i ? 0 : b; test_now += 16000000ull; ovl_pad(&x, z, z + 1, z + 2, z + 3); } settle(); }
static Hit* area(int kind, int row) { int r[ROWS_MAX]; rows(g_page, r); for(int i = g_nhit - 1; i >= 0; i--) if(g_hit[i].kind == kind && r[g_hit[i].a] == row) return &g_hit[i]; return NULL; }
static void click(int kind, int row, int button) {
  Hit* h = area(kind, row);
  if(!h) { printf("FAIL no area for kind %d row %d\n", kind, row); fails++; return; }
  float x = (fmaxf(h->x0, 0) + fminf(h->x1, (float)W)) / 2, y = (h->y0 + h->y1) / 2;
#ifdef R_LOOKS
  if(g_hit_slant) { float a = x - W * .5f, b = y - H * .5f; x = W * .5f + a * LK_COS + b * LK_SIN; y = H * .5f - a * LK_SIN + b * LK_COS; }
#endif
  ovl_mouse((int)x, (int)y, W, H, button, 1);
  settle();
}
int main(int argc, char** argv) {
  const char *mode = argc > 1 ? argv[1] : "drive", *dir = argc > 2 ? argv[2] : ".";
  W = argc > 3 ? atoi(argv[3]) : 1920, H = argc > 4 ? atoi(argv[4]) : 1080;
  setenv("SWR_BT_PAIR", "1", 1);
  ovl_init("Donkey Kong Bananza");
  g_volume = 70;
  swr_ovl_compose(W, H, 1, &f);
  swr_ovl_needs_present();
  ovl_menu(0);
  test_now += 754000000000ull;
  settle();
  if(!strcmp(mode, "draw")) {
    static const struct { const char* n; int page, row; } P[] = {{"main", OVL_PAGE_MAIN, R_RESUME}, {"main-restart", OVL_PAGE_MAIN, R_RESTART}, {"av-volume", OVL_PAGE_AV, R_VOL},
      {"av-display", OVL_PAGE_AV, R_DISPLAY}, {"av-back", OVL_PAGE_AV, R_BACK}, {"settings", OVL_PAGE_SETTINGS, R_PAUSE_PAD}, {"input", OVL_PAGE_INPUT, R_PADPAGE}, {"kbm", OVL_PAGE_KBM, R_MSENS},
      {"players", OVL_PAGE_PLAYERS, R_PL0}, {"players-joy", OVL_PAGE_PLAYERS, R_JOYC}, {"pair", OVL_PAGE_PAIR, R_BT0}, {"tune", OVL_PAGE_TUNE, R_TDZL}, {"tune-gyro", OVL_PAGE_TUNE, R_TGY},
      {"cheats", OVL_PAGE_CHEATS, R_CH0 + 1}, {"cheats-long", OVL_PAGE_CHEATS, R_CH0 + 3}, {"cheats-end", OVL_PAGE_CHEATS, R_CH0 + 20}, {"pick", OVL_PAGE_CHEATPICK, R_CH0 + 2}, {"quit", OVL_PAGE_QUIT, R_QUIT_NO},
      {"quit-yes", OVL_PAGE_QUIT, R_QUIT_YES}, {"cask", OVL_PAGE_CASK, R_CASK_YES}, {"controls", OVL_PAGE_CONTROLS, R_CBIND + 2}, {"controls-pad", OVL_PAGE_CONTROLS, R_CBIND + 1}};
    for(unsigned i = 0; i < sizeof P / sizeof *P; i++) {
      g_ccol = !strcmp(P[i].n, "controls-pad");
      if(argc > 5 && !strstr(argv[5], P[i].n)) continue;
      at(P[i].page, P[i].row);
      if(P[i].page == OVL_PAGE_PAIR) { shot(dir, P[i].n); at(P[i].page, R_BT0 + 1); }
      shot(dir, P[i].n);
    }
    at(OVL_PAGE_AV, R_VOL), g_last_pad = 1, shot(dir, "av-pad"), g_last_pad = 0;
    at(OVL_PAGE_AV, R_DISPLAY), g_mouse = 1, shot(dir, "av-mouse"), g_mouse = 0;
    at(OVL_PAGE_TUNE, R_TLIVE), g_tlive = 1, shot(dir, "live"), g_tlive = 0;
    at(OVL_PAGE_MAIN, R_RESUME), g_why = WHY_PAD, shot(dir, "lost"), g_why = 0;
    toast("Screenshot saved"), shot(dir, "toast");
#ifdef OVL_HAS_TIP
    if(argc <= 5 || strstr(argv[5], "tip")) at(OVL_PAGE_TIP, R_TIP_OK), shot(dir, "tip"); /* (last: the pages before it are drawn as they were before it was there) */
#endif
    menu_close(0);
    test_now += 9000000000ull;
    settle();
    CHECK(!f.draw && !swr_ovl_compose(W, H, 1, &f)); /* closed: nothing goes over the game any more, and nothing is left on the canvas */
    for(int i = 0; i < W * H; i++) if(C[i]) { CHECK(!"canvas left dirty"); break; }
    g_mode = M_KEYS, g_kb_max = 12, g_open_ns = test_now, shot(dir, "keys");
    g_mode = M_NONE, g_fps_mode = 4, shot(dir, "fps");
    return fails;
  }
  /* the same presses in every look */
  int look = argc > 5 || getenv("SWR_LOOK") != NULL;
  at(OVL_PAGE_MAIN, R_RESUME), changed(), settle();
  pad(PB(15)), CHECK(cur() == R_INPUT);
  pad(PB(13)), pad(PB(13)), CHECK(cur() == R_QUIT);
  pad(PB(0)), CHECK(g_page == OVL_PAGE_QUIT && cur() == R_QUIT_NO);
  if(look) pad(PB(15)); else pad(PB(14));
  CHECK(cur() == R_QUIT_YES);
  pad(PB(12)), CHECK(cur() == R_QUIT_NO);
  pad(PB(1)), CHECK(g_page == OVL_PAGE_MAIN);
  at(OVL_PAGE_MAIN, R_RESUME), changed(), settle();
  click(H_ROW, R_AV, 1), CHECK(g_page == OVL_PAGE_AV);
  at(OVL_PAGE_AV, R_VOL), changed(), settle();
  pad(PB(14)), CHECK(g_volume == 80);
  pad(PB(15)), CHECK(cur() == R_MUTE);
  if(look) {
    ovl_mouse(5, 5, W, H, 0, 0), settle();
    CHECK(cur() == R_MUTE);
    click(H_ROW, R_DISPLAY, 1), CHECK(cur() == R_DISPLAY && disp == 1); /* the first click chooses, the second changes */
    click(H_INC, R_DISPLAY, 1), CHECK(disp == 0);
    click(H_DEC, R_DISPLAY, 1), CHECK(disp == 1);
    click(H_ROW, R_DISPLAY, 1), CHECK(disp != 1);
  }
  for(int i = 0; i < 30; i++) ovl_mouse(9, 9, W, H, 5, 1), settle();
  CHECK(cur() == R_BACK);
  for(int i = 0; i < 30; i++) ovl_mouse(9, 9, W, H, 4, 1), settle();
  if(look) CHECK(cur() == R_VOL);
  CHECK(!swr_ovl_needs_present()); /* nothing moves: nothing is drawn or shown again */
  ovl_mouse(9, 9, W, H, 3, 1), CHECK(g_page == OVL_PAGE_MAIN);
#ifdef OVL_HAS_TIP
  at(OVL_PAGE_TIP, R_TIP_OK), changed(), settle(); /* the lines that are read are stepped over, both ways */
  pad(PB(15)), CHECK(cur() == R_TIP_NEVER);
  pad(PB(15)), CHECK(cur() == R_TIP_OK);
  pad(PB(13)), CHECK(cur() == R_TIP_NEVER);
  pad(PB(13)), CHECK(cur() == R_TIP_OK);
  pad(PB(1)), CHECK(g_mode == M_NONE); /* B on it: back to the game */
  ovl_menu(OVL_PAGE_MAIN), settle();
#endif
  at(OVL_PAGE_CHEATS, R_CH0 + 1), changed(), settle();
  pad(PB(14)), CHECK(cheat[1]);
  for(int i = 0; i < 40; i++) pad(PB(15));
  struct timespec a, b;
  int nn = 0;
  double worst = 0, sum = 0;
  for(int p = 0; p < 3; p++) {
    changed(), settle(), at(p == 0 ? OVL_PAGE_MAIN : p == 1 ? OVL_PAGE_AV : OVL_PAGE_CHEATS, -1);
    for(int i = 0; i < 20; i++) {
      test_now += 16000000ull, changed();
      clock_gettime(CLOCK_MONOTONIC, &a), swr_ovl_compose(W, H, 0, &f), clock_gettime(CLOCK_MONOTONIC, &b);
      double ms = (b.tv_sec - a.tv_sec) * 1e3 + (b.tv_nsec - a.tv_nsec) / 1e6;
      if(i > 1) sum += ms, nn++, worst = ms > worst ? ms : worst;
    }
  }
  pad(PB(10)), CHECK(g_mode == M_NONE);
  printf("%s %dx%d: %d fails; a drawing %.1f ms, worst %.1f\n", getenv("SWR_LOOK") ? getenv("SWR_LOOK") : "classic", W, H, fails, sum / nn, worst);
  return fails;
}
