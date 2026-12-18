/* Bluetooth controllers from the pause menu (2026-12-14): search, pair, connect, disconnect and forget game controllers through BlueZ
   on the system bus (org.bluez), the same calls in the same order as Game Shelf's Add controller panel (gameshelf src/bluetooth.cpp,
   proven there with Joy-Cons, a Backbone and an 8BitDo). No link-time dependency: libdbus-1.so.3 is loaded when first needed (dlopen),
   and with no library, no system bus or no BlueZ everything here is a harmless no-op and bt_available() says 0.

   Nothing here waits on D-Bus: every call only takes a short lock and leaves a note for a thread of this module's own, which talks to
   BlueZ (each BlueZ call waits 2 s at most there; pairing up to 60 s, connecting 30 s, without holding anything up). So the menu's
   draw thread and the input thread may call anything here at any time, from either thread.

   The page:  bt_open() when it opens, bt_poll() about twice a second while it shows (redraw when it returns 1), bt_devices() +
   bt_state() + bt_message() to draw it, bt_close() when it closes. Buttons per row, as in Game Shelf's panel:
     not paired                  -> Pair     bt_pair
     paired, not connected       -> Connect  bt_connect (also when the search sees it: nothing is forgotten on a guess)
     paired + refused            -> Pair again  bt_repair, ONLY after the person confirmed (it forgets the controller first)
     paired                      -> Forget   bt_forget
     connected                   -> Disconnect bt_disconnect (Game Shelf has this on its home bar, by address)
   Linux only; elsewhere (the Windows build) the same functions exist and do nothing. */
#ifndef BT_PAIR_H
#define BT_PAIR_H
#include <stddef.h>

#define BT_MAX_DEVICES 32
#define BT_PATH_LEN 128
#define BT_NAME_LEN 96
#define BT_MSG_LEN 256

typedef struct {
  char path[BT_PATH_LEN]; /* BlueZ's object, /org/bluez/hci0/dev_AA_BB_CC_DD_EE_FF: what the actions below take */
  char name[BT_NAME_LEN]; /* its alias, else its name, else its address */
  char address[18];       /* AA:BB:CC:DD:EE:FF */
  char kind[16];          /* by name, Game Shelf's kinds: joycon-left joycon-right joycon-pair pro xbox playstation gamepad */
  char kind_label[32];    /* the kind in words: "Joy-Con (L)", "Pro Controller", "Controller"... (bt_kind_label) */
  int paired, connected, trusted;
  int no_driver;  /* connected, but its HID device has no Linux driver: games can't see it */
  int busy;       /* being paired or connected right now */
  int seen;       /* the search sees it at this moment (it answers: RSSI) */
  int rssi;       /* signal in dBm, -999 when not seen */
  int wants_pair; /* paired, not connected, and seen: it answers the search. NOT a reason to forget it (2026-12-14: a paired Joy-Con
                     that was only seen lost its pairing to one press); a hint for the wording at most */
  int refused;    /* paired, and while this page was open a connect to it was refused (or dropped at once) although it answered the
                     search: its own pairing with this computer is most likely gone. Only now may Pair again (bt_repair) be offered */
} bt_device;

typedef struct {
  int probed;    /* BlueZ has been asked at least once (before that everything below is 0) */
  int library;   /* libdbus-1 loaded */
  int adapter;   /* a Bluetooth adapter is there (= bt_available) */
  int powered;   /* and it is on */
  int searching; /* the adapter is searching (anybody's search, BlueZ's Discovering) */
  int open;      /* between bt_open and bt_close */
  int busy;      /* pairing or connecting something */
} bt_state_t;

/* 1 when an adapter is there. Never waits: the first call starts the question (answered some milliseconds later, bt_state's probed says
   when), later calls ask again at most every 5 s while the page is closed */
int bt_available(void);
void bt_state(bt_state_t* out);

/* the page opened: Bluetooth is turned on if it is off, and the search starts (and starts again after each pairing) */
void bt_open(void);
/* the page closed: the search stops, the message clears. A pairing under way still finishes */
void bt_close(void);
/* about twice a second while the page shows. 1 when the list, the state or the message changed since the last call. Also the page's
   sign of life: an open page that stops calling this for 6 s is closed by itself, so a search is never left running behind a game */
int bt_poll(void);
/* the controllers, sorted connected first, then paired, then by name; returns how many were written (max entries) */
int bt_devices(bt_device* out, int max);
/* the last thing that happened, in plain words ("" when nothing); *bad (may be NULL) = it went wrong */
void bt_message(char* buf, size_t n, int* bad);

void bt_pair(const char* path);       /* pair, trust (it reconnects by itself from then on), connect */
void bt_connect(const char* path);    /* a paired one */
void bt_disconnect(const char* path); /* it lets go, stays paired */
void bt_forget(const char* path);     /* BlueZ's RemoveDevice */
/* forget, then pair fresh as soon as the search sees it (within a minute). It REMOVES the pairing: call it only for a device whose
   refused is set, and only after the person said yes to exactly that. Nothing in this module calls it by itself */
void bt_repair(const char* path);
/* Game Shelf's disconnectAddress: the connected device with this address; "a,b" = both (a Joy-Con pair) */
void bt_disconnect_address(const char* addresses);

/* stops the search, the thread and the bus connections (before the process ends; not needed for safety: BlueZ drops a search with
   its connection) */
void bt_shutdown(void);

/* ---- the parts without a bus (tests/bt_pair_test.c) ---- */
int bt_looks_like_controller(const char* name, const char* icon); /* BlueZ's icon input-gaming, or a controller's name */
const char* bt_kind_of(const char* name);                         /* "joycon-left"... "gamepad" */
const char* bt_kind_label(const char* kind);
void bt_friendly(const char* error_name, char* out, size_t n);    /* BlueZ's error names, said the way a person understands them */
/* a failed Connect, by BlueZ's error name and its text: 1 = the controller answered and said no (its key for this computer is gone:
   the one case Pair again is for), 2 = it did not answer at all (off or asleep: "Host is down", a page timeout), 0 = anything else.
   An unknown failure is never taken for a refusal */
int bt_connect_failure(const char* error_name, const char* detail);
/* "aa:bb:cc:dd:ee:ff", " AA-BB-..", or a BlueZ path ending in dev_AA_BB_CC_DD_EE_FF -> "AA:BB:CC:DD:EE:FF"; 0 (out "") if it is none */
int bt_address_norm(const char* in, char out[18]);
int bt_address_same(const char* a, const char* b); /* without regard to case */
/* a connected controller whose HID device (its address in HID_UNIQ, under sys_root, normally "/sys") has no driver */
int bt_without_driver(const char* sys_root, const char* address);

/* for the test program only: 1 = never turn the adapter on (bt_open on an adapter that is off then only reports it) */
extern int bt_never_power_on;
/* where this module's log lines go; NULL (the default) = the runtime's log when linked into it, else stderr */
void bt_set_log(void (*fn)(const char* line));

#endif
