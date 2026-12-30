/* Cheats: a Cheats page in the pause menu, for the games that have a table (docs/CHEATS.md).

   Off unless the game's ini says cheats=1 at start (tools/prelaunch.py then keeps one permanent copy of the save first).
   With cheats=0 the only work is one test a frame; the game's `cheats` patch set stays off.

   The cheats of a game are data, <data folder>/cheats.tsv (prelaunch copies profiles/<title id>/cheats.tsv there), read at
   start and again whenever the file changes. '#' starts a comment, fields are separated by whitespace:

     build <module> <build id prefix>
         the table is for this build of the module; any other build: no cheats at all (logged).
     cheat <id> toggle <Label_with_underscores>
     cheat <id> pick   <Label_with_underscores> <value>:<Name> [<value>:<Name> ...]
         a row of the pause menu's Cheats page. toggle: Off / On. pick: Off, or one of the named values.
     pickgroup <id> <Label>
     pick <id> <value> <Name> [<shown beside the name> [<Label>,<Label>...]]
         one more choice of a pick cheat (long lists). With pickgroup lines the cheat's page opens on those lists and
         "Show all"; a pick stands in every list it names (Z-A: one per type, Legendaries).
     value <id> <type> <address> <rule> [<number> | <address>] [range <lo> <hi>] [is <address> <module>+<hex>]
         applied once a frame while the cheat is on. type: u8 u16 i32 u32 f32.
         address:  <module>+<hex>[><hex>...]   a pointer chain: the 64-bit pointer at module+hex, plus the next offset, read
                                               again for every further '>'; the last offset is not read through.
                   <module>+<hex>              with no '>': that address itself.
                   gd:<Kind>:<Name>            a value of Ocarina's game data manager (Kind: Bool Int Float Enum UInt).
                   gd:<Kind>:0x<hex>           the same by the name's hash, for a value whose name is not known.
         rule:     hold <number>               kept at the number
                   keep                        never below the most seen since the cheat went on
                   fill <address>              raised to the value at the other address when below it
                   bits <mask>                 those bits are set, the other bits stay as the game has them (not f32)
                   times <number>|pick         a setting of the game: the number it has when the cheat goes on, times the
                                               number (or the pick's value), and its own number again at off. range = where the
                                               game's own number must be for it to be taken
                   unflag                      a u8 switch of the game that an EARLIER build of this cheat set and the game then
                                               kept in its save: never set here. While the file <data>/cheats-flag-<id> is
                                               there, the first 1 a run sees is made 0 (also with cheats=0), and the file
                                               goes once the game has written its save after that
                   flag                        a u8 switch of the game: a 0 is made 1; when the cheat goes off it is 0 again
                   (address form map:<module>+<hex>:<16 hex digits> = the byte of that key in a hash map of the game whose
                   bucket array pointer and bucket count stand at module+hex: Z-A's flags)
         range:    nothing is written unless the value now is within lo..hi (a value that looks wrong is left alone).
         when:     `when <address> <lt|gt|eq|ne> <number>` after the range: nothing is written unless the i32 at the address
                   compares so (MKW coins: the game's own pending change is filled only while the count is below 20).
         is:       `is <address> <module>+<hex>` after the range: nothing is written unless the 64-bit word at the address
                   is module+hex (an object's class pointer: the chain still ends at the object it was made for).
     site <id> <module> <hex offset> set <reg> <number|pick|reg> [if <reg> <eq|ne|lt|gt> <number>]
         the action of a `tap` site of the game code (profiles/<title id>/patches-cheats.tsv, hook `cheat`): after the
         site's own instruction, while the cheat is on, the register is set. reg: x0..x30, w0..w30 (clears the upper
         half), s0..s31 (a float; clears the rest of the vector). `pick` is the cheat's chosen value.
         A memory test: `if [x19>1c10>0] eq|ne <module>+<hex>` = the 64-bit word at [[x19 + 0x1c10] + 0] is / is not
         module+hex (an object's class pointer). A word that cannot be read: the action does not happen.

     records <id> <address> <stride> <module>+<hex> <name pointer offset> <name text offset> <prefix> [!<prefix> ...]
         a table the game keeps as an array of fixed-size records (Z-A's encounter records). <address> leads to any one
         record; the array is every neighbour, <stride> (hex) bytes apart, whose first 8 bytes are the address
         <module>+<hex> and whose +0x10 is its own address. A record's name is the text at [record + name pointer offset]
         + name text offset. Only records whose name starts with <prefix> and with none of the !prefixes are touched.
     recset <id> <type> <hex offset> <number|pick>
         while the cheat is on, that field of every such record holds the number (or the cheat's pick); the game's own
         values are kept and put back when the cheat goes off. Follows `records` of the same cheat. type: u16 i32 u32 u8.

     kept <id> <address> <module>+<hex> <vector offset> <stride> <lock offset> [all]
         a list the game keeps of things it will not let go (Z-A: the shiny Pokemon that have appeared; it holds them in the
         world and writes them into the save). <address> leads to the object that owns the list; its first 8 bytes must be
         <module>+<hex> (its class). The list is a vector of <stride>-byte entries: begin pointer at <vector offset>, end
         pointer 8 after it; an entry's first 8 bytes are its name. <lock offset>: the byte there is 0x5f while the game is
         not working on the list; only then is anything changed.
         Without `all`: when the cheat goes ON, the names in the list are written to <data>/cheats-kept-<id> (what the game
         kept on its own); when it goes OFF, every entry whose name is not in that file is taken out of the list and the
         file goes. So what the cheat made is let go with the cheat, what was there before stays.
         With `every`: the same, but nothing is remembered at ON: at OFF the whole list is emptied, also what the game
         kept before the cheat went on (user 12-25: one switch lets every shiny go).
         With `all`: the row is a one-time action: switched on, every entry is taken out and the row goes off again.

   Every address is checked against the game's memory map before it is read or written; anything off: nothing happens.
   Value cheats run on the game's presenting thread (swr_nvn_frame); site actions on whatever thread runs the site. */
#include "rt.h"
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <dirent.h>
#include <spawn.h>
#include <time.h>
#include <unistd.h>

enum { CH_KEPT = 4, CH_KEPT_N = 64, CH_MAX = 40, CH_PICKS = 512, CH_VALUES = 96, CH_SITES = 96, CH_CHAIN = 8, CH_NAME = 48, CH_RECS = 8, CH_RECSETS = 6, CH_PREFIX = 6, CH_REC_MAX = 16384, CH_PGROUPS = 32, CH_PNOTE = 28 };
enum { T_U8, T_U16, T_I32, T_U32, T_F32 };
enum { A_ABS, A_CHAIN, A_GD, A_MAP /* a byte in a hash map of the game, found by its 64-bit key */ };
enum { R_HOLD, R_KEEP, R_FILL, R_BITS, R_FLAG, R_TIMES, R_UNFLAG };
enum { REG_X, REG_W, REG_S };
enum { OP_NONE, OP_EQ, OP_NE, OP_LT, OP_GT };
enum { SRC_NUM, SRC_PICK, SRC_REG, SRC_ADDR /* the i32 at an address, read when the site runs */ };

typedef struct { int kind; u64 off[CH_CHAIN]; int n; int gd_kind; u32 gd_hash; } Addr;
typedef struct { int cheat, type, rule; Addr at, other; double num; int ranged; double lo, hi;
                 u64 keep_of; double kept; int keep_set;
                 int guarded; Addr guard_at; u64 guard_word;
                 int when_op; Addr when_at; double when_num;   /* when <address> <op> <number>: nothing is written unless the i32 there says so */
                 u64 un_tick, un_mtime; } Value;
typedef struct { u64 pc; int cheat, rk, rn, src, srk, srn; double num; int op, ork, orn; double onum;
                 int omem, on; u64 ooff[4]; u64 oword; Addr sa; } Site;
typedef struct { char id[CH_NAME], label[CH_NAME]; int give, perm, launch; int head, alloff, menu, parent1 /* its menu's index + 1, 0 none */; int pick, npick; long long pv[CH_PICKS]; char pn[CH_PICKS][CH_NAME];
                 int npg; char pgl[CH_PGROUPS][CH_NAME]; unsigned pg[CH_PICKS]; char pt[CH_PICKS][CH_NAME > CH_PNOTE ? CH_PNOTE : CH_NAME]; /* its lists; per pick: the lists it is in (bits), the words beside its name */ } Cheat;
typedef struct { int type; u64 off; int pick; double num; } RecSet;
typedef struct { int cheat; Addr at; u64 stride, word, name_ptr, name_text; int nprefix; char prefix[CH_PREFIX][CH_NAME]; u8 neg[CH_PREFIX];
                 int nset; RecSet set[CH_RECSETS];
                 /* state (the game's presenting thread): the array the originals were taken from, what is written now */
                 u64 first; int count, applied; u8* hit; double* orig; } Records;
/* state (the presenting thread): have = the file is there and `set` holds its names; seen = checks in a row that found the list;
   saw_off / was_on = the row's state at the check before */
typedef struct { int cheat, all, every; Addr at; u64 cls, vec, stride, lock;
                 int loaded, have, nset, seen, saw_off, was_on, said; u64 set[CH_KEPT_N]; } Kept;
enum { CH_GIVES = 1024, CH_GROUPS = 64, GV_CALL = 1, GV_BAG, GV_SET, GV_ADD, GV_ALL };
/* one thing the Get Item list gives. call: the game's own add (Ocarina), name = the actor, n = how many. bag: Z-A's bag entry,
   a = item number, b = pocket, n = count. set / add: a plain write (add: plus n, at most lim) */
typedef struct { int cheat, group, kind, type; char label[CH_NAME], name[64]; long long a, b, n, lim; Addr at; } Give;
typedef struct { int cheat, parent1 /* the group it is inside + 1, 0 = a top category */; char label[CH_NAME]; } Group;
typedef struct { int ok, ncheat, nvalue, nsite, nrec, nkept; Kept kept[CH_KEPT]; int ngive, ngroup; Give* give; Group group[CH_GROUPS]; Cheat cheat[CH_MAX]; Value value[CH_VALUES]; Site site[CH_SITES]; Records rec[CH_RECS]; } Table;

static Table* volatile g_tab;            /* swapped whole on a reload; an old one is never freed (a hook may be reading it) */
static volatile int g_master;            /* ini cheats=1, latched at start */
static volatile int g_state[CH_MAX];     /* per cheat: 0 off; toggle 1 = on; pick k+1 = the k-th value */
static int g_want_master;
static char g_want_on[1024];             /* ini cheat_on = id[:value],id[:value]... as read, applied when a table loads */
static char g_path[1500];
static u64 g_mtime, g_ticks;

extern void ini_set(const char* k, const char* v);

/* ------------------------------------------------------------------ memory */
static int tsize(int t){ return t == T_U8 ? 1 : t == T_U16 ? 2 : 4; }
static int mem_r(u64 a, void* out, int n){ if (a < 0x10000 || !guest_span_readable(a, (u64)n, 1)) return 0; memcpy(out, GP(a), (size_t)n); return 1; }
static int mem_w(u64 a, const void* in, int n){ if (a < 0x10000 || !guest_span_writable(a, (u64)n, 1)) return 0; memcpy(GP(a), in, (size_t)n); return 1; }
static int val_r(u64 a, int t, double* out){
  u8 b[4]; if (!mem_r(a, b, tsize(t))) return 0;
  if (t == T_U8) *out = b[0];
  else if (t == T_U16) { u16 v; memcpy(&v, b, 2); *out = v; }
  else if (t == T_I32) { int32_t v; memcpy(&v, b, 4); *out = v; }
  else if (t == T_U32) { u32 v; memcpy(&v, b, 4); *out = v; }
  else { float v; memcpy(&v, b, 4); *out = v; }
  return 1;
}
static int val_w(u64 a, int t, double d){
  if (t == T_U8) { u8 v = (u8)d; return mem_w(a, &v, 1); }
  if (t == T_U16) { u16 v = (u16)d; return mem_w(a, &v, 2); }
  if (t == T_I32) { int32_t v = (int32_t)d; return mem_w(a, &v, 4); }
  if (t == T_U32) { u32 v = (u32)d; return mem_w(a, &v, 4); }
  float v = (float)d; return mem_w(a, &v, 4);
}

/* Ocarina's game data manager (the layout as runtime/patches.c's oot_state reads it: its holder at main+0x4c7e180, one
   container per kind, a value named by the MurmurHash3 of its name; Longshot's findings, facts only) */
enum { GD_HOLDER = 0x4c7e180 };
static const struct { const char* name; u32 at, stride, value; } GD[] = {
  { "Bool", 0x008, 0x18, 0x16 }, { "Int", 0x0c8, 0x28, 0x1c }, { "Float", 0x188, 0x28, 0x1c }, { "Enum", 0x248, 0x38, 0x1c }, { "UInt", 0x788, 0x28, 0x1c } };
