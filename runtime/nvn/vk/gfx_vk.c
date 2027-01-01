// The Vulkan backend's side of the contract (gfx_backend.h, nvn_obj.h), chosen with nxrt --gfx vulkan (gfx/gfx_ops.h). M5 track B: device, window,
// presentation, memory, textures and the pipeline cache; M5-C: the replay of the command streams (vk_replay.c), the screenshot facility (vk_shot.c).
// Fences, events and counters follow completion (the contract's ordering rule, gfx_backend.h).
#define GFX_BE vk
#include "gfx_rename.h"
#include "guest_addr.h"   // a1: nxrt_g2h / nxrt_h2g
#include "gfx_ops.h"
#include "vk_internal.h"
#include "vk_window.h"
#include "vk_submit.h"
#include "vk_present.h"
#include "vk_mem.h"
#include "vk_tex.h"
#include "vk_fmt.h"
#include "vk_astc.h"
#include "vk_replay.h"
#include "vk_shot.h"
#include "vk_flight.h"
#include "vk_perf.h"
#include "ctl_gfx.h"
#ifdef _WIN32
#include <process.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *nxrt_log_path(void);
_Noreturn void nxrt_die(const char *fmt, ...);
int vkpc_init(void); void vkpc_shutdown(void); void vkpc_stats(uint64_t *created, uint64_t *saves, uint64_t *bytes, uint64_t *loaded);

static swr_once g_once = SWR_ONCE_INIT;
static int g_window, g_sync_all, g_cpu_effects;
static int g_origin_ll = 1;
static uint64_t g_frame;
static _Atomic uint64_t s_fences;

void vkpc_at_exit(void);
// Before a normal exit (window closed, Quit, the game's own exit): screenshots still being written, then the pipelines made since the last save
void gfx_at_exit(void) { static int done; if (done++) return; vks_shot_flush(3000); vkpc_at_exit(); }
static void on_close(void) { VKLOG("window closed: ending the run"); nxrt_logf("window closed by the user"); gfx_at_exit(); swr_exit(0); }
// DM_CTL's renderer commands (host/ctl_gfx.h)
static void ctl_texdump(const char *path) { (void)path; vkr_texdump_next(); VKLOG("DM_CTL texdump: the next frame's images, beside the log (NXRT_VK_TEXDUMP's names)"); }
static void ctl_passdump(long n) { vkr_passdump_next(n); VKLOG("DM_CTL passdump: the next %ld frames, in this log", n); }

