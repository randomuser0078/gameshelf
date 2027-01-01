/* Saves that survive a crash or a power cut in the middle of a save (2026-12-30). SWR_SAVE_TX=1; off by default.
   On the console a game's writes to its save count from its Commit on; one that dies before it finds the save of the Commit before. Here writes went
   straight into the live files and Commit did nothing, so a game that died in the middle left a mix of two saves.
   The live folder stays what it was (the launcher, the snapshots and the cheats read it). Before the first change after a Commit the folder is copied:
     save/.undo/<kind>.new   the copy being made: never used
     save/.undo/<kind>       a finished copy: there is a save under way. Found at a start, it becomes the save again
     save/.undo/<kind>.done  a Commit came: to be removed
     save/.undo/<kind>.ok    this game has committed this kind before. Without it nothing is ever put back: a game that never commits keeps its writes
     save/.undo/<kind>.torn  the last half-written save that was replaced, kept
   Each step is one rename, with the files on the disk before it. It sits inside save/, so a restored snapshot can never be overruled by an older copy. */
#ifndef SAVE_TX_H
#define SAVE_TX_H
#include <stdio.h>
#ifndef STX_LOG
#define STX_LOG(...) fprintf(stderr, __VA_ARGS__)
#endif
#ifndef STX_STEP
#define STX_STEP() ((void)0)   /* the test dies here */
#endif
typedef struct StxFile { struct StxFile *next; FILE **f; int kind; } StxFile;   /* an open file of the save: its unwritten bytes belong to the next Commit */
#ifdef _WIN32
static int  stx_kind(const char* n) { (void)n; return 0; }
static void stx_recover(const char* save) { (void)save; }
static void stx_begin(int k) { (void)k; }
static void stx_end(int k) { (void)k; }
static void stx_commit(int k) { (void)k; }
static void stx_open(StxFile* s, FILE** f, int k) { (void)s; (void)f; (void)k; }
static void stx_close(StxFile* s) { (void)s; }
#else
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#define STX_PATH 1400
static const char* const stx_names[] = {"", "user", "device", "system"};   /* bcat, cache and temporary saves are not worth it */
enum { STX_KINDS = 4 };
static struct { char save[1100]; int on; pthread_mutex_t mu; struct { int open, failed; } k[STX_KINDS]; StxFile* files; double worst_begin, worst_commit; int commits; } g_stx = {.mu = PTHREAD_MUTEX_INITIALIZER};

static double stx_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static void stx_undo(char* o, int k, const char* ext) { snprintf(o, STX_PATH, "%s.undo/%s%s", g_stx.save, stx_names[k], ext); }
static void stx_live(char* o, int k) { snprintf(o, STX_PATH, "%s%s", g_stx.save, stx_names[k]); }
static int stx_exists(const char* p) { struct stat s; return !lstat(p, &s); }
static int stx_sync(const char* p) { int fd = open(p, O_RDONLY | O_CLOEXEC); if (fd < 0) return -1; int r = fsync(fd); close(fd); return r; }