static u32 murmur3(const char* s){
  size_t n = strlen(s), i = 0; u32 h = 0, k;
  for (; i + 4 <= n; i += 4) { memcpy(&k, s + i, 4); k *= 0xcc9e2d51u; k = k << 15 | k >> 17; k *= 0x1b873593u; h ^= k; h = h << 13 | h >> 19; h = h * 5 + 0xe6546b64u; }
  k = 0;
  switch (n & 3) { case 3: k ^= (u32)(u8)s[i + 2] << 16; /* fall through */ case 2: k ^= (u32)(u8)s[i + 1] << 8; /* fall through */
                   case 1: k ^= (u8)s[i]; k *= 0xcc9e2d51u; k = k << 15 | k >> 17; k *= 0x1b873593u; h ^= k; }
  h ^= (u32)n; h ^= h >> 16; h *= 0x85ebca6bu; h ^= h >> 13; h *= 0xc2b2ae35u; h ^= h >> 16;
  return h;
}
static u64 mod_base(const char* name){
  for (u32 i = 0; g_mod && i < g_mod->nmods; i++) if (!strcmp(g_mod->mods[i].name, name)) return g_mod->mods[i].base;
  return 0;
}
static u64 gd_value(int kind, u32 hash){
  u64 main = mod_base("main"), holder = 0, mgr = 0, entries = 0, table = 0; u32 count = 0, size = 0;
  if (!main || !mem_r(main + GD_HOLDER, &holder, 8) || !mem_r(holder, &mgr, 8) || !mgr) return 0;
  u64 box = mgr + GD[kind].at;
  if (!mem_r(box + 8, &count, 4) || !mem_r(box + 16, &entries, 8) || !mem_r(box + 24, &table, 8) || !mem_r(box + 36, &size, 4)) return 0;
  if (!entries || !table || !size || size > (1u << 22)) return 0;
  for (u32 probe = 0, slot = hash % size; probe < size && probe < 4096; probe++, slot = slot + 1 == size ? 0 : slot + 1) {
    u32 e[2]; if (!mem_r(table + slot * 8ull, e, 8) || !e[0]) return 0;
    if (e[0] == hash) return e[1] < count ? entries + (u64)e[1] * GD[kind].stride + GD[kind].value : 0;
  }
  return 0;
}
static u64 resolve(const Addr* a){
  if (a->kind == A_GD) return gd_value(a->gd_kind, a->gd_hash);
  if (a->kind == A_ABS) return a->off[0];
  if (a->kind == A_MAP) {      /* off[0]: where the map keeps {bucket array pointer, bucket count}; off[1]: the key. A bucket points at the node BEFORE its first one;
                                  a node = {+0 next, +8 hash (= the key here), +0x10 key, +0x18 the byte} */
    u64 b = 0, n = 0, p = 0, key = a->off[1];
    if (!mem_r(a->off[0], &b, 8) || !mem_r(a->off[0] + 8, &n, 8) || !b || !n || n > (1u << 24)) return 0;
    u64 idx = (n & (n - 1)) ? key % n : key & (n - 1);
    if (!mem_r(b + 8 * idx, &p, 8) || !p || !mem_r(p, &p, 8)) return 0;
    for (int k = 0; p && k < 4096; k++) {
      u64 h = 0, kk = 0;
      if (!mem_r(p + 8, &h, 8) || !mem_r(p + 0x10, &kk, 8)) return 0;
      if (kk == key) return p + 0x18;
      if (((n & (n - 1)) ? h % n : h & (n - 1)) != idx) return 0;
      if (!mem_r(p, &p, 8)) return 0;
    }
    return 0;
  }
  u64 p = a->off[0];
  for (int i = 1; i < a->n; i++) { u64 q = 0; if (!mem_r(p, &q, 8) || !q) return 0; p = q + a->off[i]; }
  return p;
}

/* ------------------------------------------------------------------ the table */
static int parse_addr(const char* s, Addr* a){
  memset(a, 0, sizeof *a);
  if (!strncmp(s, "gd:", 3)) {
    const char* c = strchr(s + 3, ':'); if (!c || !c[1]) return 0;
    for (size_t k = 0; k < sizeof GD / sizeof GD[0]; k++)
      if (strlen(GD[k].name) == (size_t)(c - s - 3) && !strncmp(GD[k].name, s + 3, (size_t)(c - s - 3))) { a->kind = A_GD; a->gd_kind = (int)k; a->gd_hash = (c[1] == '0' && c[2] == 'x') ? (u32)strtoul(c + 3, NULL, 16) : murmur3(c + 1); return 1; }
    return 0;
  }
  if (!strncmp(s, "map:", 4)) {      /* map:<module>+<hex>:<key, 16 hex digits> */
    const char* c = strrchr(s, ':'); if (c == s + 3 || strlen(c + 1) != 16) return 0;
    char at[96]; size_t al = (size_t)(c - s - 4); if (!al || al >= sizeof at) return 0;
    memcpy(at, s + 4, al); at[al] = 0;
    Addr w; if (!parse_addr(at, &w) || w.kind != A_ABS) return 0;
    char* end; u64 key = strtoull(c + 1, &end, 16); if (*end) return 0;
    a->kind = A_MAP; a->off[0] = w.off[0]; a->off[1] = key; a->n = 2;
    return 1;
  }
  const char* plus = strchr(s, '+'); if (!plus || plus == s) return 0;
  char mod[96]; size_t ml = (size_t)(plus - s); if (ml >= sizeof mod) return 0;
  memcpy(mod, s, ml); mod[ml] = 0;
  u64 base = mod_base(mod); if (!base) return 0;
  const char* p = plus + 1;
  while (a->n < CH_CHAIN) {
    char* end; u64 v = strtoull(p, &end, 16); if (end == p) return 0;
    a->off[a->n++] = v;
    if (*end == '>') { p = end + 1; continue; }
    if (*end) return 0;
    break;
  }
  a->off[0] += base;
  a->kind = a->n > 1 ? A_CHAIN : A_ABS;
  return 1;
}
static int parse_reg(const char* s, int* kind, int* n){
  int k = s[0] == 'x' ? REG_X : s[0] == 'w' ? REG_W : s[0] == 's' ? REG_S : -1;
  if (k < 0 || !s[1]) return 0;
  char* end; long v = strtol(s + 1, &end, 10);
  if (*end || v < 0 || v > (k == REG_S ? 31 : 30)) return 0;
  *kind = k; *n = (int)v; return 1;
}
static int parse_num(const char* s, double* d){
  char* end;
  if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { *d = (double)strtoull(s, &end, 16); return !*end; }
  *d = strtod(s, &end); return end != s && !*end;
}
static int cheat_index(const Table* t, const char* id){
  for (int i = 0; i < t->ncheat; i++) if (!strcmp(t->cheat[i].id, id)) return i;
  return -1;
}
static void label_copy(char* out, const char* in){
  snprintf(out, CH_NAME, "%s", in);
  for (char* q = out; *q; q++) if (*q == '_') *q = ' ';
}

