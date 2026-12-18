/* b38: lone Joy-Cons shown upright (svc_hid.c), Linux host test with kernel stubs (after tests/controller_service.c) */
/* build + run (Linux): gcc -std=gnu11 -O1 -Wall -I runtime tests/joycon_single_test.c -lm -lpthread -o /tmp/jst && /tmp/jst [v] */
#include <assert.h>
#include <stdio.h>
#include "svc_hid.c"
u8* g_mem;
int g_frames, g_opt_docked = 1;
void backend_vibration_set(float l,float h){ (void)l; (void)h; }
void backend_vibration_set_player(int p,float l,float h){ (void)p; (void)l; (void)h; }
void backend_vibration_stop(void){}
void pm_init(PMutex* m){ pthread_mutex_init(&m->l,NULL); }
void pm_lock(PMutex* m){ pthread_mutex_lock(&m->l); }
void pm_unlock(PMutex* m){ pthread_mutex_unlock(&m->l); }
static int verbose;
void logf_(int level,const char* fmt,...){ (void)level; if(!verbose) return; va_list a; va_start(a,fmt); vprintf(fmt,a); va_end(a); }
u64 plat_ns(void){ static u64 t; return t+=1000000; }
int stub_ok(SvcObj* o,IpcCtx* c){ (void)o; (void)c; return 0; }
u32 h_new(KObj* o){ (void)o; return 1; }
void kobj_ref(KObj* o){ (void)o; }
static int signals[10];
static KEvent evs[10]; static int nev;
KEvent* kevent_new(const char* n,int a){ (void)n; (void)a; return &evs[nev++ % 10]; }
void kevent_signal(KEvent* e){ signals[e - evs]++; }
KShmem* kshmem_new(u64 size,const char* name){ static KShmem s; (void)name; s.size=size; s.host=calloc(1,size); return &s; }
u8* kshmem_ptr(KShmem* s){ return s->host; }
void out_copy_h(IpcCtx* c,u32 h){ (void)c; (void)h; }
void out_obj(IpcCtx* c,SvcObj* o){ (void)c; (void)o; }
SvcObj* svcobj_new(const char* n,int (*d)(SvcObj*,IpcCtx*),size_t size){ static SvcObj o; (void)n; (void)d; (void)size; return &o; }
void svc_register(const char* n,SvcCtor ctor){ (void)n; (void)ctor; }
KObj* h_get_type(u32 h,int t){ (void)h; (void)t; return NULL; }
int buf_out(IpcCtx* c,int i,u64* a,u64* s){ (void)c; (void)i; *a=0; *s=0; return 0; }
int buf_xs(IpcCtx* c,int i,u64* a,u64* s){ if(i>=c->nx) return 0; *a=c->x[i].addr; *s=c->x[i].size; return 1; }
/* the backend: seat 0 a lone Joy-Con (L), seat 1 a lone Joy-Con (R) */
static char kinds[4] = {'L','R',0,0};
static u64 sbtn[4]; static i32 sx[4], sy[4];
char backend_seat_single(int s, u64* b, i32* x, i32* y){ if(!kinds[s]) return 0; *b=sbtn[s]; *x=sx[s]; *y=sy[s]; return kinds[s]; }
static u8* npad(int i){ return kshmem_ptr(g_hid_shm) + HO_HidSharedMemory_npad + i * HS_HidNpadSharedMemoryEntry; }
static u32 rd32(const u8* p){ u32 v; memcpy(&v,p,4); return v; }
static u64 rd64(const u8* p){ u64 v; memcpy(&v,p,8); return v; }
/* the newest entry of a lifo: its state */
static const u8* newest(const u8* lifo, u32 esize){ u64 tail = rd64(lifo + 0x10); return lifo + 0x20 + tail * esize + 8; }
static void command(unsigned cmd,const void* raw,unsigned n){ IpcCtx c={0}; c.cmd=cmd; c.raw=raw; c.raw_size=n; assert(hid_disp(NULL,&c)==0); }
static void take_npads(u32 n){ u32 ids[8]; for(u32 i=0;i<n;i++) ids[i]=i; memcpy(g_mem+256,ids,4*n);
  IpcCtx c={0}; c.cmd=102; c.nx=1; c.x[0]=(IpcBuf){256,4*n,0}; assert(hid_disp(NULL,&c)==0); }
