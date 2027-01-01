/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the GNU Affero General Public License v3.0, see LICENSE.txt and NOTICE.txt.
   Forks and derived works have to keep the credit to SwitchRecomp by MZ Labs and the startup screen. */
/* Switch 2 Joy-Cons as controllers (2026-12-30). SWR_JOY2_BLE=1; off by default. Part of backend_x11.c (included there, before pad_thread).
   SDL and the kernel know these controllers over USB only, so the runtime talks to them itself (joy2/joy2_link.c: Bluetooth LE, no pairing:
   the controller's pairing with a Switch 2 stays as it is, and Sync must be held again at every start). Everything above stays as it is:
   the SDL calls backend_x11.c makes go through wrappers here, and a pair of Joy-Con 2 answers as SDL's combined Joy-Con controller, one
   alone as SDL's lone sideways Joy-Con (joy2/joy2_pad.h), so seats, the Players page, tuning and the games' paths need no second way.
   What does not go through SDL's shapes: every motion sample with its own time straight into the game's Npad IMU (j2_tick), and the real
   mouse sensor into the Joy-Con 2 mouse state of player 1 (svc_hid.c g_jcms_real_*).
   Threads: one per controller (connect, the start-up conversation, then its reports, rumble and the once-a-second player light that keeps
   the link up); one manager that looks for controllers in pairing mode through tools/joy2/joy2_find.py (SWR_JOY2_FIND, from run-game; BlueZ
   is only asked for the search). A search slows every Bluetooth link, so there is one at the start (SWR_JOY2_LOOK seconds, default 90,
   ended early once SWR_JOY2_COUNT controllers, default 2, are heard) and one after a controller is lost. The pad thread forms the
   controllers (j2_tick) and is the only one that touches g_j2dev.
   Not yet: battery (the report's voltage read 3.39 V on two Joy-Cons fresh off a console: not understood), the Pro Controller 2. */
#include <errno.h>
#include <fcntl.h>
#include "joy2/joy2_link.h"
#include "joy2/joy2_pad.h"
#include <sys/wait.h>

#define J2_SLOTS 4
typedef struct {
  volatile int state; /* 0 free, 1 connecting, 2 live, 3 gone (its thread has ended) */
  char addr[18];
  int pair; /* found in pairing mode (Sync held), not calling this PC */
  int random, right, dev; /* dev: the controller it is part of + 1 (pad thread, under g_j2lk) */
  Joy2Link l;         /* its thread's */
  J2Half h;           /* under g_j2lk */
  u64 live_ns;
  float rum_lo, rum_hi; /* under g_j2lk */
  u64 rum_until;
  volatile u8 led;
  volatile int hd_player, hd_solo, hd_pc; /* whose rumble it plays (-1 nobody's), the player holds this one alone, the player's rumble strength % (pad thread) */
  s2_rumble_cursor hd;                    /* its thread's */
  int hd_of;                              /* the player hd's place is in + 1 (its thread's) */
} J2Slot;
typedef struct {
  int on, open, dead;
  char kind;  /* 'J' a pair, 'L' / 'R' one alone */
  int l, r;   /* its slots, -1: none */
  int inst;
  J2Half sl, sr; /* this tick's copy of each half */
  char serial[40];
} J2Dev;
static J2Slot g_j2slot[J2_SLOTS];
static J2Dev g_j2dev[J2_SLOTS];
static pthread_mutex_t g_j2lk = PTHREAD_MUTEX_INITIALIZER, g_j2connect = PTHREAD_MUTEX_INITIALIZER;
static char g_j2adapter[18];
static int g_j2on, g_j2inst = 1000000;
static volatile int g_j2lost; /* a live controller went away: the manager looks again */
static __typeof__(sdl) j2r;   /* SDL's own functions */
extern volatile int g_jcms_real_on, g_jcms_real_up;

/* HD rumble (2026-12-30): the game's own values (svc_hid.c backend_haptic_set: each side's low and high strength 0..1 and frequency in Hz),
   logged with their times and played by each Joy-Con in 5 ms steps, three to a packet, as the console does (joy2_proto.h, Rumble timing).
   A Joy-Con of a pair plays its own side, one alone the stronger of the two in each band. Live switch rumble_hd (percent of the game's
   strength, default 100; 0 = the plain rumble other controllers get); rumble_strength 0 = no rumble, as for every controller */
