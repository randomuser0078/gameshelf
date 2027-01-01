// Submissions, batching and the completion thread (vk_submit.h; docs/m5-vulkan.md §3.4). Every queue submission that signals the GPU timeline goes
// through here, so timeline values reach the queue in increasing order: a value is assigned at commit, and committed submissions are handed to the
// queue in commit order. The ordering rule of the NVN layer (nvn_mtl.h, gfx_backend.h): every visible effect of GPU completion happens only after
// the GPU has actually completed the submission.
#include "vk_submit.h"
#include "guest_addr.h"   // a1: nxrt_g2h / nxrt_h2g
#ifdef _WIN32
#include <process.h>
#endif
#include <stdlib.h>
#include <string.h>

enum { NSLOT = 32, AGE_FLUSH_NS = 2000000 };
enum { S_FREE, S_RECORDING, S_PENDING, S_SUBMITTED };
typedef struct { int kind; volatile uint32_t *val; uint32_t mode, v; uint64_t addr; uint32_t type; void (*fn)(void *); void *arg; } post_t;
typedef struct {
    int state;
    VkCommandPool pool, pool_up; VkCommandBuffer up, main;   // the upload buffer has a pool of its own: it can change slots (upload batches, vks_ub_enter)
    int up_used;
    int deferred; _Atomic int recorded;   // vk_defer.c records its commands; recorded: the recorder has ended its buffers (only then may it go to the queue)
    uint64_t value, t_commit;
    uint64_t take_seq;   // when it was taken for recording (vks_take_seq): vk_retire waits for every slot taken before it to be committed
    post_t *posts; size_t nposts, cap;
} slot_t;

static slot_t g_slot[NSLOT];
static int g_order[NSLOT], g_norder;        // committed slots (pending, then submitted), in value order
static int g_cur = -1;                      // the NVN submission being recorded
// Upload batches (2026-12-11): a load can upload gigabytes of textures inside ONE draw of one NVN submission (Sports Resort's main menu after the strap
// screen: pool_set -> tex_view -> vkt_resolve -> upload, ~4.5 GB). The staging of a slot lives until the slot completes, so it all stayed allocated at once:
// 3.1 GB on NVIDIA, 4.2 GB and growing on AMD's integrated chip, where it and the 10 GB of device memory are system RAM (the memory watchdog stopped the game).
// Once the submission being recorded has staged up_batch_from_mb (128), texture uploads (vk_tex.c cb_get .. cb_put) go to a slot of their own instead of its
// upload buffer: its staging is its own (vks_owner), it is committed and handed to the queue at up_batch_mb (256) and always before the submission it serves, so
// it runs where that submission's upload buffer would have (after everything before, before its commands). At most two batches are in flight: the next waits
// for the one before. NXRT_VK_UP_BATCH_MB=0: off, as before. Normal frames never stage 128 MB and are unchanged
static int g_ub = -1;                       // the open upload batch slot, or -1
static uint64_t g_cur_st0;                  // staging handed out when the current submission was taken
static uint64_t g_ub_seq;                   // take_seq of the submission whose batching has begun (its upload buffer went to the first batch)
static uint64_t g_ub_st0, g_ub_prev;        // staging when the batch was opened; the previous batch's value
static _Atomic uint64_t g_ub_n, g_ub_bytes;
static __thread int t_ub;
static __thread int t_once;                 // defined with the one-shots below                   // inside a texture upload (vks_ub_enter .. vks_ub_leave) on the recording thread
static DWORD g_cur_tid;                     // the thread recording it (M6 phase B: another thread's uploads go to a one-shot of its own, not into this slot)
static swr_lock g_lk = SWR_LOCK_INIT;         // slots, order, value assignment
static swr_cond g_work = SWR_COND_INIT; static int g_comp_sleep;   // a submission went to the queue (completion_main)
static swr_cond g_cv = SWR_COND_INIT;   // a slot freed / a value completed
static swr_thread *g_thread; static _Atomic int g_stop;
static int g_batch = 4;                     // NXRT_VK_BATCH: committed submissions held back before one queue submit
static _Atomic uint64_t g_subs, g_qsubs, g_empty, g_posted;
#include "game_profile.h"
#include "nvn_timestamp.h"   // gfx/: NVN counter records count 614.4 MHz ticks of the guest clock
uint64_t guest_ns(void);
uint64_t vkm_staging_bytes(void);   // vk_mem.c: staging handed out so far (upload batches)


