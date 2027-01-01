/* runtime/joy2/joy2_link.c against a made-up Joy-Con 2 on a socket pair (2026-12-30). No Bluetooth is touched.
     gcc -std=gnu11 -Wall -O1 -g -fsanitize=address,undefined -o /tmp/joy2_link_test tests/joy2_link_test.c runtime/joy2/joy2_link.c -lm -lpthread
   The made-up controller answers as the published notes say a real one does; what a real one does beyond them is what the probe is for. */
#include "../runtime/joy2/joy2_link.h"
#include <pthread.h>
#include <stdio.h>
#include <sys/socket.h>
#include <unistd.h>

static int fails, checks;
#define CHECK(c) do { checks++; if(!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while(0)

typedef struct {
  int fd, no_list, no_features, hang_up_after, wrong_vendor, ask_mtu;
  /* seen */
  int lights, rate_set, input_on, feature_mask, writes_to_memory, pair_commands, mtu, rumbles;
} Fake;
static void uu(const char* s, uint8_t* out) {
  int k = 15; unsigned v;
  for(; *s; s++) { if(*s == '-') continue; sscanf(s, "%2x", &v); out[k--] = (uint8_t)v; s++; }
}
static const struct { uint16_t decl; const char* id; } CH[] = {
  {0x0009, S2_UUID_INPUT}, {0x000D, S2_UUID_SIDE_JOYCON_R}, {0x0011, S2_UUID_VIB_JOYCON_R}, {0x0013, S2_UUID_CMD_WR}, {0x0019, S2_UUID_CMD_RSP}};
