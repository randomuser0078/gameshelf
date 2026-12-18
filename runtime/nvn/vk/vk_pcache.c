// The pipeline cache, persisted incrementally (research/01 lesson 16: a cache written only at exit is never written when the process is terminated).
// A saver thread writes it a few seconds after new pipelines stop arriving, through a temporary file and an atomic replace, so a crash or a kill
// at any moment leaves either the previous file or the new one. The file is checked against this device's pipelineCacheUUID before use.
#include "vk_internal.h"
#ifdef _WIN32
#include <process.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void vkpc_note_created(int n);
int vkpc_save_now(void);

static struct {
    char path[1100], tmp[1100];   // UTF-8 (c3 slice 3a; wide before)
    _Atomic uint64_t created, saved_at_count, last_created_ns, saves, bytes, save_ns, last_save_ns;
    uint64_t loaded;
    swr_thread *thread; swr_event *wake; _Atomic int stop;
    swr_lock lk;
    int quiet_ms, gap_ms;
} g_pc;

// The "complete" mark (a28, the lean prewarm): <cache file>.pwdone holds "done" once a prewarm has made every pipeline it had listed AND the cache
// with them is on disk. NXRT_VK_PREWARM_LEAN=1 (vk_pipe.c) leaves the prewarm out only when the cache loaded at start had its mark: an empty,
// rejected (new driver) or never completed cache gets the prewarm as before (measured 2026-12-14 with empty caches and no prewarm: 1000 to 2000+
// draws skipped while their pipelines compiled, 4 to 8 s of compiles on the spot). A cache that loads empty empties the mark.
static _Atomic int g_pc_mark;   // a prewarm finished in this run: the mark is written once nothing made is unsaved
static int g_pc_complete;       // the cache loaded at start had its mark
static void mark_write(void) {
    if (!g_pc.path[0] || !atomic_load(&g_pc_mark) || atomic_load(&g_pc.created) != atomic_load(&g_pc.saved_at_count)) return;
    if (!atomic_exchange(&g_pc_mark, 0)) return;
    char mp[1200]; snprintf(mp, sizeof mp, "%s.pwdone", g_pc.path);
    FILE *m = swr_fopen(mp, "wb");
    if (m) { fputs("done\n", m); fclose(m); VKLOG("pipeline cache: marked complete (%s): NXRT_VK_PREWARM_LEAN=1 can leave the prewarm out from the next start on", mp); }
}
void vkpc_mark_complete(void) { if (!g_pc.path[0]) return; atomic_store(&g_pc_mark, 1); if (g_pc.wake) swr_event_set(g_pc.wake); }
void vkpc_mark_flush(void) { mark_write(); }   // the pipelines-only run, after its own save
int vkpc_complete(void) { return g_pc_complete; }

static int cache_dir(char *out, size_t n) {
    const char *e = getenv("NXRT_VK_CACHE_DIR");
    if (e && *e) { snprintf(out, n, "%s", e); swr_mkdir(out); return 0; }
    char la[1024]; if (!swr_local_data_dir(la, sizeof la)) return -1;
    snprintf(out, n, "%s" SWR_SEP "pokopia-native", la); swr_mkdir(out);
    snprintf(out, n, "%s" SWR_SEP "pokopia-native" SWR_SEP "vulkan", la); swr_mkdir(out);
    return 0;
}