/* 0: refused, with the reason logged. Public for the unit test (tests/cheats_test.c) through cheats_parse_text */
static int parse(Table* t, char* text){
  memset(t, 0, sizeof *t);
  int ln = 0, built = 0;
  for (char* line = text; line; ) {
    char* nl = strchr(line, '\n'); if (nl) *nl = 0;
    ln++;
    char* hash = strchr(line, '#'); if (hash) *hash = 0;
    char* f[64]; int nf = 0;
    for (char* tok = strtok(line, " \t\r"); tok && nf < 64; tok = strtok(0, " \t\r")) f[nf++] = tok;
    line = nl ? nl + 1 : 0;
    if (!nf) continue;
#define BAD(msg) do { LOG("cheats: line %d: %s; no cheats\n", ln, msg); return 0; } while (0)
    if (!strcmp(f[0], "build")) {
      if (nf != 3) BAD("build <module> <build id prefix>");
      int hit = 0;
      for (u32 i = 0; g_mod && i < g_mod->nmods; i++) {
        if (strcmp(g_mod->mods[i].name, f[1])) continue;
        char hex[65]; for (int b = 0; b < 32; b++) snprintf(hex + b * 2, 3, "%02X", g_mod->mods[i].build_id[b]);
        size_t n = strlen(f[2]); hit = n > 0 && n <= 64;
        for (size_t k = 0; hit && k < n; k++) { char ch = f[2][k]; if (ch >= 'a' && ch <= 'f') ch = (char)(ch - 32); if (ch != hex[k]) hit = 0; }
      }
      if (!hit) BAD("the table is for another build of the game");
      built = 1;
    } else if (!strcmp(f[0], "section")) {   /* section <Label>: a heading on the Cheats page; the cheat rows after it stand under it */
      if (nf != 2 || t->ncheat >= CH_MAX - 1) BAD("section <Label>");
      Cheat* c = &t->cheat[t->ncheat]; snprintf(c->id, sizeof c->id, "__s%d", t->ncheat); label_copy(c->label, f[1]); c->head = 1; t->ncheat++;
    } else if (!strcmp(f[0], "cheat")) {
      if (nf < 4 || t->ncheat >= CH_MAX || strlen(f[1]) >= CH_NAME || cheat_index(t, f[1]) >= 0 || strchr(f[1], ',') || strchr(f[1], ':')) BAD("cheat <id> toggle|pick <Label> ...");
      Cheat* c = &t->cheat[t->ncheat];
      snprintf(c->id, sizeof c->id, "%s", f[1]); label_copy(c->label, f[3]);
      if (!strcmp(f[2], "toggle") || !strcmp(f[2], "menu")) {
        /* cheat <id> toggle <Label> [permanent] [in <menu id>]: permanent = what it changes stays in the save; in = a row of that menu's
           list, not of the page.  cheat <id> menu <Label> [permanent]: a row that opens the list of its toggles plus "All of them" */
        int k = 4; c->menu = f[2][0] == 'm';
        if (k < nf && !strcmp(f[k], "permanent")) { c->perm = 1; k++; }
        if (k < nf && !strcmp(f[k], "launch")) { c->launch = 1; k++; }     /* done at the next start, before the game runs (launch_edits; cheats_launch.h) */
        if (k + 1 < nf && !strcmp(f[k], "in") && !c->menu) { int m = cheat_index(t, f[k + 1]); if (m < 0 || !t->cheat[m].menu) BAD("in <id of a menu cheat above>"); c->parent1 = m + 1; k += 2; }
        if (k != nf) BAD("cheat <id> toggle|menu <Label> [permanent] [in <menu id>]");
      }
      else if (!strcmp(f[2], "pick")) {
        c->pick = 1;
        if (nf - 4 > CH_PICKS) BAD("too many <value>:<Name>");
        for (int k = 4; k < nf; k++) {
          char* col = strchr(f[k], ':'); if (!col || !col[1]) BAD("pick value without a name");
          *col = 0; double d; if (!parse_num(f[k], &d)) BAD("pick value is not a number");
          c->pv[c->npick] = (long long)d; label_copy(c->pn[c->npick], col + 1); c->npick++;
        }
      } else if (!strcmp(f[2], "give")) c->give = 1;
      else BAD("cheat kind is toggle, pick or give");
      t->ncheat++;
    } else if (!strcmp(f[0], "pick")) {      /* pick <id> <value> <Name>: one more choice of a pick cheat (long lists) */
      int ci = nf >= 4 && nf <= 6 ? cheat_index(t, f[1]) : -1; double d;
      if (ci < 0 || !t->cheat[ci].pick || t->cheat[ci].npick >= CH_PICKS || !parse_num(f[2], &d)) BAD("pick <id> <value> <Name> [<note> [<lists>]], for a pick cheat (at most 512)");
      Cheat* c = &t->cheat[ci]; c->pv[c->npick] = (long long)d; label_copy(c->pn[c->npick], f[3]);
      if (nf >= 5) { char note[CH_NAME]; if (strlen(f[4]) >= CH_PNOTE) BAD("the words beside a pick's name are too long"); label_copy(note, f[4]); snprintf(c->pt[c->npick], sizeof c->pt[0], "%s", note); }
      if (nf == 6) {
        for (char* g = f[5]; g && *g; ) {
          char* comma = strchr(g, ','); if (comma) *comma = 0;
          char lab[CH_NAME]; int gi = -1; if (strlen(g) >= CH_NAME) BAD("a pick's list name is too long");
          label_copy(lab, g);
          for (int k = 0; k < c->npg; k++) if (!strcmp(c->pgl[k], lab)) gi = k;
          if (gi < 0) BAD("a pick names a list that has no pickgroup line above it");
          c->pg[c->npick] |= 1u << gi;
          g = comma ? comma + 1 : 0;
        }
      }
      c->npick++;
    } else if (!strcmp(f[0], "pickgroup")) { /* pickgroup <id> <Label>: a list of a pick cheat's page (a type); picks name the lists they are in */
      int ci = nf == 3 ? cheat_index(t, f[1]) : -1;
      if (ci < 0 || !t->cheat[ci].pick || t->cheat[ci].npg >= CH_PGROUPS || strlen(f[2]) >= CH_NAME) BAD("pickgroup <id> <Label>, for a pick cheat (at most 32)");
      label_copy(t->cheat[ci].pgl[t->cheat[ci].npg++], f[2]);
    } else if (!strcmp(f[0], "group")) {     /* group <id> <Label>: a category of a give cheat; the give lines after it belong to it */
      /* group <id> <Label> [in <Label of a group above>]: in = a list inside that category (a dungeon inside Dungeon Items) */
      int ci = nf == 3 || (nf == 5 && !strcmp(f[3], "in")) ? cheat_index(t, f[1]) : -1, par = 0;
      if (ci < 0 || !t->cheat[ci].give || t->ngroup >= CH_GROUPS) BAD("group <id> <Label> [in <Label>], for a give cheat (at most 64)");
      if (nf == 5) { char want[CH_NAME]; label_copy(want, f[4]); for (int g = 0; g < t->ngroup; g++) if (t->group[g].cheat == ci && !strcmp(t->group[g].label, want)) par = g + 1; if (!par) BAD("in <Label of a group above>"); }
      t->group[t->ngroup].cheat = ci; t->group[t->ngroup].parent1 = par; label_copy(t->group[t->ngroup].label, f[2]); t->ngroup++;
    } else if (!strcmp(f[0], "give")) {      /* give <id> <Label> call <Actor> <n> | bag <item> <pocket> <n> | set|add <type> <address> <n> [<max>] */
      int ci = nf >= 6 || (nf == 4 && !strcmp(f[3], "all")) ? cheat_index(t, f[1]) : -1; double d1 = 0, d2 = 0, d3 = 0;
      if (ci < 0 || !t->cheat[ci].give || t->ngive >= CH_GIVES || !t->ngroup || t->group[t->ngroup - 1].cheat != ci) BAD("give <id> <Label> <how> ..., after a group line of the same give cheat");
      if (!t->give) t->give = calloc(CH_GIVES, sizeof(Give));
      Give* g = &t->give[t->ngive]; memset(g, 0, sizeof *g); g->cheat = ci; g->group = t->ngroup - 1; label_copy(g->label, f[2]);
      if (!strcmp(f[3], "all") && nf == 4) g->kind = GV_ALL;      /* every other thing of its group, in one go */
      else if (!strcmp(f[3], "call") && nf == 6 && strlen(f[4]) < sizeof g->name && parse_num(f[5], &d1)) { g->kind = GV_CALL; snprintf(g->name, sizeof g->name, "%s", f[4]); g->n = (long long)d1; }
      else if (!strcmp(f[3], "bag") && nf == 7 && parse_num(f[4], &d1) && parse_num(f[5], &d2) && parse_num(f[6], &d3) && d1 >= 0 && d1 < 3000 && d2 >= 0 && d2 < 8) { g->kind = GV_BAG; g->a = (long long)d1; g->b = (long long)d2; g->n = (long long)d3; }
      else if ((!strcmp(f[3], "set") || !strcmp(f[3], "add")) && (nf == 7 || nf == 8) && parse_addr(f[5], &g->at) && parse_num(f[6], &d1)) {
        static const char* const TN[] = { "u8", "u16", "i32", "u32", "f32" };
        g->kind = f[3][0] == 's' ? GV_SET : GV_ADD; g->type = -1; g->n = (long long)d1; g->lim = 1 << 30;
        for (int k = 0; k < 5; k++) if (!strcmp(f[4], TN[k])) g->type = k;
        if (g->type < 0) BAD("give type is u8 u16 i32 u32 f32");
        if (nf == 8) { if (!parse_num(f[7], &d2)) BAD("give max"); g->lim = (long long)d2; }
      } else BAD("give <id> <Label> call <Actor> <n> | bag <item> <pocket> <n> | set|add <type> <address> <n> [<max>]");
      t->ngive++;
    } else if (!strcmp(f[0], "value")) {
      if (nf < 5 || t->nvalue >= CH_VALUES) BAD("value <id> <type> <address> <rule> ...");
      Value* v = &t->value[t->nvalue];
      if ((v->cheat = cheat_index(t, f[1])) < 0) BAD("value for an unknown cheat");
      static const char* const TN[] = { "u8", "u16", "i32", "u32", "f32" };
      v->type = -1; for (int k = 0; k < 5; k++) if (!strcmp(f[2], TN[k])) v->type = k;
      if (v->type < 0) BAD("type is u8 u16 i32 u32 f32");
      if (!parse_addr(f[3], &v->at)) BAD("bad address");
      int k = 5;
      if (!strcmp(f[4], "hold")) { v->rule = R_HOLD; if (nf < 6 || !parse_num(f[5], &v->num)) BAD("hold <number>"); k = 6; }
      else if (!strcmp(f[4], "keep")) v->rule = R_KEEP;
      else if (!strcmp(f[4], "times")) {      /* times <number>|pick: a setting of the game, multiplied while the cheat is on */
        v->rule = R_TIMES; if (nf < 6) BAD("times <number>|pick");
        if (!strcmp(f[5], "pick")) { if (!t->cheat[v->cheat].pick) BAD("times pick on a toggle cheat"); v->num = -1; }
        else if (!parse_num(f[5], &v->num) || v->num < 0) BAD("times <number>|pick");
        k = 6; }
      else if (!strcmp(f[4], "flag")) { v->rule = R_FLAG; if (v->type != T_U8) BAD("flag is for a u8"); }
      else if (!strcmp(f[4], "unflag")) { v->rule = R_UNFLAG; if (v->type != T_U8) BAD("unflag is for a u8"); }
      else if (!strcmp(f[4], "fill")) { v->rule = R_FILL; if (nf < 6 || !parse_addr(f[5], &v->other)) BAD("fill <address>"); k = 6; }
      else if (!strcmp(f[4], "bits")) {   /* bits <mask>: those bits are set, every other bit stays as the game has it (unlock flags) */
        v->rule = R_BITS; if (nf < 6 || !parse_num(f[5], &v->num) || v->type == 4 || v->num < 1 || v->num > 4294967295.0) BAD("bits <mask> (not for f32)"); k = 6; }
      else BAD("rule is hold, keep, fill or bits");
      if (k < nf && !strcmp(f[k], "range")) {
        if (nf - k < 3 || !parse_num(f[k + 1], &v->lo) || !parse_num(f[k + 2], &v->hi) || v->lo > v->hi) BAD("range <lo> <hi>");
        v->ranged = 1; k += 3;
      }
      if (k < nf && !strcmp(f[k], "when")) {
        if (nf - k < 4 || !parse_addr(f[k + 1], &v->when_at) || !parse_num(f[k + 3], &v->when_num)) BAD("when <address> <lt|gt|eq|ne> <number>");
        v->when_op = !strcmp(f[k + 2], "eq") ? OP_EQ : !strcmp(f[k + 2], "ne") ? OP_NE : !strcmp(f[k + 2], "lt") ? OP_LT : !strcmp(f[k + 2], "gt") ? OP_GT : OP_NONE;
        if (v->when_op == OP_NONE) BAD("when <address> <lt|gt|eq|ne> <number>");
        k += 4;
      }
      if (k < nf && !strcmp(f[k], "is")) {
        Addr w;
        if (nf - k < 3 || !parse_addr(f[k + 1], &v->guard_at) || !parse_addr(f[k + 2], &w) || w.kind != A_ABS) BAD("is <address> <module>+<hex>");
        v->guard_word = w.off[0]; v->guarded = 1; k += 3;
      }
      if (k != nf) BAD("after the rule: [range <lo> <hi>] [when <address> <op> <number>] [is <address> <module>+<hex>]");
      t->nvalue++;
    } else if (!strcmp(f[0], "site")) {
      if ((nf != 7 && nf != 11) || t->nsite >= CH_SITES || strcmp(f[4], "set")) BAD("site <id> <module> <offset> set <reg> <number|pick|reg> [if <reg> <op> <number>]");
      Site* s = &t->site[t->nsite];
      if ((s->cheat = cheat_index(t, f[1])) < 0) BAD("site for an unknown cheat");
      u64 base = mod_base(f[2]); char* end; u64 off = strtoull(f[3], &end, 16);
      if (!base || *end) BAD("site module or offset");
      s->pc = base + off;
      if (!parse_reg(f[5], &s->rk, &s->rn)) BAD("site register");
      if (!strcmp(f[6], "pick")) { s->src = SRC_PICK; if (!t->cheat[s->cheat].pick) BAD("pick on a toggle cheat"); }
      else if (parse_reg(f[6], &s->srk, &s->srn)) s->src = SRC_REG;
      else if (parse_num(f[6], &s->num)) s->src = SRC_NUM;
      else if (parse_addr(f[6], &s->sa)) s->src = SRC_ADDR;
      else BAD("site source");
      if (nf == 11) {
        static const char* const ON[] = { "", "eq", "ne", "lt", "gt" };
        if (strcmp(f[7], "if")) BAD("if <reg> <op> <number>");
        for (int k = 1; k < 5; k++) if (!strcmp(f[9], ON[k])) s->op = k;
        if (!s->op) BAD("op is eq ne lt gt");
        if (f[8][0] == '[') {      /* [x19>1c10>0]: the 64-bit word at [[x19 + 0x1c10] + 0], against <module>+<hex> */
          char reg[8]; const char* q = strchr(f[8], '>'); size_t rl = q ? (size_t)(q - f[8] - 1) : 0; Addr w;
          size_t L = strlen(f[8]);
          if (!q || rl == 0 || rl >= sizeof reg || f[8][L - 1] != ']') BAD("if [<reg>><hex>...] eq|ne <module>+<hex>");
          memcpy(reg, f[8] + 1, rl); reg[rl] = 0;
          if (!parse_reg(reg, &s->ork, &s->orn) || s->ork != REG_X) BAD("the register of a memory test is x0..x30");
          const char* p2 = q + 1;
          while (s->on < 4) {
            char* end; u64 v = strtoull(p2, &end, 16); if (end == p2) BAD("offset of a memory test");
            s->ooff[s->on++] = v;
            if (*end == '>') { p2 = end + 1; continue; }
            if (*end != ']' || end[1]) BAD("offset of a memory test");
            break;
          }
          if (s->op != OP_EQ && s->op != OP_NE) BAD("a memory test is eq or ne");
          if (!parse_addr(f[10], &w) || w.kind != A_ABS) BAD("a memory test compares with <module>+<hex>");
          s->oword = w.off[0]; s->omem = 1;
        } else if (!parse_reg(f[8], &s->ork, &s->orn) || !parse_num(f[10], &s->onum)) BAD("if <reg> <op> <number>");
      }
      t->nsite++;
    } else if (!strcmp(f[0], "kept")) {
      if ((nf != 7 && nf != 8) || t->nkept >= CH_KEPT) BAD("kept <id> <address> <module>+<hex> <vector offset> <stride> <lock offset> [all]");
      Kept* k = &t->kept[t->nkept]; Addr w; char* end;
      if ((k->cheat = cheat_index(t, f[1])) < 0 || t->cheat[k->cheat].pick) BAD("kept for an unknown cheat (or a pick)");
      if (!parse_addr(f[2], &k->at) || !parse_addr(f[3], &w) || w.kind != A_ABS) BAD("kept address");
      k->cls = w.off[0];
      k->vec = strtoull(f[4], &end, 16); if (*end || k->vec > 0x10000) BAD("kept vector offset");
      k->stride = strtoull(f[5], &end, 16); if (*end || k->stride < 8 || k->stride > 0x1000) BAD("kept stride");
      k->lock = strtoull(f[6], &end, 16); if (*end || k->lock > 0x10000) BAD("kept lock offset");
      if (nf == 8) { if (!strcmp(f[7], "all")) k->all = 1; else if (!strcmp(f[7], "every")) k->every = 1; else BAD("kept: the last word can only be all or every"); }
      t->nkept++;
    } else if (!strcmp(f[0], "records")) {
      if (nf < 8 || nf > 8 + CH_PREFIX - 1 || t->nrec >= CH_RECS) BAD("records <id> <address> <stride> <module>+<hex> <name pointer offset> <name text offset> <prefix> [!<prefix> ...]");
      Records* r = &t->rec[t->nrec]; Addr w; char* end;
      if ((r->cheat = cheat_index(t, f[1])) < 0) BAD("records for an unknown cheat");
      if (!parse_addr(f[2], &r->at) || !parse_addr(f[4], &w) || w.kind != A_ABS) BAD("records address");
      r->word = w.off[0];
      r->stride = strtoull(f[3], &end, 16); if (*end || r->stride < 0x18 || r->stride > 0x10000) BAD("records stride");
      r->name_ptr = strtoull(f[5], &end, 16); if (*end || r->name_ptr + 8 > r->stride) BAD("records name pointer offset");
      r->name_text = strtoull(f[6], &end, 16); if (*end || r->name_text > 0x1000) BAD("records name text offset");
      for (int k = 7; k < nf; k++) {
        const char* px = f[k]; int neg = px[0] == '!'; if (neg) px++;
        if (!*px || strlen(px) >= CH_NAME) BAD("records prefix");
        snprintf(r->prefix[r->nprefix], CH_NAME, "%s", px); r->neg[r->nprefix++] = (u8)neg;
      }
      if (r->neg[0]) BAD("the first prefix says which records, it cannot be a !prefix");
      t->nrec++;
    } else if (!strcmp(f[0], "recset")) {
      if (nf != 5 || !t->nrec) BAD("recset <id> <type> <hex offset> <number|pick>, after its records line");
      Records* r = &t->rec[t->nrec - 1]; char* end;
      if (cheat_index(t, f[1]) != r->cheat || r->nset >= CH_RECSETS) BAD("recset must follow the records line of the same cheat (at most 6)");
      RecSet* q = &r->set[r->nset];
      static const char* const TN[] = { "u8", "u16", "i32", "u32" };
      q->type = -1; for (int k = 0; k < 4; k++) if (!strcmp(f[2], TN[k])) q->type = k;
      if (q->type < 0) BAD("recset type is u8 u16 i32 u32");
      q->off = strtoull(f[3], &end, 16); if (*end || q->off + (u64)tsize(q->type) > r->stride) BAD("recset offset");
      if (!strncmp(f[4], "pick", 4)) {       /* pick = the chosen value; pick:lo16 / pick:hi16 = its low / high 16 bits */
        q->pick = !f[4][4] ? 1 : !strcmp(f[4] + 4, ":lo16") ? 2 : !strcmp(f[4] + 4, ":hi16") ? 3 : 0;
        if (!q->pick || !t->cheat[r->cheat].pick) BAD("recset pick, pick:lo16 or pick:hi16, on a pick cheat"); }
      else if (!parse_num(f[4], &q->num)) BAD("recset value");
      r->nset++;
    } else BAD("unknown keyword");
#undef BAD
  }
  if (!built) { LOG("cheats: the table names no build; no cheats\n"); return 0; }
  { /* the last row of the page: every switch off in one go (when there is a switch) */
    int sw = 0; for (int i = 0; i < t->ncheat; i++) sw |= !t->cheat[i].head && !t->cheat[i].give && !t->cheat[i].menu;
    if (sw && t->ncheat < CH_MAX) { Cheat* c = &t->cheat[t->ncheat]; snprintf(c->id, sizeof c->id, "__alloff"); snprintf(c->label, sizeof c->label, "Turn all off"); c->alloff = 1; t->ncheat++; }
  }
  t->ok = 1;
  return 1;
}

/* ini cheat_on -> g_state, against the table's ids */
static void apply_wanted(const Table* t){
  for (int i = 0; i < CH_MAX; i++) g_state[i] = 0;
  char buf[sizeof g_want_on]; snprintf(buf, sizeof buf, "%s", g_want_on);
  for (char* tok = strtok(buf, ", "); tok; tok = strtok(0, ", ")) {
    char* col = strchr(tok, ':'); if (col) *col = 0;
    int i = cheat_index(t, tok); if (i < 0) continue;
    const Cheat* c = &t->cheat[i];
    if (!c->pick) { g_state[i] = 1; continue; }
    if (!col) continue;
    long long v = atoll(col + 1);
    for (int k = 0; k < c->npick; k++) if (c->pv[k] == v) g_state[i] = k + 1;
  }
}
static int give_pending(void);
static void sites_switch(const Table* t){
  int any = 0;
  for (int i = 0; t && t->ok && i < t->nsite; i++) if (g_state[t->site[i].cheat]) any = 1;
  if (t && t->ok && give_pending()) any = 1;
  static int last = -1;
  if (any != last) { last = any; patch_set("cheats", any); }
}
static int rec_find(Records* r);
static void records_frame(Table* t);
static void kept_frame(Table* t);
static void rec_write(const Table* t, Records* r, int st);
static u64 mtime_of(const char* p){
  struct stat st;
  return stat(p, &st) ? 0 : (u64)st.st_mtime * 1000000000ull + (u64)st.st_mtim.tv_nsec;
}
static void load(void){
  FILE* f = fopen(g_path, "rb");
  if (!f) { if (g_tab) LOG("cheats: %s is gone; no cheats\n", g_path); g_tab = 0; sites_switch(0); return; }
  static char text[262144];
  size_t n = fread(text, 1, sizeof text - 1, f); fclose(f); text[n] = 0;
  Table* t = calloc(1, sizeof *t);
  if (!t) return;
  { Table* old = g_tab;   /* (the presenting thread: the same one that writes records) what the old table wrote goes back first */
    for (int i = 0; old && i < old->nrec; i++) if (old->rec[i].applied && rec_find(&old->rec[i])) rec_write(old, &old->rec[i], 0); }
  if (!parse(t, text)) { free(t); g_tab = 0; sites_switch(0); return; }
  apply_wanted(t);
  g_tab = t;
  sites_switch(t);
  LOG("cheats: %d cheats (%d values, %d site actions, %d record tables) from %s\n", t->ncheat, t->nvalue, t->nsite, t->nrec, g_path);
}

