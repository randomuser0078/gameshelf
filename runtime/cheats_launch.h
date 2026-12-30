/* Cheats that are an edit of the save FILE, made by the runtime at its start, before any game code runs (branch
   cheats; included by cheats.c and by the test program research/cheats/mkw/unlockrow/t_unlock.c: C library only, nothing of the
   runtime). The same edit, line for line, as tools/cheats_launch.py (the proven recipe; its output must be byte-identical).

   Mario Kart World, "Unlock all characters and vehicles": the select screens show whatever has a row with OpenState above 0 in
   the save's driver / vehicle tables. <data>/unlock.tsv lists the columns (game data arrays of account.sav) and the rows. A
   missing driver row = id + OpenState 1 + flag 1, and its base-character row (state 3) when missing; a missing vehicle row =
   id + OpenState 1. A row that exists is NEVER rewritten; nothing new = no write.

   account.sav: u32 0x01020304, u32 version, u32 data offset; then (hash u32, word u32) pairs from 0x28 up to the data offset;
   an array's word is its file offset: u32 count, then the elements (BoolArray: bits). */
#ifndef CHEATS_LAUNCH_H
#define CHEATS_LAUNCH_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>

enum { CL_BOOL = 1, CL_INT, CL_UINT, CL_ROWS = 512 };
typedef struct { int have; uint32_t hash; int kind; uint32_t n; size_t at; /* file offset of the first element */ } ClCol;
typedef struct { ClCol id, open, flag, state; } ClTab;

static uint32_t cl_u32(const uint8_t* d, size_t o){ uint32_t v; memcpy(&v, d + o, 4); return v; }
static int cl_refuse(char* why, size_t wn, const char* s){ snprintf(why, wn, "%s", s); return -1; }

/* the column's place in the file: its hash once among the pairs, its count as the table says, inside the file */
static int cl_place(const uint8_t* d, size_t len, ClCol* c, char* why, size_t wn){
  uint32_t data_at = cl_u32(d, 8); int seen = 0; uint32_t w = 0;
  for (size_t o = 0x28; o + 8 <= data_at; o += 8) if (cl_u32(d, o) == c->hash) { if (seen) return cl_refuse(why, wn, "an array twice"); seen = 1; w = cl_u32(d, o + 4); }
  if (!seen) return cl_refuse(why, wn, "an array is not in the save");
  if (w < data_at || (size_t)w + 4 > len) return cl_refuse(why, wn, "an array outside the file");
  if (cl_u32(d, w) != c->n) return cl_refuse(why, wn, "an array has another number of rows");
  size_t bytes = c->kind == CL_BOOL ? (c->n + 7) / 8 : (size_t)4 * c->n;
  if ((size_t)w + 4 + bytes > len) return cl_refuse(why, wn, "an array runs past the file");
  c->at = (size_t)w + 4; return 0;
}
static long cl_row_of(const uint8_t* d, const ClCol* id, uint32_t ident){ for (uint32_t i = 0; i < id->n; i++) if (cl_u32(d, id->at + 4 * (size_t)i) == ident) return (long)i; return -1; }
static long cl_free_row(const uint8_t* d, const ClCol* id){ long r = 0; for (uint32_t i = 0; i < id->n; i++) if (cl_u32(d, id->at + 4 * (size_t)i)) r = (long)i + 1; return r >= (long)id->n ? -1 : r; }
static int cl_put(uint8_t* d, const ClCol* c, long row, uint32_t v){
  if (row < 0 || row >= (long)c->n) return -1;
  if (c->kind == CL_BOOL) { uint8_t* b = d + c->at + (row >> 3); if (v) *b |= (uint8_t)(1 << (row & 7)); else *b &= (uint8_t)~(1 << (row & 7)); }
  else memcpy(d + c->at + 4 * (size_t)row, &v, 4);
  return 0;
}