static unsigned __stdcall saver_main(void *arg) {
    (void)arg;
    swr_thread_name("vk pipeline cache");
    swr_thread_priority(SWR_PRIO_BELOW);
    while (!atomic_load(&g_pc.stop)) {
        swr_event_wait(g_pc.wake, 1000);
        uint64_t c = atomic_load(&g_pc.created), s = atomic_load(&g_pc.saved_at_count);
        if (c != s) {
            if (now_ns() - atomic_load(&g_pc.last_created_ns) < (uint64_t)g_pc.quiet_ms * 1000000ull) continue;   // let a burst of pipelines finish first
            // e8 (2026-12-16): a save holds the driver's cache 65-85 ms for Mario Kart's 355 MB (a pipeline the game needs then waits). Once the
            // prewarm is done (its own progress is still saved as before), the game's new pipelines are saved at most every NXRT_VK_PCACHE_GAP_MS
            // (default 30000, 0 = after every quiet spell as before); the save that completes a finished prewarm goes at once; the save at exit catches the rest
            { int vkp_prewarm_running(void); uint64_t ls = atomic_load(&g_pc.last_save_ns);
              if (g_pc.gap_ms > 0 && !vkp_prewarm_running() && !atomic_load(&g_pc_mark) && ls && now_ns() - ls < (uint64_t)g_pc.gap_ms * 1000000ull) continue; }
            vkpc_save_now();
        }
        mark_write();
    }
    return 0;
}

// Creates g_vk.pcache from the saved file (when it was made by this device and driver) and starts the saver
int vkpc_init(void) {
    swr_lock_init(&g_pc.lk);
    const char *q = getenv("NXRT_VK_PCACHE_QUIET_MS"); g_pc.quiet_ms = q ? atoi(q) : 2000;
    const char *gp = getenv("NXRT_VK_PCACHE_GAP_MS"); g_pc.gap_ms = gp && *gp ? atoi(gp) : 30000;
    char dir[1024];
    void *data = NULL; size_t size = 0;
    if (!cache_dir(dir, sizeof dir)) {
        snprintf(g_pc.path, sizeof g_pc.path, "%s" SWR_SEP "pipelines-%04x-%04x.bin", dir, g_vk.props.vendorID, g_vk.props.deviceID);
        snprintf(g_pc.tmp, sizeof g_pc.tmp, "%s.tmp", g_pc.path);
        FILE *f = swr_fopen(g_pc.path, "rb");
        if (f) {
            fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
            if (n > (long)sizeof(VkPipelineCacheHeaderVersionOne) && (data = malloc((size_t)n)) && fread(data, 1, (size_t)n, f) == (size_t)n) size = (size_t)n;
            else if (n > (long)sizeof(VkPipelineCacheHeaderVersionOne)) {
                // e8 (Lichii 9be47e5824, idea only): a file that is there but could not be read whole (a short read, no memory) is never replaced
                // by this run's smaller cache: the run goes on with an empty one and saves nothing, so the next start can read it again
                VKRED("pipeline cache file %s (%ld bytes) could not be read whole: started empty, and this run will not save over it", g_pc.path, n);
                g_pc.path[0] = 0;
            }
            fclose(f);
            const VkPipelineCacheHeaderVersionOne *h = data;
            if (size && (h->headerVersion != VK_PIPELINE_CACHE_HEADER_VERSION_ONE || h->vendorID != g_vk.props.vendorID || h->deviceID != g_vk.props.deviceID ||
                         memcmp(h->pipelineCacheUUID, g_vk.props.pipelineCacheUUID, VK_UUID_SIZE))) {
                VKLOG("pipeline cache file is from another device or driver: started empty"); size = 0;
            }
        }
    }
    VkPipelineCacheCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, NULL, 0, size, size ? data : NULL};
    VkResult r = vkCreatePipelineCache(g_vk.dev, &ci, NULL, &g_vk.pcache);
    if (r != VK_SUCCESS && size) { ci.initialDataSize = 0; ci.pInitialData = NULL; size = 0; r = vkCreatePipelineCache(g_vk.dev, &ci, NULL, &g_vk.pcache); }
    free(data);
    if (r != VK_SUCCESS) { VKRED("cannot create the pipeline cache (%d)", r); return -1; }
    g_pc.loaded = size;
    if (g_pc.path[0]) {   // the complete mark: counts only with a cache that loaded; emptied with a cache that did not
        char mp[1200]; snprintf(mp, sizeof mp, "%s.pwdone", g_pc.path);
        FILE *m = swr_fopen(mp, "rb");
        if (m) { char b[4] = {0}; g_pc_complete = fread(b, 1, 4, m) == 4 && !memcmp(b, "done", 4) && size; fclose(m);
                 if (!size && (m = swr_fopen(mp, "wb"))) fclose(m); }
    }
    VKLOG("pipeline cache %s: %zu bytes loaded; saved incrementally (%d ms after the last new pipeline; during play at most every %d ms)", g_pc.path[0] ? g_pc.path : "(no folder)", size, g_pc.quiet_ms, g_pc.gap_ms);
    if (!g_pc.path[0]) return 0;
    g_pc.wake = swr_event_make(0, 0);
    atomic_store(&g_pc.stop, 0);
    g_pc.thread = swr_thread_start(saver_main, NULL, 0);
    return 0;
}

