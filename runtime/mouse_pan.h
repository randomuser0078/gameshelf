/* The mouse as the right stick, by panning (b8; ini mouse_stick=pan, the default; mouse_stick=speed is the old scheme for one round).
   The old scheme turned the movement over the last >= 8 ms into a speed, held until the next look: a small movement gave a deflection
   inside the game's dead zone and the camera did not move at all, and the stick jumped between looks.
   Here every movement adds to a held deflection, and time lets it fade: the camera turns while the mouse moves and settles quickly when
   it stops, whatever the mouse's report rate, the frame rate or how often the game reads the pad. A movement that leaves the deflection
   under MPAN_LEAST (0.2 of full) lifts it to that, past the dead zone, so the smallest movement turns the camera. The idea is yuzu's
   "mouse panning"; the numbers are the ones other Switch recomps settled on for a mouse (written here from their description):
   0.03 of full deflection per count at sensitivity 1, a 10 ms tick that keeps 1 - c^2 * decay of it (c = the deflection, at most 1)
   and drops at least min_decay, decay 30% and min_decay 20% (it stops within ~0.1 s); the held deflection is cut to 1.5 (past the edge,
   so a steady turn is easy to hold) and shown at most 1. SWR_MOUSE_DECAY / SWR_MOUSE_MIN_DECAY (percent) change the two rates. */
#ifndef MOUSE_PAN_H
#define MOUSE_PAN_H
#include <math.h>
#include <stdlib.h>

#define MPAN_TICK_NS 10000000ull
#define MPAN_LEAST 0.2
#define MPAN_PER_COUNT 0.03

typedef struct {
  double x, y;
  unsigned long long tick;
  double ox, oy, ex, ey, idle; /* even mode: the turn still owed (stick-seconds, y up), what the last read showed, seconds without movement */
} MousePan; /* deflection, stick units, y up; the last tick's time */

static void mouse_pan_reset(MousePan* p, unsigned long long now) {
  p->x = p->y = 0;
  p->ox = p->oy = p->ex = p->ey = p->idle = 0;
  p->tick = now;
}

/* mouse_stick=even (2026-12-28). Panning above turns the camera by a different amount for the same hand movement: a slow movement is
   lifted to MPAN_LEAST however small it is, a fast one is cut at the stick's edge (measured: 1000 counts turn 2.0 stick-seconds at
   100 counts/s and 0.15 at 10000, and the sensitivity changes nothing for the fast ones). Here the movement is kept as a turn that is
   owed (MEVEN_PER_COUNT stick-seconds a raw count at sensitivity 1) and paid by the stick: what a read shows is charged for the time until
   the next read. The stick shows owed / MEVEN_SMOOTH, at most 1, at least MPAN_LEAST (past the dead zone), and never more than what is
   owed over one read's time: a remainder smaller than that waits for more movement and is dropped after 0.1 s of none. The camera cannot
   turn faster than the game turns it at full stick, so at most MEVEN_BACKLOG seconds of full stick are owed: beyond that a fast
   movement is still cut, and the camera stops that long after the hand does. */
#define MEVEN_PER_COUNT 0.0006 /* (raw counts; user-set in Splatoon Raiders, the game's own camera sensitivity at its highest) */
#define MEVEN_SMOOTH 0.04
#define MEVEN_BACKLOG 0.15
static void mouse_even_read(MousePan* p, int dx, int dy, double sens, unsigned long long now, int* rx, int* ry) {
  double dt = now > p->tick ? (now - p->tick) / 1e9 : 0;
  p->tick = now;
  if(dt > 2) {
    p->ox = p->oy = p->ex = p->ey = 0;
    dt = 0;
  }
  double owed = sqrt(p->ox * p->ox + p->oy * p->oy), paid = sqrt(p->ex * p->ex + p->ey * p->ey) * dt;
  if(paid >= owed)
    p->ox = p->oy = 0;
  else if(paid > 0) { /* (what was shown pointed along what was owed) */
    p->ox -= p->ex * dt;
    p->oy -= p->ey * dt;
  }
  if(dx || dy) {
    double k = sens * MEVEN_PER_COUNT;
    p->ox += dx * k;
    p->oy -= dy * k;
    p->idle = 0;
  } else if((p->idle += dt) > 0.1)
    p->ox = p->oy = 0;
  owed = sqrt(p->ox * p->ox + p->oy * p->oy);
  if(owed > MEVEN_BACKLOG) {
    p->ox *= MEVEN_BACKLOG / owed;
    p->oy *= MEVEN_BACKLOG / owed;
    owed = MEVEN_BACKLOG;
  }
  double step = dt > 0.001 && dt < 0.05 ? dt : 1 / 60.0, d = owed / MEVEN_SMOOTH;
  if(d > 1) d = 1;
  if(d < MPAN_LEAST) d = MPAN_LEAST;
  if(d * step > owed) d = owed / step; /* never more than is owed */
  if(d < MPAN_LEAST || owed <= 0) {
    p->ex = p->ey = 0; /* too little for one read past the dead zone: it waits */
  } else {
    p->ex = p->ox / owed * d;
    p->ey = p->oy / owed * d;
  }
  *rx = (int)lround(p->ex * 32767.0);
  *ry = (int)lround(p->ey * 32767.0);
}

static double mouse_pan_rate(const char* name, double fallback) {
  const char* e = getenv(name);
  if(!e || !*e) return fallback;
  double v = atof(e) / 100.0;
  return v < 0 ? 0 : v > 1 ? 1 : v;
}

/* One read of the controller: the ticks since the last read fade the held deflection, the movement since then (dx right, dy down, in
   the backend's counts) is added, and the right stick is what is held (*rx, *ry: -32767..32767, y up). sens: 0.1..5 */
static void mouse_pan_read(MousePan* p, int dx, int dy, double sens, unsigned long long now, int* rx, int* ry) {
  static double decay = -1, min_decay;
  if(decay < 0) {
    decay = mouse_pan_rate("SWR_MOUSE_DECAY", 0.30);
    min_decay = mouse_pan_rate("SWR_MOUSE_MIN_DECAY", 0.20);
  }
  if(now > p->tick) {
    unsigned long long n = (now - p->tick) / MPAN_TICK_NS;
    if(n > 200) {
      p->x = p->y = 0;
      p->tick = now;
    } /* (2 s without a read: nothing is left to fade) */
    else
      for(; n; n--, p->tick += MPAN_TICK_NS) {
        double len = sqrt(p->x * p->x + p->y * p->y), c = len < 1 ? len : 1, keep = 1 - c * c * decay, most = 1 - min_decay;
        if(keep > most) keep = most;
        if(keep < 0) keep = 0;
        p->x *= keep;
        p->y *= keep;
        if(fabs(p->x) < 1e-6 && fabs(p->y) < 1e-6) {
          p->x = p->y = 0;
        }
      }
  } else
    p->tick = now;
  if(dx || dy) {
    double k = sens * MPAN_PER_COUNT;
    p->x += dx * k;
    p->y -= dy * k;
    double len = sqrt(p->x * p->x + p->y * p->y);
    if(len > 0 && len < MPAN_LEAST) {
      p->x *= MPAN_LEAST / len;
      p->y *= MPAN_LEAST / len;
    }
  }
  double len = sqrt(p->x * p->x + p->y * p->y);
  if(len > 1.5) {
    p->x *= 1.5 / len;
    p->y *= 1.5 / len;
    len = 1.5;
  }
  double show = len > 1 ? 1 / len : 1;
  *rx = (int)lround(p->x * show * 32767.0);
  *ry = (int)lround(p->y * show * 32767.0);
}
#endif