// Frame timeline (test only): `swrctl set timeline N` records the next N events with their times and thread, then writes them to timeline.txt in
// the working folder and sets itself back to 0. Kinds: Q game submit, B/C recording begun/committed (value), F handed to the queue (last value, count),
// D completed (value, seen by the completion thread), W/w game nvnSyncWait enters/leaves (fence), P present. Used to find where the GPU waits for the CPU
typedef struct { uint64_t t, a, b; uint32_t tid; char k; } tl_ev;
static tl_ev *g_tle; static _Atomic int64_t g_tln; static int g_tlcap; static _Atomic int g_tl_dumping;
void vks_tl(char k, uint64_t a, uint64_t b) {
    extern const volatile int *vkc_ptr(const char *, int); static const volatile int *sw; if (!sw) sw = vkc_ptr("timeline", 0);
    int want = *sw; if (want <= 0) { if (g_tlcap && !atomic_load(&g_tl_dumping)) { atomic_store(&g_tln, 0); } return; }
    if (!g_tle) { static swr_lock l = SWR_LOCK_INIT; swr_lock_take(&l); if (!g_tle) { g_tlcap = want < 2000000 ? want : 2000000; g_tle = calloc((size_t)g_tlcap, sizeof *g_tle); } swr_lock_drop(&l); if (!g_tle) return; }
    int64_t i = atomic_fetch_add(&g_tln, 1);
    if (i < g_tlcap) { g_tle[i] = (tl_ev){now_ns(), a, b, (uint32_t)swr_thread_id(), k}; if (i == g_tlcap - 1) {
        atomic_store(&g_tl_dumping, 1);
        for (int spin = 0; spin < 50; spin++) swr_sleep_ms(1);   // writers that took an index just before the end finish theirs
        FILE *f = fopen("timeline.txt", "w"); if (f) { for (int j = 0; j < g_tlcap; j++) fprintf(f, "%llu %c %u %llu %llu\n", (unsigned long long)g_tle[j].t, g_tle[j].k ? g_tle[j].k : '?', g_tle[j].tid, (unsigned long long)g_tle[j].a, (unsigned long long)g_tle[j].b); fclose(f); }
        VKLOG("timeline: %d events written to timeline.txt", g_tlcap);
        *(volatile int *)sw = 0; free(g_tle); g_tle = NULL; g_tlcap = 0; atomic_store(&g_tln, 0); atomic_store(&g_tl_dumping, 0); } }
}

void vkd_open(VkCommandBuffer up, VkCommandBuffer mn); void vkd_end(int slot, VkCommandBuffer up, VkCommandBuffer mn); int vkd_on(void);
static void slot_init(slot_t *s) {
    VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_TRANSIENT_BIT, g_vk.qfam};
    vkCreateCommandPool(g_vk.dev, &pci, NULL, &s->pool); vkCreateCommandPool(g_vk.dev, &pci, NULL, &s->pool_up);
    VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, s->pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    vkAllocateCommandBuffers(g_vk.dev, &ai, &s->main);
    ai.commandPool = s->pool_up; vkAllocateCommandBuffers(g_vk.dev, &ai, &s->up);
}

// A free slot, reset and begun; waits (flushing first) while every slot is in flight. Caller holds g_lk
static _Atomic uint64_t g_take_seq;   // slots taken for recording so far
static int slot_take(void) {
    for (;;) {
        for (int i = 0; i < NSLOT; i++) if (g_slot[i].state == S_FREE) {
            slot_t *s = &g_slot[i];
            s->state = S_RECORDING; s->up_used = 0; s->value = 0; s->nposts = 0; s->take_seq = atomic_fetch_add(&g_take_seq, 1) + 1; s->deferred = 0; atomic_store(&s->recorded, 0);
            // Windows: released, kept 32 pools held a frame's worth each in device memory: over 1 GB past our own count. Linux (RTX 5080): kept, no memory cost
            // (driver 162 MB past our count either way), and the release made ResetCommandPool + BeginCommandBuffer go to the kernel driver every slot: 10-30 ms in
            // ordinary MKW frames, ~70 ms of its course load (NXRT_VK_CALLTIME=1, 2026-11-28). NXRT_VK_CB_RELEASE=1 / 0 picks either on both
#ifdef _WIN32
            enum { CB_RELEASE_DEFAULT = 1 };
#else
            enum { CB_RELEASE_DEFAULT = 0 };
#endif
            { static int rel = -1; if (rel < 0) { const char *e = getenv("NXRT_VK_CB_RELEASE"); rel = e && *e ? *e != '0' : CB_RELEASE_DEFAULT; } vkResetCommandPool(g_vk.dev, s->pool, rel ? VK_COMMAND_POOL_RESET_RELEASE_RESOURCES_BIT : 0);
              vkResetCommandPool(g_vk.dev, s->pool_up, rel ? VK_COMMAND_POOL_RESET_RELEASE_RESOURCES_BIT : 0); }
            VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL};
            vkBeginCommandBuffer(s->up, &bi); vkBeginCommandBuffer(s->main, &bi);
            // Submission order alone does not order the work: without this, uploads ran beside the previous slot's last commands, over memory those may still write
            { extern int vkc_int(const char *, int); if (vkc_int("up_barrier", 1)) vk_mem_barrier(s->up, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT); }
            return i;
        }
        swr_lock_drop(&g_lk); vks_flush(); swr_lock_take(&g_lk);
        swr_cond_wait(&g_cv, &g_lk, 50);
    }
}