static s2_rumble_log g_j2hd[SWR_PLAYERS];
static pthread_mutex_t g_j2hdlk = PTHREAD_MUTEX_INITIALIZER;
void backend_haptic_set(int p, const float v[2][4]) {
  if(!g_j2on || p < 0 || p >= SWR_PLAYERS) return;
  s2_haptic m[2];
  for(int k = 0; k < 2; k++) {
    float lo = v[k][0], hi = v[k][2];
    s2_rumble_cap(&lo, &hi);
    m[k] = s2_haptic_from(lo, v[k][1], hi, v[k][3]);
    if(!m[k].lf_amp && !m[k].hf_amp) m[k] = s2_haptic_from(0, 160.f, 0, 320.f); /* silence is silence at any pitch */
  }
  pthread_mutex_lock(&g_j2hdlk);
  s2_rumble_log_add(&g_j2hd[p], plat_ns(), m);
  pthread_mutex_unlock(&g_j2hdlk);
}
/* the next packet's three samples for this Joy-Con; 1: there is something to feel in them */
static int j2_hd_samples(J2Slot* s, u64 now, int pc, s2_haptic out[3]) {
  int p = s->hd_player, on = 0;
  s2_haptic none = s2_haptic_from(0, 160.f, 0, 320.f);
  for(int i = 0; i < 3; i++) out[i] = none;
  if(p < 0 || p >= SWR_PLAYERS) return 0;
  extern int swr_ovl_muted(void);
  int test = now < g_rum_test[p]; /* the menu's Rumble row */
  int paused = swr_ovl_muted();
  if(s->hd_of != p + 1) { /* another player's now (swapped, separated, combined): that player's values from the newest on */
    s->hd_of = p + 1;
    memset(&s->hd, 0, sizeof s->hd);
  }
  pthread_mutex_lock(&g_j2hdlk);
  s2_rumble_resync(&s->hd, now, 0);
  for(int i = 0; i < 3; i++) {
    s2_rumble_slot(&g_j2hd[p], &s->hd, s->hd_solo ? 3 : 1u << s->right);
    const s2_haptic* m = s->hd.now;
    s2_haptic v = m[s->right];
    if(s->hd_solo) {
      const s2_haptic* o = &m[!s->right];
      if(o->lf_amp > v.lf_amp) v.lf_amp = o->lf_amp, v.lf_hz = o->lf_hz;
      if(o->hf_amp > v.hf_amp) v.hf_amp = o->hf_amp, v.hf_hz = o->hf_hz;
    }
    if(test) v = s2_haptic_from(0.45f, 160.f, 0.45f, 320.f);
    else if(paused) v = none; /* the game is held and cannot end it */
    int a = v.lf_amp * pc / 100, b = v.hf_amp * pc / 100;
    if(a + b > 1002) { int t = a + b; a = a * 1002 / t; b = b * 1002 / t; } /* (over 100 %: the console's limit for the two together) */
    v.lf_amp = (u16)a;
    v.hf_amp = (u16)b;
    out[i] = v;
    on |= s2_haptic_on(&v);
  }
  pthread_mutex_unlock(&g_j2hdlk);
  return on;
}
static void j2_on_report(Joy2Link* l, const uint8_t* raw, size_t n, uint64_t t, void* user) {
  J2Slot* s = user;
  (void)raw;
  (void)n;
  pthread_mutex_lock(&g_j2lk);
  j2half_feed(&s->h, &l->dev, t);
  pthread_mutex_unlock(&g_j2lk);
}
static void j2_on_log(Joy2Link* l, const char* line) {
  LOG("joy2: %s: %s\n", ((J2Slot*)l->user)->addr, line);
}
static void* j2_link_thread(void* arg) {
  J2Slot* s = arg;
  char err[200] = "";
  int fd = -1, was_live = 0;
  /* A Joy-Con woken by a button calls for a few seconds only, and an adapter starts one connection at a time: short turns (2 s), so that
     two waiting Joy-Cons take them in turn (with 8 s turns one that had stopped calling kept the other waiting until it had stopped
     too: 20 s and more to connect, 2026-12-30). About 40 s in all; one with Sync held calls all the time. */
  int tries = s->pair ? 3 : 20, turn = s->pair ? 8000 : 2000;
  for(int i = 0; i < tries && fd < 0 && !g_quit; i++) {
    pthread_mutex_lock(&g_j2connect);
    fd = joy2_connect(g_j2adapter, s->addr, s->random, turn, err, sizeof err);
    pthread_mutex_unlock(&g_j2connect);
    if(fd < 0) {
      if(s->pair || i == tries - 1) LOG("joy2: %s: try %d: %s\n", s->addr, i + 1, err);
      usleep(s->pair ? 300000 : 20000);
    }
  }
  if(fd >= 0 && joy2_start(&s->l, fd, 0, 1)) {
    if(s->l.pid == S2_PID_JOYCON_L || s->l.pid == S2_PID_JOYCON_R) {
      s->right = s->l.pid == S2_PID_JOYCON_R;
      pthread_mutex_lock(&g_j2lk);
      s->h.right = s->right;
      s->live_ns = plat_ns();
      pthread_mutex_unlock(&g_j2lk);
      s->state = 2;
      was_live = 1;
      LOG("joy2: %s: Joy-Con 2 (%s) connected: stick calibration %s, sensors 0x%02x, serial %s\n", s->addr, s->right ? "right" : "left",
          s->l.cal_from == 2 ? "the player's own" : s->l.cal_from ? "factory" : "typical values", s->l.features, s->l.serial);
      /* SWR_JOY2_BOND=1: a Joy-Con found with Sync held is given this PC as its console, so that next time a button press connects it */
      if(s->pair && getenv("SWR_JOY2_BOND") && *getenv("SWR_JOY2_BOND") == '1') {
        if(joy2_bond(&s->l, g_j2adapter))
          LOG("joy2: %s Joy-Con 2 paired with this PC: from now on a press of one of its buttons connects it, no Sync (it no longer wakes its Switch 2 until paired with that again)\n", s->right ? "right" : "left");
        else
          LOG("joy2: %s Joy-Con 2: pairing with this PC stopped (%s): it plays now, but needs Sync again next time\n", s->right ? "right" : "left", s->l.err);
      }
      u64 next_rum = 0, stat_ns = plat_ns();
      u8 seq = 0;
      int rum_was = 0; /* silent packets still to send */
      unsigned st_rep = 0, st_lost = 0, st_rum = 0, st_other = 0;
      static int rum_on = -1; /* SWR_JOY2_RUMBLE=0: no rumble packets (a test: do they cost reports?) */
      if(rum_on < 0) rum_on = !(getenv("SWR_JOY2_RUMBLE") && *getenv("SWR_JOY2_RUMBLE") == '0');
      while(!g_quit) {
        if(s->led) s->l.led = s->led;
        if(!joy2_pump(&s->l, 5)) break;
        u64 now = plat_ns();
        if(now >= next_rum) { /* a rumble packet holds three 5 ms samples */
          next_rum = now - next_rum < 15000000ull ? next_rum + 15000000ull : now + 15000000ull; /* 15 ms on average */
          pthread_mutex_lock(&g_j2lk);
          float lo = now < s->rum_until ? s->rum_lo : 0, hi = now < s->rum_until ? s->rum_hi : 0;
          pthread_mutex_unlock(&g_j2lk);
          int hd = vkc_int("rumble_hd", 100), on;
          s2_haptic three[3];
          if(hd > 0) on = j2_hd_samples(s, now, vkc_int("rumble_strength", 130) > 0 ? s->hd_pc * (hd > 400 ? 400 : hd) / 100 : 0, three);
          else {
            on = lo > 0 || hi > 0;
            s2_rumble_cap(&lo, &hi);
            three[0] = three[1] = three[2] = s2_haptic_from(lo, 160.f, hi, 320.f);
          }
          if(rum_on && (on || rum_was)) { /* and two silent packets that got out when it ends, so that it never stays on */
            int sent = joy2_rumble(&s->l, three, seq++);
            st_rum += sent != 0;
            rum_was = on ? 2 : rum_was - (sent != 0);
          }
        }
        if(now - stat_ns >= 30000000000ull) { /* every 30 s: what arrived, what its clock says is missing, what was sent to it */
          pthread_mutex_lock(&g_j2lk);
          unsigned rep = s->h.reports, lost = s->h.lost;
          pthread_mutex_unlock(&g_j2lk);
          LOG("joy2: %s Joy-Con 2: last %.0f s: %.1f reports a second, %u lost (%.0f%%); sent to it: %u rumble packets, %u answered commands\n", s->right ? "right" : "left",
              (now - stat_ns) / 1e9, (rep - st_rep) / ((now - stat_ns) / 1e9), lost - st_lost, 100.0 * (lost - st_lost) / ((rep - st_rep) + (lost - st_lost) + 1e-9), st_rum, s->l.others - st_other);
          st_rep = rep;
          st_lost = lost;
          st_rum = 0;
          st_other = s->l.others;
          stat_ns = now;
        }
      }
      LOG("joy2: %s: Joy-Con 2 (%s) gone%s%s (%u reports, %u lost by its clock)\n", s->addr, s->right ? "right" : "left", s->l.err[0] ? ": " : "",
          s->l.err, s->h.reports, s->h.lost);
    } else
      LOG("joy2: %s: a Switch 2 controller that is not a Joy-Con (product %04x): not supported yet\n", s->addr, s->l.pid);
  } else
    LOG("joy2: %s: not connected: %s\n", s->addr, fd < 0 ? err : s->l.err);
  joy2_close(&s->l);
  if(was_live) g_j2lost = 1;
  s->state = 3;
  return NULL;
}
static void j2_connect_to(const char* addr, int random, int pair) {
  pthread_mutex_lock(&g_j2lk);
  int k = -1;
  for(int i = 0; i < J2_SLOTS; i++)
    if(g_j2slot[i].state && g_j2slot[i].state != 3 && !strcasecmp(g_j2slot[i].addr, addr)) k = -2; /* already ours */
  for(int i = 0; i < J2_SLOTS && k == -1; i++)
    if(!g_j2slot[i].state) k = i;
  if(k >= 0) {
    J2Slot* s = &g_j2slot[k];
    memset(s, 0, sizeof *s);
    snprintf(s->addr, sizeof s->addr, "%s", addr);
    s->random = random;
    s->pair = pair;
    s->l.fd = -1;
    s->l.on_report = j2_on_report;
    s->l.log = j2_on_log;
    s->l.user = s;
    s->hd_player = -1;
    s->state = 1;
  }
  pthread_mutex_unlock(&g_j2lk);
  if(k < 0) return;
  pthread_t t;
  if(pthread_create(&t, NULL, j2_link_thread, &g_j2slot[k]) == 0) pthread_detach(t);
  else g_j2slot[k].state = 3;
}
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
/* one search: the helper's lines are "ADAPTER <address>", "HEARD ..." (said as they come), then "FOUND <address> <public|random> <product>"
   for each controller in pairing mode once the search has stopped */
