/* runtime/bt_pair.c on its own (2026-12-14).
     gcc -std=gnu11 -Wall -Wextra -O1 -g -o /tmp/bt_pair_test tests/bt_pair_test.c runtime/bt_pair.c -ldl -lpthread
     /tmp/bt_pair_test              the parts without a bus (filter, kinds, error words, addresses, the driver check on a made-up /sys)
     /tmp/bt_pair_test live         + LOOKS at this machine: is Bluetooth there, the adapter, the known controllers. Changes nothing
     /tmp/bt_pair_test live search  + searches for 8 s, lists what it found, stops the search. Never turns the adapter on
   The live parts never pair, connect, disconnect, forget or trust anything. */
#include "../runtime/bt_pair.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __linux__
#include <sys/stat.h>
#include <unistd.h>
#endif

static int fails;
#define CHECK(c)                                                               \
  do {                                                                         \
    if (!(c)) {                                                                \
      printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c);                       \
      fails++;                                                                 \
    }                                                                          \
  } while (0)

static int says(const char *error, const char *want) {
  char t[BT_MSG_LEN];
  bt_friendly(error, t, sizeof t);
  if (strcmp(t, want))
    printf("  %s -> [%s], wanted [%s]\n", error ? error : "(null)", t, want);
  return !strcmp(t, want);
}
static int addr(const char *in, const char *want) { /* want NULL: not one */
  char a[18] = "x";
  int ok = bt_address_norm(in, a);
  if (!want)
    return !ok && !a[0];
  if (!ok || strcmp(a, want))
    printf("  %s -> [%s], wanted [%s]\n", in, a, want);
  return ok && !strcmp(a, want);
}

#ifdef __linux__
static char root[256];
static void put(const char *dev, const char *text) {
  char p[1024];
  snprintf(p, sizeof p, "%s/bus/hid/devices/%s", root, dev);
  mkdir(p, 0700);
  snprintf(p, sizeof p, "%s/bus/hid/devices/%s/uevent", root, dev);
  FILE *f = fopen(p, "w");
  fputs(text, f);
  fclose(f);
}
static void driver_checks(void) {
  char p[512];
  const char *tmp = getenv("TMPDIR");
  snprintf(root, sizeof root, "%s/bt_pair_test.XXXXXX", tmp && *tmp ? tmp : "/tmp");
  if (!mkdtemp(root)) {
    printf("FAIL no temporary folder\n");
    fails++;
    return;
  }
  CHECK(!bt_without_driver(root, "AA:BB:CC:DD:EE:01")); /* no hid folder at all */
  snprintf(p, sizeof p, "%s/bus", root);
  mkdir(p, 0700);
  snprintf(p, sizeof p, "%s/bus/hid", root);
  mkdir(p, 0700);
  snprintf(p, sizeof p, "%s/bus/hid/devices", root);
  mkdir(p, 0700);
  put("0005:057E:2009.0001", "DRIVER=nintendo\nHID_ID=0005:0000057E:00002009\nHID_NAME=Pro Controller\nHID_UNIQ=aa:bb:cc:dd:ee:01\n");
  put("0005:045E:0B13.0002", "HID_ID=0005:0000045E:00000B13\nHID_NAME=Backbone Pro\nHID_UNIQ=aa:bb:cc:dd:ee:02\n");
  /* an old one left without a driver next to a live one with: it works */
  put("0005:054C:0CE6.0003", "HID_NAME=DualSense\nHID_UNIQ=aa:bb:cc:dd:ee:03\n");
  put("0005:054C:0CE6.0004", "DRIVER=playstation\nHID_NAME=DualSense\nHID_UNIQ=aa:bb:cc:dd:ee:03\n");
  /* the address must be the whole line, not the start of a longer one */
  put("0005:0000:0000.0005", "HID_UNIQ=aa:bb:cc:dd:ee:04:ff\n");
  CHECK(!bt_without_driver(root, "AA:BB:CC:DD:EE:01"));
  CHECK(bt_without_driver(root, "AA:BB:CC:DD:EE:02"));
  CHECK(bt_without_driver(root, "aa:bb:cc:dd:ee:02"));
  CHECK(!bt_without_driver(root, "AA:BB:CC:DD:EE:03"));
  CHECK(!bt_without_driver(root, "AA:BB:CC:DD:EE:04"));
  CHECK(!bt_without_driver(root, "AA:BB:CC:DD:EE:99")); /* no HID device for it (yet) */
  CHECK(!bt_without_driver(root, ""));
  CHECK(!bt_without_driver(NULL, "AA:BB:CC:DD:EE:02"));
}

