/* Game code patches: the switches of the patch sets the build lifted into the generated C, and the hooks some sites call
   (gamepatch.py has the table format; a title's table is profiles/<title id>/patches.tsv).

   A set is on when its environment variable is 1, off when 0, its table default when unset (a profile `env` line sets
   it like any switch). `swrctl patch <set> 0|1` flips one while the game runs; `swrctl patch` lists them.
   A hook name the build used and this runtime does not know turns its sets off (logged), so the original code runs. */
#include "rt.h"

extern RtAPI g_rtapi;

enum { PATCH_MAX_SETS = 64, PATCH_MAX_HOOKS = 64 };
static volatile u8 g_on[PATCH_MAX_SETS];
typedef void (*HookFn)(CPU* c, u64 pc);
static HookFn g_hook[PATCH_MAX_HOOKS];

/* ------------------------------------------------------------------ frame_step
   The game steps its time by a frame ratio computed from its own frame rate setting, whatever the frame really took, so
   frames longer than a vsync play in slow motion (Ocarina of Time at 17 FPS ran at about a third of real time).
   The site replaces the ratio's division, fdiv s8, s1, s0 (s1 the game's base rate, 60 or 30; s0 its integer frame rate):
   the ratio becomes base × step / 60, step = the real time between this frame and the last in 60 Hz vsyncs, smoothed.
   Ocarina's site is nxnative's finding (dm/games/0400486024DEC000/patches.py, MATCH_FRAME_STEP, MIT); a measured,
   fractional step capped at 1/10 s follows Lichii's built-in Ocarina "Dynamic FPS" add-on (by Dark; idea only).
   The step is at least 1 vsync (at most the game's own pace) and at most NXRT_FRAME_STEP_MAX vsyncs (default 6, 0.1 s):
   a load stall is not played back as one huge step, the game just loses that time, as on the console. */
static double fs_max = 6.0, fs_stall = 8.0, fs_avg;   /* fs_stall: frames this long (in vsyncs, 133 ms) are stalls, NXRT_FRAME_STEP_STALL */
static u64 fs_last, fs_n, fs_capped, fs_stalls, fs_win_t0;
static double fs_win_game, fs_win_step;

/* ------------------------------------------------------------------ oot_state (NXRT_OOT_STATE_LOG=1, off by default)
   A diagnostic for Ocarina's missing area music (2026-12-08): once a second (from the frame-step hook, so only with the
   framestep set on) the game's own String64 flags "the music playing" and Sequence_CurrentBanc (the map) are read and logged
   when they change. GameDataMgr's layout and the two flags' hashes are Longshot's findings for this build (game/flags.c,
   game/oot_state_tap.c, GPL-3; facts only, this code is our own): its holder at main+0x4c7e180; the String64 container at
   +0x608: entry count +8, entries +16 (0x108 bytes each, the text pointer at +0x68), a {hash, index} table +24 of size +36,
   probed from hash % size and ended by a 0 hash. Every read is bounded; anything off reads as no flag. */
enum { OS_FRAMESTEP_SITE = 0x6e6cc4, OS_FLAGS_SLOT = 0x4c7e180, OS_TEXT_BOX = 0x608, OS_TEXT_STRIDE = 0x108, OS_TEXT_VALUE = 0x68,
       OS_MUSIC = 0xcad3ffe5u, OS_MAP = 0x1d6189dau };
