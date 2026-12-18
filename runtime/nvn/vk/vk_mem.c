// GPU memory: pool mirrors, sparse backing, the staging ring, dirty-page uploads, the per-frame budget (vk_mem.h; docs/m5-vulkan.md §3).
// nxnative's Metal backend wraps each pool zero-copy (newBufferWithBytesNoCopy, unified memory); a discrete GPU needs copies, and importing guest memory
// as host memory is what research/01 lesson 10 rules out. Behaviour of pool lookups follows nvn_mtl.m (mtl_pool_add, pool_find); the rest is new.
#include "vk_mem.h"
#include "guest_addr.h"   // a1: nxrt_g2h / nxrt_h2g
#include "vk_submit.h"
#include "vk_flight.h"
#include "vk_perf.h"
#include "dmsh_abi.h"   // gfx/: DMSH_GMEM_MAP_*, the layout of the memory pool table
#include "nvn_dirty.h"   // gfx/: the dirty-page tracker the recording layer shares (nxnative's, ported by track A)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <process.h>
#endif
#include "pm_merge_comp.h"   // shaders/pm_merge.comp: a placed mirror's write-back by words

void dm_guest_write_prepare(void *addr, size_t len);   // host/crash.c: unprotect before the host writes guest memory

enum { PAGE = 4096, GRAN = 2u << 20, HOT_STREAK = 3, HOT_COOL_FRAMES = 240, MAXPOOL = 16384, RUN_MAX = 1024, MAXWIN = 32 };
// A pool larger than the device's largest buffer (AMD: 2 GiB; the game's biggest pool is 3.4 GiB) gets several buffers, windows over it. With sparse
// binding and aliasing the windows overlap and share the same memory, so any range up to the overlap fits in one of them; otherwise they are side by side.
typedef struct {
    uintptr_t lo, hi, base;       // the pool [lo, hi) as given; base = lo rounded down to a page
    uint64_t size, npages;        // bytes the buffer covers (from base, whole pages)
    uint64_t key;   /* a1: the pool's guest address */
    VkDeviceAddress da[MAXWIN];   // the windows' device addresses, asked for when the memory pool table first lists them (vkm_gmem_table)
    VkBuffer buf[MAXWIN]; uint64_t win_lo[MAXWIN], win_n[MAXWIN]; int nwin;   // window k covers [win_lo, win_lo + win_n) of the pool, from base
    int sparse;
    vk_alloc *gran; uint64_t ngran, bound;   // sparse: one allocation per bound granule, bound into every window that covers it
    vk_alloc mem[MAXWIN];         // not sparse: one allocation per window
    const void *span;             // the dirty tracker's range (registered by the recording layer right after gfx_pool_add)
    uint64_t *up;                 // per page: the tracker's stamp when its device copy was taken (0 = never copied)
    uint32_t *last_dirty; uint8_t *streak, *hot;   // hot pages: written in HOT_STREAK consecutive frames, left writable and copied at the first use of each submission
    uint32_t *hot_at;             // per page: the submission that copied it (a 4 MB pool bound by a thousand draws was 16 GB of copies a frame)
    uint8_t *committed;           // per page: seen committed and readable once (pool_sync asks VirtualQuery only for pages not known yet)
    _Atomic uint8_t *gpu_pending;   // per page: GPU writes recorded whose bytes have not reached guest memory yet (the device copy is the newer one)
    uint32_t **shadow;            // per page written by the GPU: guest memory as the device has it. While a write-back is on its way only the words the CPU changed since go to the device
    uint64_t hot_n, cursor;       // vkm_sync_all's position
    uint64_t up_b, up_never, up_hot;   // bytes uploaded since the last report: all, of pages never copied, of hot pages
    uint32_t nvn_flags;           // the game's NVNmemoryPoolFlags (vkm_pool_flags): CPU_NO_ACCESS = the CPU never reads or writes it
    uint32_t seq;                 // creation order (pool_t_ made so far), for NXRT_VK_PLACED_VRAM learning
    uint64_t gw_frame; uint32_t gw_n; int has_tex;   // GPU writes seen in gw_n distinct frames (last gw_frame); a texture image has storage in it
    // Write-back on demand (below): per page, 1 = the device's copy is the page and guest memory is inaccessible; GPU writes seen in a row; the frame before which it stays
    // eager; how often the CPU came for it. lz_seq: the submission (vks_cur_seq) that last skipped a copy back into this pool
    uint8_t *lz, *lz_n, *lz_fail; uint32_t *lz_hold; uint64_t lz_pages; _Atomic uint64_t lz_seq;
    // Placed (pool_place, NXRT_VK_PLACED): the buffer's memory is mapped by the driver AT the guest range, so guest memory and the buffer are the same
    // pages: nothing is copied up, nothing is written back, GPU writes are in guest memory once their submission completes
    // Dormant (a28, pool_dormant_pick): a very large pool that would be placed is left an unbacked sparse mirror the every-pool sync steps over, until the game is
    // handed a GPU address in it or the layer asks for a buffer range of it (pool_wake); from then on an ordinary mirror
    _Atomic uint8_t dormant;
    uint8_t *cen; uint64_t cen_tex; uint32_t cen_api, cen_bufs; uint64_t cen_f0, cen_fapi, cen_fuse;   // frames: made, first GPU address handed out, first buffer range asked (0 = never)   // NXRT_VK_POOL_CENSUS (a28, diagnostics): per 64 KB, 1 = the GPU side asked for a buffer range there (pool_window); bytes of texture storage noted
    int placed; VkDeviceMemory pmem;   // placed 1: one buffer over one allocation; 3: placed sparse (pool_place_sparse), its chunks in pch; 2 / 4: unmapped, freed with the pool
    VkDeviceMemory *pch; uint32_t npch, pch_size;   // placed sparse: the chunks, each mapped at base + k * pch_size
    // The placed pool's VRAM mirror (pm_make, NXRT_VK_PLACED_MIRROR): what buffer bindings read and write on a discrete GPU. mstate 0 none yet, 1 live, -1 refused
    VkBuffer mbuf; vk_alloc mmem; int mstate, m_full, m_written, m_idx; VkDeviceAddress mda; uint64_t m_up, m_wb;   // m_written: the GPU wrote the pool (placed_mirror 2): its mirror is left for good   // m_full: copied whole again at its next use (the mirror was off)
} pool_t_;

static pool_t_ *g_pool[MAXPOOL]; static int g_npool;
static _Atomic uint32_t g_pool_gen = 1;   // moves whenever a pool comes or goes (vkm_use's remembered buffers and offsets are then stale)
static swr_lock g_lk = SWR_LOCK_INIT;
static _Atomic uint32_t g_bind_gen;       // moves when a pool that is not sparse gets its memory (it has a device address from then on: vkm_gmem_table)
static uint64_t g_frame = 1;
static _Atomic uint64_t s_wb_words, s_wb_kept, s_wb_stale, s_wb_merged, s_wb_cpu_newer;   // cpu_newer: GPU words landed over a value the CPU wrote while the GPU work ran (wr_land; metrics column wb_cpu_newer)
uint64_t vkm_wb_cpu_newer(void) { return atomic_load(&s_wb_cpu_newer); }   // metrics (vk_perf.c)
static VkBufferUsageFlags g_usage;
static VkDeviceSize g_gran = GRAN, g_max_buffer;
static int g_alias;   // overlapping windows: sparse binding with aliasing (NXRT_VK_NO_ALIAS=1 turns them off, for tests)

static struct {
    VkBuffer buf; vk_alloc mem; uint8_t *map; VkDeviceSize size, head, tail; int wrapped;
    struct { uint64_t value; int owner; VkDeviceSize begin, end; VkBuffer ovf; vk_alloc ovf_mem; int gone; } q[4096]; unsigned qh, qt;   // allocations in order; value 0 until owner commits
    swr_lock lk;
} g_st;

static uint64_t g_budget = 64ull << 20, g_budget_used;

// ---------- Helper threads for the large copies and compares ----------
// Mario Kart World's compute passes write six buffers of 0.5 to 4.7 MB every frame, and each such write costs two walks over guest memory: the pages' contents as the
// device has them, copied aside when the write is recorded (on the translation thread, 3,700 pages a frame), and the compare of what the GPU left when it lands (on the
// thread that completes submissions, 14.7 MB a frame against the copy made before the shader ran). The first was 2 of the translation thread's 12 ms a frame, the second
// 3 ms that the game's wait for the frame's fence ended later. Both are per page and the pages are independent, so above PAR_MIN pages they are split among the caller
// and three helper threads. One loop at a time: a caller that finds the helpers busy does its pages alone. NXRT_VK_PAR=0: always alone, as before
enum { PAR_MIN = 96, PAR_CHUNK = 32, PAR_THREADS = 3 };
typedef void (*par_fn)(void *ctx, uint64_t lo, uint64_t hi);
static struct { swr_lock lk, one; swr_cond cv, done; par_fn fn; void *ctx; uint64_t n; _Atomic uint64_t next; int active, started; uint64_t gen; } g_par = {SWR_LOCK_INIT, SWR_LOCK_INIT};
static void par_work(void) {
    for (;;) { uint64_t i = atomic_fetch_add(&g_par.next, PAR_CHUNK); if (i >= g_par.n) return; uint64_t e = i + PAR_CHUNK; g_par.fn(g_par.ctx, i, e < g_par.n ? e : g_par.n); }
}
static unsigned __stdcall par_main(void *arg) {
    (void)arg; uint64_t seen = 0;
    for (;;) {
        swr_lock_take(&g_par.lk);
        while (g_par.gen == seen) swr_cond_wait(&g_par.cv, &g_par.lk, SWR_FOREVER);
        seen = g_par.gen; g_par.active++;
        swr_lock_drop(&g_par.lk);
        par_work();
        swr_lock_take(&g_par.lk);
        if (!--g_par.active) swr_cond_wake_all(&g_par.done);
        swr_lock_drop(&g_par.lk);
    }
    return 0;
}
static void par_for(uint64_t n, par_fn fn, void *ctx) {   // fn over [0, n) in pieces; returns when all of it is done
    static int on = -1; if (on < 0) on = vkc_int("par", 1);
    if (n < PAR_MIN || !on || !swr_lock_try(&g_par.one)) { fn(ctx, 0, n); return; }
    swr_lock_take(&g_par.lk);
    if (!g_par.started) { g_par.started = 1; swr_cond_init(&g_par.cv); swr_cond_init(&g_par.done);
        for (int i = 0; i < PAR_THREADS; i++) { swr_thread_close(swr_thread_start(par_main, NULL, 0)); } }
    g_par.fn = fn; g_par.ctx = ctx; g_par.n = n; atomic_store(&g_par.next, 0);   // next last: a helper still leaving the loop before sees either the old end or all of the new loop
    g_par.gen++;
    swr_cond_wake_all(&g_par.cv);
    swr_lock_drop(&g_par.lk);
    par_work();
    swr_lock_take(&g_par.lk);
    while (g_par.active) swr_cond_wait(&g_par.done, &g_par.lk, SWR_FOREVER);
    swr_lock_drop(&g_par.lk);
    swr_lock_drop(&g_par.one);
}
_Atomic uint64_t g_t_bind, g_n_bind;   // time in sparse binds, with vk_sparse.inc: they wait for the queue
static int g_seen_on = 1;   // gamectl set use_seen 0: every use looks again (a same-run test of vkm_use)
static _Atomic uint64_t s_up_bytes, s_up_pages, s_up_runs, s_up_ns, s_sync, s_st_bytes, s_st_ovf, s_st_waits, s_wb_bytes, s_uncommitted;

// ---------- Staging ring ----------
static void st_reclaim(void) {   // caller holds g_st.lk
    uint64_t done = atomic_load(&g_vk.tl_done);
    while (g_st.qt != g_st.qh) {
        unsigned i = g_st.qt % 4096;
        if (!g_st.q[i].value || g_st.q[i].value > done) break;
        if (g_st.q[i].gone) {}   // an overflow chunk already freed out of order (st_reclaim_ovf): no ring space to give back
        else if (g_st.q[i].ovf) { vkDestroyBuffer(g_vk.dev, g_st.q[i].ovf, NULL); vk_free_mem(&g_st.q[i].ovf_mem); g_st.q[i].ovf = VK_NULL_HANDLE; }
        else { if (g_st.q[i].end < g_st.tail) g_st.wrapped = 0;   // the first allocation made after the wrap is gone: what is in use is one run again, [tail, head). Left set, the ring gave nothing more until it was empty
               g_st.tail = g_st.q[i].end; }
        g_st.qt++;
    }
    if (g_st.qt == g_st.qh) { g_st.head = g_st.tail = 0; g_st.wrapped = 0; }
}
// Overflow chunks whose submission is done, wherever they are in the list (2026-12-11, upload batches): the list frees in order and stops at the first allocation
// not yet committed, and while a load records, the submission it serves holds allocations ahead of its upload batches' chunks. A freed chunk stays listed, marked
// gone, until the in-order walk passes it. Caller holds g_st.lk
static void st_reclaim_ovf(void) {
    uint64_t done = atomic_load(&g_vk.tl_done);
    for (unsigned k = g_st.qt; k != g_st.qh; k++) { unsigned i = k % 4096;
        if (g_st.q[i].ovf && !g_st.q[i].gone && g_st.q[i].value && g_st.q[i].value <= done) {
            vkDestroyBuffer(g_vk.dev, g_st.q[i].ovf, NULL); vk_free_mem(&g_st.q[i].ovf_mem); g_st.q[i].ovf = VK_NULL_HANDLE; g_st.q[i].gone = 1; } }
}
// Called by vk_submit at each commit: that slot's allocations now live until its timeline value
static _Atomic uint32_t g_sub_epoch = 1;   // moves at each commit
int g_vkm_same_epoch;                      // a commit in the middle of an NVN submission (vks_split): the same submission as far as guest memory goes
void vkm_committed(int owner, uint64_t value) {
    if (!g_vkm_same_epoch) atomic_fetch_add(&g_sub_epoch, 1);
    swr_lock_take(&g_st.lk);
    for (unsigned k = g_st.qt; k != g_st.qh; k++) if (!g_st.q[k % 4096].value && g_st.q[k % 4096].owner == owner) g_st.q[k % 4096].value = value;
    swr_lock_drop(&g_st.lk);
}
int vks_owner(void);
static _Atomic uint64_t s_st_fail;   // requests given no memory (the texture upload asks it again for the texture)
uint64_t vkm_staging_failures(void) { return atomic_load(&s_st_fail); }
uint64_t vkm_staging_bytes(void) { return atomic_load(&s_st_bytes); }   // all staging handed out so far (vk_submit.c upload batches)
void *vkm_staging(VkDeviceSize n, VkDeviceSize align, VkBuffer *buf, VkDeviceSize *off) {
    int owner = vks_owner();
    if (owner < 0) { VKRED("staging asked for outside a submission"); return NULL; }
    if (!align) align = 16;
    n = (n + 15) & ~(VkDeviceSize)15;
    swr_lock_take(&g_st.lk);
    for (int attempt = 0; attempt < 64; attempt++) {
        st_reclaim();
        VkDeviceSize a = (g_st.head + align - 1) / align * align;
        // One entry for a submission's run of allocations: each had its own, and a submission with more than 4095 of them (Ocarina of Time's first scene: a thousand
        // descriptor sets a frame, each with its uniform blocks) filled the list. From there every request took a 32 MB buffer of its own and its entry was written over
        // a live one: 100 to 400 MB of device memory lost a second, 24 GB in a minute and a half, and ring space handed out again while the GPU still read it
        if (g_st.qh != g_st.qt) { unsigned l = (g_st.qh - 1) % 4096;
            if (!g_st.q[l].value && g_st.q[l].owner == owner && !g_st.q[l].ovf && g_st.q[l].end == g_st.head && (g_st.wrapped ? a + n <= g_st.tail : a + n <= g_st.size)) {
                g_st.q[l].end = a + n; g_st.head = a + n;
                swr_lock_drop(&g_st.lk);
                atomic_fetch_add(&s_st_bytes, n);
                *buf = g_st.buf; *off = a; return g_st.map + a;
            } }
        if (g_st.qh - g_st.qt >= 4095) goto wait;
        int ok = 0;
        if (!g_st.wrapped) {   // free space: [head, size) then [0, tail)
            if (a + n <= g_st.size) ok = 1;
            else if (n <= g_st.tail) { a = 0; g_st.wrapped = 1; ok = 1; }
        } else if (a + n <= g_st.tail) ok = 1;
        if (ok) {
            unsigned i = g_st.qh++ % 4096;
            g_st.q[i].value = 0; g_st.q[i].owner = owner; g_st.q[i].begin = a; g_st.q[i].end = a + n; g_st.q[i].ovf = VK_NULL_HANDLE; g_st.q[i].gone = 0;
            g_st.head = a + n;
            swr_lock_drop(&g_st.lk);
            atomic_fetch_add(&s_st_bytes, n);
            *buf = g_st.buf; *off = a; return g_st.map + a;
        }
        if (n > g_st.size / 2) break;   // too big for the ring: a buffer of its own
    wait:;
        // the ring is full: wait for the oldest committed allocation's submission; when only the recording's own remain, overflow
        uint64_t v = g_st.qt != g_st.qh ? g_st.q[g_st.qt % 4096].value : 0;
        if (!v) break;
        swr_lock_drop(&g_st.lk);
        atomic_fetch_add(&s_st_waits, 1);
        vks_wait(v, UINT64_MAX);
        swr_lock_take(&g_st.lk);
    }
    // Overflow: a host buffer for this submission alone, released with it. One chunk of at least 32 MB serves the rest of the submission: a buffer and an allocation per request
    // was 1,800 allocations a second, and frames of 10 s, while MKW loads
    static struct { VkBuffer b; uint8_t *map; VkDeviceSize used, size; unsigned qi; int owner; } oc;
    if (oc.b && oc.owner == owner && g_st.qt <= oc.qi && oc.qi != g_st.qh && g_st.q[oc.qi % 4096].ovf == oc.b && !g_st.q[oc.qi % 4096].value) {
        VkDeviceSize a2 = (oc.used + align - 1) / align * align;
        if (a2 + n <= oc.size) { oc.used = a2 + n; swr_lock_drop(&g_st.lk); atomic_fetch_add(&s_st_bytes, n); *buf = oc.b; *off = a2; return oc.map + a2; }
    }
    { static uint64_t said; uint64_t tn = now_ns() / 1000000; if (tn - said > 2000) { said = tn; unsigned i0 = g_st.qt % 4096; uint64_t held = 0; unsigned novf = 0;
        for (unsigned k = g_st.qt; k != g_st.qh; k++) if (g_st.q[k % 4096].ovf) { novf++; held += g_st.q[k % 4096].ovf_mem.size; }
        VKLOG("staging overflow: %llu bytes asked by slot %d; the ring holds %u allocations (%u overflow buffers, %llu MB), head %llu tail %llu%s; the oldest: slot %d value %llu (GPU done %llu, assigned %llu)", (unsigned long long)n, owner, g_st.qh - g_st.qt, novf,
              (unsigned long long)(held >> 20), (unsigned long long)g_st.head, (unsigned long long)g_st.tail, g_st.wrapped ? " wrapped" : "", g_st.qt != g_st.qh ? g_st.q[i0].owner : -1, g_st.qt != g_st.qh ? (unsigned long long)g_st.q[i0].value : 0ull,
              (unsigned long long)atomic_load(&g_vk.tl_done), (unsigned long long)atomic_load(&g_vk.tl_assigned)); } }
    if (g_st.qh - g_st.qt >= 4095) { swr_lock_drop(&g_st.lk); VKRED("staging: the list of allocations is full (%u, all of submissions not yet done): %llu bytes are not given", g_st.qh - g_st.qt, (unsigned long long)n); return NULL; }
    st_reclaim_ovf();
    VkDeviceSize chunk = n > (32u << 20) ? n : (32u << 20);
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, chunk, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
    VkBuffer b = VK_NULL_HANDLE; vk_alloc m;
    void *p = NULL;
    if (vkCreateBuffer(g_vk.dev, &bci, NULL, &b) == VK_SUCCESS) {
        VkMemoryRequirements mr; vkGetBufferMemoryRequirements(g_vk.dev, b, &mr);
        // a chunk of its own (32 MB or more: a dedicated allocation, vk_dev.c), freed with its submission: it may go past the system memory cap (vk_alloc_transient)
        vk_alloc_transient(1); int bad = vk_alloc_mem(&mr, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &m); vk_alloc_transient(0);
        if (!bad) {
            vkBindBufferMemory(g_vk.dev, b, m.mem, m.off); p = m.map;
            unsigned i = g_st.qh++ % 4096;
            g_st.q[i].value = 0; g_st.q[i].owner = owner; g_st.q[i].begin = g_st.q[i].end = 0; g_st.q[i].ovf = b; g_st.q[i].ovf_mem = m; g_st.q[i].gone = 0;
            oc.b = b; oc.map = p; oc.used = n; oc.size = chunk; oc.qi = g_st.qh - 1; oc.owner = owner;
        } else { vkDestroyBuffer(g_vk.dev, b, NULL); b = VK_NULL_HANDLE; }
    }
    swr_lock_drop(&g_st.lk);
    if (!p) { atomic_fetch_add(&s_st_fail, 1); VKRED("staging: no host memory for %llu bytes", (unsigned long long)n); return NULL; }
    atomic_fetch_add(&s_st_ovf, 1); atomic_fetch_add(&s_st_bytes, n);
    *buf = b; *off = 0; return p;
}
uint64_t vkm_budget_left(void) { return g_budget_used >= g_budget ? 0 : g_budget - g_budget_used; }
void vkm_budget_take(uint64_t n) { g_budget_used += n; }

// ---------- Pools ----------
static uint64_t g_cen_frame;   // the frame being recorded, for the census (vkm_frame_tick)
static int g_cen_on;   // NXRT_VK_POOL_CENSUS is set
static int pool_cmp(const void *a, const void *b) { uintptr_t x = (*(pool_t_ *const *)a)->lo, y = (*(pool_t_ *const *)b)->lo; return x < y ? -1 : x > y; }
// g_maxhi[i]: the highest end among pools 0..i (sorted by start), rebuilt with every change of g_pool under g_lk exclusive (pool_reindex)
static uintptr_t g_maxhi[MAXPOOL];
static void pool_reindex(void) { uintptr_t m = 0; for (int i = 0; i < g_npool; i++) { if (g_pool[i]->hi > m) m = g_pool[i]->hi; g_maxhi[i] = m; } }
static pool_t_ *pool_find(uintptr_t a, uint64_t len) {   // caller holds g_lk (shared): binary search on start, then back through the pools that can still reach a+len
    int lo = 0, hi = g_npool - 1, hit = -1;
    while (lo <= hi) { int m = (lo + hi) / 2; if (g_pool[m]->lo <= a) { hit = m; lo = m + 1; } else hi = m - 1; }
    if (hit >= 0 && a + len <= g_pool[hit]->hi) return g_pool[hit];
    // A pool starting after a cannot hold it; one before hit can only if some pool up to it ends at or past a+len. The lowest index wins, as the old full scan's
    // first match did: that scan over all ~4,500 pools for every miss (an address in no pool) was a quarter of the translation thread's time in Hyrule Field
    int found = -1;
    for (int i = hit; i >= 0 && g_maxhi[i] >= a + len; i--) if (a + len <= g_pool[i]->hi) found = i;
    return found >= 0 ? g_pool[found] : NULL;
}

static int win_of(const pool_t_ *p, uint64_t off) { int k = p->nwin - 1; while (k > 0 && p->win_lo[k] > off) k--; return k; }   // the last window starting at or before off
static int win_for(const pool_t_ *p, uint64_t off, uint64_t n) { int k = win_of(p, off); return off + n <= p->win_lo[k] + p->win_n[k] ? k : -1; }   // the window holding all of it, or -1

// e13 (2026-12-16; Longshot bbe0730f, ProjectReLink db665eb7: ideas only): a pool granule's sparse bind is not waited for on the CPU. Waiting on its fence
// drained the whole queue first (about 4 ms a bind; in real play 1.6 s of Mario Kart's 9.9 s of slow frames, 0.4 s of Ocarina's 5.8 s). With
// NXRT_VK_SPARSE_GPU_WAIT (default on since the 2026-12-16 test round; =0 the old CPU wait) the bind signals a timeline semaphore and every later queue submission
// waits for its value on the GPU.
static VkSemaphore g_sb_sem; static uint64_t g_sb_val;   // g_vk.qlock: the value the last bind signals
static _Atomic uint64_t g_sb_n;
int vkm_sb_gpuwait(void) { static int on = -1; if (on < 0) { const char *e = getenv("NXRT_VK_SPARSE_GPU_WAIT"); on = !(e && *e == '0'); if (on) VKLOG("sparse binds: waited for on the GPU (NXRT_VK_SPARSE_GPU_WAIT=0: on the CPU)"); } return on; }
// Caller holds g_vk.qlock: fills *w with the wait for every bind made so far; 0 when there is none
int vkm_sb_wait_info(VkSemaphoreSubmitInfo *w) {
    if (!g_sb_val) return 0;
    *w = (VkSemaphoreSubmitInfo){VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, NULL, g_sb_sem, g_sb_val, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0};
    return 1;
}
// Before memory a bind may still use is freed: every bind made so far is done
static void sb_drain(void) {
    if (!g_sb_sem) return;
    swr_lock_take(&g_vk.qlock); uint64_t v = g_sb_val; swr_lock_drop(&g_vk.qlock);
    VkSemaphoreWaitInfo wi = {VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, NULL, 0, 1, &g_sb_sem, &v};
    if (v) vkWaitSemaphores(g_vk.dev, &wi, UINT64_MAX);
}

static _Atomic int g_dormant_n;   // pools still dormant (a28)
static void pool_free(pool_t_ *p) {
    if (p->sparse && !p->pch) sb_drain();
    if (atomic_exchange(&p->dormant, 0)) atomic_fetch_sub(&g_dormant_n, 1);
    for (int k = 0; k < p->nwin; k++) if (p->buf[k]) vkDestroyBuffer(g_vk.dev, p->buf[k], NULL);
    if (p->mbuf) { vkDestroyBuffer(g_vk.dev, p->mbuf, NULL); vk_free_mem(&p->mmem); }
    if (p->pch) { for (uint32_t k = 0; k < p->npch; k++) if (p->pch[k]) vkFreeMemory(g_vk.dev, p->pch[k], NULL); free(p->pch); free(p->gran); }
    else if (p->placed) { if (p->pmem) vkFreeMemory(g_vk.dev, p->pmem, NULL); }
    else if (p->sparse) { for (uint64_t g = 0; g < p->ngran; g++) vk_free_mem(&p->gran[g]); free(p->gran); }
    else for (int k = 0; k < p->nwin; k++) vk_free_mem(&p->mem[k]);
    free(p->up); free(p->hot_at); free(p->last_dirty); free(p->streak); free(p->hot); free((void *)p->gpu_pending); free(p->committed);
    free(p->cen); free(p->lz); free(p->lz_n); free(p->lz_fail); free(p->lz_hold); free(p);
}
static void pool_free_cb(void *arg) { pool_free(arg); }