/* ------------------------------------------------------------------ main.c */
void cheats_ini(const char* k, const char* v){
  if (!strcmp(k, "cheats")) g_want_master = atoi(v) != 0;
  else if (!strcmp(k, "cheat_on")) {
    snprintf(g_want_on, sizeof g_want_on, "%s", v);
    Table* t = g_tab; if (g_master && t) { apply_wanted(t); sites_switch(t); }
  }
}
static int flag_mark(Table* t, Value* v, int how);
static Table* g_clean_tab;   /* cheats=0: a table read only for its `unflag` rows; no other part of the engine sees it */
#include "cheats_launch.h"
/* a cheat that is an edit of the save file (`launch` on its row): made here, at the start, before any game code runs, while its
   row is On in the ini. Mario Kart World's `unlock` with <data>/unlock.tsv is the one there is. */
static void launch_edits(void){
  Table* t = g_tab; if (!t || !t->ok) return;
  for (int i = 0; i < t->ncheat; i++) {
    const Cheat* c = &t->cheat[i];
    if (!c->launch || !g_state[i] || strcmp(c->id, "unlock")) continue;
    char tab[GAME_PATHS_N + 16], msg[400]; snprintf(tab, sizeof tab, "%sunlock.tsv", g_gp.data);
    if (access(tab, R_OK)) { LOG("cheats: unlock: no unlock.tsv in the data folder; nothing done\n"); continue; }
    int r = cl_mkw_unlock(g_gp.save, g_gp.data, tab, msg, sizeof msg);
    if (msg[0]) LOG("cheats: %s\n", msg); else if (!r) LOG("cheats: unlock: nothing to add (or no save yet)\n");
  }
}
/* after the module is loaded (its bases are known) and patches_init */
void cheats_init(void){
  g_master = g_want_master;
  snprintf(g_path, sizeof g_path, "%scheats.tsv", g_gp.data);
  if (!g_master) {   /* cheats=0: only the clean-up of a switch an earlier build left in the save (`unflag` rows with their file) */
    FILE* f = fopen(g_path, "rb"); if (!f) return;
    static char text[262144]; size_t n = fread(text, 1, sizeof text - 1, f); fclose(f); text[n] = 0;
    Table* t = calloc(1, sizeof *t); if (!t) return;
    int any = 0;
    if (parse(t, text)) for (int i = 0; i < t->nvalue; i++) if (t->value[i].rule == R_UNFLAG && flag_mark(t, &t->value[i], 0)) any = 1;
    if (any) { g_clean_tab = t; LOG("cheats: off (ini cheats=0); only the clean-up of an earlier cheat's switch runs\n"); } else free(t);
    return;
  }
  LOG("cheats: on (ini cheats=1)\n");
  g_mtime = mtime_of(g_path);
  load();
  launch_edits();
}

/* ------------------------------------------------------------------ once a frame (the game's presenting thread) */
/* The first time any cheat is on or gives something, a mark is left in the game's data folder: tools/prelaunch.py keeps the
   no-cheats snapshot (the save of the last start before this) for good from then on. */
/* ------------------------------------------------------------------ the first cheat of a game: the no-cheats snapshot
   Before the first cheat ever goes on (no <data>/cheats-used yet) the menu asks once, and on "Turn on" the save folder is copied to
   <snapshots>/before-cheats-<time> (tools/prelaunch.py lists it first in the Saves as "No-cheats snapshot" and never prunes it).
   The game is held by the menu while this runs, so it starts no new save; the copy is still compared with the save afterwards and
   made again if they differ. No verified copy = the cheat does not go on. Layout 1 only (this PC); in layout 2 the copy made at the
   game's start by prelaunch.py is what there is. */
extern char** environ;
static int g_used = -1;          /* -1 not looked yet; 1 = a cheat was used in this game before (or just now) */
static int used_before(void){
  if (g_used < 0) { char p[GAME_PATHS_N + 32]; snprintf(p, sizeof p, "%scheats-used", g_gp.data); g_used = access(p, F_OK) == 0; }
  return g_used;
}
static int same_tree(const char* a, const char* b, int depth){
  DIR* d = opendir(a); if (!d || depth > 12) { if (d) closedir(d); return 0; }
  struct dirent* e; int ok = 1;
  while (ok && (e = readdir(d))) {
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    char pa[2 * GAME_PATHS_N], pb[2 * GAME_PATHS_N]; struct stat sa, sb;
    snprintf(pa, sizeof pa, "%s/%s", a, e->d_name); snprintf(pb, sizeof pb, "%s/%s", b, e->d_name);
    if (lstat(pa, &sa) || lstat(pb, &sb)) { ok = 0; break; }
    if (S_ISDIR(sa.st_mode)) ok = S_ISDIR(sb.st_mode) && same_tree(pa, pb, depth + 1);
    else if (S_ISREG(sa.st_mode)) {
      if (!S_ISREG(sb.st_mode) || sa.st_size != sb.st_size) { ok = 0; break; }
      FILE* fa = fopen(pa, "rb"); FILE* fb = fopen(pb, "rb"); static char ba[65536], bb[65536]; size_t n;
      if (!fa || !fb) ok = 0;
      while (ok && (n = fread(ba, 1, sizeof ba, fa)) > 0) if (fread(bb, 1, n, fb) != n || memcmp(ba, bb, n)) ok = 0;
      if (fa) fclose(fa);
      if (fb) fclose(fb);
    }
  }
  closedir(d);
  return ok;
}
static u64 newest_in(const char* dir, int depth){
  DIR* d = opendir(dir); if (!d || depth > 12) { if (d) closedir(d); return 0; }
  struct dirent* e; u64 best = 0;
  while ((e = readdir(d))) {
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    char p[2 * GAME_PATHS_N]; struct stat st; snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
    if (lstat(p, &st)) continue;
    u64 m = S_ISDIR(st.st_mode) ? newest_in(p, depth + 1) : S_ISREG(st.st_mode) ? (u64)st.st_mtime : 0;
    if (m > best) best = m;
  }
  closedir(d);
  return best;
}
/* "today at 3:12 PM" / "Dec 22 at 3:12 PM" of the newest file of the save; "" when there is no save yet */
static const char* last_save_text(void){
  static char out[64]; char save[GAME_PATHS_N]; snprintf(save, sizeof save, "%s", g_gp.save);
  size_t n = strlen(save); if (n && save[n - 1] == '/') save[n - 1] = 0;
  time_t m = (time_t)newest_in(save, 0), now = time(NULL); out[0] = 0;
  if (!m) return out;
  struct tm a, b; localtime_r(&m, &a); localtime_r(&now, &b);
  char clock[24]; int h = a.tm_hour % 12; if (!h) h = 12;
  snprintf(clock, sizeof clock, "%d:%02d %s", h, a.tm_min, a.tm_hour < 12 ? "AM" : "PM");
  if (a.tm_year == b.tm_year && a.tm_yday == b.tm_yday) snprintf(out, sizeof out, "today at %s", clock);
  else { char day[24]; strftime(day, sizeof day, "%b %e", &a); snprintf(out, sizeof out, "%s at %s", day, clock); }
  return out;
}
/* -> 1 a verified copy exists now (or there is no save to copy, or layout 2: prelaunch's copy stands), 0 it could not be made */
static int no_cheats_snapshot(void){
  if (g_gp.layout != 1) return 1;
  char save[GAME_PATHS_N], snaps[GAME_PATHS_N + 32], dst[GAME_PATHS_N + 96];
  snprintf(save, sizeof save, "%s", g_gp.save);
  size_t n = strlen(save); if (n && save[n - 1] == '/') save[--n] = 0;
  if (!newest_in(save, 0)) return 1;                       /* nothing saved yet: nothing to keep */
  char* slash = strrchr(save, '/'); if (!slash) return 0;
  snprintf(snaps, sizeof snaps, "%.*s/save-snapshots", (int)(slash - save), save);
  mkdir(snaps, 0755);
  for (int tries = 0; tries < 3; tries++) {
    time_t now = time(NULL); struct tm tm; localtime_r(&now, &tm); char stamp[32]; strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &tm);
    snprintf(dst, sizeof dst, "%s/before-cheats-%s", snaps, stamp);
    if (access(dst, F_OK) == 0) { sleep(1); continue; }
    char* argv[] = { "cp", "-a", "--reflink=auto", save, dst, NULL }; pid_t pid; int st = -1;
    if (posix_spawnp(&pid, "cp", NULL, NULL, argv, environ) || waitpid(pid, &st, 0) != pid || !WIFEXITED(st) || WEXITSTATUS(st)) { LOG("cheats: the no-cheats snapshot could not be copied (try %d)\n", tries + 1); sleep(1); continue; }
    if (same_tree(save, dst, 0) && same_tree(dst, save, 0)) { LOG("cheats: no-cheats snapshot kept as %s\n", dst); return 1; }
    LOG("cheats: the no-cheats snapshot differs from the save (the game was writing?), again\n");
    sleep(1);
  }
  return 0;
}
int cheats_any_on(void);
static void used_mark(void){
  static int done;
  if (done) return;
  done = 1; g_used = 1;
  char p[GAME_PATHS_N + 32]; snprintf(p, sizeof p, "%scheats-used", g_gp.data);
  FILE* f = fopen(p, "a"); if (f) fclose(f);
}
/* the file <data>/cheats-flag-<cheat id>: this cheat has set a switch of the game. how: 0 is it there, 1 make it */
static int flag_mark(Table* t, Value* v, int how){
  char p[GAME_PATHS_N + 32 + CH_NAME]; snprintf(p, sizeof p, "%scheats-flag-%s", g_gp.data, t->cheat[v->cheat].id);
  if (how > 0) { FILE* f = fopen(p, "a"); if (f) fclose(f); return f != NULL; }
  FILE* f = fopen(p, "r"); if (f) fclose(f); return f != NULL;
}
/* the newest change time of a file in <save>user/ (one level: Z-A's save is user/main) */
static u64 save_mtime(void){
  char d[GAME_PATHS_N + 16]; snprintf(d, sizeof d, "%suser", g_gp.save);
  DIR* dir = opendir(d); if (!dir) return 0;
  u64 best = 0; struct dirent* e;
  while ((e = readdir(dir))) {
    if (e->d_name[0] == '.') continue;
    char p[GAME_PATHS_N + 300]; snprintf(p, sizeof p, "%s/%s", d, e->d_name);
    u64 m = mtime_of(p); if (m > best) best = m;
  }
  closedir(dir); return best;
}
/* `unflag` rows (see the top of the file). kept: 0 not looked yet, 1 the file is there, 2 nothing to do in this run,
   3 our 1 was taken back: waiting for the game to write its save with the 0 in it, then the file goes.
   The save's change time is first taken 10 s AFTER the take-back (a save being written at that moment still holds the 1). */
static void unflag_frame(Table* t){
  static u64 ticks; ticks++;
  for (int i = 0; i < t->nvalue; i++) {
    Value* v = &t->value[i];
    if (v->rule != R_UNFLAG || v->kept == 2) continue;
    if (v->kept == 0) { v->kept = flag_mark(t, v, 0) ? 1 : 2; if (v->kept == 2) continue; LOG("cheats: %s: an earlier build left a switch of the game on; it is taken back when seen\n", t->cheat[v->cheat].id); }
    if (v->kept == 1 && (ticks & 7)) continue;
    u64 a = resolve(&v->at); double now;
    if (!a || !val_r(a, v->type, &now)) continue;
    if (v->kept == 1) { if (now == 1) { val_w(a, v->type, 0); v->kept = 3; v->un_tick = ticks; v->un_mtime = 0; LOG("cheats: %s: the switch was on (from the save); off again\n", t->cheat[v->cheat].id); } continue; }
    /* kept == 3 */
    if (now == 1) { v->kept = 2; continue; }     /* the game set it itself (a scripted catch): not ours; the file stays for the next run */
    if (ticks - v->un_tick < 600 || (ticks % 120)) continue;
    u64 m = save_mtime();
    if (!v->un_mtime) { v->un_mtime = m ? m : 1; continue; }
    if (m > v->un_mtime) {
      char p[GAME_PATHS_N + 32 + CH_NAME]; snprintf(p, sizeof p, "%scheats-flag-%s", g_gp.data, t->cheat[v->cheat].id);
      remove(p); v->kept = 2; LOG("cheats: %s: the game saved with the switch off; nothing is left of it\n", t->cheat[v->cheat].id);
    }
  }
}
void cheats_frame(void){
  if (!g_master) { if (g_clean_tab) unflag_frame(g_clean_tab); return; }
  if (cheats_any_on()) used_mark();
  if (++g_ticks % 120 == 0) { u64 m = mtime_of(g_path); if (m != g_mtime) { g_mtime = m; load(); } }
  Table* t = g_tab;
  if (!t || !t->ok) return;
  unflag_frame(t);
  for (int i = 0; i < t->nvalue; i++) {
    Value* v = &t->value[i];
    if (v->rule == R_UNFLAG) continue;
    if (!g_state[v->cheat]) {
      if (v->rule == R_FLAG) {   /* a switch of the game this cheat set: off again with the cheat. The game can keep such a switch in its SAVE
                                    (Z-A does, seen 12-23 flag3), so "we set it" is a file beside the save data and outlives the run. It is never
                                    removed: when the 1 reaches the save file, or leaves it, cannot be known here (a save loads after the start,
                                    the player saves when they like). From the first use on, with the cheat off, the FIRST 1 seen in a run is
                                    taken back (the one a save brings, or ours of this run) and no later one: the game sets this switch itself
                                    for its scripted catches. */
        if (v->kept == 0) v->kept = flag_mark(t, v, 0) ? 1 : 2;
        if (v->kept == 1) { u64 a0 = resolve(&v->at); double n0; if (a0 && val_r(a0, v->type, &n0) && n0 == 1) { val_w(a0, v->type, 0); v->kept = 3; } }
      }
      if (v->rule == R_TIMES && v->keep_set) { u64 a0 = resolve(&v->at); if (a0 && a0 == v->keep_of) val_w(a0, v->type, v->kept); }   /* the game's own number is back */
      v->keep_set = 0; continue;
    }
    if (v->guarded) { u64 g = resolve(&v->guard_at), w = 0; if (!g || !mem_r(g, &w, 8) || w != v->guard_word) continue; }
    if (v->when_op) { u64 wa = resolve(&v->when_at); double wv; if (!wa || !val_r(wa, T_I32, &wv)) continue;
      if (!(v->when_op == OP_EQ ? wv == v->when_num : v->when_op == OP_NE ? wv != v->when_num : v->when_op == OP_LT ? wv < v->when_num : wv > v->when_num)) continue; }
    u64 a = resolve(&v->at); double now;
    if (!a || !val_r(a, v->type, &now)) continue;
    if (v->rule == R_TIMES) {   /* range = where the game's own number must be when it is taken; outside it nothing is done (a table read
                                   again while the number is multiplied would otherwise multiply it twice) */
      if (!v->keep_set || v->keep_of != a) { if (v->ranged && !(now >= v->lo && now <= v->hi)) continue; v->keep_set = 1; v->keep_of = a; v->kept = now; }
      const Cheat* c = &t->cheat[v->cheat];
      double f = v->num >= 0 ? v->num : (g_state[v->cheat] >= 1 && g_state[v->cheat] <= c->npick ? (double)c->pv[g_state[v->cheat] - 1] : 1.0);
      double want = v->kept * f; if (v->type != T_F32) want = (double)(long long)want;
      if (now != (v->type == T_F32 ? (double)(float)want : want)) val_w(a, v->type, want);
      continue;
    }
    if (v->ranged && !(now >= v->lo && now <= v->hi)) continue;
    if (v->rule == R_HOLD) { if (now != v->num) val_w(a, v->type, v->num); }
    else if (v->rule == R_FLAG) { if (now == 0) { val_w(a, v->type, 1); if (v->kept != 1) { flag_mark(t, v, 1); v->kept = 1; } } }   /* only a 0 is made 1 (and taken back at off); a 1 the game set itself is not ours */
    else if (v->rule == R_BITS) { u32 m = (u32)v->num, w = (u32)(long long)now; if ((w & m) != m) val_w(a, v->type, (double)(v->type == 2 ? (long long)(int)(w | m) : (long long)(w | m))); }
    else if (v->rule == R_KEEP) {
      if (!v->keep_set || v->keep_of != a) { v->keep_set = 1; v->keep_of = a; v->kept = now; }
      if (now > v->kept) v->kept = now; else if (now < v->kept) val_w(a, v->type, v->kept);
    } else {
      u64 b = resolve(&v->other); double top;
      if (b && val_r(b, v->type, &top) && now < top && (!v->ranged || (top >= v->lo && top <= v->hi))) val_w(a, v->type, top);
    }
  }
  records_frame(t);
  kept_frame(t);
}