static u64 os_r64(const u8* m, u64 a){ u64 v = 0; if (a >= 0x100000 && guest_range_valid(a, 8)) memcpy(&v, m + a, 8); return v; }
static u32 os_r32(const u8* m, u64 a){ u32 v = 0; if (a >= 0x100000 && guest_range_valid(a, 4)) memcpy(&v, m + a, 4); return v; }
static int os_text(const u8* m, u64 mgr, u32 hash, char* out, size_t n){
  out[0] = 0;
  if (!mgr) return 0;
  u64 box = mgr + OS_TEXT_BOX, entries = os_r64(m, box + 16), table = os_r64(m, box + 24);
  u32 count = os_r32(m, box + 8), size = os_r32(m, box + 36);
  if (!entries || !table || !size || size > (1u << 22)) return 0;
  for (u32 probe = 0, slot = hash % size; probe < size; probe++, slot = slot + 1 == size ? 0 : slot + 1) {
    u32 h = os_r32(m, table + slot * 8ull), idx = os_r32(m, table + slot * 8ull + 4);
    if (!h) return 0;
    if (h != hash) continue;
    if (idx >= count) return 0;
    u64 p = os_r64(m, entries + (u64)idx * OS_TEXT_STRIDE + OS_TEXT_VALUE);
    if (!p || n < 2 || !guest_range_valid(p, n - 1)) return 0;
    memcpy(out, m + p, n - 1); out[n - 1] = 0;
    for (char* q = out; *q; q++) if ((unsigned char)*q < 0x20) *q = '?';
    return 1;
  }
  return 0;
}
static void oot_state_tick(CPU* c, u64 pc){
  static int on = -1; static u64 frames; static char last_music[64] = "-", last_map[64] = "-";
  if (on < 0) { const char* e = getenv("NXRT_OOT_STATE_LOG"); on = e && *e == '1'; if (on) LOG("oot state: the game's music and map flags logged when they change (NXRT_OOT_STATE_LOG)\n"); }
  if (!on || ++frames % 60) return;
  u64 main = pc - OS_FRAMESTEP_SITE, mgr = os_r64(c->mem, os_r64(c->mem, main + OS_FLAGS_SLOT));
  char music[64], map[64];
  int hm = os_text(c->mem, mgr, OS_MUSIC, music, sizeof music), hp = os_text(c->mem, mgr, OS_MAP, map, sizeof map);
  if (!hm) snprintf(music, sizeof music, "(none)");
  if (!hp) snprintf(map, sizeof map, "(none)");
  if (strcmp(music, last_music) || strcmp(map, last_map)) {
    LOG("oot state: map \"%s\", music \"%s\" (flags manager %#llx)\n", map, music, (unsigned long long)mgr);
    memcpy(last_music, music, sizeof last_music); memcpy(last_map, map, sizeof last_map);
  }
}

static void hook_frame_step(CPU* c, u64 pc){
  oot_state_tick(c, pc);
  u64 now = plat_ns();
  double step;
  if (!fs_last) { fs_last = now; fs_win_t0 = now; step = 1.0; fs_avg = 1.0; }
  else {
    double raw = (double)(now - fs_last) * 60e-9; fs_last = now;
    if (raw >= fs_stall) {
      /* a stall (load, pause, window switch, shader compile): this frame gets the capped step, but it stays out of the
         average, which would otherwise carry it into the next frames and play them fast (nxnative nvn_fstep FSTEP_STALL) */
      step = fs_max; fs_capped++; fs_stalls++;
    } else {
      if (raw > fs_max) { raw = fs_max; fs_capped++; }
      fs_avg = fs_avg * 0.75 + raw * 0.25;   /* smoothed: an uneven present cadence would otherwise jerk the game's motion */
      step = fs_avg < 1.0 ? 1.0 : fs_avg;
    }
  }
  float base = c->v[1].f[0];
  c->v[8].f[0] = (float)(base * step / 60.0);
  c->v[8].s[1] = 0; c->v[8].d[1] = 0;      /* a scalar write clears the rest of the vector register */
  fs_win_game += step / 60.0; fs_win_step += step; fs_n++;
  if (fs_n % 600 == 0) {
    double real = (double)(now - fs_win_t0) * 1e-9;
    LOG("frame step: last 600 frames %.1f s real, mean step %.2f vsyncs (%.1f FPS), game time / real time %.3f, %llu capped, %llu stalls so far\n",
        real, fs_win_step / 600.0, 600.0 / (real > 0 ? real : 1), real > 0 ? fs_win_game / real : 0.0, (unsigned long long)fs_capped, (unsigned long long)fs_stalls);
    fs_win_t0 = now; fs_win_game = 0; fs_win_step = 0;
  }
}