// Hands every pending slot to the queue in one call. Caller holds g_lk
static void flush_locked(void) {
    VkSubmitInfo2 si[NSLOT]; VkCommandBufferSubmitInfo cbi[NSLOT][2]; VkSemaphoreSubmitInfo sig[NSLOT]; int n = 0; uint64_t last = 0;
    for (int k = 0; k < g_norder; k++) {
        slot_t *s = &g_slot[g_order[k]];
        if (s->state != S_PENDING) continue;
        if (s->deferred && !atomic_load(&s->recorded)) break;   // still being recorded (vk_defer.c): it and everything after it wait, the queue takes values in order
        int nc = 0;
        // The upload buffer opens with the barrier that orders this slot after everything before it (slot_take, up_barrier). Submitted only when it
        // held uploads, a slot without any ran beside the previous one: a submission split at a parked GPU event wait (hle_nvn.c nvn_aq_park) let
        // Ocarina of Time's opaque pass and its sky race on the same image, the sky landing last (the white and blue veil) or not (the flicker)
        { extern int vkc_int(const char *, int); static int upb = -1; if (upb < 0) upb = vkc_int("up_barrier", 1);
          if (s->up_used || upb) cbi[n][nc++] = (VkCommandBufferSubmitInfo){VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, NULL, s->up, 0}; }
        cbi[n][nc++] = (VkCommandBufferSubmitInfo){VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, NULL, s->main, 0};
        sig[n] = (VkSemaphoreSubmitInfo){VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, NULL, g_vk.tl, s->value, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0};
        si[n] = (VkSubmitInfo2){VK_STRUCTURE_TYPE_SUBMIT_INFO_2, NULL, 0, 0, NULL, (uint32_t)nc, cbi[n], 1, &sig[n]};
        s->state = S_SUBMITTED; last = s->value; n++;
    }
    if (!n) return;
    swr_cond_wake_all(&g_work);
    swr_lock_take(&g_vk.qlock);
    { int vkm_sb_wait_info(VkSemaphoreSubmitInfo *); static VkSemaphoreSubmitInfo sbw;   // e13: every batch after the sparse binds made so far (g_vk.qlock held)
      if (vkm_sb_wait_info(&sbw)) for (int k = 0; k < n; k++) { si[k].waitSemaphoreInfoCount = 1; si[k].pWaitSemaphoreInfos = &sbw; } }
    // No memory for a submission is not a lost device: Vulkan leaves everything as it was, so the same call can be made again (2026-12-30). It used to be
    // dropped, and the game then waited a minute for work the GPU never got. Tried for about 2 s; NXRT_VK_TEST_SUBMIT_OOM=N makes the first N tries fail
    VkResult r; int tries = 0;
    { static int test = -1; if (test < 0) { const char *e = getenv("NXRT_VK_TEST_SUBMIT_OOM"); test = e ? atoi(e) : 0; }
      for (;; tries++) {
          r = test > 0 && last > 2000 ? (test--, VK_ERROR_OUT_OF_DEVICE_MEMORY) : vkQueueSubmit2(g_vk.q, (uint32_t)n, si, VK_NULL_HANDLE);
          if ((r != VK_ERROR_OUT_OF_DEVICE_MEMORY && r != VK_ERROR_OUT_OF_HOST_MEMORY) || tries >= 40) break;
          swr_lock_drop(&g_vk.qlock); swr_sleep_ms(50); swr_lock_take(&g_vk.qlock);
      } }
    swr_lock_drop(&g_vk.qlock);
    if (r == VK_SUCCESS && tries) VKRED("a submission had no memory (%d tries), then went through", tries);
    if (r == VK_ERROR_OUT_OF_DEVICE_MEMORY || r == VK_ERROR_OUT_OF_HOST_MEMORY) vk_lost_end("The graphics card is out of memory (a submission was refused for 2 seconds).");
    if (r != VK_SUCCESS) { VKRED("vkQueueSubmit2 failed (%d) for %d submissions up to %llu", r, n, (unsigned long long)last); vk_lost("a submit", r); }
    atomic_store(&g_vk.tl_submitted, last);
    atomic_fetch_add(&g_qsubs, 1); vks_tl('F', last, (uint64_t)n);
}
void vks_flush(void) { swr_lock_take(&g_lk); flush_locked(); swr_lock_drop(&g_lk); }