/* ------------------------------------------------------------------ kept lists (`kept` lines; looked at twice a second)
   KEPT_SETTLE: a row that is already on (or off with its file there) when the run starts acts only after the list has been
   seen that many checks in a row: the game fills it when the save is loaded. A switch made in the menu acts at once. */
enum { KEPT_SETTLE = 20 };
static char g_notice[96];   /* what the last choice did, for the menu's toast */
static void row_set(int i, int st);
static void kept_path(const Table* t, const Kept* k, char* p, size_t n){ snprintf(p, n, "%scheats-kept-%s", g_gp.data, t->cheat[k->cheat].id); }
static int kept_file_read(const Table* t, Kept* k){
  char p[GAME_PATHS_N + 32 + CH_NAME], line[64]; kept_path(t, k, p, sizeof p);
  FILE* f = fopen(p, "r"); if (!f) return 0;
  k->nset = 0;
  while (k->nset < CH_KEPT_N && fgets(line, sizeof line, f)) { char* end; u64 v = strtoull(line, &end, 16); if (end != line) k->set[k->nset++] = v; }
  fclose(f); return 1;
}
static int kept_file_write(const Table* t, const Kept* k){
  char p[GAME_PATHS_N + 32 + CH_NAME], tmp[GAME_PATHS_N + 40 + CH_NAME]; kept_path(t, k, p, sizeof p); snprintf(tmp, sizeof tmp, "%s.tmp", p);
  FILE* f = fopen(tmp, "w"); if (!f) return 0;
  for (int i = 0; i < k->nset; i++) fprintf(f, "%016llx\n", (unsigned long long)k->set[i]);
  if (fclose(f)) { remove(tmp); return 0; }
  return rename(tmp, p) == 0;
}
/* the list as it is now: its owner, where it begins, how many entries. 0 = not there or not as expected (nothing is touched) */
static int kept_list(const Kept* k, u64* owner, u64* begin, int* n){
  u64 m = resolve(&k->at), w = 0, b = 0, e = 0, cap = 0;
  if (!m || !mem_r(m, &w, 8) || w != k->cls) return 0;
  if (!mem_r(m + k->vec, &b, 8) || !mem_r(m + k->vec + 8, &e, 8) || !mem_r(m + k->vec + 16, &cap, 8)) return 0;
  if (e < b || cap < e || (e - b) % k->stride || (e - b) / k->stride > CH_KEPT_N) return 0;
  if (e > b && (!b || !guest_span_writable(b, e - b, 1))) return 0;
  *owner = m; *begin = b; *n = (int)((e - b) / k->stride); return 1;
}
/* takes out every entry whose name is not in keep[0..nkeep) (nkeep 0 = all of them). Returns how many went, -1 = not now
   (the game is working on the list, or it changed under us). The entries that stay keep their order. */
static int kept_remove(const Kept* k, const u64* keep, int nkeep){
  u64 m, b; int n; u8 lk = 0;
  if (!kept_list(k, &m, &b, &n)) return -1;
  if (!mem_r(m + k->lock, &lk, 1) || lk != 0x5f) return -1;
  static u8 buf[CH_KEPT_N * 0x100]; if (k->stride > 0x100) return -1;
  int out = 0;
  for (int i = 0; i < n; i++) {
    u8 e[0x100]; u64 name; if (!mem_r(b + (u64)i * k->stride, e, (int)k->stride)) return -1;
    memcpy(&name, e, 8);
    int stay = 0; for (int j = 0; j < nkeep; j++) if (keep[j] == name) stay = 1;
    if (stay) memcpy(buf + (size_t)out++ * k->stride, e, k->stride);
  }
  if (out == n) return 0;
  u64 b2 = 0, e2 = 0;   /* the same list still, the lock still idle: then the entries that stay, then the new end */
  if (!mem_r(m + k->vec, &b2, 8) || !mem_r(m + k->vec + 8, &e2, 8) || b2 != b || e2 != b + (u64)n * k->stride) return -1;
  if (!mem_r(m + k->lock, &lk, 1) || lk != 0x5f) return -1;
  if (out && !mem_w(b, buf, (int)((size_t)out * k->stride))) return -1;
  u64 ne = b + (u64)out * k->stride;
  if (!mem_w(m + k->vec + 8, &ne, 8)) return -1;
  return n - out;
}
static void kept_mark_on(Table* t, int i){
  for (int q = 0; q < t->nkept; q++) { Kept* kp = &t->kept[q];
    if (kp->cheat == i && kp->every && !kp->have) { kp->nset = 0; if (kept_file_write(t, kp)) { kp->loaded = 1; kp->have = 1; kp->was_on = 1; } } }
}
static void kept_frame(Table* t){
  if (g_ticks % 30) return;
  for (int i = 0; i < t->nkept; i++) {
    Kept* k = &t->kept[i]; int st = g_state[k->cheat]; const char* label = t->cheat[k->cheat].label;
    u64 m, b; int n = 0, there = kept_list(k, &m, &b, &n);
    k->seen = there ? k->seen + 1 : 0;
    if (there && !k->said) { k->said = 1; LOG("cheats: %s: the game's kept list is there, %d in it\n", label, n); }
    if (k->all) {
      if (st && there) {
        int r = kept_remove(k, NULL, 0); if (r < 0) continue;
        LOG("cheats: %s: %d taken out of the game's kept list\n", label, r);
        if (r > 1) snprintf(g_notice, sizeof g_notice, "%d kept shiny Pokemon let go", r);
        else snprintf(g_notice, sizeof g_notice, "%s", r ? "1 kept shiny Pokemon let go" : "The game was not keeping any");
        row_set(k->cheat, 0);
      }
      continue;
    }
    if (!k->loaded) { k->loaded = 1; k->have = kept_file_read(t, k); if (k->have) LOG("cheats: %s: %d names of an earlier run are remembered\n", label, k->nset); }
    if (st) {
      if (!k->have && there && (k->saw_off || k->seen >= KEPT_SETTLE)) {
        u64 name; k->nset = 0;
        if (!k->every) for (int j = 0; j < n; j++) if (mem_r(b + (u64)j * k->stride, &name, 8)) k->set[k->nset++] = name;
        if (kept_file_write(t, k)) { k->have = 1; LOG("cheats: %s: on; the %d the game already kept are remembered\n", label, k->nset); }
      }
      k->was_on = 1; k->saw_off = 0;
    } else {
      if (k->have && there && (k->was_on || k->seen >= KEPT_SETTLE)) {
        int r = kept_remove(k, k->set, k->every ? 0 : k->nset);
        if (r >= 0) {
          char p[GAME_PATHS_N + 32 + CH_NAME]; kept_path(t, k, p, sizeof p); remove(p); k->have = 0;
          LOG("cheats: %s: off; %d it made were taken out of the game's kept list, %d from before stay\n", label, r, n - r);
          k->was_on = 0;
        }
      } else if (!k->have) k->was_on = 0;
      k->saw_off = 1;
    }
  }
}

/* ------------------------------------------------------------------ record tables (once a frame, after the values)
   The array is found again every time something is to be written and every 2 s while a cheat holds it (the game may have loaded
   the table anew). Originals are taken once per array; off = they go back. Anything that does not check out: nothing is written. */
static int rec_ok(const Records* r, u64 a){
  u64 w = 0, self = 0;
  return mem_r(a, &w, 8) && w == r->word && mem_r(a + 0x10, &self, 8) && self == a;
}
static int rec_named(const Records* r, u64 a){
  u64 p = 0; char name[CH_NAME + 1];
  if (!mem_r(a + r->name_ptr, &p, 8) || !p || !mem_r(p + r->name_text, name, CH_NAME)) return 0;
  name[CH_NAME] = 0;
  if (strncmp(name, r->prefix[0], strlen(r->prefix[0]))) return 0;
  for (int k = 1; k < r->nprefix; k++) {
    int m = !strncmp(name, r->prefix[k], strlen(r->prefix[k]));
    if (r->neg[k] ? m : 0) return 0;
  }
  return 1;
}
static void rec_forget(Records* r){ free(r->hit); free(r->orig); r->hit = 0; r->orig = 0; r->first = 0; r->count = 0; r->applied = 0; }
static int rec_find(Records* r){
  u64 a = resolve(&r->at), any = 0;
  if (r->at.kind == A_CHAIN || r->at.kind == A_ABS) { if (!a || !mem_r(a, &any, 8)) return 0; a = any; }   /* the address holds a record's address */
  if (!a || !rec_ok(r, a)) return 0;
  int back = 0; while (back < CH_REC_MAX && rec_ok(r, a - r->stride)) { a -= r->stride; back++; }
  int n = 0; while (n < CH_REC_MAX && rec_ok(r, a + (u64)n * r->stride)) n++;
  if (r->first == a && r->count == n && r->hit) return 1;
  rec_forget(r);
  r->hit = calloc((size_t)n, 1); r->orig = calloc((size_t)n * CH_RECSETS, sizeof(double));
  if (!r->hit || !r->orig) { rec_forget(r); return 0; }
  int named = 0;
  for (int i = 0; i < n; i++) {
    u64 x = a + (u64)i * r->stride;
    if (!rec_named(r, x)) continue;
    int good = 1;
    for (int k = 0; k < r->nset; k++) if (!val_r(x + r->set[k].off, r->set[k].type == 0 ? T_U8 : r->set[k].type == 1 ? T_U16 : r->set[k].type == 2 ? T_I32 : T_U32, &r->orig[i * CH_RECSETS + k])) good = 0;
    if (good) { r->hit[i] = 1; named++; }
  }
  r->first = a; r->count = n;
  LOG("cheats: record table at %#llx: %d records, %d named %s...\n", (unsigned long long)a, n, named, r->prefix[0]);
  return 1;
}
static int rs_type(const RecSet* q){ return q->type == 0 ? T_U8 : q->type == 1 ? T_U16 : q->type == 2 ? T_I32 : T_U32; }
static void rec_write(const Table* t, Records* r, int st){
  int wrote = 0;
  for (int i = 0; i < r->count; i++) {
    if (!r->hit[i]) continue;
    u64 x = r->first + (u64)i * r->stride;
    if (!rec_ok(r, x)) continue;
    for (int k = 0; k < r->nset; k++) {
      const RecSet* q = &r->set[k];
      long long pv = st ? t->cheat[r->cheat].pv[st - 1] : 0;
      double d = !st ? r->orig[i * CH_RECSETS + k] : q->pick == 1 ? (double)pv : q->pick == 2 ? (double)(pv & 0xffff) : q->pick == 3 ? (double)((pv >> 16) & 0xffff) : q->num, now;
      if (val_r(x + q->off, rs_type(q), &now) && now != d && val_w(x + q->off, rs_type(q), d)) wrote++;
    }
  }
  if (wrote || st != r->applied) LOG("cheats: %s: %d record fields %s\n", t->cheat[r->cheat].label, wrote, st ? "written" : "put back");
  r->applied = st;
}
static void records_frame(Table* t){
  for (int i = 0; i < t->nrec; i++) {
    Records* r = &t->rec[i]; int st = g_state[r->cheat];
    if (st == r->applied && (!st || g_ticks % 120)) continue;
    if (!rec_find(r)) continue;                 /* not loaded yet (or another layout): looked for again next frame while wanted */
    rec_write(t, r, st);
  }
}

