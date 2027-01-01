/* Switch 2 Joy-Cons on the home screen: see joy2_shelf.h. Threads: one per Joy-Con (connect, the start-up conversation, its reports, the
   once-a-second player light that keeps the link up, rumble), one manager that looks for Joy-Cons through joy2_find.py (BlueZ is only
   asked for the search). A search slows every Bluetooth link, so it runs all the time only while no Joy-Con is connected; with one
   connected there is one search of 30 s for the other half, and again after a loss. A Joy-Con nobody touches for IDLE_S is let go (it
   sleeps; a press of a button brings it back). */
#include <errno.h>
#include <fcntl.h>
#include "joy2_shelf.h"
#include "joy2_link.h"
#include "joy2_pad.h"
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/wait.h>
#include <unistd.h>

enum { SLOTS = 2, IDLE_S = 600 };
typedef struct {
  volatile int state; /* 0 free, 1 connecting, 2 live, 3 gone (its thread has ended) */
  char addr[18];
  int pair, random, right;
  int direct; /* a Joy-Con the home screen had before the game: connected straight, without a search */
  Joy2Link l;
  J2Half h; /* under g_lk */
  uint32_t seen_buttons;
  uint64_t touched_ns;
  float rum_lo, rum_hi; /* under g_lk */
  uint64_t rum_until;
} Slot;
static Slot g_slot[SLOTS];
static pthread_mutex_t g_lk = PTHREAD_MUTEX_INITIALIZER, g_connect = PTHREAD_MUTEX_INITIALIZER;
static char g_adapter[18], g_python[256], g_find[512];
static volatile int g_split; /* Joy-Cons separated: each half its own controller */
static volatile int g_started, g_hold, g_quit, g_away, g_changed; /* g_changed: a Joy-Con came or went: one more search */
static volatile pid_t g_finder;
static struct { char addr[18]; int random; } g_last[SLOTS]; /* the Joy-Cons last connected here */

/* the Joy-Cons that have connected here (under g_lk), newest last; the file: one "<address> <p|r> <L|R>" a line */
enum { KEPT = 8 };
static struct { char addr[18]; int random, right; } g_kept[KEPT];
static int g_nkept;
static char g_keep_path[512];
static void keep_save(void) {
  char tmp[530];
  if(!g_keep_path[0]) return;
  snprintf(tmp, sizeof tmp, "%s.tmp", g_keep_path);
  int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if(fd < 0) return;
  int ok = 1;
  for(int i = 0; i < g_nkept; i++) {
    char ln[40];
    int n = snprintf(ln, sizeof ln, "%s %c %c\n", g_kept[i].addr, g_kept[i].random ? 'r' : 'p', g_kept[i].right ? 'R' : 'L');
    ok &= write(fd, ln, (size_t)n) == n;
  }
  close(fd);
  if(ok) rename(tmp, g_keep_path); else unlink(tmp);
}
static void keep_note(const char* addr, int random, int right) {
  pthread_mutex_lock(&g_lk);
  int at = -1;
  for(int i = 0; i < g_nkept; i++)
    if(!strcasecmp(g_kept[i].addr, addr)) at = i;
  if(at < 0 || g_kept[at].random != random || g_kept[at].right != right) {
    if(at < 0) {
      if(g_nkept == KEPT) memmove(g_kept, g_kept + 1, sizeof g_kept[0] * (size_t)--g_nkept); /* the oldest one goes */
      at = g_nkept++;
    }
    snprintf(g_kept[at].addr, sizeof g_kept[at].addr, "%s", addr);
    g_kept[at].random = random, g_kept[at].right = right;
    keep_save();
  }
  pthread_mutex_unlock(&g_lk);
}
void j2s_keep(const char* path) {
  pthread_mutex_lock(&g_lk);
  if(strcmp(g_keep_path, path)) {
    snprintf(g_keep_path, sizeof g_keep_path, "%s", path);
    g_nkept = 0;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if(fd >= 0) {
      char b[KEPT * 40 + 1], a[18], ty, side;
      ssize_t n = read(fd, b, sizeof b - 1);
      close(fd);
      b[n > 0 ? n : 0] = 0;
      for(char* s = b; s && *s && g_nkept < KEPT; s = strchr(s, '\n'), s = s ? s + 1 : s)
        if(sscanf(s, "%17s %c %c", a, &ty, &side) == 3 && strlen(a) == 17 && (ty == 'p' || ty == 'r') && (side == 'L' || side == 'R')) {
          memcpy(g_kept[g_nkept].addr, a, 18);
          g_kept[g_nkept].random = ty == 'r', g_kept[g_nkept++].right = side == 'R';
        }
    }
  }
  pthread_mutex_unlock(&g_lk);
}
int j2s_row(int i, char* addr, int* right) {
  int st = -1;
  pthread_mutex_lock(&g_lk);
  if(i >= 0 && i < g_nkept) {
    memcpy(addr, g_kept[i].addr, 18);
    *right = g_kept[i].right;
    st = 0;
    for(int k = 0; k < SLOTS; k++)
      if((g_slot[k].state == 1 || g_slot[k].state == 2) && !g_hold && !strcasecmp(g_slot[k].addr, addr)) st = g_slot[k].state;
  } else if(i >= g_nkept && !g_hold) { /* then the ones connecting for the first time: their side is not known yet */
    int skip = i - g_nkept;
    for(int k = 0; k < SLOTS && st < 0; k++) {
      int kept = 0;
      for(int j = 0; j < g_nkept; j++) kept |= !strcasecmp(g_kept[j].addr, g_slot[k].addr);
      if(g_slot[k].state == 1 && !kept && !skip--) { memcpy(addr, g_slot[k].addr, 18); *right = -1; st = 1; }
    }
  }
  pthread_mutex_unlock(&g_lk);
  return st;
}
void j2s_drop(const char* addr) {
  pthread_mutex_lock(&g_lk);
  for(int i = 0; i < g_nkept; i++)
    if(!strcasecmp(g_kept[i].addr, addr)) {
      memmove(g_kept + i, g_kept + i + 1, sizeof g_kept[0] * (size_t)(g_nkept - i - 1));
      g_nkept--;
      keep_save();
      break;
    }
  pthread_mutex_unlock(&g_lk);
}

