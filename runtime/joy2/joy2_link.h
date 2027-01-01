/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the GNU Affero General Public License v3.0, see LICENSE.txt and NOTICE.txt.
   Forks and derived works have to keep the credit to SwitchRecomp by MZ Labs and the startup screen. */
/* One Switch 2 controller (Joy-Con 2, Pro Controller 2) over Bluetooth LE on Linux (2026-12-30): a small GATT client on the kernel's own
   L2CAP attribute socket, and the start-up conversation of joy2_proto.h on it. No root, no bluetoothd pairing: finding the controller's
   address (BlueZ discovery) is the caller's job. SDL and the kernel know these controllers over USB only.
   bonds the controller only through joy2_bond (the caller's choice); without it its pairing with a Switch 2 stays as it is.
   One link = one thread: every call on it comes from the thread that owns it. Tested by tests/joy2_link_test.c on a made-up controller. */
#ifndef JOY2_LINK_H
#define JOY2_LINK_H
#include <stddef.h>
#include <stdint.h>
#include "joy2_proto.h"

typedef struct Joy2Link Joy2Link;
struct Joy2Link {
  int fd;
  int mtu;
  uint16_t h_input, h_cmd, h_reply, h_vib, h_rate; /* attribute handles; h_rate 0: no such descriptor */
  uint16_t h_input_end;                            /* the last handle that belongs to the input characteristic */
  int fixed_handles; /* 1: the controller did not list its characteristics, the published handles are used */
  uint16_t pid;
  char serial[15];
  int cal_from; /* 2 the player's own stick calibration, 1 the factory's, 0 typical values */
  int factory_gyro;
  float gyro_off[3]; /* the factory rest offset in counts, when factory_gyro */
  int shipping;      /* 1: factory shipping mode (a press will not wake it), 0 not, -1 not read */
  int features;      /* the feature bits it accepted; 0: refused */
  s2_dev dev;        /* calibration, colours, the last report */
  uint8_t led;
  uint64_t led_ns;
  unsigned reports, others, unanswered; /* input reports; other notifications; commands without an answer */
  void (*on_report)(Joy2Link*, const uint8_t* raw, size_t n, uint64_t t_ns, void* user);
  void* user;
  void (*log)(Joy2Link*, const char* line);
  /* the answer a command waits for */
  int want_op, want_cmd, got;
  uint8_t ans[600];
  size_t ans_n;
  char err[160]; /* why the last call failed */
};

uint64_t joy2_now_ns(void);
/* Connects the attribute channel: adapter and addr are "AA:BB:CC:DD:EE:FF"; random: the address type BlueZ gives ("random").
   -> a socket, or -1 with the reason in err */
int joy2_connect(const char* adapter, const char* addr, int random, int timeout_ms, char* err, size_t errn);
/* The start-up conversation on a connected socket (taken over by the link): handles, identity, calibration, features (S2_FEATURES, with
   the mouse sensor when mouse), player light, input reports on. player 0..7. -> 1, or 0 with l->err. Set on_report / log before: reports
   may arrive before it returns */
int joy2_start(Joy2Link* l, int fd, int player, int mouse);
/* Stores this adapter as the controller's console (Nintendo's own pairing, command 0x15): afterwards a button press connects it, no Sync,
   and it no longer wakes its Switch 2 until paired with that again. Only for a controller found in pairing mode. -> 1, or 0 with l->err */
int joy2_bond(Joy2Link* l, const char* adapter);
/* Handles what arrives for up to timeout_ms and keeps the link alive (the light, once a second). -> 1, 0 when the link is gone */
int joy2_pump(Joy2Link* l, int timeout_ms);
/* One rumble packet of three 5 ms samples; 1 sent */
int joy2_rumble(Joy2Link* l, const s2_haptic s[3], uint8_t seq);
void joy2_close(Joy2Link* l);
#endif