static void post_run(post_t *p) {
    if (p->kind == 1) { if (p->mode == 1) *p->val += p->v; else *p->val = p->v; }
    else if (p->kind == 2) {   // NVN's counter record: the counter (a timestamp's own value for the timestamp counters, 0 for the rest until the replay has queries), then the time
        extern int g_opt_drs; int dm_sdk_ounce(void); uint64_t ns_ = g_opt_drs ? guest_ns() : guest_ns() / 256, t = g_opt_drs && dm_sdk_ounce() ? ns_ : nvn_timestamp_from_ns(ns_), rec[2] = {(p->type == 0 || p->type == 0x10) && !DM_GAME_RENDER_COND ? t : 0, t};   // a timestamp's counter field is 0: conditional clears compare it (vk_replay.c rc_note)
        void dm_guest_write_prepare(void *addr, size_t len);
        dm_guest_write_prepare((void *)(uintptr_t)p->addr, sizeof rec);
        memcpy(nxrt_g2h(p->addr), rec, sizeof rec);
    }
    else if (p->kind == 3) p->fn(p->arg);
}

volatile DWORD g_host_focus_tid2;   // this thread, for the host profiler (nvn_host.c SWR_HOST_PROF)
// The completion thread: waits for the oldest submitted value, applies its effects in order, frees its slot; flushes submissions held back too long
static unsigned __stdcall completion_main(void *arg) {
    (void)arg;
    swr_thread_name("vk completion");
    g_host_focus_tid2 = swr_thread_id();   // SWR_HOST_PROF_THREAD=completion
    swr_thread_priority(SWR_PRIO_ABOVE);
    while (!atomic_load(&g_stop)) {
        swr_lock_take(&g_lk);
        uint64_t want = 0, age_from = 0;
        for (int k = 0; k < g_norder; k++) {
            slot_t *s = &g_slot[g_order[k]];
            if (s->state == S_SUBMITTED && !want) want = s->value;
            if (s->state == S_PENDING && !age_from) age_from = s->t_commit;
        }
        if (age_from && now_ns() - age_from > AGE_FLUSH_NS) flush_locked();
        // Nothing submitted: woken when a submission goes to the queue (flush_locked), not at the end of a sleep. The game waits for each frame's fence, and the fence
        // is reported from this thread: a millisecond's sleep here was up to a millisecond of every frame (NXRT_VK_COMPLETION_SLEEP=1: the sleep, as before)
        if (!want && !g_comp_sleep) swr_cond_wait(&g_work, &g_lk, 1);
        swr_lock_drop(&g_lk);
        if (!want) { vk_retire_poll(); if (g_comp_sleep) swr_sleep_ms(1); continue; }
        if (!vk_tl_wait(want, 1000000)) continue;
        uint64_t done = vk_tl_value();
        for (;;) {   // apply in value order; effects run outside the lock (an event write can wake a guest thread that submits)
            swr_lock_take(&g_lk);
            int idx = g_norder && g_slot[g_order[0]].state == S_SUBMITTED && g_slot[g_order[0]].value <= done ? g_order[0] : -1;
            swr_lock_drop(&g_lk);
            if (idx < 0) break;
            slot_t *s = &g_slot[idx];
            for (size_t i = 0; i < s->nposts; i++) post_run(&s->posts[i]);
            swr_lock_take(&g_lk);
            atomic_store(&g_vk.tl_done, s->value); vks_tl('D', s->value, 0);
            s->state = S_FREE; memmove(g_order, g_order + 1, (size_t)(--g_norder) * sizeof *g_order);
            swr_cond_wake_all(&g_cv);
            swr_lock_drop(&g_lk);
        }
        vk_retire_poll();
    }
    return 0;
}

int vks_init(void) {
    const char *e = getenv("NXRT_VK_BATCH"); if (e && atoi(e) > 0) g_batch = atoi(e) < NSLOT / 2 ? atoi(e) : NSLOT / 2;
    for (int i = 0; i < NSLOT; i++) slot_init(&g_slot[i]);
    atomic_store(&g_stop, 0);
    { const char *e = getenv("NXRT_VK_COMPLETION_SLEEP"); g_comp_sleep = e && *e == '1'; }
    g_thread = swr_thread_start(completion_main, NULL, 0);
    return g_thread ? 0 : -1;
}

void vks_shutdown(void) {
    if (!g_thread) return;
    vks_finish();
    atomic_store(&g_stop, 1); swr_thread_join(g_thread, 5000); swr_thread_close(g_thread); g_thread = NULL;
    for (int i = 0; i < NSLOT; i++) { if (g_slot[i].pool) vkDestroyCommandPool(g_vk.dev, g_slot[i].pool, NULL); if (g_slot[i].pool_up) vkDestroyCommandPool(g_vk.dev, g_slot[i].pool_up, NULL); free(g_slot[i].posts); memset(&g_slot[i], 0, sizeof g_slot[i]); }
    g_norder = 0; g_cur = -1;
}

