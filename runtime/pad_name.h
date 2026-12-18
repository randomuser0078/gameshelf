/* A controller's own name (2026-12-10): the name the device gives itself, from the kernel, at SDL's device path (SDL 2.24+
   SDL_GameControllerPath); SDL's own name when there is none. SDL names a controller by its vendor and product id, so a Backbone Pro that
   reports Microsoft's Xbox id over Bluetooth was "Xbox Series X Controller" in the pause menu's Players page; the kernel says
   "Backbone Pro". Same rule as Game Shelf's Controls::ownName (controls.cpp): evdev (/dev/input/eventN) reads
   <sys>/class/input/eventN/device/name, SDL's own drivers (/dev/hidrawN) the HID_NAME line of <sys>/class/hidraw/hidrawN/device/uevent;
   the kernel's "Sony Interactive Entertainment " / "Sony Computer Entertainment " is dropped. Header-only, tested by tests/pad_name_test.c */
#ifndef PAD_NAME_H
#define PAD_NAME_H
#include <stdio.h>
#include <string.h>

static void pn_copy(char* out, size_t n, const char* s) { /* s cut to fit (names are cut on purpose) */
  if(!n) return;
  size_t l = strlen(s);
  if(l >= n) l = n - 1;
  memcpy(out, s, l);
  out[l] = 0;
}
static void pn_trim(char* s) {
  size_t n = strlen(s);
  while(n && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ' || s[n - 1] == '\t')) s[--n] = 0;
  size_t i = 0;
  while(s[i] == ' ' || s[i] == '\t') i++;
  if(i) memmove(s, s + i, strlen(s + i) + 1);
}
/* out gets the controller's own name, else fallback (never empty if fallback isn't) */
static void pad_own_name(const char* sys, const char* path, const char* fallback, char* out, size_t n) {
  char name[128] = "", p[512];
  const char* base = path ? strrchr(path, '/') : NULL;
  base = base ? base + 1 : "";
  FILE* f = NULL;
  if(path && !strncmp(path, "/dev/input/event", 16) && base[0]) {
    snprintf(p, sizeof p, "%s/class/input/%s/device/name", sys, base);
    if((f = fopen(p, "r"))) {
      if(!fgets(name, sizeof name, f)) name[0] = 0;
      fclose(f);
    }
  } else if(path && !strncmp(path, "/dev/hidraw", 11) && base[0]) {
    snprintf(p, sizeof p, "%s/class/hidraw/%s/device/uevent", sys, base);
    if((f = fopen(p, "r"))) {
      char line[256];
      while(fgets(line, sizeof line, f))
        if(!strncmp(line, "HID_NAME=", 9)) pn_copy(name, sizeof name, line + 9);
      fclose(f);
    }
  }
  pn_trim(name);
  static const char* const MAKERS[] = {"Sony Interactive Entertainment ", "Sony Computer Entertainment "};
  for(int i = 0; i < 2; i++) {
    size_t l = strlen(MAKERS[i]);
    if(!strncmp(name, MAKERS[i], l) && name[l]) memmove(name, name + l, strlen(name + l) + 1);
  }
  if(strlen(name) > 60) name[60] = 0;
  pn_copy(out, n, name[0] ? name : fallback ? fallback : "");
}
#endif
