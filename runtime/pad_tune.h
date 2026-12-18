/* b24 controller tuning (2026-12-10): per controller, remembered by the same id as the player seats (GUID + serial, backend_x11.c dev_id):
   each stick's dead zone and sensitivity, inverted stick axes, rumble strength, motion (gyro) sensitivity and inverted motion axes.
   ini [Controls] pad_tuning=ID,dzl,dzr,sensl,sensr,invl,invr,rumble,gyro,ginv|ID,...   (Game Shelf writes it at launch, the pause
   menu's Controller tuning page while the game runs). A controller not listed, or listed with every value at its default, plays exactly
   as before b24: the per-axis 7000 dead zone and no scaling (pt_stick's first branch), full rumble, motion as measured.
     dz     0..50   % of the stick's travel that counts as centred (default 21 = the old 7000). A changed dead zone or sensitivity is
                    round (radial) and rescaled, so the stick starts moving from zero just past it instead of jumping to 21%
     sens   50..200 % how fast the stick reaches full tilt past the dead zone (150: full tilt two thirds of the way out; 50: half speed)
     inv    0..3    bit 0 left-right, bit 1 up-down, per stick
     rumble 0..100  % of the game's rumble (0 = none)
     gyro   25..300 % of the measured turn rate (the gravity pull in svc_hid.c still levels the controller over about a second)
     ginv   0..3    bit 0 left-right (turning), bit 1 up-down (tilting)
   Pure functions, no state: tests/pad_tune_test.c */
#ifndef PAD_TUNE_H
#define PAD_TUNE_H
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PT_DZ_DEF 21
#define PT_LEGACY_DZ 7000
#define PT_MAX 16 /* controllers remembered */
#define PT_ID 72  /* backend_x11.c Seat.id */

typedef struct {
  char id[PT_ID];
  int dz[2];   /* left, right stick */
  int sens[2];
  int inv[2];
  int rumble;
  int gyro;
  int ginv;
} PadTune;

static inline void pt_default(PadTune* t, const char* id) {
  memset(t, 0, sizeof *t);
  if(id) { /* (ids are checked shorter than PT_ID; a longer one is cut) */
    size_t n = strlen(id);
    memcpy(t->id, id, n < PT_ID ? n : PT_ID - 1);
  }
  t->dz[0] = t->dz[1] = PT_DZ_DEF;
  t->sens[0] = t->sens[1] = 100;
  t->rumble = 100;
  t->gyro = 100;
}
static inline int pt_clamp(int v, int lo, int hi) {
  return v < lo ? lo : v > hi ? hi : v;
}
static inline void pt_fix(PadTune* t) {
  for(int k = 0; k < 2; k++) {
    t->dz[k] = pt_clamp(t->dz[k], 0, 50);
    t->sens[k] = pt_clamp(t->sens[k], 50, 200);
    t->inv[k] = pt_clamp(t->inv[k], 0, 3);
  }
  t->rumble = pt_clamp(t->rumble, 0, 100);
  t->gyro = pt_clamp(t->gyro, 25, 300);
  t->ginv = pt_clamp(t->ginv, 0, 3);
}
static inline int pt_stick_default(const PadTune* t, int k) {
  return t->dz[k] == PT_DZ_DEF && t->sens[k] == 100;
}
static inline int pt_is_default(const PadTune* t) {
  return pt_stick_default(t, 0) && pt_stick_default(t, 1) && !t->inv[0] && !t->inv[1] && t->rumble == 100 && t->gyro == 100 &&
         !t->ginv;
}
static inline int32_t pt_neg(int32_t v) {
  return v <= -32767 ? 32767 : -v;
}
/* one stick (k: 0 left, 1 right) in the Switch's orientation (y up), -32768..32767 each */
static inline void pt_stick(const PadTune* t, int k, int32_t* x, int32_t* y) {
  int32_t a = *x, b = *y;
  if(pt_stick_default(t, k)) { /* exactly as before b24: each axis on its own */
    if(a > -PT_LEGACY_DZ && a < PT_LEGACY_DZ) a = 0;
    if(b > -PT_LEGACY_DZ && b < PT_LEGACY_DZ) b = 0;
  } else {
    double r = sqrt((double)a * a + (double)b * b), d = t->dz[k] * 32767.0 / 100.0;
    if(r <= d || r <= 0) {
      a = b = 0;
    } else {
      double m = (r - d) / (32767.0 - d) * t->sens[k] / 100.0;
      if(m > 1) m = 1;
      double sx = a / r * m * 32767.0, sy = b / r * m * 32767.0;
      a = (int32_t)lrint(sx < -32767 ? -32767 : sx > 32767 ? 32767 : sx);
      b = (int32_t)lrint(sy < -32767 ? -32767 : sy > 32767 ? 32767 : sy);
    }
  }
  if(t->inv[k] & 1) a = pt_neg(a);
  if(t->inv[k] & 2) b = pt_neg(b);
  *x = a;
  *y = b;
}
/* an id as players= keeps it: letters, digits, '.', ':', '-', '_' (backend_x11.c dev_id); anything else ends the entry as unreadable */
static inline int pt_id_ok(const char* s, size_t n) {
  if(!n || n >= PT_ID) return 0;
  for(size_t i = 0; i < n; i++) {
    char c = s[i];
    if(!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '.' || c == ':' || c == '-' || c == '_'))
      return 0;
  }
  return 1;
}
/* pad_tuning= into tab (at most max); returns how many. Unreadable entries are skipped, missing numbers keep their default, a repeated
   id: the later one wins, entries with every value at its default are dropped */