// ---------- Placed pools (plan A step 3a) ----------
// The idea is mkw-recomp's (runtime/gfx/vk/mem/vk_mem_back.c placed_pool; MIT, from smo-recomp's heap-placed): VK_EXT_map_memory_placed maps a cached,
// coherent host-visible allocation of the driver's at a chosen address, so the pool's guest pages ARE the buffer's memory. The mirror below needs a
// copy up for every page the CPU writes and a copy back (or a lazy page) for every GPU write; a placed pool needs neither. The GPU reads it over PCIe on
// a discrete card (plan A 3b adds a VRAM mirror for buffer bindings). Only for pools the CPU and the GPU both access, that are neither physical nor
// virtual (those alias pages through the sparse page table, hle_nvn.c MapVirtual), page-aligned, and fit one buffer. On by default since 2026-11-21
// (Ocarina gameplay: the default path's speed, 23.0 vs 22.7/23.4 FPS, with no CPU write-backs); NXRT_VK_PLACED=0: mirrored as before. Linux only: the release needs fresh anonymous pages over the driver's reservation
static _Atomic uint32_t g_next_flags = ~0u;   // vkm_pool_next_flags: the flags of the pool the next vkm_pool_add makes
void vkm_pool_next_flags(uint32_t flags) { atomic_store(&g_next_flags, flags); }
static _Atomic uint64_t s_placed_n, s_placed_b, s_placed_fail;
static int guest_copy(void *dst, const void *src, size_t n);
void nxrt_die(const char *fmt, ...);
#define die(...) nxrt_die(__VA_ARGS__)
#ifdef __linux__
#include <sys/mman.h>
static PFN_vkMapMemory2KHR p_map2; static PFN_vkUnmapMemory2KHR p_unmap2;
static int placed_on(void) {
    static int v = -1;
    if (v < 0) {
        v = vkc_int("placed", 1) && g_vk.has.map_placed && g_vk.has.map2;
        if (v) { p_map2 = (PFN_vkMapMemory2KHR)vkGetDeviceProcAddr(g_vk.dev, "vkMapMemory2KHR"); p_unmap2 = (PFN_vkUnmapMemory2KHR)vkGetDeviceProcAddr(g_vk.dev, "vkUnmapMemory2KHR"); v = p_map2 && p_unmap2; }
        if (v) VKLOG("memory pools: placed at their guest addresses where they can be (NXRT_VK_PLACED)");
        else if (vkc_int("placed", 1)) VKRED("NXRT_VK_PLACED: this device has no VK_EXT_map_memory_placed / VK_KHR_map_memory2: pools mirrored as before");
    }
    return v;
}
static int replace_anon(uintptr_t lo, uint64_t n) {
    return mmap(nxrt_g2h(lo), (size_t)n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == nxrt_g2h(lo);   // a1: lo is a guest address
}
// 1: p is placed (buf[0] over [base, base+size), nwin 1)
static int pool_place(pool_t_ *p, uint32_t flags) {
    // NVN pool flags: CPU_NO_ACCESS 0x1, GPU_NO_ACCESS 0x8, PHYSICAL 0x100, VIRTUAL 0x200
    if (!placed_on() || flags == ~0u || (flags & (0x1 | 0x8 | 0x100 | 0x200))) return 0;
    if ((p->lo & (PAGE - 1)) || (p->hi & (PAGE - 1)) || (g_max_buffer && p->size > g_max_buffer)) return 0;
    const char *why = NULL; VkBuffer buf = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE;
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, p->size, g_usage, VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
    VkMemoryRequirements mr = {0}; int type = -1;
    if (vkCreateBuffer(g_vk.dev, &bci, NULL, &buf) != VK_SUCCESS) why = "no buffer";
    else {
        vkGetBufferMemoryRequirements(g_vk.dev, buf, &mr);
        VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;   // the game's CPU reads it too
        // NXRT_VK_PLACED_VRAM (boot-time test): 1 = pools the game made CPU_UNCACHED (0x2: it does not read them on the CPU), 2 = every placed pool, in device-local
        // host-visible memory (resizable BAR): GPU reads stay in video memory instead of crossing PCIe (small culling dispatches are bound by that latency);
        // CPU writes go write-combined over the bus, CPU reads become very slow. Falls back to the cached type when there is no such type or no room
        static int pv = -1; if (pv < 0) { pv = vkc_int("placed_vram", 0); if (pv) VKLOG("memory pools: NXRT_VK_PLACED_VRAM=%d: %s placed in device-local host-visible memory", pv, pv == 1 ? "CPU_UNCACHED pools" : "all pools"); }
        // pv 3: chosen by NXRT_VK_PLACED_VRAM_FLAGS (the NVN flags' low byte, exact; 0 = any) and NXRT_VK_PLACED_VRAM_MIN_KB (0 = any size)
        static int pvf = -1, pvmin; if (pvf < 0) { pvf = vkc_int("placed_vram_flags", 0); pvmin = vkc_int("placed_vram_min_kb", 0); if (pv == 3) VKLOG("memory pools: NXRT_VK_PLACED_VRAM=3: flags %#x, at least %d KB", pvf, pvmin); }
        int pv3 = pv == 3 && (!pvf || (flags & 0xff) == (uint32_t)pvf) && p->size >= (uint64_t)pvmin << 10;
        // pv 4: the pools listed in NXRT_VK_PLACED_VRAM_SIZES, "size:flags[,...]" in hex (e.g. 655000:24), learned from the "VRAM candidates" log line:
        // pools the GPU writes and no texture lives in, which the next run places in video memory at their creation
        static char sizes[2048]; static int sz_init; if (!sz_init) { const char *e = getenv("NXRT_VK_PLACED_VRAM_SIZES"); snprintf(sizes, sizeof sizes, "%s", e ? e : ""); sz_init = 1; if (pv == 4) VKLOG("memory pools: NXRT_VK_PLACED_VRAM=4: listed sizes %s", sizes); }
        if (pv == 4 && sizes[0]) { char want[40]; snprintf(want, sizeof want, "%llx:%x", (unsigned long long)p->size, flags & 0xff);
            for (const char *q = sizes; *q; ) { const char *c = strchr(q, ','); size_t n = c ? (size_t)(c - q) : strlen(q); if (n == strlen(want) && !strncmp(q, want, n)) { pv3 = 1; break; } if (!c) break; q = c + 1; } }
        if (pv == 2 || (pv == 1 && (flags & 0x2)) || pv3) {
            VkMemoryPropertyFlags vw = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
            for (uint32_t i = 0; i < g_vk.memp.memoryTypeCount && type < 0; i++) if ((mr.memoryTypeBits >> i & 1) && (g_vk.memp.memoryTypes[i].propertyFlags & vw) == vw) type = (int)i;
        }
        for (uint32_t i = 0; i < g_vk.memp.memoryTypeCount && type < 0; i++) if ((mr.memoryTypeBits >> i & 1) && (g_vk.memp.memoryTypes[i].propertyFlags & want) == want) type = (int)i;
        if (type < 0) why = "no cached coherent host-visible memory type"; else if (mr.size != p->size) why = "the allocation would not be the pool's size";
    }
    if (!why) {
        VkMemoryAllocateFlagsInfo fi = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, NULL, VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT, 0};   // the pool table asks for device addresses (vkm_gmem_table)
        VkMemoryDedicatedAllocateInfo ded = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, (g_usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) ? &fi : NULL, VK_NULL_HANDLE, buf};
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &ded, p->size, (uint32_t)type};
        VkResult ar = vkAllocateMemory(g_vk.dev, &ai, NULL, &mem);
        if (ar != VK_SUCCESS && (g_vk.memp.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {   // NXRT_VK_PLACED_VRAM: video memory full, the cached host type instead
            VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT; type = -1;
            for (uint32_t i = 0; i < g_vk.memp.memoryTypeCount && type < 0; i++) if ((mr.memoryTypeBits >> i & 1) && (g_vk.memp.memoryTypes[i].propertyFlags & want) == want) type = (int)i;
            if (type >= 0) { ai.memoryTypeIndex = (uint32_t)type; ar = vkAllocateMemory(g_vk.dev, &ai, NULL, &mem); }
        }
        if (ar != VK_SUCCESS) why = "no memory";
        else if (g_vk.memp.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) { static _Atomic uint64_t vn, vb; uint64_t k = atomic_fetch_add(&vn, 1) + 1, b = atomic_fetch_add(&vb, p->size) + p->size;
            if (k <= 4 || !(k & (k - 1))) VKLOG("memory pool %p+%#llx (flags %#x) in video memory (NXRT_VK_PLACED_VRAM): %llu pools, %llu MB so far", p->key, (unsigned long long)p->size, flags, (unsigned long long)k, (unsigned long long)(b >> 20)); }
        else if (vkBindBufferMemory(g_vk.dev, buf, mem, 0) != VK_SUCCESS) why = "bind failed";
    }
    if (!why) {   // fill it through an ordinary map, then put it in place over the guest pages
        VkMemoryMapInfoKHR mi = {VK_STRUCTURE_TYPE_MEMORY_MAP_INFO_KHR, NULL, 0, mem, 0, VK_WHOLE_SIZE};
        VkMemoryUnmapInfoKHR ui = {VK_STRUCTURE_TYPE_MEMORY_UNMAP_INFO_KHR, NULL, 0, mem};
        void *m = NULL;
        if (p_map2(g_vk.dev, &mi, &m) != VK_SUCCESS) why = "map failed";
        else {
            if (guest_copy(m, nxrt_g2h(p->base), (size_t)p->size)) why = "guest range not readable";
            p_unmap2(g_vk.dev, &ui);
            if (!why) {
                VkMemoryMapPlacedInfoEXT pl = {VK_STRUCTURE_TYPE_MEMORY_MAP_PLACED_INFO_EXT, NULL, nxrt_g2h(p->base)};   // a1: placed over the guest's pages, at their host address
                mi.pNext = &pl; mi.flags = VK_MEMORY_MAP_PLACED_BIT_EXT; m = NULL;
                if (p_map2(g_vk.dev, &mi, &m) != VK_SUCCESS || m != nxrt_g2h(p->base)) {
                    // the guest range may be gone: fresh pages, which lost what the copy holds: put it back from the driver's allocation
                    if (!replace_anon(p->base, p->size)) die("a placed map failed and the guest range is lost");
                    mi.pNext = NULL; mi.flags = 0; m = NULL;
                    if (p_map2(g_vk.dev, &mi, &m) == VK_SUCCESS) { memcpy(nxrt_g2h(p->base), m, (size_t)p->size); p_unmap2(g_vk.dev, &ui); }
                    why = "placed map failed";
                }
            }
        }
    }
    if (why) {
        uint64_t k = atomic_fetch_add(&s_placed_fail, 1) + 1;
        if (k <= 8 || !(k & (k - 1))) VKLOG("memory pool %p+%#llx (flags %#x) not placed (%s): mirrored (%llu so far)", p->key, (unsigned long long)(p->hi - p->lo), flags, why, (unsigned long long)k);
        if (buf) vkDestroyBuffer(g_vk.dev, buf, NULL);
        if (mem) vkFreeMemory(g_vk.dev, mem, NULL);
        return 0;
    }
    p->placed = 1; p->pmem = mem; p->buf[0] = buf; p->nwin = 1; p->win_lo[0] = 0; p->win_n[0] = p->size; p->bound = p->size;
    vk_name((uint64_t)buf, VK_OBJECT_TYPE_BUFFER, "nvn memory pool (placed)");
    uint64_t n = atomic_fetch_add(&s_placed_n, 1) + 1; atomic_fetch_add(&s_placed_b, p->size);
    if (n <= 16 || !(n & (n - 1))) VKLOG("memory pool %p+%#llx (flags %#x): placed at its guest address (%llu pools, %llu MB so far)", p->key, (unsigned long long)p->size, flags,
                                         (unsigned long long)n, (unsigned long long)(atomic_load(&s_placed_b) >> 20));
    return 1;
}
// The pool goes: its pages become the game's own again, with the pool's last contents (the console's memory outlives the pool). On the thread that
// finalizes it, before anything else can reuse the range; the buffer and its memory go later (vk_retire), the driver's map already undone
static void pool_unplace_sparse(pool_t_ *p);
static void pool_unplace(pool_t_ *p) {
    if (p->placed == 3) { pool_unplace_sparse(p); return; }
    void *keep = malloc((size_t)p->size); if (!keep) die("out of memory releasing a placed pool");
    memcpy(keep, nxrt_g2h(p->base), (size_t)p->size);
    VkMemoryUnmapInfoKHR ui = {VK_STRUCTURE_TYPE_MEMORY_UNMAP_INFO_KHR, NULL, VK_MEMORY_UNMAP_RESERVE_BIT_EXT, p->pmem};
    if (p_unmap2(g_vk.dev, &ui) != VK_SUCCESS || !replace_anon(p->base, p->size)) die("a placed pool's map could not be undone");
    memcpy(nxrt_g2h(p->base), keep, (size_t)p->size); free(keep);
    atomic_fetch_sub(&s_placed_n, 1); atomic_fetch_sub(&s_placed_b, p->size);
    p->placed = 2;   // unmapped; pool_free frees the memory
}
// ---------- Placed sparse pools (2026-12-11) ----------
// A pool bigger than the device's largest buffer cannot be placed (one buffer over one allocation): it got sparse windows over device-local granules, a full
// second copy of guest memory. Sports Resort's main resource pool (flags 0x24, 4272 MB; the AMD 890M's largest buffer is 4095 MB) was fully resident in guest
// memory AND in device memory, and on an integrated GPU both are system RAM: 4.3 GB twice. Here the granules are system memory mapped AT the guest range
// (VK_EXT_map_memory_placed), so guest memory is what the windows bind: nothing copied up, nothing written back, as a placed pool. Integrated GPUs only (a
// discrete GPU keeps the VRAM copy, its reads would cross PCIe); same pool kinds as pool_place. Chunks of 64 MB (one allocation each), filled from guest memory
// through an ordinary map, then mapped in place; any failure puts the guest range back as it was and the pool is mirrored as before. Checked on RADV first
// (research/e5/placedsparse). NXRT_VK_PLACED_SPARSE=0: off
static void unplace_range(VkDeviceMemory m, uintptr_t at, uint64_t n) {   // the chunk's map goes, the guest range gets fresh pages with its contents
    void *keep = malloc((size_t)n); if (!keep) die("out of memory releasing a placed chunk");
    memcpy(keep, nxrt_g2h(at), (size_t)n);
    VkMemoryUnmapInfoKHR ui = {VK_STRUCTURE_TYPE_MEMORY_UNMAP_INFO_KHR, NULL, VK_MEMORY_UNMAP_RESERVE_BIT_EXT, m};
    if (p_unmap2(g_vk.dev, &ui) != VK_SUCCESS || !replace_anon(at, n)) die("a placed chunk's map could not be undone");
    memcpy(nxrt_g2h(at), keep, (size_t)n); free(keep);
}
static int pool_place_sparse(pool_t_ *p, uint32_t flags) {
    if (!vkc_int("placed_sparse", 1) || g_vk.props.deviceType != VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) return 0;
    if (!placed_on() || flags == ~0u || (flags & (0x1 | 0x8 | 0x100 | 0x200)) || !p->sparse || p->nwin < 2 || !p->gran) return 0;
    if ((p->lo & (PAGE - 1)) || (p->hi & (PAGE - 1)) || p->size % g_gran || p->ngran * g_gran != p->size) return 0;
    const char *why = NULL;
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(g_vk.dev, p->buf[0], &mr);
    VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT; int type = -1;
    for (uint32_t i = 0; i < g_vk.memp.memoryTypeCount; i++) if ((mr.memoryTypeBits >> i & 1) && (g_vk.memp.memoryTypes[i].propertyFlags & want) == want &&
        (type < 0 || !(g_vk.memp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))) type = (int)i;
    if (type < 0) why = "the sparse buffer takes no cached host-visible memory";
    else if (g_gran % mr.alignment) why = "granule not a multiple of the sparse alignment";
    const uint64_t CH = 64ull << 20; uint32_t n = (uint32_t)((p->size + CH - 1) / CH);
    VkDeviceMemory *ch = why ? NULL : calloc(n, sizeof *ch); if (!why && !ch) why = "no memory for the chunk list";
    uint32_t made = 0, mapped = 0;
    VkMemoryAllocateFlagsInfo fi = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, NULL, VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT, 0};
    for (; !why && made < n; made++) {   // allocate and fill through an ordinary map
        uint64_t at = (uint64_t)made * CH, sz = p->size - at < CH ? p->size - at : CH;
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, (g_usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) ? &fi : NULL, sz, (uint32_t)type};
        if (vkAllocateMemory(g_vk.dev, &ai, NULL, &ch[made]) != VK_SUCCESS) { why = "no memory"; break; }
        VkMemoryMapInfoKHR mi = {VK_STRUCTURE_TYPE_MEMORY_MAP_INFO_KHR, NULL, 0, ch[made], 0, VK_WHOLE_SIZE}; VkMemoryUnmapInfoKHR ui = {VK_STRUCTURE_TYPE_MEMORY_UNMAP_INFO_KHR, NULL, 0, ch[made]};
        void *m = NULL; if (p_map2(g_vk.dev, &mi, &m) != VK_SUCCESS) { made++; why = "map failed"; break; }
        int bad = guest_copy(m, nxrt_g2h(p->base + at), (size_t)sz); p_unmap2(g_vk.dev, &ui);
        if (bad) { made++; why = "guest range not readable"; break; }
    }
    for (; !why && mapped < n; mapped++) {   // in place over the guest pages
        uint64_t at = (uint64_t)mapped * CH, sz = p->size - at < CH ? p->size - at : CH;
        VkMemoryMapPlacedInfoEXT pl = {VK_STRUCTURE_TYPE_MEMORY_MAP_PLACED_INFO_EXT, NULL, nxrt_g2h(p->base + at)};
        VkMemoryMapInfoKHR mi = {VK_STRUCTURE_TYPE_MEMORY_MAP_INFO_KHR, &pl, VK_MEMORY_MAP_PLACED_BIT_EXT, ch[mapped], 0, VK_WHOLE_SIZE};
        void *m = NULL;
        if (p_map2(g_vk.dev, &mi, &m) != VK_SUCCESS || m != nxrt_g2h(p->base + at)) {   // this range may be gone: fresh pages with the chunk's copy
            if (!replace_anon(p->base + at, sz)) die("a placed chunk's map failed and the guest range is lost");
            VkMemoryMapInfoKHR m0 = {VK_STRUCTURE_TYPE_MEMORY_MAP_INFO_KHR, NULL, 0, ch[mapped], 0, VK_WHOLE_SIZE}; VkMemoryUnmapInfoKHR ui = {VK_STRUCTURE_TYPE_MEMORY_UNMAP_INFO_KHR, NULL, 0, ch[mapped]};
            void *c = NULL; if (p_map2(g_vk.dev, &m0, &c) == VK_SUCCESS) { memcpy(nxrt_g2h(p->base + at), c, (size_t)sz); p_unmap2(g_vk.dev, &ui); }
            why = "placed map failed"; break;
        }
    }
    if (!why) {   // every granule into every window that covers it, in one bind
        uint64_t nbind = 0; for (int k = 0; k < p->nwin; k++) nbind += p->win_n[k] / g_gran;
        VkSparseMemoryBind *b = calloc(nbind, sizeof *b); VkSparseBufferMemoryBindInfo bis[MAXWIN]; uint64_t nb = 0; int nbi = 0;
        if (!b) why = "no memory for the binds";
        for (int k = 0; !why && k < p->nwin; k++) { uint64_t first = nb;
            for (uint64_t at = p->win_lo[k]; at < p->win_lo[k] + p->win_n[k]; at += g_gran)
                b[nb++] = (VkSparseMemoryBind){at - p->win_lo[k], g_gran, ch[at / CH], at % CH, 0};
            bis[nbi++] = (VkSparseBufferMemoryBindInfo){p->buf[k], (uint32_t)(nb - first), b + first}; }
        if (!why) {
            VkBindSparseInfo si = {VK_STRUCTURE_TYPE_BIND_SPARSE_INFO, NULL, 0, NULL, (uint32_t)nbi, bis, 0, NULL, 0, NULL, 0, NULL};
            VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; VkFence f; vkCreateFence(g_vk.dev, &fci, NULL, &f);
            swr_lock_take(&g_vk.qlock); VkResult r = vkQueueBindSparse(g_vk.q, 1, &si, f); swr_lock_drop(&g_vk.qlock);
            if (r == VK_SUCCESS) vkWaitForFences(g_vk.dev, 1, &f, VK_TRUE, UINT64_MAX); else why = "vkQueueBindSparse failed";
            vkDestroyFence(g_vk.dev, f, NULL);
        }
        free(b);
    }
    if (why) {
        VKLOG("memory pool %p+%#llx (flags %#x) not placed sparse (%s): mirrored as before", p->key, (unsigned long long)p->size, flags, why);
        for (uint32_t k = 0; k < mapped; k++) { uint64_t at = (uint64_t)k * CH; unplace_range(ch[k], p->base + at, p->size - at < CH ? p->size - at : CH); }
        for (uint32_t k = 0; ch && k < made; k++) if (ch[k]) vkFreeMemory(g_vk.dev, ch[k], NULL);
        free(ch); return 0;
    }
    for (uint64_t g = 0; g < p->ngran; g++) { uint64_t at = g * g_gran; p->gran[g] = (vk_alloc){ch[at / CH], at % CH, g_gran, NULL, -1, 1, 0, type}; }
    p->pch = ch; p->npch = n; p->pch_size = (uint32_t)(CH >> 20); p->placed = 3; p->bound = p->size; atomic_fetch_add(&g_bind_gen, 1);
    atomic_fetch_add(&s_placed_n, 1); atomic_fetch_add(&s_placed_b, p->size);
    VKLOG("memory pool %p+%#llx (flags %#x): placed sparse at its guest address, %d windows over %u chunks of system memory: one copy (NXRT_VK_PLACED_SPARSE)", p->key,
          (unsigned long long)p->size, flags, p->nwin, n);
    return 1;
}
static void pool_unplace_sparse(pool_t_ *p) {
    const uint64_t CH = (uint64_t)p->pch_size << 20;
    for (uint32_t k = 0; k < p->npch; k++) { uint64_t at = (uint64_t)k * CH; unplace_range(p->pch[k], p->base + at, p->size - at < CH ? p->size - at : CH); }
    atomic_fetch_sub(&s_placed_n, 1); atomic_fetch_sub(&s_placed_b, p->size);
    p->placed = 4;   // unmapped; pool_free frees the chunks
}
// ---------- Dormant pools (a28, 2026-12-14) ----------
// A placed pool is driver memory the size of the pool, held whole from the pool's creation. Every game measured makes one very large pool at its start (flags 0x24,
// 0.7 to 4.3 GB: its main resource heap, texture data the CPU reads for uploads) and, over whole check runs with gameplay, is never handed a GPU address in it and never
// makes a buffer in it: 2.4 GB held for nothing in Ocarina of Time and Mario Kart World, 3 GB in Star Fox (research/a28). Such a pool (NXRT_VK_PLACE_DEFER_MB, default
// 512 MB and more; 0 = off, placed as before) is not placed: its guest pages stay the game's own, backed only where the game touched them, and it gets the unbacked
// sparse buffer every pool the layer cannot place gets. While dormant the every-pool sync steps over it (vkm_sync_all would copy its pages into video memory: the GPU
// cannot reach a pool the game holds no GPU address of). The first GPU address handed out in it (vkm_pool_gpu_addr: the pool's address, a buffer made in it, a
// texture's address, an event) or the first buffer range the layer asks of it (pool_window) wakes it: from then on an ordinary mirror, the path every pool takes on
// Windows and with NXRT_VK_PLACED=0. It is not placed late: placing copies the pool and maps over it, and by then other threads use its memory. Pools that would be
// placed sparse (larger than the device's largest buffer, integrated GPUs) are left as they are: woken, such a pool would be a second copy in system memory
static int pool_dormant_pick(const pool_t_ *p, uint32_t flags) {
    static int mb = -1; if (mb < 0) { mb = vkc_int("place_defer_mb", 512); if (mb < 0) mb = 0; }
    if (!mb || p->size < (uint64_t)mb << 20 || !g_vk.has.sparse_buffer || !placed_on()) return 0;
    if (flags == ~0u || (flags & (0x1 | 0x8 | 0x100 | 0x200)) || (p->lo & (PAGE - 1)) || (p->hi & (PAGE - 1)) || (g_max_buffer && p->size > g_max_buffer)) return 0;   // pool_place's own conditions
    VKLOG("memory pool %p+%#llx (flags %#x, %llu MB): dormant, not placed: its memory stays the game's until the GPU side is given an address in it (NXRT_VK_PLACE_DEFER_MB=%d)",
          p->key, (unsigned long long)p->size, flags, (unsigned long long)(p->size >> 20), mb);
    return 1;
}
#else
static int pool_dormant_pick(const pool_t_ *p, uint32_t flags) { (void)p; (void)flags; return 0; }
static int pool_place(pool_t_ *p, uint32_t flags) { (void)p; (void)flags; return 0; }
static void pool_unplace(pool_t_ *p) { (void)p; }
static int pool_place_sparse(pool_t_ *p, uint32_t flags) { (void)p; (void)flags; return 0; }
static void pool_unplace_sparse(pool_t_ *p) { (void)p; }
#endif

