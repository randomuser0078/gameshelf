/* pad_tune.h on its own (b24, 2026-12-10). gcc -O1 -o /tmp/pad_tune_test tests/pad_tune_test.c -lm && /tmp/pad_tune_test */
#include "../runtime/pad_tune.h"

static int fails;
#define CHECK(c)                                               \
  do {                                                         \
    if(!(c)) {                                                 \
      printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c);       \
      fails++;                                                 \
    }                                                          \
  } while(0)

static int32_t old_dz(int32_t v) { /* backend_x11.c dz() before b24 */
  return (v > -7000 && v < 7000) ? 0 : v;
}

int main(void) {
  PadTune t, tab[PT_MAX];
  char s[2048];

  /* defaults: every stick position comes out exactly as before b24 */
  pt_default(&t, "abc");
  CHECK(pt_is_default(&t));
  long diff = 0;
  for(int32_t x = -32768; x <= 32767; x += 97)
    for(int32_t y = -32768; y <= 32767; y += 1013)
      for(int k = 0; k < 2; k++) {
        int32_t a = x, b = y;
        pt_stick(&t, k, &a, &b);
        diff += a != old_dz(x) || b != old_dz(y);
      }
  CHECK(diff == 0);

  /* invert alone keeps the old dead zone */
  t.inv[0] = 3;
  int32_t a = 10000, b = -20000;
  pt_stick(&t, 0, &a, &b);
  CHECK(a == -10000 && b == 20000);
  a = 5000, b = -32768;
  pt_stick(&t, 0, &a, &b);
  CHECK(a == 0 && b == 32767);
  a = 10000, b = 0;
  pt_stick(&t, 1, &a, &b);
  CHECK(a == 10000); /* the other stick untouched */

  /* a changed dead zone: round, and rescaled from zero just past it */
  pt_default(&t, "abc");
  t.dz[0] = 10;
  a = 3000, b = 0; /* inside 10% */
  pt_stick(&t, 0, &a, &b);
  CHECK(a == 0 && b == 0);
  a = 2200, b = 2200; /* 3111 from the centre: inside 3277 */
  pt_stick(&t, 0, &a, &b);
  CHECK(a == 0 && b == 0);
  a = 3600, b = 0; /* just past: small */
  pt_stick(&t, 0, &a, &b);
  CHECK(a > 0 && a < 400 && b == 0);
  a = 32767, b = 0;
  pt_stick(&t, 0, &a, &b);
  CHECK(a == 32767 && b == 0);
  a = 0, b = -32768;
  pt_stick(&t, 0, &a, &b);
  CHECK(a == 0 && b == -32767);
  a = 32767, b = 32767; /* a square pad's corner: clipped to full tilt on the diagonal */
  pt_stick(&t, 0, &a, &b);
  CHECK(a > 23000 && a < 23200 && a == b);
  /* dead zone 0: nothing lost */
  t.dz[0] = 0;
  a = 1, b = 0;
  pt_stick(&t, 0, &a, &b);
  CHECK(a == 1 && b == 0);

  /* sensitivity: 150 reaches full tilt two thirds of the way out, 50 only half */
  pt_default(&t, "abc");
  t.dz[1] = 0;
  t.sens[1] = 150;
  a = 21845, b = 0;
  pt_stick(&t, 1, &a, &b);
  CHECK(a >= 32766);
  a = 10000, b = 0;
  pt_stick(&t, 1, &a, &b);
  CHECK(a == 15000);
  t.sens[1] = 50;
  a = 32767, b = 0;
  pt_stick(&t, 1, &a, &b);
  CHECK(a == 16384);

  /* parse / format */
  int n = pt_parse("aa,30,21,120,100,2,0,50,150,1|bb,21,21,100,100,0,0,100,100,0|cc,99,-5,9999,1,7,9,500,0,9", tab, PT_MAX);
  CHECK(n == 2); /* bb is all defaults: dropped */
  CHECK(!strcmp(tab[0].id, "aa") && tab[0].dz[0] == 30 && tab[0].sens[0] == 120 && tab[0].inv[0] == 2 && tab[0].rumble == 50 &&
        tab[0].gyro == 150 && tab[0].ginv == 1);
  CHECK(!strcmp(tab[1].id, "cc") && tab[1].dz[0] == 50 && tab[1].dz[1] == 0 && tab[1].sens[0] == 200 && tab[1].sens[1] == 50 &&
        tab[1].inv[0] == 3 && tab[1].inv[1] == 3 && tab[1].rumble == 100 && tab[1].gyro == 25 && tab[1].ginv == 3);
  pt_format(tab, n, s, sizeof s);
  CHECK(!strcmp(s, "aa,30,21,120,100,2,0,50,150,1|cc,50,0,200,50,3,3,100,25,3"));
  PadTune back[PT_MAX];
  CHECK(pt_parse(s, back, PT_MAX) == 2 && !memcmp(back, tab, 2 * sizeof *tab));
  /* short entries keep defaults; junk is skipped; a later entry for the same id wins */
  n = pt_parse("dd,40|bad id,30|ee,x,30|dd,21,21,100,100,0,0,0,100,0||", tab, PT_MAX);
  CHECK(n == 2);
  CHECK(!strcmp(tab[0].id, "dd") && tab[0].dz[0] == 21 && tab[0].rumble == 0);
  CHECK(!strcmp(tab[1].id, "ee") && tab[1].dz[0] == 21 && tab[1].dz[1] == 30);
  CHECK(pt_parse("", tab, PT_MAX) == 0 && pt_parse(NULL, tab, PT_MAX) == 0);
  /* an entry back to defaults removes the controller */
  n = pt_parse("aa,30", tab, PT_MAX);
  n = pt_parse("aa,30|aa,21", tab, PT_MAX);
  CHECK(n == 0);
  pt_format(tab, n, s, sizeof s);
  CHECK(!strcmp(s, ""));
  /* find / put */
  n = 0;
  t = pt_find(tab, n, "zz");
  CHECK(pt_is_default(&t) && !strcmp(t.id, "zz"));
  t.rumble = 30;
  n = pt_put(tab, n, PT_MAX, &t);
  CHECK(n == 1 && pt_find(tab, n, "zz").rumble == 30);
  t.rumble = 100;
  n = pt_put(tab, n, PT_MAX, &t);
  CHECK(n == 0);
  for(int i = 0; i < PT_MAX + 3; i++) {
    PadTune u;
    char id[16];
    snprintf(id, sizeof id, "id%d", i);
    pt_default(&u, id);
    u.gyro = 200;
    n = pt_put(tab, n, PT_MAX, &u);
  }
  CHECK(n == PT_MAX && !strcmp(tab[0].id, "id3") && !strcmp(tab[PT_MAX - 1].id, "id18"));
  /* a full table still formats into the ini line's room, whole entries only */
  char small[60];
  pt_format(tab, n, small, sizeof small);
  CHECK(strlen(small) < sizeof small && (strlen(small) == 0 || small[strlen(small) - 1] != '|'));
  CHECK(pt_parse(small, back, PT_MAX) >= 1);

  printf("%s (%d failed)\n", fails ? "FAIL" : "PASS", fails);
  return fails != 0;
}