static void report(Fake* f, uint32_t ms) {
  uint8_t p[3 + 63] = {0x1B, 0x0A, 0x00};
  uint32_t btn = 0xE0000000u | S2_A;
  int16_t mx = (int16_t)(32760 + ms), az = 4096;
  memcpy(p + 3, &ms, 4); memcpy(p + 7, &btn, 4); memcpy(p + 3 + 0x10, &mx, 2);
  p[3 + 0x16] = 150; p[3 + 0x1F] = 0xA0; p[3 + 0x20] = 0x0F; memcpy(p + 3 + 0x34, &az, 2);
  send(f->fd, p, sizeof p, MSG_NOSIGNAL);
}
static void* fake(void* v) {
  Fake* f = v; uint8_t b[600], a[600]; uint32_t ms = 0;
  if(f->ask_mtu) { uint8_t q[3] = {0x02, 0xF7, 0}; send(f->fd, q, 3, MSG_NOSIGNAL); }
  for(;;) {
    struct timeval tv = {0, 8000}; setsockopt(f->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    ssize_t n = recv(f->fd, b, sizeof b, 0);
    if(n == 0) return NULL;
    if(n < 0) { if(f->input_on) { ms += 8; report(f, ms); if(f->hang_up_after && ms > (uint32_t)f->hang_up_after) { shutdown(f->fd, SHUT_RDWR); return NULL; } } continue; }
    uint16_t h = n >= 3 ? s2_u16(b + 1) : 0;
    if(b[0] == 0x02) { f->mtu = h; a[0] = 3; a[1] = 0; a[2] = 2; send(f->fd, a, 3, 0); }
    else if(b[0] == 0x03) f->ask_mtu = 2;
    else if(b[0] == 0x08) {
      size_t o = 2; a[0] = 9; a[1] = 21;
      for(size_t i = 0; !f->no_list && i < sizeof CH / sizeof *CH; i++) if(CH[i].decl >= h && o + 21 <= 65) {
        a[o] = (uint8_t)CH[i].decl; a[o + 1] = 0; a[o + 2] = 0x10; a[o + 3] = (uint8_t)(CH[i].decl + 1); a[o + 4] = 0; uu(CH[i].id, a + o + 5); o += 21; }
      if(o == 2) { uint8_t e[5] = {1, 8, b[1], b[2], 0x0A}; send(f->fd, e, 5, 0); } else send(f->fd, a, o, 0);
    } else if(b[0] == 0x04) {
      if(h == 0x0B) { uint8_t r[6] = {5, 1, 0x0B, 0, 0x02, 0x29}; send(f->fd, r, 6, 0); }
      else if(h == 0x0C) { a[0] = 5; a[1] = 2; a[2] = 0x0C; a[3] = 0; uu("679D5510-5A24-4DEE-9557-95DF80486ECB", a + 4); send(f->fd, a, 20, 0); }
      else { uint8_t e[5] = {1, 4, b[1], b[2], 0x0A}; send(f->fd, e, 5, 0); }
    } else if(b[0] == 0x12) {
      if(h == 0x0B) f->input_on = 1;
      if(h == 0x0C) f->rate_set = b[3] == 0x85 && b[4] == 0 && !f->input_on;
      a[0] = 0x13; send(f->fd, a, 1, 0);
    } else if(b[0] == 0x52 && h == 0x12) f->rumbles += n == 36;
    else if(b[0] == 0x52 && h == 0x14) {
      const uint8_t* c = b + 3; size_t k = 8;
      memset(a, 0, sizeof a); a[0] = 0x1B; a[1] = 0x1A; uint8_t* r = a + 3;
      r[0] = c[0]; r[1] = 1; r[2] = 1; r[3] = c[3];
      if(c[0] == S2_CMD_LEDS) { f->lights++; }
      if(c[0] == S2_CMD_PAIR) f->pair_commands++;
      if(c[0] == S2_CMD_MEMORY && c[3] != S2_SUB_MEMORY_READ) f->writes_to_memory++;
      if(c[0] == S2_CMD_FEATURE) { if(f->no_features) continue; f->feature_mask = c[8]; }
      if(c[0] == S2_CMD_MEMORY) {
        uint32_t at = s2_u32(c + 12); uint8_t len = c[8]; uint8_t* d = r + 16;
        memcpy(r + 8, c + 8, 8); memset(d, 0xFF, len); k = 16 + len;
        if(at == S2_ADDR_INFO) { memset(d, 0, len); memcpy(d + 2, "HEW10000000001", 14); d[18] = f->wrong_vendor ? 1 : 0x7E; d[19] = 5; d[20] = 0x66; d[21] = 0x20; memset(d + 0x19, 0x40, 9); }
        if(at == S2_ADDR_STICK1) { static const uint8_t cal[9] = {0x00, 0x08, 0x80, 0xB0, 0x04, 0x4B, 0xB0, 0x04, 0x4B}; memcpy(d + S2_STICK_PARAMS, cal, 9); }
      }
      send(f->fd, a, 3 + k, 0);
    }
  }
}
static unsigned seen; static int32_t slid; static int16_t last_x;
static void on_report(Joy2Link* l, const uint8_t* raw, size_t n, uint64_t t, void* u) {
  (void)raw; (void)t; (void)u; CHECK(n == 63);
  if(seen++) slid += s2_mouse_delta(l->dev.r.mouse_x, last_x);
  last_x = l->dev.r.mouse_x;
}
static int start(Fake* f, Joy2Link* l, pthread_t* th) {
  int p[2]; CHECK(!socketpair(AF_UNIX, SOCK_SEQPACKET, 0, p));
  f->fd = p[1]; memset(l, 0, sizeof *l); l->on_report = on_report; seen = 0; slid = 0;
  pthread_create(th, NULL, fake, f);
  return joy2_start(l, p[0], 1, 1);
}
int main(void) {
  Joy2Link l; pthread_t th; char err[100];
  { /* the whole conversation */
    Fake f = {.ask_mtu = 1}; int ok = start(&f, &l, &th);
    if(!ok) printf("  %s\n", l.err);
    CHECK(ok && l.mtu == 247 && f.mtu == 247 && f.ask_mtu == 2);
    CHECK(!l.fixed_handles && l.h_input == 0x0A && l.h_cmd == 0x14 && l.h_reply == 0x1A && l.h_vib == 0x12 && l.h_rate == 0x0C);
    CHECK(l.pid == S2_PID_JOYCON_R && !strcmp(l.serial, "HEW10000000001") && l.dev.colored && l.dev.rgb[0] == 0x40);
    CHECK(l.cal_from == 1 && l.dev.cal[0].cx == 2048 && l.dev.cal[0].maxx == 1200);
    CHECK(l.features == (S2_FEATURES | S2_FEATURE_MOUSE) && f.feature_mask == l.features && f.rate_set == 1 && l.shipping == 0 && !l.factory_gyro);
    uint64_t t0 = joy2_now_ns();
    while(joy2_now_ns() - t0 < 2300000000ull) if(!joy2_pump(&l, 20)) break;
    CHECK(seen > 100 && l.reports == seen && slid > 800 && slid < 3000); /* the counter wrapped on the way */
    CHECK(f.lights >= 3); /* the start and once a second */
    CHECK(l.dev.r.battery_mv == 4000 && (l.dev.r.buttons & S2_A) && s2_mouse_on_surface(&l.dev.r) && l.dev.r.raw[2] == 4096);
    s2_haptic s[3] = {s2_haptic_from(.5f, 160, .5f, 320)}; CHECK(joy2_rumble(&l, s, 1)); usleep(50000); CHECK(f.rumbles == 1);
    CHECK(f.pair_commands == 0 && f.writes_to_memory == 0); /* its console pairing and memory are never touched */
    joy2_close(&l); pthread_join(th, NULL); close(f.fd);
  }
  { /* it does not list its characteristics */
    Fake f = {.no_list = 1}; CHECK(start(&f, &l, &th) && l.fixed_handles && l.h_input == 0x0A && l.h_rate == 0x0C);
    joy2_close(&l); pthread_join(th, NULL); close(f.fd);
  }
  { /* the feature commands get no answer: buttons and sticks still come */
    Fake f = {.no_features = 1}; CHECK(start(&f, &l, &th) && l.features == 0 && l.unanswered == 1);
    CHECK(joy2_pump(&l, 200) && seen > 5); joy2_close(&l); pthread_join(th, NULL); close(f.fd);
  }
  { /* it goes away while playing */
    Fake f = {.hang_up_after = 100}; CHECK(start(&f, &l, &th));
    int up = 1; for(int i = 0; i < 100 && up; i++) up = joy2_pump(&l, 20);
    CHECK(!up && l.err[0]); joy2_close(&l); pthread_join(th, NULL); close(f.fd);
  }
  { /* something else with that id */
    Fake f = {.wrong_vendor = 1}; CHECK(!start(&f, &l, &th) && strstr(l.err, "not a Nintendo")); joy2_close(&l); pthread_join(th, NULL); close(f.fd);
  }
  CHECK(joy2_connect("nonsense", "also", 0, 10, err, sizeof err) == -1 && strstr(err, "address"));
  printf("joy2_link_test: %d checks, %d failed\n", checks, fails);
  return fails != 0;
}