void vkm_pool_add(uint64_t mem, uint64_t size) {
    if (!g_vk.up || !mem || !size) return;
    uint32_t nflags = atomic_exchange(&g_next_flags, ~0u);
    pool_t_ *p = calloc(1, sizeof *p);
    p->lo = (uintptr_t)mem; p->hi = p->lo + size; p->key = mem;
    p->base = p->lo & ~(uintptr_t)(PAGE - 1);
    p->size = ((p->hi - p->base) + PAGE - 1) & ~(uint64_t)(PAGE - 1); p->npages = p->size / PAGE;
    p->up = calloc(p->npages, sizeof *p->up); p->last_dirty = calloc(p->npages, sizeof *p->last_dirty); p->streak = calloc(p->npages, 1); p->hot = calloc(p->npages, 1); p->hot_at = calloc(p->npages, sizeof *p->hot_at); p->gpu_pending = calloc(p->npages, 1);
    p->committed = calloc(p->npages, 1);
    { static _Atomic uint32_t seq; p->seq = atomic_fetch_add(&seq, 1); }
    { static int cen = -1; if (cen < 0) cen = vkc_int("pool_census", 0); if (cen) g_cen_on = 1; if (cen && p->size >= (uint64_t)cen << 20) { p->cen = calloc((size_t)((p->size + 65535) >> 16), 1); p->cen_f0 = g_cen_frame + 1; } }
    if (pool_dormant_pick(p, nflags)) { atomic_store(&p->dormant, 1); atomic_fetch_add(&g_dormant_n, 1); }
    if (!atomic_load(&p->dormant) && pool_place(p, nflags)) {
        p->nvn_flags = nflags;
        swr_lock_take(&g_lk);
        if (g_npool < MAXPOOL) { g_pool[g_npool++] = p; qsort(g_pool, (size_t)g_npool, sizeof *g_pool, pool_cmp); pool_reindex(); p = NULL; atomic_fetch_add(&g_pool_gen, 1); }
        swr_lock_drop(&g_lk);
        if (p) { VKRED("too many memory pools (%d)", MAXPOOL); pool_unplace(p); pool_free(p); }
        return;
    }
    // MKW has thousands of small pools. Sparse, each first use is a queue bind that waits for the GPU, with a 2 MB granule for a pool of 16 KB: frames of seconds while it loads. A small pool is a plain
    // buffer that gets its memory at first use
    p->sparse = g_vk.has.sparse_buffer && p->size >= (8u << 20);
    VkDeviceSize bsize = p->sparse ? (p->size + g_gran - 1) / g_gran * g_gran : p->size, w = bsize, ov = 0;
    if (g_max_buffer && bsize > g_max_buffer) {   // windows start on granules (or pages), so a granule never straddles two
        w = p->sparse ? g_max_buffer / g_gran * g_gran : g_max_buffer / PAGE * PAGE;
        if (p->sparse && g_alias) { ov = w / 4 < (256ull << 20) ? w / 4 : (256ull << 20); ov = ov / g_gran * g_gran; }
    }
    for (uint64_t at = 0; w > ov && p->nwin < MAXWIN; at += w - ov) {
        p->win_lo[p->nwin] = at; p->win_n[p->nwin] = bsize - at < w ? bsize - at : w; p->nwin++;
        if (at + w >= bsize) break;
    }
    if (!p->nwin || p->win_lo[p->nwin - 1] + p->win_n[p->nwin - 1] < bsize) {
        VKRED("memory pool %p+%#llx does not fit in %d buffers of the device's largest size (%#llx): not mirrored", mem, (unsigned long long)size, MAXWIN, (unsigned long long)g_max_buffer);
        p->nwin = 0; pool_free(p); return;
    }
    if (nvn_dirty_lazy_pages()) nvn_dirty_lazy_in(p->base, (size_t)p->size, 1);   // pages another pool handed to the device: this pool's copy is taken from guest memory
    VkBufferCreateFlags fl = p->sparse ? VK_BUFFER_CREATE_SPARSE_BINDING_BIT | VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT | (ov ? VK_BUFFER_CREATE_SPARSE_ALIASED_BIT : 0) : 0;
    int ok = p->up && p->hot && p->committed;
    for (int k = 0; ok && k < p->nwin; k++) {
        VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, fl, p->win_n[k], g_usage, VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
        ok = vkCreateBuffer(g_vk.dev, &bci, NULL, &p->buf[k]) == VK_SUCCESS;
        if (ok) vk_name((uint64_t)p->buf[k], VK_OBJECT_TYPE_BUFFER, "nvn memory pool");
    }
    if (!ok) { VKRED("cannot create the buffer of memory pool %p+%#llx", mem, (unsigned long long)size); pool_free(p); return; }
    if (p->sparse) { p->ngran = bsize / g_gran; p->gran = calloc(p->ngran, sizeof *p->gran); for (uint64_t g = 0; g < p->ngran; g++) p->gran[g].block = -1;
                     if (!atomic_load(&p->dormant) && pool_place_sparse(p, nflags)) p->nvn_flags = nflags; }
    else if (p->size >= (8u << 20)) {   // no sparse binding on this device, a large pool: all of it now
        for (int k = 0; k < p->nwin; k++) {
            VkMemoryRequirements mr; vkGetBufferMemoryRequirements(g_vk.dev, p->buf[k], &mr);
            if (vk_alloc_mem(&mr, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, &p->mem[k])) { VKRED("no device memory for memory pool %p+%#llx", mem, (unsigned long long)size); pool_free(p); return; }
            vkBindBufferMemory(g_vk.dev, p->buf[k], p->mem[k].mem, p->mem[k].off);
        }
        p->bound = p->size;
    }
    if (p->nwin > 1) VKLOG("memory pool %p+%#llx: %d buffers of up to %llu MB%s (the device's largest buffer is %llu MB)", mem, (unsigned long long)size, p->nwin,
                           (unsigned long long)(w >> 20), ov ? ", overlapping by the same memory" : ", side by side", (unsigned long long)(g_max_buffer >> 20));
    int p0_placed_sparse = p->placed == 3;
    swr_lock_take(&g_lk);
    if (g_npool < MAXPOOL) { g_pool[g_npool++] = p; qsort(g_pool, (size_t)g_npool, sizeof *g_pool, pool_cmp); pool_reindex(); p = NULL; atomic_fetch_add(&g_pool_gen, 1); }
    swr_lock_drop(&g_lk);
    if (p) { VKRED("too many memory pools (%d)", MAXPOOL); if (p->placed == 3) pool_unplace(p); pool_free(p); return; }
    static int nlog; if (p0_placed_sparse == 0 && nlog++ < 32) VKLOG("memory pool %p+%#llx: device-local mirror%s", mem, (unsigned long long)size, g_vk.has.sparse_buffer ? ", backed in 2 MB granules on first use" : "");
}

// The NVN layer tells each pool's flags right after adding it (any backend; a pool this one does not mirror is ignored)
// swrctl pool <addr>: the pool holding addr, as the pool table and the GPU see it (clouds hunt)
int vkm_pool_describe(uint64_t addr, char *out, int n) {
    swr_lock_take_shared(&g_lk); pool_t_ *p = pool_find((uintptr_t)addr, 1); int o = 0;
    if (!p) o = snprintf(out, n, "%#llx: in no pool\n", (unsigned long long)addr);
    else { int idx = -1; for (int i = 0; i < g_npool; i++) if (g_pool[i] == p) idx = i;
        uint64_t pg = (addr - p->base) / PAGE;
        o = snprintf(out, n, "%#llx: pool #%d [%#llx, %#llx) size %#llx flags %#x placed %d sparse %d bound %#llx nwin %d da0 %#llx mirror %d/%d page %llu hot %d gpu_pending %d committed %d\n",
                     (unsigned long long)addr, idx, (unsigned long long)p->lo, (unsigned long long)p->hi, (unsigned long long)p->size, p->nvn_flags, p->placed, p->sparse, (unsigned long long)p->bound, p->nwin,
                     (unsigned long long)p->da[0], p->mstate, p->m_full, (unsigned long long)pg, p->hot ? p->hot[pg] : -1, p->gpu_pending ? p->gpu_pending[pg] : -1, p->committed ? p->committed[pg] : -1); }
    for (int i = 0; i < g_npool && o < n - 200; i++) { pool_t_ *q = g_pool[i]; if (q == p || q->base + q->size <= addr || q->base > addr) continue;
        o += snprintf(out + o, n - o, "   also covered by pool #%d [%#llx, %#llx) flags %#x placed %d sparse %d bound %#llx\n", i, (unsigned long long)q->base, (unsigned long long)(q->base + q->size), q->nvn_flags, q->placed, q->sparse, (unsigned long long)q->bound); }
    { int k = 0; for (int i = 0; i < g_npool && o < n - 200; i++) { pool_t_ *q = g_pool[i]; if (q == p || !p || q->base >= p->base + p->size || q->base + q->size <= p->base) continue;
        if (k++ < 6) o += snprintf(out + o, n - o, "   overlaps pool #%d [%#llx, %#llx) flags %#x placed %d\n", i, (unsigned long long)q->base, (unsigned long long)(q->base + q->size), q->nvn_flags, q->placed); } if (k > 6) o += snprintf(out + o, n - o, "   ... %d overlapping pools\n", k); }
    swr_lock_drop_shared(&g_lk); return o;
}
uint32_t vkm_pool_flags_at(uint64_t addr) {   // the NVN flags of the pool holding addr (~0: none)
    swr_lock_take_shared(&g_lk); pool_t_ *p = pool_find((uintptr_t)addr, 1); uint32_t f = p ? p->nvn_flags | (p->placed == 1 || p->placed == 3 ? 0x80000000u : 0) : ~0u; swr_lock_drop_shared(&g_lk); return f;
}
void vkm_pool_flags(uint64_t mem, uint32_t flags) {
    swr_lock_take_shared(&g_lk);
    for (int i = 0; i < g_npool; i++) if (g_pool[i]->key == mem) { g_pool[i]->nvn_flags = flags; break; }
    swr_lock_drop_shared(&g_lk);
}
static _Atomic uint64_t s_wb_noacc_b;   // write-back bytes into pools the CPU cannot access (measured first; NXRT_VK_WB_NOACCESS=0 skips them)
static int wb_skip(uint64_t addr, uint64_t len, int count) {   // 1: a GPU write into a CPU_NO_ACCESS pool, which the CPU never reads: no copy back
    swr_lock_take_shared(&g_lk); pool_t_ *p = pool_find((uintptr_t)addr, len ? len : 1); int noacc = p && (p->nvn_flags & 1); swr_lock_drop_shared(&g_lk);
    if (!noacc) return 0;
    if (count) atomic_fetch_add(&s_wb_noacc_b, len);
    static int keep = -1; if (keep < 0) keep = vkc_int("wb_noaccess", 1);
    return !keep;
}
uint64_t vkm_wb_noaccess_bytes(void) { return atomic_load(&s_wb_noacc_b); }
void vkm_pool_del(uint64_t mem) {
    pool_t_ *p = NULL;
    if (nvn_dirty_lazy_pages()) {   // what the device alone has of it goes back to guest memory while the pool can still be read
        uintptr_t b = 0; uint64_t n = 0;
        swr_lock_take_shared(&g_lk);
        for (int i = 0; i < g_npool; i++) if (g_pool[i]->key == mem) { if (g_pool[i]->lz_pages) { b = g_pool[i]->base; n = g_pool[i]->size; } break; }
        swr_lock_drop_shared(&g_lk);
        if (n) nvn_dirty_lazy_in(b, (size_t)n, 1);
    }
    swr_lock_take(&g_lk);
    for (int i = 0; i < g_npool; i++) if (g_pool[i]->key == mem) { p = g_pool[i]; memmove(&g_pool[i], &g_pool[i + 1], (size_t)(g_npool - i - 1) * sizeof *g_pool); g_npool--; pool_reindex(); atomic_fetch_add(&g_pool_gen, 1); break; }
    swr_lock_drop(&g_lk);
    if (p && (p->placed == 1 || p->placed == 3)) pool_unplace(p);
    if (p) vk_retire(pool_free_cb, p);   // submissions recorded so far may still read it
}

// A dormant pool's first GPU address or buffer range (the caller holds g_lk, shared or exclusive): an ordinary mirror from here on. The pool table is written again
// (g_bind_gen): shaders that load through pointers may now be given addresses in it, and vkm_sync_all brings its pages to the device like any mirror's
static void pool_wake(pool_t_ *p, const char *why) {
    if (!atomic_exchange(&p->dormant, 0)) return;
    atomic_fetch_sub(&g_dormant_n, 1); atomic_fetch_add(&g_bind_gen, 1);
    VKLOG("memory pool %p+%#llx (flags %#x, %llu MB): dormant until now, woken by %s at frame %llu: a mirror from here on (if this costs speed or video memory: NXRT_VK_PLACE_DEFER_MB=0 places it from the start)",
          p->key, (unsigned long long)p->size, p->nvn_flags, (unsigned long long)(p->size >> 20), why, (unsigned long long)g_cen_frame);
}
// The window of p holding [addr, addr+len): buffer and offset, or 0 when the range spans two windows that do not overlap that far (logged once)
static int pool_window(pool_t_ *p, uint64_t addr, uint64_t len, VkBuffer *buf, VkDeviceSize *off) {
    uint64_t o = addr - p->base; int k = win_for(p, o, len ? len : 1);
    if (k < 0) {
        static _Atomic int said; if (!atomic_exchange(&said, 1))
            VKRED("a range %#llx+%#llx spans two of memory pool %p's buffers (the device's largest buffer is %llu MB): it reads zeros (later ones are not logged)",
                  (unsigned long long)addr, (unsigned long long)len, p->key, (unsigned long long)(g_max_buffer >> 20));
        return 0;
    }
    if (atomic_load_explicit(&p->dormant, memory_order_relaxed)) pool_wake(p, "a buffer range asked of it");
    if (p->cen && !p->cen_fuse) p->cen_fuse = g_cen_frame + 1;
    if (p->cen) { uint64_t e = o + (len ? len : 1) - 1; for (uint64_t g = o >> 16; g <= e >> 16 && g < (p->size + 65535) >> 16; g++) p->cen[g] = 1; }
    if (buf) *buf = p->buf[k];
    if (off) *off = o - p->win_lo[k];
    return 1;
}

uint64_t vkm_room(uint64_t addr) {
    uint64_t n = 0;
    swr_lock_take_shared(&g_lk);
    pool_t_ *p = pool_find((uintptr_t)addr, 1);
    if (p) { uint64_t o = addr - p->base; int k = win_of(p, o); uint64_t wend = p->win_lo[k] + p->win_n[k], pend = p->hi - p->base; n = (wend < pend ? wend : pend) - o; }
    swr_lock_drop_shared(&g_lk);
    return n;
}

int vkm_addr(uint64_t addr, uint64_t len, VkBuffer *buf, VkDeviceSize *off) {
    swr_lock_take_shared(&g_lk);
    pool_t_ *p = pool_find((uintptr_t)addr, len ? len : 1);
    int ok = p && pool_window(p, addr, len, buf, off);
    swr_lock_drop_shared(&g_lk);
    return ok;
}

// Sparse backing for [o, o+n) of the buffer: unbound granules get memory and are bound before anything is recorded against them (a bind is a queue
// operation; it is waited for here, which happens once per 2 MB granule)
static int pool_bind(pool_t_ *p, uint64_t o, uint64_t n) {
    if (!p->sparse) {
        if (p->bound) return 0;
        static swr_lock lk = SWR_LOCK_INIT; int rc = 0;
        swr_lock_take(&lk);
        if (!p->bound) for (int k = 0; k < p->nwin && !rc; k++) {
            VkMemoryRequirements mr; vkGetBufferMemoryRequirements(g_vk.dev, p->buf[k], &mr);
            if (vk_alloc_mem(&mr, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, &p->mem[k])) { VKRED("no device memory for memory pool %p+%#llx", p->key, (unsigned long long)p->size); rc = -1; }
            else vkBindBufferMemory(g_vk.dev, p->buf[k], p->mem[k].mem, p->mem[k].off);
        }
        if (!rc) { p->bound = p->size; atomic_fetch_add(&g_bind_gen, 1); }
        swr_lock_drop(&lk);
        return rc;
    }
    uint64_t g0 = o / g_gran, g1 = (o + n + g_gran - 1) / g_gran;
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(g_vk.dev, p->buf[0], &mr);
    VkMemoryRequirements gr = {g_gran, mr.alignment, mr.memoryTypeBits};
    for (;;) {
        uint64_t fresh[32]; int nf = 0, rc = 0;   // granules backed in this round; each is bound into every window that covers it (two where windows overlap)
        for (uint64_t g = g0; g < g1 && g < p->ngran && nf < 32; g++) {
            if (p->gran[g].mem) continue;
            { static uint64_t failed; extern uint64_t now_ns(void); if (failed && now_ns() - failed < 100000000ull) { rc = -1; break; }   // not 18,000 times a second
              if (vk_alloc_mem(&gr, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, &p->gran[g])) { failed = now_ns(); VKRED("no device memory to back pool %p at %#llx", p->key, (unsigned long long)(g * g_gran)); rc = -1; break; } }
            fresh[nf++] = g;
            p->bound += g_gran;
        }
        if (!nf) return rc;
        VkSparseMemoryBind binds[64]; VkSparseBufferMemoryBindInfo bis[MAXWIN]; int nb = 0, nbi = 0;
        for (int k = 0; k < p->nwin; k++) {
            int first = nb;
            for (int i = 0; i < nf; i++) {
                uint64_t at = fresh[i] * g_gran;
                if (at >= p->win_lo[k] && at < p->win_lo[k] + p->win_n[k] && nb < 64)
                    binds[nb++] = (VkSparseMemoryBind){at - p->win_lo[k], g_gran, p->gran[fresh[i]].mem, p->gran[fresh[i]].off, 0};
            }
            if (nb > first) bis[nbi++] = (VkSparseBufferMemoryBindInfo){p->buf[k], (uint32_t)(nb - first), binds + first};
        }
        VkBindSparseInfo si = {VK_STRUCTURE_TYPE_BIND_SPARSE_INFO, NULL, 0, NULL, (uint32_t)nbi, bis, 0, NULL, 0, NULL, 0, NULL};
        uint64_t tb = now_ns();
        if (vkm_sb_gpuwait()) {   // e13: the bind signals the next value; later submissions wait for it on the GPU
            swr_lock_take(&g_vk.qlock);
            if (!g_sb_sem) { VkSemaphoreTypeCreateInfo tci = {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, NULL, VK_SEMAPHORE_TYPE_TIMELINE, 0};
                             VkSemaphoreCreateInfo sci = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &tci, 0}; vkCreateSemaphore(g_vk.dev, &sci, NULL, &g_sb_sem); }
            uint64_t v = g_sb_val + 1;
            VkTimelineSemaphoreSubmitInfo ts = {VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, NULL, 0, NULL, 1, &v};
            si.pNext = &ts; si.signalSemaphoreCount = 1; si.pSignalSemaphores = &g_sb_sem;
            VkResult r = g_sb_sem ? vkQueueBindSparse(g_vk.q, 1, &si, VK_NULL_HANDLE) : VK_ERROR_INITIALIZATION_FAILED;
            if (r == VK_SUCCESS) g_sb_val = v;
            swr_lock_drop(&g_vk.qlock);
            if (r != VK_SUCCESS) { VKRED("vkQueueBindSparse failed (%d)", r); vk_lost("a sparse bind", r); rc = -1; }
            atomic_fetch_add(&g_sb_n, 1);
        } else {
        VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; VkFence f; vkCreateFence(g_vk.dev, &fci, NULL, &f);
        swr_lock_take(&g_vk.qlock);
        VkResult r = vkQueueBindSparse(g_vk.q, 1, &si, f);
        swr_lock_drop(&g_vk.qlock);
        if (r == VK_SUCCESS) vkWaitForFences(g_vk.dev, 1, &f, VK_TRUE, UINT64_MAX); else { VKRED("vkQueueBindSparse failed (%d)", r); vk_lost("a sparse bind", r); rc = -1; }
        vkDestroyFence(g_vk.dev, f, NULL);
        }
        atomic_fetch_add(&g_t_bind, now_ns() - tb); atomic_fetch_add(&g_n_bind, 1);
        if (rc) return rc;
    }
}

// Guest memory is read with a guard: a page that is not mapped any more (a pool the game freed without finalizing) reads as zeros instead of crashing
static int guest_copy(void *dst, const void *src, size_t n) {
    NVN_GUARDED(memset(dst, 0, n); return -1);
    memcpy(dst, src, n); NVN_GUARD_END(); return 0;
}

// A page copied before and written again: hot after HOT_STREAK writes in a row, with at most hot_gap frames between them: a double-buffered upload writes each buffer every other frame,
// and at 2560x1440 a movie's two took 1,470 write faults a frame without this
static void page_rewritten(pool_t_ *p, uint64_t pg) {
    if (p->last_dirty[pg] == (uint32_t)g_frame) return;
    static int gap = -1; if (gap < 0) gap = vkc_int("hot_gap", 2);
    p->streak[pg] = p->last_dirty[pg] + 1 + (uint32_t)gap >= (uint32_t)g_frame ? (uint8_t)(p->streak[pg] < 255 ? p->streak[pg] + 1 : 255) : 1;
    p->last_dirty[pg] = (uint32_t)g_frame;
    if (p->streak[pg] >= HOT_STREAK && !p->hot[pg]) { p->hot[pg] = 1; p->hot_n++; }
}
// Whether page pg's device copy is behind guest memory: never copied, hot, or written (a fault stamped it) since its copy; untracked pages always are
static inline int page_needs(pool_t_ *p, uint64_t pg) {
    if (p->lz && p->lz[pg]) return 0;   // handed to the device (write-back on demand): guest memory is not looked at
    if (atomic_load(&p->gpu_pending[pg])) return 0;   // a GPU write in flight: the device copy is ahead until its bytes are written back
    if (p->hot[pg]) return p->hot_at[pg] != atomic_load(&g_sub_epoch);
    if (!p->up[pg] || !p->span) return 1;
    return nvn_dirty_since_span(p->span, p->base + pg * PAGE, PAGE, p->up[pg]);
}
// A clean group of 64 pages at once: one generation scan from the group's oldest copy
static int group_clean(pool_t_ *p, uint64_t g0) {
    if (!p->span || g0 + 64 > p->npages) return 0;
    uint64_t lo = UINT64_MAX;
    for (uint64_t k = g0; k < g0 + 64; k++) { if (!p->up[k] || p->hot[k] || atomic_load(&p->gpu_pending[k])) return 0; if (p->up[k] < lo) lo = p->up[k]; }
    return !nvn_dirty_since_span(p->span, p->base + g0 * PAGE, 64 * PAGE, lo);
}

typedef struct { VkBufferCopy r[256]; int n; VkBuffer src, dst; } copy_batch;
static void batch_flush(copy_batch *b, VkCommandBuffer cb) { if (b->n) vkCmdCopyBuffer(cb, b->src, b->dst, (uint32_t)b->n, b->r); b->n = 0; }
// [off, off+n) of the pool from src at so: one copy per window it crosses (windows that overlap share their memory, so one of them is enough)
static void batch_put(copy_batch *b, pool_t_ *p, VkCommandBuffer cb, VkBuffer src, VkDeviceSize so, uint64_t off, uint64_t n) {
    while (n) {
        int k = win_of(p, off); uint64_t end = p->win_lo[k] + p->win_n[k], m = off + n <= end ? n : end - off;
        if (b->n == 256 || (b->n && (b->src != src || b->dst != p->buf[k]))) batch_flush(b, cb);
        b->src = src; b->dst = p->buf[k]; b->r[b->n++] = (VkBufferCopy){so, off - p->win_lo[k], m};
        so += m; off += m; n -= m;
    }
}
static void pool_fill_zero(pool_t_ *p, VkCommandBuffer cb, uint64_t off, uint64_t n) {
    while (n) { int k = win_of(p, off); uint64_t end = p->win_lo[k] + p->win_n[k], m = off + n <= end ? n : end - off; vkCmdFillBuffer(cb, p->buf[k], off - p->win_lo[k], m, 0); off += m; n -= m; }
}