static void on_report(Joy2Link* l, const uint8_t* raw, size_t n, uint64_t t, void* user) {
  Slot* s = user;
  (void)raw, (void)n;
  pthread_mutex_lock(&g_lk);
  j2half_feed(&s->h, &l->dev, t);
  int32_t st[2] = {0, 0};
  s2_joy_stick(&l->dev, s->right, st);
  if(l->dev.r.buttons != s->seen_buttons || st[0] > 12000 || st[0] < -12000 || st[1] > 12000 || st[1] < -12000) s->touched_ns = t;
  s->seen_buttons = l->dev.r.buttons;
  pthread_mutex_unlock(&g_lk);
}
static void on_log(Joy2Link* l, const char* line) {
  fprintf(stderr, "joy2: %s: %s\n", ((Slot*)l->user)->addr, line);
}
static void* link_thread(void* arg) {
  Slot* s = arg;
  char err[200] = "";
  int fd = -1;
  /* direct: the connection is made the moment the Joy-Con calls (a press of a button); short turns, so that two waiting Joy-Cons
     take them in turn for about 40 s */
  for(int i = 0; i < (s->direct ? 20 : 3) && fd < 0 && !g_quit && !g_hold; i++) {
    pthread_mutex_lock(&g_connect); /* an adapter starts one connection at a time */
    fd = g_hold ? -1 : joy2_connect(g_adapter, s->addr, s->random, s->direct ? 2000 : 8000, err, sizeof err);
    pthread_mutex_unlock(&g_connect);
    if(fd < 0) usleep(s->direct ? 20000 : 300000);
  }
  if(fd >= 0 && joy2_start(&s->l, fd, 0, 0) && (s->l.pid == S2_PID_JOYCON_L || s->l.pid == S2_PID_JOYCON_R)) {
    s->right = s->l.pid == S2_PID_JOYCON_R;
    pthread_mutex_lock(&g_lk);
    s->h.right = s->right;
    s->touched_ns = joy2_now_ns();
    pthread_mutex_unlock(&g_lk);
    /* found with Sync held: this PC becomes its console, so that a press of a button connects it from now on (to the games too) */
    if(s->pair) fprintf(stderr, "joy2: %s Joy-Con 2 %s\n", s->right ? "right" : "left", joy2_bond(&s->l, g_adapter) ? "paired with this PC" : "not paired with this PC: Sync again next time");
    s->state = 2;
    g_changed = 1;
    snprintf(g_last[s - g_slot].addr, sizeof g_last[0].addr, "%s", s->addr);
    g_last[s - g_slot].random = s->random;
    keep_note(s->addr, s->random, s->right);
    fprintf(stderr, "joy2: %s Joy-Con 2 connected to the home screen\n", s->right ? "right" : "left");
    uint64_t next_rum = 0;
    uint8_t seq = 0;
    int rum_was = 0;
    while(!g_quit && !g_hold) {
      if(!joy2_pump(&s->l, 5)) break;
      uint64_t now = joy2_now_ns();
      pthread_mutex_lock(&g_lk);
      float lo = now < s->rum_until ? s->rum_lo : 0, hi = now < s->rum_until ? s->rum_hi : 0;
      uint64_t touched = s->touched_ns;
      pthread_mutex_unlock(&g_lk);
      if(now - touched > (uint64_t)IDLE_S * 1000000000ull) break; /* nobody uses it: let it sleep */
      if(now >= next_rum) {
        next_rum = now + 15000000ull;
        int on = lo > 0 || hi > 0;
        if(on || rum_was) {
          s2_rumble_cap(&lo, &hi);
          s2_haptic v = s2_haptic_from(lo, 160.f, hi, 320.f), three[3] = {v, v, v};
          joy2_rumble(&s->l, three, seq++);
        }
        rum_was = on;
      }
    }
    fprintf(stderr, "joy2: %s Joy-Con 2 let go by the home screen%s%s\n", s->right ? "right" : "left", s->l.err[0] ? ": " : "", s->l.err);
  } else if(fd >= 0)
    fprintf(stderr, "joy2: %s: not used: %s\n", s->addr, s->l.err);
  if(fd >= 0 && s->l.fd < 0) close(fd); /* the link never took it */
  joy2_close(&s->l);
  pthread_mutex_lock(&g_lk);
  memset(&s->h, 0, sizeof s->h);
  pthread_mutex_unlock(&g_lk);
  s->state = 3;
  g_changed = 1;
  return NULL;
}
static void connect_to(const char* addr, int random, int pair, int direct) {
  int k = -1;
  for(int i = 0; i < SLOTS; i++)
    if((g_slot[i].state == 1 || g_slot[i].state == 2) && !strcasecmp(g_slot[i].addr, addr)) return; /* already ours */
  for(int i = 0; i < SLOTS && k < 0; i++)
    if(g_slot[i].state == 0 || g_slot[i].state == 3) k = i;
  if(k < 0) return;
  Slot* s = &g_slot[k];
  pthread_mutex_lock(&g_lk);
  memset(s, 0, sizeof *s);
  pthread_mutex_unlock(&g_lk);
  snprintf(s->addr, sizeof s->addr, "%s", addr);
  s->random = random;
  s->pair = pair;
  s->direct = direct;
  s->l.fd = -1;
  s->l.on_report = on_report;
  s->l.log = on_log;
  s->l.user = s;
  s->state = 1;
  pthread_t t;
  if(pthread_create(&t, NULL, link_thread, s) == 0) pthread_detach(t);
  else s->state = 3;
}
/* one search: the helper prints "ADAPTER <address>", "HEARD ..." and, once it has stopped, "FOUND <address> <public|random> <product>
   <pair|wake>" for each Joy-Con with Sync held (pair) or calling this PC after a press of a button (wake) */
