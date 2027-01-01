/* runtime/save_tx.h: a pretend game saves (three files that must agree), is killed at every step in turn, and so is the start after it.
   gcc -std=gnu11 -fsanitize=address,undefined -Iruntime tests/save_tx_test.c -o /tmp/x && /tmp/x <empty folder> */
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>
static int g_left = -1;
#define STX_STEP() ((void)(g_left > 0 && !--g_left ? (_exit(77), 0) : 0))
#define STX_LOG(...) ((void)0)
#include "save_tx.h"
static char D[600]; static int fails, checks;
#define CK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %d: ", __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)
static const char* const F[] = {"a.sav", "slot/b.sav", "slot/c.sav"};
static void path(char* o, const char* f) { snprintf(o, 900, "%suser/%s", D, f); }
static int val(const char* f) { char p[900]; path(p, f); FILE* h = fopen(p, "rb"); int v = -1; if (h) { if (fscanf(h, "%d", &v) != 1) v = -2; fclose(h); } return v; }
static void game(int v, int commit) {   /* v into the three files: one in place, one emptied first, one replaced by a rename */
  int k = stx_kind("user"); char p[900], q[900];
  path(p, F[0]); stx_begin(k); FILE* h = fopen(p, "r+b"); if (!h) h = fopen(p, "wb"); stx_end(k);
  StxFile s = {0}; stx_open(&s, &h, k); stx_begin(k); fprintf(h, "%d      ", v); stx_end(k);   /* left unflushed and open: Commit must write it */
  path(p, F[1]); stx_begin(k); FILE* g = fopen(p, "wb"); fflush(g); STX_STEP(); fprintf(g, "%d", v); fclose(g); stx_end(k);
  path(p, F[2]); path(q, "tmp"); stx_begin(k); g = fopen(q, "wb"); fprintf(g, "%d", v); fclose(g); stx_end(k); stx_begin(k); if (rename(q, p)) perror("rename"); stx_end(k);
  if (commit) stx_commit(k);
  if (!commit) fflush(h);
  stx_close(&s); fclose(h);
}
/* one run of the program in its own process; dies at step n (0 = never). Its exit code: 0 done, 77 killed */
static int run(int n, int v, int commit) {
  fflush(stdout); pid_t c = fork();
  if (!c) { g_left = n ? n : -1; stx_recover(D); if (v) game(v, commit); _exit(0); }
  int st; waitpid(c, &st, 0); return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}
static void fresh(void) { stx_walk(D, NULL, 0); mkdir(D, 0755); char p[900]; path(p, ""); mkdir(p, 0755); path(p, "slot"); mkdir(p, 0755); }
int main(int c, char** a) {
  if (c < 2) return 2;
  snprintf(D, sizeof D, "%s/save/", a[1]); setenv("SWR_SAVE_TX", "1", 1);
  int n, killed = 0, twice = 0;
  for (n = 1; n < 400; n++) {   /* killed at step n of a save */
    fresh(); CK(!run(0, 1, 1), "first save"); CK(!run(0, 2, 1), "second save");
    int r = run(n, 3, 1); if (r == 0) break;
    CK(r == 77, "exit %d", r); killed++;
    for (int m = 1; m < 100; m++) {   /* and the start after it at step m, from the same state */
      char cmd[2000]; snprintf(cmd, sizeof cmd, "cp -a '%s/save' '%s/keep'", a[1], a[1]); if (m == 1 && system(cmd)) return 2;
      int q = run(m, 0, 0); if (q == 77) { twice++; CK(!run(0, 0, 0), "start after it"); }
      int x = val(F[0]), y = val(F[1]), z = val(F[2]); CK(x == y && y == z && (x == 2 || x == 3), "save step %d, start step %d: %d %d %d", n, m, x, y, z);
      CK(!run(0, 4, 1) && val(F[0]) == 4 && val(F[1]) == 4 && val(F[2]) == 4, "the next save after step %d/%d", n, m);
      char s[700], k[700]; snprintf(s, sizeof s, "%s/save", a[1]); snprintf(k, sizeof k, "%s/keep", a[1]); stx_walk(s, NULL, 0);
      if (q == 0) { stx_walk(k, NULL, 0); break; }
      snprintf(cmd, sizeof cmd, "cp -a '%s' '%s'", k, s); if (system(cmd)) return 2;
    }
  }
  CK(killed > 15 && twice > 20, "only %d steps, %d starts", killed, twice);
  CK(val(F[0]) == 3 && val(F[1]) == 3 && val(F[2]) == 3, "a save that ran through");
  fresh(); run(0, 5, 0); run(0, 0, 0); CK(val(F[0]) == 5 && val(F[1]) == 5, "a game that never commits keeps its writes");
  fresh(); run(0, 1, 1); run(0, 2, 0); run(0, 0, 0); CK(val(F[0]) == 1 && val(F[2]) == 1, "writes without a Commit go, as on the console");
  char p[900]; snprintf(p, sizeof p, "%s.undo/user.torn/a.sav", D); CK(stx_exists(p), "the unfinished save is kept");
  fresh(); run(0, 1, 1); run(0, 2, 0); unsetenv("SWR_SAVE_TX"); run(0, 0, 0); CK(val(F[0]) == 1, "switched off afterwards: still put back"); run(0, 7, 1); run(0, 0, 0); CK(val(F[0]) == 7 && val(F[1]) == 7, "off: written as before");
  setenv("SWR_SAVE_TX", "1", 1); fresh(); run(0, 1, 1);   /* a second run beside the first */
  snprintf(p, sizeof p, "%s.undo/lock", D); int fd = open(p, O_RDWR); flock(fd, LOCK_EX); run(0, 8, 0); close(fd); run(0, 0, 0); CK(val(F[0]) == 8, "a second run is not protected and undoes nothing");
  fresh(); run(0, 1, 1); snprintf(p, sizeof p, "%s.undo", D); chmod(p, 0555); run(0, 9, 1); chmod(p, 0755); run(0, 0, 0); CK(val(F[0]) == 9 && val(F[1]) == 9, "no copy possible: the save still goes through");
  printf("%d checks, %d failed (%d kill points in a save, %d in the start after)\n", checks, fails, killed, twice); return fails != 0;
}