// ---------- VRAM mirror of placed pools (plan A step 3b) ----------
// A placed pool is in system memory, so on a discrete GPU every vertex, index, constant and storage access crosses PCIe (Ocarina of Time's gameplay:
// 11.9 FPS placed, 18-19 mirrored). The idea is mkw-recomp's (runtime/gfx/vk/mem/vk_mem_mirror.c, MIT): a device-local copy of the pool that buffer
// bindings use, while guest memory stays the placed buffer the CPU reads and writes. The code is this project's own:
// - made at the pool's first use as a buffer (vkm_use), filled with one GPU copy of the whole pool in the upload command buffer, and its pages
//   write-protected: from then on a page the CPU writes is stamped by the dirty tracker, as for the other pools;
// - CPU -> mirror: a use copies the pages of its range written since their last copy (page_needs: stamps, hot pages, GPU writes in flight), and
//   vkm_sync_all the rest within the frame's budget; the copies are GPU copies from the placed buffer (pm_sync), so the CPU copies nothing;
// - GPU -> guest: a range the replay records as written (storage buffers, copies, fills, updates, texture-to-buffer) is copied from the mirror into
//   the placed buffer right after, in GPU order (placed_wrote), so everything later in the queue and the CPU after the fence see it;
// - shaders that go through loaded pointers find the mirror in the memory pool table (vkm_gmem_table).
// NXRT_VK_PLACED_MIRROR (default 2 since 2026-11-24, see pm_default; 0 = off): 1 = mirrors on a discrete GPU. It was off by default because on the RTX 5080 (laptop, PCIe 4 x16) it loses: Ocarina of
// Time's gameplay, same scene, switched live every 15 s (s2r-builds abc3.sh, 2026-11-21): system memory 35.6 ms of GPU a frame (25.7 FPS), mirror with
// whole-range write-backs 45-49 ms, with write-backs by changed words 52-62 ms. The culling passes' write-backs into system memory cost more than the
// faster reads save; this GPU reads the placed pages fast enough. mkw-recomp measured the opposite on a GTX 1050 Ti and an RTX 3090 Ti (110 ms of
// GPU a frame reading over PCIe), so it stays for such cards. A mirror that would not fit
// 3/4 of the device-local budget is refused (the pool stays read over PCIe). `swrctl set placed_mirror 0|1` switches it at the next frame (vkm_frame_tick):
// the mirrors stay, unused while off, and are copied whole again at their next use once it is back on
static _Atomic uint64_t s_pm_n, s_pm_b, s_pm_refused, s_pm_up, s_pm_stale;
static int g_pm = -1;   // the switch as the recording thread applies it
static int pm_default(void) { return 2; }   // 2 since 2026-11-24 (Ocarina, DKB and Star Fox all ran with it; with pm_flags 36 and pm_lazy 1)
static int pm_on(void) {
    if (g_pm < 0) {
        int v = vkc_int("placed_mirror", pm_default()); g_pm = (v == 1 || v == 2) && g_vk.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? v : 0;
        if (s_placed_n || g_pm) VKLOG("placed memory pools: %s (NXRT_VK_PLACED_MIRROR)", g_pm == 2 ? "VRAM mirrors for the pools the GPU only reads" : g_pm ? "VRAM mirrors for their buffer uses" : "read in system memory");
    }
    return g_pm;
}
// placed_mirror 2 (selective): a pool keeps its mirror only while the GPU has never written it. The culling compute shaders read big tables the CPU
// fills (c109d8aa: 9.6 ms a frame over PCIe, 0.06 ms from VRAM) and write small results; mirroring every pool wrote ~130 MB a frame back to guest memory
// (frame 37 -> 121 ms). Once a GPU write into a pool has been written back (pm_merge / placed_wrote), it is read and written in system memory from then on
// Test filters (live, swrctl set; applied at the next frame): pm_flags = only pools with these NVN flags (low byte, e.g. 34 = 0x22), pm_min_kb / pm_max_kb = size range
static int g_pm_flags, g_pm_min_kb, g_pm_max_kb, g_pm_i0, g_pm_i1;   // pm_i0 / pm_i1: only mirrors number i0..i1 (1-based, in the order they were made; test bisection)
#define PM_SEL(p) ((!g_pm_i1 || ((p)->m_idx >= g_pm_i0 && (p)->m_idx <= g_pm_i1)) && (!g_pm_flags || ((p)->nvn_flags & 0xff) == (uint32_t)g_pm_flags) && (!g_pm_min_kb || (p)->size >= (uint64_t)g_pm_min_kb << 10) && (!g_pm_max_kb || (p)->size <= (uint64_t)g_pm_max_kb << 10))
#define PM_LIVE(p) ((p)->placed == 1 && (p)->mstate > 0 && g_pm >= 1 && !(p)->m_written && PM_SEL(p))
static _Atomic uint64_t s_pm_left;
// NXRT_VK_PM_LAZY (default 1; swrctl set pm_lazy): a GPU-written pool keeps its mirror (placed_wrote_lazy) instead of going back to system memory
static int pm_lazy(void) { return vkc_int("pm_lazy", 1); }   // default 1 since 2026-11-24
// pm_lazy_min_kb (default 1024 since 2026-11-24): only pools of at least this size keep their mirror after a GPU write; smaller ones go back to system memory as
// without pm_lazy. Splatoon Raiders' character creator showed a newly picked colour only after a delay with every pool lazy (instant once seen, and instant with
// pm_lazy 0); Ocarina of Time already ran with 1024, its culling tables are 1-7 MB. 0 = every pool
// Splatoon Raiders sets 64 in its profile (NXRT_VK_PM_LAZY_MIN_KB 64, 2026-11-25): its title/attract depth-tile shader (fs dcc434aab619f700) does an atomic max per
// pixel into a 64 KB GPU-written pool; back in system memory every atomic crossed PCIe (3.5 ms of a 16 ms frame; with 64: GPU 16.1 -> 10.6 ms; creator colours
// stayed instant, checked). Not the default: Mario Kart World's title ran ~5% fewer frames with 64 (GPU 4.2 -> 4.5-4.9 ms, more mirror write-backs)
static int pm_lazy_pool(const pool_t_ *p) { int k = vkc_int("pm_lazy_min_kb", 1024); return pm_lazy() && p && p->size >= ((uint64_t)(k > 0 ? k : 0) << 10); }
static void pm_mark_written(uint64_t addr, uint64_t len) {   // after the write's write-back was recorded
    if (g_pm != 2) return;
    swr_lock_take(&g_lk); pool_t_ *p = pool_find((uintptr_t)addr, len ? len : 1); int now = p && p->placed == 1 && p->mstate > 0 && !p->m_written && !pm_lazy_pool(p); if (now) p->m_written = 1; swr_lock_drop(&g_lk);
    if (now) { atomic_fetch_add(&g_pool_gen, 1); atomic_fetch_add(&g_bind_gen, 1); uint64_t n = atomic_fetch_add(&s_pm_left, 1) + 1;
               if (n <= 4 || n % 100 == 0) VKLOG("placed VRAM mirrors: pool at %#llx written by the GPU, read in system memory from now on (%llu such pools)", (unsigned long long)addr, (unsigned long long)n); }
}
static void pm_barrier_in(VkCommandBuffer cb) {   // earlier work's writes into the placed buffer or the mirror, before a copy reads or writes them
    // once per upload command buffer (pm_bar_each=1: before every pm_sync / pm_fill, as before): the copies only read placed buffers and write mirrors, and
    // nothing in the upload command buffer writes either, so one barrier at its first copy orders all earlier submissions' writes. ~500 barriers a frame
    // (one per synced use) left the GPU idle ~5 ms a frame before the submissions' work in Hyrule Field
    { uint64_t rv = vks_recording_value(); static VkCommandBuffer last; static uint64_t last_rv;
      if (!vkc_int("pm_bar_each", 0) && cb == last && rv == last_rv && cb == vks_upload_cb()) return;
      if (cb == vks_upload_cb()) { last = cb; last_rv = rv; } }
    vk_mem_barrier(cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT);
}
// 1: p has a live mirror (made now when it can be). The caller holds no lock; the recording thread only
static int pm_make(pool_t_ *p) {
    if (p->mstate) return p->mstate > 0;
    VkCommandBuffer up = vks_upload_cb();
    if (!up) return 0;   // outside a submission: the placed buffer this time
    uint64_t budget = 0, usage = 0; const char *why = NULL;
    if (vk_budget(&budget, &usage) && usage + p->size > budget / 4 * 3) why = "over 3/4 of the device memory budget";
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, p->size, g_usage, VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
    if (!why && vkCreateBuffer(g_vk.dev, &bci, NULL, &p->mbuf) != VK_SUCCESS) { p->mbuf = VK_NULL_HANDLE; why = "no buffer"; }
    if (!why) {
        VkMemoryRequirements mr; vkGetBufferMemoryRequirements(g_vk.dev, p->mbuf, &mr);
        if (vk_alloc_mem(&mr, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, &p->mmem)) why = "no device memory";
        else if (p->mmem.sys) { vk_free_mem(&p->mmem); why = "device memory full"; }
        else vkBindBufferMemory(g_vk.dev, p->mbuf, p->mmem.mem, p->mmem.off);
    }
    if (why) {
        if (p->mbuf) { vkDestroyBuffer(g_vk.dev, p->mbuf, NULL); p->mbuf = VK_NULL_HANDLE; }
        p->mstate = -1;
        uint64_t k = atomic_fetch_add(&s_pm_refused, 1) + 1;
        if (k <= 8 || !(k & (k - 1))) VKLOG("placed memory pool %p+%#llx: no VRAM mirror (%s), read in system memory (%llu refused so far)", p->key, (unsigned long long)p->size, why, (unsigned long long)k);
        return 0;
    }
    vk_name((uint64_t)p->mbuf, VK_OBJECT_TYPE_BUFFER, "nvn memory pool (placed, VRAM mirror)");
    p->mstate = 1; p->m_full = 1;
    atomic_fetch_add(&g_pool_gen, 1); atomic_fetch_add(&g_bind_gen, 1);   // remembered buffers and the pool table now name the mirror
    uint64_t n = atomic_fetch_add(&s_pm_n, 1) + 1, b = atomic_fetch_add(&s_pm_b, p->size) + p->size;
    p->m_idx = (int)n;
    if (n <= 16 || !(n & (n - 1)) || g_pm_i1) VKLOG("placed memory pool %p+%#llx: VRAM mirror (%llu mirrors, %llu MB so far)", p->key, (unsigned long long)p->size, (unsigned long long)n, (unsigned long long)(b >> 20));
    return 1;
}
// The whole pool into its mirror (made, or the mirror back on), in the upload command buffer
static void pm_fill(pool_t_ *p, VkCommandBuffer up) {
    if (!p->span) p->span = nvn_dirty_span(p->lo, p->hi - p->lo);
    uint64_t stamp = nvn_dirty_now();   // stamp, protect, then the copy reads guest memory (at GPU time, later still): a write after the protection faults and is copied again
    if (p->span) nvn_dirty_protect_span(p->span, p->base, (size_t)p->size);
    for (uint64_t k = 0; k < p->npages; k++) { p->up[k] = stamp; p->hot_at[k] = 0; if (p->hot[k]) { p->hot[k] = 0; p->streak[k] = 0; } }
    p->hot_n = 0;
    pm_barrier_in(up);
    VkBufferCopy c = {0, 0, p->size}; vkCmdCopyBuffer(up, p->buf[0], p->mbuf, 1, &c);
    atomic_fetch_add(&s_pm_up, p->size);
    p->m_full = 0;
    atomic_fetch_add(&g_bind_gen, 1);   // the pool table names the mirror from now on (written again before the next draw that reads through it)
}
// pool_sync for a mirrored placed pool: the pages among [p0, p1) behind guest memory, copied from the placed buffer into the mirror by the GPU
static uint64_t pm_sync(pool_t_ *p, uint64_t p0, uint64_t p1, VkCommandBuffer cb, uint64_t budget, uint64_t *stop_at) {
    if (p1 > p->npages) p1 = p->npages;
    VkBufferCopy r[256]; int nr = 0, barred = 0;
    uint64_t queued = 0, pg = p0, t0 = now_ns();
    while (pg < p1 && queued < budget) {
        if (!(pg & 63) && pg + 64 <= p1 && group_clean(p, pg)) { pg += 64; continue; }
        if (!page_needs(p, pg)) {
            if (atomic_load(&p->gpu_pending[pg]) && !p->hot[pg] && p->up[pg] && nvn_dirty_since_span(p->span, p->base + pg * PAGE, PAGE, p->up[pg])) atomic_fetch_add(&s_pm_stale, 1);
            pg++; continue;
        }
        uint64_t run0 = pg;
        while (pg < p1 && pg - run0 < RUN_MAX && page_needs(p, pg)) { if (p->up[pg] && !p->hot[pg]) page_rewritten(p, pg); pg++; }
        uint64_t stamp = nvn_dirty_now();
        for (uint64_t q0 = run0; q0 < pg; ) {   // protect the pages that are not hot
            if (p->hot[q0]) { q0++; continue; }
            uint64_t q1 = q0; while (q1 < pg && !p->hot[q1]) q1++;
            nvn_dirty_protect_span(p->span, p->base + q0 * PAGE, (size_t)((q1 - q0) * PAGE));
            q0 = q1;
        }
        { uint32_t ep = atomic_load(&g_sub_epoch); for (uint64_t k = run0; k < pg; k++) { p->up[k] = stamp; p->hot_at[k] = ep; } }
        uint64_t off = run0 * PAGE, n = (pg - run0) * PAGE;
        if (!barred) { pm_barrier_in(cb); barred = 1; }
        if (nr && r[nr - 1].srcOffset + r[nr - 1].size == off) r[nr - 1].size += n;
        else { if (nr == 256) { vkCmdCopyBuffer(cb, p->buf[0], p->mbuf, (uint32_t)nr, r); nr = 0; } r[nr++] = (VkBufferCopy){off, off, n}; }
        queued += n; p->m_up += n;
        atomic_fetch_add(&s_up_pages, pg - run0); atomic_fetch_add(&s_up_runs, 1);
    }
    if (nr) vkCmdCopyBuffer(cb, p->buf[0], p->mbuf, (uint32_t)nr, r);
    if (stop_at) *stop_at = pg;
    atomic_fetch_add(&s_pm_up, queued); atomic_fetch_add(&s_up_ns, now_ns() - t0);
    return queued;
}

// Copies the pages among [p0, p1) of pool p whose device copy is behind into cb, until budget bytes; *stop_at (optional) is where it stopped.
// Order per run (nxnative's): take the stamp, write-protect, then read guest memory: a write after the protection faults and is seen at the next check
static uint64_t pool_sync(pool_t_ *p, uint64_t p0, uint64_t p1, VkCommandBuffer cb, uint64_t budget, uint64_t *stop_at) {
    if (p->placed) {   // guest memory is the buffer: nothing to copy up, but into its VRAM mirror when it has one
        if (PM_LIVE(p) && p->span && !p->m_full) return pm_sync(p, p0, p1, cb, budget, stop_at);
        if (stop_at) *stop_at = p->npages; return 0; }
    if (!p->span) p->span = nvn_dirty_span(p->lo, p->hi - p->lo);
    if (p1 > p->npages) p1 = p->npages;
    copy_batch b; b.n = 0; b.src = b.dst = VK_NULL_HANDLE;
    uint64_t queued = 0, t0 = now_ns(), pg = p0;
    while (pg < p1 && queued < budget) {
        if (!(pg & 63) && pg + 64 <= p1 && group_clean(p, pg)) { pg += 64; continue; }
        if (!page_needs(p, pg)) {
            if (atomic_load(&p->gpu_pending[pg]) && (p->hot[pg] ? p->hot_at[pg] != atomic_load(&g_sub_epoch) : p->span && p->up[pg] && nvn_dirty_since_span(p->span, p->base + pg * PAGE, PAGE, p->up[pg]))) {
                atomic_fetch_add(&s_wb_stale, 1);
                if (p->shadow && p->shadow[pg] && vkc_int("pending_merge", 1)) {   // the words the CPU changed go to the device, the GPU's stay (Eden's OnCachedWrite, by comparison instead of a trap)
                    uint64_t stamp = nvn_dirty_now();
                    if (!p->hot[pg] && p->span) nvn_dirty_protect_span(p->span, p->base + pg * PAGE, PAGE);
                    uint32_t now[PAGE / 4], *s = p->shadow[pg]; guest_copy(now, nxrt_g2h(p->base + pg * PAGE), PAGE);
                    for (uint32_t i = 0; i < PAGE / 4; ) {
                        if (now[i] == s[i]) { i++; continue; }
                        uint32_t e = i; while (e < PAGE / 4 && now[e] != s[e]) e++;
                        VkBuffer sb; VkDeviceSize so; uint8_t *dst = vkm_staging((uint64_t)(e - i) * 4, 16, &sb, &so);
                        if (!dst) break;
                        memcpy(dst, now + i, (size_t)(e - i) * 4); memcpy(s + i, now + i, (size_t)(e - i) * 4);
                        batch_put(&b, p, cb, sb, so, pg * PAGE + 4ull * i, (uint64_t)(e - i) * 4);
                        atomic_fetch_add(&s_wb_merged, e - i); i = e;
                    }
                    p->up[pg] = stamp; p->hot_at[pg] = atomic_load(&g_sub_epoch);
                }
            }
            pg++; continue; }
        uint64_t run0 = pg;
        while (pg < p1 && pg - run0 < RUN_MAX && page_needs(p, pg)) { if (p->up[pg] && !p->hot[pg]) page_rewritten(p, pg); pg++; }
        // Pages the game never touched are not committed (the heap commits lazily): nothing to read or protect there. A use reads them as zeros and
        // keeps asking (they stay "never copied"); the background sync steps over the whole uncommitted region. VirtualQuery walks the address space's
        // regions, which the tracker's protections split finely: in gameplay it was 70 % of the render thread's time. Pages seen committed are remembered
        // (a pool's memory stays committed while the pool exists) and only a run that starts on a page not known yet is asked about
        uint64_t known = run0; while (known < pg && p->committed[known]) known++;
        swr_mem_info mi;
        if (known > run0) pg = known;   // the known part now, the rest in the next run
        else if (swr_mem_query(nxrt_g2h(p->base + run0 * PAGE), &mi)) {
            uint64_t rend = (mi.end - p->base) / PAGE;
            int readable = mi.state == SWR_MEM_COMMITTED && mi.prot != SWR_PROT_NONE;
            if (rend < pg) pg = rend > run0 ? rend : run0 + 1;
            if (!readable) {
                if (budget == UINT64_MAX) { if (pool_bind(p, run0 * PAGE, (pg - run0) * PAGE)) break; batch_flush(&b, cb); pool_fill_zero(p, cb, run0 * PAGE, (pg - run0) * PAGE); }
                else if (rend > pg) pg = rend < p1 ? rend : p1;
                atomic_fetch_add(&s_uncommitted, pg - run0);
                continue;
            }
            memset(p->committed + run0, 1, (size_t)(pg - run0));
        }
        uint64_t off = run0 * PAGE, n = (pg - run0) * PAGE;
        if (pool_bind(p, off, n)) break;
        p->up_b += n; for (uint64_t k = run0; k < pg; k++) { if (!p->up[k]) p->up_never += PAGE; else if (p->hot[k]) p->up_hot += PAGE; }
        uint64_t stamp = nvn_dirty_now();
        for (uint64_t q0 = run0; q0 < pg; ) {   // protect the pages that are not hot
            if (p->hot[q0]) { q0++; continue; }
            uint64_t q1 = q0; while (q1 < pg && !p->hot[q1]) q1++;
            if (p->span) nvn_dirty_protect_span(p->span, p->base + q0 * PAGE, (size_t)((q1 - q0) * PAGE));
            q0 = q1;
        }
        VkBuffer sb; VkDeviceSize so;
        uint8_t *dst = vkm_staging(n, 16, &sb, &so);
        if (!dst) { pg = run0; break; }
        guest_copy(dst, nxrt_g2h(p->base + off), (size_t)n);
        { uint32_t ep = atomic_load(&g_sub_epoch); for (uint64_t k = run0; k < pg; k++) { p->up[k] = stamp; p->hot_at[k] = ep; } }
        batch_put(&b, p, cb, sb, so, off, n);
        queued += n;
        atomic_fetch_add(&s_up_pages, pg - run0); atomic_fetch_add(&s_up_runs, 1);
    }
    batch_flush(&b, cb);
    if (stop_at) *stop_at = pg;
    atomic_fetch_add(&s_up_bytes, queued); atomic_fetch_add(&s_up_ns, now_ns() - t0);
    return queued;
}

// A range synced in this submission, with no page written since, needs no second look: the same few buffers are bound by thousands of draws (5,000 descriptor sets a frame), and looking took 11 ms a frame
// Only the recording thread gets this far (vks_upload_cb is NULL elsewhere), so the table is that thread's alone. A hit also gives the buffer and offset, so a range
// used again (thousands of descriptor sets bind the same few) skips the pool lookup and its lock: gamectl set use_fast 0 (NXRT_VK_USE_FAST=0) looks them up every time
static struct { uint64_t addr, len, gen; uint32_t ep, pgen, host; VkBuffer buf; VkDeviceSize off; pool_t_ *pool; int sys; } g_seen[8192];   // sys: a placed pool read in system memory (nothing to sync: buf/off hold while pgen does)   // pool: whose pages to look at when guest memory has changed since
static uint32_t g_seen_host = 1;   // moves when the replay writes guest memory itself (vkm_host_wrote)
void vkm_host_wrote(void) { g_seen_host++; }
static int g_use_fast = -1;
static uint64_t s_use_hit, s_use_calls, s_use_synced;   // the recording thread's vkm_use calls, fast-path hits, and those that ran pool_sync
void vkm_use_counts(uint64_t *calls, uint64_t *hits, uint64_t *synced) { *calls = s_use_calls; *hits = s_use_hit; *synced = s_use_synced; }
uint32_t vkm_pool_gen(void) { return atomic_load(&g_pool_gen); }
uint64_t vkm_up_ns(void) { return atomic_load(&s_up_ns); }
static uint64_t s_use_path_cyc[5], s_use_path_n[5]; static int t_use_path;   // phases: 0 fast hit, 1 placed system memory, 2 placed mirror synced, 3 other pool synced, 4 not found
static uint64_t s_use_cyc; static int g_use_ph = -1;   // NXRT_VK_PHASES: cycles inside vkm_use (the replay thread's only)
uint64_t vkm_use_cycles(void) { return s_use_cyc; }
static void gpu_pending_drain(void);
static int vkm_use_(uint64_t addr, uint64_t len, VkBuffer *buf, VkDeviceSize *off);
int vkm_use(uint64_t addr, uint64_t len, VkBuffer *buf, VkDeviceSize *off) {
    if (g_use_ph < 0) g_use_ph = vkc_int("phases", 0);
    if (!g_use_ph) return vkm_use_(addr, len, buf, off);
    uint64_t t0 = __builtin_ia32_rdtsc(); t_use_path = 0; int r = vkm_use_(addr, len, buf, off);
    if (vks_owner() >= 0) { uint64_t d = __builtin_ia32_rdtsc() - t0; s_use_cyc += d; s_use_path_cyc[t_use_path] += d; s_use_path_n[t_use_path]++; } return r;
}
void vkm_use_paths(uint64_t cyc[5], uint64_t n[5]) { for (int i = 0; i < 5; i++) { cyc[i] = s_use_path_cyc[i]; n[i] = s_use_path_n[i]; } }
static int vkm_use_(uint64_t addr, uint64_t len, VkBuffer *buf, VkDeviceSize *off) {
    if (g_use_fast < 0) g_use_fast = vkc_int("use_fast", 3);
    s_use_calls++;
    unsigned h = (unsigned)(((addr >> 4) * 0x9E3779B1u ^ len * 0x85EBCA6Bu) >> 7) & 8191;
    // A placed pool read in system memory has nothing to copy: its buffer and offset hold until the pools change (g_pool_gen also moves when a pool's VRAM mirror
    // comes or goes). Hyrule Field: 27,700 such uses a frame at ~110 ns each for the lock and the pool search, 3.1 ms of the translation thread's frame (NXRT_VK_PLACED_SEEN=0: off)
    { static int on = -1; if (on < 0) on = vkc_int("placed_seen", 1);
      if (on && g_seen_on && g_seen[h].sys && g_seen[h].addr == addr && g_seen[h].len == len && g_seen[h].pgen == atomic_load(&g_pool_gen)) {
          s_use_hit++; t_use_path = 0; if (buf) *buf = g_seen[h].buf; if (off) *off = g_seen[h].off; return 1; } }
    if (g_use_fast && g_seen_on && g_seen[h].addr == addr && g_seen[h].len == len && g_seen[h].pgen == atomic_load(&g_pool_gen) && g_seen[h].buf) {
        uint64_t now = nvn_dirty_now(); uint32_t ep = atomic_load(&g_sub_epoch);
        // the same range synced before: still current if nothing was written anywhere since (in this submission), or if none of its own pages needs a copy: page_needs
        // looks at each page's own stamp, and a hot page needs one copy per submission. Game threads write all the time, and there are 6 submissions a frame: the
        // whole-memory test alone missed most uses. NXRT_VK_USE_FAST=2: only within a submission (as at first)
        // A range used once in a submission stays as it was copied for the rest of that submission (use_fast 3, the default): the game may not write memory a submitted
        // command buffer still reads, and what its threads write meanwhile is the next submission's (the console's GPU reads it whenever it gets there). Looking again
        // at every use meant each page's stamp and pending count for 16,000 uses a frame in a Mario Kart World race, most of them cache misses: 0.8 ms of the 12.7 ms
        // the translation thread takes per frame. gamectl set use_fast 1: every use looks at its pages again, as before
        int ok = g_seen[h].ep == ep && (g_use_fast >= 3 ? g_seen[h].host == g_seen_host : g_seen[h].gen == now);
        if (!ok && g_seen[h].ep != ep && g_use_fast == 2) g_seen[h].pool = NULL;
        if (!ok && g_seen[h].pool) {   // what pool_sync would look at: each page against the stamp of its own copy (pgen above: the pool is still there)
            pool_t_ *p = g_seen[h].pool; uint64_t p0 = (addr - p->base) / PAGE, p1 = (addr + (len ? len : 1) - p->base + PAGE - 1) / PAGE;
            ok = p1 <= p->npages; for (uint64_t pg = p0; pg < p1 && ok; pg++) ok = !page_needs(p, pg);
        }
        if (ok && vks_upload_cb()) {
            s_use_hit++; t_use_path = 0;
            g_seen[h].gen = now; g_seen[h].ep = ep; g_seen[h].host = g_seen_host;
            if (buf) *buf = g_seen[h].buf;
            if (off) *off = g_seen[h].off;
            return 1;
        }
    }
    VkBuffer b_; VkDeviceSize o_; if (!buf) buf = &b_; if (!off) off = &o_;
    uint32_t pgen = atomic_load(&g_pool_gen);
    swr_lock_take_shared(&g_lk);
    pool_t_ *p = pool_find((uintptr_t)addr, len ? len : 1);
    int ok = p && pool_window(p, addr, len, buf, off), placed = ok && p->placed;
    swr_lock_drop_shared(&g_lk);
    if (!ok) { t_use_path = 4; return 0; }
    t_use_path = placed ? 1 : 3;
    if (placed) {   // guest memory is the buffer; on a discrete GPU the use reads its VRAM mirror, brought up to date below like any pool's buffer
        // only a live mirror (selected, never written by the GPU under placed_mirror 2): any other is not kept up to date, the placed buffer is the pool
        // (binding every made mirror here was what broke placed_mirror 2 and the pm_* filters: white / black screens from stale mirrors)
        if (!pm_on() || p->m_written || !pm_make(p) || !PM_LIVE(p)) {
            if (g_seen_on && pgen == atomic_load(&g_pool_gen)) { g_seen[h].addr = addr; g_seen[h].len = len; g_seen[h].pgen = pgen; g_seen[h].buf = *buf; g_seen[h].off = *off; g_seen[h].pool = p; g_seen[h].sys = 1; }
            return 1; }
        if (p->m_full) { VkCommandBuffer up = vks_upload_cb(); if (!up) return 1; pm_fill(p, up); }
        *buf = p->mbuf; t_use_path = 2;
    }
    VkCommandBuffer cb = vks_upload_cb();
    if (!cb) return 1;
    uint32_t ep = atomic_load(&g_sub_epoch); uint64_t gen = nvn_dirty_now();
    if (g_seen_on && g_seen[h].addr == addr && g_seen[h].len == len && g_seen[h].ep == ep && g_seen[h].gen == gen && g_seen[h].host == g_seen_host) { g_seen[h].pgen = pgen; g_seen[h].buf = *buf; g_seen[h].off = *off; g_seen[h].pool = p; g_seen[h].sys = 0; return 1; }
    gpu_pending_drain();
    atomic_fetch_add(&s_sync, 1); s_use_synced++;
    pool_sync(p, (addr - p->base) / PAGE, (addr + (len ? len : 1) - p->base + PAGE - 1) / PAGE, cb, UINT64_MAX, NULL);
    g_seen[h].addr = addr; g_seen[h].len = len; g_seen[h].ep = ep; g_seen[h].gen = nvn_dirty_now(); g_seen[h].pgen = pgen; g_seen[h].buf = *buf; g_seen[h].off = *off; g_seen[h].host = g_seen_host;
    g_seen[h].pool = p; g_seen[h].sys = 0;
    return 1;
}

// Every pool's pages behind guest memory, round robin from where the last call stopped, within the frame's upload budget and a scan limit
static uint64_t g_scan_pages = 262144;   // NXRT_VK_SCAN_PAGES: pages looked at per call (1 GB)
static int g_rr;
// pm_commit_sync (test): every live mirror, whole, at every submission (vkm_sync_all runs once a frame within a budget; a pointer-read page the game
// writes between two submissions of a frame otherwise reaches the mirror a frame late)
uint64_t vkm_pm_sync_commit(void) {
    if (g_pm <= 0 || !vkc_int("pm_commit_sync", 0)) return 0;
    VkCommandBuffer cb = vks_upload_cb();
    if (!cb) return 0;
    uint64_t total = 0;
    swr_lock_take_shared(&g_lk);
    for (int i = 0; i < g_npool; i++) { pool_t_ *p = g_pool[i]; if (PM_LIVE(p) && p->span && !p->m_full) total += pm_sync(p, 0, p->npages, cb, UINT64_MAX, NULL); }
    swr_lock_drop_shared(&g_lk);
    return total;
}
uint64_t vkm_sync_all(void) {
    VkCommandBuffer cb = vks_upload_cb();
    if (!cb) return 0;
    uint64_t total = 0, scanned = 0;
    // In chunks of NXRT_VK_SYNC_CHUNK pages (default 16384 = 64 MB; 0: the whole scan under one hold, as before), g_lk let go between them
    // (c3, 2026-12-05): a game thread making or freeing a pool (exclusive g_lk) waited for the whole scan, up to 246 ms in Ocarina's Kokiri replay
    // behind holds of up to 661 ms. Between chunks the pool list may change (g_pool_gen moves): the scan then ends here and goes on from the
    // pool's cursor next time; the pages looked at are the same
    static int64_t chunk = -1; if (chunk < 0) chunk = vkc_int("sync_chunk", 16384);
    swr_lock_take_shared(&g_lk);
    for (int k = 0; k < g_npool && vkm_budget_left() && scanned < g_scan_pages; k++) {
        int i = (g_rr + k) % g_npool;
        pool_t_ *p = g_pool[i];
        if (atomic_load_explicit(&p->dormant, memory_order_relaxed)) continue;   // a28: no GPU address in it was ever handed out, nothing of it is on the device
        uint64_t from = p->cursor < p->npages ? p->cursor : 0, to = from + (g_scan_pages - scanned), stop = from;
        if (chunk > 0) {
            int lost = 0;
            for (uint64_t a = from; ; ) {
                uint64_t b = a + (uint64_t)chunk < to ? a + (uint64_t)chunk : to, st = a;
                uint64_t n = pool_sync(p, a, b, cb, vkm_budget_left(), &st);
                vkm_budget_take(n); total += n; scanned += st - a; stop = st;
                if (st < b || st >= p->npages || b >= to || !vkm_budget_left()) break;   // budget spent, pool or scan done
                p->cursor = st; a = st;
                uint32_t gen = atomic_load(&g_pool_gen);
                swr_lock_drop_shared(&g_lk); swr_lock_take_shared(&g_lk);
                if (atomic_load(&g_pool_gen) != gen) { lost = 1; break; }
            }
            if (lost) { g_rr = i; break; }   // p may be gone: its cursor is saved, the scan goes on from there next time
        } else {
            uint64_t n = pool_sync(p, from, to, cb, vkm_budget_left(), &stop);
            vkm_budget_take(n); total += n; scanned += stop - from;
        }
        p->cursor = stop >= p->npages ? 0 : stop;
        if (p->cursor) { g_rr = i; break; }   // continue in this pool next time
        g_rr = (i + 1) % g_npool;
    }
    swr_lock_drop_shared(&g_lk);
    atomic_fetch_add(&s_sync, 1);
    return total;
}

