/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the GNU Affero General Public License v3.0, see LICENSE.txt and NOTICE.txt.
   Forks and derived works have to keep the credit to SwitchRecomp by MZ Labs and the startup screen. */
/* See joy2_link.h. The order of the conversation is nxnative's pad_switch2_apple.m (MIT), the one run on real Joy-Con 2s; the report-rate
   descriptor is mkw-recomp's (MIT). The attribute protocol is the Bluetooth Core Specification's (Vol 3 Part F). */
#include <sys/random.h>
#include "joy2_link.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define UUID_RATE_DESC "679D5510-5A24-4DEE-9557-95DF80486ECB"
#define MTU_WANTED 247
enum { /* attribute opcodes */
  ATT_ERROR = 0x01, ATT_MTU_REQ = 0x02, ATT_MTU_RSP = 0x03, ATT_INFO_REQ = 0x04, ATT_INFO_RSP = 0x05, ATT_TYPE_REQ = 0x08,
  ATT_TYPE_RSP = 0x09, ATT_WRITE_REQ = 0x12, ATT_WRITE_RSP = 0x13, ATT_NOTIFY = 0x1B, ATT_INDICATE = 0x1D, ATT_CONFIRM = 0x1E,
  ATT_WRITE_CMD = 0x52
};
/* the kernel's Bluetooth socket numbers, so that building needs no bluez headers */
enum { AF_BT = 31, PROTO_L2CAP = 0, SOL_BT = 274, OPT_BT_SECURITY = 4, CID_ATT = 4, ADDR_LE_PUBLIC = 1, ADDR_LE_RANDOM = 2 };
struct l2_addr {
  uint16_t family, psm;
  uint8_t bdaddr[6];
  uint16_t cid;
  uint8_t type;
};
struct bt_sec { uint8_t level, key_size; };

uint64_t joy2_now_ns(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}
static int fail(Joy2Link* l, const char* fmt, ...) {
  va_list a;
  va_start(a, fmt);
  vsnprintf(l->err, sizeof l->err, fmt, a);
  va_end(a);
  return 0;
}
static void say(Joy2Link* l, const char* fmt, ...) {
  char s[240];
  va_list a;
  if(!l->log) return;
  va_start(a, fmt);
  vsnprintf(s, sizeof s, fmt, a);
  va_end(a);
  l->log(l, s);
}
static int addr_parse(const char* s, uint8_t out[6]) { /* "AA:..:FF" -> little endian */
  unsigned v[6];
  int end = 0;
  if(!s || sscanf(s, "%2x:%2x:%2x:%2x:%2x:%2x%n", &v[5], &v[4], &v[3], &v[2], &v[1], &v[0], &end) != 6 || s[end]) return 0;
  for(int i = 0; i < 6; i++) out[i] = (uint8_t)v[i];
  return 1;
}

int joy2_connect(const char* adapter, const char* addr, int random, int timeout_ms, char* err, size_t errn) {
  struct l2_addr me = {.family = AF_BT, .cid = CID_ATT, .type = ADDR_LE_PUBLIC};
  struct l2_addr to = {.family = AF_BT, .cid = CID_ATT, .type = random ? ADDR_LE_RANDOM : ADDR_LE_PUBLIC};
  struct bt_sec sec = {1, 0}; /* low: the controller hangs up on standard pairing */
  if(!addr_parse(adapter, me.bdaddr) || !addr_parse(addr, to.bdaddr)) {
    snprintf(err, errn, "not a Bluetooth address");
    return -1;
  }
  int fd = socket(AF_BT, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, PROTO_L2CAP);
  if(fd < 0) {
    snprintf(err, errn, "no Bluetooth socket: %s", strerror(errno));
    return -1;
  }
  const char* step = "bind";
  if(bind(fd, (struct sockaddr*)&me, sizeof me) < 0) goto bad;
  step = "security level";
  if(setsockopt(fd, SOL_BT, OPT_BT_SECURITY, &sec, sizeof sec) < 0) goto bad;
  step = "connect";
  if(connect(fd, (struct sockaddr*)&to, sizeof to) < 0) {
    if(errno != EINPROGRESS && errno != EAGAIN) goto bad;
    struct pollfd p = {fd, POLLOUT, 0};
    int r, e = 0;
    socklen_t en = sizeof e;
    do r = poll(&p, 1, timeout_ms);
    while(r < 0 && errno == EINTR);
    if(r == 0) errno = ETIMEDOUT;
    if(r <= 0) goto bad;
    if(getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &en) < 0) goto bad;
    if(e) {
      errno = e;
      goto bad;
    }
  }
  return fd;