/* what = 0 remove, 1 write to the disk, 2 copy to `to` (and write that to the disk). 0 = all of it worked */
static int stx_walk(const char* p, const char* to, int what) {
  struct stat s; if (lstat(p, &s)) return what ? -1 : 0;
  if (!S_ISDIR(s.st_mode)) {
    if (what == 0) return unlink(p);
    if (!S_ISREG(s.st_mode)) return -1;
    if (what == 1) return stx_sync(p);
    int a = open(p, O_RDONLY | O_CLOEXEC), b = a < 0 ? -1 : open(to, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644), bad = b < 0;
    char* buf = bad ? NULL : malloc(1 << 16); if (!buf) bad = 1;
    while (!bad) {
      ssize_t n = read(a, buf, 1 << 16); if (n < 0) { if (errno == EINTR) continue; bad = 1; } if (n <= 0) break;
      for (ssize_t o = 0; o < n && !bad;) { ssize_t w = write(b, buf + o, (size_t)(n - o)); if (w < 0 && errno == EINTR) continue; if (w <= 0) bad = 1; else o += w; }
    }
    free(buf); if (!bad && fsync(b)) bad = 1;
    if (a >= 0) close(a);
    if (b >= 0 && close(b)) bad = 1;
    return bad ? -1 : 0;
  }
  if (what == 2 && mkdir(to, 0755)) return -1;
  DIR* d = opendir(p); if (!d) return -1;
  int bad = 0;
  for (struct dirent* e; (e = readdir(d));) {
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    size_t n = strlen(p) + strlen(e->d_name) + 2, m = to ? strlen(to) + strlen(e->d_name) + 2 : 1; char *q = malloc(n), *t = malloc(m);
    if (!q || !t) bad = 1;
    else { snprintf(q, n, "%s/%s", p, e->d_name); if (to) snprintf(t, m, "%s/%s", to, e->d_name); if (stx_walk(q, to ? t : NULL, what)) bad = 1; }
    free(q); free(t);
    if (what == 0) STX_STEP();
  }
  closedir(d);
  if (what == 0) return rmdir(p) || bad ? -1 : 0;
  return stx_sync(what == 2 ? to : p) || bad ? -1 : 0;
}
static int stx_sync_dirs(void) { char u[STX_PATH]; snprintf(u, sizeof u, "%s.undo", g_stx.save); return stx_sync(u) | stx_sync(g_stx.save); }

/* at the start, before anything reads the save. save ends in a slash */
static void stx_recover(const char* save) {
  const char* e = getenv("SWR_SAVE_TX"); char a[STX_PATH], b[STX_PATH], c[STX_PATH];
  snprintf(g_stx.save, sizeof g_stx.save, "%s", save);
  snprintf(a, sizeof a, "%s.undo", save);
  int want = e && *e == '1';
  if (!want && !stx_exists(a)) return;
  if ((mkdir(save, 0755) && errno != EEXIST) || (mkdir(a, 0755) && errno != EEXIST)) { STX_LOG("save: %s cannot be made (%s): saves are written as before\n", a, strerror(errno)); return; }
  snprintf(b, sizeof b, "%s.undo/lock", save);
  int fd = open(b, O_RDWR | O_CREAT | O_CLOEXEC, 0644);   /* kept open: another run of the game on this save must not take our copy for a crash's */
  if (fd < 0 || flock(fd, LOCK_EX | LOCK_NB)) { STX_LOG("save: this save is in use by another run of the game: no crash protection in this one\n"); if (fd >= 0) close(fd); return; }
  for (int k = 1; k < STX_KINDS; k++) {
    stx_undo(a, k, ".new"); stx_walk(a, NULL, 0);
    stx_undo(a, k, ".done"); stx_walk(a, NULL, 0);
    stx_undo(a, k, ""); if (!stx_exists(a)) continue;
    stx_undo(b, k, ".ok"); stx_live(c, k);
    if (!stx_exists(b)) {   /* this game has never committed: what it wrote is all there is */
      stx_undo(b, k, ".done"); if (rename(a, b)) { STX_LOG("save: %s: %s\n", a, strerror(errno)); g_stx.k[k].failed = 1; continue; }
      STX_STEP(); stx_walk(b, NULL, 0); STX_LOG("save: the %s save was never committed by the game: kept as it is\n", stx_names[k]); continue;
    }
    if (stx_exists(c)) {
      stx_undo(b, k, ".torn"); stx_walk(b, NULL, 0); STX_STEP();
      if (rename(c, b)) { STX_LOG("save: %s could not be moved aside (%s): left as it is\n", c, strerror(errno)); g_stx.k[k].failed = 1; continue; }
      STX_STEP();
    }
    if (rename(a, c)) { STX_LOG("save: %s could not be put back (%s)\n", a, strerror(errno)); g_stx.k[k].failed = 1; continue; }
    STX_STEP(); stx_sync_dirs();
    STX_LOG("save: the last run stopped in the middle of saving: the %s save from before it is back (the unfinished one: .undo/%s.torn)\n", stx_names[k], stx_names[k]);
  }
  g_stx.on = want;
  if (want) STX_LOG("save: protected against a crash while saving (SWR_SAVE_TX=1)\n"); else close(fd);
}
static int stx_kind(const char* n) { for (int k = 1; g_stx.on && k < STX_KINDS; k++) if (!strcmp(n, stx_names[k])) return k; return 0; }

