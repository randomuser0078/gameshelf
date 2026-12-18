/* pad_layout.h on its own (2026-12-06: extra buttons). gcc -O1 -o /tmp/pad_layout_test tests/pad_layout_test.c && /tmp/pad_layout_test */
#include "../runtime/pad_layout.h"

static int fails;
#define CHECK(c) do{ if(!(c)){ printf("FAIL %s:%d %s\n",__FILE__,__LINE__,#c); fails++; } }while(0)
static uint64_t X(int n){ return 1ull<<(PAD_EXTRA_SHIFT+n); }

int main(void){
  PadMap m; char err[160], d[400];
  /* the old behaviour stays: switch identity, xbox swap, overrides, stick-direction bits (16..23) passed through */
  CHECK(pad_map_build(&m,"switch","",err,sizeof err)==0);
  CHECK(pad_map_apply(&m,1ull<<0)==1ull<<0);
  CHECK(pad_map_apply(&m,1ull<<17)==1ull<<17);
  CHECK(pad_map_build(&m,"xbox","",err,sizeof err)==0);
  CHECK(pad_map_apply(&m,1ull<<1)==1ull<<0);   /* bottom = A */
  CHECK(pad_map_build(&m,"switch","south:a east:b",err,sizeof err)==0);
  CHECK(pad_map_apply(&m,1ull<<1)==1ull<<0 && pad_map_apply(&m,1ull<<0)==1ull<<1);
  /* extras press nothing by default, and never leak through as guest bits */
  CHECK(pad_map_build(&m,"switch","",err,sizeof err)==0);
  for(int x=0;x<PAD_EXTRAS;x++) CHECK(pad_map_apply(&m,X(x))==0);
  /* paddle1:a adds a way to press A; east still presses A */
  CHECK(pad_map_build(&m,"switch","paddle1:a paddle4:zr",err,sizeof err)==0);
  CHECK(pad_map_apply(&m,X(0))==1ull<<0);
  CHECK(pad_map_apply(&m,X(3))==1ull<<9);
  CHECK(pad_map_apply(&m,1ull<<0)==1ull<<0);
  CHECK(pad_map_apply(&m,X(0)|1ull<<0)==1ull<<0);
  CHECK(pad_map_apply(&m,X(1))==0);
  /* with a remapped layout, the extra follows the guest name it was given, not a position */
  CHECK(pad_map_build(&m,"xbox","paddle2:b touchpad:minus",err,sizeof err)==0);
  CHECK(pad_map_apply(&m,X(1))==1ull<<1 && pad_map_apply(&m,X(4))==1ull<<11);
  /* none, and bad entries */
  CHECK(pad_map_build(&m,"switch","paddle1:a paddle1:none",err,sizeof err)==0);
  CHECK(pad_map_apply(&m,X(0))==0);
  CHECK(pad_map_build(&m,"switch","paddle9:a",err,sizeof err)==1);
  CHECK(pad_map_build(&m,"switch","paddle1:jump",err,sizeof err)==1);
  /* the description names them */
  pad_map_build(&m,"switch","paddle3:x",err,sizeof err); pad_map_describe(&m,d,sizeof d);
  CHECK(strstr(d,"paddle3:x")!=NULL);
  printf("%s (%d failed)\n",fails?"FAILED":"pad_layout: all passed",fails);
  return fails!=0;
}