static void j2_search(const char* py, const char* find, int count, int look) {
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
    execlp(py, py, find, "--count", c1, "--look", c2, (char*)NULL);
    _exit(127);
  }
  close(pfd[1]);
  J2Lines r = {.fd = pfd[0]};
  LOG("joy2: looking for Switch 2 Joy-Cons for up to %d s: press a button on one paired with this PC, or hold Sync until its lights sweep\n", look);
  while(j2_next_line(&r, line, sizeof line)) {
    char a[32], ty[16], how[8];
    unsigned pid;
    line[strcspn(line, "\r\n")] = 0;
    if(sscanf(line, "ADAPTER %17s", a) == 1) snprintf(g_j2adapter, sizeof g_j2adapter, "%s", a);
    else if(sscanf(line, "FOUND %17s %15s %x %7s", a, ty, &pid, how) == 4) {
      if(g_j2adapter[0] && !g_quit) j2_connect_to(a, !strcmp(ty, "random"), !strcmp(how, "pair"));
    } else if(line[0])
      LOG("joy2: %s\n", line);
  }
  close(pfd[0]);
  int st;
  waitpid(c, &st, 0);
}
static void* j2_mgr_thread(void* arg) {
  (void)arg;
  const char *py = getenv("SWR_PYTHON"), *find = getenv("SWR_JOY2_FIND"), *e;
  int want = (e = getenv("SWR_JOY2_COUNT")) && atoi(e) >= 1 && atoi(e) <= J2_SLOTS ? atoi(e) : 2;
  int look = (e = getenv("SWR_JOY2_LOOK")) && atoi(e) >= 5 ? atoi(e) : 90, first = 1;
  /* SWR_JOY2_KNOWN="<adapter> <address>/<p|r> ...": the Joy-Cons Game Shelf's home screen held until this game started. They are
     connected straight, the moment a button is pressed, with no search before; the search follows if one does not come */
  if((e = getenv("SWR_JOY2_KNOWN")) && strlen(e) < 200) {
    char b[200], *sv = NULL, *t;
    int n = 0;
    snprintf(b, sizeof b, "%s", e);
    for(t = strtok_r(b, " ", &sv); t; t = strtok_r(NULL, " ", &sv), n++) {
      if(!n) { if(strlen(t) != 17) break; snprintf(g_j2adapter, sizeof g_j2adapter, "%s", t); continue; }
      if(strlen(t) != 19 || t[17] != '/') continue;
      int random = t[18] == 'r';
      t[17] = 0;
      LOG("joy2: %s was on Game Shelf's home screen: press a button on it\n", t);
      j2_connect_to(t, random, 0);
    }
  }
  while(!g_quit) {
    int have = 0;
    for(int i = 0; i < J2_SLOTS; i++) have += g_j2slot[i].state == 1 || g_j2slot[i].state == 2;
    if(have < want && (first || g_j2lost)) {
      first = g_j2lost = 0;
      j2_search(py, find, want - have, look);
    } else
      usleep(500000);
  }
  return NULL;
}