int main(int argc,char** argv){
  verbose = argc > 1;
  g_mem = calloc(1, 1 << 20);
  svc_hid_init();
  u32 styles = 0x6; command(100, &styles, 4);                       /* Sports Resort: Handheld | JoyDual */
  take_npads(4);
  g_padx_on[1] = 1;                                                  /* player 2 plays */
  hid_update();
  /* before the game asks for upright Joy-Cons: as before (whole pairs) */
  assert(rd32(npad(0) + HO_HidNpadInternalState_style_set) == 1u << 2);
  assert(rd32(npad(0) + HO_HidNpadInternalState_device_type) == ((1u << 4) | (1u << 5)));
  assert(rd32(npad(1) + HO_HidNpadInternalState_style_set) == 1u << 2);
  assert(g_single[0] == 0 && g_single[1] == 0);
  /* sideways hold (1) changes nothing */
  u64 hold[2] = {0x1234, 1}; command(120, hold, 16); hid_update();
  assert(g_single[0] == 0 && g_single[1] == 0);
  /* upright (0): No1 = the left half only, No2 = the right half only, Single assignment, style events */
  int s0 = signals[0];
  hold[1] = 0; command(120, hold, 16);
  assert(g_single[0] == 'L' && g_single[1] == 'R');
  assert(rd32(npad(0) + HO_HidNpadInternalState_style_set) == 1u << 2);
  assert(rd32(npad(0) + HO_HidNpadInternalState_device_type) == 1u << 4);
  assert(rd32(npad(0) + HO_HidNpadInternalState_joy_assignment_mode) == 1);
  assert(rd32(npad(1) + HO_HidNpadInternalState_device_type) == 1u << 5);
  assert(rd32(npad(1) + HO_HidNpadInternalState_joy_assignment_mode) == 1);
  (void)s0;
  /* their states: left Joy-Con pressing Down + SL, stick pushed up; right Joy-Con pressing A + SR, stick pushed right */
  sbtn[0] = (1ull << 15) | (1ull << 24); sx[0] = 0; sy[0] = 30000;
  sbtn[1] = (1ull << 0) | (1ull << 27); sx[1] = 30000; sy[1] = 0;
  hid_update();
  const u8* a = newest(npad(0) + HO_HidNpadInternalState_joy_dual_lifo, HS_HidNpadCommonStateAtomicStorage);
  assert(rd64(a + HO_HidNpadCommonState_buttons) == ((1ull << 15) | (1ull << 24) | (1ull << 17)));   /* + stick-up bit */
  assert(rd32(a + HO_HidNpadCommonState_attributes) == (HID_ATTR_CONNECTED | HID_ATTR_LEFT_CONN));
  i32 st4[4]; memcpy(st4, a + HO_HidNpadCommonState_analog_stick_l, 16);
  assert(st4[0] == 0 && st4[1] == 30000 && st4[2] == 0 && st4[3] == 0);
  assert(rd32(newest(npad(0) + HO_HidNpadInternalState_full_key_lifo, HS_HidNpadCommonStateAtomicStorage) + HO_HidNpadCommonState_attributes) == 0);
  const u8* r = newest(npad(1) + HO_HidNpadInternalState_joy_dual_lifo, HS_HidNpadCommonStateAtomicStorage);
  assert(rd64(r + HO_HidNpadCommonState_buttons) == ((1ull << 0) | (1ull << 27) | (1ull << 22)));    /* + right stick-right bit */
  assert(rd32(r + HO_HidNpadCommonState_attributes) == (HID_ATTR_CONNECTED | HID_ATTR_RIGHT_CONN));
  memcpy(st4, r + HO_HidNpadCommonState_analog_stick_l, 16);
  assert(st4[0] == 0 && st4[1] == 0 && st4[2] == 30000 && st4[3] == 0);
  /* motion: SDL's sideways reading of a left Joy-Con lying face up and tipped so its sideways x reads 0.5 G -> upright y -0.5 */
  g_motion.on = 1; g_motion.acc[0] = 0.5f; g_motion.acc[1] = 0; g_motion.acc[2] = -0.87f; memset(g_motion.gyro, 0, 12); g_motion.rot_ns = 0;
  hid_update();
  const u8* six = newest(npad(0) + HO_HidNpadInternalState_joy_dual_left_six_axis_sensor_lifo, HS_HidSixAxisSensorStateAtomicStorage);
  float acc[3]; memcpy(acc, six + HO_HidSixAxisSensorState_acceleration, 12);
  assert(acc[0] == 0.0f && acc[1] == -0.5f && acc[2] == -0.87f);
  /* the game takes JoyLeft / JoyRight too: those styles and lifos */
  styles = 0x1e; command(100, &styles, 4); hid_update();
  assert(rd32(npad(0) + HO_HidNpadInternalState_style_set) == 1u << 3);
  assert(rd32(npad(1) + HO_HidNpadInternalState_style_set) == 1u << 4);
  hid_update();
  a = newest(npad(0) + HO_HidNpadInternalState_joy_left_lifo, HS_HidNpadCommonStateAtomicStorage);
  assert(rd64(a + HO_HidNpadCommonState_buttons) & (1ull << 15));
  r = newest(npad(1) + HO_HidNpadInternalState_joy_right_lifo, HS_HidNpadCommonStateAtomicStorage);
  assert(rd64(r + HO_HidNpadCommonState_buttons) & 1ull);
  /* the npad's other lifos read nothing connected (no whole pair or Pro Controller beside the lone Joy-Con) */
  assert(rd32(newest(npad(0) + HO_HidNpadInternalState_joy_dual_lifo, HS_HidNpadCommonStateAtomicStorage) + HO_HidNpadCommonState_attributes) == 0);
  assert(rd32(newest(npad(0) + HO_HidNpadInternalState_full_key_lifo, HS_HidNpadCommonStateAtomicStorage) + HO_HidNpadCommonState_attributes) == 0);
  assert(rd32(newest(npad(0) + HO_HidNpadInternalState_joy_right_lifo, HS_HidNpadCommonStateAtomicStorage) + HO_HidNpadCommonState_attributes) == 0);
  assert(rd32(newest(npad(1) + HO_HidNpadInternalState_joy_dual_lifo, HS_HidNpadCommonStateAtomicStorage) + HO_HidNpadCommonState_attributes) == 0);
  assert(rd32(newest(npad(1) + HO_HidNpadInternalState_full_key_lifo, HS_HidNpadCommonStateAtomicStorage) + HO_HidNpadCommonState_attributes) == 0);
  /* a pair (or anything not a lone Joy-Con) in seat 0: No1 back to a whole pair */
  styles = 0x6; command(100, &styles, 4);
  kinds[0] = 0; hid_update();
  assert(g_single[0] == 0 && rd32(npad(0) + HO_HidNpadInternalState_style_set) == 1u << 2);
  assert(rd32(npad(0) + HO_HidNpadInternalState_device_type) == ((1u << 4) | (1u << 5)));
  assert(rd32(npad(0) + HO_HidNpadInternalState_joy_assignment_mode) == 0);
  /* the applet's player count */
  assert(swr_players_shown() == 2);
  printf("PASS b38 lone Joy-Cons upright: styles, assignment, devices, states, sticks, motion, JoyLeft/JoyRight, back to a pair\n");
  return 0;
}