/* around every change of the save: the first after a Commit makes the copy. k = 0: not a protected save */
static void stx_begin(int k) {
  if (!k) return;
  pthread_mutex_lock(&g_stx.mu);
  if (g_stx.k[k].open || g_stx.k[k].failed) return;
  char l[STX_PATH], n[STX_PATH], u[STX_PATH]; double t = stx_ms();
  stx_live(l, k); stx_undo(n, k, ".new"); stx_undo(u, k, "");
  stx_walk(n, NULL, 0); STX_STEP();
  if (stx_walk(l, n, 2) || (STX_STEP(), rename(n, u)) || stx_sync_dirs()) {   /* full disk: the save goes on without */
    STX_LOG("save: no copy of the %s save could be made (%s): this one is not protected\n", stx_names[k], strerror(errno));
    /* a copy that did get its name goes away again: with nobody ending it, it would undo good saves at the next start */
    stx_undo(n, k, ".done"); if (stx_exists(u) && !rename(u, n)) stx_walk(n, NULL, 0);
    g_stx.k[k].failed = 1; return;
  }
  STX_STEP(); g_stx.k[k].open = 1; t = stx_ms() - t; if (t > g_stx.worst_begin) g_stx.worst_begin = t;
}
static void stx_end(int k) { if (k) { STX_STEP(); pthread_mutex_unlock(&g_stx.mu); } }

/* the game's Commit */
static void stx_commit(int k) {
  if (!k) return;
  pthread_mutex_lock(&g_stx.mu);
  int bad = 0; char l[STX_PATH], u[STX_PATH], d[STX_PATH]; double t = stx_ms();
  for (StxFile* s = g_stx.files; s; s = s->next) if (s->kind == k && *s->f && fflush(*s->f)) bad = 1;
  if (g_stx.k[k].open) {
    STX_STEP(); stx_live(l, k); stx_undo(u, k, ""); stx_undo(d, k, ".done");
    if (stx_walk(l, NULL, 1)) bad = 1;
    STX_STEP(); stx_walk(d, NULL, 0);
    if (bad || rename(u, d)) STX_LOG("save: the %s save could not be written to the disk for certain (%s): the copy from before it is kept\n", stx_names[k], strerror(errno));
    else {
      STX_STEP(); char o[STX_PATH]; stx_undo(o, k, ".ok"); int fd = open(o, O_WRONLY | O_CREAT | O_CLOEXEC, 0644); if (fd >= 0) close(fd);
      stx_sync_dirs(); STX_STEP(); stx_walk(d, NULL, 0); g_stx.k[k].open = 0; t = stx_ms() - t; if (t > g_stx.worst_commit) g_stx.worst_commit = t;
      if (++g_stx.commits <= 5 || !(g_stx.commits & (g_stx.commits - 1))) STX_LOG("save: commit %d (%s), longest so far: copy %.1f ms, commit %.1f ms\n", g_stx.commits, stx_names[k], g_stx.worst_begin, g_stx.worst_commit);
    }
  } else if (g_stx.k[k].failed) g_stx.k[k].failed = 0;   /* the next save tries again */
  pthread_mutex_unlock(&g_stx.mu);
}
static void stx_open(StxFile* s, FILE** f, int k) { s->kind = k; s->f = f; if (!k) return; pthread_mutex_lock(&g_stx.mu); s->next = g_stx.files; g_stx.files = s; pthread_mutex_unlock(&g_stx.mu); }
static void stx_close(StxFile* s) { if (!s->kind) return; pthread_mutex_lock(&g_stx.mu); for (StxFile** p = &g_stx.files; *p; p = &(*p)->next) if (*p == s) { *p = s->next; break; } pthread_mutex_unlock(&g_stx.mu); }
#endif
#endif