/* ------------------------------------------------------------------ render_scale
   Ocarina of Time on its fixed-resolution path (nxloader.py's built-in "Max Resolution" patch) takes its 3D scale from a
   constant, mov w9, #0x3f800000 (1.0 = the full output size) at main+0x806420. The hook loads w9 with NXRT_RENDER_SCALE
   instead (0.25 to 1.0, default 0.75 = the console's docked 1920x1080 of a 2560x1440 output), and `swrctl scale <f>`
   changes it while the game runs. */
static volatile float rs_scale = 0.75f;
static u64 rs_calls;
static void hook_render_scale(CPU* c, u64 pc){
  (void)pc;
  union { float f; u32 u; } v = { rs_scale };
  c->x[9] = v.u;
  if (rs_calls++ < 3 || rs_calls % 3600 == 0) LOG("render scale: %.3f (call %llu)\n", (double)v.f, (unsigned long long)rs_calls);
}

int patch_render_scale(double f){
  if (!(f >= 0.25 && f <= 1.0)) return -1;
  rs_scale = (float)f; LOG("render scale: %.3f (live)\n", f); return 0;
}

/* ------------------------------------------------------------------ mouse_camera
   The player camera's update, before it reads the camera's angles (Ocarina: main+0x624cb8, mov x20, x1, a prologue move the hook
   does itself). x0 is the camera; mouse_cam.c turns it by the mouse when ini mouse_camera=native, else nothing happens. */
static void hook_mouse_camera(CPU* c, u64 pc){
  (void)pc;
  c->x[20] = c->x[1];
  extern void mcam_update(u8* m, u64 cam);
  mcam_update(c->mem, c->x[0]);
}

/* ------------------------------------------------------------------ ocb_choice
   Ocarina's OptimizeChangeBank manager preloads the neighbouring map Link heads towards, during play: its layouts, actor packs
   and models are read, unpacked and set up on loader threads. On the console that is a spare core; here every map it writes is
   copied for the renderer and its textures converted, and its threads take the game's cores, so frames hitch while walking.
   With the set on, the manager's per-frame update (main+0x3299880) is told "none in range": it asks for no map and lets go of the
   one asked for before, and an area loads when it is entered, behind its fade (a longer black screen at some entries).
   Longshot's finding and measurements (Market at 4K: frames over 20 ms 48/35 -> 24/22, the heaviest frame after the castle's
   entry 233/258 -> 139/134 ms; git.magicbean.dev/MagicBeanDev/Longshot, game/crates/game-core/src/fixes/ocb_hold.rs, PR #2900,
   GPL-3): only the facts are taken (the manager's layout, the place), the code is this project's own.
   The site is the update's choice, csel w21, w17, w15, gt (after cmp w15, #0; ccmn w17, #1, #4, lt): w21 = w15 unless w15 is
   negative and w17 is not, then w17; bit 31 means none. The hook makes that choice itself (the flags are dead after it: an fcmp
   follows), then puts -1 in w21 when the manager is the one this layout describes and no direct request (+0x28) is in. Any
   mismatch: the game's own choice. */
enum { OCB_SITE = 0x3299d9c, OCB_VTABLE = 0x4ba1a28, OCB_DIRECT = 0x28, OCB_STATE = 0x2c, OCB_CURRENT = 0x70, OCB_CURRENT_LEN = 0x78,
       OCB_CURRENT_CAP = 0x7c, OCB_CURRENT_BUF = 0x80, OCB_PENDING = 0x1e8, OCB_PENDING_CAP = 0x1f0, OCB_PENDING_BUF = 0x1f4,
       OCB_SLOTS = 0x408, OCB_SLOT_SIZE = 0x128, OCB_SLOT_PATH = 0x10, OCB_SLOT_CAP = 0x18, OCB_SLOT_BUF = 0x1c, OCB_UNITS = 16,
       OCB_PATH_MAX = 0x100, OCB_STATE_MAX = 7 };
