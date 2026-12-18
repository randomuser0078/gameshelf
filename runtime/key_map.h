/* keyboard bindings (ini key_map): "key:guest" pairs, e.g. "x:a space:a Left:left w:ls_up".
   key = the platform's key name (X11 keysym names on Linux: x, space, Return, BackSpace, Shift_L, KP_Enter...),
   resolved through the callback, so this header stays pure C with no X11 dependency (tests compile it directly).
   guest = a b x y lstick rstick l r zl zr plus minus left up right down, or a stick direction:
   ls_left ls_up ls_right ls_down rs_left rs_up rs_right rs_down (the backend turns bits 40..47 into axes).
   An empty key_map means KEY_MAP_DEFAULT. A set key_map REPLACES the whole table (no merging), so a key moved to a
   new action stops doing the old one. One key may appear twice (both actions); several keys may share an action. */
#ifndef SWR_KEY_MAP_H
#define SWR_KEY_MAP_H
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define KEY_MAP_DEFAULT                                                                  \
  "x:a space:a z:b c:x v:y q:l e:r 1:zl 3:zr Return:plus KP_Enter:plus BackSpace:minus " \
  "Left:left Up:up Right:right Down:down a:ls_left w:ls_up d:ls_right s:ls_down j:rs_left i:rs_up l:rs_right k:rs_down"
#define KEY_MAP_MAX 96
/* mouse buttons in key_map (2026-12-09): mouse_left mouse_middle mouse_right mouse_back mouse_forward, e.g. "mouse_left:y". The backend
   resolves them to KEY_MOUSE_BASE + its button number (X11: 1 left, 2 middle, 3 right, 8 back, 9 forward); a bound button does its action
   whenever the menu is closed, and while the mouse is captured it replaces that button's own meaning (left ZR, right ZL, middle R-stick) */
#define KEY_MOUSE_BASE 0x20000000ul
static const struct {
  const char* name;
  int button;
  const char* label;
} KEY_MOUSE[] = {{"mouse_left", 1, "Left click"},
                 {"mouse_middle", 2, "Middle click"},
                 {"mouse_right", 3, "Right click"},
                 {"mouse_back", 8, "Mouse back button"},
                 {"mouse_forward", 9, "Mouse forward button"}};
static unsigned long key_mouse_code(const char* n) {
  for(unsigned i = 0; i < sizeof KEY_MOUSE / sizeof KEY_MOUSE[0]; i++)
    if(!strcmp(KEY_MOUSE[i].name, n)) return KEY_MOUSE_BASE + (unsigned long)KEY_MOUSE[i].button;
  return 0;
}
static const char* key_mouse_name(int button) {
  for(unsigned i = 0; i < sizeof KEY_MOUSE / sizeof KEY_MOUSE[0]; i++)
    if(KEY_MOUSE[i].button == button) return KEY_MOUSE[i].name;
  return NULL;
}

typedef struct {
  unsigned long key;
  uint64_t mask;
} KeyBind;
typedef struct {
  KeyBind b[KEY_MAP_MAX];
  int n;
} KeyMap;

static const struct {
  const char* name;
  uint8_t bit;
} KEY_GUEST[] = {{"a", 0},         {"b", 1},        {"x", 2},        {"y", 3},      {"lstick", 4},    {"rstick", 5},
                 {"l", 6},         {"r", 7},        {"zl", 8},       {"zr", 9},     {"plus", 10},     {"minus", 11},
                 {"left", 12},     {"up", 13},      {"right", 14},   {"down", 15},  {"ls_left", 40},  {"ls_up", 41},
                 {"ls_right", 42}, {"ls_down", 43}, {"rs_left", 44}, {"rs_up", 45}, {"rs_right", 46}, {"rs_down", 47}};

static int key_guest_bit(const char* s) {
  for(unsigned i = 0; i < sizeof KEY_GUEST / sizeof KEY_GUEST[0]; i++)
    if(!strcmp(KEY_GUEST[i].name, s)) return KEY_GUEST[i].bit;
  return -1;
}

/* builds the table from map (empty/NULL = KEY_MAP_DEFAULT). resolve(name) returns the key code or 0 if unknown.
   returns the number of rejected entries, naming the first in err */
static int key_map_build(KeyMap* m, const char* map, unsigned long (*resolve)(const char*), char* err, size_t errn) {
  int bad = 0;
  m->n = 0;
  if(err && errn) err[0] = 0;
  const char* p = map && *map ? map : KEY_MAP_DEFAULT;
  while(*p) {
    while(*p == ' ' || *p == ',' || *p == ';' || *p == '\t') p++;
    if(!*p) break;
    const char* t = p;
    while(*p && *p != ' ' && *p != ',' && *p != ';' && *p != '\t') p++;
    char tok[64];
    size_t n = (size_t)(p - t);
    if(n >= sizeof tok) n = sizeof tok - 1;
    memcpy(tok, t, n);
    tok[n] = 0;
    char* c = strrchr(tok, ':');
    unsigned long k = 0;
    int g = -1;
    if(c && c > tok) {
      *c = 0;
      for(char* q = c + 1; *q; q++)
        if(*q >= 'A' && *q <= 'Z') *q = (char)(*q + 32);
      g = key_guest_bit(c + 1);
      k = resolve(tok);
    }
    if(!k || g < 0 || m->n >= KEY_MAP_MAX) {
      if(c) *c = ':';
      if(!bad++ && err) snprintf(err, errn, "bad key_map entry '%s' (key:action, e.g. x:a or w:ls_up)", tok);
      continue;
    }
    int i;
    for(i = 0; i < m->n; i++)
      if(m->b[i].key == k) break;
    if(i == m->n) {
      m->b[i].key = k;
      m->b[i].mask = 0;
      m->n++;
    }
    m->b[i].mask |= 1ull << g;
  }
  return bad;
}

static uint64_t key_map_lookup(const KeyMap* m, unsigned long k) {
  for(int i = 0; i < m->n; i++)
    if(m->b[i].key == k) return m->b[i].mask;
  return 0;
}
#endif
