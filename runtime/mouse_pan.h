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
} MousePan; /* deflection, stick units, y up; the last tick's time */

static void mouse_pan_reset(MousePan* p, unsigned long long now) {
  p->x = p->y = 0;
  p->tick = now;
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
