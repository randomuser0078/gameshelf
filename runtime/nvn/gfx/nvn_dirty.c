// from nxnative dm/gfx/nvn/nvn_dirty.c (MIT, (c) seedds), ported to Win32.
// Write-protect dirty-page tracking for guest memory: pool pages of packaged textures (CPU writes, GPU reads) are set read-only after upload, and as soon as the game writes it faults -> mark dirty, unprotect;
// before use, check the write generation of the covered pages and re-upload if newer than at upload time. NVN semantics: a texture descriptor points to pool memory, and the GPU reads the current content every time
// (measured: the game writes streamed assets into texture storage that is still being sampled, without re-registering).
// Signal handler constraint: the page-fault path uses only atomic operations and mprotect, no allocation, no locks.
// Windows: VirtualProtect in place of mprotect (c3: both through host/swr_mem.h) (the fault path is a vectored exception handler, crash.c), QueryPerformanceCounter in place of mach time, 4 KB pages.
#include "nvn_dirty.h"
#include "guest_addr.h"
#include "dm.h"
#include <stdatomic.h>
#define PROT_READ 1
#define PROT_WRITE 2
uint64_t plat_now_ns(void);   // host/plat.h: monotonic ns on every platform (c3: was QueryPerformanceCounter ticks; async-signal-safe on Linux)
static uint64_t mach_absolute_time(void) { return plat_now_ns(); }
typedef struct { uint64_t numer, denom; } mach_timebase_info_data_t;   // ticks * numer / denom = ns
static void mach_timebase_info(mach_timebase_info_data_t *tb) { tb->numer = 1; tb->denom = 1; }   // ticks are ns
static _Atomic int g_vp_red;
static int mprotect_(void *a, size_t len, int prot) {   // 0 = done
    if (swr_mem_protect(nxrt_g2h((uintptr_t)a), len, prot & PROT_WRITE ? SWR_PROT_RW : SWR_PROT_READ)) return 0;   // a1: ranges are guest addresses
    if (!atomic_exchange(&g_vp_red, 1))
        LOG("[RED] dirty-page tracking: protecting %p+%#zx failed (error %lu): those pages stay writable and count as always written; later failures are not logged",
            a, len, swr_mem_error());
    return -1;
}

// Order of page state and mprotect: the side changing protection first sets the state to BUSY and sets the final state only after mprotect has landed; other threads wait when they see BUSY.
//   set read-only: NONE -> BUSY -> mprotect(read-only) -> PROT; unprotect: PROT -> BUSY -> mprotect(writable) -> NONE.
// Invariant: a page whose state is NONE is always writable, one whose state is PROT is always read-only. Setting read-only used to be "record PROT, then mprotect"; in between, another thread's unprotect-before-write
// (the movie decoder thread writing a frame into texture storage, a disk read into a guest buffer) could set the state back to NONE, then the mprotect landed => the page read-only with state NONE: a game thread writing it got only
// "re-execute" from the fault handler and spun forever; a host system call reading into it saw NONE in prep_write, skipped, and failed with EFAULT (reproduced by t_dirty_race).
// BUSY lasts at most one mprotect (plus a few atomic writes when setting read-only). The wait is capped at BUSY_WAIT_MS and reports red beyond it: in the fault handler it then returns "not our page" so the crash handler reports truthfully
enum { PG_NONE = 0, PG_PROT = 1, PG_BUSY = 2, PG_LAZY = 3 };   // PG_LAZY: not accessible, the device has the page's bytes (write-back on demand, below)
enum { BUSY_WAIT_MS = 2000 };
// Tracked ranges = the memory pools (registered by MemoryPoolInitialize). After a pool is destroyed its live=0 slot is reused; the signal handler scans without locks.
// The table grows in blocks of 1,024 slots, up to 262,144; a block is never moved or freed, so the signal handler reads it without locks. A pool past the end goes untracked: its textures count
// as dirty and are re-uploaded at every use. The table was a fixed 256 slots (Zelda has about 300 pools at the title), then a fixed 4,096, and Breath of the Wild reaches 4,006 pools in its first
// shrine. The scans only cover slots in use, so the capacity itself costs nothing
enum { BLK_SHIFT = 10, BLK = 1 << BLK_SHIFT, NBLK = 256, MAX_RANGE = BLK * NBLK };
// Ranges are rounded to host pages (16 KB) but guest memory pools are only 4 KB aligned: adjacent pools share their first / last pages, so one address can fall in several registered ranges.
// So: "is this texture tracked" looks for a range that holds its whole span; a fault / host pre-write unprotects and stamps every range covering that page; pool destruction identifies its range by the pool's exact start mem.
// (Previously the first range containing the address was always taken: two SMBW ASTC 6x5 textures whose pool's first page is shared with a small preceding pool were judged untracked and re-uploaded on every use, about 6 MB per frame)
typedef struct { uintptr_t base, end, mem; _Atomic uint8_t *state; _Atomic uint64_t *gen; size_t cap; _Atomic int live; } range_t;
static _Atomic(range_t *) g_blk[NBLK];
static inline range_t *rg(int i) { return &atomic_load_explicit(&g_blk[i >> BLK_SHIFT], memory_order_acquire)[i & (BLK - 1)]; }
static _Atomic int g_nr;
static uintptr_t g_pg, g_shift;
static _Atomic uint64_t g_now = 1;
static _Atomic uint64_t g_faults, g_preps;
static _Atomic uint64_t g_adds_total;
static _Atomic int g_live, g_live_peak;   // number of registered pools and peak (for the memory readout line)
void nvn_dirty_stat(int *live, int *peak, int *cap) { *live = atomic_load(&g_live); *peak = atomic_load(&g_live_peak); *cap = MAX_RANGE; }
static _Atomic int g_overflow_logged;
static pthread_mutex_t g_slot_mu = PTHREAD_MUTEX_INITIALIZER;   // Pool creation, retirement and protection serialize descriptor lifetime; the page-fault path does not touch this mutex
static _Atomic uint64_t g_mp_calls, g_mp_pages, g_mp_ticks;   // This module's mprotect: call count, pages covered, time spent (mach timebase, safe in the page-fault path too)
static int mp(uintptr_t a, size_t len, int prot) {
    uint64_t t = mach_absolute_time(); int r = mprotect_((void *)a, len, prot);
    atomic_fetch_add(&g_mp_ticks, mach_absolute_time() - t); atomic_fetch_add(&g_mp_calls, 1); atomic_fetch_add(&g_mp_pages, len >> g_shift);
    return r;
}