void vkpc_note_created(int n) { atomic_fetch_add(&g_pc.created, (uint64_t)n); atomic_store(&g_pc.last_created_ns, now_ns()); }

// Writes the cache now (temporary file, flush, atomic replace); 0 on success
int vkpc_save_now(void) {
    if (!g_vk.pcache || !g_pc.path[0]) return -1;
    uint64_t t0 = now_ns(), td = 0;
    swr_lock_take(&g_pc.lk);
    uint64_t c = atomic_load(&g_pc.created);
    size_t n = 0; void *d = NULL; int ok = 0;
    if (vkGetPipelineCacheData(g_vk.dev, g_vk.pcache, &n, NULL) == VK_SUCCESS && n && (d = malloc(n))) {
        uint64_t t1 = now_ns(); VkResult r = vkGetPipelineCacheData(g_vk.dev, g_vk.pcache, &n, d); td = now_ns() - t1;   // the part that holds the driver's cache
        if (r == VK_SUCCESS) ok = swr_write_replace(g_pc.path, g_pc.tmp, d, n);
    }
    free(d);
    { static int nlog; if (nlog++ < 50) VKLOG("pipeline cache saved: %zu bytes, %.1f ms in the driver, %.1f ms in all", n, td / 1e6, (now_ns() - t0) / 1e6); }   // e8: what a save costs
    if (ok) { atomic_store(&g_pc.saved_at_count, c); atomic_fetch_add(&g_pc.saves, 1); atomic_store(&g_pc.bytes, n); atomic_store(&g_pc.last_save_ns, now_ns()); }
    swr_lock_drop(&g_pc.lk);
    atomic_fetch_add(&g_pc.save_ns, now_ns() - t0);
    return ok ? 0 : -1;
}
uint64_t vkpc_perf_ns(void) { return atomic_load(&g_pc.save_ns); }

// The save at exit (gfx_at_exit, 2026-12-16): vkpc_shutdown below was never called, so a game that quit kept only what the saver thread had
// written; with e8's gap that could be up to 30 s of new pipelines (made again, with a stutter, next time). Normal exits only: a run stopped
// by a signal (a timed check, the memory watchdog) still keeps what was saved last.
void vkpc_at_exit(void) {
    if (atomic_load(&g_pc.created) != atomic_load(&g_pc.saved_at_count)) { int r = vkpc_save_now(); VKLOG("pipeline cache: saved at exit (%s)", r ? "failed" : "ok"); }
    mark_write();
}
void vkpc_shutdown(void) {
    if (g_pc.thread) { atomic_store(&g_pc.stop, 1); swr_event_set(g_pc.wake); swr_thread_join(g_pc.thread, 5000); swr_thread_close(g_pc.thread); g_pc.thread = NULL; swr_event_free(g_pc.wake); }
    if (atomic_load(&g_pc.created) != atomic_load(&g_pc.saved_at_count)) vkpc_save_now();
    mark_write();
    if (g_vk.pcache) vkDestroyPipelineCache(g_vk.dev, g_vk.pcache, NULL);
    g_vk.pcache = VK_NULL_HANDLE;
}

void vkpc_stats(uint64_t *created, uint64_t *saves, uint64_t *bytes, uint64_t *loaded) {
    *created = atomic_load(&g_pc.created); *saves = atomic_load(&g_pc.saves); *bytes = atomic_load(&g_pc.bytes); *loaded = g_pc.loaded;
}
const char *vkpc_path(void) { return g_pc.path; }   // UTF-8
