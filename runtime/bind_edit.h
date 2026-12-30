/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the GNU Affero General Public License v3.0, see LICENSE.txt and NOTICE.txt.
   Forks and derived works have to keep the credit to SwitchRecomp by MZ Labs and the startup screen. */
/* Editing the ini's bindings from the pause menu's Controls page (overlay.c, 2026-12-09): the same rules as Game Shelf's
   Controls panel (gameshelf src/bindings.cpp), so a change made in game reads the same in the shelf and the other way round.
     Controller: button_layout (switch | xbox) gives every physical button an action, button_map overrides single buttons
       (physical:action). Binding an action to a button SWAPS it with that button's old action: every action stays on exactly
       one button. Only the differences from the layout are written. The extra buttons (back paddles, touchpad click) do an
       action AS WELL as its button; binding one to the action it already does takes it away.
     Keyboard: key_map is the whole table (key:action, X11 key names; empty = KEY_MAP_DEFAULT). An action can have several keys
       (up to BE_KEYS_MAX), a key does one action. Binding an action to a key ADDS the key to it and takes the key from any other
       action; binding a key the action already has takes it off (2026-12-28; before, a bound key was the action's only key).
   Pure C, no globals: tests/bind_edit_test.c compiles it directly. */
#ifndef SWR_BIND_EDIT_H
#define SWR_BIND_EDIT_H
#include "key_map.h"
#include "pad_layout.h"
#include <ctype.h>
#include <stdlib.h>

/* the actions in the Controls page's order: the 16 a controller button can do, then the stick directions (keyboard only) */
enum { BE_PAD_ACTIONS = 16, BE_ACTIONS = 24 };
static const char* const BE_ACTION[BE_ACTIONS] = {
    "a",    "b",     "x",      "y",      "l",     "r",       "zl",      "zr",       "plus",  "minus",   "up",      "down",
    "left", "right", "lstick", "rstick", "ls_up", "ls_down", "ls_left", "ls_right", "rs_up", "rs_down", "rs_left", "rs_right"};
static const char* const BE_ACTION_LABEL[BE_ACTIONS] = {"A",
                                                        "B",
                                                        "X",
                                                        "Y",
                                                        "L",
                                                        "R",
                                                        "ZL",
                                                        "ZR",
                                                        "+ (Plus)",
                                                        "\xe2\x88\x92 (Minus)",
                                                        "D-pad up",
                                                        "D-pad down",
                                                        "D-pad left",
                                                        "D-pad right",
                                                        "Left stick press",
                                                        "Right stick press",
                                                        "Left stick up",
                                                        "Left stick down",
                                                        "Left stick left",
                                                        "Left stick right",
                                                        "Right stick up",
                                                        "Right stick down",
                                                        "Right stick left",
                                                        "Right stick right"};
/* the physical names button_map uses, by positional bit (pad_layout.h) */
static const char* const BE_PHYS[16] = {"east", "south", "north", "west",  "lstick", "rstick", "l",     "r",
                                        "zl",   "zr",    "plus",  "minus", "left",   "up",     "right", "down"};

static int be_guest(const char* a) {
  for(int i = 0; i < 16; i++)
    if(!strcmp(PAD_GUEST[i], a)) return i;
  return -1;
}
static int be_phys(const char* p, size_t n) {
  static const char* const alias[4] = {"circle", "cross", "triangle", "square"};
  for(int i = 0; i < 16; i++)
    if(strlen(BE_PHYS[i]) == n && !strncmp(BE_PHYS[i], p, n)) return i;
  for(int i = 0; i < 4; i++)
    if(strlen(alias[i]) == n && !strncmp(alias[i], p, n)) return i;
  return -1;
}
static int be_extra(const char* p, size_t n) {
  for(int i = 0; i < PAD_EXTRAS; i++)
    if(strlen(PAD_EXTRA_NAMES[i]) == n && !strncmp(PAD_EXTRA_NAMES[i], p, n)) return i;
  return -1;
}
static int be_xbox(const char* layout) {
  return layout && (!strcmp(layout, "xbox") || !strcmp(layout, "label") || !strcmp(layout, "labels"));
}

/* the next token of a map (separated by spaces, commas, semicolons, tabs), lower-cased into t; 0 at the end */
static int be_token(const char** pp, char* t, size_t n, int lower) {
  const char* p = *pp;
  while(*p == ' ' || *p == ',' || *p == ';' || *p == '\t' || *p == '\n' || *p == '\r') p++;
  if(!*p) {
    *pp = p;
    return 0;
  }
  size_t k = 0;
  while(*p && *p != ' ' && *p != ',' && *p != ';' && *p != '\t' && *p != '\n' && *p != '\r') {
    if(k + 1 < n) t[k++] = lower ? (char)tolower((unsigned char)*p) : *p;
    p++;
  }
  t[k] = 0;
  *pp = p;
  return 1;
}