static mach_timebase_info_data_t g_tb;   // obtained when the first pool is registered (the fault path only multiplies and divides)
static _Atomic int g_busy_red;
// Wait for this page to leave BUSY. Returns 1 = it has left; 0 = waited past the limit (reported red once). Usable in a signal handler: only atomic reads, mach_absolute_time and sched_yield
static int busy_wait(range_t *r, uintptr_t p) {
    uint64_t t0 = 0;
    for (unsigned n = 1; atomic_load(&r->state[p]) == PG_BUSY; n++) {
        if (n & 0x3ff) continue;
        uint64_t now = mach_absolute_time(); if (!t0) t0 = now;
        if ((now - t0) * g_tb.numer / g_tb.denom > (uint64_t)BUSY_WAIT_MS * 1000000ull) {
            if (!atomic_exchange(&g_busy_red, 1)) LOG("[RED] dirty-page tracking: page %p stuck 'busy' for over %d ms (the thread changing its protection has not finished), no longer waiting", (void *)(r->base + (p << g_shift)), BUSY_WAIT_MS);
            return 0; }
        sched_yield();
    }
    return 1;
}
static int live_at(int i) { return atomic_load_explicit(&rg(i)->live, memory_order_acquire); }
// The registered range that holds all of [a, a+len) (used for a texture's tracking / protection / dirty check)
static range_t *find_span(uintptr_t a, size_t len) {
    int n = atomic_load(&g_nr);
    for (int i = 0; i < n; i++) { range_t *r = rg(i); if (live_at(i) && a >= r->base && a + len <= r->end) return r; }
    return NULL;
}
// ---------- Write-back on demand (not nxnative's: its memory is the game's, a discrete GPU's is not) ----------
// A page the GPU writes and the CPU does not touch need not be copied back to guest memory after every draw. The Vulkan backend (vk_mem.c "Write-back on demand")
// hands such a page over: PROT -> BUSY -> no access -> LAZY. From then on the device's copy is the page, and guest memory is not looked at. The first access by the
// CPU, read or write, by the game or by the host (a fault, or a host write announced through prep_write), brings the device's bytes in: LAZY -> BUSY -> fetch ->
// writable -> copy -> read-only -> PROT, the state of a page that was just uploaded and not written since; a write then faults once more and is stamped as usual.
// The fetch waits for the GPU (a few hundred microseconds to milliseconds), so it runs with the pages BUSY and no lock of this module held.
// Between "writable" and "read-only" another thread could read half-copied bytes or write without a stamp; that is one memcpy long, on a page that faulted this
// instant, and is accepted.
static const void *(*g_lazy_fetch)(uintptr_t addr, size_t len); static void (*g_lazy_done)(uintptr_t addr, size_t len, int fetched);
static _Atomic uint64_t g_lazy_n, g_lazy_ins, g_lazy_last_in; static _Atomic int g_lazy_ever;
enum { LAZY_RUN = 64, LAZY_RUN_MORE = 8192 };   // pages brought in around a fault; when another fault follows within 100 ms (a reader walking the buffer)
void nvn_dirty_lazy_register(const void *(*fetch)(uintptr_t, size_t), void (*done)(uintptr_t, size_t, int)) { g_lazy_fetch = fetch; g_lazy_done = done; }
uint64_t nvn_dirty_lazy_pages(void) { return atomic_load(&g_lazy_n); }
static int prot_raw(uintptr_t a, size_t len, int prot) { return swr_mem_protect(nxrt_g2h(a), len, prot) ? 0 : -1; }   // SWR_PROT_*
// Page p of r is LAZY: it and the LAZY pages around it within [lo, hi) come in (fetch = 0: they only become read-only again, nothing was skipped yet).
// Returns 1 when the page is no longer LAZY (also when another thread brought it in meanwhile)
static int busy_wait(range_t *r, uintptr_t p);
static int lazy_in(range_t *r, uintptr_t p, uintptr_t lo, uintptr_t hi, int fetch) {
    uint8_t st = PG_LAZY;
    if (!atomic_compare_exchange_strong(&r->state[p], &st, PG_BUSY)) return st == PG_BUSY ? busy_wait(r, p) : 1;
    uintptr_t a = p, b = p + 1;
    while (a > lo) { st = PG_LAZY; if (!atomic_compare_exchange_strong(&r->state[a - 1], &st, PG_BUSY)) break; a--; }
    while (b < hi) { st = PG_LAZY; if (!atomic_compare_exchange_strong(&r->state[b], &st, PG_BUSY)) break; b++; }
    uintptr_t addr = r->base + (a << g_shift); size_t len = (b - a) << g_shift;
    const void *src = fetch && g_lazy_fetch ? g_lazy_fetch(addr, len) : NULL;
    if (src) { prot_raw(addr, len, SWR_PROT_RW); memcpy(nxrt_g2h(addr), src, len); }
    if (prot_raw(addr, len, SWR_PROT_READ)) { prot_raw(addr, len, SWR_PROT_RW); for (uintptr_t k = a; k < b; k++) { atomic_store(&r->gen[k], UINT64_MAX); atomic_store(&r->state[k], PG_NONE); } }
    else for (uintptr_t k = a; k < b; k++) atomic_store(&r->state[k], PG_PROT);
    atomic_fetch_sub(&g_lazy_n, b - a);
    if (fetch) { atomic_fetch_add(&g_lazy_ins, b - a); atomic_store(&g_lazy_last_in, mach_absolute_time()); if (g_lazy_done) g_lazy_done(addr, len, src != NULL); }
    return 1;
}
// A write brings in only the page it touches (NXRT_VK_LAZY_WRITE_ONE=1, the default): its bytes are needed under the write, its neighbours are not. The window
// is for a reader walking a buffer. A game that resets a buffer's counter header on the CPU every frame (Ocarina of Time's culling and draw-list buffers, 64 bytes
// before megabytes only the GPU uses) otherwise brought up to 8192 pages back with each write, and they were copied back after every GPU write for 600+ frames
static int lazy_in_fault(range_t *r, uintptr_t p, int is_write) {
    static int one = -1; if (one < 0) { const char *e = getenv("NXRT_VK_LAZY_WRITE_ONE"); one = !e || atoi(e) != 0; }
    if (is_write && one) return lazy_in(r, p, p, p + 1, 1);
    // Reads: the window only for a reader that walks (this fault right after the page the last one brought in ended at, NXRT_VK_LAZY_READAHEAD=0, the default);
    // a lone read (a counter the game reads back) brings in its page. NXRT_VK_LAZY_READAHEAD=1: the window for every read, as before
    static int ra = -1; if (ra < 0) { const char *e = getenv("NXRT_VK_LAZY_READAHEAD"); ra = e && atoi(e) != 0; }
    static _Atomic uintptr_t next_at;
    uintptr_t at = r->base + (p << g_shift);
    if (!ra && atomic_exchange(&next_at, at + ((uintptr_t)1 << g_shift)) != at) return lazy_in(r, p, p, p + 1, 1);
    uint64_t last = atomic_load(&g_lazy_last_in), now = mach_absolute_time();
    uintptr_t np = (r->end - r->base) >> g_shift, w = last && (now - last) * g_tb.numer / g_tb.denom < 100000000ull ? LAZY_RUN_MORE : LAZY_RUN;
    return lazy_in(r, p, p > w ? p - w : 0, p + w < np ? p + w : np, 1);
}
static void stamp_page(range_t *r, uintptr_t p) {
    atomic_store(&r->gen[p], atomic_fetch_add(&g_now, 1) + 1);
    // Publish completion after the generation: a checker may have cached "clean" using the incremented clock before the generation store. Both fault and host-write paths
    // must invalidate that cached clock, as the page stays writable until the next upload protects it again.
    atomic_fetch_add(&g_now, 1);
}
static void unprotect_page(range_t *r, uintptr_t p) {   // The caller has already changed the state from PROT to BUSY
    mp(r->base + (p << g_shift), g_pg, PROT_READ | PROT_WRITE);
    stamp_page(r, p);
    atomic_store(&r->state[p], PG_NONE);
}
// Unprotect one page of a range: if protected, unprotect and stamp it; if another thread is changing its protection, wait for it to finish and look again -- if the other side was setting read-only, the page is PROT after the wait and still has to be unprotected
// (an unprotect-before-write never reaches the fault handler, so it must be done here). Returns 1 = this page is managed by this module; 0 = it is not, or the wait on BUSY timed out
static int release_page(range_t *r, uintptr_t p, _Atomic uint64_t *count) {
    for (;;) {
        uint8_t st = PG_PROT;
        if (atomic_compare_exchange_strong(&r->state[p], &st, PG_BUSY)) { unprotect_page(r, p); if (count) atomic_fetch_add(count, 1); return 1; }
        if (st == PG_LAZY) { lazy_in(r, p, p, p + 1, 1); continue; }   // the device has it: its bytes first, then unprotect
        if (st != PG_BUSY) return atomic_load(&r->gen[p]) != 0;   // already NONE: just unprotected by another thread (the fault happened before the unprotect) -> re-execute; pages never protected are not ours
        if (!busy_wait(r, p)) return 0;
    }
}
// Windows: whether a tracked range has this page protected or is changing it, for the heap's fault hook ahead of on_fault (dm_fault_is_wp)
static int page_wp(void *addr) {
    uintptr_t a = (uintptr_t)addr; int n = atomic_load(&g_nr);
    for (int i = 0; i < n; i++) { range_t *r = rg(i); if (live_at(i) && a >= r->base && a < r->end && atomic_load(&r->state[(a - r->base) >> g_shift]) != PG_NONE) return 1; }
    return 0;
}
// The ranges by address. A host write (prep_write) and a write fault looked at every range: Mario Kart World has 5,200 pools, and each page a GPU write-back changed
// cost one scan over all of them on the thread that completes submissions (about 10 us a page, 4-5 ms a frame: the game's wait for the frame's fence ended that much
// later). g_ri is the live ranges sorted by start, with the largest end so far beside each (ranges overlap: pools share their first and last pages, and a pool can
// lie inside another's memory), rebuilt at the first lookup after a pool came or went. Readers hold g_ri_lk shared; a fault that finds the index stale scans as before
// (no allocation in the fault path). NXRT_DIRTY_INDEX=0: every lookup scans, as before
typedef struct { uintptr_t base, end, maxend; int slot; } ridx_e;
static ridx_e *g_ri; static int g_ri_n, g_ri_cap; static _Atomic int g_ri_stale = 1; static swr_lock g_ri_lk = SWR_LOCK_INIT;
static int g_ri_on = -1;
static int ri_cmp(const void *a, const void *b) { uintptr_t x = ((const ridx_e *)a)->base, y = ((const ridx_e *)b)->base; return x < y ? -1 : x > y; }
static void ri_rebuild(void) {   // the caller holds g_ri_lk exclusively
    int n = atomic_load(&g_nr), k = 0;
    if (n > g_ri_cap) { int cap = n + 1024; ridx_e *t = realloc(g_ri, (size_t)cap * sizeof *t); if (!t) { g_ri_n = -1; return; } g_ri = t; g_ri_cap = cap; }
    for (int i = 0; i < n; i++) if (live_at(i)) { range_t *r = rg(i); g_ri[k].base = r->base; g_ri[k].end = r->end; g_ri[k].slot = i; k++; }
    qsort(g_ri, (size_t)k, sizeof *g_ri, ri_cmp);
    uintptr_t me = 0; for (int i = 0; i < k; i++) { if (g_ri[i].end > me) me = g_ri[i].end; g_ri[i].maxend = me; }
    g_ri_n = k;
}
// 1 with g_ri_lk held shared and the index current; 0: scan every range (the index is off, stale in a fault, or could not be built)
static int ri_enter(int may_build) {
    if (g_ri_on < 0) { const char *e = getenv("NXRT_DIRTY_INDEX"); g_ri_on = !e || atoi(e) != 0; }
    if (!g_ri_on) return 0;
    if (atomic_load(&g_ri_stale)) {
        if (!may_build) return 0;
        swr_lock_take(&g_ri_lk);
        if (atomic_exchange(&g_ri_stale, 0)) ri_rebuild();   // the flag first: a pool added while this runs asks again
        swr_lock_drop(&g_ri_lk);
    }
    swr_lock_take_shared(&g_ri_lk);
    if (g_ri_n < 0 || atomic_load(&g_ri_stale)) { swr_lock_drop_shared(&g_ri_lk); if (g_ri_n < 0) atomic_store(&g_ri_stale, 1); return 0; }
    return 1;
}
// The index of the first entry that starts at or after e: the ranges overlapping [a, e) are below it, down to where the largest end so far is no longer above a
static int ri_upper(uintptr_t e) { int lo = 0, hi = g_ri_n; while (lo < hi) { int m = (lo + hi) / 2; if (g_ri[m].base < e) lo = m + 1; else hi = m; } return lo; }
// A page handed to the device (LAZY) faults on any access. A read fault on a page that is no longer LAZY: another thread brought it in between the fault and here
// (re-execute when the page can be read now), or it is not ours
static int fault_lazy(uintptr_t a, int is_write) {
    int n = atomic_load(&g_nr), seen = 0; range_t *hit = NULL, *busy = NULL;
#define LAZY_LOOK(r) { uint8_t st = atomic_load(&(r)->state[(a - (r)->base) >> g_shift]); seen = 1; if (st == PG_LAZY) hit = (r); else if (st == PG_BUSY) busy = (r); }
    if (ri_enter(0)) {   // looked up under the index's lock, brought in without it (the fetch waits for the GPU)
        for (int i = ri_upper(a + 1) - 1; i >= 0 && g_ri[i].maxend > a; i--) { range_t *r = rg(g_ri[i].slot); if (live_at(g_ri[i].slot) && a >= r->base && a < r->end) LAZY_LOOK(r) }
        swr_lock_drop_shared(&g_ri_lk);
    } else for (int i = 0; i < n; i++) { range_t *r = rg(i); if (live_at(i) && a >= r->base && a < r->end) LAZY_LOOK(r) }
#undef LAZY_LOOK
    if (hit) return lazy_in_fault(hit, (a - hit->base) >> g_shift, is_write);
    if (is_write) return 0;
    if (busy) return busy_wait(busy, (a - busy->base) >> g_shift);
    if (seen) return swr_mem_readable(nxrt_g2h(a));
    return 0;
}
static int on_fault(void *addr, int is_write, void *uc) {
    (void)uc;
    addr = (void *)(uintptr_t)nxrt_h2g(addr);   // a1: the fault is at a host address, the ranges are guest addresses
    if (atomic_load(&g_lazy_ever) && fault_lazy((uintptr_t)addr, is_write)) return 1;
    if (!is_write) return 0;
    uintptr_t a = (uintptr_t)addr; int ours = 0, n = atomic_load(&g_nr);
    if (ri_enter(0)) {
        for (int i = ri_upper(a + 1) - 1; i >= 0 && g_ri[i].maxend > a; i--) { int sl = g_ri[i].slot; range_t *r = rg(sl);
            if (live_at(sl) && a >= r->base && a < r->end) ours |= release_page(r, (a - r->base) >> g_shift, &g_faults); }
        swr_lock_drop_shared(&g_ri_lk);
        return ours;
    }
    for (int i = 0; i < n; i++)   // Every range sharing the page must be released: releasing only one leaves the other range's state at "protected", and later writes no longer fault and are missed
        { range_t *r = rg(i); if (live_at(i) && a >= r->base && a < r->end) ours |= release_page(r, (a - r->base) >> g_shift, &g_faults); }
    return ours;
}
// Unprotect pages p..q of a range with one mprotect per run of protected pages (a host write over a whole texture, e.g. WriteTexels, used to make one system call per 16 KB page:
// Link's Awakening, about 275 a frame). Pages another thread is changing are handled one by one after the run so far is finished, so no BUSY page is held while waiting
static void release_pages(range_t *r, uintptr_t p, uintptr_t q, _Atomic uint64_t *count) {
    uintptr_t run = 0; int open = 0;
    for (uintptr_t i = p; i <= q + 1; i++) {
        uint8_t st = PG_PROT; int took = i <= q && atomic_compare_exchange_strong(&r->state[i], &st, PG_BUSY);
        if (took) { if (!open) { run = i; open = 1; } continue; }
        if (open) {
            mp(r->base + (run << g_shift), (i - run) << g_shift, PROT_READ | PROT_WRITE);
            for (uintptr_t k = run; k < i; k++) { stamp_page(r, k); atomic_store(&r->state[k], PG_NONE); }
            if (count) atomic_fetch_add(count, i - run);
            open = 0;
        }
        if (i <= q && st == PG_LAZY) lazy_in(r, i, i, q + 1, 1);   // the device has it (and what follows, as far as this write goes): its bytes first
        if (i <= q && (st == PG_BUSY || st == PG_LAZY)) release_page(r, i, count);   // another thread is changing it: wait, then unprotect it if it ended up protected
    }
}
static void prep_write(void *addr, size_t len) {
    uintptr_t a = (uintptr_t)addr, e = a + len; int n = atomic_load(&g_nr);
    if (!len) return;
    if (ri_enter(1)) {
        for (int i = ri_upper(e) - 1; i >= 0 && g_ri[i].maxend > a; i--) { int sl = g_ri[i].slot; range_t *r = rg(sl);
            if (!live_at(sl) || e <= r->base || a >= r->end) continue;
            uintptr_t lo = a > r->base ? a : r->base, hi = e < r->end ? e : r->end;
            release_pages(r, (lo - r->base) >> g_shift, (hi - 1 - r->base) >> g_shift, &g_preps); }
        swr_lock_drop_shared(&g_ri_lk);
        return;
    }
    for (int i = 0; i < n; i++) {
        range_t *r = rg(i);
        if (!live_at(i) || e <= r->base || a >= r->end) continue;
        uintptr_t lo = a > r->base ? a : r->base, hi = e < r->end ? e : r->end;
        release_pages(r, (lo - r->base) >> g_shift, (hi - 1 - r->base) >> g_shift, &g_preps);
    }
}

