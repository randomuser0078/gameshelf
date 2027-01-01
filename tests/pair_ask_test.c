/* gcc -Wall -Iruntime -o /tmp/t tests/pair_ask_test.c && /tmp/t : runtime/pair_ask.h */
#include "../runtime/pair_ask.h"
#include <stdio.h>
static int bad;
static void t(const char* what, int want, unsigned styles, int mn, const char* kind) { /* kind: L R J pair, P another controller, - nobody */
  char plays[4], k[4];
  for(int i = 0; i < 4; i++) { plays[i] = kind[i] != '-'; k[i] = kind[i] == '-' ? 0 : kind[i]; }
  int got = pair_ask(styles, mn, plays, k, 4);
  if(got != want) { bad++; printf("FAIL %s: %d, want %d\n", what, got, want); }
}
int main(void) {
  t("Archery (styles 6, 1 player), separated", 1, 0x6, 1, "LR--");
  t("Archery, right one first", 1, 0x6, 1, "RL--");
  t("Archery, a pair already", 0, 0x6, 1, "J---");
  t("Archery, only one Joy-Con here", 0, 0x6, 1, "R---");
  t("a mode for lone Joy-Cons (1a)", 0, 0x1a, 2, "LR--");
  t("the title (1f takes everything)", 0, 0x1f, 1, "LR--");
  t("another controller is Player 1", 0, 0x7, 1, "PLR-");
  t("two players, a controller and two halves", 1, 0x7, 2, "PLR-");
  t("two pairs asked for, one could be made", 0, 0x6, 2, "LR--");
  t("two pairs asked for, two could be made", 1, 0x6, 2, "LRLR");
  t("nobody asked for", 0, 0x6, 0, "LR--");
  t("no pairs taken", 0, 0x1, 1, "LR--");
  printf(bad ? "%d FAILED\n" : "all right\n", bad);
  return bad != 0;
}
