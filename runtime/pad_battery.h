/* A controller's battery (2026-12-29), from the kernel: <sys>/class/power_supply/<name>/ of the HID device whose HID_UNIQ is the
   controller's Bluetooth address (its device/uevent), else a supply whose name carries the address (hid-<address>-battery,
   ps-controller-battery-<address>). CAPACITY when the driver gives a percentage; else CAPACITY_LEVEL in steps (Joy-Cons and the Switch
   Pro Controller report five: Critical 5, Low 25, Normal 50, High 75, Full 100). "low": 15 % or less, or the Low / Critical step,
   and not on a charger. A Joy-Con pair ("a,b": both addresses) is its emptier half. Same rules as Game Shelf's Controls::batteryOf
   (controls.cpp). Also the controller's Bluetooth address from SDL's serial or device path (Controls::btAddress) and a combined Joy-Con
   pair's two addresses (Controls::joyconPairAddresses). Header-only, tested by tests/pad_battery_test.c */
#ifndef PAD_BATTERY_H
#define PAD_BATTERY_H
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  int percent;  /* 0..100, -1: not known */
  int charging; /* on a charger (the kernel's Charging or Full status) */
  int low;      /* running out: say so */
  int coarse;   /* the percentage is a step, not a measurement */
} PadBattery;