static void nap(int ms) { usleep((useconds_t)ms * 1000); }
static void show_state(const char *when) {
  bt_state_t s;
  bt_state(&s);
  printf("%s: library %d, adapter %d, powered %d, searching %d, open %d, busy %d\n", when, s.library, s.adapter, s.powered,
         s.searching, s.open, s.busy);
}
static void show_devices(void) {
  static bt_device d[BT_MAX_DEVICES];
  int n = bt_devices(d, BT_MAX_DEVICES);
  printf("%d controller(s):\n", n);
  for (int i = 0; i < n; i++)
    printf("  %-28s %s  %-12s %-22s paired %d connected %d trusted %d no_driver %d busy %d seen %d rssi %d wants_pair %d\n      %s\n",
           d[i].name, d[i].address, d[i].kind, d[i].kind_label, d[i].paired, d[i].connected, d[i].trusted, d[i].no_driver,
           d[i].busy, d[i].seen, d[i].rssi, d[i].wants_pair, d[i].path);
}
static int live(int search) {
  bt_state_t s;
  char msg[BT_MSG_LEN];
  int bad = 0;
  bt_never_power_on = 1; /* look, don't touch */
  bt_available();        /* asks; the answer comes on the module's own thread */
  for (int i = 0; i < 50; i++) {
    bt_state(&s);
    if (s.probed)
      break;
    nap(100);
  }
  if (!s.probed) {
    printf("FAIL no answer in 5 s\n");
    bt_shutdown();
    return 1;
  }
  printf("bt_available() = %d\n", bt_available());
  show_state("now");
  show_devices();
  if (search && (!s.adapter || !s.powered)) {
    printf("search skipped: %s (this test never turns it on)\n", s.adapter ? "Bluetooth is off" : "no adapter");
  } else if (search) {
    int was = s.searching;
    printf("searching 8 s (the adapter was %ssearching before, by somebody else)\n", was ? "already " : "not ");
    bt_open();
    for (int i = 0; i < 16; i++) { /* as the page would: twice a second */
      nap(500);
      if (bt_poll()) {
        bt_message(msg, sizeof msg, &bad);
        printf("  %.1f s: changed; message [%s]%s\n", (i + 1) * 0.5, msg, bad ? " (bad)" : "");
      }
      if (i == 3)
        show_state("  2 s in");
    }
    show_state("after 8 s");
    show_devices();
    bt_close();
    for (int i = 0; i < 30; i++) { /* until the module has let go */
      nap(100);
      bt_state(&s);
      if (!s.open)
        break;
    }
    printf("closed: open %d\n", s.open);
  }
  bt_shutdown(); /* (ends the search too if anything above went wrong) */
  bt_state(&s);
  printf("after shutdown: probed %d adapter %d open %d\n", s.probed, s.adapter, s.open);
  return 0;
}
#endif

