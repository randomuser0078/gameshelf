/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the GNU Affero General Public License v3.0, see LICENSE.txt and NOTICE.txt.
   Forks and derived works have to keep the credit to SwitchRecomp by MZ Labs and the startup screen. */
/* What real Switch 2 controllers send to this PC (2026-12-30): connects one or two, listens, and prints the report rate, the gaps and what
   every sensor did. Started by joy2_probe.py, which finds the addresses. Never pairs, never writes a controller's memory.
     joy2_probe ADAPTER SECONDS OUTPUT_FOLDER ADDRESS/public|random [ADDRESS/...]
   Each controller's raw reports go to OUTPUT_FOLDER/<L|R|P>-<n>.reports: 8 bytes arrival time (ns), 1 byte length, the report. */
#include "../../runtime/joy2/joy2_link.h"
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <unistd.h>

static volatile sig_atomic_t g_stop;
static void on_int(int s) { (void)s; g_stop = 1; }
static pthread_mutex_t g_connect = PTHREAD_MUTEX_INITIALIZER; /* adapters start one LE connection at a time */

typedef struct {
  int n, random, ok;
  char addr[32], fail[200];
  const char *adapter, *out;
  double secs;
  Joy2Link l;
  FILE* f;
  s2_clock clock;
  uint64_t first, last, *gaps;
  size_t ngaps, capgaps;
  unsigned lost, same_clock;
  uint32_t buttons;
  int have, batt_lo, batt_hi, surface, lifted, mouse;
  int64_t slid[2], travel[2];
  int16_t mx, my, raw_lo[6], raw_hi[6];
  double sum[6];
  uint16_t st_lo[2], st_hi[2];
} Pad;