static u64 ocb_calls, ocb_none, ocb_game;
static u64 ocb_r64(const u8* m, u64 a){ u64 v; memcpy(&v, m + a, 8); return v; }
static u32 ocb_r32(const u8* m, u64 a){ u32 v; memcpy(&v, m + a, 4); return v; }
static int ocb_layout_ok(const u8* m, u64 mgr, u64 vtable){
  if (!mgr || (mgr & 7) || !guest_range_valid(mgr, OCB_SLOTS + OCB_SLOT_SIZE * OCB_UNITS)) return 0;
  if (ocb_r64(m, mgr) != vtable) return 0;
  if (ocb_r64(m, mgr + OCB_CURRENT) != mgr + OCB_CURRENT_BUF || ocb_r32(m, mgr + OCB_CURRENT_CAP) != OCB_PATH_MAX ||
      ocb_r32(m, mgr + OCB_CURRENT_LEN) >= OCB_PATH_MAX) return 0;
  if (ocb_r64(m, mgr + OCB_PENDING) != mgr + OCB_PENDING_BUF || ocb_r32(m, mgr + OCB_PENDING_CAP) != OCB_PATH_MAX) return 0;
  if (ocb_r32(m, mgr + OCB_STATE) > OCB_STATE_MAX) return 0;
  for (u32 k = 0; k < OCB_UNITS; k++) {
    u64 s = mgr + OCB_SLOTS + (u64)OCB_SLOT_SIZE * k; u8 used = m[s];
    if (used > 1) return 0;
    if (used && (ocb_r64(m, s + OCB_SLOT_PATH) != s + OCB_SLOT_BUF || ocb_r32(m, s + OCB_SLOT_CAP) != OCB_PATH_MAX)) return 0;
  }
  return 1;
}
static void hook_ocb_choice(CPU* c, u64 pc){
  int32_t w15 = (int32_t)(u32)c->x[15], w17 = (int32_t)(u32)c->x[17];
  u32 chosen = (u32)(w15 < 0 && w17 >= 0 ? w17 : w15);
  u64 mgr = c->x[19], vtable = pc - OCB_SITE + OCB_VTABLE;
  if (ocb_layout_ok(c->mem, mgr, vtable) && !(c->mem[mgr + OCB_DIRECT] & 1)) { if (!(chosen >> 31)) ocb_none++; chosen = 0xffffffffu; }
  else ocb_game++;
  c->x[21] = chosen;   /* a w write clears the upper half */
  if (++ocb_calls == 1) LOG("ocb: no neighbouring map preloaded during play: an area loads when it is entered (NXRT_OCB_NO_PRELOAD=0: the game's preload)\n");
  else if (ocb_calls % 3600 == 0) LOG("ocb: %llu updates, %llu choices of a neighbour turned to none, %llu left to the game (another layout or a direct request)\n",
                                      (unsigned long long)ocb_calls, (unsigned long long)ocb_none, (unsigned long long)ocb_game);
}

/* ------------------------------------------------------------------ present_poll
   Ocarina's present (main+0x5702c0) reads its frame's NVN event with nvnEventGetValue and, while it is not 1, loops
   SleepThread(1 ms) and reads it again: a frame ready just after a read waits up to a whole sleep (and the sleep's slack) before
   the present goes on. The site is the sleep's span, add x0, x9, x8, lsr #63 (x0 = the tick frequency / 1000, handed to
   ConvertToTimeSpan, then SleepThread) at +0x254. The hook waits for the event itself, looking every 50 us for at most 2 ms,
   then gives the sleep 0 (a yield); the game's loop then reads the event as before. The event is the NVNevent at
   x23 + [x22 + 0x164] * 64, our ev_t (nvn/gfx/nvn_obj.h: magic 'EVNT', the value's host pointer at +8); anything else, the
   game's 1 ms. Longshot's finding for this build (present.eventPoll / present.pollSleep, f_805902c0 +0x1dc / +0x25c; facts only). */