/* d: the save's bytes, changed in place (same length). -> rows added (0 = nothing to do), -1 refused (why; d is then NOT to be used) */
static int cl_mkw_unlock_bytes(uint8_t* d, size_t len, const char* table_text, char* why, size_t wn){
  ClTab drv, veh, base; memset(&drv, 0, sizeof drv); memset(&veh, 0, sizeof veh); memset(&base, 0, sizeof base);
  static uint32_t did[CL_ROWS], dbase[CL_ROWS], vid[CL_ROWS]; int nd = 0, nv = 0;
  char* text = strdup(table_text); if (!text) return cl_refuse(why, wn, "no memory");
  int bad = 0; char* save1 = 0;
  for (char* line = strtok_r(text, "\n", &save1); line && !bad; line = strtok_r(0, "\n", &save1)) {
    char* h = strchr(line, '#'); if (h) *h = 0;
    char* f[8]; int nf = 0; char* save2 = 0;
    for (char* t = strtok_r(line, " \t\r", &save2); t && nf < 8; t = strtok_r(0, " \t\r", &save2)) f[nf++] = t;
    if (!nf) continue;
    char* e1 = 0; char* e2 = 0;
    if (!strcmp(f[0], "col") && nf == 6) {
      ClTab* t = !strcmp(f[1], "driver") ? &drv : !strcmp(f[1], "vehicle") ? &veh : !strcmp(f[1], "base") ? &base : 0;
      ClCol* c = !t ? 0 : !strcmp(f[2], "id") ? &t->id : !strcmp(f[2], "open") ? &t->open : !strcmp(f[2], "flag") ? &t->flag : !strcmp(f[2], "state") ? &t->state : 0;
      int kind = !strcmp(f[4], "BoolArray") ? CL_BOOL : !strcmp(f[4], "IntArray") ? CL_INT : !strcmp(f[4], "UIntArray") ? CL_UINT : 0;
      unsigned long hsh = strtoul(f[3], &e1, 16), n = strtoul(f[5], &e2, 10);
      if (!c || !kind || *e1 || *e2 || !n || n > 100000) { bad = 1; break; }
      c->have = 1; c->hash = (uint32_t)hsh; c->kind = kind; c->n = (uint32_t)n;
    } else if (!strcmp(f[0], "driver") && nf == 5) {
      unsigned long a = strtoul(f[1], &e1, 16), b = strtoul(f[3], &e2, 16);
      if (*e1 || *e2 || nd >= CL_ROWS) { bad = 1; break; }
      did[nd] = (uint32_t)a; dbase[nd] = (uint32_t)b; nd++;
    } else if (!strcmp(f[0], "vehicle") && nf == 3) {
      unsigned long a = strtoul(f[1], &e1, 16);
      if (*e1 || nv >= CL_ROWS) { bad = 1; break; }
      vid[nv++] = (uint32_t)a;
    } else bad = 1;
  }
  free(text);
  if (bad) return cl_refuse(why, wn, "a line of the unlock table is not understood");
  if (!drv.id.have || !drv.open.have || !drv.flag.have || !veh.id.have || !veh.open.have || !base.id.have || !base.state.have) return cl_refuse(why, wn, "the unlock table has not every column");
  if (drv.id.kind != CL_UINT || veh.id.kind != CL_UINT || base.id.kind != CL_UINT) return cl_refuse(why, wn, "an id column is not a UIntArray");
  if (len < 0x30 || cl_u32(d, 0) != 0x01020304) return cl_refuse(why, wn, "not an account.sav");
  { uint32_t data_at = cl_u32(d, 8); if (data_at <= 0x28 || data_at > len) return cl_refuse(why, wn, "bad data offset"); }
  ClCol* all[] = { &drv.id, &drv.open, &drv.flag, &veh.id, &veh.open, &veh.flag, &base.id, &base.state };
  for (int i = 0; i < 8; i++) if (all[i]->have && cl_place(d, len, all[i], why, wn)) return -1;
  if (drv.open.n != drv.id.n || drv.flag.n != drv.id.n || veh.open.n != veh.id.n || base.state.n != base.id.n) return cl_refuse(why, wn, "the columns of a table differ in length");
  int added = 0;
  for (int i = 0; i < nd; i++) {
    if (cl_row_of(d, &drv.id, did[i]) < 0) {
      long r = cl_free_row(d, &drv.id); if (r < 0) return cl_refuse(why, wn, "a table is full");
      cl_put(d, &drv.id, r, did[i]); cl_put(d, &drv.open, r, 1); cl_put(d, &drv.flag, r, 1); added++;
    }
    if (cl_row_of(d, &base.id, dbase[i]) < 0) {
      long r = cl_free_row(d, &base.id); if (r < 0) return cl_refuse(why, wn, "a table is full");
      cl_put(d, &base.id, r, dbase[i]); cl_put(d, &base.state, r, 3); added++;
    }
  }
  for (int i = 0; i < nv; i++) if (cl_row_of(d, &veh.id, vid[i]) < 0) {
    long r = cl_free_row(d, &veh.id); if (r < 0) return cl_refuse(why, wn, "a table is full");
    cl_put(d, &veh.id, r, vid[i]); cl_put(d, &veh.open, r, 1); added++;
  }
  return added;
}