/* ---- the controllers, as SDL would show them (pad thread) */
static int j2_is(void* g) {
  return (J2Dev*)g >= g_j2dev && (J2Dev*)g < g_j2dev + J2_SLOTS;
}
static J2View j2_view(const J2Dev* d) {
  J2View v = {d->kind, d->l >= 0 ? &d->sl : NULL, d->r >= 0 ? &d->sr : NULL};
  return v;
}
static J2Dev* j2_listed(int k) { /* the k-th controller SDL would list */
  for(int i = 0; i < J2_SLOTS; i++)
    if(g_j2dev[i].on && !g_j2dev[i].dead && !k--) return &g_j2dev[i];
  return NULL;
}
static void j2_make(char kind, int l, int r) {
  for(int i = 0; i < J2_SLOTS; i++) {
    J2Dev* d = &g_j2dev[i];
    if(d->on) continue;
    memset(d, 0, sizeof *d);
    d->on = 1;
    d->kind = kind;
    d->l = l;
    d->r = r;
    d->inst = g_j2inst++;
    /* (letters and digits only: what players= keeps) */
    snprintf(d->serial, sizeof d->serial, "%.11s%s%.11s", l >= 0 ? g_j2slot[l].l.serial : "", l >= 0 && r >= 0 ? "." : "", r >= 0 ? g_j2slot[r].l.serial : "");
    if(l >= 0) { g_j2slot[l].dev = i + 1; g_j2slot[l].h.qn = 0; g_j2slot[l].h.mouse_dx = g_j2slot[l].h.mouse_dy = 0; }
    if(r >= 0) { g_j2slot[r].dev = i + 1; g_j2slot[r].h.qn = 0; g_j2slot[r].h.mouse_dx = g_j2slot[r].h.mouse_dy = 0; }
    LOG("joy2: %s\n", kind == 'J' ? "a left and a right Joy-Con 2 play as one pair" : kind == 'L' ? "a left Joy-Con 2 plays on its own" : "a right Joy-Con 2 plays on its own");
    return;
  }
}
/* a motion sample of a seat's native controller for the game's Npad IMU: imu_side_feed's second half (the sample is in the console's frame already) */
static void j2_imu(int s, int side, ImuSide* m, const J2Sample* q, char kind) {
  Seat* t = &g_seat[s];
  float acc[3], gy[3];
  memcpy(acc, q->acc, sizeof acc);
  memcpy(gy, q->gyro, sizeof gy);
  if(kind != 'J') { /* one alone goes in sideways, as SDL's does: svc_hid.c turns a lone Joy-Con upright */
    j2_sideways(kind, acc);
    j2_sideways(kind, gy);
  }
  if(t->tune.gyro != 100)
    for(int i = 0; i < 3; i++) gy[i] *= t->tune.gyro / 100.0f;
  if(t->tune.ginv & 2) gy[0] = -gy[0];
  if(t->tune.ginv & 1) gy[2] = -gy[2];
  m->seen_ns = plat_ns();
  t->beat_ev++;
  imu_rest_update(&m->rest, acc, gy);
  for(int i = 0; i < 3; i++) gy[i] -= m->rest.off[i];
  extern void hid_imu_sample(int p, int side, const float acc[3], const float gyro[3], u64 t_ns);
  hid_imu_sample(s, side, acc, gy, q->t_us * 1000ull);
  t->beat_sent++;
}
/* every pass of the pad thread: which controllers there are, this pass's copy of their state, their motion samples and mouse to the game */
static void j2_tick(void) {
  if(!g_j2on) return;
  u64 now = plat_ns();
  int paired = g_joy_paired != 0, connecting = 0, lone[2] = {-1, -1};
  pthread_mutex_lock(&g_j2lk);
  for(int i = 0; i < J2_SLOTS; i++) {
    J2Slot* s = &g_j2slot[i];
    connecting |= s->state == 1;
    if(s->state == 2 && s->dev && g_j2dev[s->dev - 1].kind != 'J') lone[s->right] = i;
    if(s->state == 2 && !s->dev) lone[s->right] = i;
  }
  for(int i = 0; i < J2_SLOTS; i++) { /* controllers that lost a half, or that the Joy-Cons row (pairs / one per player) no longer fits */
    J2Dev* d = &g_j2dev[i];
    if(!d->on || d->dead) continue;
    int bad = (d->l >= 0 && g_j2slot[d->l].state != 2) || (d->r >= 0 && g_j2slot[d->r].state != 2);
    if(d->kind == 'J' ? !paired : paired && lone[0] >= 0 && lone[1] >= 0) bad = 1;
    if(!bad) continue;
    d->dead = 1;
    if(d->l >= 0) g_j2slot[d->l].dev = 0;
    if(d->r >= 0) g_j2slot[d->r].dev = 0;
  }
  for(int i = 0; i < J2_SLOTS; i++) {
    if(g_j2dev[i].on && g_j2dev[i].dead && !g_j2dev[i].open) g_j2dev[i].on = 0;
    if(g_j2slot[i].state == 3 && !g_j2slot[i].dev) g_j2slot[i].state = 0;
  }
  int fl = -1, fr = -1;
  for(int i = 0; i < J2_SLOTS; i++)
    if(g_j2slot[i].state == 2 && !g_j2slot[i].dev) *(g_j2slot[i].right ? &fr : &fl) = i;
  if(paired && fl >= 0 && fr >= 0) j2_make('J', fl, fr);
  else
    for(int k = 0; k < 2; k++) {
      int i = k ? fr : fl;
      /* with pairs wanted, one that connected first waits a moment for the other, so it does not sit down alone and get up again */
      if(i < 0 || (paired && connecting && now - g_j2slot[i].live_ns < 12000000000ull)) continue;
      j2_make(k ? 'R' : 'L', k ? -1 : i, k ? i : -1);
    }
  for(int i = 0; i < J2_SLOTS; i++) {
    J2Dev* d = &g_j2dev[i];
    if(!d->on || d->dead) continue;
    for(int k = 0; k < 2; k++) {
      int si = k ? d->r : d->l;
      if(si < 0) continue;
      J2Half* h = &g_j2slot[si].h;
      *(k ? &d->sr : &d->sl) = *h;
      h->qn = 0;
      h->mouse_dx = h->mouse_dy = 0;
    }
  }
  pthread_mutex_unlock(&g_j2lk);
  int real = 0;
  for(int i = 0; i < J2_SLOTS; i++) {
    J2Dev* d = &g_j2dev[i];
    if(!d->on || d->dead || !d->open) continue;
    int s = 0;
    while(s < SWR_PLAYERS && g_seat[s].gc != (SDLGC*)d) s++;
    for(int k = 0; k < 2; k++) { /* whose rumble its halves play */
      int si = k ? d->r : d->l;
      if(si < 0) continue;
      g_j2slot[si].hd_solo = d->kind != 'J';
      g_j2slot[si].hd_pc = s < SWR_PLAYERS ? g_seat[s].tune.rumble : 0;
      g_j2slot[si].hd_player = s < SWR_PLAYERS ? s : -1;
    }
    if(s == SWR_PLAYERS) continue;
    Seat* t = &g_seat[s];
    for(int k = 0; k < 2 && t->motion; k++) {
      const J2Half* h = k ? &d->sr : &d->sl;
      if((k ? d->r : d->l) < 0) continue;
      for(unsigned q = 0; q < h->qn; q++) j2_imu(s, d->kind == 'J' ? k : -1, &t->imu[d->kind == 'J' ? k : 2], &h->q[(h->qh + q) % J2_Q], d->kind);
    }
    const J2Half* m = d->kind == 'L' ? &d->sl : &d->sr; /* the mouse of player 1: the right Joy-Con's in a pair (svc_hid.c hid_jcms_state) */
    if(s == 0 && m->mouse_have) {
      extern volatile int g_jcms_mouse_dx, g_jcms_mouse_dy;
      __atomic_fetch_add(&g_jcms_mouse_dx, m->mouse_dx, __ATOMIC_RELAXED);
      __atomic_fetch_add(&g_jcms_mouse_dy, m->mouse_dy, __ATOMIC_RELAXED);
      g_jcms_real_up = m->mouse_up;
      real = 1;
    }
  }
  g_jcms_real_on = real;
}

