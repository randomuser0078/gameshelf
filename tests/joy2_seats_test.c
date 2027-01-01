/* Switch 2 Joy-Cons separated and combined while a game runs (the pause menu's Joy-Cons row): the seats they take. The real pad thread
   (backend_x11.c) with two made-up Joy-Cons in joy2_seat.h's slots; run it where SDL sees no controller (bwrap --dev /dev):
     gcc -O1 -w -Iruntime -o /tmp/t tests/joy2_seats_test.c -Wl,--unresolved-symbols=ignore-all -ldl -lpthread -lm -lX11
     SWR_JOY2_BLE=1 SWR_JOY2_FIND=x SWR_PYTHON=/bin/true /tmp/t */
#include "../runtime/backend_x11.c"
static int bad;
static void now_are(const char* want, const char* what) {
  char k[SWR_PLAYERS + 1] = "";
  for(int t = 0; t < 40; t++) { /* up to 2 s to settle, then it has to stay */
    usleep(50000);
    pthread_mutex_lock(&g_padlk);
    for(int s = 0; s < SWR_PLAYERS; s++) k[s] = g_seat[s].gc && g_seat_kind[s] ? g_seat_kind[s] : '-';
    pthread_mutex_unlock(&g_padlk);
    if(t >= 12 && !strncmp(k, want, 4)) break;
  }
  int ok = !strncmp(k, want, 4);
  printf("%s %s: %.4s (want %s)\n", ok ? "ok  " : "FAIL", what, k, want);
  bad += !ok;
}
int main(void) {
  setvbuf(stdout, NULL, _IONBF, 0);
  for(int i = 0; i < 2; i++) {
    g_j2slot[i].right = g_j2slot[i].h.right = i;
    g_j2slot[i].live_ns = plat_ns();
    snprintf(g_j2slot[i].l.serial, sizeof g_j2slot[i].l.serial, i ? "HCR00000002" : "HBL00000001");
    g_j2slot[i].state = 2;
  }
  pthread_t t;
  pthread_create(&t, NULL, pad_thread, NULL);
  now_are("J---", "a pair at the start");
  for(int i = 0; i < 3; i++) {
    backend_joycons_set(0);
    now_are("LR--", "separated");
    backend_joycons_set(1);
    now_are("J---", "combined");
  }
  g_j2slot[1].state = 3; /* the right one goes to sleep */
  now_are("L---", "the left one alone");
  printf(bad ? "%d FAILED\n" : "all right\n", bad);
  _exit(bad != 0);
}