bad:
  snprintf(err, errn, "%s: %s", step, strerror(errno));
  close(fd);
  return -1;
}

static int put(Joy2Link* l, const uint8_t* d, size_t n) {
  for(int tries = 0; tries < 50; tries++) {
    if(send(l->fd, d, n, MSG_NOSIGNAL) == (ssize_t)n) return 1;
    if(errno == EINTR) continue;
    if(errno != EAGAIN && errno != ENOBUFS) break;
    struct pollfd p = {l->fd, POLLOUT, 0};
    poll(&p, 1, 10);
  }
  return fail(l, "send: %s", strerror(errno));
}
static void le16(uint8_t* p, uint16_t v) {
  p[0] = (uint8_t)v;
  p[1] = (uint8_t)(v >> 8);
}

/* one packet from the controller */
static void take(Joy2Link* l, const uint8_t* d, size_t n, uint64_t t) {
  if(!n) return;
  if(d[0] == ATT_NOTIFY || d[0] == ATT_INDICATE) {
    if(d[0] == ATT_INDICATE) {
      uint8_t c = ATT_CONFIRM;
      put(l, &c, 1);
    }
    if(n < 3) return;
    uint16_t h = s2_u16(d + 1);
    d += 3;
    n -= 3;
    s2_report r;
    if(h == l->h_input && s2_report_parse(d, n, &r)) {
      l->dev.r = r;
      l->dev.have = 1;
      l->reports++;
      if(l->on_report) l->on_report(l, d, n, t, l->user);
    } else if(h == l->h_reply && l->want_cmd >= 0 && s2_reply_is(d, n, (uint8_t)l->want_cmd)) {
      l->ans_n = n < sizeof l->ans ? n : sizeof l->ans;
      memcpy(l->ans, d, l->ans_n);
      l->want_cmd = -1;
      l->got = 1;
    } else l->others++;
    return;
  }
  if(d[0] == ATT_MTU_REQ) { /* the controller may ask too */
    uint8_t a[3] = {ATT_MTU_RSP};
    le16(a + 1, MTU_WANTED);
    put(l, a, 3);
    return;
  }
  if(l->want_op && (d[0] == l->want_op || (d[0] == ATT_ERROR && n >= 5))) {
    l->ans_n = n < sizeof l->ans ? n : sizeof l->ans;
    memcpy(l->ans, d, l->ans_n);
    l->got = d[0] == ATT_ERROR ? -1 : 1;
    l->want_op = 0;
    return;
  }
  if(!(d[0] & 1) && !(d[0] & 0x40)) { /* any other request: not supported here */
    uint8_t a[5] = {ATT_ERROR, d[0], 0, 0, 0x06};
    put(l, a, 5);
  }
}
/* takes packets until an answer is in (when waiting for one) or the time is up; 0: the link is gone */
static int run(Joy2Link* l, int ms, int waiting) {
  uint64_t end = joy2_now_ns() + (uint64_t)(ms < 0 ? 0 : ms) * 1000000ull;
  for(;;) {
    uint8_t b[700];
    ssize_t n = recv(l->fd, b, sizeof b, MSG_DONTWAIT);
    if(n > 0) {
      take(l, b, (size_t)n, joy2_now_ns());
      if(waiting && l->got) return 1;
      if(joy2_now_ns() >= end) return 1; /* a busy link must not hold the caller */
      continue;
    }
    if(n == 0) return fail(l, "the controller ended the connection");
    if(errno == EINTR) continue;
    if(errno != EAGAIN && errno != EWOULDBLOCK) return fail(l, "the connection was lost: %s", strerror(errno));
    uint64_t now = joy2_now_ns();
    if(now >= end) return 1;
    struct pollfd p = {l->fd, POLLIN, 0};
    poll(&p, 1, (int)((end - now + 999999) / 1000000));
  }
}
/* an attribute request -> 1 answered, -1 answered with an error, 0 no answer or no link (l->err) */
static int ask(Joy2Link* l, const uint8_t* d, size_t n, int want) {
  l->want_op = want;
  l->got = 0;
  l->err[0] = 0;
  if(!put(l, d, n)) return 0;
  int up = run(l, 3000, 1);
  l->want_op = 0;
  if(!up) return 0;
  if(!l->got) return fail(l, "no answer to attribute request 0x%02x", d[0]);
  return l->got;
}
static int subscribe(Joy2Link* l, uint16_t value_handle) {
  uint8_t w[5] = {ATT_WRITE_REQ};
  le16(w + 1, (uint16_t)(value_handle + 1)); /* its configuration descriptor follows the value */
  le16(w + 3, 1);
  return ask(l, w, 5, ATT_WRITE_RSP);
}
/* a controller command -> 1 with the answer in l->ans */
static int command(Joy2Link* l, uint8_t cmd, uint8_t sub, const uint8_t* pay, size_t n) {
  uint8_t f[3 + 8 + 64] = {ATT_WRITE_CMD};
  size_t k = s2_command(f + 3, sizeof f - 3, cmd, sub, pay, n);
  if(!k) return fail(l, "command too long");
  le16(f + 1, l->h_cmd);
  l->want_cmd = cmd;
  l->got = 0;
  l->err[0] = 0;
  if(!put(l, f, 3 + k)) return 0;
  int up = run(l, 2000, 1);
  l->want_cmd = -1;
  if(!up) return 0;
  if(!l->got) {
    l->unanswered++;
    return fail(l, "no answer to command 0x%02x/0x%02x", cmd, sub);
  }
  return 1;
}
static int read_memory(Joy2Link* l, uint32_t at, uint8_t n, uint8_t* out) {
  uint8_t p[8];
  s2_memory_payload(p, n, at);
  if(!command(l, S2_CMD_MEMORY, S2_SUB_MEMORY_READ, p, 8)) return 0;
  if(l->ans_n < (size_t)S2_REPLY_DATA + n || s2_u32(l->ans + 12) != at) return fail(l, "a short or wrong answer to the read at 0x%06x", (unsigned)at);
  memcpy(out, l->ans + S2_REPLY_DATA, n);
  return 1;
}