static void start(void) {
    const char *e;
    int validation = 0;
    if ((e = getenv("NXRT_VK_VALIDATION"))) validation = atoi(e) != 0;
    int headless = (e = getenv("NXRT_VK_HEADLESS")) && atoi(e);
    // the pipelines-only run: no window, but the device made exactly as the game's (its surface, swapchain and present extensions): the driver's
    // pipeline cache only answers a device made the same way (2026-12-03: made headless, every graphics pipeline was compiled again in the game)
    int pipes_only = (e = getenv("NXRT_PIPELINES_ONLY")) && *e == '1';
    int mode = VKP_FIFO;
    if ((e = getenv("NXRT_VK_PRESENT"))) mode = !strcmp(e, "mailbox") ? VKP_MAILBOX : !strcmp(e, "immediate") ? VKP_IMMEDIATE : VKP_FIFO;
    int w = 1280, h = 720;
    if ((e = getenv("NXRT_VK_WINDOW"))) sscanf(e, "%dx%d", &w, &h);
    // Per use: the replay brings every range it binds up to date. A shader that loads through pointers it read from memory (raw global memory) reaches pools
    // nothing binds, so while such shaders draw, every page the game wrote goes to the device once a frame as well (auto, the default). Ocarina of Time's probe
    // analysis reads its probes that way: their memory was never uploaded, the analysis found nothing, and the game's exposure left the picture white.
    // NXRT_VK_SYNC=all: always; NXRT_VK_SYNC=use: never
    g_sync_all = 2;
    if ((e = getenv("NXRT_VK_SYNC"))) g_sync_all = !strcmp(e, "all") ? 1 : !strcmp(e, "use") ? 0 : 2;
    g_cpu_effects = (e = getenv("NXRT_VK_CPU_EFFECTS")) && atoi(e);
    uint32_t nx = 0; const char *const *ex = NULL;
    if (pipes_only) { ex = vkw_instance_exts(&nx); headless = 0; }
    else if (!headless) {
        if (vkw_open("Pokopia (pokopia-native, Vulkan)", w, h, 0)) nxrt_die("--gfx vulkan: the window could not be opened (see the log)");
        vkw_set_close_handler(on_close);
        if ((e = getenv("NXRT_VK_FULLSCREEN")) && atoi(e)) vkw_request_fullscreen(1);   // scripts/play.ps1 -Fullscreen (F11 / Alt+Enter toggle it)
        ex = vkw_instance_exts(&nx);
        g_window = 1;
    }
    vk_dev_opts dopt = {validation, headless, getenv("NXRT_VK_DEVICE")};
    VKLOG("Vulkan validation: %s%s",validation?"on":"off",validation?"":" (set NXRT_VK_VALIDATION=1 for diagnostics)");
    if (vk_dev_open(&dopt, ex, nx)) nxrt_die("--gfx vulkan: no usable Vulkan 1.3 device (see the log)");
#ifndef _WIN32
    if (g_window) vkw_swapchain_guard();   // before the first thread below uses the device
#endif
    vkperf_init(); vkf_init(); vkf_log_table();
    if (vks_init() || vkpc_init() || vkm_init() || vkt_init() || vka_init(NULL) || vkr_init()) nxrt_die("--gfx vulkan: the backend could not start (see the log)");
    if (g_window && vkp_init(mode)) nxrt_die("--gfx vulkan: no swapchain on the window (see the log)");
    vks_shot_init();
    dm_gfx_ctl = (dm_gfx_ctl_ops){vks_shot_request, ctl_texdump, ctl_passdump};
    VKLOG("backend up: %s; pool sync %s; the NVN command streams are replayed",
          g_window ? "window" : "headless", g_sync_all == 1 ? "every written page each frame within the budget (NXRT_VK_SYNC=all)" : g_sync_all ? "per use, and every written page each frame while shaders load through raw pointers" : "per use (each range as the replay binds it)");
    return;
}
static void up(void) { swr_once_run(&g_once, start); }

// The pipelines-only run (NXRT_PIPELINES_ONLY=1, nvn_hook.c, 2026-12-03 a5 step 2): tools/prepare_game.py starts the game this way before it is played.
// No window and no game: the backend comes up headless and the prewarm (vk_pipe.c) makes every pipeline listed (this device's pipelines.tsv, the seed list
// the game ships) and every compute shader of the cache, into the pipeline cache and the compute list the game reads at start; then it is saved and the run
// ends. Progress on stdout, "pipelines: <k> of <n> ..." every 2 s. A compile that never ends (a driver out of memory: the caller caps it) is marked
// "tried" in the compute list before it starts, so the next run leaves it out, as a game's start does.
int vkpl_prewarm_progress(int *g_done, int *g_total, int *c_done, int *c_total, int *c_listed);
int vkpc_save_now(void); void vkpc_mark_complete(void); void vkpc_mark_flush(void);
void vk_pipelines_only(void) {
    up();
    uint64_t t0 = now_ns(); int last = -1;
    for (;;) {
        int gd, gt, cd, ct, cl; int done = vkpl_prewarm_progress(&gd, &gt, &cd, &ct, &cl);
        int k = gd + (cl ? cd : 0), n = gt + (cl ? ct : 0);
        if (k != last || done) {
            printf("pipelines: %d of %d (graphics %d of %d, compute %s%d of %d), %.0f s\n", k, n, gd, gt, cl ? "" : "listing, ", cd, ct, (now_ns() - t0) / 1e9);
            fflush(stdout); last = k;
        }
        if (done) break;
        swr_sleep_ms(2000);
    }
    vkpc_mark_complete(); int r = vkpc_save_now(); vkpc_mark_flush();   // (the mark: vk_pcache.c; written only if everything made is saved)
    VKLOG("pipelines-only run: done in %.0f s, the pipeline cache saved (%d)", (now_ns() - t0) / 1e9, r);
    printf("pipelines: done in %.0f s\n", (now_ns() - t0) / 1e9); fflush(stdout);
    swr_exit(0);
}