void nvn_dirty_add_range(uint64_t mem, size_t size) {
    static int inited;
    if (!inited) { inited = 1; g_pg = (uintptr_t)getpagesize(); g_shift = (uintptr_t)__builtin_ctzll(g_pg); mach_timebase_info(&g_tb); dm_fault_hook_register(on_fault); dm_guest_write_prep_register(prep_write); dm_fault_wp_register(page_wp); }
    atomic_fetch_add(&g_adds_total, 1);
    nvn_dirty_lazy_in(mem, size, 1);   // a pool laid over pages another pool handed to the device: two device copies again, so guest memory has to hold them
    pthread_mutex_lock(&g_slot_mu);
    int n = atomic_load(&g_nr);
    int slot = -1;
    for (int i = 0; i < n; i++) if (!live_at(i)) { slot = i; break; }
    if (slot < 0) {
        if (n >= MAX_RANGE) {
            int expected = 0;
            if (atomic_compare_exchange_strong(&g_overflow_logged, &expected, 1)) LOG("[RED] dirty-page tracking ranges are full (%d), pool %p not tracked", MAX_RANGE, mem);
            pthread_mutex_unlock(&g_slot_mu); return;
        }
        slot = n;
        if (!atomic_load_explicit(&g_blk[n >> BLK_SHIFT], memory_order_acquire)) {   // published before g_nr counts the slot (the scans read g_nr first)
            range_t *b = calloc(BLK, sizeof *b); if (!b) die("dirty-page tracking range table allocation failed (block %d)", n >> BLK_SHIFT);
            atomic_store_explicit(&g_blk[n >> BLK_SHIFT], b, memory_order_release);
        }
    }
    { int lv = atomic_fetch_add(&g_live, 1) + 1, pk = atomic_load(&g_live_peak); while (lv > pk && !atomic_compare_exchange_weak(&g_live_peak, &pk, lv)) {} }
    range_t *r = rg(slot);
    uintptr_t base = (uintptr_t)mem & ~(g_pg - 1), end = ((uintptr_t)mem + size + g_pg - 1) & ~(g_pg - 1);
    size_t np = (end - base) >> g_shift;
    _Atomic uint8_t *state = r->state;
    _Atomic uint64_t *gen = r->gen;
    if (r->cap < np) {
        state = calloc(np, 1); gen = calloc(np, sizeof *gen);
        if (!state || !gen) die("dirty-page table allocation failed (%zu pages)", np);
        // The old array is not freed: the signal handler may still have a very brief stale reader; leak = 9 bytes per page.
        r->cap = np;
    } else {
        memset((void *)state, 0, np); memset((void *)gen, 0, np * sizeof *gen);
    }
    r->base = base; r->end = end; r->mem = (uintptr_t)mem; r->state = state; r->gen = gen;
    if (slot == n) atomic_store(&g_nr, n + 1);
    atomic_store_explicit(&r->live, 1, memory_order_release);
    atomic_store(&g_ri_stale, 1);
    pthread_mutex_unlock(&g_slot_mu);
}
// Pool destruction: first restore still-protected pages to writable (the pool memory may be reused for something else once returned to the game), then mark invalid
void nvn_dirty_remove_range(uint64_t mem) {
    pthread_mutex_lock(&g_slot_mu);
    range_t *r = NULL; int n = atomic_load(&g_nr);
    for (int i = 0; i < n && !r; i++) if (live_at(i) && rg(i)->mem == (uintptr_t)mem) r = rg(i);   // Match by the pool's exact start: an adjacent pool sharing a page may have the same rounded base
    if (r) { prep_write((void *)r->base, r->end - r->base); atomic_store_explicit(&r->live, 0, memory_order_release); atomic_fetch_sub(&g_live, 1); atomic_store(&g_ri_stale, 1); }
    pthread_mutex_unlock(&g_slot_mu);
}
// Hands the pages of [addr, addr+len) to the device: 1 when every one of them was protected (uploaded, not written since) and no other range shares them
int nvn_dirty_lazy_set(const void *span, uint64_t addr, size_t len) {
    if (!len) return 0;
    pthread_mutex_lock(&g_slot_mu);
    range_t *r = (range_t *)span; uintptr_t a = (uintptr_t)addr, e = a + len; int n = atomic_load(&g_nr);
    if (!r || !atomic_load_explicit(&r->live, memory_order_acquire) || a < r->base || e > r->end) { pthread_mutex_unlock(&g_slot_mu); return 0; }
    for (int i = 0; i < n; i++) { range_t *o = rg(i); if (o != r && live_at(i) && a < o->end && e > o->base) { pthread_mutex_unlock(&g_slot_mu); return 0; } }   // a page two pools share has two device copies
    uintptr_t p = (a - r->base) >> g_shift, q = (e - 1 - r->base) >> g_shift, i;
    for (i = p; i <= q; i++) { uint8_t st = PG_PROT; if (!atomic_compare_exchange_strong(&r->state[i], &st, PG_BUSY)) break; }
    int ok = i > q && !prot_raw(r->base + (p << g_shift), (q - p + 1) << g_shift, SWR_PROT_NONE);
    for (uintptr_t k = p; k < i; k++) atomic_store(&r->state[k], ok ? PG_LAZY : PG_PROT);
    if (ok) { atomic_store(&g_lazy_ever, 1); atomic_fetch_add(&g_lazy_n, q - p + 1); }
    pthread_mutex_unlock(&g_slot_mu);
    return ok;
}
// Every LAZY page of [addr, addr+len), in any range, comes in (fetch = 0: taken back before anything was skipped)
void nvn_dirty_lazy_in(uint64_t addr, size_t len, int fetch) {
    if (!len || !atomic_load(&g_lazy_n)) return;
    uintptr_t a = (uintptr_t)addr, e = a + len; int n = atomic_load(&g_nr);
    for (int i = 0; i < n; i++) { range_t *r = rg(i); if (!live_at(i) || e <= r->base || a >= r->end) continue;
        uintptr_t lo = a > r->base ? a : r->base, hi = e < r->end ? e : r->end, p = (lo - r->base) >> g_shift, q = (hi - 1 - r->base) >> g_shift;
        for (uintptr_t k = p; k <= q; k++) if (atomic_load(&r->state[k]) == PG_LAZY) lazy_in(r, k, k, q + 1, fetch); }
}
void nvn_dirty_lazy_stats(uint64_t *pages, uint64_t *ins) { *pages = atomic_load(&g_lazy_n); *ins = atomic_load(&g_lazy_ins); }
int nvn_dirty_tracked(uint64_t addr, size_t len) {
    return find_span((uintptr_t)addr, len) != NULL;
}
// The tracked range holding [addr, addr+len), as a handle a caller keeps (packaged textures: the scan over every range ran twice per texture lookup). NULL = untracked
const void *nvn_dirty_span(uint64_t addr, size_t len) { return len ? find_span((uintptr_t)addr, len) : NULL; }
// Set read-only: mark the pages BUSY first and mark them PROT only after mprotect has landed (for the order and the invariant see the state notes at the top of the file)
static void protect_(const void *span, uint64_t addr, size_t len);
void nvn_dirty_protect(uint64_t addr, size_t len) { protect_(NULL, addr, len); }
// A pool's upload protects its pages ~700 times a frame: through its kept range handle, not a scan over ~5,000 ranges each time (checked: still live, still covering)
void nvn_dirty_protect_span(const void *span, uint64_t addr, size_t len) { protect_(span, addr, len); }
static void protect_(const void *span, uint64_t addr, size_t len) {
    // Keep this descriptor live through the last mprotect. Retirement restores
    // RW under this same mutex; it must not finish between lookup and PG_BUSY.
    pthread_mutex_lock(&g_slot_mu);
    range_t *r = (range_t *)span;
    if (!r || !len || !atomic_load_explicit(&r->live, memory_order_acquire) || (uintptr_t)addr < r->base || (uintptr_t)addr + len > r->end) r = len ? find_span((uintptr_t)addr, len) : NULL;
    if (!r) { pthread_mutex_unlock(&g_slot_mu); return; }
    uintptr_t a = (uintptr_t)addr, p = (a - r->base) >> g_shift, q = (a + len - 1 - r->base) >> g_shift;
    // Consecutive pages are merged into one mprotect (per-page calls reach thousands per frame on the first upload of large textures; character select page startup frame 5: 4888 calls).
    // Pages already PROT / BUSY break the consecutive run: do not protect again, and do not touch pages another thread is changing.
    // A BUSY page is waited out (the run so far is protected first, so none of ours is BUSY meanwhile) and looked at again: an unprotect in progress leaves the page writable
    // with a generation the caller's stamp may cover, so skipped, its later writes never faulted and the texture stayed stale (MacNativeGames a166602)
    uintptr_t run = 0; int open = 0;
    for (uintptr_t i = p; i <= q + 1; i++) {
        uint8_t st = PG_NONE;
        int took = i <= q && atomic_compare_exchange_strong(&r->state[i], &st, PG_BUSY);
        if (took && !open) { run = i; open = 1; }
        if (!took && open) {
            // Windows can refuse (uncommitted pages): those stay writable and untracked, so they count as always written (UINT64_MAX) rather than silently clean;
            // once a later protect takes, such a page counts as written now and is tracked from there
            if (!mp(r->base + (run << g_shift), (i - run) << g_shift, PROT_READ))
                for (uintptr_t k = run; k < i; k++) {
                    if (atomic_load(&r->gen[k]) == UINT64_MAX) atomic_store(&r->gen[k], atomic_fetch_add(&g_now, 1) + 1);
                    atomic_store(&r->state[k], PG_PROT);
                }
            else for (uintptr_t k = run; k < i; k++) { atomic_store(&r->gen[k], UINT64_MAX); atomic_store(&r->state[k], PG_NONE); }
            open = 0;
        }
        if (!took && i <= q && st == PG_BUSY && busy_wait(r, i)) i--;   // this page again
    }
    pthread_mutex_unlock(&g_slot_mu);
}
uint64_t nvn_dirty_now(void) { return atomic_load(&g_now); }
int nvn_dirty_since_span(const void *span, uint64_t addr, size_t len, uint64_t stamp) {
    if (!len) return 0;
    range_t *r = (range_t *)span; uintptr_t a0 = (uintptr_t)addr;   // the kept handle still holds the span (a slot reused by another pool over the same memory is as good): no scan
    if (!r || !atomic_load_explicit(&r->live, memory_order_acquire) || a0 < r->base || a0 + len > r->end) r = find_span(a0, len);
    if (!r) return 1;   // When untracked, conservatively treat as dirty: better to upload more than to show stale content
    uintptr_t a = (uintptr_t)addr, p = (a - r->base) >> g_shift, q = (a + len - 1 - r->base) >> g_shift;
    for (uintptr_t i = p; i <= q; i++) if (atomic_load(&r->gen[i]) > stamp) return 1;   // The generation of the last write before upload is <= the stamp; any later write must be > the stamp
    return 0;
}
int nvn_dirty_since(uint64_t addr, size_t len, uint64_t stamp) { return nvn_dirty_since_span(NULL, addr, len, stamp); }
void nvn_dirty_slot_stats(int *live, int *used_slots, uint64_t *adds_total) {
    int n = atomic_load(&g_nr), active = 0;
    for (int i = 0; i < n; i++) active += live_at(i) != 0;
    *live = active; *used_slots = n; *adds_total = atomic_load(&g_adds_total);
}
void nvn_dirty_stats(uint64_t *faults, uint64_t *preps) { *faults = atomic_load(&g_faults); *preps = atomic_load(&g_preps); }
void nvn_dirty_mp_stats(uint64_t *calls, uint64_t *pages, uint64_t *ns) {
    static mach_timebase_info_data_t tb; if (!tb.denom) mach_timebase_info(&tb);
    *calls = atomic_load(&g_mp_calls); *pages = atomic_load(&g_mp_pages); *ns = (uint64_t)((double)atomic_load(&g_mp_ticks) * (double)tb.numer / (double)tb.denom);
}
