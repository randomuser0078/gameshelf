/* The search for Joy-Cons (joy2_seat.h j2_search) waits up to 90 s for its helper: nothing else may wait with it (2026-12-30: it read with
   fgets, which keeps its FILE locked; the main thread's fflush(NULL) every 15 s then stood still, and with it every fopen: Ocarina's
   picture stopped for 67 s). No Bluetooth, no SDL. Run by tests/run_joy2_seats.sh */
#include "../runtime/backend_x11.c"
static volatile int done;
static void* searching(void* a) {
  j2_search("/bin/sh", a, 1, 5);
  done = 1;
  return NULL;
}
int main(void) {
  char p[] = "/dev/shm/joy2_search_XXXXXX";
  int bad = 0, fd = mkstemp(p);
  /* the lines come in pieces, two at once, the last without an end */
  const char* sh = "printf 'ADAPTER AA:BB:CC:'; sleep 0.3; printf 'DD:EE:FF\\nHEARD one\\nHEARD two\\n'; sleep 3; printf 'HEARD last'\n";
  if(fd < 0 || write(fd, sh, strlen(sh)) < 0) { printf("FAIL no file for the stand-in helper\n"); return 2; }
  close(fd);
  setvbuf(stdout, NULL, _IONBF, 0);
  alarm(20);
  pthread_t t;
  pthread_create(&t, NULL, searching, p);
  usleep(1000000);
  u64 t0 = plat_ns();
  fflush(NULL);
  FILE* f = fopen("/dev/null", "r");
  if(f) fclose(f);
  double ms = (plat_ns() - t0) / 1e6;
  int still = !done, ok = ms < 500 && still;
  printf("%s nothing waits for the search: %.0f ms (it was %s)\n", ok ? "ok  " : "FAIL", ms, still ? "still searching" : "over");
  bad += !ok;
  pthread_join(t, NULL);
  ok = !strcmp(g_j2adapter, "AA:BB:CC:DD:EE:FF");
  printf("%s a line in two pieces: %s\n", ok ? "ok  " : "FAIL", g_j2adapter);
  bad += !ok;
  unlink(p);
  printf(bad ? "%d FAILED\n" : "all right\n", bad);
  return bad != 0;
}