/* to[physical] = guest bit (-1 none); x[extra] = guest bit (-1 none): the layout, then button_map (bad entries skipped, as the runtime does) */
static void be_pad_full(const char* layout, const char* bmap, int to[16], int x[PAD_EXTRAS]) {
  for(int i = 0; i < 16; i++) to[i] = i;
  if(be_xbox(layout)) {
    to[0] = 1;
    to[1] = 0;
    to[2] = 3;
    to[3] = 2;
  }
  for(int i = 0; i < PAD_EXTRAS; i++) x[i] = -1;
  const char* p = bmap ? bmap : "";
  char t[64];
  while(be_token(&p, t, sizeof t, 1)) {
    char* c = strchr(t, ':');
    if(!c || c == t) continue;
    size_t pn = (size_t)(c - t);
    const char* g = c + 1;
    int none = !strcmp(g, "none"), gu = none ? -1 : be_guest(g);
    if(!none && gu < 0) continue;
    int ph = be_phys(t, pn), ex = ph < 0 ? be_extra(t, pn) : -1;
    if(ph >= 0)
      to[ph] = gu;
    else if(ex >= 0)
      x[ex] = gu;
  }
}
static void be_pad_write(const char* layout, const int to[16], const int x[PAD_EXTRAS], char* out, size_t n) {
  int base[16];
  for(int i = 0; i < 16; i++) base[i] = i;
  if(be_xbox(layout)) {
    base[0] = 1;
    base[1] = 0;
    base[2] = 3;
    base[3] = 2;
  }
  size_t k = 0;
  out[0] = 0;
  for(int i = 0; i < 16; i++)
    if(to[i] != base[i])
      k += (size_t)snprintf(out + k, k < n ? n - k : 0, "%s%s:%s", k ? " " : "", BE_PHYS[i], to[i] < 0 ? "none" : PAD_GUEST[to[i]]);
  for(int i = 0; i < PAD_EXTRAS; i++)
    if(x[i] >= 0) k += (size_t)snprintf(out + k, k < n ? n - k : 0, "%s%s:%s", k ? " " : "", PAD_EXTRA_NAMES[i], PAD_GUEST[x[i]]);
  if(k >= n && n) out[n - 1] = 0;
}

/* the physical button (bit 0..15) that does action a, -1 none */
static int be_pad_button_of(const char* layout, const char* bmap, const char* a) {
  int to[16], x[PAD_EXTRAS], g = be_guest(a);
  be_pad_full(layout, bmap, to, x);
  if(g < 0) return -1;
  for(int i = 0; i < 16; i++)
    if(to[i] == g) return i;
  return -1;
}
/* the extra buttons that also do action a, as a bit mask (bit n = PAD_EXTRA_NAMES[n]) */
static unsigned be_pad_extras_of(const char* bmap, const char* a) {
  int to[16], x[PAD_EXTRAS], g = be_guest(a);
  unsigned m = 0;
  be_pad_full("switch", bmap, to, x);
  for(int i = 0; i < PAD_EXTRAS; i++)
    if(g >= 0 && x[i] == g) m |= 1u << i;
  return m;
}

/* the button_map that makes physical bit `ph` (0..15), or extra button PAD_EXTRA_SHIFT + n, do action a; 0 = nothing to change */
static int be_pad_bind(const char* layout, const char* bmap, const char* a, int ph, char* out, size_t n) {
  int to[16], x[PAD_EXTRAS], gu = be_guest(a);
  be_pad_full(layout, bmap, to, x);
  if(gu < 0) return 0;
  if(ph >= PAD_EXTRA_SHIFT && ph < PAD_EXTRA_SHIFT + PAD_EXTRAS) {
    int e = ph - PAD_EXTRA_SHIFT;
    x[e] = x[e] == gu ? -1 : gu;
  } else if(ph >= 0 && ph < 16) {
    int old = to[ph];
    for(int q = 0; q < 16; q++)
      if(q != ph && to[q] == gu) to[q] = old;   /* the button that did a takes this button's old action */
    to[ph] = gu;
  } else
    return 0;
  be_pad_write(layout, to, x, out, n);
  return 1;
}