static u64 pp_calls, pp_ready, pp_ns, pp_max;
static void hook_present_poll(CPU* c, u64 pc){
  (void)pc;
  u64 span = c->x[9] + (c->x[8] >> 63);   /* the original instruction */
  c->x[0] = span;
  u32 idx; memcpy(&idx, c->mem + c->x[22] + 0x164, 4);
  u64 ev = c->x[23] + ((u64)idx << 6);
  if (!guest_range_valid(ev, 16)) return;
  u32 magic; memcpy(&magic, c->mem + ev, 4);
  if (magic != ((u32)'E' | (u32)'V' << 8 | (u32)'N' << 16 | (u32)'T' << 24)) return;
  volatile u32* val; memcpy(&val, c->mem + ev + 8, sizeof val);
  if (!val) return;
  u64 t0 = plat_ns(), t = t0;
  while (*val != 1 && t - t0 < 2000000) { plat_sleep_ns(50000); t = plat_ns(); }
  if (*val == 1) { pp_ready++; c->x[0] = 0; }
  u64 d = t - t0; pp_ns += d; if (d > pp_max) pp_max = d;
  if (++pp_calls == 1 || pp_calls % 600 == 0)
    LOG("present poll: %llu waits for a frame's event, %llu ready within 2 ms, %.3f ms each on average, longest %.3f ms (NXRT_PRESENT_POLL=0: the game's 1 ms sleeps)\n",
        (unsigned long long)pp_calls, (unsigned long long)pp_ready, pp_ns / 1e6 / pp_calls, pp_max / 1e6);
}

/* ------------------------------------------------------------------ frame_drain
   Ocarina's frame limiter (main+0x40cd20, x19 the graphics module: +0xfc the limiter and +0x24f the pacing mode, as Longshot's
   layout/video.rs names them) waits once a frame for the frame before's sync (+0xbc, Longshot's frame.limiterWait) and, when the
   module's +0x50 is 2 and the byte at [+0x180]+0x10 is 1, a second time with no timeout (blr at +0x110) for the sync at
   [+0x180]+0x78, timing it (+0x158 before, +0x160 after, +0x220 the time since the last one). On the replay that second wait
   came 100-130 times in 85 s at 12-17 ms each: a drain of the translation and the GPU, one long frame each time. The site is the
   sync's load, ldr x0, [x8, #0x78] at +0x100 (x1 = -1, the timeout, is set just before). The hook makes the load, notes the
   trigger and, with NXRT_FRAME_DRAIN_US (microseconds, default 0), puts that timeout in x1: 0 answers at once (the wait counts
   as run out; the game goes on as after it). Off by default (NXRT_FRAME_DRAIN=1 turns the set on). Our own finding. */