static uint8_t* cl_read(const char* p, size_t* n, size_t max){
  struct stat st; if (lstat(p, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0 || (size_t)st.st_size > max) return 0;
  FILE* f = fopen(p, "rb"); if (!f) return 0;
  uint8_t* b = malloc((size_t)st.st_size + 1); size_t got = b ? fread(b, 1, (size_t)st.st_size, f) : 0; fclose(f);
  if (!b || got != (size_t)st.st_size) { free(b); return 0; }
  b[got] = 0; *n = got; return b;
}

/* save_dir, data_dir end in a separator. The file from before is kept first as <data>cheats-launch-backup/account.sav.<time>,
   read back and compared; the new file is written beside the save, synced, and put in place in one step.
   -> rows added (0 nothing to do or no save yet), -1 not done (msg says why; the save is untouched unless msg says otherwise) */
static int cl_mkw_unlock(const char* save_dir, const char* data_dir, const char* table_path, char* msg, size_t mn){
  char path[1600], dir[1600], bak[1700], tmp[1700]; msg[0] = 0;
  snprintf(path, sizeof path, "%suser/Play/account.sav", save_dir);
  size_t n = 0, tn = 0, bn = 0;
  uint8_t* old = cl_read(path, &n, 64u << 20); if (!old) return 0;     /* no save yet (or not a plain file): nothing to do */
  uint8_t* table = cl_read(table_path, &tn, 1u << 20);
  if (!table) { free(old); snprintf(msg, mn, "characters and vehicles NOT unlocked, the save is untouched (no unlock table)"); return -1; }
  uint8_t* neu = malloc(n); char why[160];
  if (!neu) { free(old); free(table); snprintf(msg, mn, "characters and vehicles NOT unlocked, the save is untouched (no memory)"); return -1; }
  memcpy(neu, old, n);
  int added = cl_mkw_unlock_bytes(neu, n, (const char*)table, why, sizeof why); free(table);
  if (added < 0) { free(old); free(neu); snprintf(msg, mn, "characters and vehicles NOT unlocked, the save is untouched (%s)", why); return -1; }
  if (!added) { free(old); free(neu); return 0; }
  int rc = -1; FILE* f = 0; uint8_t* back = 0;
  snprintf(dir, sizeof dir, "%scheats-launch-backup", data_dir); mkdir(dir, 0755);
  time_t now = time(0); struct tm tmv; localtime_r(&now, &tmv); char stamp[32]; strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &tmv);
  snprintf(bak, sizeof bak, "%s/account.sav.%s", dir, stamp); snprintf(tmp, sizeof tmp, "%s.unlock-tmp", path);
  struct stat st;
  if (!lstat(bak, &st)) { snprintf(msg, mn, "characters and vehicles NOT unlocked, the save is untouched (backup name taken)"); goto out; }
  f = fopen(bak, "wb");
  if (!f || fwrite(old, 1, n, f) != n || fflush(f) || fsync(fileno(f))) { if (f) fclose(f); f = 0; snprintf(msg, mn, "characters and vehicles NOT unlocked, the save is untouched (the backup could not be written)"); goto out; }
  fclose(f); f = 0;
  back = cl_read(bak, &bn, 64u << 20);
  if (!back || bn != n || memcmp(back, old, n)) { snprintf(msg, mn, "characters and vehicles NOT unlocked, the save is untouched (the backup differs)"); goto out; }
  f = fopen(tmp, "wb");
  if (!f || fwrite(neu, 1, n, f) != n || fflush(f) || fsync(fileno(f))) { if (f) fclose(f); f = 0; remove(tmp); snprintf(msg, mn, "characters and vehicles NOT unlocked, the save is untouched (the new file could not be written)"); goto out; }
  fclose(f); f = 0;
  if (rename(tmp, path)) { remove(tmp); snprintf(msg, mn, "characters and vehicles NOT unlocked, the save is untouched (the new file could not be put in place)"); goto out; }
  snprintf(msg, mn, "%d characters / vehicles unlocked in the save (the file from before: cheats-launch-backup/account.sav.%s)", added, stamp);
  rc = added;
out:
  free(old); free(neu); free(back);
  return rc;
}
#endif
