/* bind_edit.h on its own (2026-12-09): the pause menu's binding rules, which must match Game Shelf's (gameshelf src/bindings.cpp).
   gcc -O1 -Wall -o /tmp/bind_edit_test tests/bind_edit_test.c && /tmp/bind_edit_test */
#include <stdlib.h>
#include "../runtime/bind_edit.h"

static int fails;
#define CHECK(c) do{ if(!(c)){ printf("FAIL %s:%d %s\n",__FILE__,__LINE__,#c); fails++; } }while(0)
#define SAME(a,b) do{ if(strcmp((a),(b))){ printf("FAIL %s:%d\n  got  \"%s\"\n  want \"%s\"\n",__FILE__,__LINE__,(a),(b)); fails++; } }while(0)
static int act(const char* a){ for(int i = 0; i < BE_ACTIONS; i++) if(!strcmp(BE_ACTION[i], a)) return i; return -1; }

int main(void){
  char o[2048], k[256];
  /* controller: which button does what */
  CHECK(be_pad_button_of("switch", "", "a") == 0);
  CHECK(be_pad_button_of("xbox", "", "a") == 1);   /* bottom = A on an Xbox layout */
  CHECK(be_pad_button_of("switch", "south:a east:b", "a") == 1);
  CHECK(be_pad_button_of("switch", "east:none", "a") == -1);
  /* binding swaps: A to the bottom button, B moves to the right one */
  CHECK(be_pad_bind("switch", "", "a", 1, o, sizeof o)); SAME(o, "east:b south:a");
  /* binding back to the layout writes nothing */
  CHECK(be_pad_bind("switch", "east:b south:a", "a", 0, o, sizeof o)); SAME(o, "");
  /* xbox: differences from the xbox layout only */
  CHECK(be_pad_bind("xbox", "", "a", 0, o, sizeof o)); SAME(o, "east:a south:b");
  /* ZL onto R: R moves to ZL's button */
  CHECK(be_pad_bind("switch", "", "zl", 7, o, sizeof o)); SAME(o, "r:zl zl:r");
  /* an extra button does it as well; again takes it away; others in the map stay */
  CHECK(be_pad_bind("switch", "south:a east:b", "y", PAD_EXTRA_SHIFT + 0, o, sizeof o)); SAME(o, "east:b south:a paddle1:y");
  CHECK(be_pad_extras_of(o, "y") == 1u);
  CHECK(be_pad_bind("switch", o, "y", PAD_EXTRA_SHIFT + 0, k, sizeof k)); SAME(k, "east:b south:a");
  /* aliases and junk read as the runtime reads them */
  CHECK(be_pad_button_of("switch", "cross:a bogus:a east:zz", "a") == 0);   /* east:zz skipped: east and south both do A, the first one shows (as Game Shelf) */
  CHECK(be_pad_button_of("switch", "cross:a bogus:a east:zz", "b") == -1);
  CHECK(!be_pad_bind("switch", "", "ls_up", 0, o, sizeof o));   /* stick directions are not buttons */

  /* keyboard: the defaults */
  CHECK(be_keys_of("", act("a"), k, sizeof k) == 2); SAME(k, "x space");
  CHECK(be_keys_of("", act("ls_up"), k, sizeof k) == 1); SAME(k, "w");
  /* binding adds the key to the action, after its last key, and takes it from others (1 = added) */
  CHECK(be_key_bind("x:a space:a z:b", act("a"), "z", o, sizeof o) == 1); SAME(o, "x:a space:a z:a");
  CHECK(be_key_bind("x:a space:a z:b c:x", act("b"), "x", o, sizeof o) == 1); SAME(o, "space:a z:b x:b c:x");
  CHECK(be_key_bind("x:a", act("zr"), "Shift_L", o, sizeof o) == 1); SAME(o, "x:a Shift_L:zr");
  /* a key the action already has is taken off (2), the others stay */
  CHECK(be_key_bind("x:a space:a z:b", act("a"), "space", o, sizeof o) == 2); SAME(o, "x:a z:b");
  CHECK(be_key_bind("x:a space:a z:b", act("b"), "z", o, sizeof o) == 2); SAME(o, "x:a space:a");
  CHECK(be_key_has("x:a space:a", act("a"), "space") && !be_key_has("x:a space:a", act("a"), "pace") && !be_key_has("x:a", act("b"), "x"));
  /* an action holds BE_KEYS_MAX keys: one more changes nothing (3), taking one off still works */
  CHECK(be_key_bind("q:a w:a e:a r:a z:b", act("a"), "t", o, sizeof o) == 3); SAME(o, "q:a w:a e:a r:a z:b");
  CHECK(be_key_bind("q:a w:a e:a r:a z:b", act("a"), "w", o, sizeof o) == 2); SAME(o, "q:a e:a r:a z:b");
  /* from the empty (default) map: the whole default table is written with the change */
  CHECK(be_key_bind("", act("a"), "f", o, sizeof o));
  CHECK(be_keys_of(o, act("a"), k, sizeof k) == 3); SAME(k, "x space f");
  CHECK(be_keys_of(o, act("b"), k, sizeof k) == 1); SAME(k, "z");
  /* reserved keys never bind */
  CHECK(!be_key_bind("", act("a"), "Escape", o, sizeof o));
  CHECK(!be_key_bind("", act("a"), "F1", o, sizeof o));
  CHECK(!be_key_bind("", act("a"), "F12", o, sizeof o));
  CHECK(be_key_bind("", act("a"), "F", o, sizeof o));   /* the letter F is fine */
  CHECK(!be_key_bind("", act("a"), "Super_L", o, sizeof o));
  /* mouse buttons bind like keys */
  CHECK(be_key_bind("", act("y"), "mouse_left", o, sizeof o)); CHECK(be_keys_of(o, act("y"), k, sizeof k) == 2); SAME(k, "v mouse_left");
  CHECK(key_mouse_code("mouse_left") == KEY_MOUSE_BASE + 1 && key_mouse_code("mouse_x") == 0);
  SAME(be_key_label("mouse_left", k, sizeof k), "Left click");
  /* labels */
  SAME(be_key_label("Return", k, sizeof k), "Enter"); SAME(be_key_label("x", k, sizeof k), "X"); SAME(be_key_label("KP_1", k, sizeof k), "Keypad 1");
  SAME(be_key_label("Caps_Lock", k, sizeof k), "Caps Lock"); SAME(be_key_label("XF86AudioPlay", k, sizeof k), "XF86AudioPlay");
  SAME(be_pad_label("switch", 0), "A (right)"); SAME(be_pad_label("xbox", 1), "A (bottom)"); SAME(be_pad_label("switch", PAD_EXTRA_SHIFT + 4), "Touchpad click");
  /* what bind writes, key_map.h reads back to the same table */
  { KeyMap m; char err[160]; CHECK(be_key_bind("", act("zl"), "Tab", o, sizeof o)); CHECK(key_map_build(&m, o, (unsigned long (*)(const char*))(void*)strlen, err, sizeof err) == 0); }
  if(fails) printf("%d FAILED\n", fails); else printf("bind_edit: all checks pass\n");
  return fails != 0;
}