/* ------------------------------------------------------------------ the `cheat` hook of tap sites (runtime/patches.c) */
static double reg_get(const CPU* c, int k, int n){
  return k == REG_X ? (double)(int64_t)c->x[n] : k == REG_W ? (double)(int32_t)(u32)c->x[n] : (double)c->v[n].f[0];
}
static void reg_set(CPU* c, int k, int n, double d){
  if (k == REG_X) c->x[n] = (u64)(int64_t)d;
  else if (k == REG_W) c->x[n] = (u32)(int64_t)d;
  else { c->v[n].d[0] = 0; c->v[n].d[1] = 0; c->v[n].f[0] = (float)d; }
}
/* ------------------------------------------------------------------ give (the Get Item list)
   call (Ocarina, build E0F3CCFA): the game's own "add to the pouch", main+0x110d570, called as its event node
   OneShotAddOrRemovePouchContent calls it (main+0x28b5074..0x28b50cc): x0 the pouch manager, x1 the name object, w2 the pouch
   category (looked up in the game's own table as the node does), w3 how many, x4 reason 7 (Event), the rest 0. It does the flags,
   counts, limits, bags, magic, strength, dive depth, defence, bottles and hearts itself (seen live 12-23, getitem/ocarina/findings.md).
   It runs on the game's thread: from the tap in the life function, only in LINK's own update (several threads run that function for
   other actors), one request a call, taken with an atomic exchange. The CPU state is kept and put back; our frame is below sp. */
enum { GQ = 16, OC_LIFE_TAP = 0x49dcbc, OC_LINK_HOLDER = 0x4b63438 };
static char g_gq[GQ][64]; static int g_gq_n[GQ]; static volatile u32 g_gq_w, g_gq_r; static volatile int g_gq_busy;
static char g_give_last[256] = "none yet";
static int give_pending(void){ return g_gq_w != g_gq_r; }
static void give_call(CPU* c, const char* actor, int num){
  extern u64 swr_nvn_guest_call(u64 va, int n, const u64* args);
  u64 main = mod_base("main"), got = 0, mgr = 0, rows = 0, tbl = 0;
  if (!main || !mem_r(main + 0x4c7e0d0, &got, 8) || !mem_r(got, &mgr, 8) || !mgr) { snprintf(g_give_last, sizeof g_give_last, "%s: no pouch manager", actor); return; }
  CPU keep = *c;
  u64 sp = (c->x[31] - 0x400) & ~0xfull, name = sp + 0x100, out = sp + 0x40, rowp = sp + 0x48;
  u8 obj[0x8c]; memset(obj, 0, sizeof obj);
  u64 buf = name + 0xc; memcpy(obj, &buf, 8); u32 cap = 0x80; memcpy(obj + 8, &cap, 4);
  snprintf((char*)obj + 0xc, 0x80, "%s", actor);
  u64 zero[4] = {0, 0, 0, 0}; long long cat = -1; u64 row = 0;
  if (!mem_w(name, obj, sizeof obj) || !mem_w(sp, zero, 32) || !mem_w(out, zero, 16)) { snprintf(g_give_last, sizeof g_give_last, "%s: no stack", actor); return; }
  c->x[31] = sp;
  if (mem_r(main + 0x4e6c060, &rows, 8) && rows && mem_r(rows + 0x50, &tbl, 8) && tbl) {
    u64 a[2] = { tbl, name }; row = swr_nvn_guest_call(main + 0x4a0e30, 2, a); c->x[31] = sp;
    u64 field = 0;
    if (row && mem_r(row + 0x70, &field, 8) && mem_w(rowp, &field, 8)) {
      u64 b[2] = { out, rowp }; u64 ok = swr_nvn_guest_call(main + 0x13fdd0, 2, b); c->x[31] = sp;
      u32 v = 0; if ((ok & 1) && mem_r(out, &v, 4)) cat = v;
    }
  }
  if (cat >= 0) {      /* an actor the game's table does not know is never passed on */
    u64 a[8] = { mgr, name, (u64)cat, (u64)num, 7, 0, 0, 0 };
    mem_w(sp, zero, 8);
    u64 r = swr_nvn_guest_call(main + 0x110d570, 8, a);
    snprintf(g_give_last, sizeof g_give_last, "%s x%d category %lld -> %llu", actor, num, cat, (unsigned long long)(r & 1));
  } else snprintf(g_give_last, sizeof g_give_last, "%s: not in the game's item table", actor);
  *c = keep;
  LOG("cheats: give %s\n", g_give_last);
}
static void give_tap(CPU* c, u64 pc){
  u64 main = mod_base("main"), h = 0, vt = 0;
  if (!give_pending() || !main || pc != main + OC_LIFE_TAP) return;
  if (!mem_r(c->x[19] + 0x1c10, &h, 8) || !h || !mem_r(h, &vt, 8) || vt != main + OC_LINK_HOLDER) return;    /* Link's own update only */
  if (__sync_lock_test_and_set(&g_gq_busy, 1)) return;
  if (give_pending()) { u32 k = g_gq_r % GQ; give_call(c, g_gq[k], g_gq_n[k]); g_gq_r++; }
  __sync_lock_release(&g_gq_busy);
}
/* Z-A (build B1F12FD9): the bag is 3,000 entries of 16 bytes by item number at [[main+0x610a710]+0xd0]+0x40 (i32 pocket, u32 count,
   u32 flags: 9 = held and new), and right after them a u16 with one bit per pocket that has a tab in the Satchel (the game sets
   it on the first real pickup; a written entry needs it set too). Seen live 12-23 for all eight pockets (getitem/za/findings.md). */
/* add < 0: filled to the carry limit (g->n); else that many more, never above the limit */
static int give_bag(const Give* g, int add){
  u64 main = mod_base("main"), p = 0, q = 0;
  if (!main || !mem_r(main + 0x610a710, &p, 8) || !p || !mem_r(p + 0xd0, &q, 8) || !q) return 0;
  u64 item0 = q + 0x40, e = item0 + (u64)g->a * 16; int32_t pk = 0; u32 cnt = 0, fl = 0; u16 mask = 0;
  if (!mem_r(e, &pk, 4) || !mem_r(e + 4, &cnt, 4) || !mem_r(e + 8, &fl, 4) || !mem_r(item0 + 0xBB80, &mask, 2)) return 0;
  if (pk != -1 && pk != (int32_t)g->b) return 0;                 /* not the list we know: write nothing */
  if (pk == -1) cnt = 0;
  if (cnt >= (u32)g->n) cnt = (u32)g->n;                         /* already has that many: only the entry is made sure of */
  else cnt = add < 0 || cnt + (u32)add > (u32)g->n ? (u32)g->n : cnt + (u32)add;
  pk = (int32_t)g->b; fl = 9;
  mask |= (u16)(1u << g->b);
  return mem_w(e + 4, &cnt, 4) && mem_w(e + 8, &fl, 4) && mem_w(e, &pk, 4) && mem_w(item0 + 0xBB80, &mask, 2);
}
static void recent_add(const Table* t, int k);
static int give_do_n(const Table* t, int k, int qty){
  const Give* g = &t->give[k]; int ok = 0;
  if (g->kind == GV_CALL) {
    if (g_gq_w - g_gq_r < GQ) { u32 i = g_gq_w % GQ; snprintf(g_gq[i], sizeof g_gq[i], "%s", g->name); g_gq_n[i] = (int)g->n; g_gq_w++; ok = 1; sites_switch(t); }
  } else if (g->kind == GV_ALL) {
    for (int j = 0; j < t->ngive; j++) if (j != k && t->give[j].group == g->group && t->give[j].kind != GV_ALL) ok |= give_do_n(t, j, -1);
    if (ok) used_mark();
    snprintf(g_notice, sizeof g_notice, ok ? "Got everything for %s" : "Could not give that here", t->group[g->group].label);
    return ok;
  } else if (g->kind == GV_BAG) ok = give_bag(g, qty);
  else {
    u64 a = resolve(&g->at); double now = 0;
    if (a && val_r(a, g->type, &now)) {
      double d = g->kind == GV_SET ? (double)g->n : now + (double)g->n;
      if (g->kind == GV_ADD && d > (double)g->lim) d = (double)g->lim;
      ok = val_w(a, g->type, d);
    }
  }
  if (ok) { used_mark(); recent_add(t, k); }
  if (ok && qty > 0 && g->kind == GV_BAG) snprintf(g_notice, sizeof g_notice, "Got %d %s", qty > (int)g->n ? (int)g->n : qty, g->label);
  else snprintf(g_notice, sizeof g_notice, ok ? "Got %s" : "Could not give %s here", g->label);
  LOG("cheats: get item \"%s\": %s\n", g->label, ok ? "done" : "failed");
  return ok;
}
static int give_do(const Table* t, int k){ return give_do_n(t, k, -1); }
/* a thing that stacks (a bag item with a carry limit above 1): the menu asks how many first (cheats_qty_max / cheats_qty_give) */
static int g_qty_item = -1;
static int give_stacks(const Table* t, int k){ return t->give[k].kind == GV_BAG && t->give[k].n > 1; }
int cheats_qty_max(void){ Table* t = g_tab; return t && g_qty_item >= 0 && g_qty_item < t->ngive ? (int)t->give[g_qty_item].n : 0; }
void cheats_qty_cancel(void){ g_qty_item = -1; }
/* n <= 0: as many as can be carried */
int cheats_qty_give(int n){
  Table* t = g_tab; int k = g_qty_item; g_qty_item = -1;
  if (!t || k < 0 || k >= t->ngive) return 0;
  return give_do_n(t, k, n <= 0 ? -1 : n);
}

static volatile unsigned g_site_hits[CH_SITES]; static volatile double g_site_was[CH_SITES];   /* for the tests' listing: how often a site acted, what the register held the last time */
void cheats_site(CPU* c, u64 pc){
  Table* t = g_tab;
  if (!g_master || !t || !t->ok) return;
  give_tap(c, pc);
  for (int i = 0; i < t->nsite; i++) {
    const Site* s = &t->site[i];
    if (s->pc != pc) continue;
    int st = g_state[s->cheat];
    if (!st) continue;
    if (s->omem) {
      u64 p = c->x[s->orn], w = 0; int ok = 1;
      for (int k = 0; k < s->on - 1 && ok; k++) { u64 q = 0; ok = mem_r(p + s->ooff[k], &q, 8) && q; p = q; }
      if (!ok || !mem_r(p + s->ooff[s->on - 1], &w, 8)) continue;      /* cannot be read: the action does not happen */
      if ((w == s->oword) != (s->op == OP_EQ)) continue;
    } else if (s->op) {
      double r = reg_get(c, s->ork, s->orn);
      if (!(s->op == OP_EQ ? r == s->onum : s->op == OP_NE ? r != s->onum : s->op == OP_LT ? r < s->onum : r > s->onum)) continue;
    }
    if (s->src == SRC_ADDR) { u64 a = resolve(&s->sa); int32_t v = 0; if (!a || !mem_r(a, &v, 4)) continue; g_site_was[i] = reg_get(c, s->rk, s->rn); g_site_hits[i]++; reg_set(c, s->rk, s->rn, (double)v); continue; }
    double d = s->src == SRC_NUM ? s->num : s->src == SRC_REG ? reg_get(c, s->srk, s->srn) : (double)t->cheat[s->cheat].pv[st - 1];
    g_site_was[i] = reg_get(c, s->rk, s->rn); g_site_hits[i]++;
    reg_set(c, s->rk, s->rn, d);
  }
}

/* ------------------------------------------------------------------ the pause menu's Cheats page (overlay.c, the main thread) */
int cheats_rows(void){ Table* t = g_tab; return g_master && t && t->ok ? t->ncheat : 0; }
int cheats_enabled(void){ return g_master; }
const char* cheats_row_label(int i){ Table* t = g_tab; return t && i >= 0 && i < t->ncheat ? t->cheat[i].label : ""; }
const char* cheats_row_value(int i){
  Table* t = g_tab; if (!t || i < 0 || i >= t->ncheat) return "";
  int st = g_state[i]; const Cheat* c = &t->cheat[i];
  if (c->give || c->head || c->alloff || c->menu) return "";
  return !st ? "Off" : c->pick ? c->pn[st - 1] : "On";
}
int cheats_any_on(void){
  Table* t = g_tab; if (!g_master || !t) return 0;
  for (int i = 0; i < t->ncheat; i++) if (g_state[i]) return 1;
  return 0;
}
static int first_ask(int kind, int a, int b, int from_list);
static void row_set(int i, int st);
/* the Cheats page draws a slide switch per row: 0 = off, else on (a pick cheat: its pick + 1); a pick cheat is switched off whole */
int cheats_row_state(int i){ Table* t = g_tab; return t && i >= 0 && i < t->ncheat ? g_state[i] : 0; }
int cheats_row_is_pick(int i){ Table* t = g_tab; return t && i >= 0 && i < t->ncheat && t->cheat[i].pick; }
void cheats_row_off(int i){ row_set(i, 0); }
/* how the page draws a row: 0 a switch, 1 a list to open, 2 a heading (not chosen), 3 a plain action */
int cheats_row_kind(int i){ Table* t = g_tab; if (!t || i < 0 || i >= t->ncheat) return 0; const Cheat* c = &t->cheat[i]; return c->head ? 2 : c->alloff ? 3 : c->give || c->menu ? 1 : 0; }
int cheats_row_hidden(int i){ Table* t = g_tab; return t && i >= 0 && i < t->ncheat && t->cheat[i].parent1 > 0; }
int cheats_on_count(void){ Table* t = g_tab; int n = 0; if (!g_master || !t) return 0; for (int i = 0; i < t->ncheat; i++) n += g_state[i] != 0; return n; }
void cheats_row_change(int i, int d){
  Table* t = g_tab; if (!t || i < 0 || i >= t->ncheat) return;
  const Cheat* c = &t->cheat[i];
  if (c->alloff) {
    int n = 0; for (int k = 0; k < t->ncheat; k++) if (g_state[k]) { row_set(k, 0); n++; }
    snprintf(g_notice, sizeof g_notice, n ? "All cheats are off" : "No cheat was on");
    return;
  }
  if (c->give || c->head || c->menu) return;
  int n = c->pick ? c->npick + 1 : 2, st = (g_state[i] + (d < 0 ? n - 1 : 1)) % n;
  if (st && first_ask(1, i, st, 0)) return;           /* the first cheat of this game: the menu asks once (cheats_asking) */
  row_set(i, st);
}
/* The pause menu's list page (overlay.c OVL_PAGE_CHEATPICK). What it lists:
   L_PICK   names of a pick cheat found by a search (taking one turns the cheat on with it)
   L_GROUPS a give cheat's categories, "Search by name" first        L_ITEMS  the things of one category or found by a search
   Ten rows fit without scrolling: a longer list shows nine and a "More" row that turns the page (round and round). */
