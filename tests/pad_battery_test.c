/* pad_battery.h on its own (2026-12-29), with a made-up /sys in a temporary
   folder. gcc -O1 -o /tmp/pad_battery_test tests/pad_battery_test.c &&
   /tmp/pad_battery_test */
#include "../runtime/pad_battery.h"
#include <sys/stat.h>
#include <unistd.h>

static int fails;
#define CHECK(c)                                                               \
  do {                                                                         \
    if (!(c)) {                                                                \
      printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c);                       \
      fails++;                                                                 \
    }                                                                          \
  } while (0)

static char root[256];
static void put(const char *dirs, const char *file, const char *text) {
  char p[1024], d[512];
  snprintf(d, sizeof d, "%s", dirs);
  for (char *s = d; (s = strchr(s, '/')); s++) {
    *s = 0;
    snprintf(p, sizeof p, "%s/%s", root, d);
    mkdir(p, 0700);
    *s = '/';
  }
  snprintf(p, sizeof p, "%s/%s", root, d);
  mkdir(p, 0700);
  snprintf(p, sizeof p, "%s/%s/%s", root, d, file);
  FILE *f = fopen(p, "w");
  fputs(text, f);
  fclose(f);
}

int main(void) {
  snprintf(root, sizeof root, "/tmp/pad_battery_test_%d", (int)getpid());
  mkdir(root, 0700);
  PadBattery b;
  char a[18], pair[40];

  /* a Joy-Con: steps only, found by its HID device's HID_UNIQ (lower case in the kernel) */
  put("class/power_supply/nintendo_switch_controller_battery_0005:057E:2007.0004", "uevent",
      "POWER_SUPPLY_NAME=x\nPOWER_SUPPLY_STATUS=Discharging\nPOWER_SUPPLY_PRESENT=1\nPOWER_SUPPLY_CAPACITY_LEVEL=Normal\nPOWER_SUPPLY_SCOPE=Device\n");
  put("class/power_supply/nintendo_switch_controller_battery_0005:057E:2007.0004/device", "uevent",
      "DRIVER=nintendo\nHID_NAME=Joy-Con (R)\nHID_UNIQ=60:6b:ff:7f:ed:9e\n");
  CHECK(pad_battery_one(root, "60:6B:FF:7F:ED:9E", &b) && b.percent == 50 && b.coarse && !b.low && !b.charging);
  CHECK(pad_battery_one(root, "60-6b-ff-7f-ed-9e", &b) && b.percent == 50);
  CHECK(!pad_battery_one(root, "60:6B:FF:7F:ED:9F", &b) && b.percent == -1);
  CHECK(!pad_battery_one(root, "", &b) && !pad_battery_one(root, "nonsense", &b) && !pad_battery_one(root, NULL, &b));

  /* the left one is low: the pair reads as its emptier half, and low */
  put("class/power_supply/nintendo_switch_controller_battery_0005:057E:2006.0003", "uevent",
      "POWER_SUPPLY_STATUS=Discharging\nPOWER_SUPPLY_PRESENT=1\nPOWER_SUPPLY_CAPACITY_LEVEL=Low\n");
  put("class/power_supply/nintendo_switch_controller_battery_0005:057E:2006.0003/device", "uevent", "HID_UNIQ=60:6b:ff:7e:92:bb\n");
  CHECK(pad_battery_one(root, "60:6B:FF:7E:92:BB", &b) && b.percent == 25 && b.low);
  CHECK(pad_battery(root, "60:6B:FF:7E:92:BB,60:6B:FF:7F:ED:9E", &b) && b.percent == 25 && b.low);
  CHECK(pad_battery(root, "60:6B:FF:7F:ED:9E,60:6B:FF:7E:92:BB", &b) && b.percent == 25 && b.low);
  CHECK(pad_battery(root, "60:6B:FF:7F:ED:9E", &b) && b.percent == 50 && !b.low);
  CHECK(pad_battery(root, "AA:AA:AA:AA:AA:AA,60:6B:FF:7F:ED:9E", &b) && b.percent == 50); /* one half unknown: the other */
  CHECK(!pad_battery(root, "", &b) && !pad_battery(root, NULL, &b) && b.percent == -1);

  /* a measured percentage, found by the supply's name; low at 15 and under, never while it charges */
  put("class/power_supply/ps-controller-battery-a0:ab:51:11:22:33", "uevent",
      "POWER_SUPPLY_STATUS=Discharging\nPOWER_SUPPLY_PRESENT=1\nPOWER_SUPPLY_CAPACITY=15\nPOWER_SUPPLY_CAPACITY_LEVEL=Low\n");
  CHECK(pad_battery_one(root, "A0:AB:51:11:22:33", &b) && b.percent == 15 && !b.coarse && b.low);
  put("class/power_supply/ps-controller-battery-a0:ab:51:11:22:33", "uevent",
      "POWER_SUPPLY_STATUS=Discharging\nPOWER_SUPPLY_CAPACITY=16\n");
  CHECK(pad_battery_one(root, "A0:AB:51:11:22:33", &b) && b.percent == 16 && !b.low);
  put("class/power_supply/ps-controller-battery-a0:ab:51:11:22:33", "uevent", "POWER_SUPPLY_STATUS=Charging\nPOWER_SUPPLY_CAPACITY=7\n");
  CHECK(pad_battery_one(root, "A0:AB:51:11:22:33", &b) && b.percent == 7 && b.charging && !b.low);
  /* not there, or nothing heard yet: no battery */
  put("class/power_supply/ps-controller-battery-a0:ab:51:11:22:33", "uevent", "POWER_SUPPLY_PRESENT=0\nPOWER_SUPPLY_CAPACITY=80\n");
  CHECK(!pad_battery_one(root, "A0:AB:51:11:22:33", &b));
  put("class/power_supply/ps-controller-battery-a0:ab:51:11:22:33", "uevent", "POWER_SUPPLY_CAPACITY_LEVEL=Unknown\n");
  CHECK(!pad_battery_one(root, "A0:AB:51:11:22:33", &b));
  /* the laptop's own battery is nobody's */
  put("class/power_supply/BAT1", "uevent", "POWER_SUPPLY_STATUS=Discharging\nPOWER_SUPPLY_CAPACITY=3\n");
  CHECK(pad_battery_one(root, "60:6B:FF:7F:ED:9E", &b) && b.percent == 50);

  /* the address: SDL's serial, else the kernel's for the device path, Bluetooth only */
  CHECK(pad_bt_address(root, NULL, "60-6b-ff-7f-ed-9e", a) && !strcmp(a, "60:6B:FF:7F:ED:9E"));
  put("class/hidraw/hidraw3/device", "uevent", "HID_ID=0005:0000057E:00002007\nHID_NAME=Joy-Con (R)\nHID_UNIQ=60:6b:ff:7f:ed:9e\n");
  put("class/hidraw/hidraw2/device", "uevent", "HID_ID=0005:0000057E:00002006\nHID_NAME=Joy-Con (L)\nHID_UNIQ=60:6b:ff:7e:92:bb\n");
  put("class/hidraw/hidraw5/device", "uevent", "HID_ID=0003:0000057E:00002009\nHID_NAME=Pro Controller\nHID_UNIQ=aa:bb:cc:dd:ee:ff\n");
  CHECK(pad_bt_address(root, "/dev/hidraw3", NULL, a) && !strcmp(a, "60:6B:FF:7F:ED:9E"));
  CHECK(pad_bt_address(root, "/dev/hidraw3", "", a) && !strcmp(a, "60:6B:FF:7F:ED:9E"));
  CHECK(!pad_bt_address(root, "/dev/hidraw5", NULL, a)); /* on a cable */
  CHECK(!pad_bt_address(root, "/dev/hidraw9", NULL, a) && !pad_bt_address(root, "nintendo_joycons_combined", NULL, a));
  put("class/input/event20/device", "uniq", "e5:bc:26:2d:ff:1b\n");
  put("class/input/event20/device/id", "bustype", "0005\n");
  put("class/input/event21/device", "uniq", "0123456789\n");
  put("class/input/event21/device/id", "bustype", "0003\n");
  CHECK(pad_bt_address(root, "/dev/input/event20", NULL, a) && !strcmp(a, "E5:BC:26:2D:FF:1B"));
  CHECK(!pad_bt_address(root, "/dev/input/event21", NULL, a));

  /* SDL's combined pair: the one left and the one right the kernel has */
  CHECK(pad_joycon_pair_addresses(root, pair, sizeof pair) && !strcmp(pair, "60:6B:FF:7E:92:BB,60:6B:FF:7F:ED:9E"));
  put("class/hidraw/hidraw7/device", "uevent", "HID_ID=0005:0000057E:00002007\nHID_NAME=Joy-Con (R)\nHID_UNIQ=60:6b:ff:7f:ed:9e\n");
  CHECK(pad_joycon_pair_addresses(root, pair, sizeof pair)); /* the same Joy-Con twice is one */
  put("class/hidraw/hidraw8/device", "uevent", "HID_ID=0005:0000057E:00002007\nHID_NAME=Joy-Con (R)\nHID_UNIQ=11:22:33:44:55:66\n");
  CHECK(!pad_joycon_pair_addresses(root, pair, sizeof pair) && !pair[0]); /* two rights: nobody can say */

  printf(fails ? "%d FAILED\n" : "pad_battery_test: all passed\n", fails);
  return fails != 0;
}
