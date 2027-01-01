/* HD rumble on the Switch 2 Joy-Cons (joy2_seat.h): what the game sends -> the three 5 ms samples of each packet. No Bluetooth, no SDL.
   Run by tests/run_joy2_seats.sh */
#include "../runtime/backend_x11.c"
static int bad, g_muted;
int swr_ovl_muted(void) { return g_muted; }
#define T(what, c) do { int ok_ = (c); printf("%s %s\n", ok_ ? "ok  " : "FAIL", what); bad += !ok_; } while(0)
static J2Slot L, R;
static u64 at;
static void set(int p, float ll, float lf, float lh, float lhf, float rl, float rf, float rh, float rhf) {
  float v[2][4] = {{ll, lf, lh, lhf}, {rl, rf, rh, rhf}};
  backend_haptic_set(p, v);
}
int main(void) {
  s2_haptic a[3], b[3];
  setvbuf(stdout, NULL, _IONBF, 0);
  g_j2on = 1;
  R.right = 1;
  L.hd_pc = R.hd_pc = 100;
  L.hd_player = R.hd_player = 0;
  at = plat_ns();
  T("nothing sent: silent", !j2_hd_samples(&L, at, 100, a) && !j2_hd_samples(&R, at, 100, b));
  set(0, 0.5f, 100.f, 0, 320.f, 0, 160.f, 0.25f, 600.f); /* the left low at 100 Hz, the right high at 600 Hz */
  usleep(16000);
  at = plat_ns();
  int la = j2_hd_samples(&L, at, 100, a), ra = j2_hd_samples(&R, at, 100, b);
  T("a pair: the left plays its own", la && a[2].lf_amp > 490 && a[2].lf_amp < 512 && !a[2].hf_amp && fabsf(s2_freq_hz(a[2].lf_hz) - 100) < 1);
  T("a pair: the right plays its own", ra && b[2].hf_amp > 245 && b[2].hf_amp < 256 && !b[2].lf_amp && fabsf(s2_freq_hz(b[2].hf_hz) - 600) < 3);
  usleep(15000);
  at = plat_ns();
  T("held until the next value", j2_hd_samples(&L, at, 100, a) && a[0].lf_amp && a[1].lf_amp && a[2].lf_amp);
  T("half the strength", j2_hd_samples(&L, at + 15000000, 50, a) && a[2].lf_amp > 240 && a[2].lf_amp < 256);
  T("strength 0: silent", !j2_hd_samples(&L, at + 30000000, 0, a));
  T("over 100 %: inside the limit", j2_hd_samples(&L, at + 45000000, 400, a) && a[2].lf_amp + a[2].hf_amp <= 1002);
  set(0, 0, 160.f, 0, 320.f, 0, 160.f, 0, 320.f);
  usleep(16000);
  memset(&L.hd, 0, sizeof L.hd);
  at = plat_ns();
  j2_hd_samples(&L, at, 100, a);
  T("silence ends it", !j2_hd_samples(&L, at + 15000000, 100, a));
  /* a 5 ms pulse between two packets is one sample, felt once */
  set(0, 0.8f, 200.f, 0, 320.f, 0, 160.f, 0, 320.f);
  usleep(5000);
  set(0, 0, 160.f, 0, 320.f, 0, 160.f, 0, 320.f);
  usleep(8000);
  int n = 0;
  at = plat_ns();
  for(int k = 0; k < 4; k++) {
    j2_hd_samples(&L, at + k * 15000000ull, 100, a);
    for(int i = 0; i < 3; i++) n += a[i].lf_amp != 0;
  }
  T("a 5 ms pulse: one or two samples, not lost", n == 1 || n == 2);
  /* one Joy-Con alone: the stronger of the two sides in each band */
  R.hd_solo = 1;
  R.hd_player = 1;
  set(1, 0.6f, 120.f, 0.1f, 300.f, 0.2f, 160.f, 0.3f, 500.f);
  usleep(16000);
  T("alone: low from the left, high from the right",
    j2_hd_samples(&R, plat_ns(), 100, b) && b[2].lf_amp > 590 && fabsf(s2_freq_hz(b[2].lf_hz) - 120) < 1 && b[2].hf_amp > 290 && fabsf(s2_freq_hz(b[2].hf_hz) - 500) < 3);
  R.hd_player = 0; /* swapped to player 1, whose game last said silence, and back: player 2's held value plays again */
  j2_hd_samples(&R, at = plat_ns(), 100, b);
  T("swapped to a silent player", !j2_hd_samples(&R, at + 15000000, 100, b));
  R.hd_player = 1;
  j2_hd_samples(&R, at = plat_ns(), 100, b);
  T("and back", j2_hd_samples(&R, at + 15000000, 100, b) && b[2].lf_amp > 590);
  g_muted = 1;
  T("paused: silent", !j2_hd_samples(&R, at + 30000000, 100, b));
  g_muted = 0;
  T("resumed: the held value again", j2_hd_samples(&R, at + 45000000, 100, b));
  backend_vibration_stop();
  usleep(16000);
  memset(&R.hd, 0, sizeof R.hd);
  j2_hd_samples(&R, at = plat_ns(), 100, b);
  T("the game's rumble switched off", !j2_hd_samples(&R, at + 15000000, 100, b));
  g_rum_test[1] = plat_ns() + 400000000ull;
  T("the menu's test rumble", j2_hd_samples(&R, plat_ns(), 100, b));
  R.hd_player = -1;
  T("nobody's: silent", !j2_hd_samples(&R, plat_ns(), 100, b));
  printf(bad ? "%d FAILED\n" : "all right\n", bad);
  return bad != 0;
}
