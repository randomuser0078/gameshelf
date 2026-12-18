/* Bluetooth controllers from the pause menu: see bt_pair.h. A port of Game Shelf's src/bluetooth.cpp (Qt) to plain C on libdbus-1,
   loaded at run time. The BlueZ calls, their order, the waits (2 s a call, Pair 60 s, Connect 30 s, Disconnect 15 s) and the messages
   are the launcher's; where this file does something else, the comment at that place says what and why.

   One thread of this module's own (bt_thread) does all the talking: the functions of the header only leave it a note under S.lk. It
   wakes ten times a second while there is something to do (the page open, a pairing under way) and sleeps on the condition otherwise.
   Everything in W belongs to that thread alone; what the menu reads is the copy in S, made once per round (publish). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE /* pthread_cond_clockwait */
#endif
#include "bt_pair.h"

#include <stdio.h>
#include <string.h>

/* ============================================================ the parts without a bus (every platform) */

static char bt_lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }
/* s cut to fit, never in the middle of a UTF-8 character (the overlay draws these) */
__attribute__((unused)) static void bt_copy(char* out, size_t n, const char* s) {
  if(!n) return;
  size_t l = s ? strlen(s) : 0;
  if(l >= n) {
    l = n - 1;
    while(l && ((unsigned char)s[l] & 0xc0) == 0x80) l--;
  }
  if(l) memcpy(out, s, l);
  out[l] = 0;
}
/* needle (lower case, plain ASCII) somewhere in hay, without regard to hay's case */
static int bt_has(const char* hay, const char* needle) {
  size_t n = strlen(needle);
  for(; *hay; hay++) {
    size_t i = 0;
    while(i < n && hay[i] && bt_lower(hay[i]) == needle[i]) i++;
    if(i == n) return 1;
  }
  return 0;
}
static int bt_ends(const char* s, const char* tail) {
  size_t a = strlen(s), b = strlen(tail);
  return a >= b && !strcmp(s + a - b, tail);
}

/* the launcher's pattern, written out:  joy-?con | pro controller | 8bitdo | gamepad | game ?controller | wireless controller | xbox |
   dualsense | dualshock | nes controller | snes controller | n64 controller | genesis | gamecube   (any case) */
int bt_looks_like_controller(const char* name, const char* icon) {
  static const char* const names[] = {"joy-con",  "joycon",          "pro controller", "8bitdo",         "gamepad",
                                      "game controller", "gamecontroller", "wireless controller", "xbox", "dualsense",
                                      "dualshock", "nes controller",  "snes controller", "n64 controller", "genesis", "gamecube"};
  if(icon && !strcmp(icon, "input-gaming")) return 1;
  if(!name) return 0;
  for(size_t i = 0; i < sizeof names / sizeof *names; i++)
    if(bt_has(name, names[i])) return 1;
  return 0;
}

const char* bt_kind_of(const char* name) {
  if(!name) return "gamepad";
  if(bt_has(name, "joy-con (l)") || bt_has(name, "joycon (l)") || bt_has(name, "joy-con l")) return "joycon-left";
  if(bt_has(name, "joy-con (r)") || bt_has(name, "joycon (r)") || bt_has(name, "joy-con r")) return "joycon-right";
  if(bt_has(name, "joy-con") || bt_has(name, "joycon")) return "joycon-pair";
  if(bt_has(name, "pro controller")) return "pro";
  if(bt_has(name, "xbox")) return "xbox";
  if(bt_has(name, "dualsense") || bt_has(name, "dualshock") || bt_has(name, "wireless controller")) return "playstation";
  return "gamepad";
}

/* (the launcher draws the kind; the pause menu's rows have room for words, so the words are this file's own) */
const char* bt_kind_label(const char* kind) {
  if(!kind) return "Controller";
  if(!strcmp(kind, "joycon-left")) return "Joy-Con (L)";
  if(!strcmp(kind, "joycon-right")) return "Joy-Con (R)";
  if(!strcmp(kind, "joycon-pair")) return "Joy-Con";
  if(!strcmp(kind, "pro")) return "Pro Controller";
  if(!strcmp(kind, "xbox")) return "Xbox controller";
  if(!strcmp(kind, "playstation")) return "PlayStation controller";
  return "Controller";
}

void bt_friendly(const char* error, char* out, size_t n) {
  if(!error) error = "";
  if(bt_ends(error, "AuthenticationFailed") || bt_ends(error, "AuthenticationRejected"))
    snprintf(out, n, "The controller said no. Hold its sync button again and try once more.");
  else if(bt_ends(error, "AuthenticationTimeout") || bt_ends(error, "ConnectionAttemptFailed") || strstr(error, "Timeout") ||
          strstr(error, "NoReply"))
    snprintf(out, n, "The controller did not answer. Hold its sync button until the lights run, then try again.");
  else if(bt_ends(error, "AlreadyExists"))
    snprintf(out, n, "Already paired.");
  else if(bt_ends(error, "InProgress"))
    snprintf(out, n, "Already pairing, a moment.");
  else if(bt_ends(error, "NotReady"))
    snprintf(out, n, "Bluetooth is not ready yet.");
  else {
    const char* last = strrchr(error, '.');
    snprintf(out, n, "It did not work (%.80s).", last ? last + 1 : error);
  }
}

int bt_connect_failure(const char* error, const char* detail) {
  if(!error) error = "";
  if(!detail) detail = "";
  /* (bt_has: the needle in lower case, the text in any case) */
  if(bt_has(detail, "key-missing") || bt_has(detail, "connection-refused") || bt_has(detail, "connection refused") ||
     bt_ends(error, "AuthenticationFailed") || bt_ends(error, "AuthenticationRejected") || bt_ends(error, "AuthenticationCanceled"))
    return 1;
  if(bt_has(detail, "host is down") || bt_has(detail, "timeout") || bt_has(error, "timeout") || bt_has(error, "noreply") ||
     bt_ends(error, "ConnectionAttemptFailed"))
    return 2;
  return 0;
}