static u64 fd_calls, fd_last_ns; static double fd_gap_ms;
static void hook_frame_drain(CPU* c, u64 pc){
  (void)pc;
  u64 obj = c->x[8], mod = c->x[19];
  if (!guest_range_valid(obj + 0x78, 8)) return;   /* the game's own load would fault the same */
  memcpy(&c->x[0], c->mem + obj + 0x78, 8);
  static long long us = -2; if (us == -2) { const char* e = getenv("NXRT_FRAME_DRAIN_US"); us = e && *e ? atoll(e) : 0; }
  if (us >= 0) c->x[1] = (u64)us * 1000;
  u64 now = plat_ns(); if (fd_last_ns) fd_gap_ms += (now - fd_last_ns) / 1e6; fd_last_ns = now;
  if (++fd_calls <= 3 || fd_calls % 100 == 0) {
    u32 m50 = 0, lim = 0; u8 f10 = 0, b24d = 0, b24e = 0, b24f = 0; u64 w220 = 0;
    if (guest_range_valid(mod, 0x300)) { memcpy(&m50, c->mem + mod + 0x50, 4); memcpy(&lim, c->mem + mod + 0xfc, 4); memcpy(&w220, c->mem + mod + 0x220, 8);
      b24d = c->mem[mod + 0x24d]; b24e = c->mem[mod + 0x24e]; b24f = c->mem[mod + 0x24f]; }
    if (guest_range_valid(obj, 0x80)) f10 = c->mem[obj + 0x10];
    LOG("frame drain: %llu (every %.0f ms on average), timeout %lld us (NXRT_FRAME_DRAIN_US; -1 the game's endless wait); module %#llx +0x50 %u limiter %u pacing %02x/%02x/%02x, last gap %.1f ms (in ticks %llu); sync object %#llx flag %u\n",
        (unsigned long long)fd_calls, fd_calls > 1 ? fd_gap_ms / (fd_calls - 1) : 0.0, us, (unsigned long long)mod, m50, lim, b24d, b24e, b24f,
        (double)w220 / 19200.0 / 1.0, (unsigned long long)w220, (unsigned long long)obj, f10);
    if (fd_calls == 1 && guest_range_valid(obj, 0x80)) { const u64* q = (const u64*)(c->mem + obj);
      LOG("frame drain: sync object %016llx %016llx %016llx %016llx %016llx %016llx %016llx %016llx %016llx %016llx %016llx %016llx %016llx %016llx %016llx %016llx\n",
        (unsigned long long)q[0], (unsigned long long)q[1], (unsigned long long)q[2], (unsigned long long)q[3], (unsigned long long)q[4], (unsigned long long)q[5], (unsigned long long)q[6], (unsigned long long)q[7],
        (unsigned long long)q[8], (unsigned long long)q[9], (unsigned long long)q[10], (unsigned long long)q[11], (unsigned long long)q[12], (unsigned long long)q[13], (unsigned long long)q[14], (unsigned long long)q[15]); }
  }
}

/* ------------------------------------------------------------------ sound_queue_lock / sound_queue_unlock (e2, 2026-12-16)
   Ocarina's sound manager keeps a queue of sounds to stop (module: count +0x128, room +0x12c, nodes +0x130, free list +0x138)
   under the module's nn::os mutex at +0x30. Its update (main+0x3310fc0) and its other users lock it; the adder (main+0x33116a0,
   from an actor's teardown) takes a node off the free list and appends it with no lock. On another thread while the update
   walks the queue it read a node not yet written (a crash at guest 0) or lost a free-list node. The finding is Longshot's
   (commit 0bedaaad, its issue 3455: a rare crash entering adult Lost Woods; GPL-3, facts only, this code is our own).
   Here the adder's queue part runs under that mutex, taken with the game's own LockMutex / UnlockMutex (main+0x3c42460 /
   +0x3c42470, the stubs its update calls):
     sound_queue_lock    at main+0x33116ec, the queue's first read (ldr w8, [x21, #0x128]; x21 the module): lock, then that load
     sound_queue_unlock  at main+0x3311740, the common exit (ldp x20, x19, [sp, #0x20]): unlock if this thread locked, then that load
   The adder's early exits and its tail call (main+0x3311750, sound already stopping: main+0x3311480, which itself reaches a locking
   user) never lock, so no call runs under the lock and nothing can take it twice. A guest call overwrites the argument and
   scratch registers, so the thread's whole register state is kept and put back around it. NXRT_SOUND_QUEUE_LOCK=0: as shipped. */