void vks_begin(void) {
    vks_tl('B', 0, 0);
    swr_lock_take(&g_lk);
    if (g_cur >= 0) VKRED("submission begun while another is being recorded");
    else { g_cur = slot_take(); g_cur_tid = swr_thread_id(); g_cur_st0 = vkm_staging_bytes(); if (vkd_on()) { g_slot[g_cur].deferred = 1; vkd_open(g_slot[g_cur].up, g_slot[g_cur].main); } }
    swr_lock_drop(&g_lk);
}
// vk_defer.c's recorder has ended slot's buffers: it may go to the queue. Never waits for g_lk (the recording thread may hold it while waiting for room in
// the recorder's ring): when the lock is busy, the completion thread's flush of held-back submissions hands it over within a few milliseconds
void vks_slot_recorded(int slot) {
    atomic_store(&g_slot[slot].recorded, 1);
    if (swr_lock_try(&g_lk)) { flush_locked(); swr_cond_wake_all(&g_cv); swr_lock_drop(&g_lk); }
}
static int cur_here(void) { return g_cur >= 0 && swr_thread_id() == g_cur_tid; }
static uint64_t commit_locked(int i);
static void flush_locked(void);
// caller holds g_lk: the open batch is committed (before whatever commits next) and goes to the queue with what is pending
static uint64_t ub_commit_locked(void) {
    if (g_ub < 0) return 0;
    extern int g_vkm_same_epoch; int same = g_vkm_same_epoch; g_vkm_same_epoch = 1;   // the same NVN submission as far as guest memory goes
    uint64_t v = commit_locked(g_ub); g_vkm_same_epoch = same; g_ub = -1;
    uint64_t mb = (vkm_staging_bytes() - g_ub_st0) >> 20; atomic_fetch_add(&g_ub_bytes, mb);
    uint64_t n = atomic_fetch_add(&g_ub_n, 1) + 1;
    if (n <= 5 || !(n & (n - 1))) VKLOG("upload batch %llu sent: %llu MB staged (value %llu; up_batch_mb)", (unsigned long long)n, (unsigned long long)mb, (unsigned long long)v);
    return v;
}
static __thread int t_ub_depth;            // cb_get .. cb_put can nest (a BC1 image made again as BC3 inside an upload): batches open and close at the outermost only
void vks_ub_enter(void) {
    if (t_ub_depth++) return;
    if (!cur_here() || t_once >= 0 || vkd_on()) return;
    { extern int vkc_int(const char *, int); int mb = vkc_int("up_batch_mb", 256), from = vkc_int("up_batch_from_mb", 128);
      if (mb <= 0) return;
      if (g_ub < 0 && vkm_staging_bytes() - g_cur_st0 < ((uint64_t)from << 20)) return; }
    if (g_ub < 0) {
        if (g_ub_prev && atomic_load(&g_vk.tl_done) < g_ub_prev) vks_wait(g_ub_prev, UINT64_MAX);   // two in flight at most
        swr_lock_take(&g_lk); g_ub = slot_take();
        // the first batch of a submission takes its upload buffer, uploads already recorded in it included, and the submission goes on in the batch's fresh
        // one: every texture upload keeps its order (an image uploaded before the batching and again in a batch ends with the later content)
        if (g_ub_seq != g_slot[g_cur].take_seq) {
            g_ub_seq = g_slot[g_cur].take_seq; slot_t *a = &g_slot[g_cur], *b = &g_slot[g_ub];
            VkCommandPool p = a->pool_up; VkCommandBuffer c = a->up; int u = a->up_used;
            a->pool_up = b->pool_up; a->up = b->up; a->up_used = b->up_used; b->pool_up = p; b->up = c; b->up_used = u;
        }
        swr_lock_drop(&g_lk);
        g_ub_st0 = vkm_staging_bytes();
    }
    t_ub = 1;
}
void vks_ub_leave(void) {
    if (!t_ub_depth || --t_ub_depth) return;
    if (!t_ub) return;
    t_ub = 0;
    extern int vkc_int(const char *, int); int mb = vkc_int("up_batch_mb", 256);
    if (g_ub >= 0 && vkm_staging_bytes() - g_ub_st0 >= ((uint64_t)(mb > 0 ? mb : 1) << 20)) {
        swr_lock_take(&g_lk); g_ub_prev = ub_commit_locked(); flush_locked(); swr_lock_drop(&g_lk);
    }
}
int vks_recording(void) { return g_cur >= 0; }
VkCommandBuffer vks_cb(void) { return g_cur >= 0 ? g_slot[g_cur].main : VK_NULL_HANDLE; }
VkCommandBuffer vks_upload_cb(void) { if (!cur_here()) return VK_NULL_HANDLE; if (t_ub && g_ub >= 0) { g_slot[g_ub].up_used = 1; return g_slot[g_ub].up; } g_slot[g_cur].up_used = 1; return g_slot[g_cur].up; }
uint64_t vks_recording_value(void) { return g_cur >= 0 ? atomic_load(&g_vk.tl_assigned) + 1 : 0; }
// Deferred destruction (vk_retire): the slots taken so far, and whether every slot taken up to a number has been committed. Values are assigned at commit,
// so a slot still recording (the NVN submission, or another thread's one-shot) gets a value above anything assigned now: "assigned + 1" was not enough when
// another slot committed first (the GPU freeze, docs/PLAN_NEXT.md step 5b). Returns the timeline value they all have once they are all committed, else 0
uint64_t vks_take_seq(void) { return atomic_load(&g_take_seq); }
uint64_t vks_oldest_recording(uint64_t *assigned) {
    swr_lock_take_shared(&g_lk);
    uint64_t m = UINT64_MAX; for (int i = 0; i < NSLOT; i++) if (g_slot[i].state == S_RECORDING && g_slot[i].take_seq < m) m = g_slot[i].take_seq;
    *assigned = atomic_load(&g_vk.tl_assigned);   // under the lock: every slot taken before m is committed, with a value up to this
    swr_lock_drop_shared(&g_lk);
    return m;
}

