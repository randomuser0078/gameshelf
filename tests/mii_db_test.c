/* runtime/mii_db.h: the Mii list's file and the editor's answers. gcc -std=gnu11 -fsanitize=address,undefined tests/mii_db_test.c */
#include "../runtime/mii_db.h"
#include <stdlib.h>
#include <unistd.h>
static int bad, all;
#define CHECK(c, w) do { all++; if(!(c)) { bad++; printf("FAIL %d: %s\n", __LINE__, w); } } while(0)
int main(void) {
  char dir[] = "/tmp/mii_testXXXXXX", p[200];
  if(!mkdtemp(dir)) return 2;
  snprintf(p, sizeof p, "%s/mii_database.bin", dir);
  uint8_t base[MII_CI], out[0x80];
  int made;
  uint32_t r; int32_t ix;
  for(int i = 0; i < MII_CI; i++) base[i] = (uint8_t)(i + 1);
  static MiiDb a, b, c;
  mii_db_load(&a, p);
  CHECK(a.n == 0, "no file: empty");
  CHECK(mii_edit_answer(&a, 1, MII_EDIT_APPEND, NULL, base, 7, out, &made) == 0x20 && made == 0, "append makes the first");
  memcpy(&r, out, 4); memcpy(&ix, out + 4, 4);
  CHECK(r == 0 && ix == 0, "answered: made, at 0");
  mii_edit_answer(&a, 1, MII_EDIT_APPEND, NULL, base, 7, out, &made); /* the same seed: still an id of its own */
  CHECK(made == 1 && memcmp(a.ci[0], a.ci[1], 16) && !memcmp(a.ci[1] + 16, base + 16, MII_CI - 16), "a second one, only the id differs");
  CHECK((a.ci[0][6] >> 4) == 4 && (a.ci[0][8] >> 6) == 2, "v4 uuid");
  CHECK(mii_db_save(&a) == 1, "saved");
  mii_db_load(&b, p);
  CHECK(b.n == 2 && !memcmp(a.ci, b.ci, sizeof a.ci), "read back");
  CHECK(mii_db_find(&b, a.ci[1]) == 1 && mii_db_find(&b, base) == -1 && mii_db_find(&b, (uint8_t[16]){0}) == -1, "find");
  CHECK(mii_edit_answer(&a, 1, MII_EDIT_EDIT, a.ci[1], base, 7, out, &made) == 0x80 && made == -1 && !memcmp(out + 4, a.ci[1], MII_CI) && !out[0] && a.n == 2, "edit: unchanged");
  for(int m = -1; m < 6; m++) for(int on = 0; on < 2; on++) {
    if(on && (m == 1 || m == 5)) continue;
    mii_edit_answer(&a, on, m, a.ci[0], base, 7, out, &made); memcpy(&r, out, 4); memcpy(&ix, out + 4, 4);
    CHECK(r == 1 && ix == -1 && a.n == 2, "everything else, or switched off: cancelled");
  }
  while(a.n < MII_DB_MAX) mii_db_append(&a, base, 9);
  CHECK(mii_db_save(&a), "full list saved"); mii_db_load(&c, p); CHECK(c.n == 100, "full list read");
  mii_edit_answer(&a, 1, MII_EDIT_APPEND, NULL, base, 7, out, &made); memcpy(&r, out, 4);
  CHECK(r == 1 && made == -1, "full: cancelled");
  CHECK(truncate(p, 500) == 0, "cut"); static MiiDb d; mii_db_load(&d, p); CHECK(d.n == 0, "a damaged file reads as empty");
  static MiiDb e; mii_db_load(&e, ""); CHECK(!mii_db_save(&e), "no path: this run only");
  unlink(p); rmdir(dir);
  printf("mii_db_test: %d checks, %d failed\n", all, bad);
  return bad != 0;
}
