/* Switch 2 Joy-Cons on the home screen (2026-12-30). SDL does not know them over Bluetooth, so Game Shelf talks to them itself, with the
   files the games' runtime uses (joy2_link.c, joy2_pad.h, joy2_proto.h: copies of gameshelf-recomp's runtime/joy2, kept in step by hand).
   The Joy-Cons connected here show as one more controller, a left and a right one as a pair, one alone as a Joy-Con held sideways; with
   Joy-Cons separated, a left and a right one as two.
   A game takes them over: j2s_hold(1) lets go of them before it starts (a press of a button then connects them to the game, which looks
   for them itself), j2s_hold(0) looks for them again when it has ended. */
#ifndef JOY2_SHELF_H
#define JOY2_SHELF_H
#ifdef __cplusplus
extern "C" {
#endif
/* starts looking (once). find: the path of tools/joy2/joy2_find.py; nothing starts when it is not there */
void j2s_start(const char* python, const char* find);
void j2s_hold(int on);
void j2s_away(int on);                /* 1: Game Shelf is not the window in front: no searching until it is again */
/* Which controllers they are: 0 = the only one, a pair or whichever half is here; with j2s_split(1) (Separate Joy-Cons) 1 = the left one and
   2 = the right one, each on its own. A function asked about one that is not here answers 0 */
void j2s_split(int on);
int j2s_at(int i);                    /* the i-th controller here now (0, 1, 2), -1: no more */
int j2s_kind(int which);              /* 'J' a pair, 'L' / 'R' one alone, 0 not here */
void j2s_serial(int which, char* out, int n); /* as the games' runtime names it (joy2_seat.h j2_make), n >= 24 */
int j2s_button(int which, int sdl_button);    /* SDL_GameControllerButton numbers, as SDL answers for Switch 1 Joy-Cons */
int j2s_axis(int which, int sdl_axis);
void j2s_rumble(int which, unsigned low, unsigned high, unsigned ms); /* 0..65535 */
int j2s_known(char* out, int n);      /* "<adapter> <address>/<p|r> ..." of the Joy-Cons connected now, for the game (SWR_JOY2_KNOWN); how many */
/* The Joy-Cons that have connected here, for the Add controller page: BlueZ holds no device of theirs (the pairing is in the Joy-Con).
   j2s_keep: the file they are kept in (read now, written at each change). j2s_row: the i-th one: its address (18 bytes) and side
   (0 left, 1 right, -1 not known yet); answers 2 connected, 1 connecting, 0 not here now, -1 no more. j2s_drop: off the list */
void j2s_keep(const char* path);
int j2s_row(int i, char* addr, int* right);
void j2s_drop(const char* addr);
void j2s_stop(void);                  /* at exit: lets go of them */
#ifdef __cplusplus
}
#endif
#endif