// Write-back on demand (vk_mem.c): which submission the recording thread is in, and whether one taken earlier has been committed
static struct { uint64_t seq, value; } g_seqv[64];   // the last commits: take_seq -> timeline value (under g_lk)
uint64_t vks_cur_seq(void) { return cur_here() ? g_slot[g_cur].take_seq : 0; }
// The timeline value of the submission taken as seq: 0 while it is still being recorded (*mine: by this thread), 1 when it was committed too long ago to be listed
uint64_t vks_seq_value(uint64_t seq, int *mine) {
    uint64_t v = 1; *mine = 0;
    swr_lock_take_shared(&g_lk);
    if (g_seqv[seq % 64].seq == seq) v = g_seqv[seq % 64].value;
    else for (int i = 0; i < NSLOT; i++) if (g_slot[i].state == S_RECORDING && g_slot[i].take_seq == seq) { v = 0; *mine = i == g_cur && swr_thread_id() == g_cur_tid; }
    swr_lock_drop_shared(&g_lk);
    return v;
}

static void post_add(post_t p) {
    if (g_cur < 0) { VKRED("completion effect posted outside a submission (kind %d): applied now", p.kind); post_run(&p); return; }
    slot_t *s = &g_slot[g_cur];
    if (s->nposts == s->cap) { s->cap = s->cap ? s->cap * 2 : 16; s->posts = realloc(s->posts, s->cap * sizeof *s->posts); }
    s->posts[s->nposts++] = p; atomic_fetch_add(&g_posted, 1);
}
void vks_post_event(volatile uint32_t *val, uint32_t mode, uint32_t v) { post_add((post_t){1, val, mode, v, 0, 0, NULL, NULL}); }
void vks_post_counter(uint64_t addr, uint32_t type) { post_add((post_t){2, NULL, 0, 0, addr, type, NULL, NULL}); }
void vks_post_fn(void (*fn)(void *), void *arg) { post_add((post_t){3, NULL, 0, 0, 0, 0, fn, arg}); }