enum { SQ_LOCK_SITE = 0x33116ec, SQ_UNLOCK_SITE = 0x3311740, SQ_LOCKMUTEX = 0x3c42460, SQ_UNLOCKMUTEX = 0x3c42470 };
static __thread u64 sq_held;            /* the mutex this thread holds for the adder, 0 none */
static volatile u64 sq_adds, sq_slow;   /* adds that locked; locks that took over 50 us (another thread held the queue) */
static void sq_guest_call(CPU* c, u64 fn, u64 arg){
  extern u64 swr_nvn_guest_call(u64 va, int n, const u64* args);
  CPU keep = *c;
  swr_nvn_guest_call(fn, 1, &arg);
  *c = keep;
}
static void hook_sound_queue_lock(CPU* c, u64 pc){
  u64 mod = c->x[21];
  if (!sq_held && mod && guest_range_valid(mod + 0x30, 0x20)) {
    u64 t0 = plat_ns();
    sq_guest_call(c, pc - SQ_LOCK_SITE + SQ_LOCKMUTEX, mod + 0x30);
    sq_held = mod + 0x30;
    u64 n = __atomic_add_fetch(&sq_adds, 1, __ATOMIC_RELAXED), us = (plat_ns() - t0) / 1000;
    if (us > 50) {
      u64 k = __atomic_add_fetch(&sq_slow, 1, __ATOMIC_RELAXED);
      if (k == 1 || k == 10 || k == 100 || k % 1000 == 0)
        LOG("sound queue: the stop queue's adder waited for its lock %llu times in %llu adds (this time %llu us): the overlap that ran unguarded before (NXRT_SOUND_QUEUE_LOCK=0: as shipped)\n",
            (unsigned long long)k, (unsigned long long)n, (unsigned long long)us);
    } else if (n == 1) LOG("sound queue: the stop queue's adder runs under the queue's lock (NXRT_SOUND_QUEUE_LOCK=0: as shipped)\n");
  }
  u32 v = 0;   /* the original instruction */
  memcpy(&v, c->mem + mod + 0x128, 4);
  c->x[8] = v;
}
static void hook_sound_queue_unlock(CPU* c, u64 pc){
  if (sq_held) {
    u64 m = sq_held;
    sq_held = 0;
    sq_guest_call(c, pc - SQ_UNLOCK_SITE + SQ_UNLOCKMUTEX, m);
  }
  u64 sp = c->x[31];   /* the original instruction */
  memcpy(&c->x[20], c->mem + sp + 0x20, 8);
  memcpy(&c->x[19], c->mem + sp + 0x28, 8);
}

/* sound_queue_selftest (NXRT_SOUND_QUEUE_TEST=1, off by default): the adder runs about twice in a whole play-through, so its lock is
   hard to see working. This puts the same mechanism on the queue's update, which runs every frame: at its first instruction (pacibsp,
   main+0x3310fc0; a hint, nothing to do in its place) the module's mutex is taken and given back with the game's LockMutex /
   UnlockMutex from the hook, the registers kept around each call, before the update takes the mutex itself. A wrong register put
   back, a mutex left held or a deadlock shows at once (the update is the queue's own locker). Logged at the 1st, 1000th... call. */
enum { SQ_TEST_SITE = 0x3310fc0 };
static void hook_sound_queue_selftest(CPU* c, u64 pc){
  static volatile u64 n;
  u64 mod = c->x[0];
  if (!mod || !guest_range_valid(mod + 0x30, 0x20)) return;
  u64 before[31]; memcpy(before, c->x, sizeof before);
  u64 t0 = plat_ns();
  sq_guest_call(c, pc - SQ_TEST_SITE + SQ_LOCKMUTEX, mod + 0x30);
  sq_guest_call(c, pc - SQ_TEST_SITE + SQ_UNLOCKMUTEX, mod + 0x30);
  u64 k = __atomic_add_fetch(&n, 1, __ATOMIC_RELAXED);
  int same = !memcmp(before, c->x, sizeof before);
  if (k == 1 || k % 1000 == 0 || !same)
    LOG("sound queue self-test: %llu lock + unlock pairs from the hook (%.1f us this one), registers %s\n", (unsigned long long)k,
        (plat_ns() - t0) / 1e3, same ? "kept" : "CHANGED");
}

/* ------------------------------------------------------------------ cheat (runtime/cheats.c)
   The one hook of every cheat `tap` site: the site's own instruction has run, the action for this address is in cheats.tsv. */