static void uuid_le(const char* s, uint8_t out[16]) { /* text -> the little-endian bytes attributes carry */
  int k = 15;
  for(; *s && k >= 0; s++) {
    unsigned v;
    if(*s == '-') continue;
    sscanf(s, "%2x", &v);
    out[k--] = (uint8_t)v;
    s++;
  }
}
static int is_uuid(const uint8_t* p, const char* text) {
  uint8_t u[16];
  uuid_le(text, u);
  return !memcmp(p, u, 16);
}
/* the characteristics by their ids; a controller that does not list them gets the published fixed handles */
static int find_handles(Joy2Link* l) {
  uint16_t at = 1, prev = 0;
  l->h_input = l->h_cmd = l->h_reply = l->h_vib = l->h_rate = l->h_input_end = 0;
  for(int rounds = 0; rounds < 64; rounds++) {
    uint8_t q[7] = {ATT_TYPE_REQ, 0, 0, 0xFF, 0xFF, 0x03, 0x28}; /* "characteristic" declarations */
    le16(q + 1, at);
    int r = ask(l, q, 7, ATT_TYPE_RSP);
    if(!r && (l->err[0] && strncmp(l->err, "no answer", 9))) return 0; /* the link is gone */
    if(r != 1) break;
    size_t step = l->ans_n > 1 ? l->ans[1] : 0;
    if(step < 7) break;
    uint16_t last = 0;
    for(size_t o = 2; o + step <= l->ans_n; o += step) {
      const uint8_t* e = l->ans + o;
      uint16_t decl = s2_u16(e), value = s2_u16(e + 3);
      if(prev && prev == l->h_input) l->h_input_end = (uint16_t)(decl - 1);
      prev = value;
      last = decl;
      if(step != 21) continue;
      if(is_uuid(e + 5, S2_UUID_INPUT)) l->h_input = value;
      else if(is_uuid(e + 5, S2_UUID_CMD_WR)) l->h_cmd = value;
      else if(is_uuid(e + 5, S2_UUID_CMD_RSP)) l->h_reply = value;
      else if(is_uuid(e + 5, S2_UUID_VIB_JOYCON_R) || is_uuid(e + 5, S2_UUID_VIB_JOYCON_L) || is_uuid(e + 5, S2_UUID_VIB_PRO)) l->h_vib = value;
    }
    if(last < at || last == 0xFFFF) break;
    at = (uint16_t)(last + 1);
  }
  if(!l->h_input || !l->h_cmd || !l->h_reply) {
    l->fixed_handles = 1;
    l->h_input = 0x000A;
    l->h_input_end = 0x000C;
    l->h_vib = 0x0012;
    l->h_cmd = 0x0014;
    l->h_reply = 0x001A;
  }
  /* the report-rate descriptor among the input characteristic's own */
  for(uint16_t h = (uint16_t)(l->h_input + 1), n = 0; l->h_input_end >= h && n < 8; n++) {
    uint8_t q[5] = {ATT_INFO_REQ};
    le16(q + 1, h);
    le16(q + 3, l->h_input_end);
    if(ask(l, q, 5, ATT_INFO_RSP) != 1 || l->ans_n < 6) break;
    size_t step = l->ans[1] == 2 ? 18 : 4;
    uint16_t last = 0;
    for(size_t o = 2; o + step <= l->ans_n; o += step) {
      last = s2_u16(l->ans + o);
      if(step == 18 && is_uuid(l->ans + o + 2, UUID_RATE_DESC)) l->h_rate = last;
    }
    if(last < h) break;
    h = (uint16_t)(last + 1);
  }
  l->err[0] = 0;
  return 1;
}