// GPU writes in flight over [a, a+len): +1 when recorded, -1 when their bytes have reached guest memory. The pages are copied again from guest memory after
// that (the write back stamps them), which also brings in anything the CPU wrote beside the GPU's bytes
static uint64_t s_gp_calls, s_gp_pages, s_gp_first, s_gp_cyc;   // statistics (the translation thread's, unlocked)
typedef struct { pool_t_ *p; const uint64_t *pg; } shadow_ctx;
static void shadow_copy(void *c_, uint64_t lo, uint64_t hi) { shadow_ctx *c = c_; for (uint64_t k = lo; k < hi; k++) guest_copy(c->p->shadow[c->pg[k]], (const void *)(c->p->base + c->pg[k] * PAGE), PAGE); }
static void gpu_pending_(uint64_t a, uint64_t len, int d) {
    swr_lock_take_shared(&g_lk);
    pool_t_ *p = pool_find((uintptr_t)a, len);
    if (p) {
        uint64_t p0 = (a - p->base) / PAGE, p1 = (a + len - 1 - p->base) / PAGE + 1; if (p1 > p->npages) p1 = p->npages;
        s_gp_pages += p1 > p0 ? p1 - p0 : 0;
        if (d > 0 && !p->placed) {   // a page's first write in flight: the use that came before it has just made the device current, and guest memory as it is now is what the device has
            static uint64_t list[2048];   // the translation thread's alone (with synchronous replay, whoever holds the graphics lock)
            if (!p->shadow) p->shadow = calloc(p->npages, sizeof *p->shadow);
            for (uint64_t pg = p0; pg < p1 && p->shadow; ) {
                uint64_t n = 0;
                for (; pg < p1 && n < 2048; pg++) if (!atomic_load(&p->gpu_pending[pg])) { if (!p->shadow[pg]) p->shadow[pg] = malloc(PAGE); if (p->shadow[pg]) list[n++] = pg; }
                s_gp_first += n;
                if (n) { shadow_ctx c = {p, list}; par_for(n, shadow_copy, &c); }
            }
        }
        for (uint64_t pg = p0; pg < p1; pg++) atomic_fetch_add(&p->gpu_pending[pg], (uint8_t)d);
    }
    swr_lock_drop_shared(&g_lk);
}
static void gpu_pending(uint64_t a, uint64_t len, int d) { uint64_t t0 = __builtin_ia32_rdtsc(); gpu_pending_(a, len, d); s_gp_cyc += __builtin_ia32_rdtsc() - t0; s_gp_calls++; }

// A write-back that has landed takes its pages' counts down again. That happens on the thread that completes submissions, while the translation thread counts up and
// reads the same bytes at every use: the cache lines went back and forth between the two cores, and the one "lock add" in gpu_pending was 4.6 % of the translation
// thread in a Mario Kart World race (3,600 pages a frame, 230 ns each). So the completion thread only queues the range, and the translation thread takes the counts
// down itself, before it counts up or looks (gpu_pending_drain). A count stays up a moment longer: the device copy counts as the newer one until then, as it did.
// NXRT_VK_PENDING_DIRECT=1: as before
static struct { uint64_t a, len; } g_pdq[8192]; static _Atomic unsigned g_pdq_n; static swr_lock g_pdq_lk = SWR_LOCK_INIT;
static void gpu_pending_done(uint64_t a, uint64_t len) {
    static int direct = -1; if (direct < 0) direct = vkc_int("pending_direct", 0);
    if (!direct) {
        swr_lock_take(&g_pdq_lk);
        unsigned n = atomic_load_explicit(&g_pdq_n, memory_order_relaxed);
        if (n < 8192) { g_pdq[n].a = a; g_pdq[n].len = len; atomic_store(&g_pdq_n, n + 1); swr_lock_drop(&g_pdq_lk); return; }
        swr_lock_drop(&g_pdq_lk);   // full (the translation thread is far behind): directly
    }
    gpu_pending(a, len, -1);
}
static void gpu_pending_drain(void) {
    if (!atomic_load_explicit(&g_pdq_n, memory_order_relaxed)) return;
    static struct { uint64_t a, len; } loc[8192];   // the translation thread's alone (with synchronous replay, whoever holds the graphics lock)
    swr_lock_take(&g_pdq_lk);
    unsigned n = atomic_load_explicit(&g_pdq_n, memory_order_relaxed); memcpy(loc, g_pdq, n * sizeof *loc); atomic_store(&g_pdq_n, 0);
    swr_lock_drop(&g_pdq_lk);
    for (unsigned i = 0; i < n; i++) gpu_pending(loc[i].a, loc[i].len, -1);
}
// Whether GPU writes recorded into [addr, addr+len) have not reached guest memory yet (the translation thread's view: landed ones are taken down first).
// For data the replay reads on the CPU that the game's GPU work writes (vk_replay.c bind_handles_fresh: deferred texture handles)
int vkm_gpu_pending(uint64_t addr, uint64_t len) {
    gpu_pending_drain();
    int r = 0;
    swr_lock_take_shared(&g_lk);
    pool_t_ *p = pool_find((uintptr_t)addr, len ? len : 1);
    if (p && p->gpu_pending) { uint64_t p0 = (addr - p->base) / PAGE, p1 = (addr + (len ? len : 1) - p->base + PAGE - 1) / PAGE; if (p1 > p->npages) p1 = p->npages;
        for (uint64_t pg = p0; pg < p1 && !r; pg++) r = atomic_load(&p->gpu_pending[pg]) != 0; }
    swr_lock_drop_shared(&g_lk);
    return r;
}

// ---------- GPU writes back to guest memory ----------
typedef struct { uint64_t addr, len; VkBuffer buf; vk_alloc mem; const uint8_t *cpu; uint32_t fill; int kind; uint64_t base_at, after_at, ring_end; } wb_t;   // kind 0 readback, 1 known bytes, 2 fill, 3 the words a dispatch changed
// A dispatch's written range, before and after, in a ring of cached memory (kind 3). A storage buffer is written in part: the shader's bytes are the words that differ, and only they reach guest
// memory, so what the CPU wrote in the same range while the GPU worked stays (nxnative's unified memory has no such copy; Eden's buffer cache keeps the same two apart by the byte)
enum { WR_SIZE = 256u << 20 };
static VkBuffer g_wr; static vk_alloc g_wr_mem; static uint64_t g_wr_head; static _Atomic uint64_t g_wr_tail; static int g_wr_state;
static int wr_init(void) {
    if (g_wr_state) return g_wr_state > 0;
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, WR_SIZE, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
    g_wr_state = -1;
    if (vkCreateBuffer(g_vk.dev, &bci, NULL, &g_wr)) return 0;
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(g_vk.dev, g_wr, &mr);
    if (vk_alloc_mem(&mr, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 0, &g_wr_mem) &&
        vk_alloc_mem(&mr, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0, &g_wr_mem)) return 0;
    vkBindBufferMemory(g_vk.dev, g_wr, g_wr_mem.mem, g_wr_mem.off);
    g_wr_state = 1; return 1;
}
// Room for n bytes: *at its offset in the ring. Monotonic head and tail; a piece does not wrap
static int wr_take(uint64_t n, uint64_t *at) {
    if (!wr_init() || n > WR_SIZE / 4) return 0;
    uint64_t h = g_wr_head, o = h % WR_SIZE;
    if (o + n > WR_SIZE) h += WR_SIZE - o, o = 0;
    if (h + n - atomic_load(&g_wr_tail) > WR_SIZE) return 0;
    g_wr_head = h + n; *at = o; return 1;
}
static uint64_t g_wr_end(void) { return g_wr_head; }
static void wr_shadow(uint32_t **shadow, uint64_t off, const uint32_t *a, const uint32_t *b, uint64_t n, int skip) {
    if (!skip) {
        for (uint64_t i = 0; i < n; i++) { uint64_t at = off + 4*i; uint32_t *s = shadow[at/PAGE];
            if (s) { if (a[i] != b[i]) s[(at%PAGE)/4] = a[i]; } else i += (PAGE-at%PAGE)/4-1; }
        return;
    }
    // MKW writes back about 16 MB a frame but changes only ~170 KB. The old
    // shadow pass visited every word again, even pages the comparison just skipped.
    for (uint64_t i = 0; i < n; ) {
        uint64_t at = off + 4*i, count = (PAGE-at%PAGE)/4; if (count > n-i) count = n-i;
        uint32_t *s = shadow[at/PAGE];
        if (s && memcmp(a+i, b+i, (size_t)count*4)) {
            s += (at%PAGE)/4;
            for (uint64_t j = 0; j < count; j++) if (a[i+j] != b[i+j]) s[j] = a[i+j];
        }
        i += count;
    }
}
// The words that differ between base and after reach guest memory, page by page; a page the shader left alone is not touched (a touch sends it to the device again)
typedef struct { const uint32_t *a, *b; uint32_t *g; uint64_t n, off; uint32_t **shadow; } land_ctx;
static void wr_land_pages(void *c_, uint64_t k0, uint64_t k1) {   // guest pages k0..k1 of the range, counted from its first (w->addr is a multiple of 4 here)
    land_ctx *c = c_; const uint32_t *a = c->a, *b = c->b; uint32_t *g = c->g; uintptr_t g0 = (uintptr_t)g; uint64_t changed = 0, kept = 0, newer = 0;
    for (uint64_t k = k0; k < k1; k++) {
        uintptr_t lo = ((g0 / PAGE) + k) * PAGE, hi = lo + PAGE;
        uint64_t i = lo > g0 ? (lo - g0) / 4 : 0, e = (hi - g0) / 4; if (e > c->n) e = c->n;
        if (i >= e || !memcmp(a + i, b + i, (size_t)(e - i) * 4)) continue;
        dm_guest_write_prepare(g + i, (size_t)(e - i) * 4);
        uint64_t at = c->off + 4 * i; uint32_t *sh = c->shadow ? c->shadow[at / PAGE] : NULL; if (sh) sh += (at % PAGE) / 4;   // the shadow: what the device has, for the words the shader changed
        for (uint64_t x = i; x < e; x++) if (a[x] != b[x]) { if (g[x] != b[x] && g[x] != a[x]) newer++; g[x] = a[x]; changed++; if (sh) sh[x - i] = a[x]; } else if (g[x] != a[x]) kept++;
    }
    atomic_fetch_add(&s_wb_words, changed); atomic_fetch_add(&s_wb_kept, kept); atomic_fetch_add(&s_wb_cpu_newer, newer);
}
static void wr_land(wb_t *w) {
    const uint32_t *b = (const uint32_t *)((const uint8_t *)g_wr_mem.map + w->base_at), *a = (const uint32_t *)((const uint8_t *)g_wr_mem.map + w->after_at);
    uint32_t *g = (uint32_t *)nxrt_g2h(w->addr); uint64_t n = w->len / 4, changed = 0, kept = 0, newer = 0;
    static int skip = -1; if (skip < 0) skip = vkc_int("wb_shadow_skip", 1);
    if (skip && !(w->addr & 3) && n) {   // guest memory and the shadow in one pass per page, large ranges among the helper threads
        swr_lock_take_shared(&g_lk);
        pool_t_ *p = pool_find((uintptr_t)w->addr, w->len);
        land_ctx c = {a, b, g, n, p ? w->addr - p->base : 0, p ? p->shadow : NULL};
        par_for((w->addr + 4 * n - 1) / PAGE - w->addr / PAGE + 1, wr_land_pages, &c);
        swr_lock_drop_shared(&g_lk);
    } else {
        for (uint64_t i = 0; i < n; ) {
            uint64_t e = ((((uintptr_t)(g + i)) | (PAGE - 1)) + 1 - (uintptr_t)g) / 4; if (e > n) e = n;   // to the end of the guest page
            if (!memcmp(a + i, b + i, (size_t)(e - i) * 4)) { i = e; continue; }
            dm_guest_write_prepare((void *)(uintptr_t)nxrt_h2g(g + i), (size_t)(e - i) * 4);   // a1: the tracker takes guest addresses
            for (; i < e; i++) if (a[i] != b[i]) { if (g[i] != b[i] && g[i] != a[i]) newer++; g[i] = a[i]; changed++; } else if (g[i] != a[i]) kept++;
        }
        atomic_fetch_add(&s_wb_words, changed); atomic_fetch_add(&s_wb_kept, kept); atomic_fetch_add(&s_wb_cpu_newer, newer);
        swr_lock_take_shared(&g_lk);
        { pool_t_ *p = pool_find((uintptr_t)w->addr, w->len);
          if (p && p->shadow) wr_shadow(p->shadow, w->addr-p->base, a, b, n, skip); }
        swr_lock_drop_shared(&g_lk);
    }
    atomic_store(&g_wr_tail, w->ring_end);
    if (w->len & 3) { uint8_t *d = (uint8_t *)nxrt_g2h(w->addr); const uint8_t *ab = (const uint8_t *)a, *bb = (const uint8_t *)b; dm_guest_write_prepare((void *)(uintptr_t)(w->addr + (w->len & ~3ull)), 3); for (uint64_t i = w->len & ~3ull; i < w->len; i++) if (ab[i] != bb[i]) d[i] = ab[i]; }
}
// The whole range as the device has it (a draw's storage buffer): a page that came back unchanged is not written, so it is not sent to the device again
typedef struct { const uint8_t *a; uint8_t *g; uint64_t len; } land4_ctx;
static void land4_pages(void *c_, uint64_t k0, uint64_t k1) {
    land4_ctx *c = c_; uintptr_t g0 = (uintptr_t)c->g;
    for (uint64_t k = k0; k < k1; k++) {
        uintptr_t lo = ((g0 / PAGE) + k) * PAGE, hi = lo + PAGE;
        uint64_t i = lo > g0 ? lo - g0 : 0, e = hi - g0; if (e > c->len) e = c->len;
        if (i < e && memcmp(c->a + i, c->g + i, (size_t)(e - i))) { dm_guest_write_prepare((void *)(uintptr_t)nxrt_h2g(c->g + i), (size_t)(e - i)); memcpy(c->g + i, c->a + i, (size_t)(e - i)); }
    }
}
// NXRT_VK_WBLOG=<bytes>: every write-back of at least that many bytes in the log, when recorded (rec) and when it lands
// (land: bytes of guest memory it changed, only when some changed; rec only with NXRT_VK_WBLOG_REC=1), up to 100000 lines. To see what the GPU's copies back put into guest memory
static int wblog_min(void) { return vkc_int("wblog", 0); }   // read every time: swrctl set wblog <bytes> while the game runs
static void wblog(const char *what, uint64_t addr, uint64_t len, int kind, uint64_t changed) {
    static volatile LONG n; if (!wblog_min() || len < (uint64_t)wblog_min() || (what[0] == 'r' && !vkc_int("wblog_rec", 0)) || (what[0] == 'l' && !changed) || swr_atomic_inc(&n) > 100000) return;   // land lines only when bytes changed
    VKLOG("wblog: %s frame %llu addr %#llx len %#llx kind %d changed %llu", what, (unsigned long long)g_frame, (unsigned long long)addr, (unsigned long long)len, kind, (unsigned long long)changed); }
static _Atomic uint64_t s_wb_ns;
void vkm_perf(uint64_t *ns, uint64_t *bytes) { *ns = atomic_load(&s_wb_ns); *bytes = atomic_load(&s_wb_bytes); }
static void wb_land_(void *arg) {
    wb_t *w = arg;
    if (wblog_min() && w->kind != 3) { uint64_t ch = 0; const uint8_t *src = w->kind == 4 ? (const uint8_t *)g_wr_mem.map + w->after_at : w->kind == 0 ? (const uint8_t *)w->mem.map : w->kind == 1 ? (const uint8_t *)w->cpu : NULL;
        if (src) { const uint8_t *g = (const uint8_t *)nxrt_g2h(w->addr); for (uint64_t i = 0; i < w->len; i++) ch += src[i] != g[i]; } wblog("land", w->addr, w->len, w->kind, ch); }
    if (w->kind == 3) { wr_land(w); gpu_pending_done(w->addr, w->len); atomic_fetch_add(&s_wb_bytes, w->len); free(w); return; }
    if (w->kind == 4) {   // the whole range, page by page: a page that came back unchanged is not written, so it is not sent to the device again
        land4_ctx c = {(const uint8_t *)g_wr_mem.map + w->after_at, (uint8_t *)nxrt_g2h(w->addr), w->len};
        if (w->len) par_for((w->addr + w->len - 1) / PAGE - w->addr / PAGE + 1, land4_pages, &c);
        atomic_store(&g_wr_tail, w->ring_end); gpu_pending_done(w->addr, w->len); atomic_fetch_add(&s_wb_bytes, w->len); free(w); return; }
    dm_guest_write_prepare((void *)(uintptr_t)w->addr, (size_t)w->len);
    uint8_t *d = (uint8_t *)nxrt_g2h(w->addr);
    if (w->kind == 0) memcpy(d, w->mem.map, (size_t)w->len);
    else if (w->kind == 1) memcpy(d, w->cpu, (size_t)w->len);
    else for (uint64_t i = 0; i < w->len; i++) d[i] = (uint8_t)(w->fill >> 8 * (i & 3));
    gpu_pending_done(w->addr, w->len);
    atomic_fetch_add(&s_wb_bytes, w->len);
    if (w->buf) { vkDestroyBuffer(g_vk.dev, w->buf, NULL); vk_free_mem(&w->mem); }
    free((void *)w->cpu); free(w);
}
static void wb_land(void *arg) {
    uint64_t t = vkperf_enabled ? now_ns() : 0;
    wb_land_(arg);
    if (t) atomic_fetch_add(&s_wb_ns, now_ns() - t);
}
// NXRT_VK_WB_OFF=1 (TEST ONLY, wrong results possible): no GPU write goes back to guest memory. Measures the most that fewer write-backs could gain
static int wb_off(void) { static int v = -1; if (v < 0) v = vkc_int("wb_off", 0); return v; }
// ---------- Write-back on demand ----------
// Every GPU write into a pool was copied back to guest memory when its submission completed: the device's bytes into a ring, a compare with guest memory, the changed
// pages written there, and those pages sent to the device again at their next use (a write to guest memory marks them). Donkey Kong Bananza's terrain does that for
// 630 chunks a frame, a 64-byte indirect draw record and a 15,000-byte index list each, about 10 MB a frame in each direction, and its CPU never reads one of them.
// nxnative has no such copies (the GPU's memory is the game's: docs/reference/memory.md); with a discrete GPU the answer is to copy only what the CPU asks for.
//
// A page that GPU writes keep coming to (LZ_STREAK of them), that has no copy on its way, is not hot and was not written by the CPU since its last upload is handed
// to the device: the tracker makes it inaccessible (nvn_dirty.c PG_LAZY), and from then on writes to it are not copied back and nothing reads it from guest memory
// (page_needs). The first CPU access, by the game or the host, faults; the tracker calls lz_fetch, which reads the page back from the device after every submission
// that skipped a copy into it has reached the queue, and the access goes on with the device's bytes. That page then stays eager for LZ_HOLD frames, doubled each
// time it happens again (a buffer the CPU does read is tried once in a long while, and costs one wait for the GPU each time).
// What a submission still being recorded writes is not in a fetch made by the thread recording it: that thread reads guest memory as the submissions before left it,
// which is what it read before (copies landed at completion). Any other thread waits for that submission to be committed (at most LZ_WAIT_NS).
// A range written in part into lazy pages is copied back in its other parts only (lz_split). NXRT_VK_WB_LAZY=0 (gamectl set wb_lazy 0 before the first write): off.
enum { LZ_STREAK = 48, LZ_HOLD = 600, LZ_FAIL_MAX = 5, LZ_RUNS = 128 };
#define LZ_WAIT_NS 300000000ull
typedef struct { uint64_t a, n; } lz_run;
static swr_lock g_lz_lk = SWR_LOCK_INIT;   // lazy pages come and go under it; a fetch holds it until its pages are in
static _Atomic uint64_t s_lz_set, s_lz_in, s_lz_skip_b, s_lz_fetch_ns;
uint64_t vks_cur_seq(void); uint64_t vks_seq_value(uint64_t seq, int *mine);
static struct { VkCommandPool pool; VkCommandBuffer cb; VkFence fence; VkBuffer buf; vk_alloc mem; uint64_t size; int bad; } g_lzrb;   // the fetch's own command buffer and host buffer (under g_lz_lk)
static __thread int t_lz_held;
static int lzrb_ready(uint64_t n) {
    if (g_lzrb.bad) return 0;
    if (!g_lzrb.pool) {
        VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, g_vk.qfam};
        VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        if (vkCreateCommandPool(g_vk.dev, &pci, NULL, &g_lzrb.pool) != VK_SUCCESS || vkCreateFence(g_vk.dev, &fci, NULL, &g_lzrb.fence) != VK_SUCCESS) { g_lzrb.bad = 1; return 0; }
        VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, g_lzrb.pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        if (vkAllocateCommandBuffers(g_vk.dev, &ai, &g_lzrb.cb) != VK_SUCCESS) { g_lzrb.bad = 1; return 0; }
    }
    if (n <= g_lzrb.size) return 1;
    if (g_lzrb.buf) { vkDestroyBuffer(g_vk.dev, g_lzrb.buf, NULL); vk_free_mem(&g_lzrb.mem); g_lzrb.buf = VK_NULL_HANDLE; g_lzrb.size = 0; }   // idle: every fetch waits for its copy
    uint64_t sz = n < (1u << 20) ? (1u << 20) : (n + (1u << 20) - 1) & ~(uint64_t)((1u << 20) - 1);
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, sz, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
    if (vkCreateBuffer(g_vk.dev, &bci, NULL, &g_lzrb.buf) != VK_SUCCESS) { g_lzrb.buf = VK_NULL_HANDLE; return 0; }
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(g_vk.dev, g_lzrb.buf, &mr);
    if (vk_alloc_mem(&mr, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 0, &g_lzrb.mem) &&
        vk_alloc_mem(&mr, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0, &g_lzrb.mem)) { vkDestroyBuffer(g_vk.dev, g_lzrb.buf, NULL); g_lzrb.buf = VK_NULL_HANDLE; return 0; }
    vkBindBufferMemory(g_vk.dev, g_lzrb.buf, g_lzrb.mem.mem, g_lzrb.mem.off); g_lzrb.size = sz;
    return 1;
}
// The pool that has page x (a page's start) as the device's alone. Caller holds g_lk
static pool_t_ *pool_page(uintptr_t x) {
    int lo = 0, hi = g_npool - 1, hit = -1;
    while (lo <= hi) { int m = (lo + hi) / 2; if (g_pool[m]->base <= x) { hit = m; lo = m + 1; } else hi = m - 1; }
    for (int i = hit; i >= 0 && i > hit - 4; i--) { pool_t_ *q = g_pool[i]; if (x >= q->base && x < q->base + q->size && q->lz && q->lz[(x - q->base) / PAGE]) return q; }
    for (int i = 0; i < g_npool; i++) { pool_t_ *q = g_pool[i]; if (x >= q->base && x < q->base + q->size && q->lz && q->lz[(x - q->base) / PAGE]) return q; }
    return NULL;
}
// The tracker's fetch: the device's bytes of the lazy pages [a, a+n), valid until lz_done. Any thread, also inside a fault. NULL: not available (the pages come in as guest memory has them)
static const void *lz_fetch(uintptr_t a, size_t n) {
    uint64_t t0 = now_ns(), v = 1;
    for (;;) {   // the last submission that skipped a copy into these pools has to be committed, then handed to the queue
        swr_lock_take(&g_lz_lk); swr_lock_take_shared(&g_lk);
        uint64_t seq = 0; int mine = 0;
        for (uintptr_t x = a; x < a + n; ) { pool_t_ *q = pool_page(x); if (!q) { x += PAGE; continue; }
            uint64_t sq = atomic_load(&q->lz_seq); if (sq > seq) seq = sq; x = q->base + q->size; }
        v = seq ? vks_seq_value(seq, &mine) : 1;
        if (v || mine || now_ns() - t0 > LZ_WAIT_NS) break;
        swr_lock_drop_shared(&g_lk); swr_lock_drop(&g_lz_lk);
        swr_sleep_ms(0);
    }
    while (v > 1 && atomic_load(&g_vk.tl_submitted) < v && now_ns() - t0 < LZ_WAIT_NS) { vks_flush(); if (atomic_load(&g_vk.tl_submitted) < v) swr_sleep_ms(0); }
    int ok = lzrb_ready(n), nc = 0;
    if (ok) {
        VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL};
        vkResetCommandBuffer(g_lzrb.cb, 0); vkBeginCommandBuffer(g_lzrb.cb, &bi);
        vk_mem_barrier(g_lzrb.cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
        for (uintptr_t x = a; x < a + n; ) {
            pool_t_ *q = pool_page(x);
            if (!q || !q->bound) { nc = 0; break; }   // a page with no device copy to read: none of it (guest memory stays as it is)
            uint64_t off = x - q->base, m = q->size - off; if (m > a + n - x) m = a + n - x;
            if (q->placed == 1 && q->mstate > 0 && q->mbuf) {   // a placed pool's lazy pages: the VRAM mirror has them (placed_wrote_lazy)
                VkBufferCopy r = {off, x - a, m}; vkCmdCopyBuffer(g_lzrb.cb, q->mbuf, g_lzrb.buf, 1, &r); nc++; x += m; continue; }
            for (uint64_t left = m, o = off; left; ) { int k = win_of(q, o); uint64_t end = q->win_lo[k] + q->win_n[k], c = o + left <= end ? left : end - o;
                VkBufferCopy r = {o - q->win_lo[k], (x - a) + (o - off), c}; vkCmdCopyBuffer(g_lzrb.cb, q->buf[k], g_lzrb.buf, 1, &r); nc++; o += c; left -= c; }
            x += m;
        }
        vk_mem_barrier(g_lzrb.cb, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
        vkEndCommandBuffer(g_lzrb.cb);
        if (nc) {
            VkCommandBufferSubmitInfo cbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, NULL, g_lzrb.cb, 0};
            VkSubmitInfo2 si = {VK_STRUCTURE_TYPE_SUBMIT_INFO_2, NULL, 0, 0, NULL, 1, &cbi, 0, NULL};
            swr_lock_take(&g_vk.qlock); VkSemaphoreSubmitInfo sbw; if (vkm_sb_wait_info(&sbw)) { si.waitSemaphoreInfoCount = 1; si.pWaitSemaphoreInfos = &sbw; } VkResult r = vkQueueSubmit2(g_vk.q, 1, &si, g_lzrb.fence); swr_lock_drop(&g_vk.qlock);
            ok = r == VK_SUCCESS && vkWaitForFences(g_vk.dev, 1, &g_lzrb.fence, VK_TRUE, 10000000000ull) == VK_SUCCESS;
            if (r == VK_SUCCESS && !ok) { VKRED("write-back on demand: the device did not give %#llx+%#llx back in 10 s", (unsigned long long)a, (unsigned long long)n); g_lzrb.bad = 1; }
            else if (r == VK_SUCCESS) vkResetFences(g_vk.dev, 1, &g_lzrb.fence);
        } else ok = 0;
    }
    swr_lock_drop_shared(&g_lk);
    atomic_fetch_add(&s_lz_fetch_ns, now_ns() - t0);
    if (!ok) { swr_lock_drop(&g_lz_lk); return NULL; }
    t_lz_held = 1;
    return g_lzrb.mem.map;
}
static void lz_done(uintptr_t a, size_t n, int fetched) {
    if (!t_lz_held) swr_lock_take(&g_lz_lk);
    t_lz_held = 0; (void)fetched;
    swr_lock_take_shared(&g_lk);
    uint64_t pages = 0;
    for (uintptr_t x = a; x < a + n; x += PAGE) { pool_t_ *q = pool_page(x); if (!q) continue;
        uint64_t pg = (x - q->base) / PAGE; if (!q->lz[pg]) continue;
        q->lz[pg] = 0; q->lz_n[pg] = 0; if (q->lz_fail[pg] < LZ_FAIL_MAX) q->lz_fail[pg]++;
        q->lz_hold[pg] = (uint32_t)g_frame + ((uint32_t)LZ_HOLD << q->lz_fail[pg]); q->lz_pages--; pages++; }
    swr_lock_drop_shared(&g_lk);
    swr_lock_drop(&g_lz_lk);
    atomic_fetch_add(&s_lz_in, pages);
    static _Atomic int said; if (atomic_fetch_add(&said, 1) < 24)
        VKLOG("write-back on demand: thread %lu touched %#llx: %llu pages read back from the device (frame %llu); they are copied back after every write again for a while",
              (unsigned long)swr_thread_id(), (unsigned long long)a, (unsigned long long)pages, (unsigned long long)g_frame);
}
static int lz_on(void) { static int v = -1; if (v < 0) { v = vkc_int("wb_lazy", 1); if (v) nvn_dirty_lazy_register(lz_fetch, lz_done); } return v; }
static int pool_alone(const pool_t_ *p, uintptr_t a, uintptr_t e) {   // no other pool has a device copy of these pages. Caller holds g_lk
    for (int i = 0; i < g_npool; i++) { const pool_t_ *q = g_pool[i]; if (q != p && a < q->base + q->size && e > q->base) return 0; }
    return 1;
}
// Pages [r0, r1) of p become the device's. Caller holds g_lz_lk and g_lk
static int lz_make(pool_t_ *p, uint64_t r0, uint64_t r1) {
    uintptr_t a = p->base + r0 * PAGE; size_t n = (size_t)((r1 - r0) * PAGE);
    if (!pool_alone(p, a, a + n) || !nvn_dirty_lazy_set(p->span, a, n)) return 0;
    for (uint64_t pg = r0; pg < r1; pg++)   // written between the look and the hand-over: taken back, it goes the usual way
        if (nvn_dirty_since_span(p->span, p->base + pg * PAGE, PAGE, p->up[pg])) { nvn_dirty_lazy_in(a, n, 0); return 0; }
    for (uint64_t pg = r0; pg < r1; pg++) p->lz[pg] = 1;
    p->lz_pages += r1 - r0; atomic_fetch_add(&s_lz_set, r1 - r0);
    return 1;
}
// The parts of a GPU write [addr, addr+len) that still go back to guest memory: -1 = all of it, as one piece (no page of it is lazy), else their number in runs (0: none).
// may_set: the write counts towards handing its pages over, and pages that qualify are handed over now. The recording thread only
static int lz_split(uint64_t addr, uint64_t len, int may_set, lz_run *runs) {
    if (!lz_on() || !len) return -1;
    if (may_set) gpu_pending_drain();
    int nr = -1, any = 0, over = 0; uint64_t back = 0;
    swr_lock_take(&g_lz_lk); swr_lock_take_shared(&g_lk);
    pool_t_ *p = pool_find((uintptr_t)addr, len);
    if (p && p->span && (p->lz || may_set)) {
        if (!p->lz) { p->lz = calloc(p->npages, 1); p->lz_n = calloc(p->npages, 1); p->lz_fail = calloc(p->npages, 1); p->lz_hold = calloc(p->npages, sizeof *p->lz_hold);
            if (!p->lz || !p->lz_n || !p->lz_fail || !p->lz_hold) { free(p->lz); free(p->lz_n); free(p->lz_fail); free(p->lz_hold); p->lz = p->lz_n = p->lz_fail = NULL; p->lz_hold = NULL; } }
        uint64_t p0 = (addr - p->base) / PAGE, p1 = (addr + len - 1 - p->base) / PAGE + 1;
        if (p->lz && p1 <= p->npages) {
            nr = 0;
            // Eligibility page by page (NXRT_VK_WB_LAZY_PAGE=1, the default): a run of pages used to be handed over only when every page of it qualified,
            // so one page the CPU writes (a buffer's counter header, reset by the game each frame) kept a whole buffer behind it eager. Ocarina of Time's
            // culling and draw-list dispatches write 2-10 MB buffers with a 64-byte header that way: about 90 MB copied back a frame, little of it read
            static int per_page = -1; if (per_page < 0) per_page = vkc_int("wb_lazy_page", 1);
            uint8_t *ok = may_set && per_page ? malloc((size_t)(p1 - p0)) : NULL;
            if (ok) for (uint64_t pg = p0; pg < p1; pg++) {
                if (p->lz[pg]) { ok[pg - p0] = 0; continue; }
                if (p->lz_n[pg] < 255) p->lz_n[pg]++;
                { static uint64_t why[7], t; int w = p->lz_n[pg] < LZ_STREAK ? 0 : (uint32_t)g_frame < p->lz_hold[pg] ? 1 : atomic_load(&p->gpu_pending[pg]) ? 2 : p->hot[pg] ? 3 : !p->up[pg] ? 4 :
                      nvn_dirty_since_span(p->span, p->base + pg * PAGE, PAGE, p->up[pg]) ? 5 : 6;
                  why[w]++; ok[pg - p0] = w == 6;
                  if (now_ns() - t > 5000000000ull) { t = now_ns(); VKLOG("lazy write-back, pages looked at so far: streak short %llu, held %llu, GPU write pending %llu, hot %llu, never uploaded %llu, CPU wrote %llu, handed over %llu",
                      (unsigned long long)why[0], (unsigned long long)why[1], (unsigned long long)why[2], (unsigned long long)why[3], (unsigned long long)why[4], (unsigned long long)why[5], (unsigned long long)why[6]); } }
            }
            for (uint64_t pg = p0; pg < p1 && !over; ) {
                if (p->lz[pg]) { pg++; any = 1; continue; }
                uint64_t r0 = pg; int elig = may_set;
                if (ok) { elig = ok[pg - p0]; for (; pg < p1 && !p->lz[pg] && ok[pg - p0] == elig; pg++) {} }   // a run of pages that are all eligible, or all not
                else for (; pg < p1 && !p->lz[pg]; pg++) {
                    if (!may_set) continue;
                    if (p->lz_n[pg] < 255) p->lz_n[pg]++;
                    if (elig && (p->lz_n[pg] < LZ_STREAK || (uint32_t)g_frame < p->lz_hold[pg] || atomic_load(&p->gpu_pending[pg]) || p->hot[pg] || !p->up[pg] ||
                                 nvn_dirty_since_span(p->span, p->base + pg * PAGE, PAGE, p->up[pg]))) elig = 0;
                }
                if (elig && lz_make(p, r0, pg)) { any = 1; continue; }
                if (nr == LZ_RUNS) { over = 1; break; }
                uint64_t lo = p->base + r0 * PAGE, hi = p->base + pg * PAGE; if (lo < addr) lo = addr; if (hi > addr + len) hi = addr + len;
                runs[nr].a = lo; runs[nr].n = hi - lo; back += hi - lo; nr++;
            }
            free(ok);
            if (!any || over) nr = -1;
            else { uint64_t sq = vks_cur_seq(); if (sq) atomic_store(&p->lz_seq, sq); atomic_fetch_add(&s_lz_skip_b, len - back); }
        }
    }
    swr_lock_drop_shared(&g_lk); swr_lock_drop(&g_lz_lk);
    if (over) nvn_dirty_lazy_in(addr, (size_t)len, 1);   // in too many pieces: all of it eager again
    return nr;
}

