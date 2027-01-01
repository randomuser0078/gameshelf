/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the GNU Affero General Public License v3.0, see LICENSE.txt and NOTICE.txt.
   Forks and derived works have to keep the credit to SwitchRecomp by MZ Labs and the startup screen. */
/* The player's own Miis and what the Mii editor applet answers (b51, 2026-12-30). There is no Mii editor here: "make a Mii" is answered as a player
   who saves the editor's starting Mii at once (nxnative's answer for Sports Resort, MIT), "edit this Mii" as one who closes it with no change.
   The Miis made that way are kept in one file at the top of the game's save folder (beside user/ and system/, where no game can see it), so save
   snapshots, exports and uninstall take it along. No rt.h on purpose: tests/mii_db_test.c builds it alone. */
#ifndef MII_DB_H
#define MII_DB_H
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum { MII_CI = 0x58, MII_DB_MAX = 100, MII_EDIT_SHOW = 0, MII_EDIT_APPEND = 1, MII_EDIT_EDIT = 5, MII_EDIT_IN = 0x100, MII_EDIT_CI_AT = 0xC };
typedef struct {
  int n, loaded;
  char path[1500];              /* "" = kept for this run only */
  uint8_t ci[MII_DB_MAX][MII_CI];
} MiiDb;
static const char k_mii_magic[8] = "SWRMII1"; /* then u32 count, then the CharInfos */

static inline void mii_db_load(MiiDb* d, const char* path) {
  if(d->loaded) return;
  d->loaded = 1;
  snprintf(d->path, sizeof d->path, "%s", path);
  FILE* f = d->path[0] ? fopen(d->path, "rb") : NULL;
  if(!f) return;
  char m[8];
  uint32_t n = 0;
  if(fread(m, 1, 8, f) == 8 && !memcmp(m, k_mii_magic, 8) && fread(&n, 4, 1, f) == 1 && n <= MII_DB_MAX && fread(d->ci, MII_CI, n, f) == n) d->n = (int)n;
  else memset(d->ci, 0, sizeof d->ci);
  fclose(f);
}

/* written beside and renamed, so a crash leaves the old list. 1 = kept on disk */
static inline int mii_db_save(const MiiDb* d) {
  if(!d->path[0]) return 0;
  char tmp[1520];
  snprintf(tmp, sizeof tmp, "%s.new", d->path);
  FILE* f = fopen(tmp, "wb");
  if(!f) return 0;
  uint32_t n = (uint32_t)d->n;
  int ok = fwrite(k_mii_magic, 1, 8, f) == 8 && fwrite(&n, 4, 1, f) == 1 && fwrite(d->ci, MII_CI, n, f) == n;
  if(fclose(f)) ok = 0;
#if defined(_WIN32)
  if(ok) remove(d->path); /* rename does not replace there */
#endif
  if(ok && rename(tmp, d->path)) ok = 0;
  if(!ok) remove(tmp);
  return ok;
}

/* a Mii is found by its create id, its first 16 bytes; an all-zero one is nobody's */
static inline int mii_db_find(const MiiDb* d, const uint8_t* id) {
  static const uint8_t none[16];
  if(!id || !memcmp(id, none, 16)) return -1;
  for(int i = 0; i < d->n; i++)
    if(!memcmp(d->ci[i], id, 16)) return i;
  return -1;
}

/* a copy of base under a create id of its own (a v4 uuid out of seed). Its place, -1 when the list is full */
static inline int mii_db_append(MiiDb* d, const uint8_t base[MII_CI], uint64_t seed) {
  if(d->n >= MII_DB_MAX) return -1;
  uint8_t* c = d->ci[d->n];
  memcpy(c, base, MII_CI);
  do {
    for(int k = 0; k < 2; k++) { /* splitmix64 */
      uint64_t z = (seed += 0x9E3779B97F4A7C15ull);
      z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
      z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
      z ^= z >> 31;
      memcpy(c + 8 * k, &z, 8);
    }
    c[6] = (uint8_t)((c[6] & 0x0F) | 0x40);
    c[8] = (uint8_t)((c[8] & 0x3F) | 0x80);
  } while(mii_db_find(d, c) >= 0); /* n does not count the new one yet */
  return d->n++;
}

/* the editor's answer: out gets it, its size is returned. mode: the argument's (-1 = none seen). ci: the Mii to edit. answer 0 = always "cancelled"
   { u32 result (0 made, 1 cancelled); s32 index }; an edited Mii comes back whole: { u32 result; CharInfo }, 0x80 bytes. *made = its place, or -1 */
static inline uint32_t mii_edit_answer(MiiDb* d, int answer, int mode, const uint8_t* ci, const uint8_t base[MII_CI], uint64_t seed, uint8_t out[0x80], int* made) {
  uint32_t res = 1;
  int32_t idx = -1;
  uint32_t n = 0x20;
  memset(out, 0, 0x80);
  *made = -1;
  if(answer && mode == MII_EDIT_APPEND && (idx = mii_db_append(d, base, seed)) >= 0) {
    res = 0;
    *made = idx;
  } else if(answer && mode == MII_EDIT_EDIT && ci) {
    memcpy(out, &(uint32_t){0}, 4);
    memcpy(out + 4, ci, MII_CI);
    return 0x80;
  }
  memcpy(out, &res, 4);
  memcpy(out + 4, &idx, 4);
  return n;
}
#endif