static void hook_cheat(CPU* c, u64 pc){
  extern void cheats_site(CPU* c, u64 pc);
  cheats_site(c, pc);
}

/* ------------------------------------------------------------------ table */
static const struct { const char* name; HookFn fn; } HOOKS[] = {
  { "frame_step", hook_frame_step },
  { "render_scale", hook_render_scale },
  { "mouse_camera", hook_mouse_camera },
  { "ocb_choice", hook_ocb_choice },
  { "present_poll", hook_present_poll },
  { "frame_drain", hook_frame_drain },
  { "sound_queue_lock", hook_sound_queue_lock },
  { "sound_queue_unlock", hook_sound_queue_unlock },
  { "sound_queue_selftest", hook_sound_queue_selftest },
  { "cheat", hook_cheat },
};

static void rt_patch_hook(CPU* c, u32 id, u64 pc){
  if (id < PATCH_MAX_HOOKS && g_hook[id]) g_hook[id](c, pc);
}

void patches_init(void){
  g_rtapi.patch_on = g_on;
  g_rtapi.patch_hook = rt_patch_hook;
  if (g_mod->abi < 3 || !g_mod->npatch_sets) return;
  { const char* e = getenv("NXRT_FRAME_STEP_MAX"); if (e && atof(e) >= 1.0) fs_max = atof(e); }
  { const char* e = getenv("NXRT_RENDER_SCALE"); if (e && atof(e) >= 0.25 && atof(e) <= 1.0) rs_scale = (float)atof(e); }
  { const char* e = getenv("NXRT_FRAME_STEP_STALL"); if (e && atof(e) > 1.0) fs_stall = atof(e); }
  if (fs_stall < fs_max) fs_stall = fs_max;
  u32 ns = g_mod->npatch_sets < PATCH_MAX_SETS ? g_mod->npatch_sets : PATCH_MAX_SETS;
  for (u32 i = 0; i < ns; i++) {
    const char* e = getenv(g_mod->patch_set_env[i]);
    g_on[i] = e ? (atoi(e) != 0) : g_mod->patch_set_default[i];
  }
  int missing = 0;
  for (u32 h = 0; h < g_mod->npatch_hooks && h < PATCH_MAX_HOOKS; h++) {
    for (size_t k = 0; k < sizeof HOOKS / sizeof HOOKS[0]; k++)
      if (!strcmp(HOOKS[k].name, g_mod->patch_hook_name[h])) g_hook[h] = HOOKS[k].fn;
    if (!g_hook[h]) { LOG("patches: this runtime has no hook %s; the code built with it runs unpatched\n", g_mod->patch_hook_name[h]); missing = 1; }
  }
  if (missing) for (u32 i = 0; i < ns; i++) g_on[i] = 0;   /* sets are not mapped to hooks here: all off, the original code runs */
  for (u32 i = 0; i < ns; i++)
    LOG("patches: set %s %s (%s=0/1)\n", g_mod->patch_set_name[i], g_on[i] ? "on" : "off", g_mod->patch_set_env[i]);
  LOG("patches: %u sites in the recompiled code\n", g_mod->npatch_sites);
}

int patch_set(const char* name, int on){
  if (!g_mod || g_mod->abi < 3) return -1;
  for (u32 i = 0; i < g_mod->npatch_sets && i < PATCH_MAX_SETS; i++)
    if (!strcmp(g_mod->patch_set_name[i], name)) { g_on[i] = on != 0; LOG("patches: set %s %s (live)\n", name, on ? "on" : "off"); return 0; }
  return -1;
}

int patch_list(char* out, int n){
  int k = 0; out[0] = 0;
  if (!g_mod || g_mod->abi < 3 || !g_mod->npatch_sets) return snprintf(out, n, "no patch sets in this build\n");
  for (u32 i = 0; i < g_mod->npatch_sets && i < PATCH_MAX_SETS && k < n; i++)
    k += snprintf(out + k, n - k, "%s = %d\n", g_mod->patch_set_name[i], g_on[i]);
  return k;
}