/* a key that never gets bound: the menu, the F-keys, the desktop's Super */
static int be_key_reserved(const char* k) {
  if(!strcmp(k, "Escape") || !strncmp(k, "Super_", 6) || !strncmp(k, "Meta_", 5) || !strncmp(k, "Hyper_", 6)) return 1;
  if(k[0] == 'F' && k[1] >= '1' && k[1] <= '9') {
    int f = atoi(k + 1);
    if(f >= 1 && f <= 12 && (k[2] == 0 || (k[2] >= '0' && k[2] <= '9' && k[3] == 0))) return 1;
  }
  return 0;
}

/* each key:action pair of key_map (empty = the default) whose action is known, calling fn(key, action index, arg) in order */
static void be_key_pairs(const char* kmap, void (*fn)(const char*, int, void*), void* arg) {
  const char* p = kmap && *kmap ? kmap : KEY_MAP_DEFAULT;
  char t[96];
  while(be_token(&p, t, sizeof t, 0)) {
    char* c = strrchr(t, ':');
    if(!c || c == t) continue;
    *c = 0;
    for(char* q = c + 1; *q; q++) *q = (char)tolower((unsigned char)*q);
    for(int i = 0; i < BE_ACTIONS; i++)
      if(!strcmp(BE_ACTION[i], c + 1)) {
        fn(t, i, arg);
        break;
      }
  }
}
typedef struct {
  int action;
  char* out;
  size_t n, k;
  int count;
} BeKeysOf;
static void be_keys_of_fn(const char* key, int a, void* v) {
  BeKeysOf* s = (BeKeysOf*)v;
  if(a != s->action) return;
  /* a key listed twice for one action shows once */
  for(const char* p = s->out; s->k && (p = strstr(p, key)); p++) {
    size_t L = strlen(key);
    if((p == s->out || p[-1] == ' ') && (p[L] == ' ' || p[L] == 0)) return;
  }
  s->k += (size_t)snprintf(s->out + s->k, s->k < s->n ? s->n - s->k : 0, "%s%s", s->k ? " " : "", key);
  if(s->k >= s->n) s->k = s->n - 1;
  s->count++;
}
/* the keys of action index a, space-separated X11 names, in key_map order; returns how many */
static int be_keys_of(const char* kmap, int a, char* out, size_t n) {
  BeKeysOf s = {a, out, n, 0, 0};
  out[0] = 0;
  be_key_pairs(kmap, be_keys_of_fn, &s);
  return s.count;
}

/* the most keys one action can have (what a row of the page shows); Game Shelf's Bindings::keyMaxPerAction */
#define BE_KEYS_MAX 4
typedef struct {
  int action;
  const char* key;
  char* out;
  size_t n, k;
  int idx, last, add;   /* the pair being read; the action's last pair that stays (-1 none); 1 = the key is being added */
} BeKeyBind;
static void be_kb_put(BeKeyBind* s, const char* key, int a) {
  s->k += (size_t)snprintf(s->out + s->k, s->k < s->n ? s->n - s->k : 0, "%s%s:%s", s->k ? " " : "", key, BE_ACTION[a]);
  if(s->k >= s->n) s->k = s->n - 1;
}
static void be_key_last_fn(const char* key, int a, void* v) {
  BeKeyBind* s = (BeKeyBind*)v;
  if(a == s->action && strcmp(key, s->key)) s->last = s->idx;
  s->idx++;
}
static void be_key_bind_fn(const char* key, int a, void* v) {
  BeKeyBind* s = (BeKeyBind*)v;
  int i = s->idx++;
  if(strcmp(key, s->key)) be_kb_put(s, key, a);   /* the key leaves every action (this one too: pressed again, it is taken off) */
  if(i == s->last && s->add) be_kb_put(s, s->key, s->action);   /* after the action's last key: the file keeps its order */
}
/* 1 when action index a has that key */
static int be_key_has(const char* kmap, int a, const char* key) {
  char k[512];
  be_keys_of(kmap, a, k, sizeof k);
  size_t L = strlen(key);
  for(const char* p = k; (p = strstr(p, key)); p++)
    if((p == k || p[-1] == ' ') && (p[L] == ' ' || p[L] == 0)) return 1;
  return 0;
}
/* the key_map after key is added to action index a (the key leaves every other action); a key the action already had is taken
   off instead. Returns 1 added, 2 taken off, 3 the action is full (BE_KEYS_MAX: out = the map as it was), 0 = not bindable
   (reserved, bad name) */