static const char* kind(const Pad* p) { return p->l.pid == S2_PID_JOYCON_L ? "Left" : p->l.pid == S2_PID_JOYCON_R ? "Right" : p->l.pid == S2_PID_PRO ? "Pro" : "Controller"; }
static void on_log(Joy2Link* l, const char* s) { printf("  [%d] %s\n", ((Pad*)l->user)->n, s); fflush(stdout); }
static void on_report(Joy2Link* l, const uint8_t* raw, size_t n, uint64_t t, void* user) {
  Pad* p = user;
  const s2_report* r = &l->dev.r;
  uint8_t len = (uint8_t)n;
  unsigned lost = 0;
  if(p->f) { fwrite(&t, 8, 1, p->f); fwrite(&len, 1, 1, p->f); fwrite(raw, 1, n, p->f); }
  if(p->have && r->clock_ms == p->clock.ms) p->same_clock++;
  s2_clock_sample(&p->clock, r->clock_ms, t, &lost);
  p->lost += lost;
  uint16_t sx = l->pid == S2_PID_JOYCON_R ? r->rx : r->lx, sy = l->pid == S2_PID_JOYCON_R ? r->ry : r->ly;
  if(!p->have) {
    p->have = 1; p->first = t; p->batt_lo = p->batt_hi = r->battery_mv;
    for(int i = 0; i < 6; i++) p->raw_lo[i] = p->raw_hi[i] = r->raw[i];
    p->st_lo[0] = p->st_hi[0] = sx; p->st_lo[1] = p->st_hi[1] = sy;
  } else {
    if(p->ngaps == p->capgaps) {
      size_t c = p->capgaps ? 2 * p->capgaps : 8192;
      uint64_t* g = realloc(p->gaps, c * sizeof *g);
      if(g) { p->gaps = g; p->capgaps = c; }
    }
    if(p->ngaps < p->capgaps) p->gaps[p->ngaps++] = t - p->last;
    if(s2_mouse_present(r) && p->mouse) {
      int32_t d[2] = {s2_mouse_delta(r->mouse_x, p->mx), s2_mouse_delta(r->mouse_y, p->my)};
      if(s2_mouse_on_surface(r)) for(int i = 0; i < 2; i++) { p->slid[i] += d[i]; p->travel[i] += abs(d[i]); }
    }
  }
  if(s2_mouse_present(r)) { p->mouse = 1; if(s2_mouse_on_surface(r)) p->surface++; else p->lifted++; }
  p->mx = r->mouse_x; p->my = r->mouse_y; p->last = t; p->buttons |= r->buttons & 0x1FFFFFFFu;
  if(r->battery_mv < p->batt_lo) p->batt_lo = r->battery_mv;
  if(r->battery_mv > p->batt_hi) p->batt_hi = r->battery_mv;
  for(int i = 0; i < 6; i++) { p->sum[i] += r->raw[i]; if(r->raw[i] < p->raw_lo[i]) p->raw_lo[i] = r->raw[i]; if(r->raw[i] > p->raw_hi[i]) p->raw_hi[i] = r->raw[i]; }
  if(sx < p->st_lo[0]) p->st_lo[0] = sx; if(sx > p->st_hi[0]) p->st_hi[0] = sx;
  if(sy < p->st_lo[1]) p->st_lo[1] = sy; if(sy > p->st_hi[1]) p->st_hi[1] = sy;
}
static void* pad(void* v) {
  Pad* p = v;
  char path[600];
  p->l.fd = -1; p->l.user = p; p->l.on_report = on_report; p->l.log = on_log;
  snprintf(path, sizeof path, "%s/%d.reports", p->out, p->n);
  p->f = fopen(path, "wb");
  pthread_mutex_lock(&g_connect);
  int fd = -1;
  for(int i = 0; i < 3 && fd < 0 && !g_stop; i++) { fd = joy2_connect(p->adapter, p->addr, p->random, 8000, p->fail, sizeof p->fail); if(fd < 0) { printf("  [%d] try %d: %s\n", p->n, i + 1, p->fail); fflush(stdout); usleep(300000); } }
  int ok = fd >= 0 && joy2_start(&p->l, fd, p->n - 1, 1);
  pthread_mutex_unlock(&g_connect);
  if(fd >= 0 && !ok) snprintf(p->fail, sizeof p->fail, "%s", p->l.err);
  if(ok) {
    p->ok = 1; p->fail[0] = 0;
    printf("  [%d] %s connected: MOVE it, press buttons, and slide it on its rail side like a mouse\n", p->n, kind(p)); fflush(stdout);
    uint64_t end = joy2_now_ns() + (uint64_t)(p->secs * 1e9);
    while(!g_stop && joy2_now_ns() < end) if(!joy2_pump(&p->l, 50)) { snprintf(p->fail, sizeof p->fail, "dropped after %.1f s: %s", p->have ? (p->last - p->first) / 1e9 : 0.0, p->l.err); break; }
  }
  joy2_close(&p->l);
  if(p->f) fclose(p->f);
  return NULL;
}
static int by_size(const void* a, const void* b) { uint64_t x = *(const uint64_t*)a, y = *(const uint64_t*)b; return x < y ? -1 : x > y; }
static void result(Pad* p) {
  static const struct { uint32_t bit; const char* name; } B[] = {{S2_A,"A"},{S2_B,"B"},{S2_X,"X"},{S2_Y,"Y"},{S2_L,"L"},{S2_R,"R"},{S2_ZL,"ZL"},{S2_ZR,"ZR"},{S2_PLUS,"Plus"},{S2_MINUS,"Minus"},{S2_HOME,"Home"},{S2_CAPTURE,"Capture"},{S2_C,"C"},
    {S2_UP,"Up"},{S2_DOWN,"Down"},{S2_LEFT,"Left"},{S2_RIGHT,"Right"},{S2_LSTICK,"left stick"},{S2_RSTICK,"right stick"},{S2_SL_L,"SL"},{S2_SR_L,"SR"},{S2_SL_R,"SL"},{S2_SR_R,"SR"}};
  printf("\n[%d] %s %s\n", p->n, p->ok ? kind(p) : "NOT CONNECTED", p->fail);
  if(!p->ok) return;
  static const char* cal[] = {"none stored (typical values)", "factory", "the player's own"};
  printf("  stick calibration: %s; colours: %s; shipping mode: %s; sensors accepted: 0x%02x; unanswered commands: %u; other packets: %u\n", cal[p->l.cal_from], p->l.dev.colored ? "read" : "none",
         p->l.shipping < 0 ? "not read" : p->l.shipping ? "YES (a press will not wake it)" : "no", p->l.features, p->l.unanswered, p->l.others);
  if(p->ngaps < 10) { printf("  almost no reports (%u)\n", p->l.reports); return; }
  double span = (p->last - p->first) / 1e9;
  qsort(p->gaps, p->ngaps, sizeof *p->gaps, by_size);
  size_t slow = 0;
  for(size_t i = 0; i < p->ngaps; i++) slow += p->gaps[i] > 30000000ull;
  printf("  RATE: %.1f reports a second over %.1f s; gaps middle %.1f / 95%% %.1f / 99%% %.1f / longest %.1f ms; %zu gaps over 30 ms\n", p->ngaps / span, span, p->gaps[p->ngaps / 2] / 1e6, p->gaps[p->ngaps * 95 / 100] / 1e6,
         p->gaps[p->ngaps * 99 / 100] / 1e6, p->gaps[p->ngaps - 1] / 1e6, slow);
  printf("  its own clock: a report every %u ms, %u lost, %u with the same time as the one before\n", s2_clock_interval(&p->clock), p->lost, p->same_clock);
  printf("  battery %d to %d mV\n  buttons seen:", p->batt_lo, p->batt_hi);
  for(size_t i = 0; i < sizeof B / sizeof *B; i++) if(p->buttons & B[i].bit) printf(" %s", B[i].name);
  printf("%s\n  stick: x %u to %u, y %u to %u\n", p->buttons ? "" : " none", p->st_lo[0], p->st_hi[0], p->st_lo[1], p->st_hi[1]);
  double k = 1.0 / (p->ngaps + 1);
  printf("  acceleration (G): x %.2f to %.2f, y %.2f to %.2f, z %.2f to %.2f\n", p->raw_lo[0] * S2_ACCEL_G, p->raw_hi[0] * S2_ACCEL_G, p->raw_lo[1] * S2_ACCEL_G, p->raw_hi[1] * S2_ACCEL_G, p->raw_lo[2] * S2_ACCEL_G, p->raw_hi[2] * S2_ACCEL_G);
  printf("  turning (degrees a second): x %.0f to %.0f, y %.0f to %.0f, z %.0f to %.0f; mean %.2f %.2f %.2f\n", p->raw_lo[3] * S2_GYRO_DPS, p->raw_hi[3] * S2_GYRO_DPS, p->raw_lo[4] * S2_GYRO_DPS, p->raw_hi[4] * S2_GYRO_DPS, p->raw_lo[5] * S2_GYRO_DPS,
         p->raw_hi[5] * S2_GYRO_DPS, p->sum[3] * k * S2_GYRO_DPS, p->sum[4] * k * S2_GYRO_DPS, p->sum[5] * k * S2_GYRO_DPS);
  if(p->mouse) printf("  mouse sensor: on a surface in %d reports, lifted in %d; travel x %lld, y %lld counts\n", p->surface, p->lifted, (long long)p->travel[0], (long long)p->travel[1]);
  else printf("  mouse sensor: NOTHING (its fields stayed zero)\n");
}
int main(int argc, char** argv) {
  static Pad pads[4];
  pthread_t th[4];
  int n = argc - 4;
  if(n < 1 || n > 4) { fprintf(stderr, "joy2_probe ADAPTER SECONDS FOLDER ADDRESS/public|random [...]\n"); return 2; }
  signal(SIGINT, on_int);
  for(int i = 0; i < n; i++) {
    char* s = strchr(argv[4 + i], '/');
    if(!s) { fprintf(stderr, "%s: no address type\n", argv[4 + i]); return 2; }
    pads[i].n = i + 1; pads[i].adapter = argv[1]; pads[i].secs = atof(argv[2]); pads[i].out = argv[3]; pads[i].random = !strcmp(s, "/random");
    snprintf(pads[i].addr, sizeof pads[i].addr, "%.*s", (int)(s - argv[4 + i]), argv[4 + i]);
    pthread_create(&th[i], NULL, pad, &pads[i]);
  }
  int ok = 0;
  for(int i = 0; i < n; i++) pthread_join(th[i], NULL);
  for(int i = 0; i < n; i++) { result(&pads[i]); ok += pads[i].ok && pads[i].ngaps > 10; }
  return ok == n ? 0 : 1;
}