void gfx_init(void) { up(); }
uint64_t vk_game_frame(void) { return g_frame; }
int vk_origin_lower_left(void) { return g_origin_ll; }   // vk_shot.c: GL's bottom-up rows are turned over in screenshots
void gfx_vbuf_stats(uint64_t *resolve, uint64_t *reuse, uint64_t *set, uint64_t *skip, uint64_t *copies, uint64_t *copy_bytes) { *resolve = *reuse = *set = *skip = *copies = *copy_bytes = 0; }
void gfx_set_depth_zero(int on) { vkr_set_depth_zero(on); }
void gfx_set_origin_lower_left(int on) { g_origin_ll = on; vkr_set_origin_lower_left(on); }
void gfx_set_queue_origin_lower_left(int on) { vkr_set_queue_origin_lower_left(on); }
void bf_want_note(const char *key) { (void)key; }

// ---------- Memory pools ----------
void gfx_pool_add(uint64_t mem, uint64_t size) { up(); vkm_pool_add(mem, size); }
void gfx_pool_del(uint64_t mem) { vkm_pool_del(mem); }
void gfx_alias_drop_pool(const void *pool) { vkt_drop_pool(pool); }
int gfx_addr(uint64_t addr, uint64_t len, void **buf, uint64_t *off) {
    VkBuffer b; VkDeviceSize o;
    if (!vkm_addr(addr, len, &b, &o)) return 0;
    if (buf) *buf = (void *)b;
    if (off) *off = o;
    return 1;
}
void gfx_res_snapshot(gfx_res_count *o) {
    memset(o, 0, sizeof *o);
    vkm_stats_t m; vkm_stats(&m); vkt_stats_t t; vkt_stats(&t);
    o->pools = (uint32_t)m.pools; o->pool_adds = m.pools; o->live_tex = (uint32_t)t.images;
}
void gfx_res_counts(uint32_t tick, const char *why) {
    vkm_stats_t m; vkm_stats(&m); vkt_stats_t t; vkt_stats(&t);
    VKLOG("resources at tick %u (%s): %llu pools (%.1f MB, %.1f MB backed), %llu images (%.1f MB), %llu samplers", tick, why ? why : "",
          (unsigned long long)m.pools, m.pool_bytes / 1048576.0, m.bound_bytes / 1048576.0, (unsigned long long)t.images, t.image_bytes / 1048576.0, (unsigned long long)t.samplers);
}

// ---------- Submissions ----------
static sync_t **g_syncs; static int g_nsync, g_csync;   // fences recorded by this submission: they get its value at the commit
void gfx_prepare(void) { up(); }
void gfx_sub_begin(void) { up(); vks_begin(); g_nsync = 0; vkt_in_submission(); vkr_sub_begin(); }
void gfx_queue_activate(uint64_t serial) { vkr_queue_activate(serial); }
void gfx_queue_forget(uint64_t serial) { vkr_queue_forget(serial); }
void gfx_sub_index(const uint64_t *h, int n) { (void)h; (void)n; }
void gfx_exec_rest(const uint64_t *handles, int n) { (void)handles; (void)n; }

void gfx_sub_copy(uint64_t src, uint64_t dst, uint64_t n) {
    if (g_cpu_effects || !vks_cb()) { void dm_guest_write_prepare(void *addr, size_t len);
        if (gfx_addr(src, n, NULL, NULL) && gfx_addr(dst, n, NULL, NULL)) { dm_guest_write_prepare((void *)(uintptr_t)dst, (size_t)n); memmove(nxrt_g2h(dst), nxrt_g2h(src), (size_t)n); }
        return; }
    vkr_copy(src, dst, n);
}
void gfx_sub_fill(uint64_t dst, uint64_t n, uint32_t value) { vkr_fill(dst, n, value); }
void vk_note_fence_sync(sync_t *s) {
    atomic_fetch_add(&s_fences, 1);
    if (g_nsync == g_csync) { g_csync = g_csync ? 2 * g_csync : 32; g_syncs = realloc(g_syncs, (size_t)g_csync * sizeof *g_syncs); }
    g_syncs[g_nsync++] = s;
}
void gfx_sub_event(volatile uint32_t *val, uint32_t mode, uint32_t v) { vks_post_event(val, mode == NVN_EVENT_SIGNAL_MODE_ADD ? 1 : 0, v); }
void gfx_sub_counter(uint64_t addr, uint32_t type) { vks_post_counter(addr, type); }
uint64_t gfx_sub_commit(void) {
    static uint64_t synced_frame = ~0ull;   // once a frame: until the replay asks for ranges as it uses them (vkm_use)
    vkr_sub_end();
    { int vkr_gmem_loads(void);
      if ((g_sync_all == 1 || (g_sync_all == 2 && vkr_gmem_loads())) && synced_frame != g_frame) { synced_frame = g_frame; vkm_sync_all();
          static int said; if (g_sync_all == 2 && !said++) VKLOG("raw global memory: shaders load through pointers they read from memory; from here on every page the game writes goes to the device once a frame (NXRT_VK_SYNC=use: only what is bound)"); } }
    { uint64_t vkm_pm_sync_commit(void); vkm_pm_sync_commit(); }
    uint64_t v = vks_commit();
    for (int i = 0; i < g_nsync; i++) { g_syncs[i]->fence = v; g_syncs[i]->fenced = 1; }
    g_nsync = 0;
    return v;
}
uint64_t gfx_last_fence(void) { return atomic_load(&g_vk.tl_assigned); }
int gfx_wait(uint64_t fence, uint64_t timeout_ns) { return vks_wait(fence, timeout_ns); }
int gfx_wait_acq(uint64_t fence, uint64_t timeout_ns) { return vks_wait(fence, timeout_ns); }
uint64_t gfx_fence_newest(void) { return atomic_load(&g_vk.tl_assigned); }   // diagnostics: nvnSyncWait distance (hle_nvn.c)
uint64_t gfx_fence_done(void) { return atomic_load(&g_vk.tl_done); }
void gfx_finish(void) { if (g_vk.up) vks_finish(); }
void gfx_drain(void) { if (!g_vk.up) return; vkp_flush(); vks_finish(); }
void gfx_xv_window_tex(uint64_t serial) { (void)serial; }