enum { CH_FOUND = 10, L_PICK = 0, L_GROUPS, L_ITEMS, L_FIRST, L_SUB, L_TABLE /* a pick cheat's own page: its switch, the search, its whole list scrolling */, CH_WIN = 8, E_SWITCH = -8, E_FIND = -9, E_SEARCH = -1, E_MORE = -2, E_ON = -4, E_SAVEFIRST = -5, E_RECENT = -6, E_ALL = -7, E_GRP = -1000 /* E_GRP - g: the group g inside the list */, G_RECENT = -2,
       E_PGALL = -10 /* "Show all" */, E_PG = -2000 /* E_PG - g: the list g of a pick cheat */, TV_CATS = -1, TV_ALL = -2 };
/* L_TABLE of a cheat with lists: what is shown (TV_CATS its lists and "Show all", TV_ALL every name, else the names of that list);
   where the lists were scrolled to and which was opened, to come back to; the row the menu should stand on after a change (read once) */
static int g_tview = TV_ALL, g_cat_off, g_cat_from = -1, g_want_sel = -1;
static int g_loff, g_pick_last[CH_MAX];   /* L_TABLE: the first list row shown; the choice a pick cheat had when it was switched off */
static int g_found[CH_FOUND + 6], g_nfound, g_found_all, g_found_row = -1;
static int g_lmode, g_lgroup = -1, g_lpage; static char g_lq[64]; static char g_more[CH_NAME];
/* L_FIRST = the one-time question before a game's first cheat: what was asked for waits (1 = switch row a to state b, 2 = give
   thing a) and the list that was open is kept to come back to */
static int g_pend, g_pend_a, g_pend_b, g_prev_mode, g_prev_group, g_prev_page, g_prev_row = -1;
static int has_text(const char* name, const char* q, int* starts){
  size_t n = strlen(q);
  for (const char* p = name; *p; p++)
    if (!strncasecmp(p, q, n)) { *starts = p == name; return 1; }
  return 0;
}
int cheats_row_is_give(int i){ Table* t = g_tab; return t && i >= 0 && i < t->ncheat && (t->cheat[i].give || t->cheat[i].menu); }
int cheats_row_searchable(int i){ Table* t = g_tab; return t && i >= 0 && i < t->ncheat && ((t->cheat[i].pick && t->cheat[i].npick > 12) || t->cheat[i].give); }
/* Get Item's "Recent": the last things taken (newest first), kept in <data>cheats-recent by name */
enum { CH_RECENT = 9 };
static int g_recent[CH_RECENT], g_nrecent, g_recent_of = -1;
static void recent_path(char* p, size_t n){ snprintf(p, n, "%scheats-recent", g_gp.data); }
static void recent_load(const Table* t, int row){
  if (g_recent_of == row) return;
  g_recent_of = row; g_nrecent = 0;
  char p[GAME_PATHS_N + 32], line[128]; recent_path(p, sizeof p);
  FILE* f = fopen(p, "r"); if (!f) return;
  while (g_nrecent < CH_RECENT && fgets(line, sizeof line, f)) {
    line[strcspn(line, "\r\n")] = 0;
    for (int i = 0; i < t->ngive; i++) if (t->give[i].cheat == row && !strcmp(t->give[i].label, line)) { g_recent[g_nrecent++] = i; break; }
  }
  fclose(f);
}
static void recent_add(const Table* t, int k){
  if (t->give[k].kind == GV_ALL) return;
  recent_load(t, t->give[k].cheat);
  int n = 0, keep[CH_RECENT]; keep[n++] = k;
  for (int i = 0; i < g_nrecent && n < CH_RECENT; i++) if (g_recent[i] != k) keep[n++] = g_recent[i];
  memcpy(g_recent, keep, sizeof keep); g_nrecent = n;
  char p[GAME_PATHS_N + 32]; recent_path(p, sizeof p);
  FILE* f = fopen(p, "w"); if (!f) return;
  for (int i = 0; i < n; i++) fprintf(f, "%s\n", t->give[g_recent[i]].label);
  fclose(f);
}
/* the k-th entry of the whole list in its order (-> its index, or -1 past the end); a search lists names that start with the text first */
static int list_entry(const Table* t, int k){
  int row = g_found_row, n = 0;
  if (g_lmode == L_FIRST) return k == 0 ? E_ON : k == 1 ? E_SAVEFIRST : -3;
  if (g_lmode == L_SUB) {            /* a menu cheat: its toggles, then "All of them" */
    for (int i = 0; i < t->ncheat; i++) if (t->cheat[i].parent1 == row + 1 && n++ == k) return i;
    return n && k == n ? E_ALL : -3;
  }
  if (g_lmode == L_GROUPS) {
    if (k == 0) return E_SEARCH;
    if (g_nrecent) { if (k == 1) return E_RECENT; k--; }
    for (int i = 0; i < t->ngroup; i++) if (t->group[i].cheat == row && !t->group[i].parent1 && ++n == k) return i;
    return -3;
  }
  if (g_lmode == L_TABLE && g_tview == TV_CATS) { int npg = t->cheat[row].npg; return k < 0 ? -3 : k < npg ? E_PG - k : k == npg ? E_PGALL : -3; }
  if (g_lmode == L_ITEMS && g_lgroup == G_RECENT) return k >= 0 && k < g_nrecent ? g_recent[k] : -3;
  if (g_lmode == L_ITEMS && g_lgroup >= 0) {      /* the lists inside this category first, then its things */
    for (int i = 0; i < t->ngroup; i++) if (t->group[i].parent1 == g_lgroup + 1 && n++ == k) return E_GRP - i;
  }
  for (int pass = 0; pass < 2; pass++) {
    if (g_lmode == L_ITEMS && g_lgroup >= 0 && pass) break;
    int cnt = (g_lmode == L_PICK || g_lmode == L_TABLE) ? t->cheat[row].npick : t->ngive;
    for (int i = 0; i < cnt; i++) {
      if ((g_lmode == L_PICK || g_lmode == L_TABLE)) {
        int st = 0; if (!has_text(t->cheat[row].pn[i], g_lq, &st) || st != !pass) continue;
        if (g_lmode == L_TABLE && g_tview >= 0 && !(t->cheat[row].pg[i] >> g_tview & 1)) continue;
      }
      else if (t->give[i].cheat != row) continue;
      else if (g_lgroup >= 0) { if (t->give[i].group != g_lgroup) continue; }
      else { int st = 0; if (!has_text(t->give[i].label, g_lq, &st) || st != !pass) continue; }
      if (n++ == k) return i;
    }
  }
  return -3;
}
static void list_fill(void){
  Table* t = g_tab; g_nfound = g_found_all = 0;
  if (!t || g_found_row < 0 || g_found_row >= t->ncheat) return;
  while (list_entry(t, g_found_all) != -3) g_found_all++;
  if (g_lmode == L_TABLE) {      /* the switch, the search, then a window of the list that scrolls */
    if (g_loff > g_found_all - CH_WIN) g_loff = g_found_all - CH_WIN;
    if (g_loff < 0) g_loff = 0;
    g_found[g_nfound++] = E_SWITCH; g_found[g_nfound++] = E_FIND;
    for (int k = g_loff; k < g_found_all && k < g_loff + CH_WIN; k++) g_found[g_nfound++] = list_entry(t, k);
    return;
  }
  if (g_lmode == L_PICK) { for (int k = 0; k < g_found_all && k < CH_FOUND; k++) g_found[g_nfound++] = list_entry(t, k); return; }   /* as before: the first ten */
  if (g_found_all <= CH_FOUND) { g_lpage = 0; for (int k = 0; k < g_found_all; k++) g_found[g_nfound++] = list_entry(t, k); return; }
  int pages = (g_found_all + CH_FOUND - 2) / (CH_FOUND - 1);
  if (g_lpage >= pages || g_lpage < 0) g_lpage = 0;
  for (int k = g_lpage * (CH_FOUND - 1); k < g_found_all && g_nfound < CH_FOUND - 1; k++) g_found[g_nfound++] = list_entry(t, k);
  g_found[g_nfound++] = E_MORE;
  snprintf(g_more, sizeof g_more, "More (page %d of %d)", g_lpage + 1, pages);
}
static void list_fill(void);
/* -> 1 the question is up now (the action waits), 0 go on: a cheat was used in this game before */
static int first_ask(int kind, int a, int b, int from_list){
  if (used_before()) return 0;
  g_pend = kind; g_pend_a = a; g_pend_b = b;
  g_prev_row = from_list ? g_found_row : -1; g_prev_mode = g_lmode; g_prev_group = g_lgroup; g_prev_page = g_lpage;
  if (kind == 1) g_found_row = a;
  g_lmode = L_FIRST; g_lpage = 0; list_fill();
  return 1;
}
/* the question is answered or left: the list from before it comes back -> 1 there was one, 0 it came from the Cheats page */
static int first_done(void){
  int had = g_prev_row >= 0;
  g_pend = 0;
  if (had) { g_found_row = g_prev_row; g_lmode = g_prev_mode; g_lgroup = g_prev_group; g_lpage = g_prev_page; list_fill(); }
  else { g_lmode = L_PICK; g_nfound = g_found_all = 0; g_found_row = -1; }
  return had;
}
int cheats_asking(void){ return g_pend && g_lmode == L_FIRST; }
int cheats_search(int i, const char* q){
  Table* t = g_tab; g_nfound = g_found_all = 0; g_found_row = -1;
  if (!cheats_row_searchable(i)) return 0;
  g_found_row = i; g_lmode = t->cheat[i].give ? L_ITEMS : L_TABLE; g_lgroup = -1; g_lpage = 0; g_loff = 0; snprintf(g_lq, sizeof g_lq, "%s", q ? q : "");
  int cats = g_lmode == L_TABLE && t->cheat[i].npg;      /* a search looks through every name; no text: the lists again */
  g_want_sel = -1; g_cat_from = -1; g_cat_off = 0; g_tview = cats && !g_lq[0] ? TV_CATS : TV_ALL;
  list_fill();
  if (g_lmode == L_TABLE && !g_found_all && g_lq[0]) { snprintf(g_notice, sizeof g_notice, "No name has that text"); g_lq[0] = 0; if (cats) g_tview = TV_CATS; list_fill(); }   /* the whole list again */
  return g_nfound;
}
/* a name picked from the keyboard's strip: the list is that one thing when a name is exactly it, else as cheats_search */
const char* cheats_found_label(int k);
int cheats_search_exact(int i, const char* q){
  int n = cheats_search(i, q);
  if (g_lmode == L_TABLE) return n;
  for (int k = 0; k < n; k++) { const char* l = cheats_found_label(k); if (l && !strcasecmp(l, q)) { g_found[0] = g_found[k]; g_nfound = g_found_all = 1; return 1; } }
  return n;
}
/* a give cheat's row was chosen: its categories -> how many rows */
int cheats_give_open(int i){
  g_nfound = g_found_all = 0; g_found_row = -1;
  if (cheats_row_searchable(i) && g_tab->cheat[i].pick) {     /* a long pick list: its own page, opened at the chosen name */
    g_found_row = i; g_lmode = L_TABLE; g_lgroup = -1; g_lpage = 0; g_lq[0] = 0; g_loff = g_state[i] ? g_state[i] - 1 - CH_WIN / 2 : 0;
    g_want_sel = -1; g_cat_from = -1; g_cat_off = 0; g_tview = TV_ALL;
    if (g_tab->cheat[i].npg) { g_tview = TV_CATS; g_loff = 0; }     /* a cheat with lists opens on them */
    list_fill();
    return g_nfound;
  }
  if (!cheats_row_is_give(i)) return 0;
  if (g_tab->cheat[i].give) recent_load(g_tab, i);
  g_found_row = i; g_lmode = g_tab->cheat[i].menu ? L_SUB : L_GROUPS; g_lgroup = -1; g_lpage = 0; g_lq[0] = 0;
  list_fill();
  return g_nfound;
}
/* the keyboard's live list while a name is typed: up to max names that hold q (those that start with it first), no state kept;
   -> how many names match in all */
int cheats_suggest(int i, const char* q, const char** out, int max){
  Table* t = g_tab; int all = 0, n = 0;
  if (!cheats_row_searchable(i) || !q || !*q) return 0;
  const Cheat* c = &t->cheat[i];
  for (int pass = 0; pass < 2; pass++) {
    int cnt = c->give ? t->ngive : c->npick;
    for (int k = 0; k < cnt; k++) {
      int st = 0; const char* nm = c->give ? t->give[k].label : c->pn[k];
      if ((c->give && t->give[k].cheat != i) || !has_text(nm, q, &st) || st != !pass) continue;
      all++;
      if (n < max) out[n++] = nm;
    }
  }
  return all;
}
int cheats_found(void){ return g_nfound; }
int cheats_found_more(void){ return g_lmode == L_PICK ? g_found_all - g_nfound : 0; }
const char* cheats_found_label(int k){
  Table* t = g_tab;
  if (!t || g_found_row < 0 || g_found_row >= t->ncheat || k < 0 || k >= g_nfound) return "";
  int e = g_found[k];
  if (e == E_ON) return "Turn on";
  if (e == E_SAVEFIRST) return "Go back and save first";
  if (e == E_SEARCH) return "Search by name";
  if (e == E_MORE) return g_more;
  if (e == E_RECENT) return "Recent";
  if (e == E_SWITCH) return t->cheat[g_found_row].label;
  if (e == E_FIND) { static char fl[96]; if (!g_lq[0]) return "Search by name"; snprintf(fl, sizeof fl, "Search: \"%s\" (%d found)", g_lq, g_found_all); return fl; }
  if (g_lmode == L_TABLE) return e == E_PGALL ? "Show all" : e <= E_PG ? t->cheat[g_found_row].pgl[E_PG - e] : e >= 0 ? t->cheat[g_found_row].pn[e] : "";
  if (e == E_ALL) return "All of them";
  if (e <= E_GRP) return t->group[E_GRP - e].label;
  if (g_lmode == L_SUB) return t->cheat[e].label;
  return g_lmode == L_PICK ? t->cheat[g_found_row].pn[e] : g_lmode == L_GROUPS ? t->group[e].label : t->give[e].label;
}
static void row_set(int i, int st);
/* a row of the list was chosen -> 0 the list is done (back to the Cheats page), 1 the list stays (it may have changed),
   2 the menu opens the keyboard to search this cheat (cheats_found_row) */