int main(int argc, char **argv) {
  /* a failed connect: only a controller that answered and said no is a refusal (Pair again); off or asleep is "turn it on"; unknown
     is never a refusal */
  CHECK(bt_connect_failure("org.bluez.Error.Failed", "br-connection-key-missing") == 1);
  CHECK(bt_connect_failure("org.bluez.Error.AuthenticationFailed", "") == 1);
  CHECK(bt_connect_failure("org.bluez.Error.Failed", "Host is down") == 2);
  CHECK(bt_connect_failure("org.bluez.Error.Failed", "br-connection-page-timeout") == 2);
  CHECK(bt_connect_failure("org.freedesktop.DBus.Error.NoReply", "") == 2);
  CHECK(bt_connect_failure("org.bluez.Error.Failed", "br-connection-busy") == 0);
  CHECK(bt_connect_failure("org.bluez.Error.Failed", "") == 0);
  CHECK(bt_connect_failure(NULL, NULL) == 0);

  /* the filter: BlueZ's icon, or a controller's name */
  CHECK(bt_looks_like_controller("Joy-Con (L)", ""));
  CHECK(bt_looks_like_controller("JoyCon R", NULL));
  CHECK(bt_looks_like_controller("Pro Controller", ""));
  CHECK(bt_looks_like_controller("8BitDo Pro 3", ""));
  CHECK(bt_looks_like_controller("Xbox Wireless Controller", ""));
  CHECK(bt_looks_like_controller("DualSense Wireless Controller", ""));
  CHECK(bt_looks_like_controller("Wireless Controller", ""));
  CHECK(bt_looks_like_controller("Some GAMEPAD thing", ""));
  CHECK(bt_looks_like_controller("Game Controller", ""));
  CHECK(bt_looks_like_controller("GameController", ""));
  CHECK(bt_looks_like_controller("SNES Controller", ""));
  CHECK(bt_looks_like_controller("N64 Controller", ""));
  CHECK(bt_looks_like_controller("Genesis pad", ""));
  CHECK(bt_looks_like_controller("GameCube adapter", ""));
  CHECK(bt_looks_like_controller("Backbone Pro", "input-gaming")); /* by icon alone */
  CHECK(!bt_looks_like_controller("Backbone Pro", "input-keyboard"));
  CHECK(!bt_looks_like_controller("AirPods Pro", "audio-headset"));
  CHECK(!bt_looks_like_controller("Game  Controller", "")); /* one space at most, as the launcher's pattern */
  CHECK(!bt_looks_like_controller("Joy--Con", ""));
  CHECK(!bt_looks_like_controller("", ""));
  CHECK(!bt_looks_like_controller(NULL, NULL));
  CHECK(!bt_looks_like_controller("xbo", "input-gamin"));

  /* kinds, the launcher's ids, and their words */
  CHECK(!strcmp(bt_kind_of("Joy-Con (L)"), "joycon-left"));
  CHECK(!strcmp(bt_kind_of("JOYCON (L)"), "joycon-left"));
  CHECK(!strcmp(bt_kind_of("Joy-Con L"), "joycon-left"));
  CHECK(!strcmp(bt_kind_of("Joy-Con (R)"), "joycon-right"));
  CHECK(!strcmp(bt_kind_of("Joy-Con R"), "joycon-right"));
  CHECK(!strcmp(bt_kind_of("Nintendo Joy-Con"), "joycon-pair"));
  CHECK(!strcmp(bt_kind_of("Pro Controller"), "pro"));
  CHECK(!strcmp(bt_kind_of("Xbox Wireless Controller"), "xbox")); /* xbox before "wireless controller" */
  CHECK(!strcmp(bt_kind_of("DualSense Wireless Controller"), "playstation"));
  CHECK(!strcmp(bt_kind_of("DUALSHOCK 4"), "playstation"));
  CHECK(!strcmp(bt_kind_of("Wireless Controller"), "playstation"));
  CHECK(!strcmp(bt_kind_of("8BitDo Pro 3"), "gamepad"));
  CHECK(!strcmp(bt_kind_of(""), "gamepad"));
  CHECK(!strcmp(bt_kind_of(NULL), "gamepad"));
  CHECK(!strcmp(bt_kind_label("joycon-left"), "Joy-Con (L)"));
  CHECK(!strcmp(bt_kind_label("joycon-right"), "Joy-Con (R)"));
  CHECK(!strcmp(bt_kind_label("joycon-pair"), "Joy-Con"));
  CHECK(!strcmp(bt_kind_label("pro"), "Pro Controller"));
  CHECK(!strcmp(bt_kind_label("xbox"), "Xbox controller"));
  CHECK(!strcmp(bt_kind_label("playstation"), "PlayStation controller"));
  CHECK(!strcmp(bt_kind_label("gamepad"), "Controller"));
  CHECK(!strcmp(bt_kind_label("whatever"), "Controller"));
  CHECK(!strcmp(bt_kind_label(NULL), "Controller"));

  /* BlueZ's error names in plain words: the launcher's table, in its order */
  const char *no = "The controller said no. Hold its sync button again and try once more.";
  const char *silent = "The controller did not answer. Hold its sync button until the lights run, then try again.";
  CHECK(says("org.bluez.Error.AuthenticationFailed", no));
  CHECK(says("org.bluez.Error.AuthenticationRejected", no));
  CHECK(says("org.bluez.Error.AuthenticationTimeout", silent));
  CHECK(says("org.bluez.Error.ConnectionAttemptFailed", silent));
  CHECK(says("org.freedesktop.DBus.Error.Timeout", silent));
  CHECK(says("org.freedesktop.DBus.Error.TimedOut", "It did not work (TimedOut)."));
  CHECK(says("org.freedesktop.DBus.Error.NoReply", silent));
  CHECK(says("org.bluez.Error.AlreadyExists", "Already paired."));
  CHECK(says("org.bluez.Error.InProgress", "Already pairing, a moment."));
  CHECK(says("org.bluez.Error.NotReady", "Bluetooth is not ready yet."));
  CHECK(says("org.bluez.Error.Failed", "It did not work (Failed)."));
  CHECK(says("org.bluez.Error.AuthenticationCanceled", "It did not work (AuthenticationCanceled)."));
  CHECK(says("NoDots", "It did not work (NoDots)."));
  CHECK(says("", "It did not work ()."));
  CHECK(says(NULL, "It did not work ()."));
  {
    char tiny[8];
    bt_friendly("org.bluez.Error.NotReady", tiny, sizeof tiny); /* cut, not overrun */
    CHECK(strlen(tiny) == 7);
  }

  /* addresses */
  CHECK(addr("aa:bb:cc:dd:ee:ff", "AA:BB:CC:DD:EE:FF"));
  CHECK(addr("  0A:1b:2C:3d:4E:5f \n", "0A:1B:2C:3D:4E:5F"));
  CHECK(addr("aa-bb-cc-dd-ee-ff", "AA:BB:CC:DD:EE:FF"));
  CHECK(addr("/org/bluez/hci0/dev_98_B6_E9_12_34_56", "98:B6:E9:12:34:56"));
  CHECK(addr("dev_98_b6_e9_12_34_56", "98:B6:E9:12:34:56"));
  CHECK(addr("aa:bb:cc:dd:ee", NULL));
  CHECK(addr("aa:bb:cc:dd:ee:ff:00", NULL));
  CHECK(addr("aa:bb:cc:dd:ee:fg", NULL));
  CHECK(addr("aabbccddeeff", NULL));
  CHECK(addr("/org/bluez/hci0", NULL));
  CHECK(addr("", NULL));
  CHECK(addr(NULL, NULL));
  CHECK(bt_address_same("AA:BB:CC:DD:EE:FF", "aa:bb:cc:dd:ee:ff"));
  CHECK(!bt_address_same("AA:BB:CC:DD:EE:FF", "aa:bb:cc:dd:ee:f0"));
  CHECK(!bt_address_same("AA:BB:CC:DD:EE:FF", "aa:bb:cc:dd:ee"));
  CHECK(!bt_address_same("", "aa:bb:cc:dd:ee:ff"));
  CHECK(!bt_address_same(NULL, "aa:bb:cc:dd:ee:ff"));

  /* before anything was asked, and with nothing started: all harmless */
  {
    bt_state_t s;
    bt_device d[2];
    char msg[BT_MSG_LEN] = "x";
    int bad = 7;
    bt_state(&s);
    CHECK(!s.probed && !s.adapter && !s.open);
    CHECK(bt_devices(d, 2) == 0);
    CHECK(bt_poll() == 0);
    bt_message(msg, sizeof msg, &bad);
    CHECK(!msg[0] && !bad);
    bt_close();    /* closed before it was ever opened */
    bt_shutdown(); /* and ended before it began */
  }
#ifdef __linux__
  driver_checks();
#endif
  printf("%s (%d failed)\n", fails ? "FAIL" : "pass", fails);
#ifdef __linux__
  if (argc > 1 && !strcmp(argv[1], "live"))
    return live(argc > 2 && !strcmp(argv[2], "search")) || fails != 0;
#else
  (void)argc, (void)argv;
#endif
  return fails != 0;
}