static char pb_up(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 32) : c; }
/* AA:BB:CC:DD:EE:FF from aa-bb-.. or aa:bb:..; 0 when s is no address */
static int pb_address(const char* s, char out[18]) {
  while(*s == ' ' || *s == '\t') s++;
  for(int i = 0; i < 17; i++) {
    char c = s[i];
    if(i % 3 == 2) {
      if(c != ':' && c != '-') return 0;
      out[i] = ':';
    } else {
      c = pb_up(c);
      if(!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'))) return 0;
      out[i] = c;
    }
  }
  out[17] = 0;
  const char* e = s + 17;
  while(*e == ' ' || *e == '\t' || *e == '\n' || *e == '\r') e++;
  return !*e;
}
static int pb_read(const char* path, char* text, size_t n) {
  FILE* f = fopen(path, "r");
  if(!f) return 0;
  size_t got = fread(text, 1, n - 1, f);
  fclose(f);
  text[got] = 0;
  return 1;
}
/* the value of KEY= in a uevent text ("" when absent), trimmed */
static void pb_value(const char* text, const char* key, char* out, size_t n) {
  size_t kl = strlen(key);
  out[0] = 0;
  for(const char* l = text; l && *l;) {
    const char* nl = strchr(l, '\n');
    size_t ll = nl ? (size_t)(nl - l) : strlen(l);
    if(ll > kl && !strncmp(l, key, kl) && l[kl] == '=') {
      size_t vl = ll - kl - 1;
      if(vl >= n) vl = n - 1;
      memcpy(out, l + kl + 1, vl);
      out[vl] = 0;
      while(vl && (out[vl - 1] == ' ' || out[vl - 1] == '\r' || out[vl - 1] == '\t')) out[--vl] = 0;
      return;
    }
    l = nl ? nl + 1 : NULL;
  }
}
static int pb_contains_address(const char* name, const char* address) { /* the supply's name carries the address, any case, : or - */
  size_t n = strlen(name);
  for(size_t i = 0; i + 17 <= n; i++) {
    int ok = 1;
    for(int k = 0; k < 17 && ok; k++) {
      char c = pb_up(name[i + k]);
      if(k % 3 == 2) ok = c == ':' || c == '-' || c == '_';
      else ok = c == address[k];
    }
    if(ok) return 1;
  }
  return 0;
}
/* one address: 1 + *out when the kernel has a battery for it */
static int pad_battery_one(const char* sys, const char* address, PadBattery* out) {
  char want[18], dir[512];
  out->percent = -1;
  out->charging = out->low = out->coarse = 0;
  if(!sys || !address || !pb_address(address, want)) return 0;
  snprintf(dir, sizeof dir, "%s/class/power_supply", sys);
  DIR* d = opendir(dir);
  if(!d) return 0;
  int found = 0;
  for(struct dirent* e; !found && (e = readdir(d));) {
    if(e->d_name[0] == '.') continue;
    char p[1024], text[4096], v[64], uniq[18];
    int mine = 0;
    snprintf(p, sizeof p, "%s/%s/device/uevent", dir, e->d_name);
    if(pb_read(p, text, sizeof text)) {
      pb_value(text, "HID_UNIQ", v, sizeof v);
      mine = pb_address(v, uniq) && !strcmp(uniq, want);
    }
    if(!mine && !pb_contains_address(e->d_name, want)) continue;
    snprintf(p, sizeof p, "%s/%s/uevent", dir, e->d_name);
    if(!pb_read(p, text, sizeof text)) continue;
    pb_value(text, "POWER_SUPPLY_PRESENT", v, sizeof v);
    if(v[0] == '0') continue;
    int pct = -1, coarse = 0, step_low = 0;
    pb_value(text, "POWER_SUPPLY_CAPACITY", v, sizeof v);
    if(v[0] >= '0' && v[0] <= '9') pct = atoi(v);
    if(pct < 0) {
      pb_value(text, "POWER_SUPPLY_CAPACITY_LEVEL", v, sizeof v);
      coarse = 1;
      if(!strcmp(v, "Full")) pct = 100;
      else if(!strcmp(v, "High")) pct = 75;
      else if(!strcmp(v, "Normal")) pct = 50;
      else if(!strcmp(v, "Low")) pct = 25, step_low = 1;
      else if(!strcmp(v, "Critical")) pct = 5, step_low = 1;
    }
    if(pct < 0) continue; /* (Unknown: the driver has not heard from the controller yet) */
    if(pct > 100) pct = 100;
    pb_value(text, "POWER_SUPPLY_STATUS", v, sizeof v);
    out->percent = pct;
    out->coarse = coarse;
    out->charging = !strcmp(v, "Charging") || !strcmp(v, "Full");
    out->low = !out->charging && (coarse ? step_low : pct <= 15);
    found = 1;
  }
  closedir(d);
  return found;
}
/* "a" or "a,b" (a Joy-Con pair): the emptier one; 1 when any is known */
static int pad_battery(const char* sys, const char* addresses, PadBattery* out) {
  PadBattery best = {-1, 0, 0, 0};
  int any = 0;
  for(const char* a = addresses; a && *a;) {
    char one[18] = "";
    const char* c = strchr(a, ',');
    size_t n = c ? (size_t)(c - a) : strlen(a);
    if(n == 17) {
      memcpy(one, a, 17);
      one[17] = 0;
      PadBattery b;
      if(pad_battery_one(sys, one, &b)) {
        if(!any || b.percent < best.percent) best = b;
        else if(b.percent == best.percent) best.low |= b.low;
        any = 1;
      }
    }
    a = c ? c + 1 : NULL;
  }
  *out = best;
  return any;
}
/* the controller's Bluetooth address: SDL's serial when it is one, else the kernel's for SDL's device path (evdev: uniq with bus type 5;
   hidraw: HID_UNIQ with HID_ID's bus 0005). 0 when it is not on Bluetooth (a USB pad's uniq is its serial number) */
static int pad_bt_address(const char* sys, const char* path, const char* serial, char out[18]) {
  char p[512], text[4096], v[64];
  out[0] = 0;
  if(serial && pb_address(serial, out)) return 1;
  const char* base = path ? strrchr(path, '/') : NULL;
  base = base ? base + 1 : "";
  if(!sys || !path || !base[0]) return 0;
  if(!strncmp(path, "/dev/input/event", 16)) {
    snprintf(p, sizeof p, "%s/class/input/%s/device/id/bustype", sys, base);
    if(!pb_read(p, text, sizeof text) || strtol(text, NULL, 16) != 5) return 0;
    snprintf(p, sizeof p, "%s/class/input/%s/device/uniq", sys, base);
    return pb_read(p, text, sizeof text) && pb_address(text, out);
  }
  if(!strncmp(path, "/dev/hidraw", 11)) {
    snprintf(p, sizeof p, "%s/class/hidraw/%s/device/uevent", sys, base);
    if(!pb_read(p, text, sizeof text)) return 0;
    pb_value(text, "HID_ID", v, sizeof v);
    if(strtol(v, NULL, 16) != 5) return 0;
    pb_value(text, "HID_UNIQ", v, sizeof v);
    return pb_address(v, out);
  }
  return 0;
}
/* SDL's combined Joy-Con pair has no serial and no device path: the Bluetooth Joy-Con (L) and Joy-Con (R) the kernel has, as "L,R"
   (exactly one of each, as Game Shelf asks: with two pairs connected nobody can say which halves go together). 0 otherwise */
static int pad_joycon_pair_addresses(const char* sys, char* out, size_t n) {
  char dir[512], left[18] = "", right[18] = "";
  int many = 0;
  if(n) out[0] = 0;
  snprintf(dir, sizeof dir, "%s/class/hidraw", sys ? sys : "");
  DIR* d = opendir(dir);
  if(!d) return 0;
  for(struct dirent* e; (e = readdir(d));) {
    if(e->d_name[0] == '.') continue;
    char p[1024], text[4096], name[64], id[64], v[64], uniq[18];
    snprintf(p, sizeof p, "%s/%s/device/uevent", dir, e->d_name);
    if(!pb_read(p, text, sizeof text)) continue;
    pb_value(text, "HID_NAME", name, sizeof name);
    pb_value(text, "HID_ID", id, sizeof id);
    pb_value(text, "HID_UNIQ", v, sizeof v);
    if(strncmp(id, "0005:", 5) || !pb_address(v, uniq)) continue; /* Bluetooth only (a Joy-Con in the charging grip is on USB) */
    char* side = !strcmp(name, "Joy-Con (L)") ? left : !strcmp(name, "Joy-Con (R)") ? right : NULL;
    if(!side) continue;
    if(side[0] && strcmp(side, uniq)) many = 1; /* (the same Joy-Con can have two hidraw nodes: that is one) */
    memcpy(side, uniq, 18);
  }
  closedir(d);
  if(!left[0] || !right[0] || many) return 0;
  snprintf(out, n, "%s,%s", left, right);
  return 1;
}
#endif