int cheats_found_take(int k){
  Table* t = g_tab;
  if (!t || g_found_row < 0 || k < 0 || k >= g_nfound) return 0;
  int e = g_found[k];
  if (g_lmode == L_FIRST) {
    int kind = g_pend, a = g_pend_a, b = g_pend_b;
    if (e != E_ON) { first_done(); return 0; }                              /* nothing goes on: back to the Cheats page to leave and save */
    if (!no_cheats_snapshot()) { snprintf(g_notice, sizeof g_notice, "Your save could not be copied, so nothing was turned on"); return first_done(); }
    used_mark();
    int had = first_done();
    if (kind == 1) { row_set(a, b); return had; }
    if (kind == 3) { for (int i = 0; i < t->ncheat; i++) if (t->cheat[i].parent1 == a + 1) row_set(i, 1); return had; }
    if (kind == 2) { if (give_stacks(t, a)) { g_qty_item = a; return 3; } give_do(t, a); return had; }
    return 0;
  }
  if (g_lmode == L_PICK) { if (first_ask(1, g_found_row, e + 1, 0)) return 1; row_set(g_found_row, e + 1); return 0; }
  if (g_lmode == L_TABLE) {
    int row = g_found_row;
    if (e == E_FIND) return 2;
    if (e == E_SWITCH) {
      if (g_state[row]) { g_pick_last[row] = g_state[row]; row_set(row, 0); return 1; }
      int e0 = g_found_all ? list_entry(t, 0) : -1;
      int st = g_pick_last[row] ? g_pick_last[row] : e0 >= 0 ? e0 + 1 : 0;
      if (!st && g_tview == TV_CATS) snprintf(g_notice, sizeof g_notice, "Choose one from the lists first");
      if (!st || first_ask(1, row, st, 1)) return 1;
      row_set(row, st);
      return 1;
    }
    if (e == E_PGALL || e <= E_PG) {      /* a list (or every name) opens, standing on its first name */
      g_cat_off = g_loff; g_cat_from = e == E_PGALL ? t->cheat[row].npg : E_PG - e;
      g_tview = e == E_PGALL ? TV_ALL : E_PG - e; g_loff = 0; list_fill();
      g_want_sel = g_nfound > 2 ? 2 : 0;
      return 1;
    }
    if (e < 0) return 1;
    g_want_sel = k;                       /* the menu stays on the chosen name */
    if (first_ask(1, row, e + 1, 1)) return 1;
    row_set(row, e + 1);
    return 1;
  }
  if (g_lmode == L_SUB) {
    int m = g_found_row;
    if (e == E_ALL) {         /* all on; when they all are already, all off */
      int off = 0; for (int i = 0; i < t->ncheat; i++) off |= t->cheat[i].parent1 == m + 1 && !g_state[i];
      if (off && first_ask(3, m, 0, 1)) return 1;
      for (int i = 0; i < t->ncheat; i++) if (t->cheat[i].parent1 == m + 1) row_set(i, off);
      return 1;
    }
    if (!g_state[e] && first_ask(1, e, 1, 1)) return 1;
    row_set(e, !g_state[e]);
    return 1;
  }
  if (e == E_SEARCH) return 2;
  if (e == E_MORE) { g_lpage++; list_fill(); return 1; }
  if (e == E_RECENT) { g_lmode = L_ITEMS; g_lgroup = G_RECENT; g_lpage = 0; list_fill(); return 1; }
  if (e <= E_GRP) { g_lgroup = E_GRP - e; g_lpage = 0; list_fill(); return 1; }
  if (g_lmode == L_GROUPS) { g_lmode = L_ITEMS; g_lgroup = e; g_lpage = 0; list_fill(); return 1; }
  if (first_ask(2, e, 0, 1)) return 1;
  if (give_stacks(t, e)) { g_qty_item = e; return 3; }      /* the menu asks how many */
  give_do(t, e);
  return 1;
}
/* Back on the list page -> 1 it went back one list (a category's items -> the categories), 0 the page is left */
int cheats_found_back(void){
  Table* t = g_tab;
  if (t && g_lmode == L_FIRST) return first_done();
  if (t && g_lmode == L_TABLE && g_found_row >= 0 && g_found_row < t->ncheat && t->cheat[g_found_row].npg && g_tview != TV_CATS) {   /* a list's names (or a search) -> the lists, on the one that was open */
    int from = g_cat_from;
    g_tview = TV_CATS; g_lq[0] = 0; g_loff = g_cat_off; list_fill();
    if (from >= 0 && (from < g_loff || from >= g_loff + CH_WIN)) { g_loff = from - CH_WIN / 2; list_fill(); }
    g_want_sel = from >= 0 ? 2 + from - g_loff : 1;
    g_cat_from = -1;
    return 1;
  }
  if (!t || g_found_row < 0 || g_lmode != L_ITEMS || !cheats_row_is_give(g_found_row)) return 0;
  if (g_lgroup >= 0 && t->group[g_lgroup].parent1) { g_lgroup = t->group[g_lgroup].parent1 - 1; g_lpage = 0; list_fill(); return 1; }   /* a list inside a category: back to the category */
  g_lmode = L_GROUPS; g_lgroup = -1; g_lpage = 0; list_fill();
  return 1;
}
int cheats_found_row(void){ return g_found_row; }
/* the scrolling list of a pick cheat's page: is this the page (-> the index of its first list row, else 0); a row is the chosen name;
   scroll by d rows (-> 1 it moved); where the window is */
int cheats_found_scrolls(void){ return g_tab && g_lmode == L_TABLE ? 2 : 0; }
int cheats_found_mark(int k){ Table* t = g_tab; return t && g_lmode == L_TABLE && k >= 2 && k < g_nfound && g_found[k] >= 0 && g_state[g_found_row] == g_found[k] + 1; }
int cheats_found_scroll(int d){
  if (!g_tab || g_lmode != L_TABLE) return 0;
  int was = g_loff; g_loff += d; list_fill();
  return g_loff != was;
}
void cheats_found_pos(int* off, int* win, int* all){ *off = g_loff; *win = CH_WIN; *all = g_found_all; }
/* the row the menu should stand on after the last take / back (read once), -1 no wish */
int cheats_found_sel(void){ int s = g_want_sel; g_want_sel = -1; return s < g_nfound ? s : -1; }
/* the quiet words at the right of a list row: a name's types, how many names a list holds; NULL none */
const char* cheats_found_tag(int k){
  static char out[16];
  Table* t = g_tab; if (!t || g_lmode != L_TABLE || g_found_row < 0 || g_found_row >= t->ncheat || k < 0 || k >= g_nfound) return NULL;
  const Cheat* c = &t->cheat[g_found_row]; int e = g_found[k], n = 0;
  if (e >= 0) return c->pt[e][0] ? c->pt[e] : NULL;
  if (e == E_PGALL) n = c->npick;
  else if (e <= E_PG) { for (int i = 0; i < c->npick; i++) n += c->pg[i] >> (E_PG - e) & 1; }
  else return NULL;
  snprintf(out, sizeof out, "%d", n);
  return out;
}
/* a list row that is a switch: 1 on, 0 off; -1 the row is no switch */
int cheats_found_state(int k){
  Table* t = g_tab; if (!t || k < 0 || k >= g_nfound) return -1;
  if (g_lmode == L_TABLE) return g_found[k] == E_SWITCH ? g_state[g_found_row] != 0 : -1;
  if (g_lmode != L_SUB) return -1;
  int e = g_found[k], m = g_found_row;
  if (e == E_ALL) { int n = 0, on = 0; for (int i = 0; i < t->ncheat; i++) if (t->cheat[i].parent1 == m + 1) { n++; on += g_state[i] != 0; } return n && on == n; }
  return e >= 0 && e < t->ncheat ? g_state[e] != 0 : -1;
}
const char* cheats_found_title(void){
  Table* t = g_tab;
  if (t && g_lmode == L_FIRST) return "First cheat in this game";
  if (!t || g_found_row < 0 || g_lmode == L_PICK) return "Pick one";
  if (g_lmode == L_TABLE && t->cheat[g_found_row].npg && g_tview != TV_CATS && !g_lq[0]) {   /* inside a list: its name after the cheat's */
    static char tl[2 * CH_NAME + 8]; snprintf(tl, sizeof tl, "%s: %s", t->cheat[g_found_row].label, g_tview >= 0 ? t->cheat[g_found_row].pgl[g_tview] : "all");
    return tl;
  }
  if (g_lmode == L_SUB || g_lmode == L_TABLE) return t->cheat[g_found_row].label;
  return g_lmode == L_GROUPS ? "Get Item: pick a category" : g_lgroup == G_RECENT ? "Recent" : g_lgroup >= 0 ? t->group[g_lgroup].label : "Get Item: names found";
}
/* the line under a row of the list page, NULL none */
const char* cheats_found_note(int k){
  static char out[200];
  if (g_lmode != L_FIRST || k < 0 || k >= g_nfound) return NULL;
  if (g_found[k] == E_SAVEFIRST) return "Nothing is turned on. Save in the game, then come back";
  const char* w = last_save_text();
  if (w[0]) snprintf(out, sizeof out, "A no-cheats snapshot is kept under Saves. Your last save was %s; anything since is not in it", w);
  else snprintf(out, sizeof out, "There is no save yet, so there is nothing to keep as a no-cheats snapshot");
  return out;
}
/* the line under a row of the Cheats page, NULL none */
const char* cheats_row_note(int i){
  Table* t = g_tab; if (!t || i < 0 || i >= t->ncheat) return NULL;
  const Cheat* c = &t->cheat[i];
  if (c->alloff) return "Every switch goes off. Things already given or unlocked stay";
  for (int k = 0; k < t->nkept; k++) if (t->kept[k].cheat == i && t->kept[k].all) return "One time: shiny Pokemon the game is still holding are let go";
  if (c->menu) return c->perm ? "Select it to choose what to unlock. Permanent: it stays in your save" : "Select it to choose";
  if (c->launch) return "Done the next time the game starts. Permanent: it stays in your save";
  return c->perm ? "Permanent: what it unlocks stays in your save after you turn it off" : NULL;
}
/* what the last choice did, for the menu's toast (read once) */
const char* cheats_notice(void){ static char out[96]; snprintf(out, sizeof out, "%s", g_notice); g_notice[0] = 0; return out; }
static void row_set(int i, int st){
  Table* t = g_tab; if (!t || i < 0 || i >= t->ncheat) return;
  const Cheat* c = &t->cheat[i];
  g_state[i] = st;
  sites_switch(t);
  /* an `every` kept row: the mark that it was on is left the moment it is switched on, not at the next check (user 12-25: on and
     off again inside the pause menu, a third of a second apart, was never seen by the checks, so nothing was let go) */
  if (st) kept_mark_on(t, i);
  char out[sizeof g_want_on]; int k = 0; out[0] = 0;
  for (int j = 0; j < t->ncheat && k < (int)sizeof out - 80; j++) {
    if (!g_state[j]) continue;
    if (t->cheat[j].pick) k += snprintf(out + k, sizeof out - (size_t)k, "%s%s:%lld", k ? "," : "", t->cheat[j].id, t->cheat[j].pv[g_state[j] - 1]);
    else k += snprintf(out + k, sizeof out - (size_t)k, "%s%s", k ? "," : "", t->cheat[j].id);
  }
  snprintf(g_want_on, sizeof g_want_on, "%s", out);
  ini_set("cheat_on", out);
  LOG("cheats: %s = %s\n", c->label, cheats_row_value(i));
}

/* ------------------------------------------------------------------ the control socket (runtime/nvn/vk/vk_ctl.c): the tests' window
   cheat                 every row and its state, then every value cheat: its address now and what it holds
   cheat <id> <n>        a toggle: 0 off, 1 on; a pick: 0 off, else the value to pick */
int cheats_ctl(int ac, char** av, char* out, int n){
  Table* t = g_tab; int k = 0; out[0] = 0;
  if (!g_master) return snprintf(out, (size_t)n, "cheats are off (ini cheats=1 turns them on at the next start)\n");
  if (!t || !t->ok) return snprintf(out, (size_t)n, "no cheats table for this build (%s)\n", g_path);
  if (ac >= 2 && !strcmp(av[1], "give")) {      /* cheat give [<text>]: the tests' way to Get Item: the first item whose name holds the text */
    if (ac >= 3) {
      char q[CH_NAME]; label_copy(q, av[2]); int st = 0;
      for (int k = 0; k < t->ngive; k++) if (!strcasecmp(t->give[k].label, q)) { give_do(t, k); return snprintf(out, (size_t)n, "%s\n", g_notice); }
      for (int k = 0; k < t->ngive; k++) if (has_text(t->give[k].label, q, &st)) { give_do(t, k); return snprintf(out, (size_t)n, "%s\n", g_notice); }
      return snprintf(out, (size_t)n, "no item named %s\n", q);
    }
    return snprintf(out, (size_t)n, "give: %d items in %d groups; %s; last call: %s\n", t->ngive, t->ngroup, give_pending() ? "one is waiting for the game" : "none waiting", g_give_last);
  }
  if (ac >= 3) {
    int i = cheat_index(t, av[1]); long long v = atoll(av[2]);
    if (i < 0) return snprintf(out, (size_t)n, "no cheat %s\n", av[1]);
    const Cheat* c = &t->cheat[i]; int st = -1;
    if (!v) st = 0; else if (!c->pick) st = 1; else for (int j = 0; j < c->npick; j++) if (c->pv[j] == v) st = j + 1;
    if (st < 0) return snprintf(out, (size_t)n, "%s has no value %lld\n", av[1], v);
    g_state[i] = st; sites_switch(t); if (st) kept_mark_on(t, i);
  }
  for (int i = 0; i < t->ncheat && k < n - 200; i++)
    k += snprintf(out + k, (size_t)(n - k), "cheat %s = %s (%s)\n", t->cheat[i].id, cheats_row_value(i), t->cheat[i].label);
  for (int i = 0; i < t->nvalue && k < n - 200; i++) {
    Value* v = &t->value[i]; u64 a = resolve(&v->at); double now = 0; int ok = a && val_r(a, v->type, &now);
    k += snprintf(out + k, (size_t)(n - k), "value %d of %s at %#llx = %s%g\n", i, t->cheat[v->cheat].id, (unsigned long long)a, ok ? "" : "unreadable ", now);
  }
  for (int i = 0; i < t->nsite && k < n - 200; i++)
    k += snprintf(out + k, (size_t)(n - k), "site %d of %s acted %u times, the register held %g the last time\n", i, t->cheat[t->site[i].cheat].id, g_site_hits[i], g_site_was[i]);
  return k;
}