// A GPU write into a placed pool lands in guest memory itself: no copy back, only the barrier that makes it visible to the host once the submission's
// fence has signalled. 1 when [addr, addr+len) is in a placed pool (the barrier recorded)
// The range still counts as written by the GPU until the submission completes (gpu_pending): what the replay reads on the CPU from it (deferred texture
// handles, vkm_gpu_pending) waits for that
typedef struct { uint64_t a, len; } placed_wr;
static void gpu_pending_done(uint64_t a, uint64_t len);
static void placed_land(void *arg) { placed_wr *w = arg; gpu_pending_done(w->a, w->len); free(w); }
// The write-back of a dispatch into a mirrored placed pool, by words (pm_base before the shader, pm_merge after it): the range's mirror is copied into a
// device-local ring before the dispatch, and after it shaders/pm_merge.comp writes into the placed buffer only the words that differ from that copy.
// A culling pass binds 2-10 MB storage buffers and changes a few KB of them: copied whole, that was 107 MB a frame over PCIe in Ocarina's gameplay
// (GPU time 34 -> 44 ms). It also keeps what the CPU wrote to the rest of the range meanwhile. mkw-recomp does the same (vk_mem_mmerge.c,
// mirror_merge.comp; MIT, idea only). NXRT_VK_PM_MERGE=0: whole ranges. The ring is safe to reuse without fences: every copy into it waits for all
// earlier commands (pm_barrier_in), and a range is merged right after its dispatch, before any later copy into the ring
enum { PMR_SIZE = 256u << 20 };
static struct { int state; VkBuffer ring; vk_alloc mem; VkDeviceAddress da; uint64_t head; VkPipelineLayout pl; VkPipeline pipe; } g_pmm;   // state 0 not tried, 1 ready, 2 unavailable
static _Atomic uint64_t s_pm_merged, s_pm_whole;
static int pmm_ready(void) {
    if (g_pmm.state) return g_pmm.state == 1;
    g_pmm.state = 2;
    if (!g_vk.f12.bufferDeviceAddress) return 0;
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, PMR_SIZE, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
    if (vkCreateBuffer(g_vk.dev, &bci, NULL, &g_pmm.ring) != VK_SUCCESS) return 0;
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(g_vk.dev, g_pmm.ring, &mr);
    if (vk_alloc_mem(&mr, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, &g_pmm.mem) || g_pmm.mem.sys) { VKRED("placed mirrors: no device memory for the merge ring: whole ranges are written back"); return 0; }
    vkBindBufferMemory(g_vk.dev, g_pmm.ring, g_pmm.mem.mem, g_pmm.mem.off); vk_name((uint64_t)g_pmm.ring, VK_OBJECT_TYPE_BUFFER, "placed mirror merge ring");
    VkBufferDeviceAddressInfo ai = {VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, NULL, g_pmm.ring}; g_pmm.da = vkGetBufferDeviceAddress(g_vk.dev, &ai);
    VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 32};
    VkPipelineLayoutCreateInfo lci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 0, NULL, 1, &pr};
    VkShaderModuleCreateInfo mci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof pm_merge_comp_spv, pm_merge_comp_spv}; VkShaderModule m = VK_NULL_HANDLE;
    if (vkCreatePipelineLayout(g_vk.dev, &lci, NULL, &g_pmm.pl) == VK_SUCCESS && vkCreateShaderModule(g_vk.dev, &mci, NULL, &m) == VK_SUCCESS) {
        VkComputePipelineCreateInfo cpi = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, NULL, 0, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main", NULL}, g_pmm.pl, VK_NULL_HANDLE, 0};
        if (vkCreateComputePipelines(g_vk.dev, VK_NULL_HANDLE, 1, &cpi, NULL, &g_pmm.pipe) == VK_SUCCESS) g_pmm.state = 1;
    }
    if (m) vkDestroyShaderModule(g_vk.dev, m, NULL);
    if (g_pmm.state == 1) VKLOG("placed mirrors: a dispatch's write-back carries only the words it changed (NXRT_VK_PM_MERGE=0: whole ranges)");
    else VKRED("placed mirrors: the merge pipeline could not be made: whole ranges are written back");
    return g_pmm.state == 1;
}
// Before a dispatch: the mirror's [addr, addr+len) into the ring. Returns the ring offset + 1, 0 when the range is written back whole
static uint64_t pm_base(uint64_t addr, uint64_t len) {
    VkCommandBuffer cb = vks_cb();
    if (!cb || !len || (addr & 3) || (len & 3) || len > PMR_SIZE / 4 || !vkc_int("pm_merge", 1) || !pmm_ready()) return 0;
    swr_lock_take_shared(&g_lk); pool_t_ *p = pool_find((uintptr_t)addr, len); VkBuffer mb = p && PM_LIVE(p) && !p->m_full ? p->mbuf : VK_NULL_HANDLE; uint64_t off = mb ? addr - p->base : 0; swr_lock_drop_shared(&g_lk);
    if (!mb) return 0;
    uint64_t at = (g_pmm.head + 255) & ~255ull; if (at + len > PMR_SIZE) at = 0;
    g_pmm.head = at + len;
    pm_barrier_in(cb);
    VkBufferCopy c = {off, at, len}; vkCmdCopyBuffer(cb, mb, g_pmm.ring, 1, &c);
    return at + 1;
}
// After it: the words that differ go into the placed buffer. 0 when it could not (the caller writes the range back whole)
static int pm_merge(uint64_t addr, uint64_t len, uint64_t base) {
    VkCommandBuffer cb = vks_cb();
    if (!base || !cb || g_pmm.state != 1) return 0;
    swr_lock_take_shared(&g_lk); pool_t_ *p = pool_find((uintptr_t)addr, len); int ok = p && PM_LIVE(p) && !p->m_full;
    VkDeviceAddress md = 0, pd = 0;
    if (ok) {
        if (!p->mda) { VkBufferDeviceAddressInfo ai = {VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, NULL, p->mbuf}; p->mda = vkGetBufferDeviceAddress(g_vk.dev, &ai); }
        if (!p->da[0]) { VkBufferDeviceAddressInfo ai = {VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, NULL, p->buf[0]}; p->da[0] = vkGetBufferDeviceAddress(g_vk.dev, &ai); }
        md = p->mda + (addr - p->base); pd = p->da[0] + (addr - p->base); p->m_wb += len;
    }
    swr_lock_drop_shared(&g_lk);
    if (!ok || !md || !pd) return 0;
    vk_mem_barrier(cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
    uint32_t n = (uint32_t)(len / 4), groups = (n + 255) / 256; if (groups > 65535) groups = 65535;
    struct { uint64_t b, c, d; uint32_t n, stride; } pc = {g_pmm.da + (base - 1), md, pd, n, groups * 256};
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_pmm.pipe);
    vkCmdPushConstants(cb, g_pmm.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
    vkCmdDispatch(cb, groups, 1, 1);
    vk_mem_barrier(cb, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_2_HOST_BIT,
                   VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_HOST_READ_BIT);
    atomic_fetch_add(&s_pm_merged, len);
    placed_wr *w = malloc(sizeof *w); if (w) { w->a = addr; w->len = len; gpu_pending_drain(); gpu_pending(addr, len, 1); vks_post_fn(placed_land, w); }
    pm_mark_written(addr, len);
    return 1;
}
// A mirrored placed pool: the GPU wrote the mirror, so the range is copied into the placed buffer right after, in GPU order (all of the range: the bytes
// the GPU did not change are what the mirror got from guest memory at its last sync)
static int placed_has(uint64_t addr, uint64_t len) {
    if (!atomic_load(&s_placed_n)) return 0;
    swr_lock_take_shared(&g_lk); pool_t_ *p = pool_find((uintptr_t)addr, len ? len : 1); int pl = p && (p->placed == 1 || p->placed == 3); swr_lock_drop_shared(&g_lk);
    return pl;
}
int vkm_placed(uint64_t addr, uint64_t len) {   // read in system memory (placed, no VRAM mirror in use for this pool: placed_mirror 2 hands GPU-written pools back)
    if (!placed_has(addr, len)) return 0;
    if (!(pm_on() && g_pm >= 1)) return 1;
    swr_lock_take_shared(&g_lk); pool_t_ *p = pool_find((uintptr_t)addr, len ? len : 1); int sys = p && (p->placed == 3 || (p->placed == 1 && !PM_LIVE(p))); swr_lock_drop_shared(&g_lk);
    return sys;
}
static int placed_wrote(uint64_t addr, uint64_t len) {
    if (!atomic_load(&s_placed_n)) return 0;
    swr_lock_take_shared(&g_lk); pool_t_ *p = pool_find((uintptr_t)addr, len ? len : 1); int pl = p && (p->placed == 1 || p->placed == 3);   // 3: no mirror, nothing to copy
    VkBuffer mb = pl && PM_LIVE(p) && !p->m_full ? p->mbuf : VK_NULL_HANDLE, pb = pl ? p->buf[0] : VK_NULL_HANDLE; uint64_t off = pl ? addr - p->base : 0;
    if (pl && p->gw_frame != g_frame) { p->gw_frame = g_frame; p->gw_n++; }   // (a benign race under the shared lock: diagnostics / learning only)
    if (mb && len) p->m_wb += len;
    swr_lock_drop_shared(&g_lk);
    if (!pl) return 0;
    VkCommandBuffer cb = vks_cb();
    if (cb && mb && len) {
        atomic_fetch_add(&s_pm_whole, len);
        pm_barrier_in(cb);
        VkBufferCopy c = {off, off, len}; vkCmdCopyBuffer(cb, mb, pb, 1, &c);
        vk_mem_barrier(cb, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_2_HOST_BIT,
                       VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_HOST_READ_BIT);
        pm_mark_written(addr, len);
    }   // without a mirror the GPU wrote guest memory itself: the submission's end barrier makes it visible to the host (vk_submit.c commit_locked)
    if (cb && len) { placed_wr *w = malloc(sizeof *w); if (w) { w->a = addr; w->len = len; gpu_pending_drain(); gpu_pending(addr, len, 1); vks_post_fn(placed_land, w); } }
    return 1;
}
// NXRT_VK_PM_LAZY=1: a GPU write into a mirrored placed pool goes back to guest memory only for the pages that are not handed to the device. Pages
// written by the GPU 48 times running with no CPU access in between become the device's (lz_split / lz_make: no access for the CPU); a CPU touch faults
// and fetches them from the mirror (lz_fetch). Ocarina of Time's culling chain writes 1-7 MB tables every frame that later stages read; placed_mirror 2
// gave such a pool back to system memory at its first GPU write, so the chain read and wrote across PCIe (9 ms of dispatches in Hyrule Field).
// 1 = handled (nothing or some runs copied back), 0 = not such a pool, or every page still goes back (the caller does the usual whole-range write-back)
static int pm_merge(uint64_t addr, uint64_t len, uint64_t base);
static int placed_wrote_lazy(uint64_t addr, uint64_t len, int may_set, uint64_t base) {
    if (!pm_lazy() || !len) return 0;
    swr_lock_take_shared(&g_lk); pool_t_ *p = pool_find((uintptr_t)addr, len); int live = p && p->placed == 1 && PM_LIVE(p) && !p->m_full && p->span && pm_lazy_pool(p); swr_lock_drop_shared(&g_lk);
    if (!live) return 0;
    lz_run rs[LZ_RUNS]; int nr = lz_split(addr, len, may_set, rs);
    if (nr < 0) return 0;
    // the runs that go back: by changed words when the dispatch kept the range's words before it (pm_base), so what the CPU wrote meanwhile stays
    for (int i = 0; i < nr; i++) if (!(base && pm_merge(rs[i].a, rs[i].n, base + (rs[i].a - addr)))) placed_wrote(rs[i].a, rs[i].n);
    return 1;
}
static void gpu_wrote_(uint64_t addr, uint64_t len) {
    VkBuffer pb; VkDeviceSize po;
    VkCommandBuffer cb = vks_cb();
    if (!cb || !len || !vkm_addr(addr, len, &pb, &po)) return;
    { uint64_t at;   // through the ring: a buffer and an allocation for each of 400 write-backs a frame cost more than the copies
      if (vkc_int("wb_ring", 1) && wr_take((len + 15) & ~15ull, &at)) {
          wb_t *r = calloc(1, sizeof *r); r->addr = addr; r->len = len; r->kind = 4; r->after_at = at; r->ring_end = g_wr_end();
          vk_mem_barrier(cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
          VkBufferCopy c = {po, at, len}; vkCmdCopyBuffer(cb, pb, g_wr, 1, &c);
          vk_mem_barrier(cb, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
          gpu_pending_drain(); gpu_pending(addr, len, 1); vks_post_fn(wb_land, r); return; } }
    wb_t *w = calloc(1, sizeof *w); w->addr = addr; w->len = len;
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, len, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
    vkCreateBuffer(g_vk.dev, &bci, NULL, &w->buf);
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(g_vk.dev, w->buf, &mr);
    if (vk_alloc_mem(&mr, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 0, &w->mem) &&
        vk_alloc_mem(&mr, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0, &w->mem)) { vkDestroyBuffer(g_vk.dev, w->buf, NULL); free(w); return; }
    vkBindBufferMemory(g_vk.dev, w->buf, w->mem.mem, w->mem.off);
    vk_mem_barrier(cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    VkBufferCopy c = {po, 0, len};
    vkCmdCopyBuffer(cb, pb, w->buf, 1, &c);
    vk_mem_barrier(cb, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
    gpu_pending_drain(); gpu_pending(addr, len, 1);
    vks_post_fn(wb_land, w);
}
static void gpu_wrote_runs(uint64_t addr, uint64_t len, int nr, const lz_run *rs) { if (nr < 0) gpu_wrote_(addr, len); else for (int i = 0; i < nr; i++) gpu_wrote_(rs[i].a, rs[i].n); }
void vkm_gpu_wrote(uint64_t addr, uint64_t len) {
    if (wb_off() || placed_wrote_lazy(addr, len, 1, 0) || placed_wrote(addr, len)) return;
    wblog("rec", addr, len, 4, 0);
    if (wb_skip(addr, len, 1)) return;
    lz_run rs[LZ_RUNS]; gpu_wrote_runs(addr, len, lz_split(addr, len, 1, rs), rs);
}
// A dispatch's range before the shader runs: returns the ring offset + 1, 0 when it is not kept (vkm_gpu_wrote_base falls back to the whole range)
uint64_t vkm_wb_base(uint64_t addr, uint64_t len) {
    VkBuffer pb; VkDeviceSize po; uint64_t at;
    VkCommandBuffer cb = vks_cb();
    if (wb_off() || wb_skip(addr, len, 0)) return 0;
    if (placed_has(addr, len)) return pm_on() ? pm_base(addr, len) : 0;   // placed: its mirror's words before the shader (0: written back whole after it, or no mirror)
    { lz_run rs[LZ_RUNS]; if (!lz_split(addr, len, 0, rs)) return 0; }   // every page of it is the device's: nothing will be copied back
    if (vkc_int("wb_whole", 0) || !cb || !len || !vkm_addr(addr, len, &pb, &po) || !wr_take((len + 15) & ~15ull, &at)) return 0;
    VkBufferCopy c = {po, at, len}; vkCmdCopyBuffer(cb, pb, g_wr, 1, &c);
    return at + 1;
}
void vkm_gpu_wrote_base(uint64_t addr, uint64_t len, uint64_t base) {
    if (wb_off()) return;
    if (placed_has(addr, len)) { if (!placed_wrote_lazy(addr, len, 1, base) && !pm_merge(addr, len, base)) placed_wrote(addr, len); return; }
    wblog("rec", addr, len, 3, 0);
    if (wb_skip(addr, len, 1)) return;
    lz_run rs[LZ_RUNS]; int nr = lz_split(addr, len, 1, rs);
    if (!nr) return;
    VkBuffer pb; VkDeviceSize po; uint64_t at;
    VkCommandBuffer cb = vks_cb();
    if (!base || !cb || !vkm_addr(addr, len, &pb, &po) || !wr_take((len + 15) & ~15ull, &at)) { gpu_wrote_runs(addr, len, nr, rs); return; }
    vk_mem_barrier(cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    VkBufferCopy c = {po, at, len}; vkCmdCopyBuffer(cb, pb, g_wr, 1, &c);
    vk_mem_barrier(cb, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
    gpu_pending_drain();
    if (nr < 0) { rs[0].a = addr; rs[0].n = len; nr = 1; }
    for (int i = 0; i < nr; i++) {   // the parts that are not the device's alone, each from the same two copies
        wb_t *w = calloc(1, sizeof *w); w->addr = rs[i].a; w->len = rs[i].n; w->kind = 3; w->base_at = base - 1 + (rs[i].a - addr); w->after_at = at + (rs[i].a - addr); w->ring_end = g_wr_end();
        gpu_pending(w->addr, w->len, 1);
        vks_post_fn(wb_land, w);
    }
}
// Writes whose bytes the CPU knows (inline uniform updates, fills): the GPU writes the mirror in order, guest memory gets the same bytes at completion
void vkm_cpu_also(uint64_t addr, uint64_t len, const void *data, int fill, uint32_t value) {
    if (placed_wrote_lazy(addr, len, 0, 0) || placed_wrote(addr, len)) return;   // the GPU's write is guest memory's
    lz_run rs[LZ_RUNS]; int nr = lz_split(addr, len, 0, rs);
    if (nr < 0) { rs[0].a = addr; rs[0].n = len; nr = 1; }
    gpu_pending_drain();
    for (int i = 0; i < nr; i++) {
        unsigned ph = (unsigned)((rs[i].a - addr) & 3) * 8;
        wb_t *w = calloc(1, sizeof *w); w->addr = rs[i].a; w->len = rs[i].n; w->kind = fill ? 2 : 1; w->fill = ph ? value >> ph | value << (32 - ph) : value;
        if (!fill) { uint8_t *c = malloc((size_t)w->len); memcpy(c, (const uint8_t *)data + (rs[i].a - addr), (size_t)w->len); w->cpu = c; }
        gpu_pending(w->addr, w->len, 1);
        vks_post_fn(wb_land, w);
    }
}
// 1 when a GPU write into [addr, addr+len) needs no command of the write-back's (a placed pool without a live mirror: the GPU wrote guest memory itself)
int vkm_wb_direct(uint64_t addr, uint64_t len) {
    if (!placed_has(addr, len)) return 0;
    swr_lock_take_shared(&g_lk); pool_t_ *p = pool_find((uintptr_t)addr, len ? len : 1); int d = p && !(PM_LIVE(p) && !p->m_full); swr_lock_drop_shared(&g_lk);
    return d;
}
void vkm_lazy_stats(uint64_t *pages, uint64_t *set, uint64_t *in, uint64_t *skip_bytes, uint64_t *fetch_ns) {
    *pages = nvn_dirty_lazy_pages(); *set = atomic_load(&s_lz_set); *in = atomic_load(&s_lz_in); *skip_bytes = atomic_load(&s_lz_skip_b); *fetch_ns = atomic_load(&s_lz_fetch_ns);
}

// ---------- The memory pool table: raw global memory ----------
// A shader that reads or writes memory at an address it loaded from memory (not at a bound buffer's) cannot be given a buffer for it: the translator (nxnative's
// GlobalToStorage.TryGenerateRawStorageOp, docs/reference/shaders.md "Global memory at an address loaded from memory"; MIT, (c) seedds) makes such an access look the
// address up in a table of the memory pools the host binds as a storage buffer, add that pool's delta and go through a physical storage buffer pointer. The table
// (dmsh_abi.h DMSH_GMEM_MAP_*): 8192 entries of {start, end, delta, hint}, 64 bits each, sorted by start; entry 0 is empty and unused entries start at ~0. Here the
// delta is the pool mirror's device address minus the guest address. Donkey Kong Bananza's terrain depends on it: gsys's vertex shader c9a56f796ea4a4cd writes
// {count 0, 1 instance} every frame into each chunk's indirect draw record, whose address it reads from a list (docs/NXNATIVE_GAP_ANALYSIS.md).
// A pool is listed once its buffer has memory (sparse: always; the unbacked parts read undefined and drop writes, as Vulkan defines). The table is written anew when
// a pool comes, goes or gets memory, into the next of GM_TABLES buffers, so that work already submitted keeps the table it was recorded with.
// The write log (DMSH_GMEM_LOG_*): word 0 set when the set was full, then a hash set of 1024 guest page numbers a store or atomic went to. One log for all draws,
// taken and cleared once a frame: the replay learns from it which pages such shaders write and has them copied back to guest memory (vk_replay.c gm_frame).
// Both buffers are in device memory: a shader looks the table up at every access and logs every store (Ocarina of Time's movie shaders: 384 loads and 384 stores
// each, over whole pictures). Kept in host memory first, those accesses went across the bus and one dispatch ran into the GPU's time limit (device lost). So the
// table is written through the staging ring in the submission's upload command buffer, and the log is copied to a small host buffer and cleared there once a frame,
// before the frame's first use of it; the copy is read when its submission completes (gm_log_land).
enum { GM_TABLES = 4, GM_BYTES = DMSH_GMEM_MAP_ENTRIES * DMSH_GMEM_MAP_ENTRY, GM_TOTAL = DMSH_GMEM_PT_L2_OFF + DMSH_GMEM_PT_L2_MAX * 4096, GM_LOG_WORDS = 1 + (1 << DMSH_GMEM_LOG_LOG2) };
static struct { VkBuffer buf[GM_TABLES], log, log_rb; vk_alloc mem[GM_TABLES], logmem, rbmem; int state, cur, log_used, pend, bufgen_ok; uint32_t pgen, bgen, entries; uint64_t log_frame, pend_seq; } g_gm;   // state: 0 not tried, 1 ready, 2 unavailable
static swr_lock g_gm_lk = SWR_LOCK_INIT; static uint32_t g_gm_pend[GM_LOG_WORDS]; static int g_gm_npend, g_gm_full;   // logged pages landed, not taken yet
static int gm_buffer(VkDeviceSize n, VkBuffer *b, vk_alloc *m, const char *name, int host) {
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, n, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
    if (vkCreateBuffer(g_vk.dev, &bci, NULL, b) != VK_SUCCESS) return -1;
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(g_vk.dev, *b, &mr);
    if (host ? (vk_alloc_mem(&mr, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0, m) || !m->map) : vk_alloc_mem(&mr, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, m)) return -1;
    vkBindBufferMemory(g_vk.dev, *b, m->mem, m->off); if (host) memset(m->map, 0, (size_t)n); vk_name((uint64_t)*b, VK_OBJECT_TYPE_BUFFER, name);
    return 0;
}
static int gm_ready(void) {
    if (g_gm.state) return g_gm.state == 1;
    g_gm.state = 2;
    if (!g_vk.f12.bufferDeviceAddress) { VKRED("raw global memory: the device has no buffer device addresses; shaders that read or write through loaded pointers get an empty table"); return 0; }
    for (int i = 0; i < GM_TABLES; i++) if (gm_buffer(GM_TOTAL, &g_gm.buf[i], &g_gm.mem[i], "raw global memory: pool table + page table", 0)) { VKRED("raw global memory: no memory for the pool table"); return 0; }
    if (gm_buffer(GM_LOG_WORDS * 4, &g_gm.log, &g_gm.logmem, "raw global memory: write log", 0) || gm_buffer(GM_LOG_WORDS * 4, &g_gm.log_rb, &g_gm.rbmem, "raw global memory: write log copy", 1)) { VKRED("raw global memory: no memory for the write log"); return 0; }
    g_gm.state = 1; g_gm.cur = -1; g_gm.bufgen_ok = 1;
    return 1;
}
// The table for the submission being recorded (the recording thread only); VK_NULL_HANDLE when the device cannot do it
// The page table (dmsh_abi.h DMSH_GMEM_PT_*) from the pool table's ranges t[1..n-1]: built into scratch, the bytes in use returned. Same deltas as the entries, so
// a shader translated with gmem_pages reaches the same memory (the pool, or its live VRAM mirror) as one that searches the entries
static uint8_t *g_pt; static uint32_t g_pt_blocks_max;
static int gm_pages_on(void) { static int on = -1; if (on < 0) { const char *e = getenv("NXRT_VK_GMEM_PAGES"); on = !(e && *e == '0'); } return on; }
static size_t gm_pages(const uint64_t *t, uint32_t n) {
    if (!gm_pages_on()) return 0;
    if (!g_pt && !(g_pt = malloc(GM_TOTAL - GM_BYTES))) return 0;
    uint64_t *l1 = (uint64_t *)g_pt, *l2 = l1 + DMSH_GMEM_PT_L1_ENTRIES;
    memset(l1, 0, DMSH_GMEM_PT_L1_ENTRIES * 8);
    uint32_t blocks = 0, lost = 0, odd = 0;
    for (uint32_t i = 1; i < n; i++) {
        uint64_t lo = t[4 * i], hi = t[4 * i + 1], delta = t[4 * i + 2];
        if (hi > (1ull << DMSH_GMEM_PT_AS_LOG2)) hi = 1ull << DMSH_GMEM_PT_AS_LOG2;
        if (lo >= hi) continue;
        if (delta & 15) { odd++; continue; }
        for (uint64_t c = lo >> 21; c <= (hi - 1) >> 21; c++) {
            uint64_t c0 = c << 21, c1 = c0 + (1ull << 21);
            if (lo <= c0 && hi >= c1 && !l1[c]) { l1[c] = delta | 2; continue; }
            uint64_t *blk;
            if (l1[c] & 1) blk = l2 + (l1[c] >> 4) * 512;
            else if (!l1[c]) { if (blocks == DMSH_GMEM_PT_L2_MAX) { lost++; continue; } blk = l2 + (uint64_t)blocks * 512; memset(blk, 0, 4096); l1[c] = ((uint64_t)blocks << 4) | 1; blocks++; }
            else continue;   // a whole chunk already given to an earlier range (ranges are disjoint, so not reached)
            uint64_t a = lo > c0 ? lo : c0, b = hi < c1 ? hi : c1;
            for (uint64_t pg = (a - c0) >> 12; pg < ((b - c0 + 4095) >> 12); pg++) if (!blk[pg]) blk[pg] = delta | 2;
        }
    }
    if (blocks > g_pt_blocks_max) { g_pt_blocks_max = blocks; VKLOG("raw global memory: page table %u ranges, %u L2 blocks of %d (%u KB uploaded)", n - 1, blocks, DMSH_GMEM_PT_L2_MAX, (unsigned)((DMSH_GMEM_PT_L2_OFF - DMSH_GMEM_PT_L1_OFF + blocks * 4096) >> 10)); }
    if (lost) { static int said; if (!said++) VKRED("raw global memory: page table out of L2 blocks (%d): %u chunks left out, reads there give 0", DMSH_GMEM_PT_L2_MAX, lost); }
    if (odd) { static int said; if (!said++) VKRED("raw global memory: %u ranges whose device address delta is not 16-byte aligned left out of the page table", odd); }
    return (size_t)(DMSH_GMEM_PT_L2_OFF - DMSH_GMEM_PT_L1_OFF) + (size_t)blocks * 4096;
}
// NXRT_VK_GMEM_INCR=1 (off: the page table rebuilt whole at every build, as before): the page table is kept here and changed only in the 2 MiB chunks whose ranges
// changed since the last build; the buffer takes a GPU copy of the table before and then only the changed first-level entries and second-level blocks. Ocarina's area
// load built the table 122 times in one frame, each time ~2.6 MB written and copied (gm_build was a fifth of that frame). Every address resolves as before: a chunk is
// worked out from the ranges in it by the rules of gm_pages; only the numbering of the second-level blocks differs (a chunk keeps its block). NXRT_VK_GMEM_INCR_CHECK=1:
// every build also makes the whole table the old way and compares every page of every chunk (red on a difference). Steady frames, 2026-12-05
typedef struct { uint64_t lo, hi, delta; } gm_rng;
static struct { uint64_t *l1, *l2; uint32_t *freeb; uint32_t nfree, next, used; gm_rng *prev; uint32_t nprev, cap; uint64_t gen, bufgen[GM_TABLES]; int full, lost_said; } g_ip;
// Off: checked the same as a whole build in every page (NVIDIA 150 builds, AMD 51), but no gain measured in Ocarina's area load once the entries were made in host
// memory (gm_build below): kept for a game whose page table changes more
static int gm_incr_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("NXRT_VK_GMEM_INCR"); v = e && *e == '1'; } return v; }
static uint32_t ip_block(void) { if (g_ip.nfree) return g_ip.freeb[--g_ip.nfree]; if (g_ip.next < DMSH_GMEM_PT_L2_MAX) return g_ip.next++; return UINT32_MAX; }
// chunk c from the ranges r[0..n) (sorted, disjoint): its first-level entry and, when it needs one, its block. Marks what it changed
static void ip_chunk(uint64_t c, const gm_rng *r, uint32_t n, uint8_t *bdirty, uint32_t *lost) {
    uint64_t c0 = c << 21, c1 = c0 + (1ull << 21), old = g_ip.l1[c];
    uint32_t a = 0, b = n; while (a < b) { uint32_t m = (a + b) / 2; if (r[m].hi <= c0) a = m + 1; else b = m; }   // first range ending past c0
    uint32_t first = a, last = a; while (last < n && r[last].lo < c1) last++;
    uint64_t nv;
    if (first == last) nv = 0;
    else if (last - first == 1 && r[first].lo <= c0 && r[first].hi >= c1) nv = r[first].delta | 2;
    else {
        uint32_t blk = (old & 1) ? (uint32_t)(old >> 4) : ip_block();
        if (blk == UINT32_MAX) { (*lost)++; nv = 0; }
        else {
            uint64_t *bp = g_ip.l2 + (uint64_t)blk * 512; memset(bp, 0, 4096);
            for (uint32_t i = first; i < last; i++) { uint64_t x = r[i].lo > c0 ? r[i].lo : c0, y = r[i].hi < c1 ? r[i].hi : c1;
                for (uint64_t pg = (x - c0) >> 12; pg < ((y - c0 + 4095) >> 12); pg++) if (!bp[pg]) bp[pg] = r[i].delta | 2; }
            bdirty[blk] = 1; nv = ((uint64_t)blk << 4) | 1;
        }
    }
    if ((old & 1) && !(nv & 1)) { g_ip.freeb[g_ip.nfree++] = (uint32_t)(old >> 4); g_ip.used--; }
    if (!(old & 1) && (nv & 1)) g_ip.used++;
    g_ip.l1[c] = nv;
}
static uint64_t ip_page(const uint64_t *l1, const uint64_t *l2, uint64_t c, uint32_t pg) { uint64_t e = l1[c]; return (e & 1) ? l2[(e >> 4) * 512 + pg] : (e & 2) ? e : 0; }
// the page table of entries t[1..n) into buffer nx: 0, or -1 with no staging (the buffer then keeps the page table it had)
static int gm_pages_incr(VkCommandBuffer up, int nx, const uint64_t *t, uint32_t n) {
    if (!g_ip.l1) { g_ip.l1 = calloc(DMSH_GMEM_PT_L1_ENTRIES, 8); g_ip.l2 = malloc((size_t)DMSH_GMEM_PT_L2_MAX * 4096); g_ip.freeb = malloc(DMSH_GMEM_PT_L2_MAX * 4); g_ip.full = 1;
                    if (!g_ip.l1 || !g_ip.l2 || !g_ip.freeb) { VKRED("raw global memory: no memory for the kept page table"); return -1; } }
    gm_rng *r = malloc((size_t)(n ? n : 1) * sizeof *r); uint8_t *bdirty = calloc(DMSH_GMEM_PT_L2_MAX, 1); uint8_t *cdirty = calloc(DMSH_GMEM_PT_L1_ENTRIES, 1);
    if (!r || !bdirty || !cdirty) { free(r); free(bdirty); free(cdirty); return -1; }
    uint32_t m = 0, odd = 0, lost = 0;
    for (uint32_t i = 1; i < n; i++) { uint64_t lo = t[4 * i], hi = t[4 * i + 1], d = t[4 * i + 2];
        if (hi > (1ull << DMSH_GMEM_PT_AS_LOG2)) hi = 1ull << DMSH_GMEM_PT_AS_LOG2;
        if (lo >= hi) continue; if (d & 15) { odd++; continue; }
        r[m].lo = lo; r[m].hi = hi; r[m].delta = d; m++; }
    // the chunks of every range that is in one list and not the other (both sorted by start)
    uint32_t i = 0, j = 0; uint64_t nch = 0;
    #define IP_MARK(R) do { for (uint64_t c_ = (R).lo >> 21; c_ <= ((R).hi - 1) >> 21; c_++) if (!cdirty[c_]) { cdirty[c_] = 1; nch++; } } while (0)
    while (i < g_ip.nprev || j < m) {
        if (j == m || (i < g_ip.nprev && g_ip.prev[i].lo < r[j].lo)) { IP_MARK(g_ip.prev[i]); i++; }
        else if (i == g_ip.nprev || r[j].lo < g_ip.prev[i].lo) { IP_MARK(r[j]); j++; }
        else { if (g_ip.prev[i].hi != r[j].hi || g_ip.prev[i].delta != r[j].delta) { IP_MARK(g_ip.prev[i]); IP_MARK(r[j]); } i++; j++; }
    }
    #undef IP_MARK
    uint32_t cmin = UINT32_MAX, cmax = 0;
    for (uint32_t c = 0; nch && c < DMSH_GMEM_PT_L1_ENTRIES; c++) if (cdirty[c]) { ip_chunk(c, r, m, bdirty, &lost); if (c < cmin) cmin = c; if (c > cmax) cmax = c; }
    if (g_ip.cap < m) { gm_rng *np = realloc(g_ip.prev, (size_t)m * sizeof *np); if (np) { g_ip.prev = np; g_ip.cap = m; } }
    if (g_ip.cap >= m) { memcpy(g_ip.prev, r, (size_t)m * sizeof *r); g_ip.nprev = m; } else g_ip.full = 1;
    if (lost && !g_ip.lost_said++) VKRED("raw global memory: page table out of L2 blocks (%d): %u chunks left out, reads there give 0", DMSH_GMEM_PT_L2_MAX, lost);
    if (odd) { static int said; if (!said++) VKRED("raw global memory: %u ranges whose device address delta is not 16-byte aligned left out of the page table", odd); }
    if (g_ip.used > g_pt_blocks_max) { g_pt_blocks_max = g_ip.used; VKLOG("raw global memory: page table %u ranges, %u L2 blocks of %d (kept, changed chunks only: NXRT_VK_GMEM_INCR)", m, g_ip.used, DMSH_GMEM_PT_L2_MAX); }
    { static int chk = -1; if (chk < 0) chk = vkc_int("gmem_incr_check", 0);
      if (chk && gm_pages(t, n)) { const uint64_t *o1 = (const uint64_t *)g_pt, *o2 = o1 + DMSH_GMEM_PT_L1_ENTRIES; uint64_t bad = 0;
        for (uint64_t c = 0; c < DMSH_GMEM_PT_L1_ENTRIES; c++) if (o1[c] || g_ip.l1[c]) for (uint32_t pg = 0; pg < 512; pg++) if (ip_page(o1, o2, c, pg) != ip_page(g_ip.l1, g_ip.l2, c, pg)) bad++;
        static uint64_t nchk; if (bad) VKRED("raw global memory: the kept page table differs from a whole build in %llu pages (NXRT_VK_GMEM_INCR_CHECK)", (unsigned long long)bad);
        else if (!(nchk++ % 50)) VKLOG("raw global memory: kept page table checked against a whole build %llu times, the same (NXRT_VK_GMEM_INCR_CHECK)", (unsigned long long)nchk); } }
    // the buffer: the table before by a GPU copy, then what changed; with neither at hand, all of it
    uint64_t before = g_ip.gen; int src = -1;
    if (!g_ip.full && g_gm.bufgen_ok) { if (g_ip.bufgen[nx] == before) src = nx; else for (int k = 0; k < GM_TABLES; k++) if (g_ip.bufgen[k] == before) { src = k; break; } }
    int whole = src < 0;
    uint32_t nb = 0; for (uint32_t b = 0; b < (whole ? g_ip.next : DMSH_GMEM_PT_L2_MAX); b++) if (whole || bdirty[b]) nb++;
    size_t l1n = whole ? (size_t)DMSH_GMEM_PT_L1_ENTRIES * 8 : (cmin <= cmax ? (size_t)(cmax - cmin + 1) * 8 : 0), l1off = whole ? 0 : (size_t)(cmin <= cmax ? cmin : 0) * 8;
    size_t sz = l1n + (size_t)nb * 4096; VkBuffer sb = VK_NULL_HANDLE; VkDeviceSize so = 0;
    uint8_t *sp = sz ? vkm_staging(sz, 16, &sb, &so) : NULL;
    VkBufferCopy *rg = sz ? malloc((size_t)(nb + 1) * sizeof *rg) : NULL;
    int rc = 0;
    if (sz && (!sp || !rg)) { g_ip.full = 1; for (int k = 0; k < GM_TABLES; k++) g_ip.bufgen[k] = 0; rc = -1; }
    else {
        if (src >= 0 && src != nx) {
            vk_mem_barrier(up, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT);
            VkBufferCopy c = {DMSH_GMEM_PT_L1_OFF, DMSH_GMEM_PT_L1_OFF, (VkDeviceSize)(GM_TOTAL - DMSH_GMEM_PT_L1_OFF)}; vkCmdCopyBuffer(up, g_gm.buf[src], g_gm.buf[nx], 1, &c);
            vk_mem_barrier(up, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
        }
        uint32_t nr = 0; size_t at = 0;
        if (l1n) { memcpy(sp, (uint8_t *)g_ip.l1 + l1off, l1n); rg[nr++] = (VkBufferCopy){so, DMSH_GMEM_PT_L1_OFF + l1off, l1n}; at = l1n; }
        for (uint32_t b = 0; b < (whole ? g_ip.next : DMSH_GMEM_PT_L2_MAX); b++) if (whole || bdirty[b]) {
            memcpy(sp + at, g_ip.l2 + (uint64_t)b * 512, 4096); rg[nr++] = (VkBufferCopy){so + at, DMSH_GMEM_PT_L2_OFF + (VkDeviceSize)b * 4096, 4096}; at += 4096; }
        if (nr) vkCmdCopyBuffer(up, sb, g_gm.buf[nx], nr, rg);
        g_ip.full = 0; g_ip.bufgen[nx] = ++g_ip.gen;
    }
    free(rg); free(r); free(bdirty); free(cdirty);
    return rc;
}
// Builds the table into buffer nx through the submission's upload buffer (the pools as they are now, gens pg/bg); VK_NULL_HANDLE when there is no staging
static VkBuffer gm_build(int nx, uint32_t pg, uint32_t bg) {
    VkCommandBuffer up = vks_upload_cb(); VkBuffer sb; VkDeviceSize so;
    uint64_t *st = up ? vkm_staging(GM_BYTES, 16, &sb, &so) : NULL;
    if (!st) return VK_NULL_HANDLE;
    // made in host memory and copied to the staging at the end: the hints and the page table read the entries back, and staging memory is write-combined
    // (NVIDIA: every read from it is an uncached trip; gm_build was a tenth of Ocarina's area-load frame on those reads). NXRT_VK_GMEM_DIRECT=1: in the staging, as before
    static uint64_t *tc; static int direct = -1; if (direct < 0) direct = vkc_int("gmem_direct", 0);
    if (!tc && !direct) tc = malloc(GM_BYTES);
    uint64_t *t = tc && !direct ? tc : st;
    uint32_t n = 1, left = 0; uint64_t last_end = 0;
    t[0] = t[1] = t[2] = t[3] = 0;
    swr_lock_take_shared(&g_lk);
    for (int i = 0; i < g_npool; i++) { pool_t_ *p = g_pool[i];
        if (!p->sparse && !p->bound) continue;
        for (int k = 0; k < p->nwin; k++) {
            uint64_t lo = p->base + p->win_lo[k], hi = k + 1 < p->nwin ? p->base + p->win_lo[k + 1] : p->base + p->size;
            if (lo < last_end) lo = last_end;   // pools the game laid over each other: the first one has the overlap
            if (lo >= hi) continue;
            if (n == DMSH_GMEM_MAP_ENTRIES) { left++; continue; }
            if (!p->da[k]) { VkBufferDeviceAddressInfo ai = {VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, NULL, p->buf[k]}; p->da[k] = vkGetBufferDeviceAddress(g_vk.dev, &ai); }
            VkDeviceAddress da = p->da[k];
            if (PM_LIVE(p) && !p->m_full) {   // a placed pool's VRAM mirror (its pages written through loaded pointers go back with the draw's write-back)
                if (!p->mda) { VkBufferDeviceAddressInfo ai = {VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, NULL, p->mbuf}; p->mda = vkGetBufferDeviceAddress(g_vk.dev, &ai); }
                da = p->mda; }
            // word 7 (high half of the 4th u64): the byte span when the range lies in one 4 GiB window, else 0 (translator from nxnative 736a2ecb: the last-entry fast path
            // of a raw load checks addr_hi == start_hi && addr_lo - start_lo < span; 0 always takes the search). The hint (word 6) is filled below
            t[4 * n] = lo; t[4 * n + 1] = hi; t[4 * n + 2] = da - (p->base + p->win_lo[k]);
            t[4 * n + 3] = (hi - lo <= UINT32_MAX && (lo >> 32) == ((hi - 1) >> 32)) ? (hi - lo) << 32 : 0; n++; last_end = hi;
        }
    }
    swr_lock_drop_shared(&g_lk);
    for (uint32_t i = n; i < DMSH_GMEM_MAP_ENTRIES; i++) { t[4 * i] = ~0ull; t[4 * i + 1] = 0; t[4 * i + 2] = 0; t[4 * i + 3] = 0; }
    // The hints (dmsh_abi.h DMSH_GMEM_HINT_SHIFT; nxnative nvn_mtl.m gmem_map, MIT, (c) seedds): a 2 MiB guest chunk wholly inside an entry is named in the hint word of
    // entry (chunk & mask), so a shader finds its pool with one load instead of the search's thirteen. A chunk whose place is taken, or an address past the tag's reach, searches
    static int hints = -1; if (hints < 0) { const char *e = getenv("NXRT_VK_GMEM_HINTS"); hints = !(e && *e == '0'); if (!hints) VKLOG("raw global memory: no 2 MiB hints in the pool table (NXRT_VK_GMEM_HINTS=0): every lookup searches"); }
    for (uint32_t i = 1; hints && i < n; i++) {
        uint64_t c0 = (t[4 * i] + ((1ull << DMSH_GMEM_HINT_SHIFT) - 1)) >> DMSH_GMEM_HINT_SHIFT, c1 = t[4 * i + 1] >> DMSH_GMEM_HINT_SHIFT;
        for (uint64_t c = c0; c < c1 && c < (1ull << 19); c++) { uint64_t *h = &t[4 * (c & (DMSH_GMEM_MAP_ENTRIES - 1)) + 3]; if (!(uint32_t)*h) *h |= (c * DMSH_GMEM_MAP_ENTRIES | i) & 0xffffffffu; }
    }
    { static uint64_t nb, t5, n5, mx5; static uint32_t lastsub; uint64_t now = now_ns();   // steady frames (12-05): how often the table is built again
      nb++; n5++; (void)lastsub;
      if (!t5) t5 = now;
      if (now - t5 > 5000000000ull) { VKLOG("raw global memory: pool table built %llu times in the last 5 s (%llu in all; NXRT_VK_GMEM_ONCE: once a submission)", (unsigned long long)n5, (unsigned long long)nb); t5 = now; n5 = 0; } (void)mx5; }
    if (t != st) memcpy(st, t, GM_BYTES);
    VkBufferCopy c = {so, 0, GM_BYTES}; vkCmdCopyBuffer(up, sb, g_gm.buf[nx], 1, &c);
    if (gm_incr_on() && gm_pages_on()) { if (gm_pages_incr(up, nx, t, n)) { static int said; if (!said++) VKRED("raw global memory: no staging for the page table (kept table): the buffer keeps the page table it had"); } }
    else { size_t pn = gm_pages(t, n); VkBuffer pb; VkDeviceSize po; uint8_t *pp = pn ? vkm_staging(pn, 16, &pb, &po) : NULL;
      if (pp) { memcpy(pp, g_pt, pn); VkBufferCopy pc = {po, DMSH_GMEM_PT_L1_OFF, pn}; vkCmdCopyBuffer(up, pb, g_gm.buf[nx], 1, &pc); }
      else if (pn) { static int said; if (!said++) VKRED("raw global memory: no staging for the page table (%zu KB)", pn >> 10); }
      g_gm.bufgen_ok = 0; }
    if (left) { static int said; if (!said++) VKRED("raw global memory: %u more memory pools than the table's %d entries; reads through loaded pointers into them give 0 (missing geometry)", left, DMSH_GMEM_MAP_ENTRIES); }
    { static int said; if (!said++) VKLOG("raw global memory: a shader reads or writes through pointers it loaded from memory; the memory pool table has %u ranges (written again when pools change)", n - 1); }
    g_gm.cur = nx; g_gm.pgen = pg; g_gm.bgen = bg; g_gm.entries = n - 1;
    return g_gm.buf[nx];
}
// NXRT_VK_GMEM_ONCE=1: the table is built once a submission, as it commits (vkm_gmem_commit), not again at every pool change: Ocarina's area load built it 122 times
// in one frame (~1 MB each: the entries, the 512 KB first level of the page table, the pages). The table is copied in the submission's upload buffer, which runs
// before any of its draws, so every draw of the submission reads the table as it stands at the commit: the pools of the earlier builds and the ones added since
// (the game frees no pool a submitted draw still reads; it would break on the console too). The buffer is taken for the submission at its first need and filled at
// once with a GPU copy of the table before it (what a build with no staging left gives today), so a commit that does not come through vkm_gmem_commit still finds
// a whole table. Steady frames, 2026-12-05
static int gm_once(void) { static int v = -1; if (v < 0) { const char *e = getenv("NXRT_VK_GMEM_ONCE"); v = e && *e == '1'; if (v) VKLOG("raw global memory: the pool table is built once a submission, at its commit (NXRT_VK_GMEM_ONCE=1)"); } return v; }
VkBuffer vkm_gmem_table(VkDeviceSize *size) {
    *size = GM_TOTAL;
    if (!gm_ready()) return VK_NULL_HANDLE;
    uint32_t pg = atomic_load(&g_pool_gen), bg = atomic_load(&g_bind_gen);
    if (gm_once()) {
        uint64_t vks_cur_seq(void); uint64_t seq = vks_cur_seq();
        if (g_gm.pend && seq && g_gm.pend_seq == seq) return g_gm.buf[g_gm.cur];   // taken for this submission: built at its commit
        if (g_gm.pend) { static int said; if (!said++) VKRED("raw global memory: a submission ended without its pool table build (NXRT_VK_GMEM_ONCE): it had the table before"); g_gm.pend = 0; }
        if (g_gm.cur >= 0 && pg == g_gm.pgen && bg == g_gm.bgen) return g_gm.buf[g_gm.cur];
        VkCommandBuffer up = seq ? vks_upload_cb() : VK_NULL_HANDLE;
        if (!up || g_gm.cur < 0) { VkBuffer b = gm_build((g_gm.cur + 1) % GM_TABLES, pg, bg); return b ? b : g_gm.cur >= 0 ? g_gm.buf[g_gm.cur] : VK_NULL_HANDLE; }   // the first table, or none to take: as before
        int prev = g_gm.cur, nx = (prev + 1) % GM_TABLES;
        VkBufferCopy c = {0, 0, GM_TOTAL}; vkCmdCopyBuffer(up, g_gm.buf[prev], g_gm.buf[nx], 1, &c);
        g_ip.bufgen[nx] = g_ip.bufgen[prev];   // the kept page table's version goes with the copy
        g_gm.cur = nx; g_gm.pend = 1; g_gm.pend_seq = seq;
        return g_gm.buf[nx];
    }
    if (g_gm.cur >= 0 && pg == g_gm.pgen && bg == g_gm.bgen) return g_gm.buf[g_gm.cur];
    VkBuffer b = gm_build((g_gm.cur + 1) % GM_TABLES, pg, bg);
    return b ? b : g_gm.cur >= 0 ? g_gm.buf[g_gm.cur] : VK_NULL_HANDLE;   // outside a submission: the table as it was
}
// The recording thread, as its submission is about to commit (vk_submit.c vks_split / vks_commit, before their lock): the table taken for it is built now
void vkm_gmem_commit(void) {
    if (!g_gm.pend) return;
    uint64_t vks_cur_seq(void); uint64_t seq = vks_cur_seq();
    if (!seq || g_gm.pend_seq != seq) return;   // another thread's commit: not this submission
    g_gm.pend = 0;
    VkCommandBuffer up = vks_upload_cb(); if (!up) return;
    vk_mem_barrier(up, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);   // after the copy of the table before
    uint32_t pg = atomic_load(&g_pool_gen), bg = atomic_load(&g_bind_gen);
    if (!gm_build(g_gm.cur, pg, bg)) { static int said; if (!said++) VKRED("raw global memory: no staging for the pool table at the commit: the submission has the table before (NXRT_VK_GMEM_ONCE)"); }
}
static void gm_log_land(void *arg) {   // the submission that copied the log out has completed: its pages wait for vkm_gmem_log_take
    (void)arg; const uint32_t *w = g_gm.rbmem.map;
    swr_lock_take(&g_gm_lk);
    if (w[0]) g_gm_full = 1;
    for (int i = 1; i < GM_LOG_WORDS; i++) if (w[i]) { int k = 0; while (k < g_gm_npend && g_gm_pend[k] != w[i]) k++; if (k == g_gm_npend && g_gm_npend < GM_LOG_WORDS) g_gm_pend[g_gm_npend++] = w[i]; }
    swr_lock_drop(&g_gm_lk);
}
VkBuffer vkm_gmem_log(VkDeviceSize *size) {
    *size = GM_LOG_WORDS * 4;
    if (!gm_ready()) return VK_NULL_HANDLE;
    VkCommandBuffer up = vks_upload_cb();
    if (up && g_gm.log_frame != g_frame) {   // once a frame, ahead of the frame's first use: last frame's entries out, the log empty
        g_gm.log_frame = g_frame;
        vk_mem_barrier(up, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT);
        if (g_gm.log_used) { VkBufferCopy c = {0, 0, GM_LOG_WORDS * 4}; vkCmdCopyBuffer(up, g_gm.log, g_gm.log_rb, 1, &c); vks_post_fn(gm_log_land, NULL); }
        vkCmdFillBuffer(up, g_gm.log, 0, GM_LOG_WORDS * 4, 0);
        g_gm.log_used = 1;
    }
    return g_gm.log_used ? g_gm.log : VK_NULL_HANDLE;
}
// The guest pages logged and landed since the last call (at most max). *full: a log overflowed, some pages are not in it
int vkm_gmem_log_take(uint64_t *pages, int max, int *full) {
    *full = 0; if (g_gm.state != 1) return 0;
    swr_lock_take(&g_gm_lk);
    int n = g_gm_npend < max ? g_gm_npend : max; for (int i = 0; i < n; i++) pages[i] = g_gm_pend[i];
    g_gm_npend = 0; *full = g_gm_full; g_gm_full = 0;
    swr_lock_drop(&g_gm_lk);
    return n;
}

// ---------- Frames, statistics ----------
void vkm_stats(vkm_stats_t *s) {
    memset(s, 0, sizeof *s);
    swr_lock_take_shared(&g_lk);
    for (int i = 0; i < g_npool; i++) { s->pools++; s->pool_bytes += g_pool[i]->hi - g_pool[i]->lo; s->bound_bytes += g_pool[i]->bound; s->sparse_pools += g_pool[i]->sparse; s->hot_pages += g_pool[i]->hot_n; }
    swr_lock_drop_shared(&g_lk);
    s->up_bytes = atomic_load(&s_up_bytes); s->up_pages = atomic_load(&s_up_pages); s->up_runs = atomic_load(&s_up_runs); s->up_ns = atomic_load(&s_up_ns);
    s->sync_calls = atomic_load(&s_sync); s->staging_bytes = atomic_load(&s_st_bytes); s->staging_overflow = atomic_load(&s_st_ovf); s->staging_waits = atomic_load(&s_st_waits);
    s->writeback_bytes = atomic_load(&s_wb_bytes); s->wb_words = atomic_load(&s_wb_words); s->wb_kept = atomic_load(&s_wb_kept); s->wb_stale = atomic_load(&s_wb_stale); s->wb_merged = atomic_load(&s_wb_merged); s->uncommitted_pages = atomic_load(&s_uncommitted);
    nvn_dirty_stats(&s->faults, &s->preps);
    uint64_t mc, mpg; nvn_dirty_mp_stats(&mc, &mpg, &s->fault_ns);   // the tracker's protection changes (faults and protects)
}

void vkm_note_tex(uint64_t mem, uint64_t len) {   /* a1: a guest address */   // vk_tex.c: an image's storage is guest memory here (its pool is no VRAM candidate: the CPU reads it)
    if (!mem) return;
    swr_lock_take_shared(&g_lk); pool_t_ *p = pool_find((uintptr_t)mem, len ? len : 1); if (p) { p->has_tex = 1; p->cen_tex += len; } swr_lock_drop_shared(&g_lk);
}
// hle_nvn.c: the game is handed a GPU address into the pool at addr (which: 1 the pool's address, 2 a buffer made in it, 4 a texture's address, 8 an event's storage).
// A dormant pool wakes (a28); the census notes it (NXRT_VK_POOL_CENSUS)
void vkm_pool_gpu_addr(uint64_t addr, int which) {
    if (!atomic_load_explicit(&g_dormant_n, memory_order_relaxed) && !g_cen_on) return;
    swr_lock_take_shared(&g_lk); pool_t_ *p = pool_find((uintptr_t)addr, 1);
    if (p && atomic_load_explicit(&p->dormant, memory_order_relaxed)) pool_wake(p, which == 1 ? "its GPU address" : which == 2 ? "a buffer made in it" : which == 4 ? "a texture's GPU address" : "an event's storage");
    if (p && p->cen) { if (!p->cen_fapi) p->cen_fapi = g_cen_frame + 1; p->cen_api |= (uint32_t)which; if (which == 2) p->cen_bufs++; }
    swr_lock_drop_shared(&g_lk);
}
static void pool_census(uint64_t frame) {   // NXRT_VK_POOL_CENSUS=<MB>: every 600 frames, each pool of that size or more: how much of it the GPU side ever asked for as a buffer range
    g_cen_frame = frame;
    if (frame % 600) return;
    swr_lock_take_shared(&g_lk);
    for (int i = 0; i < g_npool; i++) { pool_t_ *p = g_pool[i]; if (!p->cen) continue;
        uint64_t n = (p->size + 65535) >> 16, used = 0, lo = n, hi = 0, used2 = 0;
        for (uint64_t g = 0; g < n; g++) if (p->cen[g]) { used++; if (g < lo) lo = g; hi = g; }
        for (uint64_t g = 0; g < n; g += 32) { int any = 0; for (uint64_t k = g; k < g + 32 && k < n; k++) any |= p->cen[k]; used2 += any ? 32 : 0; }
        VKLOG("pool census frame %llu: %p+%#llx (%llu MB) flags %#x placed %d dormant %d bound %llu MB sparse %d tex %d (%llu MB noted) gpu-wrote %u frames mirror %d api %#x (%u buffers made) frames made/addr/use %llu/%llu/%llu: buffer ranges asked over %llu MB in 64 KB units (%llu MB in 2 MB units), from %llu to %llu MB",
              (unsigned long long)frame, p->key, (unsigned long long)p->size, (unsigned long long)(p->size >> 20), p->nvn_flags, p->placed, (int)atomic_load(&p->dormant), (unsigned long long)(p->bound >> 20), p->sparse, p->has_tex, (unsigned long long)(p->cen_tex >> 20), p->gw_n, p->mstate, p->cen_api, p->cen_bufs, (unsigned long long)p->cen_f0, (unsigned long long)p->cen_fapi, (unsigned long long)p->cen_fuse,
              (unsigned long long)(used >> 4), (unsigned long long)(used2 >> 4), (unsigned long long)(used ? lo >> 4 : 0), (unsigned long long)(used ? (hi + 1) >> 4 : 0)); }
    swr_lock_drop_shared(&g_lk);
}
static void vram_candidates(uint64_t frame) {   // every 600 frames: placed pools the GPU wrote in at least 60 frames, no texture in them, at least 64 KB
    if (frame % 600 || !atomic_load(&s_placed_n)) return;
    char line[4096]; int n = 0, k = 0; uint64_t tot = 0;
    swr_lock_take_shared(&g_lk);
    for (int i = 0; i < g_npool && n < (int)sizeof line - 64; i++) { pool_t_ *p = g_pool[i];
        if (p->placed != 1 || p->has_tex || p->gw_n < 60 || p->size < (64 << 10)) continue;
        n += snprintf(line + n, sizeof line - n, "%s%llx:%x", k ? "," : "", (unsigned long long)p->size, p->nvn_flags & 0xff); k++; tot += p->size; }
    swr_lock_drop_shared(&g_lk);
    if (k) VKLOG("VRAM candidates (GPU-written, no textures): %d pools, %llu MB: NXRT_VK_PLACED_VRAM=4 NXRT_VK_PLACED_VRAM_SIZES=%s", k, (unsigned long long)(tot >> 20), line);
}

// pm_verify N (swrctl set, test only): every N frames, after the GPU has finished everything submitted, each live mirror is read back and compared with
// guest memory page by page. A page that differs is "pending" when the dirty tracker stamped it since its copy (the next use copies it), "hot"/"gpu"/"lazy"
// when the sync rules skip it on purpose, and MISSED otherwise: a CPU write the tracker never saw, or a GPU write into the mirror that never reached guest memory
static struct { VkCommandPool pool; VkCommandBuffer cb; VkFence fence; VkBuffer buf; vk_alloc mem; int bad; } g_pv;
enum { PV_CHUNK = 64u << 20 };
static void pm_verify(uint64_t frame) {
    if (g_pv.bad) return;
    if (!g_pv.pool) {
        VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, g_vk.qfam};
        VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, 0};
        VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, VK_NULL_HANDLE, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, PV_CHUNK, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
        if (vkCreateCommandPool(g_vk.dev, &pci, NULL, &g_pv.pool) || vkCreateFence(g_vk.dev, &fci, NULL, &g_pv.fence)) { g_pv.bad = 1; return; }
        ai.commandPool = g_pv.pool; if (vkAllocateCommandBuffers(g_vk.dev, &ai, &g_pv.cb) || vkCreateBuffer(g_vk.dev, &bci, NULL, &g_pv.buf)) { g_pv.bad = 1; return; }
        VkMemoryRequirements mr; vkGetBufferMemoryRequirements(g_vk.dev, g_pv.buf, &mr);
        if (vk_alloc_mem(&mr, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 0, &g_pv.mem) &&
            vk_alloc_mem(&mr, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0, &g_pv.mem)) { g_pv.bad = 1; return; }
        vkBindBufferMemory(g_vk.dev, g_pv.buf, g_pv.mem.mem, g_pv.mem.off);
    }
    vks_flush(); vks_wait(atomic_load(&g_vk.tl_submitted), 5000000000ull);
    uint64_t pools = 0, pages = 0, diff = 0, pend = 0, hot = 0, gpu = 0, lazy = 0, missed = 0, untracked = 0; int said = 0;
    swr_lock_take_shared(&g_lk);
    for (int i = 0; i < g_npool; i++) {
        pool_t_ *p = g_pool[i];
        if (!PM_LIVE(p) || p->m_full) continue;
        pools++;
        for (uint64_t off = 0; off < p->size; off += PV_CHUNK) {
            uint64_t n = p->size - off < PV_CHUNK ? p->size - off : PV_CHUNK;
            VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL};
            vkResetCommandBuffer(g_pv.cb, 0); vkBeginCommandBuffer(g_pv.cb, &bi);
            vk_mem_barrier(g_pv.cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
            VkBufferCopy c = {off, 0, n}; vkCmdCopyBuffer(g_pv.cb, p->mbuf, g_pv.buf, 1, &c);
            vk_mem_barrier(g_pv.cb, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
            vkEndCommandBuffer(g_pv.cb);
            VkCommandBufferSubmitInfo cbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, NULL, g_pv.cb, 0};
            VkSubmitInfo2 si = {VK_STRUCTURE_TYPE_SUBMIT_INFO_2, NULL, 0, 0, NULL, 1, &cbi, 0, NULL};
            swr_lock_take(&g_vk.qlock); VkSemaphoreSubmitInfo sbw; if (vkm_sb_wait_info(&sbw)) { si.waitSemaphoreInfoCount = 1; si.pWaitSemaphoreInfos = &sbw; } VkResult r = vkQueueSubmit2(g_vk.q, 1, &si, g_pv.fence); swr_lock_drop(&g_vk.qlock);
            if (r || vkWaitForFences(g_vk.dev, 1, &g_pv.fence, VK_TRUE, 5000000000ull)) { g_pv.bad = 1; swr_lock_drop_shared(&g_lk); VKRED("pm_verify: readback failed"); return; }
            vkResetFences(g_vk.dev, 1, &g_pv.fence);
            const uint8_t *m = g_pv.mem.map;
            for (uint64_t o = 0; o < n; o += PAGE) {
                uint64_t pg = (off + o) / PAGE; pages++;
                const uint8_t *g = (const uint8_t *)nxrt_g2h(p->base + off + o);
                if (p->lz && p->lz[pg]) { lazy++; continue; }   // the device's (no CPU access): reading it would fetch it
                if (!memcmp(g, m + o, PAGE)) continue;
                diff++;
                const char *why;
                if (p->lz && p->lz[pg]) { lazy++; why = "lazy"; }
                else if (atomic_load(&p->gpu_pending[pg])) { gpu++; why = "gpu"; }
                else if (p->hot[pg]) { hot++; why = "hot"; }
                else if (!p->up[pg] || !p->span) { untracked++; why = "untracked"; }
                else if (nvn_dirty_since_span(p->span, p->base + off + o, PAGE, p->up[pg])) { pend++; why = "pending"; }
                else { missed++; why = "MISSED"; }
                if (said < 12 && (why[0] == 'M' || why[0] == 'u')) {
                    uint32_t w = 0, nw = 0; for (uint32_t k = 0; k < PAGE / 4; k++) if (((const uint32_t *)g)[k] != ((const uint32_t *)(m + o))[k]) { if (!nw) w = k; nw++; }
                    said++;
                    VKLOG("pm_verify: %s page %#llx (pool %p+%#llx flags %#x, page %llu): %u words differ, first +%#x guest %08x mirror %08x",
                          why, (unsigned long long)(p->base + off + o), p->key, (unsigned long long)p->size, p->nvn_flags, (unsigned long long)pg, nw, w * 4,
                          ((const uint32_t *)g)[w], ((const uint32_t *)(m + o))[w]);
                }
            }
        }
    }
    swr_lock_drop_shared(&g_lk);
    VKLOG("pm_verify frame %llu: %llu mirrored pools, %llu pages, %llu differ: pending %llu, hot %llu, gpu %llu, lazy %llu, untracked %llu, MISSED %llu",
          (unsigned long long)frame, (unsigned long long)pools, (unsigned long long)pages, (unsigned long long)diff, (unsigned long long)pend, (unsigned long long)hot,
          (unsigned long long)gpu, (unsigned long long)lazy, (unsigned long long)untracked, (unsigned long long)missed);
}
void vkm_frame_tick(uint64_t frame) {
    vram_candidates(frame); pool_census(frame);
    static vkm_stats_t prev; static uint64_t prev_frame, t_prev;
    gpu_pending_drain();
    g_frame = frame + 1; g_budget_used = 0; g_seen_on = vkc_int("use_seen", 1);
    if (g_pm >= 0) { int v = vkc_int("placed_mirror", pm_default()); v = (v == 1 || v == 2) && g_vk.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? v : 0;
        if (v != g_pm) {   // the mirrors come back whole: what the GPU and the CPU wrote while it was off is in guest memory
            swr_lock_take(&g_lk); for (int i = 0; i < g_npool; i++) { if (g_pool[i]->mstate > 0) g_pool[i]->m_full = 1; if (v != 2) g_pool[i]->m_written = 0; } swr_lock_drop(&g_lk);
            g_pm = v; atomic_fetch_add(&g_pool_gen, 1); atomic_fetch_add(&g_bind_gen, 1);
            VKLOG("placed memory pools: %s (live)", v == 2 ? "VRAM mirrors for the pools the GPU only reads" : v ? "VRAM mirrors for their buffer uses" : "read in system memory"); } }
    g_pm_i0 = vkc_int("pm_i0", 0); g_pm_i1 = vkc_int("pm_i1", 0);   // startup only in practice (one launch per setting)
    {   int f = vkc_int("pm_flags", 0x24),   /* default 0x24 since 2026-11-24: the pools the GPU only reads; 0 = every pool */ mn = vkc_int("pm_min_kb", 0), mx = vkc_int("pm_max_kb", 0);
        if (f != g_pm_flags || mn != g_pm_min_kb || mx != g_pm_max_kb) {   // the selection changed: mirrors come back whole, tables and remembered buffers again
            swr_lock_take(&g_lk); for (int i = 0; i < g_npool; i++) if (g_pool[i]->mstate > 0) g_pool[i]->m_full = 1; swr_lock_drop(&g_lk);
            g_pm_flags = f; g_pm_min_kb = mn; g_pm_max_kb = mx; atomic_fetch_add(&g_pool_gen, 1); atomic_fetch_add(&g_bind_gen, 1);
            VKLOG("placed VRAM mirrors: selection flags %#x, size %d..%d KB (live)", f, mn, mx); } }
    { int pv = vkc_int("pm_verify", 0); if (pv > 0 && g_pm && frame % (uint64_t)pv == 0) pm_verify(frame); }
    if (frame % HOT_COOL_FRAMES == 0) {   // hot pages cool down: protected again at their next copy; written again, they come back within HOT_STREAK frames
        swr_lock_take_shared(&g_lk);
        for (int i = 0; i < g_npool; i++) { pool_t_ *p = g_pool[i]; for (uint64_t k = 0; k < p->npages; k++) if (p->hot[k]) { p->hot[k] = 0; p->up[k] = 0; p->streak[k] = 0; } p->hot_n = 0; }   // copied (and protected) again at the next sync
        swr_lock_drop_shared(&g_lk);
    }
    if (frame % 60 || frame == prev_frame) return;
    vkm_stats_t s; vkm_stats(&s);
    uint64_t df = frame - prev_frame, now = now_ns(); double secs = t_prev ? (now - t_prev) / 1e9 : 0;
    uint64_t budget = 0, usage = 0; vk_budget(&budget, &usage);
    VKLOG("memory up to frame %llu: %llu pools %.1f MB (backed %.1f MB, %llu sparse); per frame: uploaded %.1f KB in %.1f runs (%.3f ms CPU), %.1f write faults (protection changes %.3f ms), "
          "%.1f host pre-writes, written back %.1f KB (%.0f words changed, %.0f kept for the CPU, %.1f uses while one was on its way, %.0f words sent for them), %.0f MB of uncommitted pool stepped over; hot pages %llu; staging overflow %llu waits %llu; video memory %.0f / %.0f MB%s",
          (unsigned long long)frame, (unsigned long long)s.pools, s.pool_bytes / 1048576.0, s.bound_bytes / 1048576.0, (unsigned long long)s.sparse_pools,
          (s.up_bytes - prev.up_bytes) / 1024.0 / df, (double)(s.up_runs - prev.up_runs) / df, (s.up_ns - prev.up_ns) / 1e6 / df,
          (double)(s.faults - prev.faults) / df, (s.fault_ns - prev.fault_ns) / 1e6 / df, (double)(s.preps - prev.preps) / df,
          (s.writeback_bytes - prev.writeback_bytes) / 1024.0 / df, (double)(s.wb_words - prev.wb_words) / df, (double)(s.wb_kept - prev.wb_kept) / df, (double)(s.wb_stale - prev.wb_stale) / df, (double)(s.wb_merged - prev.wb_merged) / df, (s.uncommitted_pages - prev.uncommitted_pages) * 4096.0 / 1048576.0 / df, (unsigned long long)s.hot_pages, (unsigned long long)s.staging_overflow,
          (unsigned long long)s.staging_waits, usage / 1048576.0, budget / 1048576.0, secs > 0 ? "" : "");
    if (g_use_ph > 0) { static uint64_t pc, pp, pf, pcy; VKLOG("pending counts up to frame %llu, per frame: %.1f calls, %.0f pages, %.0f first (a page copied for its shadow), %.0f kcycles", (unsigned long long)frame, (double)(s_gp_calls - pc) / df, (double)(s_gp_pages - pp) / df, (double)(s_gp_first - pf) / df, (double)(s_gp_cyc - pcy) / df / 1000.0);
      pc = s_gp_calls; pp = s_gp_pages; pf = s_gp_first; pcy = s_gp_cyc; }
    { static uint64_t pset, pin, pskip, pns; uint64_t pages, set, in, skip, ns; vkm_lazy_stats(&pages, &set, &in, &skip, &ns);
      if (set) VKLOG("write-back on demand up to frame %llu: %llu pages are the device's; per frame: %.1f KB not copied back, %.2f pages handed over, %.2f read back for the CPU (%.3f ms waiting)",
                     (unsigned long long)frame, (unsigned long long)pages, (skip - pskip) / 1024.0 / df, (double)(set - pset) / df, (double)(in - pin) / df, (ns - pns) / 1e6 / df);
      pset = set; pin = in; pskip = skip; pns = ns; }
    { static uint64_t pup, pwb, pmg, pst; uint64_t u = atomic_load(&s_pm_up), w = atomic_load(&s_pm_whole), mg = atomic_load(&s_pm_merged), st = atomic_load(&s_pm_stale);
      if (atomic_load(&s_pm_n)) VKLOG("placed VRAM mirrors up to frame %llu: %llu mirrors %llu MB (%llu refused); per frame: %.1f KB copied up, written back %.1f KB whole + %.1f KB by changed words, %.1f CPU-written pages left behind a GPU write in flight",
                                      (unsigned long long)frame, (unsigned long long)atomic_load(&s_pm_n), (unsigned long long)(atomic_load(&s_pm_b) >> 20), (unsigned long long)atomic_load(&s_pm_refused),
                                      (u - pup) / 1024.0 / df, (w - pwb) / 1024.0 / df, (mg - pmg) / 1024.0 / df, (double)(st - pst) / df);
      pup = u; pwb = w; pmg = mg; pst = st; }
    prev = s; prev_frame = frame; t_prev = now;
    { pool_t_ *top[4] = {0}; swr_lock_take_shared(&g_lk);
      for (int i = 0; i < g_npool; i++) { pool_t_ *q = g_pool[i]; for (int k = 0; k < 4; k++) if (!top[k] || q->up_b > top[k]->up_b) { for (int j = 3; j > k; j--) top[j] = top[j - 1]; top[k] = q; break; } }
      for (int k = 0; k < 4; k++) if (top[k] && top[k]->up_b >> 20) VKLOG("  pool %#llx+%llu MB: %llu MB uploaded since the last line (never copied %llu, hot %llu), span %d, %llu hot pages", (unsigned long long)top[k]->lo, (unsigned long long)(top[k]->size >> 20),
          (unsigned long long)(top[k]->up_b >> 20), (unsigned long long)(top[k]->up_never >> 20), (unsigned long long)(top[k]->up_hot >> 20), top[k]->span != NULL, (unsigned long long)top[k]->hot_n);
      for (int i = 0; i < g_npool; i++) g_pool[i]->up_b = g_pool[i]->up_never = g_pool[i]->up_hot = 0;
      swr_lock_drop_shared(&g_lk); }
}

int vkm_init(void) {
    swr_lock_init(&g_st.lk);
    const char *e = getenv("NXRT_VK_UPLOAD_MB"); if (e && atoi(e) > 0) g_budget = (uint64_t)atoi(e) << 20;
    e = getenv("NXRT_VK_SCAN_PAGES"); if (e && atoi(e) > 0) g_scan_pages = (uint64_t)atoi(e);
    VkDeviceSize ring = g_budget < (16u << 20) ? (16u << 20) : g_budget > (256u << 20) ? (256u << 20) : g_budget;
    e = getenv("NXRT_VK_STAGING_MB"); if (e && atoi(e) > 0) ring = (VkDeviceSize)atoi(e) << 20;
    g_usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
              VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
              VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT;
    if (g_vk.f12.bufferDeviceAddress) g_usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    if (g_vk.has.xfb) g_usage |= VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT | VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT;
    if (g_vk.has.cond_render) g_usage |= VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT;
    VkPhysicalDeviceMaintenance4Properties m4 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_4_PROPERTIES};
    VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &m4};
    vkGetPhysicalDeviceProperties2(g_vk.pd, &p2);
    g_max_buffer = m4.maxBufferSize;
    e = getenv("NXRT_VK_MAX_BUFFER_MB");   // test switch: pretend the device's largest buffer is smaller (AMD's 2048, to try its pool windows on another card)
    if (e && atoi(e) > 0 && ((VkDeviceSize)atoi(e) << 20) < g_max_buffer) g_max_buffer = (VkDeviceSize)atoi(e) << 20;
    g_alias = g_vk.has.sparse_aliased && !(getenv("NXRT_VK_NO_ALIAS") && atoi(getenv("NXRT_VK_NO_ALIAS")));
    if (g_vk.has.sparse_buffer) {   // the granule is a whole number of the device's sparse blocks
        VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, VK_BUFFER_CREATE_SPARSE_BINDING_BIT | VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT, GRAN, g_usage, VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
        VkBuffer b; VkMemoryRequirements mr;
        if (vkCreateBuffer(g_vk.dev, &bci, NULL, &b) == VK_SUCCESS) { vkGetBufferMemoryRequirements(g_vk.dev, b, &mr); vkDestroyBuffer(g_vk.dev, b, NULL);
            if (mr.alignment > g_gran) g_gran = mr.alignment; else g_gran = (GRAN + mr.alignment - 1) / mr.alignment * mr.alignment; }
    }
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, ring, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
    if (vkCreateBuffer(g_vk.dev, &bci, NULL, &g_st.buf) != VK_SUCCESS) return -1;
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(g_vk.dev, g_st.buf, &mr);
    if (vk_alloc_mem(&mr, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &g_st.mem)) { VKRED("no host memory for the staging ring"); return -1; }
    vkBindBufferMemory(g_vk.dev, g_st.buf, g_st.mem.mem, g_st.mem.off);
    g_st.map = g_st.mem.map; g_st.size = ring;
    vk_name((uint64_t)g_st.buf, VK_OBJECT_TYPE_BUFFER, "staging ring");
    { void vk_process_memory_cap(void); vk_process_memory_cap(); }
    VKLOG("memory: staging ring %llu MB, upload budget %llu MB a frame, pools %s (granule %llu KB), largest buffer %.0f GB",
          (unsigned long long)(ring >> 20), (unsigned long long)(g_budget >> 20), g_vk.has.sparse_buffer ? "sparse" : "fully backed", (unsigned long long)(g_gran >> 10), g_max_buffer / 1073741824.0);
    return 0;
}

void vkm_shutdown(void) {
    swr_lock_take(&g_lk);
    for (int i = 0; i < g_npool; i++) pool_free(g_pool[i]);
    g_npool = 0;
    swr_lock_drop(&g_lk);
    swr_lock_take(&g_st.lk);
    for (unsigned k = g_st.qt; k != g_st.qh; k++) { unsigned i = k % 4096; if (g_st.q[i].ovf) { vkDestroyBuffer(g_vk.dev, g_st.q[i].ovf, NULL); vk_free_mem(&g_st.q[i].ovf_mem); } }
    g_st.qt = g_st.qh = 0;
    if (g_st.buf) { vkDestroyBuffer(g_vk.dev, g_st.buf, NULL); vk_free_mem(&g_st.mem); g_st.buf = VK_NULL_HANDLE; }
    swr_lock_drop(&g_st.lk);
}