/* the next line of the helper's output, without its end; 0: no more. With read, not fgets: a FILE stays locked while fgets waits (up to 90 s),
   and any fflush(NULL), then any fopen, waits with it (2026-12-30: Ocarina's picture stood still for 67 s) */
typedef struct { int fd; size_t n; char b[600]; } J2Lines;
static int j2_next_line(J2Lines* r, char* out, size_t cap) {
  for(;;) {
    char* e = memchr(r->b, '\n', r->n);
    ssize_t k = 0;
    if(!e && r->n < sizeof r->b) {
      do k = read(r->fd, r->b + r->n, sizeof r->b - r->n);
      while(k < 0 && errno == EINTR);
      if(k > 0) { r->n += (size_t)k; continue; }
    }
    if(!e && !r->n) return 0;
    size_t len = e ? (size_t)(e - r->b) : r->n, c = len < cap - 1 ? len : cap - 1;
    memcpy(out, r->b, c);
    out[c] = 0;
    len += e != NULL;
    memmove(r->b, r->b + len, r->n - len);
    r->n -= len;
    return 1;
  }
}
static void search(int count, int look) {
  char c1[12], c2[12], line[200];
  int pfd[2];
  snprintf(c1, sizeof c1, "%d", count);
  snprintf(c2, sizeof c2, "%d", look);
  if(pipe(pfd)) return;
  fcntl(pfd[0], F_SETFD, FD_CLOEXEC);
  pid_t c = fork();
  if(c < 0) { close(pfd[0]); close(pfd[1]); return; }
  if(!c) {
    dup2(pfd[1], 1);
    close(pfd[0]);
    close(pfd[1]);
    execlp(g_python, g_python, g_find, "--count", c1, "--look", c2, "--stream", (char*)NULL);
    _exit(127);
  }
  g_finder = c;
  close(pfd[1]);
  fprintf(stderr, "joy2: home screen looks for Switch 2 Joy-Cons (%d s)\n", look);
  J2Lines r = {.fd = pfd[0]};
  while(j2_next_line(&r, line, sizeof line)) {
    char a[32], ty[16], how[8];
    unsigned pid;
    if(sscanf(line, "ADAPTER %17s", a) == 1) snprintf(g_adapter, sizeof g_adapter, "%s", a);
    else if(sscanf(line, "FOUND %17s %15s %x %7s", a, ty, &pid, how) == 4 && g_adapter[0] && !g_quit && !g_hold && (pid == S2_PID_JOYCON_L || pid == S2_PID_JOYCON_R))
      connect_to(a, !strcmp(ty, "random"), !strcmp(how, "pair"), 0);
    if(!strncmp(line, "HEARD", 5) && !strstr(line, "HEARD no ")) fprintf(stderr, "joy2: %s\n", line);
  }
  close(pfd[0]);
  g_finder = 0;
  int st;
  waitpid(c, &st, 0);
}
static void* manager(void* arg) {
  (void)arg;
  while(!g_quit) {
    int have = 0;
    for(int i = 0; i < SLOTS; i++) have += g_slot[i].state == 1 || g_slot[i].state == 2;
    if(g_hold || g_away || have >= SLOTS || (have && !g_changed)) { usleep(300000); continue; }
    g_changed = 0;
    search(SLOTS - have, 30);
    if(!g_quit) usleep(500000);
  }
  return NULL;
}
void j2s_start(const char* python, const char* find) {
  if(g_started || !find || access(find, R_OK)) return;
  g_started = 1;
  snprintf(g_python, sizeof g_python, "%s", python && *python ? python : "python3");
  snprintf(g_find, sizeof g_find, "%s", find);
  pthread_t t;
  if(pthread_create(&t, NULL, manager, NULL) == 0) pthread_detach(t);
}
void j2s_hold(int on) {
  g_hold = on;
  g_changed = 1;
  pid_t f = g_finder;
  if(on && f > 0) kill(f, SIGTERM); /* its search ends with it (joy2_find.py) */
  if(on) /* the links close within a few milliseconds: the game must find the Joy-Cons free */
    for(int i = 0; i < 100; i++) {
      int live = 0;
      for(int k = 0; k < SLOTS; k++) live += g_slot[k].state == 1 || g_slot[k].state == 2;
      if(!live) break;
      usleep(10000);
    }
  else if(g_started && g_adapter[0]) { /* back from a game: the Joy-Cons that were here are taken back as soon as a button is pressed */
    char a[SLOTS][18];
    int r[SLOTS];
    for(int i = 0; i < SLOTS; i++) { memcpy(a[i], g_last[i].addr, 18); r[i] = g_last[i].random; }
    for(int i = 0; i < SLOTS; i++)
      if(a[i][0]) connect_to(a[i], r[i], 0, 1);
  }
}
/* the home screen is not the window in front: no searching (a search slows every other Bluetooth link, sound too); Joy-Cons already
   connected stay */