/* ---- SDL's functions, answered here for our controllers */
static int j2w_NumJoysticks(void) {
  int n = j2r.NumJoysticks(), k = 0;
  while(j2_listed(k)) k++;
  return n + k;
}
static int j2w_IsGameController(int i) {
  int n = j2r.NumJoysticks();
  return i < n ? j2r.IsGameController(i) : j2_listed(i - n) != NULL;
}
static SDLGC* j2w_Open(int i) {
  int n = j2r.NumJoysticks();
  if(i < n) return j2r.Open(i);
  J2Dev* d = j2_listed(i - n);
  if(d) d->open = 1;
  return d;
}
static int j2w_DeviceInstance(int i) {
  int n = j2r.NumJoysticks();
  if(i < n) return j2r.DeviceInstance(i);
  J2Dev* d = j2_listed(i - n);
  return d ? d->inst : -1;
}
static SDLGUID j2w_DeviceGUID(int i) {
  int n = j2r.NumJoysticks();
  if(i < n) return j2r.DeviceGUID(i);
  J2Dev* d = j2_listed(i - n);
  SDLGUID g = {{0x05, 0, 0, 0, 0x7e, 0x05, 0, 0, 0x66, 0x20, 0, 0, 'j', '2', d ? (u8)d->kind : 0, 0}}; /* SDL's shape: bus, vendor, product */
  if(d && d->kind == 'L') g.d[8] = 0x67;
  if(d && d->kind == 'J') g.d[8] = 0x68;
  return g;
}
static int j2w_Attached(SDLGC* g) {
  return j2_is(g) ? ((J2Dev*)g)->on && !((J2Dev*)g)->dead : j2r.Attached(g);
}
static void j2w_Close(SDLGC* g) {
  if(j2_is(g)) ((J2Dev*)g)->open = 0;
  else j2r.Close(g);
}
static u8 j2w_Button(SDLGC* g, int b) {
  if(!j2_is(g)) return j2r.Button(g, b);
  J2View v = j2_view(g);
  return (u8)j2_button(&v, b);
}
static i16 j2w_Axis(SDLGC* g, int a) {
  if(!j2_is(g)) return j2r.Axis(g, a);
  J2View v = j2_view(g);
  return (i16)j2_axis(&v, a);
}
static const char* j2w_Name(SDLGC* g) {
  if(!j2_is(g)) return j2r.Name(g);
  char k = ((J2Dev*)g)->kind;
  return k == 'J' ? "Joy-Con (L/R)" : k == 'L' ? "Joy-Con (L)" : "Joy-Con (R)"; /* as SDL names Switch 1 ones; seat_take adds S2 */
}
static int j2w_Rumble(SDLGC* g, u16 lo, u16 hi, u32 ms) {
  if(!j2_is(g)) return j2r.Rumble ? j2r.Rumble(g, lo, hi, ms) : -1;
  J2Dev* d = g;
  pthread_mutex_lock(&g_j2lk);
  for(int k = 0; k < 2; k++) {
    int si = k ? d->r : d->l;
    if(si < 0) continue;
    g_j2slot[si].rum_lo = lo / 65535.0f;
    g_j2slot[si].rum_hi = hi / 65535.0f;
    g_j2slot[si].rum_until = plat_ns() + (u64)ms * 1000000ull;
  }
  pthread_mutex_unlock(&g_j2lk);
  return 0;
}
static int j2w_HasSensor(SDLGC* g, int k) {
  if(!j2_is(g)) return j2r.HasSensor(g, k);
  return k == 1 || k == 2 || (k >= 3 && k <= 6 && ((J2Dev*)g)->kind == 'J');
}
static int j2w_SetSensorEnabled(SDLGC* g, int k, int on) {
  return j2_is(g) ? 0 : j2r.SetSensorEnabled(g, k, on);
}
static int j2w_GetSensorData(SDLGC* g, int k, float* out, int n) {
  if(!j2_is(g)) return j2r.GetSensorData(g, k, out, n);
  J2View v = j2_view(g);
  float o[3] = {0, 0, 0};
  int r = j2_sensor(&v, k, o);
  if(r) memset(o, 0, sizeof o), r = 0; /* no report yet: at rest, not a refused read */
  memcpy(out, o, (size_t)(n < 3 ? n : 3) * sizeof(float));
  return r;
}
static const char* j2w_Serial(SDLGC* g) {
  return j2_is(g) ? ((J2Dev*)g)->serial : j2r.Serial(g);
}
static void j2w_SetPlayerIndex(SDLGC* g, int s) {
  if(!j2_is(g)) {
    if(j2r.SetPlayerIndex) j2r.SetPlayerIndex(g, s);
    return;
  }
  J2Dev* d = g;
  if(d->l >= 0) g_j2slot[d->l].led = s2_led_pattern[s & 7];
  if(d->r >= 0) g_j2slot[d->r].led = s2_led_pattern[s & 7];
}
static const char* j2w_Path(SDLGC* g) {
  return j2_is(g) ? NULL : j2r.Path ? j2r.Path(g) : NULL;
}
static int j2w_GetType(SDLGC* g) {
  if(!j2_is(g)) return j2r.GetType(g);
  char k = ((J2Dev*)g)->kind;
  return k == 'J' ? 13 : k == 'L' ? 11 : 12; /* SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_PAIR / _LEFT / _RIGHT */
}
/* after sdl_load, on the pad thread */
static void j2_install(void) {
  const char* e = getenv("SWR_JOY2_BLE");
  if(!e || *e != '1') return;
  if(!getenv("SWR_PYTHON") || !getenv("SWR_JOY2_FIND")) {
    LOG("joy2: SWR_JOY2_BLE=1 but the game was not started through run-game (no SWR_JOY2_FIND): no Switch 2 Joy-Cons\n");
    return;
  }
  if(!sdl.DeviceInstance || !sdl.DeviceGUID || !sdl.Serial || !sdl.GetType || !sdl.HasSensor || !sdl.SetSensorEnabled || !sdl.GetSensorData || !sdl.PeepEvents) {
    LOG("joy2: this SDL is too old for the Switch 2 Joy-Cons (2.26 or newer)\n");
    return;
  }
  j2r = sdl;
  sdl.NumJoysticks = j2w_NumJoysticks;
  sdl.IsGameController = j2w_IsGameController;
  sdl.Open = j2w_Open;
  sdl.DeviceInstance = j2w_DeviceInstance;
  sdl.DeviceGUID = j2w_DeviceGUID;
  sdl.Attached = j2w_Attached;
  sdl.Close = j2w_Close;
  sdl.Button = j2w_Button;
  sdl.Axis = j2w_Axis;
  sdl.Name = j2w_Name;
  sdl.Rumble = j2w_Rumble;
  sdl.HasSensor = j2w_HasSensor;
  sdl.SetSensorEnabled = j2w_SetSensorEnabled;
  sdl.GetSensorData = j2w_GetSensorData;
  sdl.Serial = j2w_Serial;
  sdl.SetPlayerIndex = j2w_SetPlayerIndex;
  sdl.Path = j2w_Path;
  sdl.GetType = j2w_GetType;
  g_j2on = 1;
  pthread_t t;
  if(pthread_create(&t, NULL, j2_mgr_thread, NULL) == 0) pthread_detach(t);
  LOG("joy2: Switch 2 Joy-Cons over Bluetooth are on (SWR_JOY2_BLE=1)\n");
}