// ---------- The record walk: the replay (vk_replay.c) ----------
void gfx_exec(const uint8_t *handle) { vkr_exec(handle); }

// ---------- Presentation ----------
static void frame_tick(void) {
    uint64_t f = ++g_frame;
    vkm_frame_tick(f); vkt_frame(f); vkr_frame(f); vkf_frame(f);
    if (f % 3000 == 0) {
        uint64_t subs, qsubs, empty, posted; vks_stats(&subs, &qsubs, &empty, &posted);
        uint64_t pc, ps, pb, pl; vkpc_stats(&pc, &ps, &pb, &pl);
        vkr_stats_t r; vkr_stats(&r);
        VKLOG("frame %llu: %llu submissions in %llu queue submits; replayed %llu records: %llu draws (%llu skipped), %llu dispatches, %llu passes, %llu texture copies, %llu copies, "
              "%llu uniform updates, %llu fills, %llu fences; pipeline cache %llu bytes, %llu saves; validation errors %u warnings %u", (unsigned long long)f, (unsigned long long)subs,
              (unsigned long long)qsubs, (unsigned long long)r.records, (unsigned long long)r.draws, (unsigned long long)r.draws_skipped, (unsigned long long)r.dispatches,
              (unsigned long long)r.passes, (unsigned long long)r.tex_copies, (unsigned long long)r.copies, (unsigned long long)r.updates, (unsigned long long)r.fills,
              (unsigned long long)atomic_load(&s_fences), (unsigned long long)pb, (unsigned long long)ps, atomic_load(&g_vk.val_errors), atomic_load(&g_vk.val_warnings));
    }
}
// ---------- The load hold (load_hold, default 1) ----------
// A new area brings dozens to hundreds of graphics pipelines no cache has; they compile on the async threads (vk_pipe.c ap_*) and their draws are skipped
// meanwhile, so the area appeared with objects popping in over a few seconds (Ocarina of Time, Hyrule Field with no caches: ~5 s). Now a frame that skipped
// draws while at least load_hold_min (8) pipelines were still compiling is not shown: the previous picture (the game's fade or load screen) stays while they
// all finish, and the game waits meanwhile (its next frame is translated after them), as at a console load. A pipeline or two mid-play still pops in
// rather than stopping the game. load_hold_ms (8000): the most one load may hold, counted across frames held less than 2 s apart. swrctl set load_hold 0: off
int vkp_ap_pending(void); int vkp_ap_drain(uint64_t max_ns); uint64_t vkp_ap_made(void);
static int load_hold(void) {
    extern int vkc_int(const char *, int);
    static uint64_t last_skips, used_ns, last_ns, held_frames, held_ns_total, loads, last_made;
    vkr_stats_t s; vkr_stats(&s);
    uint64_t d = s.skip_no_pipeline - last_skips; last_skips = s.skip_no_pipeline;
    uint64_t made = vkp_ap_made(), landed = made - last_made; last_made = made;
    if (!d || !vkc_int("load_hold", 1)) return 0;
    int pend = vkp_ap_pending();
    uint64_t t0 = now_ns();
    // within 3 s of a hold: the same load, so any pipeline still compiling holds (frames between holds showed objects missing), and so does a frame whose
    // missing pipelines finished while it was translated (none pending at its present, yet drawn without them: ~1 s of a few skipped draws after a load).
    // A pipeline that failed is never "made", so it cannot keep frames hidden; load_hold_ms bounds the rest
    int in_load = last_ns && t0 - last_ns <= 3000000000ull;
    if (in_load ? !pend && !landed : pend < vkc_int("load_hold_min", 8)) return 0;
    if (!in_load) { used_ns = 0; loads++; }
    uint64_t cap = (uint64_t)vkc_int("load_hold_ms", 8000) * 1000000ull;
    if (used_ns >= cap) return 0;
    int left = vkp_ap_drain(cap - used_ns);
    uint64_t el = now_ns() - t0; used_ns += el; last_ns = now_ns(); held_frames++; held_ns_total += el;
    VKLOG("load hold: frame %llu skipped %llu draws with %d pipelines compiling: not shown, held %.0f ms (%d still compiling; this load %.0f ms, %llu frames held in %llu loads so far)",
          (unsigned long long)g_frame, (unsigned long long)d, pend, el / 1e6, left, used_ns / 1e6, (unsigned long long)held_frames, (unsigned long long)loads);
    return 1;
}
uint64_t gfx_present(const tex_t *t, double period_s, const int crop[4]) {
    up(); frame_tick();
    if (load_hold()) return 0;   // the frame is not shown (ticket 0: a wait on it returns at once)
    { extern int vkc_int(const char *, int); static int left, last; int v = vkc_int("prlog", 0); if (v != last) { last = v; left = v; }
      if (left > 0) { left--; VKLOG("prlog: present frame %llu texture ser%llu, assigned %llu submitted %llu done %llu", (unsigned long long)g_frame, (unsigned long long)(t ? t->serial : 0),
            (unsigned long long)atomic_load(&g_vk.tl_assigned), (unsigned long long)atomic_load(&g_vk.tl_submitted), (unsigned long long)atomic_load(&g_vk.tl_done)); } }
    { extern int vkc_int(const char *, int); int pf = vkc_int("present_finish", 0);   // test: at each present, the GPU finishes what was translated before the next frame is
      if (pf) { if (pf == 2) vks_wait(atomic_load(&g_vk.tl_assigned) > 1 ? atomic_load(&g_vk.tl_assigned) - 1 : 0, UINT64_MAX); else vks_finish(); } }
    if (t && t->serial) vkt_resolve(t);   // a texture presented without being drawn into this run still has an image to show
    vks_shot_present(t, g_frame, crop);
    vkc_start();
    uint64_t tk = vkp_enqueue(t ? t->serial : 0, period_s, atomic_load(&g_vk.tl_assigned), crop, g_origin_ll);
    vkc_gate(g_frame);
    return tk;
}
uint64_t gfx_present_ext(uint64_t serial, double period, void *ev, uint64_t ev_val, const int crop[4]) {
    (void)ev; (void)ev_val;   // external producers (nxnative's Vulkan / GL layers for other games) draw on our queue: its timeline orders them
    up(); frame_tick();
    return vkp_enqueue(serial, period, atomic_load(&g_vk.tl_assigned), crop, 0);
}
void gfx_present_wait(uint64_t ticket) { vkp_wait(ticket); }
void gfx_present_flush(void) { vkp_flush(); }
void gfx_present_test_stall(uint64_t ns) { vkp_set_stall(ns); }
void *gfx_device(void) { up(); return (void *)g_vk.dev; }
void *gfx_device_classic(void) { return gfx_device(); }
uint64_t gfx_ext_tex(void *tex) { (void)tex; static int n; if (!n++) VKLOG("external textures (gfx_ext_tex) are for nxnative's Vulkan / GL layers, which Pokopia does not use"); return 0; }
int gfx_display_hz(void) { return vkw_display_hz(); }
void gfx_set_tex_pool_n(int n) { vkt_set_pool_n(n); }
void gfx_set_frame(uint64_t f) { (void)f; }
void gfx_ub_present(double iv_ms) { (void)iv_ms; }
double gfx_gpu_ms(uint64_t f) { (void)f; return -1; }
void gfx_ab_gpu(uint64_t f, double gpu_ms, double frame_ms) { (void)f; (void)gpu_ms; (void)frame_ms; }
void xv_test_counts(int *dc, int *viol) { *dc = *viol = 0; }
int gfx_gpu_span(uint64_t f, uint64_t *t0, uint64_t *t1) { (void)f; *t0 = *t1 = 0; return 0; }
void gfx_stats(uint64_t *passes, uint64_t *draws) { vkr_stats_t r; vkr_stats(&r); *passes = r.passes; *draws = r.draws; }
void gfx_args_stats(uint64_t *enc, uint64_t *reuse) { *enc = *reuse = 0; }
void gfx_use_stats(uint64_t *call, uint64_t *skip) { *call = *skip = 0; }
uint64_t gfx_ds_omit(void) { return 0; }
uint64_t gfx_drawable_ns_take(void) { return 0; }
void gfx_bw(uint64_t *load, uint64_t *store, uint64_t *full_rw_passes) { *load = *store = *full_rw_passes = 0; }
uint64_t gfx_udc_saved_bytes(void) { return 0; }
int gfx_has_window(void) { return vkw_is_open(); }
int gfx_fps_target(void) { const char *e = getenv("DM_FPS"); int v = e ? atoi(e) : 0; return v == 30 ? 30 : 60; }
int gfx_warm_wait(int timeout_ms) { (void)timeout_ms; return 1; }
// No display link: the recording layer paces the game on its own clock (as with the null backend) and FIFO presentation follows the display
int gfx_link_active(void) { return 0; }
int gfx_link_wait_tick(int vsyncs, uint64_t timeout_ns) { (void)vsyncs; (void)timeout_ns; return 0; }
int gfx_link_wait_ticks(int ticks, uint64_t timeout_ns) { (void)ticks; (void)timeout_ns; return 0; }
int gfx_link_rate(void) { return 0; }
double gfx_presented_time(uint64_t n) { return vkp_presented_time(n); }
int gfx_link_tick(uint64_t n, double *target, double *lead_ms, int *ticks, double *gap_ms) { (void)n; (void)target; (void)lead_ms; (void)ticks; (void)gap_ms; return 0; }
int gfx_link_stalled(void) { return 0; }
int gfx_snap_on(void) { return 0; }
uint64_t gfx_snap_acquire_wait(void) { return 0; }