static int light(Joy2Link* l) { /* also what keeps the link up: it drops after about ten seconds without a write from here */
  uint8_t p[4] = {l->led}, f[3 + 12] = {ATT_WRITE_CMD};
  size_t k = s2_command(f + 3, sizeof f - 3, S2_CMD_LEDS, S2_SUB_LEDS_SET, p, 4);
  le16(f + 1, l->h_cmd);
  l->led_ns = joy2_now_ns();
  return put(l, f, 3 + k);
}

int joy2_start(Joy2Link* l, int fd, int player, int mouse) {
  uint8_t b[0x40], user[0x0B];
  l->fd = fd;
  l->want_cmd = -1;
  l->want_op = 0;
  l->shipping = -1;
  l->mtu = 23;
  l->led = s2_led_pattern[player & 7];
  int fl = fcntl(fd, F_GETFL);
  if(fl >= 0) fcntl(fd, F_SETFL, fl | O_NONBLOCK);

  uint8_t m[3] = {ATT_MTU_REQ};
  le16(m + 1, MTU_WANTED);
  int r = ask(l, m, 3, ATT_MTU_RSP);
  if(!r) return 0;
  if(r == 1 && l->ans_n >= 3) {
    int theirs = s2_u16(l->ans + 1);
    l->mtu = theirs < 23 ? 23 : theirs < MTU_WANTED ? theirs : MTU_WANTED;
  }
  if(l->mtu < 66) say(l, "packets of %d bytes only: a report needs 66", l->mtu);
  if(!find_handles(l)) return 0;
  say(l, "packets of %d bytes; handles: input 0x%04x, commands 0x%04x, answers 0x%04x, rumble 0x%04x, report rate 0x%04x%s", l->mtu, l->h_input,
      l->h_cmd, l->h_reply, l->h_vib, l->h_rate, l->fixed_handles ? " (not listed by the controller: the published ones)" : "");
  if((r = subscribe(l, l->h_reply)) != 1) return r ? fail(l, "the controller refused its answer channel (error 0x%02x)", l->ans[4]) : 0;

  uint16_t vid = 0;
  if(!read_memory(l, S2_ADDR_INFO, 0x40, b)) return 0;
  if(!s2_info_parse(b, 0x40, &vid, &l->pid, l->serial) || vid != S2_VENDOR_ID) return fail(l, "not a Nintendo controller (%04x:%04x)", vid, l->pid);
  l->dev.pid = l->pid;
  l->dev.colored = s2_info_colors(b, 0x40, l->dev.rgb);
  if(read_memory(l, S2_ADDR_GYRO_CAL, 0x10, b)) l->factory_gyro = s2_gyro_cal_parse(b, 0x10, l->gyro_off);
  if(read_memory(l, S2_ADDR_SHIPMENT, S2_SHIPMENT_CHECK, b)) l->shipping = s2_shipment_active(b, S2_SHIPMENT_CHECK);
  for(int i = 0; i < (l->pid == S2_PID_PRO ? 2 : 1); i++) {
    int have_user = read_memory(l, i ? S2_ADDR_USER_STICK2 : S2_ADDR_USER_STICK1, sizeof user, user);
    int have = read_memory(l, i ? S2_ADDR_STICK2 : S2_ADDR_STICK1, S2_STICK_BLOCK, b);
    int from = s2_cal_from_flash(have ? b : NULL, S2_STICK_BLOCK, have_user ? user : NULL, sizeof user, &l->dev.cal[i]);
    if(!i) l->cal_from = from;
  }
  uint8_t fe[4] = {(uint8_t)(S2_FEATURES | (mouse ? S2_FEATURE_MOUSE : 0))};
  if(command(l, S2_CMD_FEATURE, S2_SUB_FEATURE_SET, fe, 4) && command(l, S2_CMD_FEATURE, S2_SUB_FEATURE_ENABLE, fe, 4)) l->features = fe[0];
  else if(l->unanswered == 0) return 0; /* the link is gone, not a refusal */
  else say(l, "the sensors were not turned on: %s", l->err);
  if(!light(l)) return 0;
  if(l->h_rate) {
    uint8_t w[5] = {ATT_WRITE_REQ, 0, 0, 0x85, 0x00};
    le16(w + 1, l->h_rate);
    r = ask(l, w, 5, ATT_WRITE_RSP);
    say(l, "report rate %s", r == 1 ? "set" : r ? "refused" : "not answered");
  }
  if((r = subscribe(l, l->h_input)) != 1) return r ? fail(l, "the controller refused its input channel (error 0x%02x)", l->ans[4]) : 0;
  l->err[0] = 0;
  return 1;
}

