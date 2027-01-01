/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the GNU Affero General Public License v3.0, see LICENSE.txt and NOTICE.txt.
   Forks and derived works have to keep the credit to SwitchRecomp by MZ Labs and the startup screen. */
/* The controller applet asks for controllers for a mode that takes Joy-Cons in pairs only (Nintendo Switch Sports Resort's Archery), and
   they are held one per player (2026-12-30): does the player have to combine them? Header-only, tested by tests/pair_ask_test.c.
   styles: what the game takes (npad style bits 2 the pair, 3 / 4 a lone left / right one; the Joy-Con 2 forms folded in, svc_hid.c
   style_sup); mn: the players it asks for at least; plays[s]: seat s is a player; kind[s]: 'L' / 'R' a lone Joy-Con, anything else not.
   Yes only when too few players hold something the mode takes and combining the lefts and rights here brings enough */
#ifndef PAIR_ASK_H
#define PAIR_ASK_H
static inline int pair_ask(unsigned styles, int mn, const char* plays, const char* kind, int seats) {
  if(!(styles & 1u << 2) || (styles & (1u << 3 | 1u << 4))) return 0;
  int ok = 0, l = 0, r = 0;
  for(int s = 0; s < seats; s++) {
    if(kind[s] == 'L') l++;
    else if(kind[s] == 'R') r++;
    else ok += plays[s] != 0;
  }
  return ok < mn && ok + (l < r ? l : r) >= mn;
}
#endif