static int bt_hex(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
int bt_address_norm(const char* in, char out[18]) {
  out[0] = 0;
  if(!in) return 0;
  const char* s = in;
  for(const char* d = strstr(s, "dev_"); d; d = strstr(d + 4, "dev_")) s = d + 4; /* a BlueZ path: what follows its last dev_ */
  while(*s == ' ' || *s == '\t') s++;
  char a[18];
  for(int i = 0; i < 6; i++) {
    if(!bt_hex(s[0]) || !bt_hex(s[1])) return 0;
    a[i * 3] = (char)(s[0] >= 'a' ? s[0] - 32 : s[0]);
    a[i * 3 + 1] = (char)(s[1] >= 'a' ? s[1] - 32 : s[1]);
    s += 2;
    if(i < 5) {
      if(*s != ':' && *s != '_' && *s != '-') return 0;
      a[i * 3 + 2] = ':';
      s++;
    }
  }
  while(*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r') s++;
  if(*s) return 0;
  a[17] = 0;
  memcpy(out, a, 18);
  return 1;
}
int bt_address_same(const char* a, const char* b) {
  if(!a || !b) return 0;
  for(; *a && *b; a++, b++)
    if(bt_lower(*a) != bt_lower(*b)) return 0;
  return !*a && !*b;
}

int bt_never_power_on;

#ifdef __linux__
/* ============================================================ Linux: BlueZ over libdbus-1 */
#include <dirent.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <time.h>

/* ---- log: the runtime's logf_ when this is linked into it (rt.h is not included, so the test program builds without the runtime) */
extern void logf_(int lvl, const char* fmt, ...) __attribute__((weak));
static void (*g_logfn)(const char* line);
void bt_set_log(void (*fn)(const char* line)) { g_logfn = fn; }
__attribute__((format(printf, 1, 2))) static void bt_log(const char* fmt, ...) {
  char line[512];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(line, sizeof line, fmt, ap);
  va_end(ap);
  if(g_logfn)
    g_logfn(line);
  else if(logf_)
    logf_(1, "%s", line);
  else
    fputs(line, stderr);
}

int bt_without_driver(const char* sys_root, const char* address) {
  char dir[512], want[40] = "HID_UNIQ=";
  if(!sys_root || !address || !address[0]) return 0;
  size_t w = strlen(want);
  for(const char* a = address; *a && w + 1 < sizeof want; a++) want[w++] = bt_lower(*a);
  want[w] = 0;
  snprintf(dir, sizeof dir, "%s/bus/hid/devices", sys_root);
  DIR* d = opendir(dir);
  if(!d) return 0;
  int seen = 0;
  for(struct dirent* e; (e = readdir(d));) {
    if(e->d_name[0] == '.') continue;
    char p[1024], text[4096];
    snprintf(p, sizeof p, "%s/%s/uevent", dir, e->d_name);
    FILE* f = fopen(p, "r");
    if(!f) continue;
    size_t n = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    text[n] = 0;
    int mine = 0, driver = 0;
    for(char* l = text; l && *l;) {
      char* nl = strchr(l, '\n');
      if(nl) *nl = 0;
      if(!strcmp(l, want)) mine = 1;
      if(!strncmp(l, "DRIVER=", 7)) driver = 1;
      l = nl ? nl + 1 : NULL;
    }
    if(!mine) continue;
    if(driver) { /* one with a driver: it works (an old one left without a driver doesn't matter) */
      closedir(d);
      return 0;
    }
    seen = 1;
  }
  closedir(d);
  return seen; /* 0 when there is no HID device for it (yet: it appears a moment after connecting) */
}

/* ---- libdbus-1, the few things used, declared here so no machine needs its headers to build this. These are libdbus's public,
   frozen types (dbus 1.x: dbus-errors.h, dbus-message.h); the iterator is only ever given as room, so it is declared larger than
   the real one (72 bytes on 64 bit) */
typedef struct DBusConnection DBusConnection;
typedef struct DBusMessage DBusMessage;
typedef struct DBusPendingCall DBusPendingCall;
typedef unsigned int dbus_bool_t;
typedef struct {
  const char* name;
  const char* message;
  unsigned int dummy1 : 1, dummy2 : 1, dummy3 : 1, dummy4 : 1, dummy5 : 1;
  void* padding1;
} DBusError;
typedef union {
  void* align_p;
  long long align_l;
  char room[160];
} DBusMessageIter;
typedef int (*DBusFilter)(DBusConnection*, DBusMessage*, void*); /* 0 = handled, 1 = not for me */

static struct {
  dbus_bool_t (*threads_init_default)(void);
  void (*error_init)(DBusError*);
  void (*error_free)(DBusError*);
  DBusConnection* (*bus_get_private)(int, DBusError*);
  void (*set_exit_on_disconnect)(DBusConnection*, dbus_bool_t);
  void (*close)(DBusConnection*);
  void (*unref)(DBusConnection*);
  dbus_bool_t (*is_connected)(DBusConnection*);
  DBusMessage* (*send_block)(DBusConnection*, DBusMessage*, int, DBusError*);
  dbus_bool_t (*send_reply)(DBusConnection*, DBusMessage*, DBusPendingCall**, int);
  dbus_bool_t (*send)(DBusConnection*, DBusMessage*, unsigned int*);
  dbus_bool_t (*read_write)(DBusConnection*, int);
  int (*dispatch)(DBusConnection*); /* 0 = more waits, 1 = all done, 2 = no memory */
  dbus_bool_t (*add_filter)(DBusConnection*, DBusFilter, void*, void (*)(void*));
  DBusMessage* (*new_call)(const char*, const char*, const char*, const char*);
  DBusMessage* (*new_return)(DBusMessage*);
  void (*msg_unref)(DBusMessage*);
  int (*msg_type)(DBusMessage*); /* 1 call, 2 return, 3 error, 4 signal */
  const char* (*msg_error_name)(DBusMessage*);
  const char* (*msg_path)(DBusMessage*);
  const char* (*msg_interface)(DBusMessage*);
  const char* (*msg_member)(DBusMessage*);
  dbus_bool_t (*msg_no_reply)(DBusMessage*);
  dbus_bool_t (*iter_init)(DBusMessage*, DBusMessageIter*);
  void (*iter_init_append)(DBusMessage*, DBusMessageIter*);
  int (*iter_type)(DBusMessageIter*);
  void (*iter_recurse)(DBusMessageIter*, DBusMessageIter*);
  dbus_bool_t (*iter_next)(DBusMessageIter*);
  void (*iter_get)(DBusMessageIter*, void*);
  dbus_bool_t (*iter_append)(DBusMessageIter*, int, const void*);
  dbus_bool_t (*iter_open)(DBusMessageIter*, int, const char*, DBusMessageIter*);
  dbus_bool_t (*iter_close)(DBusMessageIter*, DBusMessageIter*);
  dbus_bool_t (*pending_completed)(DBusPendingCall*);
  DBusMessage* (*pending_steal)(DBusPendingCall*);
  void (*pending_cancel)(DBusPendingCall*);
  void (*pending_unref)(DBusPendingCall*);
  void (*msg_auto_start)(DBusMessage*, dbus_bool_t);
} db;
static int g_db; /* 0 not tried, 1 loaded, -1 not there */

static int db_load(void) {
  if(g_db) return g_db > 0;
  g_db = -1;
  void* h = dlopen("libdbus-1.so.3", RTLD_NOW | RTLD_LOCAL);
  if(!h) {
    bt_log("bluetooth: libdbus-1 not found, no Bluetooth page (controllers on a cable work without it)\n");
    return 0;
  }
  void** f[] = {(void**)&db.threads_init_default,
                (void**)&db.error_init,
                (void**)&db.error_free,
                (void**)&db.bus_get_private,
                (void**)&db.set_exit_on_disconnect,
                (void**)&db.close,
                (void**)&db.unref,
                (void**)&db.is_connected,
                (void**)&db.send_block,
                (void**)&db.send_reply,
                (void**)&db.send,
                (void**)&db.read_write,
                (void**)&db.dispatch,
                (void**)&db.add_filter,
                (void**)&db.new_call,
                (void**)&db.new_return,
                (void**)&db.msg_unref,
                (void**)&db.msg_type,
                (void**)&db.msg_error_name,
                (void**)&db.msg_path,
                (void**)&db.msg_interface,
                (void**)&db.msg_member,
                (void**)&db.msg_no_reply,
                (void**)&db.iter_init,
                (void**)&db.iter_init_append,
                (void**)&db.iter_type,
                (void**)&db.iter_recurse,
                (void**)&db.iter_next,
                (void**)&db.iter_get,
                (void**)&db.iter_append,
                (void**)&db.iter_open,
                (void**)&db.iter_close,
                (void**)&db.pending_completed,
                (void**)&db.pending_steal,
                (void**)&db.pending_cancel,
                (void**)&db.pending_unref,
                (void**)&db.msg_auto_start};
  const char* n[] = {"dbus_threads_init_default",
                     "dbus_error_init",
                     "dbus_error_free",
                     "dbus_bus_get_private",
                     "dbus_connection_set_exit_on_disconnect",
                     "dbus_connection_close",
                     "dbus_connection_unref",
                     "dbus_connection_get_is_connected",
                     "dbus_connection_send_with_reply_and_block",
                     "dbus_connection_send_with_reply",
                     "dbus_connection_send",
                     "dbus_connection_read_write",
                     "dbus_connection_dispatch",
                     "dbus_connection_add_filter",
                     "dbus_message_new_method_call",
                     "dbus_message_new_method_return",
                     "dbus_message_unref",
                     "dbus_message_get_type",
                     "dbus_message_get_error_name",
                     "dbus_message_get_path",
                     "dbus_message_get_interface",
                     "dbus_message_get_member",
                     "dbus_message_get_no_reply",
                     "dbus_message_iter_init",
                     "dbus_message_iter_init_append",
                     "dbus_message_iter_get_arg_type",
                     "dbus_message_iter_recurse",
                     "dbus_message_iter_next",
                     "dbus_message_iter_get_basic",
                     "dbus_message_iter_append_basic",
                     "dbus_message_iter_open_container",
                     "dbus_message_iter_close_container",
                     "dbus_pending_call_get_completed",
                     "dbus_pending_call_steal_reply",
                     "dbus_pending_call_cancel",
                     "dbus_pending_call_unref",
                     "dbus_message_set_auto_start"};
  _Static_assert(sizeof f / sizeof *f == sizeof n / sizeof *n, "one name per function");
  for(size_t i = 0; i < sizeof f / sizeof *f; i++) {
    *f[i] = dlsym(h, n[i]);
    if(!*f[i]) {
      bt_log("bluetooth: libdbus-1 has no %s, no Bluetooth page\n", n[i]);
      memset(&db, 0, sizeof db);
      return 0;
    }
  }
  /* SDL and others in this process use libdbus too, on threads of their own: its shared tables need their locks */
  db.threads_init_default();
  g_db = 1;
  return 1;
}

/* ---- names */
#define BLUEZ "org.bluez"
#define IF_ADAPTER "org.bluez.Adapter1"
#define IF_DEVICE "org.bluez.Device1"
#define IF_PROPS "org.freedesktop.DBus.Properties"
#define AGENT_PATH "/io/gameshelf/pairing_agent"
#define ERR_NOREPLY "org.freedesktop.DBus.Error.NoReply"
#define ERR_GONE "org.freedesktop.DBus.Error.Disconnected"
/* a stuck bluetoothd (adapter resets) holds this module's thread for 2 s a call at most, never D-Bus's default 25 s */
#define WAIT_MS 2000

enum { C_PROBE = 1, C_OPEN, C_CLOSE, C_PAIR, C_CONNECT, C_DISCONNECT, C_FORGET, C_REPAIR, C_DISC_ADDR };
enum { OP_PAIR = 1, OP_CONNECT, OP_DISCONNECT };

/* ---- what the menu's threads and this module's thread share, under lk */
static struct {
  pthread_mutex_t lk;
  pthread_cond_t cv;
  pthread_t th;
  int started, quit;
  struct {
    int what;
    char arg[BT_PATH_LEN];
  } q[16];
  int qn;
  int64_t last_poll, last_probe;
  int probe_asked;
  /* the copy the menu reads */
  bt_state_t st;
  bt_device dev[BT_MAX_DEVICES];
  int ndev;
  char msg[BT_MSG_LEN];
  int bad;
  unsigned gen, gen_seen;
} S = {.lk = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER};

/* ---- this module's thread alone */
typedef struct {
  int kind; /* 0 = free */
  DBusPendingCall* pc;
  int64_t deadline;
  char err[96]; /* could not even be sent: fails with this on the next round */
  char path[BT_PATH_LEN], name[BT_NAME_LEN];
  int fresh, seen;
} bt_op;
typedef struct {
  int on;
  int64_t at;
  char path[BT_PATH_LEN], name[BT_NAME_LEN];
  int fresh, seen;
} bt_later;
static struct {
  DBusConnection* bus;    /* everything but the search */
  DBusConnection* search; /* the search's own connection, NULL when not searching (search_begin / search_end) */
  int64_t bus_used;
  char adapter[BT_PATH_LEN]; /* /org/bluez/hci0 */
  int powered, searching, want, agent, probed;
  bt_device dev[BT_MAX_DEVICES];
  int ndev;
  char msg[BT_MSG_LEN];
  int bad;
  char busy[BT_PATH_LEN]; /* the device being paired / connected */
  /* repair: the address forgotten to be paired again, its name, until when the search waits for it, and the last address paired again
     by itself with when (once per two minutes each: a fresh pairing that fails again does not go round in circles) */
  char repair_addr[18], repair_name[BT_NAME_LEN];
  int64_t repair_until;
  /* controllers that refused a connect while the page was open (bt_device.refused); cleared when the page closes */
  char refused[8][18];
  char detail[160]; /* the text of the last failed call's error reply ("br-connection-page-timeout", "Host is down"...), "" = none */
  int64_t next_refresh;
  int64_t search_retry_at; /* a search whose start was refused: not before this */
  int64_t search_doubt_at; /* a search whose start got no answer in time: looked at again then (0 = no doubt) */
  bt_op ops[8];
  bt_later later[4];
} W;

static int64_t now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

__attribute__((format(printf, 2, 3))) static void say(int bad, const char* fmt, ...) {
  char t[BT_MSG_LEN * 2];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(t, sizeof t, fmt, ap);
  va_end(ap);
  if(strcmp(W.msg, t)) bt_log("bluetooth: %s%s\n", bad ? "(failed) " : "", t); /* what the page says, for the log */
  bt_copy(W.msg, sizeof W.msg, t);
  W.bad = bad;
}

static int refused_at(const char* address) {
  for(int i = 0; i < 8; i++)
    if(W.refused[i][0] && bt_address_same(W.refused[i], address)) return i;
  return -1;
}
static void refused_set(const char* address, int on) {
  int at = refused_at(address);
  if(!address[0] || (at >= 0) == (on != 0)) return;
  if(!on) {
    W.refused[at][0] = 0;
    return;
  }
  for(int i = 0; i < 8; i++)
    if(!W.refused[i][0]) {
      bt_copy(W.refused[i], sizeof W.refused[i], address);
      return;
    }
}

/* a path this module will put into a D-Bus message: libdbus complains loudly (and, with DBUS_FATAL_WARNINGS, ends the process) about one
   that is not an object path, and nothing outside BlueZ's own tree is ever meant */
static int path_ok(const char* p) {
  if(!p || strncmp(p, "/org/bluez/", 11) || strlen(p) >= BT_PATH_LEN) return 0;
  for(const char* s = p; *s; s++) {
    int word = (*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == '_';
    if(!word && !(*s == '/' && s[1] && s[1] != '/')) return 0;
  }
  return 1;
}

/* ---- the pairing agent (org.bluez.Agent1), registered only while a pairing runs and never as the default agent: BlueZ asks it only
   about the pairing started here, and it says yes (controllers have no screen or keys for a code) */
static int agent_filter(DBusConnection* c, DBusMessage* m, void* user) {
  (void)user;
  if(db.msg_type(m) != 1) return 1;
  const char *p = db.msg_path(m), *i = db.msg_interface(m), *mem = db.msg_member(m);
  if(!p || !i || !mem || strcmp(p, AGENT_PATH) || strcmp(i, "org.bluez.Agent1")) return 1;
  static const char* const known[] = {"Release",        "RequestPinCode",      "RequestPasskey",       "DisplayPasskey", "DisplayPinCode",
                                      "RequestConfirmation", "RequestAuthorization", "AuthorizeService", "Cancel"};
  int k = -1;
  for(int j = 0; j < (int)(sizeof known / sizeof *known); j++)
    if(!strcmp(mem, known[j])) k = j;
  if(k < 0) return 1; /* (libdbus answers "no such method" by itself) */
  DBusMessage* r = db.new_return(m);
  if(!r) return 2;
  DBusMessageIter it;
  if(k == 1) {
    const char* pin = "0000";
    db.iter_init_append(r, &it);
    db.iter_append(&it, 's', &pin);
  } else if(k == 2) {
    uint32_t key = 0;
    db.iter_init_append(r, &it);
    db.iter_append(&it, 'u', &key);
  }
  if(!db.msg_no_reply(m)) db.send(c, r, NULL);
  db.msg_unref(r);
  return 0;
}

static DBusConnection* bus_new(void) {
  if(!db_load()) return NULL;
  DBusError e;
  db.error_init(&e);
  /* a connection of this module's own (private): the process-wide shared one may belong to SDL's thread, and closing a private one
     is what makes BlueZ drop a search */
  DBusConnection* c = db.bus_get_private(1 /* the system bus */, &e);
  if(!c) {
    static int said;
    if(!said++) bt_log("bluetooth: no system bus (%s)\n", e.message ? e.message : "?");
    db.error_free(&e);
    return NULL;
  }
  db.set_exit_on_disconnect(c, 0); /* (libdbus would end the whole game when the bus goes away) */
  return c;
}
static void bus_free(DBusConnection* c) {
  if(!c) return;
  db.close(c);
  db.unref(c);
}
static int bus_up(void) {
  if(W.bus && !db.is_connected(W.bus)) {
    for(int i = 0; i < 64 && db.dispatch(W.bus) == 0; i++) {} /* calls under way end with an error now, not at their time limit */
    bus_free(W.bus);
    W.bus = NULL;
    W.agent = 0;
  }
  if(!W.bus) {
    W.bus = bus_new();
    if(W.bus) db.add_filter(W.bus, agent_filter, NULL, NULL);
  }
  W.bus_used = now_ms();
  return W.bus != NULL;
}

/* what waits on the main connection is handed out: answers to calls under way, BlueZ's questions to the agent */
static void pump(void) {
  if(!W.bus) return;
  db.read_write(W.bus, 0);
  for(int i = 0; i < 64 && db.dispatch(W.bus) == 0; i++) {}
}

static DBusMessage* mcall(const char* path, const char* iface, const char* member) {
  if(!db_load()) return NULL;
  DBusMessage* m = db.new_call(BLUEZ, path, iface, member);
  /* a Bluetooth service stopped by hand stays stopped: asking must not start it (and with it, through AutoEnable, the adapter) */
  if(m) db.msg_auto_start(m, 0);
  return m;
}
/* sends m (and lets go of it) and waits for the answer, ms at most. NULL with err filled when it failed */
static DBusMessage* ask(DBusConnection* c, DBusMessage* m, int ms, char* err, size_t en) {
  char dummy[4];
  if(!err) err = dummy, en = sizeof dummy;
  err[0] = 0;
  if(!c || !m) {
    if(m) db.msg_unref(m);
    snprintf(err, en, "%s", ERR_GONE);
    return NULL;
  }
  DBusError e;
  db.error_init(&e);
  DBusMessage* r = db.send_block(c, m, ms, &e);
  db.msg_unref(m);
  if(!r) {
    snprintf(err, en, "%s", e.name ? e.name : "org.freedesktop.DBus.Error.Failed");
    db.error_free(&e);
  }
  return r;
}
static void put_str(DBusMessageIter* it, const char* s) { db.iter_append(it, 's', &s); }
static void put_variant_bool(DBusMessageIter* it, int v) {
  DBusMessageIter var;
  dbus_bool_t b = v ? 1 : 0;
  db.iter_open(it, 'v', "b", &var);
  db.iter_append(&var, 'b', &b);
  db.iter_close(it, &var);
}

/* one property of a device, asked now. type 's': out is a char buffer of n; 'b': out is an int */
static int prop_get(const char* path, const char* name, int type, void* out, size_t n) {
  if(type == 's')
    ((char*)out)[0] = 0;
  else
    *(int*)out = 0;
  if(!bus_up() || !path_ok(path)) return 0;
  DBusMessage* m = mcall(path, IF_PROPS, "Get");
  if(!m) return 0;
  DBusMessageIter it, var;
  db.iter_init_append(m, &it);
  put_str(&it, IF_DEVICE);
  put_str(&it, name);
  DBusMessage* r = ask(W.bus, m, WAIT_MS, NULL, 0);
  if(!r) return 0;
  int ok = 0;
  if(db.iter_init(r, &it) && db.iter_type(&it) == 'v') {
    db.iter_recurse(&it, &var);
    if(db.iter_type(&var) == type) {
      if(type == 's') {
        const char* s = NULL;
        db.iter_get(&var, &s);
        bt_copy(out, n, s);
      } else {
        dbus_bool_t b = 0;
        db.iter_get(&var, &b);
        *(int*)out = b != 0;
      }
      ok = 1;
    }
  }
  db.msg_unref(r);
  return ok;
}
/* a property set without waiting for the answer (the launcher's setProp) */
static void prop_set_bool(const char* path, const char* iface, const char* name, int v) {
  if(!bus_up() || !path_ok(path)) return;
  DBusMessage* m = mcall(path, IF_PROPS, "Set");
  if(!m) return;
  DBusMessageIter it;
  db.iter_init_append(m, &it);
  put_str(&it, iface);
  put_str(&it, name);
  put_variant_bool(&it, v);
  db.send(W.bus, m, NULL);
  db.msg_unref(m);
  pump(); /* (written out now; the answer is dropped when it comes) */
}

/* ---- BlueZ's objects: GetManagedObjects' answer, a{oa{sa{sv}}}, walked once */
typedef struct {
  char path[BT_PATH_LEN], name[BT_NAME_LEN], alias[BT_NAME_LEN], icon[32], address[18];
  int paired, connected, trusted, has_rssi, rssi;
} raw_dev;
typedef struct {
  char adapter[BT_PATH_LEN];
  int powered, discovering;
  void (*device)(const raw_dev*, void*);
  void* user;
} walk_t;

static void walk(DBusMessage* r, walk_t* w) {
  DBusMessageIter top, objs, oe, ifs, ie, props, pe, var;
  if(!db.iter_init(r, &top) || db.iter_type(&top) != 'a') return;
  for(db.iter_recurse(&top, &objs); db.iter_type(&objs) == 'e'; db.iter_next(&objs)) {
    const char* path = NULL;
    db.iter_recurse(&objs, &oe);
    if(db.iter_type(&oe) != 'o') continue;
    db.iter_get(&oe, &path);
    if(!db.iter_next(&oe) || db.iter_type(&oe) != 'a' || !path || strlen(path) >= BT_PATH_LEN) continue;
    for(db.iter_recurse(&oe, &ifs); db.iter_type(&ifs) == 'e'; db.iter_next(&ifs)) {
      const char* iface = NULL;
      db.iter_recurse(&ifs, &ie);
      if(db.iter_type(&ie) != 's') continue;
      db.iter_get(&ie, &iface);
      int is_adapter = !strcmp(iface, IF_ADAPTER), is_device = !strcmp(iface, IF_DEVICE);
      if((!is_adapter && !is_device) || !db.iter_next(&ie) || db.iter_type(&ie) != 'a') continue;
      raw_dev d;
      int powered = 0, discovering = 0;
      memset(&d, 0, sizeof d);
      bt_copy(d.path, sizeof d.path, path);
      for(db.iter_recurse(&ie, &props); db.iter_type(&props) == 'e'; db.iter_next(&props)) {
        const char *key = NULL, *s = NULL;
        dbus_bool_t b = 0;
        int16_t i16 = 0;
        db.iter_recurse(&props, &pe);
        if(db.iter_type(&pe) != 's') continue;
        db.iter_get(&pe, &key);
        if(!db.iter_next(&pe) || db.iter_type(&pe) != 'v') continue;
        db.iter_recurse(&pe, &var);
        int t = db.iter_type(&var);
        if(t == 's')
          db.iter_get(&var, &s);
        else if(t == 'b')
          db.iter_get(&var, &b);
        else if(t == 'n')
          db.iter_get(&var, &i16);
        else
          continue;
        if(is_adapter) {
          if(t == 'b' && !strcmp(key, "Powered")) powered = b != 0;
          if(t == 'b' && !strcmp(key, "Discovering")) discovering = b != 0;
          continue;
        }
        if(t == 's' && !strcmp(key, "Name")) bt_copy(d.name, sizeof d.name, s);
        if(t == 's' && !strcmp(key, "Alias")) bt_copy(d.alias, sizeof d.alias, s);
        if(t == 's' && !strcmp(key, "Icon")) bt_copy(d.icon, sizeof d.icon, s);
        if(t == 's' && !strcmp(key, "Address")) bt_copy(d.address, sizeof d.address, s);
        if(t == 'b' && !strcmp(key, "Paired")) d.paired = b != 0;
        if(t == 'b' && !strcmp(key, "Connected")) d.connected = b != 0;
        if(t == 'b' && !strcmp(key, "Trusted")) d.trusted = b != 0;
        if(t == 'n' && !strcmp(key, "RSSI")) d.has_rssi = 1, d.rssi = i16;
      }
      /* the first adapter by path, as the launcher's sorted map gives it */
      if(is_adapter && (!w->adapter[0] || strcmp(path, w->adapter) < 0)) {
        bt_copy(w->adapter, sizeof w->adapter, path);
        w->powered = powered;
        w->discovering = discovering;
      }
      if(is_device && w->device) w->device(&d, w->user);
    }
  }
}
static DBusMessage* managed_objects(void) {
  if(!bus_up()) return NULL;
  return ask(W.bus, mcall("/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects"), WAIT_MS, NULL, 0);
}

/* ---- the search. It lives on a D-Bus connection of its own, started once and closed when it ends (the launcher, 2026-12-10, a pairing
   test + btmon): a second filter + start while BlueZ 5.88 was already searching left a search nobody owned, past StopDiscovery, that
   only a bluetoothd restart cleared. Started once, stop ends it within a second; closing the connection makes BlueZ drop anything of
   ours that is left regardless */
static void search_begin(void) {
  if(!W.adapter[0] || W.search) return; /* once per search */
  if(now_ms() < W.search_retry_at) return;
  W.search = bus_new();
  if(!W.search) return;
  char err[96];
  DBusMessage* m = mcall(W.adapter, IF_ADAPTER, "SetDiscoveryFilter");
  if(m) {
    /* {DuplicateData: false, Transport: "auto"} */
    DBusMessageIter it, arr, ent, var;
    const char *k1 = "DuplicateData", *k2 = "Transport", *transport = "auto";
    db.iter_init_append(m, &it);
    db.iter_open(&it, 'a', "{sv}", &arr);
    db.iter_open(&arr, 'e', NULL, &ent);
    db.iter_append(&ent, 's', &k1);
    put_variant_bool(&ent, 0);
    db.iter_close(&arr, &ent);
    db.iter_open(&arr, 'e', NULL, &ent);
    db.iter_append(&ent, 's', &k2);
    db.iter_open(&ent, 'v', "s", &var);
    db.iter_append(&var, 's', &transport);
    db.iter_close(&ent, &var);
    db.iter_close(&arr, &ent);
    db.iter_close(&it, &arr);
    DBusMessage* r = ask(W.search, m, WAIT_MS, err, sizeof err);
    if(r)
      db.msg_unref(r);
    else
      bt_log("bluetooth: search filter: %s\n", err);
  }
  /* (after the filter, on the same connection: that keeps the order. The launcher sends both without waiting for the answers; here each
     answer is waited for, 2 s at most, so a refusal reaches the log. The start is sent whatever the filter's answer was, as there) */
  DBusMessage* r = ask(W.search, mcall(W.adapter, IF_ADAPTER, "StartDiscovery"), WAIT_MS, err, sizeof err);
  if(r)
    db.msg_unref(r);
  else {
    /* refused (the adapter still powering up: NotReady) or no answer. The connection is closed, which makes BlueZ drop whatever of
       it half-started, and the next refresh tries again on a new one: never a second start on a connection that has a search */
    bt_log("bluetooth: search start: %s\n", err);
    if(bt_ends(err, "NoReply")) {
      /* no answer within 2 s is not a no: BlueZ answers a start only once the adapter has taken it, which can take longer with
         controllers connected (seen 2026-12-14: no answer, and the search ran). Closing the connection here would end that very
         search, every time. The connection is kept and the adapter's own word (Discovering) decides 5 s from now: refresh */
      W.search_doubt_at = now_ms() + 5000;
      return;
    }
    bus_free(W.search);
    W.search = NULL;
    W.search_retry_at = now_ms() + 3000;
  }
}
static void search_end(void) {
  W.search_doubt_at = 0;
  if(!W.search) return;
  if(W.adapter[0]) {
    char err[96];
    DBusMessage* r = ask(W.search, mcall(W.adapter, IF_ADAPTER, "StopDiscovery"), WAIT_MS, err, sizeof err);
    if(r)
      db.msg_unref(r);
    else
      bt_log("bluetooth: stop search: %s\n", err);
  }
  bus_free(W.search); /* (BlueZ drops whatever of ours is left with the connection) */
  W.search = NULL;
}

static void agent_up(int on) {
  if(on == W.agent) return;
  const char *path = AGENT_PATH, *cap = "NoInputNoOutput";
  if(!bus_up()) {
    W.agent = 0;
    return;
  }
  DBusMessage* m = mcall("/org/bluez", "org.bluez.AgentManager1", on ? "RegisterAgent" : "UnregisterAgent");
  if(!m) return;
  DBusMessageIter it;
  db.iter_init_append(m, &it);
  db.iter_append(&it, 'o', &path);
  if(on) db.iter_append(&it, 's', &cap);
  char err[96];
  DBusMessage* r = ask(W.bus, m, WAIT_MS, err, sizeof err);
  if(r)
    db.msg_unref(r);
  else if(on)
    bt_log("bluetooth: pairing agent: %s\n", err);
  W.agent = on && r != NULL;
}

/* ---- the list */
static void refresh(void);
static void do_pair(const char* path);
static void page_open(void);

typedef struct {
  bt_device dev[BT_MAX_DEVICES];
  int n;
} list_t;
static void list_add(const raw_dev* d, void* user) {
  list_t* l = user;
  const char* name = d->alias[0] ? d->alias : d->name;
  char both[BT_NAME_LEN * 2 + 2];
  snprintf(both, sizeof both, "%s %s", d->name, name);
  if(!bt_looks_like_controller(both, d->icon)) return;
  /* a controller nearby that is not paired only counts while it answers (RSSI): an old sighting is no use */
  if(!d->paired && !d->has_rssi && strcmp(d->path, W.busy)) return;
  if(l->n >= BT_MAX_DEVICES) return;
  int at = l->n++; /* kept in path order, the order of the launcher's map */
  for(; at > 0 && strcmp(l->dev[at - 1].path, d->path) > 0; at--) l->dev[at] = l->dev[at - 1];
  bt_device* o = &l->dev[at];
  memset(o, 0, sizeof *o);
  bt_copy(o->path, sizeof o->path, d->path);
  bt_copy(o->name, sizeof o->name, name[0] ? name : d->address);
  bt_copy(o->address, sizeof o->address, d->address);
  bt_copy(o->kind, sizeof o->kind, bt_kind_of(name));
  bt_copy(o->kind_label, sizeof o->kind_label, bt_kind_label(o->kind));
  o->paired = d->paired;
  o->connected = d->connected;
  o->trusted = d->trusted;
  o->no_driver = d->connected && bt_without_driver("/sys", d->address);
  o->busy = !strcmp(d->path, W.busy);
  o->seen = d->has_rssi;
  o->rssi = d->has_rssi ? d->rssi : -999;
  o->wants_pair = d->paired && !d->connected && d->has_rssi;
  if(d->connected || !d->paired) refused_set(d->address, 0);
  o->refused = refused_at(d->address) >= 0;
}
/* connected first, then paired, then by name */
static int dev_before(const bt_device* x, const bt_device* y) {
  if(x->connected != y->connected) return x->connected;
  if(x->paired != y->paired) return x->paired;
  return strcmp(x->name, y->name) < 0;
}

static int seen_now(const char* path) { /* the search sees it at this moment: it is on and in pairing mode */
  for(int i = 0; i < W.ndev; i++)
    if(!strcmp(W.dev[i].path, path)) return W.dev[i].seen;
  return 0;
}

static void refresh(void) {
  static list_t l; /* (this thread only; nothing below the copy into W reads it, so a refresh inside a refresh is fine) */
  walk_t w;
  memset(&w, 0, sizeof w);
  l.n = 0;
  w.device = list_add;
  w.user = &l;
  DBusMessage* r = managed_objects();
  if(r) {
    walk(r, &w);
    db.msg_unref(r);
  }
  for(int i = 1; i < l.n; i++) { /* an insertion sort: the order stays put while nothing changes */
    bt_device t = l.dev[i];
    int j = i;
    for(; j > 0 && dev_before(&t, &l.dev[j - 1]); j--) l.dev[j] = l.dev[j - 1];
    l.dev[j] = t;
  }
  int was = W.adapter[0] != 0;
  memcpy(W.adapter, w.adapter, sizeof W.adapter);
  W.powered = w.powered;
  W.searching = w.discovering;
  memcpy(W.dev, l.dev, sizeof W.dev[0] * (size_t)l.n);
  W.ndev = l.n;
  W.probed = 1;
  W.next_refresh = now_ms() + 1000;
  /* Bluetooth turned off (or the adapter gone) under our search: drop it, so it starts fresh when the adapter is back */
  if(W.search && (!W.powered || !W.adapter[0])) search_end();
  /* a start that got no answer: by now the adapter says whether it searches. If not, that connection is dropped and a new start
     follows below */
  if(W.search && W.search_doubt_at && now_ms() >= W.search_doubt_at) {
    W.search_doubt_at = 0;
    if(!W.searching) {
      bt_log("bluetooth: the search did not start, trying again\n");
      search_end();
    }
  }
  /* keep searching while the page is open (once per search: see search_begin); also while a forgotten controller is awaited */
  if((W.want || W.repair_addr[0]) && W.powered && !W.searching && !W.busy[0]) search_begin();
  /* repair: the forgotten controller is back in the search, as a new one: pair it */
  if(W.repair_addr[0] && !W.busy[0]) {
    char found[BT_PATH_LEN] = "";
    for(int i = 0; i < W.ndev; i++)
      if(!W.dev[i].paired && W.dev[i].seen && bt_address_same(W.dev[i].address, W.repair_addr))
        bt_copy(found, sizeof found, W.dev[i].path);
    if(found[0]) {
      W.repair_addr[0] = 0;
      do_pair(found);
    } else if(now_ms() > W.repair_until) {
      W.repair_addr[0] = 0;
      if(!W.want) search_end();
      say(1, "%s did not show up. Hold its sync button until the lights run, then press Pair.", W.repair_name);
    }
  }
  if(!was && W.adapter[0] && W.want) page_open();
}

static void page_open(void) {
  W.want = 1;
  refresh();
  if(!W.adapter[0]) {
    say(1, "No Bluetooth on this computer. A controller with a cable works without it.");
    return;
  }
  if(!W.powered) {
    if(bt_never_power_on) { /* (the test program: look, don't touch) */
      say(1, "Bluetooth is off.");
      return;
    }
    prop_set_bool(W.adapter, IF_ADAPTER, "Powered", 1); /* the page exists to pair: turning it on is what's asked */
    say(0, "Turning Bluetooth on\xe2\x80\xa6");
    return; /* the refresh starts the search once the adapter reads as on (a start sent now is refused: not ready) */
  } else if(!W.msg[0] || !W.bad) {
    say(0, "Looking for controllers\xe2\x80\xa6");
  }
  if(!W.busy[0]) search_begin(); /* (a pairing under way goes better with the search stopped: the refresh starts it afterwards) */
}
static void page_close(void) {
  W.want = 0;
  W.repair_addr[0] = 0; /* (a controller awaited to pair again: the page closed, nothing waits any more) */
  memset(W.refused, 0, sizeof W.refused);
  search_end();
  W.msg[0] = 0;
  W.bad = 0;
}

/* ---- calls that take long (Pair, Connect, Disconnect): sent, then looked at every round. libdbus only runs a call's own time limit
   inside a main loop, and there is none here, so the limit is kept here (deadline) */
static void op_start(int kind, const char* path, const char* name, const char* member, int ms, int fresh, int seen) {
  bt_op* o = NULL;
  for(int i = 0; i < 8 && !o; i++)
    if(!W.ops[i].kind) o = &W.ops[i];
  if(!o) {
    bt_log("bluetooth: too many calls under way, %s dropped\n", member);
    if(kind != OP_DISCONNECT) W.busy[0] = 0;
    if(kind == OP_PAIR) agent_up(0);
    say(1, "Too much going on at once. Try again in a moment.");
    return;
  }
  memset(o, 0, sizeof *o);
  o->kind = kind;
  bt_copy(o->path, sizeof o->path, path);
  bt_copy(o->name, sizeof o->name, name);
  o->fresh = fresh;
  o->seen = seen;
  o->deadline = now_ms() + ms;
  DBusMessage* m = bus_up() && path_ok(path) ? mcall(path, IF_DEVICE, member) : NULL;
  if(!m || !db.send_reply(W.bus, m, &o->pc, ms) || !o->pc) {
    o->pc = NULL;
    snprintf(o->err, sizeof o->err, "%s", ERR_GONE);
  }
  if(m) db.msg_unref(m);
  pump(); /* (written out now) */
}

/* the connect was refused, or dropped at once, while the controller answers the search: its own pairing with this computer is most
   likely gone (a Joy-Con used on a Switch since keeps one host). The launcher pairs again by itself here; in a game nothing is
   forgotten without the person's yes (2026-12-14), so this only marks it and says what can be done */
static void refused_note(const char* path, const char* name) {
  char address[18] = "";
  prop_get(path, "Address", 's', address, sizeof address);
  refused_set(address, 1);
  say(1, "%s did not accept this computer. If it was used on a Switch since, choose it again to pair it fresh.", name);
}

static void connect_after_pair(const char* path_, const char* name_, int fresh) {
  char path[BT_PATH_LEN], name[BT_NAME_LEN];
  bt_copy(path, sizeof path, path_);
  bt_copy(name, sizeof name, name_);
  bt_copy(W.busy, sizeof W.busy, path);
  say(0, "Connecting %s\xe2\x80\xa6", name);
  /* an OLD pairing, and in pairing mode right now: a refused connect means its own pairing with this computer is gone */
  int seen = !fresh && seen_now(path);
  op_start(OP_CONNECT, path, name, "Connect", 30000, fresh, seen);
  refresh();
}

static void op_done(const bt_op* o, const char* err) {
  char t[BT_MSG_LEN];
  if(o->kind == OP_PAIR) {
    agent_up(0);
    if(err[0] && !bt_ends(err, "AlreadyExists")) {
      W.busy[0] = 0;
      bt_friendly(err, t, sizeof t);
      say(1, "%s", t);
      refresh();
      return;
    }
    prop_set_bool(o->path, IF_DEVICE, "Trusted", 1); /* it reconnects by itself from now on */
    connect_after_pair(o->path, o->name, 1);
  } else if(o->kind == OP_CONNECT) {
    W.busy[0] = 0;
    if(err[0] && !bt_ends(err, "AlreadyConnected")) {
      /* Pair again is only for a controller that answered and said no. One that is off also fails, and BlueZ can still list it as
         seen (2026-12-15, a test: Joy-Con (L) off, "Host is down", and the row offered Pair again): that is "turn it on" */
      int why = bt_connect_failure(err, W.detail);
      if(o->seen && why == 1) {
        refused_note(o->path, o->name);
        refresh();
        return;
      }
      if(why == 2)
        say(1, "%s did not answer. Turn it on (press a button on it), then choose it again.", o->name);
      else {
        bt_friendly(err, t, sizeof t);
        say(1, "%s", t);
      }
    } else {
      say(0, "%s is connected.", o->name);
      /* "connected for a split second" (the launcher, 2026-12-13, Joy-Cons back from the Switch): BlueZ's connect can succeed and the
         link drop at once when the controller refuses the old key. Still connected 4 s later = fine */
      for(int i = 0; i < 4; i++)
        if(!W.later[i].on) {
          bt_later* l = &W.later[i];
          memset(l, 0, sizeof *l);
          l->on = 1;
          l->at = now_ms() + 4000;
          bt_copy(l->path, sizeof l->path, o->path);
          bt_copy(l->name, sizeof l->name, o->name);
          l->fresh = o->fresh;
          l->seen = o->seen;
          break;
        }
    }
    refresh();
  } else {
    if(err[0]) {
      bt_friendly(err, t, sizeof t);
      say(1, "%s", t);
    } else
      say(0, "%s is disconnected. Turn it on again to reconnect.", o->name);
    refresh();
  }
}

static void ops_round(void) {
  int64_t now = now_ms();
  for(int i = 0; i < 8; i++) {
    bt_op* o = &W.ops[i];
    if(!o->kind) continue;
    char err[96] = "", detail[160] = "";
    if(!o->pc)
      snprintf(err, sizeof err, "%s", o->err[0] ? o->err : ERR_GONE);
    else if(db.pending_completed(o->pc)) {
      DBusMessage* r = db.pending_steal(o->pc);
      if(r && db.msg_type(r) == 3) {
        const char* n = db.msg_error_name(r);
        snprintf(err, sizeof err, "%s", n ? n : "org.freedesktop.DBus.Error.Failed");
        DBusMessageIter it; /* its text says what the name does not: a controller that is off and one that refuses are both "Failed" */
        if(db.iter_init(r, &it) && db.iter_type(&it) == 's') {
          const char* s = NULL;
          db.iter_get(&it, &s);
          bt_copy(detail, sizeof detail, s ? s : "");
        }
      } else if(!r)
        snprintf(err, sizeof err, "%s", ERR_NOREPLY);
      if(r) db.msg_unref(r);
      db.pending_unref(o->pc);
    } else if(now >= o->deadline) {
      db.pending_cancel(o->pc);
      db.pending_unref(o->pc);
      snprintf(err, sizeof err, "%s", ERR_NOREPLY);
    } else
      continue;
    bt_copy(W.detail, sizeof W.detail, detail);
    if(err[0]) bt_log("bluetooth: %s %s: %s (%s)\n", o->kind == OP_PAIR ? "pair" : o->kind == OP_CONNECT ? "connect" : "disconnect", o->name, err, detail);
    bt_op done = *o;
    o->kind = 0; /* (free before its ending runs: a pairing's ending starts the connect) */
    o->pc = NULL;
    op_done(&done, err);
  }
  for(int i = 0; i < 4; i++) {
    bt_later l = W.later[i];
    if(!l.on || now < l.at) continue;
    W.later[i].on = 0;
    int connected = 0;
    if(W.busy[0]) continue;
    prop_get(l.path, "Connected", 'b', &connected, 0);
    if(connected) continue;
    if(!l.fresh && (l.seen || seen_now(l.path)))
      refused_note(l.path, l.name);
    else
      say(1, "%s connected and dropped again. If it was used on a Switch since, hold its sync button and press Pair.", l.name);
    refresh();
  }
}

/* ---- the actions */
static void do_pair(const char* path_) {
  char path[BT_PATH_LEN], name[BT_NAME_LEN];
  if(W.busy[0] || !path_ok(path_)) return;
  bt_copy(path, sizeof path, path_);
  prop_get(path, "Alias", 's', name, sizeof name);
  bt_copy(W.busy, sizeof W.busy, path);
  /* pairing goes better with the search stopped (the radio is not shared with it) */
  search_end(); /* (the search starts again by itself once the pairing is over: refresh) */
  agent_up(1);
  say(0, "Pairing %s\xe2\x80\xa6", name);
  op_start(OP_PAIR, path, name, "Pair", 60000, 1, 0);
  refresh();
}

static int remove_device(const char* path, char* err, size_t en) {
  DBusMessage* m = bus_up() ? mcall(W.adapter, IF_ADAPTER, "RemoveDevice") : NULL;
  if(m) {
    DBusMessageIter it;
    db.iter_init_append(m, &it);
    db.iter_append(&it, 'o', &path);
  }
  DBusMessage* r = ask(W.bus, m, WAIT_MS, err, en);
  if(r) db.msg_unref(r);
  return r != NULL;
}

/* Pair again: a controller the computer knows but whose own pairing is gone (a Joy-Con used on a Switch keeps one host: the Switch
   replaced this computer's key, so every connect is refused). Forgets it, then pairs it fresh as soon as the search sees it in
   pairing mode (within a minute) */
static void do_repair(const char* path) {
  char name[BT_NAME_LEN], address[18], err[96], t[BT_MSG_LEN];
  if(W.busy[0] || !W.adapter[0] || !path_ok(path)) return;
  prop_get(path, "Alias", 's', name, sizeof name);
  prop_get(path, "Address", 's', address, sizeof address);
  if(!address[0]) return;
  if(!remove_device(path, err, sizeof err)) {
    bt_friendly(err, t, sizeof t);
    say(1, "%s", t);
    refresh();
    return;
  }
  refused_set(address, 0);
  bt_copy(W.repair_addr, sizeof W.repair_addr, address);
  bt_copy(W.repair_name, sizeof W.repair_name, name);
  W.repair_until = now_ms() + 60000;
  say(0, "Pairing %s again: keep it in pairing mode (hold its sync button until the lights run)\xe2\x80\xa6", name);
  refresh();
}

static void do_connect(const char* path) {
  char name[BT_NAME_LEN];
  if(W.busy[0] || !path_ok(path)) return;
  prop_get(path, "Alias", 's', name, sizeof name);
  connect_after_pair(path, name, 0);
}

static void do_forget(const char* path) {
  char name[BT_NAME_LEN], err[96], t[BT_MSG_LEN];
  if(W.busy[0] || !W.adapter[0] || !path_ok(path)) return;
  prop_get(path, "Alias", 's', name, sizeof name);
  if(!remove_device(path, err, sizeof err)) {
    bt_friendly(err, t, sizeof t);
    say(1, "%s", t);
  } else
    say(0, "%s forgotten. Hold its sync button to pair it again.", name);
  refresh();
}

/* the launcher has Disconnect by address only (below); by path it is the same call, for the page's rows */
static void do_disconnect(const char* path) {
  char name[BT_NAME_LEN];
  int connected = 0;
  if(!path_ok(path)) return;
  prop_get(path, "Alias", 's', name, sizeof name);
  prop_get(path, "Connected", 'b', &connected, 0);
  if(!connected) {
    say(0, "It is not connected over Bluetooth any more.");
    return;
  }
  op_start(OP_DISCONNECT, path, name, "Disconnect", 15000, 0, 0);
}

typedef struct {
  const char* address;
  char path[BT_PATH_LEN], name[BT_NAME_LEN];
} find_t;
static void find_connected(const raw_dev* d, void* user) {
  find_t* f = user;
  if(f->path[0] || !d->connected || !bt_address_same(d->address, f->address)) return;
  bt_copy(f->path, sizeof f->path, d->path);
  bt_copy(f->name, sizeof f->name, d->alias);
}
static void do_disconnect_address(const char* list) {
  int any = 0;
  char one[64];
  for(const char* s = list; *s;) { /* "a,b": a Joy-Con pair, both */
    size_t n = strcspn(s, ",");
    size_t a = 0, b = n;
    while(a < b && (s[a] == ' ' || s[a] == '\t')) a++;
    while(b > a && (s[b - 1] == ' ' || s[b - 1] == '\t')) b--;
    if(b > a && b - a < sizeof one) {
      memcpy(one, s + a, b - a);
      one[b - a] = 0;
      DBusMessage* r = managed_objects();
      if(r) {
        walk_t w;
        find_t f;
        memset(&w, 0, sizeof w);
        memset(&f, 0, sizeof f);
        f.address = one;
        w.device = find_connected;
        w.user = &f;
        walk(r, &w);
        db.msg_unref(r);
        if(f.path[0]) {
          op_start(OP_DISCONNECT, f.path, f.name, "Disconnect", 15000, 0, 0);
          any = 1;
        }
      }
    }
    s += n;
    if(*s == ',') s++;
  }
  /* (the launcher's home bar says this itself when the call returns false; here nothing is returned, so it is said here) */
  if(!any) say(0, "It is not connected over Bluetooth any more.");
}

/* ---- the thread */
static void publish(void) {
  bt_state_t st;
  memset(&st, 0, sizeof st);
  st.probed = W.probed;
  st.library = g_db > 0;
  st.adapter = W.adapter[0] != 0;
  st.powered = W.powered;
  st.searching = W.searching;
  st.open = W.want;
  st.busy = W.busy[0] != 0;
  pthread_mutex_lock(&S.lk);
  if(memcmp(&st, &S.st, sizeof st) || S.ndev != W.ndev || memcmp(S.dev, W.dev, sizeof W.dev[0] * (size_t)W.ndev) || strcmp(S.msg, W.msg) ||
     S.bad != W.bad) {
    S.st = st;
    S.ndev = W.ndev;
    memcpy(S.dev, W.dev, sizeof W.dev[0] * (size_t)W.ndev);
    memcpy(S.msg, W.msg, sizeof S.msg);
    S.bad = W.bad;
    S.gen++;
  }
  pthread_mutex_unlock(&S.lk);
}

static int work_left(void) {
  for(int i = 0; i < 8; i++)
    if(W.ops[i].kind) return 1;
  for(int i = 0; i < 4; i++)
    if(W.later[i].on) return 1;
  return W.want || W.repair_addr[0] || W.search;
}

static void* bt_thread(void* arg) {
  (void)arg;
  memset(&W, 0, sizeof W);
  db_load();
  for(;;) {
    struct {
      int what;
      char arg[BT_PATH_LEN];
    } q[16];
    int busy = work_left() || W.bus;
    pthread_mutex_lock(&S.lk);
    if(!S.quit && !S.qn) {
      if(busy) {
        struct timespec t;
        clock_gettime(CLOCK_MONOTONIC, &t); /* (not the wall clock: a clock set back would hold this wait for as long) */
        t.tv_nsec += 100 * 1000000;
        if(t.tv_nsec >= 1000000000) t.tv_sec++, t.tv_nsec -= 1000000000;
        pthread_cond_clockwait(&S.cv, &S.lk, CLOCK_MONOTONIC, &t);
      } else
        pthread_cond_wait(&S.cv, &S.lk);
    }
    int quit = S.quit, qn = S.qn;
    memcpy(q, S.q, sizeof q[0] * (size_t)qn);
    S.qn = 0;
    pthread_mutex_unlock(&S.lk);
    if(quit) break;

    for(int i = 0; i < qn; i++) {
      const char* a = q[i].arg;
      switch(q[i].what) {
      case C_PROBE:
        if(!W.want) refresh(); /* (an open page asks every second anyway) */
        break;
      case C_OPEN: page_open(); break;
      case C_CLOSE: page_close(); break;
      case C_PAIR: do_pair(a); break;
      case C_CONNECT: do_connect(a); break;
      case C_DISCONNECT: do_disconnect(a); break;
      case C_FORGET: do_forget(a); break;
      case C_REPAIR: do_repair(a); break;
      case C_DISC_ADDR: do_disconnect_address(a); break;
      }
    }
    int64_t now = now_ms();
    /* the page's sign of life: a menu that went away without bt_close must not leave the adapter searching behind the game. (Read
       now, not before the notes above: they can wait seconds on a stuck bluetoothd while the page goes on asking) */
    pthread_mutex_lock(&S.lk);
    int64_t last_poll = S.last_poll;
    pthread_mutex_unlock(&S.lk);
    if(W.want && now - last_poll > 6000) {
      bt_log("bluetooth: the page stopped asking, search ended\n");
      page_close();
    }
    pump();
    ops_round();
    /* every second while the page is open. Also while a forgotten controller is awaited with the page closed: the launcher's timer
       stops with its panel, which leaves that wait (and its search) without an end; here it ends after its minute */
    if((W.want || W.repair_addr[0]) && now_ms() >= W.next_refresh) refresh();
    /* nothing to do for 10 s: the game does not sit on the system bus while it is played */
    if(W.bus && !work_left() && now_ms() - W.bus_used > 10000) {
      bus_free(W.bus);
      W.bus = NULL;
      W.agent = 0;
    }
    publish();
  }
  /* the end: nothing of ours stays behind in BlueZ */
  search_end();
  for(int i = 0; i < 8; i++)
    if(W.ops[i].kind && W.ops[i].pc) {
      db.pending_cancel(W.ops[i].pc);
      db.pending_unref(W.ops[i].pc);
    }
  if(W.agent) agent_up(0);
  bus_free(W.bus);
  memset(&W, 0, sizeof W);
  return NULL;
}

/* ---- the header's functions: a short lock, a note, never a wait on D-Bus */
static void start_locked(void) {
  if(S.started) return;
  S.quit = 0;
  if(pthread_create(&S.th, NULL, bt_thread, NULL)) return;
  S.started = 1;
}
static void post_locked(int what, const char* arg) {
  start_locked();
  if(!S.started) return;
  if(S.qn >= (what == C_OPEN || what == C_CLOSE ? 16 : 14)) return; /* (two places kept for the page opening and closing) */ /* (sixteen notes in a tenth of a second: buttons held down, nothing lost by dropping) */
  S.q[S.qn].what = what;
  bt_copy(S.q[S.qn].arg, sizeof S.q[S.qn].arg, arg ? arg : "");
  S.qn++;
  pthread_cond_signal(&S.cv);
}
static void post(int what, const char* arg) {
  if(arg && strlen(arg) >= BT_PATH_LEN) return;
  pthread_mutex_lock(&S.lk);
  post_locked(what, arg);
  pthread_mutex_unlock(&S.lk);
}

int bt_available(void) {
  int64_t now = now_ms();
  pthread_mutex_lock(&S.lk);
  if(!S.st.open && (!S.probe_asked || now - S.last_probe > 5000)) {
    S.probe_asked = 1;
    S.last_probe = now;
    post_locked(C_PROBE, NULL);
  }
  int r = S.st.adapter;
  pthread_mutex_unlock(&S.lk);
  return r;
}
void bt_state(bt_state_t* out) {
  pthread_mutex_lock(&S.lk);
  *out = S.st;
  pthread_mutex_unlock(&S.lk);
}
void bt_open(void) {
  pthread_mutex_lock(&S.lk);
  S.last_poll = now_ms();
  post_locked(C_OPEN, NULL);
  pthread_mutex_unlock(&S.lk);
}
void bt_close(void) {
  pthread_mutex_lock(&S.lk);
  if(S.started) post_locked(C_CLOSE, NULL);
  pthread_mutex_unlock(&S.lk);
}
int bt_poll(void) {
  pthread_mutex_lock(&S.lk);
  S.last_poll = now_ms();
  int r = S.gen != S.gen_seen;
  S.gen_seen = S.gen;
  pthread_mutex_unlock(&S.lk);
  return r;
}
int bt_devices(bt_device* out, int max) {
  pthread_mutex_lock(&S.lk);
  int n = S.ndev < max ? S.ndev : max;
  if(n < 0) n = 0;
  if(n) memcpy(out, S.dev, sizeof *out * (size_t)n);
  pthread_mutex_unlock(&S.lk);
  return n;
}
void bt_message(char* buf, size_t n, int* bad) {
  pthread_mutex_lock(&S.lk);
  bt_copy(buf, n, S.msg);
  if(bad) *bad = S.bad;
  pthread_mutex_unlock(&S.lk);
}
void bt_pair(const char* path) { post(C_PAIR, path); }
void bt_connect(const char* path) { post(C_CONNECT, path); }
void bt_disconnect(const char* path) { post(C_DISCONNECT, path); }
void bt_forget(const char* path) { post(C_FORGET, path); }
void bt_repair(const char* path) { post(C_REPAIR, path); }
void bt_disconnect_address(const char* addresses) { post(C_DISC_ADDR, addresses); }

void bt_shutdown(void) {
  pthread_mutex_lock(&S.lk);
  int was = S.started && !S.quit; /* (a second caller at the same time leaves the join to the first) */
  pthread_t th = S.th;
  S.quit = 1;
  pthread_cond_signal(&S.cv);
  pthread_mutex_unlock(&S.lk);
  if(!was) return;
  pthread_join(th, NULL);
  pthread_mutex_lock(&S.lk);
  S.started = 0;
  S.quit = 0;
  S.qn = 0;
  S.probe_asked = 0;
  memset(&S.st, 0, sizeof S.st);
  S.ndev = 0;
  S.msg[0] = 0;
  S.bad = 0;
  S.gen++;
  pthread_mutex_unlock(&S.lk);
}

#else
/* ============================================================ everywhere else (the Windows build): nothing */
void bt_set_log(void (*fn)(const char* line)) { (void)fn; }
int bt_without_driver(const char* sys_root, const char* address) {
  (void)sys_root, (void)address;
  return 0;
}
int bt_available(void) { return 0; }
void bt_state(bt_state_t* out) { memset(out, 0, sizeof *out); }
void bt_open(void) {}
void bt_close(void) {}
int bt_poll(void) { return 0; }
int bt_devices(bt_device* out, int max) {
  (void)out, (void)max;
  return 0;
}
void bt_message(char* buf, size_t n, int* bad) {
  if(n) buf[0] = 0;
  if(bad) *bad = 0;
}
void bt_pair(const char* path) { (void)path; }
void bt_connect(const char* path) { (void)path; }
void bt_disconnect(const char* path) { (void)path; }
void bt_forget(const char* path) { (void)path; }
void bt_repair(const char* path) { (void)path; }
void bt_disconnect_address(const char* addresses) { (void)addresses; }
void bt_shutdown(void) {}
#endif