// Commits slot i: ends its command buffers (a barrier ends the uploads), assigns the next timeline value, queues it in order. Caller holds g_lk
static uint64_t commit_locked(int i) {
    slot_t *s = &g_slot[i];
    if (s->up_used) vk_mem_barrier(s->up, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                   VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
    // GPU writes into placed pools (guest memory itself) become visible to the host here, once per submission, before its fence (vk_mem.c placed_wrote)
    vk_mem_barrier(s->main, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
    if (s->deferred) vkd_end(i, s->up, s->main);   // the recorder ends them after the commands it still has
    else { vkEndCommandBuffer(s->up); vkEndCommandBuffer(s->main); }
    s->value = atomic_fetch_add(&g_vk.tl_assigned, 1) + 1;
    s->t_commit = now_ns(); s->state = S_PENDING; g_seqv[s->take_seq % 64].seq = s->take_seq; g_seqv[s->take_seq % 64].value = s->value;
    void vkm_committed(int owner, uint64_t value); vkm_committed(i, s->value);   // staging the slot used lives until this value
    g_order[g_norder++] = i;
    atomic_fetch_add(&g_subs, 1); vks_tl('C', s->value, 0);
    return s->value;
}
// Hands what is recorded so far to the GPU and goes on in a new slot: the GPU starts on a submission while the rest of it is being recorded, instead of after. No pass may be open
void vkm_gmem_commit(void);   // vk_mem.c: the pool table taken for this submission is built before it commits (NXRT_VK_GMEM_ONCE)
void vks_split(void) {
    extern int g_vkm_same_epoch;
    if (cur_here()) vkm_gmem_commit();
    swr_lock_take(&g_lk);
    if (g_cur >= 0) { t_ub = 0; { uint64_t bv = ub_commit_locked(); if (bv) g_ub_prev = bv; }
        g_vkm_same_epoch = 1; commit_locked(g_cur); g_vkm_same_epoch = 0; flush_locked(); g_cur = slot_take(); g_cur_tid = swr_thread_id(); g_cur_st0 = vkm_staging_bytes();
        if (vkd_on()) { g_slot[g_cur].deferred = 1; vkd_open(g_slot[g_cur].up, g_slot[g_cur].main); } }
    swr_lock_drop(&g_lk);
}
uint64_t vks_commit(void) {
    if (cur_here()) vkm_gmem_commit();
    swr_lock_take(&g_lk);
    if (g_cur < 0) { swr_lock_drop(&g_lk); VKRED("commit without a submission"); return atomic_load(&g_vk.tl_assigned); }
    if (!g_slot[g_cur].up_used) atomic_fetch_add(&g_empty, 1);
    t_ub = 0; { uint64_t bv = ub_commit_locked(); if (bv) g_ub_prev = bv; }   // the batch first: its value below the submission it serves
    uint64_t v = commit_locked(g_cur); g_cur = -1;
    int pend = 0; for (int k = 0; k < g_norder; k++) pend += g_slot[g_order[k]].state == S_PENDING;
    if (pend >= g_batch) flush_locked();
    swr_lock_drop(&g_lk);
    return v;
}

// Who waits for the GPU: time per call site, a line every 5 s (vk_tex.c vkt_log_stats)
_Atomic uint64_t g_t_gpuwait;
typedef struct { void *pc[3]; uint64_t ns, n; } wait_site;
static wait_site g_ws[16]; static swr_lock g_ws_lk = SWR_LOCK_INIT;
static void wait_note(uint64_t ns) {
    void *bt[6] = {0}; int nb = swr_backtrace(1, 6, bt); if (nb < 2) return;
    swr_lock_take(&g_ws_lk);
    for (int i = 0; i < 16; i++) { wait_site *w = &g_ws[i]; if (!w->n || !memcmp(w->pc, bt + 1, sizeof w->pc)) { memcpy(w->pc, bt + 1, sizeof w->pc); w->ns += ns; w->n++; break; } }
    swr_lock_drop(&g_ws_lk);
}
#ifdef __linux__
#include <dlfcn.h>
static void site_name(void *pc, char *o, size_t n) {   // module+offset (symbol+offset when the dynamic table has one); addr2line -e <module> <offset>
    Dl_info di; if (!pc || !dladdr(pc, &di) || !di.dli_fbase) { snprintf(o, n, "%p", pc); return; }
    const char *m = di.dli_fname ? strrchr(di.dli_fname, '/') : NULL; m = m ? m + 1 : di.dli_fname ? di.dli_fname : "?";
    if (di.dli_sname && di.dli_saddr) snprintf(o, n, "%s+%llx(%s+%llx)", m, (unsigned long long)((uintptr_t)pc - (uintptr_t)di.dli_fbase), di.dli_sname, (unsigned long long)((uintptr_t)pc - (uintptr_t)di.dli_saddr));
    else snprintf(o, n, "%s+%llx", m, (unsigned long long)((uintptr_t)pc - (uintptr_t)di.dli_fbase));
}
void vks_wait_report(void) {
    swr_lock_take(&g_ws_lk);
    for (int i = 0; i < 16; i++) { wait_site *w = &g_ws[i]; if (w->n && w->ns > 20000000) { char a[160], b[160], c[160]; site_name(w->pc[0], a, sizeof a); site_name(w->pc[1], b, sizeof b); site_name(w->pc[2], c, sizeof c);
        VKLOG("GPU waits, last 5 s: %.0f ms in %llu waits from %s %s %s", w->ns / 1e6, (unsigned long long)w->n, a, b, c); } }
#else
void vks_wait_report(void) {
    uintptr_t base = (uintptr_t)GetModuleHandleA(NULL); swr_lock_take(&g_ws_lk);
    for (int i = 0; i < 16; i++) { wait_site *w = &g_ws[i]; if (w->n && w->ns > 20000000) VKLOG("GPU waits, last 5 s: %.0f ms in %llu waits from exe+%llx exe+%llx exe+%llx", w->ns / 1e6, (unsigned long long)w->n, (unsigned long long)((uintptr_t)w->pc[0] - base), (unsigned long long)((uintptr_t)w->pc[1] - base), (unsigned long long)((uintptr_t)w->pc[2] - base)); }
#endif
    memset(g_ws, 0, sizeof g_ws); swr_lock_drop(&g_ws_lk);
}
int vks_wait(uint64_t fence, uint64_t timeout_ns) {
    if (!fence || atomic_load(&g_vk.tl_done) >= fence) return 1;
    if (atomic_load(&g_vk.tl_submitted) < fence) vks_flush();
    if (!timeout_ns) return atomic_load(&g_vk.tl_done) >= fence;
    uint64_t t0 = now_ns(); int stall_said = 0;
    swr_lock_take(&g_lk);
    while (atomic_load(&g_vk.tl_done) < fence) {
        if (atomic_load(&g_vk.tl_submitted) < fence) flush_locked();   // committed by another thread after the look above: batched, nobody else would hand it over
        uint64_t el = now_ns() - t0;
        if (timeout_ns != UINT64_MAX && el >= timeout_ns) break;
        { static uint64_t said; if (el > 8000000000ull && now_ns() - said > 8000000000ull) { said = now_ns(); stall_said++; uint64_t gv = 0; vkGetSemaphoreCounterValue(g_vk.dev, g_vk.tl, &gv);
            int pend = 0, st[8] = {0}; for (int k = 0; k < g_norder; k++) { pend += g_slot[g_order[k]].state == S_PENDING; if (k < 8) st[k] = g_slot[g_order[k]].state; }
            VKRED("a wait for fence %llu has lasted %.0f s: done %llu, submitted %llu, assigned %llu, the GPU's timeline %llu, recording slot %d, %d orders, %d pending, states %d %d %d %d", (unsigned long long)fence, el / 1e9, (unsigned long long)atomic_load(&g_vk.tl_done), (unsigned long long)atomic_load(&g_vk.tl_submitted), (unsigned long long)atomic_load(&g_vk.tl_assigned), (unsigned long long)gv, g_cur, g_norder, pend, st[0], st[1], st[2], st[3]);
            if (el > 15000000000ull) vk_lost("a wait that never ends (checkpoints as they stand; the device is not reported lost)", VK_ERROR_DEVICE_LOST);
            // b17: the same wait seen stuck 7 times, 8 s apart (about a minute; counted in looks, not in clock time, so a PC that slept through a wait
            // is not taken for a hang): the picture has been frozen that long and nothing will free it
            if (stall_said >= 7 && timeout_ns == UINT64_MAX) vk_lost_end("The graphics card has not answered for a minute."); } }
        DWORD ms = timeout_ns == UINT64_MAX ? 100 : (DWORD)((timeout_ns - el) / 1000000 + 1);
        swr_cond_wait(&g_cv, &g_lk, ms < 100 ? ms : 100);
    }
    if (atomic_load(&g_vk.tl_done) < fence && now_ns() - t0 > 100000000ull) {   // a wait of 100 ms or more that ran out: what it waited for, at most once a second
        static uint64_t said; if (now_ns() - said > 1000000000ull) { said = now_ns(); int pend = 0, subm = 0; for (int k = 0; k < g_norder; k++) { pend += g_slot[g_order[k]].state == S_PENDING; subm += g_slot[g_order[k]].state == S_SUBMITTED; }
            VKLOG("a wait for fence %llu ran out after %.0f ms: done %llu, submitted %llu, assigned %llu, recording slot %d, %d committed not yet handed over, %d on the GPU", (unsigned long long)fence, (now_ns() - t0) / 1e6,
                  (unsigned long long)atomic_load(&g_vk.tl_done), (unsigned long long)atomic_load(&g_vk.tl_submitted), (unsigned long long)atomic_load(&g_vk.tl_assigned), g_cur, pend, subm); } }
    swr_lock_drop(&g_lk);
    { uint64_t w = now_ns() - t0; atomic_fetch_add(&g_t_gpuwait, w); if (w > 200000) wait_note(w); }
    return atomic_load(&g_vk.tl_done) >= fence;
}
void vks_finish(void) { vks_flush(); vks_wait(atomic_load(&g_vk.tl_assigned), UINT64_MAX); }

void vks_stats(uint64_t *subs, uint64_t *qsubs, uint64_t *empty, uint64_t *posted) {
    *subs = atomic_load(&g_subs); *qsubs = atomic_load(&g_qsubs); *empty = atomic_load(&g_empty); *posted = atomic_load(&g_posted);
}

// ---------- One-shot command buffers (bring-up, readbacks, tests) on a slot of their own, ordered with everything else ----------
static __thread int t_once = -1;
int vks_owner(void) { return t_once >= 0 ? t_once : cur_here() ? (t_ub && g_ub >= 0 ? g_ub : g_cur) : -1; }   // the slot this thread records into (-1 = none): staging allocations belong to it
VkCommandBuffer vk_once_begin(void) {
    swr_lock_take(&g_lk); t_once = slot_take(); swr_lock_drop(&g_lk);
    return g_slot[t_once].main;
}
int vk_once_end(VkCommandBuffer cb) {
    (void)cb;
    swr_lock_take(&g_lk); uint64_t v = commit_locked(t_once); t_once = -1; flush_locked(); swr_lock_drop(&g_lk);
    int ok = vks_wait(v, 20000000000ull);
    if (!ok) VKRED("one-shot submission %llu did not complete in 20 s", (unsigned long long)v);
    return ok ? 0 : -1;
}