static int be_key_bind(const char* kmap, int a, const char* key, char* out, size_t n) {
  if(a < 0 || a >= BE_ACTIONS || !key || !*key || strchr(key, ':') || strchr(key, ' ') || be_key_reserved(key)) return 0;
  char k[512];
  int count = be_keys_of(kmap, a, k, sizeof k), had = be_key_has(kmap, a, key);
  if(!had && count >= BE_KEYS_MAX) {
    snprintf(out, n, "%s", kmap ? kmap : "");
    return 3;
  }
  BeKeyBind s = {a, key, out, n, 0, 0, -1, !had};
  out[0] = 0;
  be_key_pairs(kmap, be_key_last_fn, &s);
  s.idx = 0;
  be_key_pairs(kmap, be_key_bind_fn, &s);
  if(!had && s.last < 0) be_kb_put(&s, key, a);
  return had ? 2 : 1;
}

/* a person's name for an X11 key name: "Return" -> "Enter", "x" -> "X", "Shift_L" -> "Left Shift" */
static const char* be_key_label(const char* k, char* buf, size_t n) {
  static const char* const names[][2] = {{"space", "Space"},
                                         {"Return", "Enter"},
                                         {"KP_Enter", "Keypad Enter"},
                                         {"BackSpace", "Backspace"},
                                         {"Tab", "Tab"},
                                         {"Shift_L", "Left Shift"},
                                         {"Shift_R", "Right Shift"},
                                         {"Control_L", "Left Ctrl"},
                                         {"Control_R", "Right Ctrl"},
                                         {"Alt_L", "Left Alt"},
                                         {"Alt_R", "Right Alt"},
                                         {"ISO_Level3_Shift", "AltGr"},
                                         {"Caps_Lock", "Caps Lock"},
                                         {"Left", "Left arrow"},
                                         {"Up", "Up arrow"},
                                         {"Right", "Right arrow"},
                                         {"Down", "Down arrow"},
                                         {"Prior", "Page Up"},
                                         {"Next", "Page Down"},
                                         {"Home", "Home"},
                                         {"End", "End"},
                                         {"Insert", "Insert"},
                                         {"Delete", "Delete"},
                                         {"comma", ","},
                                         {"period", "."},
                                         {"slash", "/"},
                                         {"semicolon", ";"},
                                         {"apostrophe", "'"},
                                         {"bracketleft", "["},
                                         {"bracketright", "]"},
                                         {"backslash", "\\"},
                                         {"minus", "-"},
                                         {"equal", "="},
                                         {"grave", "`"}};
  for(unsigned i = 0; i < sizeof names / sizeof names[0]; i++)
    if(!strcmp(names[i][0], k)) {
      snprintf(buf, n, "%s", names[i][1]);
      return buf;
    }
  for(unsigned i = 0; i < sizeof KEY_MOUSE / sizeof KEY_MOUSE[0]; i++)
    if(!strcmp(KEY_MOUSE[i].name, k)) {
      snprintf(buf, n, "%s", KEY_MOUSE[i].label);
      return buf;
    }
  if(k[0] && !k[1]) {
    snprintf(buf, n, "%c", toupper((unsigned char)k[0]));
    return buf;
  }
  if(!strncmp(k, "KP_", 3)) {
    snprintf(buf, n, "Keypad %s", k + 3);
    return buf;
  }
  snprintf(buf, n, "%s", k);
  for(char* p = buf; *p; p++)
    if(*p == '_') *p = ' ';
  return buf;
}

/* a person's name for physical bit ph (0..15) or extra PAD_EXTRA_SHIFT + n under the layout: the face buttons by the letter printed there */
static const char* be_pad_label(const char* layout, int ph) {
  static const char *const sw[4] = {"A (right)", "B (bottom)", "X (top)", "Y (left)"}, *const xb[4] = {"B (right)", "A (bottom)",
                                                                                                       "Y (top)", "X (left)"};
  static const char* const rest[16] = {0,
                                       0,
                                       0,
                                       0,
                                       "Left stick press",
                                       "Right stick press",
                                       "L",
                                       "R",
                                       "ZL",
                                       "ZR",
                                       "+",
                                       "\xe2\x88\x92",
                                       "D-pad left",
                                       "D-pad up",
                                       "D-pad right",
                                       "D-pad down"};
  static const char* const ex[PAD_EXTRAS] = {"Back paddle 1", "Back paddle 2", "Back paddle 3", "Back paddle 4", "Touchpad click"};
  if(ph >= 0 && ph < 4) return be_xbox(layout) ? xb[ph] : sw[ph];
  if(ph >= 4 && ph < 16) return rest[ph];
  if(ph >= PAD_EXTRA_SHIFT && ph < PAD_EXTRA_SHIFT + PAD_EXTRAS) return ex[ph - PAD_EXTRA_SHIFT];
  return "None";
}
#endif