// ---------- Textures ----------
void gfx_tex_init(const tex_t *t) { vkt_tex_init(t); }
void gfx_tex_release(tex_t *t) { vkt_tex_release(t); }
void gfx_pkg_stats(uint64_t *uploads, uint64_t *reuploads) { vkt_stats_t s; vkt_stats(&s); *uploads = s.uploads; *reuploads = s.reuploads; }
unsigned gfx_cpu_tex_count(void) { vkt_stats_t s; vkt_stats(&s); return (unsigned)s.cpu_written; }
uint64_t gfx_pkg_edge_skips(void) { return 0; }
uint64_t gfx_pkg_miss(void) { return 0; }
uint64_t gfx_upload_ns_take(void) { static uint64_t last; vkt_stats_t s; vkt_stats(&s); uint64_t d = s.upload_ns - last; last = s.upload_ns; return d; }
uint64_t gfx_upload_gpu_ns_take(void) { return 0; }
void gfx_create_stats(uint64_t *lib, uint64_t *pso) { *lib = 0; uint64_t c, s, b, l; vkpc_stats(&c, &s, &b, &l); *pso = c; }
void gfx_read_texels(const tex_t *t, unsigned level, unsigned layer0, const NVNcopyRegion *r, uint8_t *dst, size_t row, size_t img) { vkt_read_texels(t, level, layer0, r, dst, row, img); }
void gfx_reg_tex(int id, const tex_t *t, const view_t *v) { vkt_reg_tex(id, t, v, 0); }
void gfx_reg_tex_gone(int id) { vkt_reg_tex_gone(id); }
void gfx_reg_image(int id, const tex_t *t, const view_t *v) { vkt_reg_tex(id, t, v, 1); }
void gfx_tex_cpu_written(const tex_t *t) { vkt_tex_cpu_written(t); }
int gfx_tex_gpu_owned(uint64_t serial) { return vkt_tex_gpu_owned(serial); }
void gfx_reg_samp(int id, const samp_par *p) { vkt_reg_samp(id, p); }
void gfx_prog_release(prog_t *p) { (void)p; }

#include "gfx_ops_table.h"