/* The console's own pairing (joy2_proto.h, Bonding): this adapter's address and two fresh keys are stored in the controller, in place of
   its console's. From then on a button press makes it call this adapter. adapter: "AA:BB:CC:DD:EE:FF" */
int joy2_bond(Joy2Link* l, const char* adapter) {
  unsigned a[6];
  uint8_t host[6], hp[S2_PAIR_HOST_LEN], k[2][16], kp[S2_PAIR_KEY_LEN], last = 0;
  if(sscanf(adapter, "%x:%x:%x:%x:%x:%x", &a[0], &a[1], &a[2], &a[3], &a[4], &a[5]) != 6) return fail(l, "no adapter address to pair with");
  for(int i = 0; i < 6; i++) host[i] = (uint8_t)a[5 - i]; /* little endian */
  if(getrandom(k, sizeof k, 0) != (ssize_t)sizeof k) return fail(l, "no random keys");
  s2_pair_host_payload(hp, host);
  if(!command(l, S2_CMD_PAIR, S2_SUB_PAIR_HOST, hp, sizeof hp)) return 0;
  s2_pair_key_payload(kp, k[0]);
  if(!command(l, S2_CMD_PAIR, S2_SUB_PAIR_KEY1, kp, sizeof kp)) return 0;
  s2_pair_key_payload(kp, k[1]);
  if(!command(l, S2_CMD_PAIR, S2_SUB_PAIR_KEY2, kp, sizeof kp)) return 0;
  return command(l, S2_CMD_PAIR, S2_SUB_PAIR_DONE, &last, 1);
}
int joy2_pump(Joy2Link* l, int timeout_ms) {
  if(joy2_now_ns() - l->led_ns >= 1000000000ull && !light(l)) return 0;
  return run(l, timeout_ms, 0);
}
int joy2_rumble(Joy2Link* l, const s2_haptic s[3], uint8_t seq) {
  uint8_t f[3 + 33] = {ATT_WRITE_CMD};
  if(!l->h_vib) return 0;
  le16(f + 1, l->h_vib);
  size_t k = s2_rumble_packet3(f + 3, s, s, seq);
  return put(l, f, 3 + k);
}
void joy2_close(Joy2Link* l) {
  if(l->fd >= 0) close(l->fd);
  l->fd = -1;
}