static inline int pt_parse(const char* v, PadTune* tab, int max) {
  int n = 0;
  while(v && *v) {
    const char* e = strchr(v, '|');
    size_t len = e ? (size_t)(e - v) : strlen(v);
    char buf[256];
    if(len < sizeof buf) {
      memcpy(buf, v, len);
      buf[len] = 0;
      char* f = strchr(buf, ',');
      size_t idn = f ? (size_t)(f - buf) : len;
      if(pt_id_ok(buf, idn)) {
        PadTune t;
        buf[idn] = 0;
        pt_default(&t, buf);
        int* slot[9] = {&t.dz[0], &t.dz[1], &t.sens[0], &t.sens[1], &t.inv[0], &t.inv[1], &t.rumble, &t.gyro, &t.ginv};
        char* p = f ? f + 1 : NULL;
        for(int i = 0; i < 9 && p && *p; i++) {
          char* end;
          long x = strtol(p, &end, 10);
          if(end != p && (*end == ',' || !*end)) *slot[i] = (int)(x < -1000 ? -1000 : x > 1000 ? 1000 : x);
          p = strchr(p, ',');
          if(p) p++;
        }
        pt_fix(&t);
        int at = -1;
        for(int i = 0; i < n; i++)
          if(!strcmp(tab[i].id, t.id)) at = i;
        if(at >= 0) {
          if(pt_is_default(&t)) {
            memmove(&tab[at], &tab[at + 1], (size_t)(n - at - 1) * sizeof *tab);
            n--;
          } else
            tab[at] = t;
        } else if(!pt_is_default(&t) && n < max)
          tab[n++] = t;
      }
    }
    v = e ? e + 1 : NULL;
  }
  return n;
}
/* tab back into pad_tuning= (entries at their defaults left out); out "" when nothing is tuned */
static inline void pt_format(const PadTune* tab, int n, char* out, size_t cap) {
  size_t k = 0;
  if(cap) out[0] = 0;
  for(int i = 0; i < n; i++) {
    if(pt_is_default(&tab[i])) continue;
    const PadTune* t = &tab[i];
    int w = snprintf(out + k, cap - k, "%s%s,%d,%d,%d,%d,%d,%d,%d,%d,%d", k ? "|" : "", t->id, t->dz[0], t->dz[1], t->sens[0],
                     t->sens[1], t->inv[0], t->inv[1], t->rumble, t->gyro, t->ginv);
    if(w < 0 || (size_t)w >= cap - k) { /* no room: stop at the last whole entry */
      out[k] = 0;
      return;
    }
    k += (size_t)w;
  }
}
/* the entry for id (a copy, or the defaults) */
static inline PadTune pt_find(const PadTune* tab, int n, const char* id) {
  PadTune t;
  for(int i = 0; i < n; i++)
    if(id && id[0] && !strcmp(tab[i].id, id)) return tab[i];
  pt_default(&t, id);
  return t;
}
/* t into tab (replacing its id's entry; a default one removes it); returns the new count */
static inline int pt_put(PadTune* tab, int n, int max, const PadTune* t) {
  int at = -1;
  for(int i = 0; i < n; i++)
    if(!strcmp(tab[i].id, t->id)) at = i;
  if(pt_is_default(t)) {
    if(at >= 0) {
      memmove(&tab[at], &tab[at + 1], (size_t)(n - at - 1) * sizeof *tab);
      n--;
    }
    return n;
  }
  if(at >= 0)
    tab[at] = *t;
  else if(n < max)
    tab[n++] = *t;
  else { /* full: the oldest entry makes room */
    memmove(&tab[0], &tab[1], (size_t)(n - 1) * sizeof *tab);
    tab[n - 1] = *t;
  }
  return n;
}
#endif