void j2s_away(int on) {
  if(g_away == on) return;
  g_away = on;
  fprintf(stderr, "joy2: Game Shelf is %s\n", on ? "not the window in front: no searching" : "the window in front");
  pid_t f = g_finder;
  if(on && f > 0) kill(f, SIGTERM);
  if(!on) g_changed = 1;
}
int j2s_known(char* out, int n) {
  int k = 0, len = snprintf(out, n, "%s", g_adapter);
  for(int i = 0; i < SLOTS; i++)
    if(g_slot[i].state == 2 && g_adapter[0] && len < n - 24) {
      len += snprintf(out + len, n - len, " %s/%c", g_slot[i].addr, g_slot[i].random ? 'r' : 'p');
      k++;
    }
  if(!k && n) out[0] = 0;
  return k;
}
void j2s_stop(void) {
  if(!g_started) return;
  j2s_hold(1);
  g_quit = 1;
}
/* the halves that report now -> controller `which` (under g_lk): 0 the only one (a pair, or whichever half is here), 1 / 2 the left / the
   right one on its own (Joy-Cons separated). Its kind, 0: not here */
static char view(int which, J2View* v, const Slot** sl, const Slot** sr) {
  const Slot *l = NULL, *r = NULL;
  for(int i = 0; i < SLOTS; i++)
    if(g_slot[i].state == 2 && g_slot[i].h.have) {
      if(g_slot[i].right) r = &g_slot[i]; else l = &g_slot[i];
    }
  if(!g_started || g_hold || (which == 0) == (g_split != 0)) l = r = NULL;
  if(which == 1) r = NULL;
  if(which == 2) l = NULL;
  v->l = l ? &l->h : NULL, v->r = r ? &r->h : NULL;
  if(sl) *sl = l;
  if(sr) *sr = r;
  return v->kind = l && r ? 'J' : l ? 'L' : r ? 'R' : 0;
}
void j2s_split(int on) { g_split = on; }
int j2s_kind(int which) {
  J2View v;
  pthread_mutex_lock(&g_lk);
  int k = view(which, &v, NULL, NULL);
  pthread_mutex_unlock(&g_lk);
  return k;
}
int j2s_at(int i) {
  for(int w = 0; w < 3; w++)
    if(j2s_kind(w) && !i--) return w;
  return -1;
}
void j2s_serial(int which, char* out, int n) {
  J2View v;
  const Slot *l, *r;
  pthread_mutex_lock(&g_lk);
  view(which, &v, &l, &r);
  snprintf(out, n, "%.11s%s%.11s", l ? l->l.serial : "", l && r ? "." : "", r ? r->l.serial : "");
  pthread_mutex_unlock(&g_lk);
}
int j2s_button(int which, int b) {
  J2View v;
  pthread_mutex_lock(&g_lk);
  int on = view(which, &v, NULL, NULL) ? j2_button(&v, b) : 0;
  pthread_mutex_unlock(&g_lk);
  return on;
}
int j2s_axis(int which, int a) {
  J2View v;
  pthread_mutex_lock(&g_lk);
  int val = view(which, &v, NULL, NULL) ? j2_axis(&v, a) : 0;
  pthread_mutex_unlock(&g_lk);
  return val;
}
void j2s_rumble(int which, unsigned low, unsigned high, unsigned ms) {
  pthread_mutex_lock(&g_lk);
  for(int i = 0; i < SLOTS; i++) {
    if(which && g_slot[i].right != (which == 2)) continue;
    g_slot[i].rum_lo = low / 65535.f, g_slot[i].rum_hi = high / 65535.f;
    g_slot[i].rum_until = joy2_now_ns() + (uint64_t)ms * 1000000ull;
  }
  pthread_mutex_unlock(&g_lk);
}
