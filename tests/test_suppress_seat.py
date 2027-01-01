"""runtime/overlay.c's ovl_suppress_seat: a button held as a menu closes stays out of the game until let go, for every seat on its own."""
import os, re, subprocess, tempfile, unittest
R = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
class T(unittest.TestCase):
    def test(self):
        s = open(os.path.join(R, 'runtime/overlay.c'), encoding='utf-8').read()
        code = s[s.index('static _Atomic uint64_t g_suppress_seat'):]; code = code[:code.index('return b & ~(atomic_fetch_and(p, b) & b);\n}') + len('return b & ~(atomic_fetch_and(p, b) & b);\n}')]
        c = '#include <assert.h>\n#include <stdatomic.h>\n#include <stdint.h>\nenum{SWR_OVL_PLAYERS=4,M_NONE=0};static int g_mode;\n' + code + '''
int main(void){
 assert(ovl_suppress_seat(0,1,3)==3);                 /* no menu yet */
 suppress_seats();
 assert(ovl_suppress_seat(0,1,1)==0);                 /* held since the close */
 assert(ovl_suppress_seat(0,1,3)==2);                 /* a new press passes, the old one not */
 assert(ovl_suppress_seat(0,2,1)==0);                 /* the other seats on their own */
 assert(ovl_suppress_seat(0,1,0)==0); assert(ovl_suppress_seat(0,1,1)==1);  /* let go, pressed again */
 assert(ovl_suppress_seat(1,1,1)==0); assert(ovl_suppress_seat(1,1,0)==0); assert(ovl_suppress_seat(1,1,1)==1);
 g_mode=1; suppress_seats(); assert(ovl_suppress_seat(0,3,5)==5); g_mode=0; assert(ovl_suppress_seat(0,3,5)==0); /* untouched while a menu is open */
 assert(ovl_suppress_seat(0,9,7)==7); return 0;}'''
        with tempfile.TemporaryDirectory() as d:
            open(d + '/t.c', 'w').write(c)
            subprocess.run(['gcc', '-std=gnu11', '-fsanitize=address,undefined', '-o', d + '/t', d + '/t.c'], check=True); subprocess.run([d + '/t'], check=True)
if __name__ == '__main__': unittest.main()
