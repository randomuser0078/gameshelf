// The replay of NVN command streams on Vulkan (vk_replay.h; docs/m5-replay.md). Ported behaviour from nxnative's dm/gfx/nvn/nvn_mtl.m (MIT): the record
// walk (mtl_exec), the binding state and its defaults (state_op, state_reset, per-queue state), what each shader binding takes (encode_args_: uniform
// slots, the driver segments c0 / c2 and their tables, the support buffer, c1, textures through the registered handles), the viewport, scissor and
// winding rules (draw_), clears with their scissor and channel mask (OP_CLEAR_COLOR / OP_CLEAR_DS), copies (copy_b2t / copy_t2b / copy_t2t) with the
// storage mirror of storage-backed textures, counters (occlusion queries summed from reset to report). The Vulkan side is ours: dynamic rendering, one
// descriptor set per stage, extended dynamic state, the pool mirrors of vk_mem.c and the images of vk_tex.c, GENERAL as the resting layout of GPU images.
#include "game_profile.h"
#include "guest_addr.h"   // a1: nxrt_g2h / nxrt_h2g
#include <stdarg.h>
#include "vk_replay.h"
#include "vk_submit.h"
#include "vk_mem.h"
#include "vk_tex.h"
#include "vk_fmt.h"
#include "vk_shader.h"
#include "vk_pipe.h"
#include "vk_hmap.h"
#include "vk_shot.h"
#include "vk_flight.h"
#include "vk_fsr.h"
#include "nxs_rt.h"
#include "nvn_timestamp.h"
#include "clear_vert.h"
#include "aa_fxaa_comp.h"
#include "cs_standin_comp.h"
#include "clear_f_frag.h"
#include "clear_u_frag.h"
#include "clear_i_frag.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void dm_guest_write_prepare(void *addr, size_t len);
int nvn_dpool_base(const void *pool, int tex);   // hle_nvn.c: where a descriptor pool's IDs start in the host table
void vk_note_fence_sync(sync_t *s);              // gfx_vk.c: the sync gets the submission's value at the commit
uint64_t guest_ns(void);
void vkpc_note_created(int n);

#define RED_ONCE(id, ...) do { static int once_##id; if (!once_##id++) VKRED(__VA_ARGS__); } while (0)
// SUPPORT_SIZE: the translator's support buffer (1392 bytes) plus the word nxshader's AbsGuard edit reads as a zero the shader compiler cannot predict (offset 1392;
// the buffer is zero-filled once and never written there, see vkr_init)
enum { SUPPORT_SIZE = 1408, ZERO_SIZE = 65536, ZERO_TAIL = 32, NTEX = 256, MAXB = 192, NQ = 16384 };   // NQ: occlusion queries in flight; Splatoon Raiders measures its ink map with ~1,550 a frame at the first boss (4096 ran out)

static vkr_stats_t g_st;
static uint64_t g_pd_frame, g_pd_last; static int g_pd;   // NXRT_VK_PASSDUMP=<present>[-<present>]: the frames after those presents, pass by pass and draw by draw, in the log
#define PD(...) do { if (g_pd) nxrt_logf("[pd] " __VA_ARGS__); } while (0)
static vkt_image *g_td[1024]; static int g_ntd, g_td_on; static uint64_t g_td_frame;   // NXRT_VK_TEXDUMP=<present>: the images that frame drew into or wrote, as PNG at the next present
static uint64_t g_td_now; static int g_no_tex, g_raw_on; static void td_note(vkt_image *im) { if (!g_td_on || !im || g_no_tex) return; for (int i = 0; i < g_ntd; i++) if (g_td[i] == im) return; if (g_ntd < 1024) g_td[g_ntd++] = im; }
const char *nxrt_log_path(void);
static int g_origin_ll = 1, g_queue_origin_ll = 1, g_depth_zero = 0;
static VkPipeline g_last_pipe;   // the graphics pipeline bound last in this submission

// ---------- Resources that live with a submission: arena chunks, descriptor pools, buffer views (returned at completion) ----------
typedef struct rchunk { VkBuffer buf; vk_alloc mem; VkDeviceSize size, used; struct rchunk *next; } rchunk;
typedef struct rdpool { VkDescriptorPool pool; struct rdpool *next; } rdpool;
typedef struct { rchunk *chunks, *vchunks, *rbchunks; rdpool *pools; VkBufferView *views; int nviews, cviews; int tq; uint32_t rsub; } subres;   // tq: timestamp pair + 1; rsub: the NVN submission it is a part of
static subres g_sub;
// GPU time: a timestamp before and after each submission's replay, read at its completion
enum { NTQ = 256 };
static VkQueryPool g_tqp; static uint32_t g_tq_next; static _Atomic uint64_t g_gpu_ns, g_gpu_subs;
#include "vk_perf.h"
static uint64_t g_perf_cpu;
static rchunk *g_free_chunks, *g_free_vchunks, *g_free_rbchunks; static rdpool *g_free_pools; static swr_lock g_free_lk = SWR_LOCK_INIT;

// ---------- Counter reports: the GPU's own time ----------
// NVN's timestamp reports (TIMESTAMP, TIMESTAMP_TOP) are how a game times its GPU work: the difference of two reports feeds its dynamic resolution and its frame-rate
// controller. Every report of a submission used to get one time, the guest clock when the submission completed, so such a difference read as nothing (or, across
// submissions, as the host's translation time). nxnative's design (docs/reference/frame-rate.md "GPU timestamps per submission segment", "NVN2 timestamps are
// nanoseconds"; MIT, (c) seedds), on Vulkan timestamp queries:
// - each report is stamped where it was recorded: vkCmdWriteTimestamp2 at the top of the pipeline for TIMESTAMP_TOP (the GPU's start), after all commands for the rest;
// - the GPU's clock is brought to the guest clock by the smallest difference seen between a part's end stamp and the guest clock at its completion;
// - the time the GPU sat idle between the parts of one frame (rep_gaps below), waiting for the host to translate the next part, is left out of the reports after
//   it: a console runs a submission's commands back to back, and a dynamic resolution that counted the host's translation as GPU time stepped down for nothing;
// - a Switch 2 program's NVN2 holds nanoseconds in the report, a Switch program's NVN 614.4 MHz ticks (dm_sdk_ounce).
// On with game_dynamic_resolution=auto or 1 (g_opt_drs; the default with this renderer); with 0 the reports stay as they were (vk_submit.c post_run: a clock 256 times slower, the game always at full size).
enum { RQ_PER = 16 };   // stamped reports per part; the ones past that get the part's end
static VkQueryPool g_rqp; static int g_rq_used; static uint32_t g_rep_sub;
// Which idle time is left out. nxnative leaves out the gaps inside one NVN submission. Here a frame is several submissions (Donkey Kong Bananza: 8, on two queues),
// each translated after the one before went to the GPU, and a game that spans its frame with two reports then read its whole frame time as GPU time: Bananza drew
// its scene at its smallest size (2095x1179 of 2880x1620) on a GPU that was two thirds idle. So by default the idle time between all the parts of one frame
// (from present to present) is left out. gamectl set rep_gaps 1 (NXRT_VK_REP_GAPS=1): inside one submission only
static int rep_gaps(void) { static int v = -1; if (v < 0) v = vkc_int("rep_gaps", 2); return v; }
typedef struct { uint64_t addr; uint32_t type, sub; int tq, rq; } rep_post;
static struct { uint32_t sub; int tq, have; uint64_t idle, prev_end, last; int64_t off; } g_rc;   // the completion thread's
uint64_t guest_ns(void); int dm_sdk_ounce(void);
static int tq_times(int tq, uint64_t *t0, uint64_t *t1) {
    uint64_t t[2];
    if (!tq || vkGetQueryPoolResults(g_vk.dev, g_tqp, 2 * (uint32_t)(tq - 1), 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) != VK_SUCCESS || t[1] < t[0]) return 0;
    *t0 = (uint64_t)((double)t[0] * g_vk.props.limits.timestampPeriod); *t1 = (uint64_t)((double)t[1] * g_vk.props.limits.timestampPeriod);
    return 1;
}
static void rep_part(uint32_t sub, int tq, uint64_t t0, uint64_t t1) {   // a part [t0, t1] of NVN submission sub has completed (GPU clock, ns); once per part
    if (g_rc.have && g_rc.sub == sub && g_rc.tq == tq) return;
    if (!g_rc.have || g_rc.sub != sub) g_rc.idle = 0; else if (t0 > g_rc.prev_end) g_rc.idle += t0 - g_rc.prev_end;
    int64_t cand = (int64_t)guest_ns() - (int64_t)t1;   // what a GPU stamp lacks to the guest clock, plus this completion's delay: the smallest is the closest
    g_rc.off = !g_rc.have || cand < g_rc.off + 2000 ? cand : g_rc.off + 2000;   // rises 2 us a part, to follow the two clocks drifting apart
    g_rc.have = 1; g_rc.sub = sub; g_rc.tq = tq; g_rc.prev_end = t1;
}
static void rep_land(void *arg) {
    rep_post *r = arg; uint64_t t0, t1, ns;
    if (tq_times(r->tq, &t0, &t1)) {
        rep_part(r->sub, r->tq, t0, t1);
        uint64_t ts = t1, v;
        if (r->rq >= 0 && vkGetQueryPoolResults(g_vk.dev, g_rqp, (uint32_t)r->rq, 1, sizeof v, &v, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
            ts = (uint64_t)((double)v * g_vk.props.limits.timestampPeriod); if (ts < t0) ts = t0; if (ts > t1) ts = t1; }
        int64_t x = (int64_t)ts + g_rc.off - (int64_t)g_rc.idle; ns = x > 0 ? (uint64_t)x : 0;
    } else ns = guest_ns();
    if (ns < g_rc.last) ns = g_rc.last;
    g_rc.last = ns;
    uint64_t t = dm_sdk_ounce() ? ns : nvn_timestamp_from_ns(ns), rec[2] = {!DM_GAME_RENDER_COND ? t : 0, t};   // as vk_submit.c post_run writes a timestamp's record
    dm_guest_write_prepare((void *)(uintptr_t)r->addr, sizeof rec);
    memcpy((void *)nxrt_g2h(r->addr), rec, sizeof rec);
    free(r);
}
static void subres_done(void *arg) {
    subres *r = arg;
    uint64_t t[2];
    if (r->tq && vkGetQueryPoolResults(g_vk.dev, g_tqp, 2 * (uint32_t)(r->tq - 1), 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && t[1] >= t[0]) {
        atomic_fetch_add(&g_gpu_ns, (uint64_t)((double)(t[1] - t[0]) * g_vk.props.limits.timestampPeriod)); atomic_fetch_add(&g_gpu_subs, 1);
        rep_part(r->rsub, r->tq, (uint64_t)((double)t[0] * g_vk.props.limits.timestampPeriod), (uint64_t)((double)t[1] * g_vk.props.limits.timestampPeriod));
    }
    swr_lock_take(&g_free_lk);
    while (r->chunks) { rchunk *c = r->chunks; r->chunks = c->next; c->next = g_free_chunks; g_free_chunks = c; }
    while (r->vchunks) { rchunk *c = r->vchunks; r->vchunks = c->next; c->next = g_free_vchunks; g_free_vchunks = c; }
    while (r->rbchunks) { rchunk *c = r->rbchunks; r->rbchunks = c->next; c->next = g_free_rbchunks; g_free_rbchunks = c; }
    while (r->pools) { rdpool *p = r->pools; r->pools = p->next; p->next = g_free_pools; g_free_pools = p; }
    swr_lock_drop(&g_free_lk);
    for (int i = 0; i < r->nviews; i++) vkDestroyBufferView(g_vk.dev, r->views[i], NULL);
    free(r->views); free(r);
}
static rchunk *chunk_take(VkDeviceSize need) {
    swr_lock_take(&g_free_lk);
    rchunk **pp = &g_free_chunks; while (*pp && (*pp)->size < need) pp = &(*pp)->next;
    rchunk *c = *pp; if (c) *pp = c->next;
    swr_lock_drop(&g_free_lk);
    if (c) { c->used = 0; return c; }
    c = calloc(1, sizeof *c); c->size = need > (4u << 20) ? need : (4u << 20);
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, c->size, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                              VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
    if (vkCreateBuffer(g_vk.dev, &bci, NULL, &c->buf) != VK_SUCCESS) { free(c); return NULL; }
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(g_vk.dev, c->buf, &mr);
    if (vk_alloc_mem(&mr, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0, &c->mem)) { vkDestroyBuffer(g_vk.dev, c->buf, NULL); free(c); return NULL; }
    vkBindBufferMemory(g_vk.dev, c->buf, c->mem.mem, c->mem.off);
    vk_name((uint64_t)c->buf, VK_OBJECT_TYPE_BUFFER, "replay arena");
    return c;
}
// Host-visible memory the GPU reads in this submission (driver segments, expanded indices, copies of unaligned ranges)
static void *arena(VkDeviceSize n, VkDeviceSize align, VkBuffer *buf, VkDeviceSize *off) {
    if (!align) align = 16;
    rchunk *c = g_sub.chunks;
    if (!c || (c->used + align - 1) / align * align + n > c->size) {
        if (!(c = chunk_take(n))) { RED_ONCE(1, "replay arena: no host memory"); return NULL; }
        c->next = g_sub.chunks; g_sub.chunks = c;
    }
    VkDeviceSize o = (c->used + align - 1) / align * align;
    c->used = o + n; *buf = c->buf; *off = o;
    return (uint8_t *)c->mem.map + o;
}
// Host memory the GPU WRITES in this submission and the CPU reads when it completes (mirror_readback): HOST_CACHED, recycled with the submission like the arena.
// The arena is write-combined (or BAR) memory, fast for the CPU to write and the GPU to read, but CPU reads from it crawl: a 256x256 RGBA16F mirror read back
// from there took 8-10 ms on the completion thread, 4 times a frame in Mario Kart World, and every fence behind it waited (b41, research/b41).
// NXRT_VK_MIRROR_CACHED=0 (gamectl set mirror_cached 0): the arena, as before
static rchunk *rbchunk_take(VkDeviceSize need) {
    swr_lock_take(&g_free_lk);
    rchunk **pp = &g_free_rbchunks; while (*pp && (*pp)->size < need) pp = &(*pp)->next;
    rchunk *c = *pp; if (c) *pp = c->next;
    swr_lock_drop(&g_free_lk);
    if (c) { c->used = 0; return c; }
    c = calloc(1, sizeof *c); if (!c) return NULL; c->size = need > (4u << 20) ? need : (4u << 20);
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, c->size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
    if (vkCreateBuffer(g_vk.dev, &bci, NULL, &c->buf) != VK_SUCCESS) { free(c); return NULL; }
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(g_vk.dev, c->buf, &mr);
    if (vk_alloc_mem(&mr, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 0, &c->mem)) { vkDestroyBuffer(g_vk.dev, c->buf, NULL); free(c); return NULL; }
    vkBindBufferMemory(g_vk.dev, c->buf, c->mem.mem, c->mem.off);
    vk_name((uint64_t)c->buf, VK_OBJECT_TYPE_BUFFER, "replay readback arena");
    return c;
}
static void *rbarena(VkDeviceSize n, VkDeviceSize align, VkBuffer *buf, VkDeviceSize *off) {
    if (!vkc_int("mirror_cached", 1)) return arena(n, align, buf, off);
    if (!align) align = 16;
    rchunk *c = g_sub.rbchunks;
    if (!c || (c->used + align - 1) / align * align + n > c->size) {
        if (!(c = rbchunk_take(n))) { RED_ONCE(2, "replay readback arena: no cached host memory, the plain arena instead"); return arena(n, align, buf, off); }
        c->next = g_sub.rbchunks; g_sub.rbchunks = c;
    }
    VkDeviceSize o = (c->used + align - 1) / align * align;
    c->used = o + n; *buf = c->buf; *off = o;
    return (uint8_t *)c->mem.map + o;
}
// Device-local memory the GPU reads in this submission (vk staging of read-only storage buffers, below): recycled with the submission like the arena
static rchunk *vchunk_take(VkDeviceSize need) {
    swr_lock_take(&g_free_lk);
    rchunk **pp = &g_free_vchunks; while (*pp && (*pp)->size < need) pp = &(*pp)->next;
    rchunk *c = *pp; if (c) *pp = c->next;
    swr_lock_drop(&g_free_lk);
    if (c) { c->used = 0; return c; }
    c = calloc(1, sizeof *c); c->size = need > (16u << 20) ? need : (16u << 20);
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, c->size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
    if (vkCreateBuffer(g_vk.dev, &bci, NULL, &c->buf) != VK_SUCCESS) { free(c); return NULL; }
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(g_vk.dev, c->buf, &mr);
    if (vk_alloc_mem(&mr, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, &c->mem)) { vkDestroyBuffer(g_vk.dev, c->buf, NULL); free(c); return NULL; }
    vkBindBufferMemory(g_vk.dev, c->buf, c->mem.mem, c->mem.off);
    vk_name((uint64_t)c->buf, VK_OBJECT_TYPE_BUFFER, "replay VRAM staging");
    return c;
}
static int varena(VkDeviceSize n, VkDeviceSize align, VkBuffer *buf, VkDeviceSize *off) {
    if (!align) align = 256;
    rchunk *c = g_sub.vchunks;
    if (!c || (c->used + align - 1) / align * align + n > c->size) {
        if (!(c = vchunk_take(n))) return 0;
        c->next = g_sub.vchunks; g_sub.vchunks = c;
    }
    VkDeviceSize o = (c->used + align - 1) / align * align;
    c->used = o + n; *buf = c->buf; *off = o;
    return 1;
}
// NXRT_VK_STAGE_RO (default 4096 KB, 0 off): a compute dispatch's read-only storage buffer up to that size, in a placed pool (guest memory in system RAM),
// is copied into device-local memory first and bound there. The culling dispatches read small tables (c109d8aa: 14.7 + 4 + 80 KB) from every one of their
// 71,000 threads; over PCIe that took 9.7 ms a frame in Hyrule Field, 0.03 ms from VRAM (placed_mirror tests). One barrier per dispatch orders earlier
// GPU writes of the sources before its copies (barrier_all before the dispatch orders the copies before the shader)
static void barrier_all_(VkCommandBuffer cb, int line);
static int g_hide_ord;   // per frame: draws of hidden shaders so far (hide_lo/hide_hi)
static uint64_t g_stage_b, g_stage_n, g_stage_disp; static uint32_t g_stage_lastd; static int g_stage_now;
static int stage_ro_kb(void) { static int v = -1; if (v < 0) { const char *e = getenv("NXRT_VK_STAGE_RO"); v = e && *e ? atoi(e) : 0; } return vkc_int("stage_ro", v); }   // off by default: Hyrule Field 2026-11-22, staged every read-only buffer (147k copies) and c109d8aa stayed 9.6 ms, FPS -0.7: its cost is elsewhere (the 10 MB buffer it writes)
// NXRT_VK_STAGE_RW (KB, default 0 = off; live `swrctl set stage_rw <KB>`): a compute dispatch's WRITTEN storage buffer in a placed pool is copied into VRAM,
// bound there, and copied back into the pool right after the dispatch (the bounce path's copy-back), so the shader's atomics and scattered writes stay on
// the card. Test for c109d8aa's ~10 MB list buffer (cp_s1)
static uint64_t g_stage_rw_n;
static int stage_rw_kb(void) { static int v = -1; if (v < 0) { const char *e = getenv("NXRT_VK_STAGE_RW"); v = e && *e ? atoi(e) : 0; } return vkc_int("stage_rw", v); }
// NXRT_VK_STAGE_RW_SHADERS: comma-separated shader keys (or key prefixes); when set, only those dispatches' written buffers are staged. Staging costs two
// copies of the whole binding, which pays only for a shader that rewrites most of a big buffer (Ocarina: c109d8aa clears and refills ~10 MB, 9.9 -> 1.5 ms;
// staging every written buffer copied ~150 MB each way per frame, +3.5 ms)
static int stage_rw_shader(const char *key) {
    static char list[1024]; static int init;
    if (!init) { const char *e = getenv("NXRT_VK_STAGE_RW_SHADERS"); snprintf(list, sizeof list, "%s", e ? e : ""); init = 1; }
    if (!list[0]) return 1;
    {   // live additions (swrctl set stage_rw_pfx1..4 <first 7 hex digits of a key, as a decimal number>): try one more shader without a restart
        static const char *const sw[4] = {"stage_rw_pfx1", "stage_rw_pfx2", "stage_rw_pfx3", "stage_rw_pfx4"};
        char h[8]; memcpy(h, key, 7); h[7] = 0; long kp = strtol(h, NULL, 16);
        for (int i = 0; i < 4; i++) { int v = vkc_int(sw[i], 0); if (v && v == kp) return 1; } }
    for (const char *p = list; *p; ) { const char *q = strchr(p, ','); size_t n = q ? (size_t)(q - p) : strlen(p); if (n && !strncmp(key, p, n)) return 1; if (!q) break; p = q + 1; }
    return 0;
}
static int stage_ro(VkBuffer src, VkDeviceSize soff, VkDeviceSize n, uint32_t dispatch_id, VkBuffer *dst, VkDeviceSize *doff) {
    VkBuffer b; VkDeviceSize o;
    if (!varena(n, g_vk.props.limits.minStorageBufferOffsetAlignment > 256 ? g_vk.props.limits.minStorageBufferOffsetAlignment : 256, &b, &o)) return 0;
    VkCommandBuffer cb = vks_cb();
    if (g_stage_lastd != dispatch_id) { barrier_all_(cb, __LINE__); g_stage_lastd = dispatch_id; g_stage_disp++; }
    VkBufferCopy c = {soff, o, n}; vkCmdCopyBuffer(cb, src, b, 1, &c);
    g_stage_b += n; g_stage_n++;
    *dst = b; *doff = o; return 1;
}
static VkDescriptorPool dpool_take(void) {
    swr_lock_take(&g_free_lk);
    rdpool *p = g_free_pools; if (p) g_free_pools = p->next;
    swr_lock_drop(&g_free_lk);
    if (p) { vkResetDescriptorPool(g_vk.dev, p->pool, 0); }
    else {
        p = calloc(1, sizeof *p);
        VkDescriptorPoolSize ps[] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 16384}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 8192}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2048},
                                     {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1024}, {VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 1024}, {VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 512},
                                     {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1024}, {VK_DESCRIPTOR_TYPE_SAMPLER, 1024}};
        VkDescriptorPoolCreateInfo ci = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 2048, sizeof ps / sizeof *ps, ps};
        if (vkCreateDescriptorPool(g_vk.dev, &ci, NULL, &p->pool) != VK_SUCCESS) { free(p); return VK_NULL_HANDLE; }
    }
    p->next = g_sub.pools; g_sub.pools = p;
    return p->pool;
}
static VkDescriptorSet dset_alloc(VkDescriptorSetLayout l) {
    VkDescriptorSet s = VK_NULL_HANDLE;
    for (int attempt = 0; attempt < 2; attempt++) {
        VkDescriptorPool p = g_sub.pools && !attempt ? g_sub.pools->pool : dpool_take();
        if (!p) break;
        VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, p, 1, &l};
        if (vkAllocateDescriptorSets(g_vk.dev, &ai, &s) == VK_SUCCESS) { g_st.desc_sets++; return s; }
    }
    RED_ONCE(2, "descriptor sets exhausted"); return VK_NULL_HANDLE;
}
static uint64_t g_n_bview, g_n_ds_set, g_n_ds_skip;   // per-frame counts in the "replay calls" line: buffer views made, dynamic state calls made and skipped (g_ds)
static void view_keep(VkBufferView v) {
    g_n_bview++;
    if (g_sub.nviews == g_sub.cviews) { g_sub.cviews = g_sub.cviews ? 2 * g_sub.cviews : 32; g_sub.views = realloc(g_sub.views, (size_t)g_sub.cviews * sizeof *g_sub.views); }
    g_sub.views[g_sub.nviews++] = v;
}

// ---------- Fixed resources ----------
static struct { VkBuffer zero, sink, support, quads, bounce; vk_alloc zero_m, sink_m, support_m, quads_m, bounce_m; VkSampler samp; VkQueryPool qp; } R0;
// A storage buffer at an offset Vulkan cannot bind (minStorageBufferOffsetAlignment; Metal binds at any 4-byte offset): for a dispatch its bytes are copied into
// an aligned place of R0.bounce, bound there and, when the shader writes it, copied back after the dispatch (M6: a 4-byte counter of a gameplay compute shader)
enum { BOUNCE_SIZE = 1 << 20, BOUNCE_MAX = 64 << 10, SBUF_UNSIZED = 1 << 20 };
static struct { VkBuffer pool, src; VkDeviceSize poff, boff, n; } g_bnc[16]; static int g_nbnc; static VkDeviceSize g_bnc_next;   // src: R0.bounce, or a VRAM arena chunk (stage_rw)
static int mkbuf(VkDeviceSize n, VkBufferUsageFlags u, VkMemoryPropertyFlags want, VkBuffer *b, vk_alloc *m, const char *name) {
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, n, u, VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
    if (vkCreateBuffer(g_vk.dev, &bci, NULL, b) != VK_SUCCESS) return -1;
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(g_vk.dev, *b, &mr);
    if (vk_alloc_mem(&mr, want, 0, m)) return -1;
    vkBindBufferMemory(g_vk.dev, *b, m->mem, m->off);
    vk_name((uint64_t)*b, VK_OBJECT_TYPE_BUFFER, name);
    return 0;
}

// ---------- Binding state (nvn_mtl.m's S and R: per queue, kept across submissions) ----------
typedef struct rs {
    uint64_t serial;
    const prog_t *bst[5]; const prog_t *cprog;
    blend_st blend[8]; color_st color; chmask_st chmask; ms_st ms; poly_st poly; ds_st ds;
    va_st attr[16]; int nattr; vs_st stream[16]; int nstream; NVNbufferRange vbuf[16];
    p_bind_buf ubo[6][16], ssbo[6][16];
    uint8_t push[2][DMSH_PUSH_SIZE];   // NVN2 push constants of the graphics stages and of compute, c[24]
    uint64_t tex[6][NTEX], samp[6][128], img[6][32];
    uint32_t st_vmask[2], st_wmask[2], st_ref[2];
    p_poly_offset po; float vp[16][4]; float dr[2]; int has_vp, depth_clamp, db_on, patch_size; float db[2]; uint8_t vp_sw[16][4];
    float blend_color[4], alpha_ref; int64_t copy_stride, copy_img_stride;
    int tf_on, rast_discard, tex_base, samp_base, render_skip, vis_on;
    uint64_t rc_gpu;   // a render condition evaluated on the GPU (rcg_eval): its flag slot + 1, 0 none
    struct { uint64_t addr, size; } tfb[4];   // BindTransformFeedbackBuffer(s)
    p_prim_restart restart;
    // render targets (the snapshots copied: the record's command memory may be reused after the submission)
    int nrt; tex_t ct[8]; uint8_t has_ct[8]; view_t cview[8]; uint8_t has_cview[8]; tex_t dt; uint8_t has_dt; view_t dview; uint8_t has_dview;
    p_scissor sc; int has_sc;
    struct rs *next;
} rs;
typedef struct { VkCommandBuffer cb; int on; } rcg_scope;   // a conditional rendering block under a GPU render condition (rcg_eval, below)
static int rcg_begin(VkCommandBuffer cb);
static void rcg_scope_end(rcg_scope *r);
static rs *g_states, *S;
static void rs_reset(rs *s) {
    uint64_t serial = s->serial; struct rs *next = s->next;
    memset(s, 0, sizeof *s); s->serial = serial; s->next = next;
    for (int i = 0; i < 8; i++) s->blend[i] = (blend_st){(uint64_t)i, NVN_BLEND_FUNC_ONE, NVN_BLEND_FUNC_ZERO, NVN_BLEND_FUNC_ONE, NVN_BLEND_FUNC_ZERO, NVN_BLEND_EQUATION_ADD, NVN_BLEND_EQUATION_ADD};
    s->color = (color_st){0, NVN_LOGIC_OP_COPY, NVN_ALPHA_FUNC_ALWAYS}; s->chmask.mask = 0xffffffffu;
    s->poly = (poly_st){NVN_FACE_NONE, NVN_FRONT_FACE_CCW, NVN_POLYGON_MODE_FILL, 0};
    s->ds = (ds_st){0, 1, NVN_DEPTH_FUNC_LESS, 0, NVN_STENCIL_FUNC_ALWAYS, NVN_STENCIL_FUNC_ALWAYS, 1, 1, 1, 1, 1, 1};
    s->st_vmask[0] = s->st_vmask[1] = s->st_wmask[0] = s->st_wmask[1] = 0xff; s->dr[1] = 1;
}
static rs *rs_get(uint64_t serial) {
    for (rs *s = g_states; s; s = s->next) if (s->serial == serial) return s;
    rs *s = calloc(1, sizeof *s); s->serial = serial; s->next = g_states; g_states = s; rs_reset(s);
    return s;
}

static void maybe_split(void);
// ---------- Programs: the shader of each NVN stage, cached by program serial ----------
typedef struct { const vks_shader *sh[6]; int done; } progc;
static vk_hmap g_progc = {8};
// a draw or dispatch skipped because a stage of its program has no shader: the program's keys and which of them resolved, once per
// program (64 programs), so a black region can be traced to the shader (the cache, nxs_live.log, the dump)
static void skip_why(const prog_t *p, int stage, const char *what) {
    static uint64_t seen[64]; static int nseen;
    if (!p || nseen >= 64) return;
    for (int i = 0; i < nseen; i++) if (seen[i] == p->serial) return;
    seen[nseen++] = p->serial;
    char b[400]; int o = 0;
    for (unsigned i = 0; i < p->nstage && i < 6 && o < (int)sizeof b - 40; i++) {
        uint8_t k[8]; const nxs_shader *n = NULL; int r = nxs_resolve(p, i, &n);
        if (!prog_key(p, i, k)) { o += snprintf(b + o, sizeof b - o, " [%u] no key", i); continue; }
        o += snprintf(b + o, sizeof b - o, " [%u] %02x%02x%02x%02x%02x%02x%02x%02x %s", i, k[0], k[1], k[2], k[3], k[4], k[5], k[6], k[7],
                      r != 1 ? "not in the cache" : vksh_get(p, i) ? "ready" : "unusable");
    }
    VKRED("%s skipped: program %llu has no shader for stage %d;%s", what, (unsigned long long)p->serial, stage, b);
}
static const vks_shader *prog_stage(const prog_t *p, int stage) {
    if (!p || !p->serial) return NULL;
    progc *c = vk_hm_get(&g_progc, &p->serial);
    if (c && (c->sh[stage] || c->done)) return c->sh[stage];   // done: a stage this program does not have stays NULL, with no second look (a formatted lookup for every draw took 8% of this thread)
    if (!c) { c = calloc(1, sizeof *c); vk_hm_put(&g_progc, &p->serial, c); }
    int got = 0; for (unsigned i = 0; i < p->nstage && i < 6; i++) { const vks_shader *s = vksh_get(p, i); if (s && s->stage >= 0 && s->stage < 6) { c->sh[s->stage] = s; got++; } }
    c->done = got == (int)(p->nstage < 6 ? p->nstage : 6);
    return c->sh[stage];
}

// The program bound for a stage has every shader it holds resolved and none of them is that stage's: it has no such stage. Star Fox binds vertex-only programs
// (depth-only draws, shadows) with the fragment bit in the stage mask; treated as a fragment shader still to come, each such program cost a 3 s wait for the live
// translator and its draws were skipped from then on (40,000 skipped draws, freezes of 3 s in the opening). Drawn with no fragment shader, as the console does
static int prog_lacks(const prog_t *p, int stage) {
    if (!p || !p->serial) return 0;
    prog_stage(p, stage);
    progc *c = vk_hm_get(&g_progc, &p->serial);
    return c && c->done && !c->sh[stage];
}

// ---------- Barriers ----------
// Dispatches in NVN's order (the rule is nxnative's, docs/reference/frame-rate.md "Compute dispatches that wait for each other", MIT; code our own):
// NVN does not order a dispatch after the one before it unless the game calls nvnCommandBufferBarrier in between, so a guest dispatch that directly
// follows another guest dispatch in the same submission, with no game barrier since, gets no barrier of its own. Anything else in between (a pass,
// a copy, a fill, an upload into the command buffer, the host's write-back copies) went through barrier_all, which ends the chain, so the dispatch
// after it is ordered as before. NXRT_VK_DISPATCH_ORDER=full (swrctl set dispatch_order 0): a barrier before every dispatch, as before
static int g_disp_chain; static uint64_t g_disp_seq; static uint32_t g_gbar;   // g_gbar: a game barrier since the last dispatch (bits | 1 << 31)
static uint64_t g_disp_relaxed, g_disp_ordered;
// NXRT_VK_BARRIERS=0 (swrctl set barriers 0): TEST ONLY, the replay's own full barriers are left out (the picture may be wrong): the most that
// barrier work could save
// Draw-pass entry in NVN's order (nxnative docs/reference/frame-rate.md "Draw passes that wait for each other again while images share memory", MIT; code our
// own): a pass that directly follows another pass in the same command buffer, with nothing recorded in between that went through barrier_all (a copy, fill,
// clear, dispatch, upload, wait) and no game barrier since asking for ORDER_PRIMITIVES or ORDER_INDIRECT_DATA, waits for all earlier work only before its
// fragment stages (attachment loads, depth tests, fragment shaders): its vertex, task and mesh work may overlap the pass before, which NVN allows. The game's most
// common barrier, 0x12 (ORDER_FRAGMENTS | INVALIDATE_TEXTURE), asks for no more. NXRT_VK_PASS_BARRIER=0 (swrctl set pass_barrier 0): a full barrier before every pass
static VkCommandBuffer g_pb_cb; static uint32_t g_pbar; static uint64_t g_pb_relaxed, g_pb_full;   // g_pb_cb: the command buffer whose last recorded work was a pass
static int g_pass_entry_line; static int g_ba_line; static uint64_t g_pbr_line[4096], g_pbr_bits, g_pbr_cb;   // why a pass entry was full: the barrier_all line since the last pass, game bits, other cb
#define barrier_all(cb) barrier_all_((cb), __LINE__)
static int g_mip_n;   // indirect mesh draws' counts copied ahead (mesh_ind): valid until the next full barrier
static int g_last_ba;
static void barrier_all_(VkCommandBuffer cb, int line) {
    g_last_ba = line;
    g_disp_chain = 0; g_mip_n = 0; if (g_pb_cb) g_ba_line = line; g_pb_cb = VK_NULL_HANDLE;
    if (!vkc_int("barriers", 1)) return;
    { int sk = vkc_int("barrier_skip_line", 0); if (sk && (sk == line || (sk == -1 && line != g_pass_entry_line))) return; }   // TEST ONLY: one call site's barriers left out (-1: all but pass entries)
    vk_mem_barrier(cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
    g_st.barriers++;
}

// ---------- GPU writes into pools: copied back to guest memory at completion (vkm_gpu_wrote; transfers cannot be recorded inside a pass) ----------
static struct { uint64_t a, n, base; } g_wb[256]; static int g_nwb;
// A range to copy back: one already listed that covers it, or that it follows or precedes without a gap, takes it (Donkey Kong Bananza's 630 terrain chunks a frame
// each write a 64-byte record and a list, laid one after the other in their pools: a copy, two barriers and a landing each)
static const vks_shader *g_cur_sh;
static void wb_add(uint64_t a, uint64_t n) {
    { int lim = vkc_int("wblog", 0); if (lim > 0 && n >= (uint64_t)lim) { static volatile long k; if (k++ < 20000) VKLOG("wblog: add %#llx len %#llx by %s", (unsigned long long)a, (unsigned long long)n, g_cur_sh ? g_cur_sh->key : "?"); } }
    for (int k = g_nwb - 1; k >= 0; k--) { if (g_wb[k].base) continue;
        if (a >= g_wb[k].a && a + n <= g_wb[k].a + g_wb[k].n) return;
        if (a == g_wb[k].a + g_wb[k].n && vkm_room(g_wb[k].a) >= g_wb[k].n + n) { g_wb[k].n += n; g_st.wb_joined++; return; }
        if (a + n == g_wb[k].a && vkm_room(a) >= g_wb[k].n + n) { g_wb[k].a = a; g_wb[k].n += n; g_st.wb_joined++; return; } }
    if (g_nwb < 256) { g_wb[g_nwb].a = a; g_wb[g_nwb].n = n; g_wb[g_nwb].base = 0; g_nwb++; }
}
static void wb_flush(void) { for (int i = 0; i < g_nwb; i++) { if (g_wb[i].base) vkm_gpu_wrote_base(g_wb[i].a, g_wb[i].n, g_wb[i].base); else vkm_gpu_wrote(g_wb[i].a, g_wb[i].n); g_st.writebacks++; } g_nwb = 0; }

// ---------- Occlusion queries: samples counted from a reset to each report, summed on the CPU when the GPU is done (in submission order) ----------
static _Atomic uint8_t g_qbusy[NQ]; static uint32_t g_qnext; static uint64_t g_vis_acc;
typedef struct { int kind; uint32_t q; uint64_t addr; } qpost;   // kind 0 add the result of q, 1 reset, 2 report into addr
static void q_post_run(void *arg) {
    qpost *p = arg;
    if (p->kind == 0) {
        uint64_t v = 0;
        if (vkGetQueryPoolResults(g_vk.dev, R0.qp, p->q, 1, sizeof v, &v, sizeof v, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) g_vis_acc += v;
        atomic_store(&g_qbusy[p->q], 0);
    } else if (p->kind == 1) g_vis_acc = 0;
    else {
        uint64_t rec[2] = {g_vis_acc, nvn_timestamp_from_ns(guest_ns())};
        // test (Splatoon lock-on flicker): occ_force N reports N samples passed instead of the count; occ_log N logs the next N reports (address, count)
        { int f = vkc_int("occ_force", 0); if (f > 0) rec[0] = (uint64_t)f; }
        { static int left = -1; if (left < 0) left = vkc_int("occ_log", 0); if (left > 0) { left--; VKLOG("occ report %#llx = %llu samples", (unsigned long long)p->addr, (unsigned long long)rec[0]); } }
        dm_guest_write_prepare((void *)(uintptr_t)p->addr, sizeof rec);
        memcpy((void *)nxrt_g2h(p->addr), rec, sizeof rec);
    }
    free(p);
}
static void q_post(int kind, uint32_t q, uint64_t addr) { qpost *p = malloc(sizeof *p); p->kind = kind; p->q = q; p->addr = addr; vks_post_fn(q_post_run, p); }
static int q_alloc(void) {
    for (int round = 0; round < 2; round++) {
        for (uint32_t k = 0; k < NQ; k++) { uint32_t q = (g_qnext + k) % NQ; if (!atomic_load(&g_qbusy[q])) { g_qnext = q + 1; atomic_store(&g_qbusy[q], 1); vkResetQueryPool(g_vk.dev, R0.qp, q, 1); return (int)q; } }
        RED_ONCE(3, "all %d occlusion queries in flight", NQ); return -1;
    }
    return -1;
}

// ---------- Render passes (dynamic rendering) ----------
typedef struct {
    int valid, open, ncolor, any; uint32_t loop;   // loop: colour attachments of the open pass in the feedback layout (bit per slot)
    VkImageView cv[8]; vkt_image *ci[8]; VkFormat cf[8]; uint32_t cw[8], ch[8], cnl[8], clv[8], cl0[8];   // clv / cl0: the level and first layer (partial clears)
    struct cz_img *cz[8];   // a block-compressed target's stand-in for this pass (pass_targets), copied into the texture at the pass's end
    VkImageView dv; vkt_image *di; VkFormat df; int hd, hs; uint32_t dw, dh, dnl, dlv, dl0;
    uint32_t w, h; uint8_t samples;
    int query;
    int lim; VkRect2D area;   // lim: the pass covers only area (rp_area), not its whole targets
} pass_t;
static pass_t P = {.query = -1};
static int scissor_rect(uint32_t w, uint32_t h, VkRect2D *r);
static uint64_t g_rp_area_n, g_rp_area_ends;   // passes opened with a render area (rp_area), and those a draw ended for leaving it
static uint32_t mipd(uint32_t s, uint32_t l) { s >>= l; return s ? s : 1; }

// The dump frame's colour targets as they stand when each pass ends (a target the game uses for a moment is something else by the end of the frame):
// <log>.pass-<frame>-<n>-c<slot>-ser<serial>-<format>-<w>x<h>.raw, read with tools/pass_raw.py. Copied in the frame's own command buffer, so its order and timing stay
typedef struct { VkBuffer b; vk_alloc m; uint64_t ser; int n, slot; uint32_t w, h, bytes; const char *fmt; } td_copy;
static td_copy g_tc[256]; static int g_ntc, g_tc_pass, g_id_on, g_id_mode;
static void td_pass_copies(VkCommandBuffer cb) {
    g_tc_pass++;
    for (int i = 0; i < P.ncolor; i++) {
        vkt_image *im = P.ci[i];
        if (!im || g_ntc >= 256 || (im->fi->flags & VKF_COMPRESSED) || P.cw[i] < (g_id_mode ? 2000u : 64u)) continue;
        uint32_t w = P.cw[i], h = P.ch[i], bytes = w * h * im->fi->vbpb;
        VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
        td_copy *c = &g_tc[g_ntc];
        if (vkCreateBuffer(g_vk.dev, &bci, NULL, &c->b) != VK_SUCCESS) continue;
        VkMemoryRequirements mr; vkGetBufferMemoryRequirements(g_vk.dev, c->b, &mr);
        if (vk_alloc_mem(&mr, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 0, &c->m) &&
            vk_alloc_mem(&mr, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0, &c->m)) { vkDestroyBuffer(g_vk.dev, c->b, NULL); continue; }
        vkBindBufferMemory(g_vk.dev, c->b, c->m.mem, c->m.off);
        vk_image_barrier(cb, im->img, im->aspect, im->rest, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
        VkBufferImageCopy rg = {0, 0, 0, {im->aspect, P.clv[i], P.cl0[i], 1}, {0, 0, 0}, {w, h, 1}};
        vkCmdCopyImageToBuffer(cb, im->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, c->b, 1, &rg);
        vk_image_barrier(cb, im->img, im->aspect, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, im->rest, VK_PIPELINE_STAGE_2_COPY_BIT, 0, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT);
        c->ser = im->serial; c->n = g_tc_pass; c->slot = i; c->w = w; c->h = h; c->bytes = bytes; c->fmt = im->fi->name; g_ntc++;
    }
}
static void td_pass_write(uint64_t frame) {
    const char *lp = nxrt_log_path();
    for (int i = 0; i < g_ntc; i++) {
        td_copy *c = &g_tc[i]; char path[1200];
        snprintf(path, sizeof path, "%s.pass-%llu-%04d-c%d-ser%llu-%s-%ux%u.raw", lp && *lp ? lp : "nxrt", (unsigned long long)frame, c->n, c->slot, (unsigned long long)c->ser, c->fmt, c->w, c->h);
        FILE *f = swr_fopen(path, "wb"); if (f) { fwrite(c->m.map, 1, c->bytes, f); fclose(f); }
        vkDestroyBuffer(g_vk.dev, c->b, NULL); vk_free_mem(&c->m);
    }
    g_ntc = 0;
}
static uint64_t g_pv_ps; static uint32_t g_pass_in_frame;
static uint32_t P_index(void) { return g_pass_in_frame; }
// gamectl gputime: one frame timed on the GPU, a timestamp after each pass and dispatch and at each submission's two ends; the log gets totals and the slowest
enum { GT_MAX = 8000 };
typedef struct { char kind; uint32_t w, h; uint64_t draws; char name[40]; } gt_label;
static VkQueryPool g_gtp; static int g_gt_on, g_gt_n; static gt_label g_gtl[GT_MAX]; static _Atomic long g_gt_req; static uint64_t g_gt_at, g_gt_d0; static uint32_t g_gt_w, g_gt_h; static char g_gt_fmt[20], g_gt_fs[18];
void vkr_gputime_next(void) { atomic_store(&g_gt_req, 1); }
static void gt_mark(VkCommandBuffer cb, char kind, uint32_t w, uint32_t h, uint64_t draws, const char *name) {
    if (!g_gt_on || g_gt_n >= GT_MAX || !cb) return;
    gt_label *l = &g_gtl[g_gt_n]; l->kind = kind; l->w = w; l->h = h; l->draws = draws; snprintf(l->name, sizeof l->name, "%s", name ? name : "");
    vkCmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, g_gtp, (uint32_t)g_gt_n); g_gt_n++;
}
static int gt_cmp(const void *a, const void *b) { double x = ((const double *)a)[0], y = ((const double *)b)[0]; return x < y ? 1 : x > y ? -1 : 0; }
static void gt_report(void) {
    static uint64_t t[GT_MAX]; static double o[GT_MAX][2]; int n = g_gt_n; if (n < 2) return;
    if (vkGetQueryPoolResults(g_vk.dev, g_gtp, 0, (uint32_t)n, (size_t)n * 8, t, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) != VK_SUCCESS) { VKLOG("gputime: no results"); return; }
    double per = g_vk.props.limits.timestampPeriod / 1e6, kinds[128] = {0}; int cnt[128] = {0};
    for (int i = 1; i < n; i++) { double ms = (double)(t[i] - t[i - 1]) * per; if (t[i] < t[i - 1]) ms = 0; kinds[(int)g_gtl[i].kind & 127] += ms; cnt[(int)g_gtl[i].kind & 127]++; o[i - 1][0] = ms; o[i - 1][1] = i; }
    VKLOG("gputime: %.2f ms from the first mark to the last; passes %.2f (%d), dispatches %.2f (%d), before each submission's first work (uploads and idle) %.2f (%d), the end of submissions %.2f (%d), before passes (gt_pre) %.2f (%d)",
          (double)(t[n - 1] - t[0]) * per, kinds['p'], cnt['p'], kinds['d'], cnt['d'], kinds['s'], cnt['s'], kinds['e'], cnt['e'], kinds['b'], cnt['b']);
    qsort(o, (size_t)n - 1, sizeof o[0], gt_cmp);
    for (int i = 0; i < n - 1; i++) { const gt_label *l = &g_gtl[(int)o[i][1]]; VKLOG("gputime: %6.2f ms  %c %ux%u %s, %llu draws (mark %d)", o[i][0], l->kind, l->w, l->h, l->name, (unsigned long long)l->draws, (int)o[i][1]); }
}
static void gt_frame(uint64_t frame) {
    if (g_gt_on) { g_gt_on = 0; g_gt_at = frame + 4; }
    if (g_gt_at && frame >= g_gt_at) { g_gt_at = 0; gt_report(); }
    if (atomic_exchange(&g_gt_req, 0)) {
        if (!g_gtp) { VkQueryPoolCreateInfo ci = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0, VK_QUERY_TYPE_TIMESTAMP, GT_MAX, 0}; if (vkCreateQueryPool(g_vk.dev, &ci, NULL, &g_gtp) != VK_SUCCESS) return; }
        vkResetQueryPool(g_vk.dev, g_gtp, 0, GT_MAX); g_gt_n = 0; g_gt_on = 1;
    }
}
// ---------- Drawing into a block-compressed texture ----------
// The console's GPU has no compressed colour targets either: a game that fills a compressed texture on the GPU attaches it through a view in a format whose
// texel is one block (8 bytes for BC1 / BC4, 16 for the others) and its shader writes the blocks' bits. Ocarina of Time builds a 64x64x64 BC4 volume that way as
// its first scene loads (its materials and fog sample it); those draws were lost and the volume held what its storage did. Vulkan can copy between a compressed
// image and an uncompressed one whose texel is a block, so the pass draws into a stand-in of the block grid's size and the stand-in is copied into the
// texture's level when the pass ends. What the level held before is not loaded into the stand-in (a draw that covers part of it loses the rest of that pass's area)
typedef struct cz_img { VkImage img; vk_alloc mem; VkImageView view; VkFormat fmt; uint32_t w, h, n; } cz_img;
// One stand-in per block-grid size and format, kept for the run. 8 were too few: Splatoon Raiders fills a 128x128 BC4 texture's 8 levels (6 sizes) at boot, then
// its runtime-built 1370x1675 BC3 decal atlas level by level (9 sizes); every level past the 8th size was lost, its blocks zero, and decals seen at a distance
// or an angle came out grey or garbled
#define CZ_MAX 64
static cz_img g_czc[CZ_MAX]; static int g_nczc;
static cz_img *cz_get(VkFormat f, uint32_t w, uint32_t h, uint32_t n) {
    for (int i = 0; i < g_nczc; i++) if (g_czc[i].fmt == f && g_czc[i].w == w && g_czc[i].h == h && g_czc[i].n == n) return &g_czc[i];
    if (g_nczc == CZ_MAX) return NULL;
    cz_img *z = &g_czc[g_nczc];
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, f, {w, h, 1}, 1, n, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL,
                            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED};
    if (vkCreateImage(g_vk.dev, &ci, NULL, &z->img) != VK_SUCCESS) return NULL;
    VkMemoryRequirements mr; vkGetImageMemoryRequirements(g_vk.dev, z->img, &mr);
    if (vk_alloc_mem(&mr, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, &z->mem)) { vkDestroyImage(g_vk.dev, z->img, NULL); return NULL; }
    vkBindImageMemory(g_vk.dev, z->img, z->mem.mem, z->mem.off);
    VkImageViewCreateInfo vci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, z->img, n > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D, f, {0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, n}};
    if (vkCreateImageView(g_vk.dev, &vci, NULL, &z->view) != VK_SUCCESS) return NULL;
    vk_image_barrier(vks_cb(), z->img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
    z->fmt = f; z->w = w; z->h = h; z->n = n; g_nczc++;
    return z;
}
static VkImageLayout xfer_in(VkCommandBuffer cb, vkt_image *im, int dst);
static void xfer_out(VkCommandBuffer cb, vkt_image *im, VkImageLayout l);
static void cz_land(VkCommandBuffer cb) {   // after the pass: each stand-in into its texture
    for (int i = 0; i < P.ncolor; i++) { cz_img *z = P.cz[i]; vkt_image *im = P.ci[i]; if (!z || !im) continue;
        barrier_all(cb);
        VkImageLayout ld = xfer_in(cb, im, 1); int is3d = im->vtype == VK_IMAGE_VIEW_TYPE_3D;
        for (uint32_t k = 0; k < z->n; k++) {
            VkImageCopy c = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, k, 1}, {0, 0, 0}, {VK_IMAGE_ASPECT_COLOR_BIT, P.clv[i], is3d ? 0 : P.cl0[i] + k, 1}, {0, 0, is3d ? (int32_t)(P.cl0[i] + k) : 0}, {z->w, z->h, 1}};
            vkCmdCopyImage(cb, z->img, VK_IMAGE_LAYOUT_GENERAL, im->img, ld, 1, &c);
        }
        xfer_out(cb, im, ld); im->content = 1;   // the stand-in stays attached: a pass reopened on the same targets (after a clear, a barrier, a copy) lands again
    }
}
// When a stand-in is bound to a texture's level: it takes the level's blocks first, so a pass that draws part of it keeps the rest, and the stand-in (shared by
// every target of its size) holds nothing of the texture it served before. Splatoon Raiders draws its yes/no labels into two 400x240 BC5 textures through
// RGBA32UI views, three passes each, interleaved: without this only the first pass of each landed and the stand-in carried the other label's blocks; both came out blank
static void cz_fill(VkCommandBuffer cb, int i) {
    cz_img *z = P.cz[i]; vkt_image *im = P.ci[i]; if (!z || !im || !cb) return;
    barrier_all(cb);
    VkImageLayout ls = xfer_in(cb, im, 0); int is3d = im->vtype == VK_IMAGE_VIEW_TYPE_3D;
    for (uint32_t k = 0; k < z->n; k++) {
        VkImageCopy c = {{VK_IMAGE_ASPECT_COLOR_BIT, P.clv[i], is3d ? 0 : P.cl0[i] + k, 1}, {0, 0, is3d ? (int32_t)(P.cl0[i] + k) : 0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, k, 1}, {0, 0, 0}, {z->w, z->h, 1}};
        vkCmdCopyImage(cb, im->img, ls, z->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    }
    xfer_out(cb, im, ls);
    barrier_all(cb);
}
static void tf_end_open(VkCommandBuffer cb);
// Feedback loops. Mario Tennis Fever lights its match scene with screen tiles, each a quad whose shader reads the HDR target it draws into (its own pixel).
// Maxwell reads what the pass wrote; in Vulkan that is undefined outside the feedback layout, and on RADV the sampler read the target's compressed (DCC) data
// mid-write: rows of garbage pixels at the tile seams, some at the format's largest value, which the bloom spread into white and rainbow blobs over the court
// (2026-12-15, research/tennis-amd/notes.md; RADV_DEBUG=nodcc gave the right picture). A colour target a draw of its own pass samples is learned
// (vkt_image.loop, write_set_; the pass restarts once, draw), and from then on its passes attach it in ATTACHMENT_FEEDBACK_LOOP_OPTIMAL (the driver keeps
// it uncompressed there) and return it to GENERAL at their end (mkw-recomp's design, its maxwell.md 1.9)
static int g_loop_new; static uint64_t g_loop_passes;
static void loop_layout(VkCommandBuffer cb, int i, VkImageLayout from, VkImageLayout to) {
    vkt_image *im = P.ci[i];
    VkImageMemoryBarrier2 b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, NULL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                               VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT, from, to, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
                               im->img, {VK_IMAGE_ASPECT_COLOR_BIT, P.clv[i], 1, P.cl0[i], P.cnl[i]}};
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, NULL, 0, 0, NULL, 0, NULL, 1, &b};
    vkCmdPipelineBarrier2(cb, &di);
}
static void pass_end(void) {
    if (!P.open) return;
    VkCommandBuffer cb = vks_cb();
    tf_end_open(cb);
    vkq_close(cb);
    if (P.query >= 0) { vkCmdEndQuery(cb, R0.qp, (uint32_t)P.query); q_post(0, (uint32_t)P.query, 0); P.query = -1; }
    vkCmdEndRendering(cb); g_pb_cb = cb;   // cz_land's barrier_all below clears it again
    for (int i = 0; P.loop && i < P.ncolor; i++) if (P.loop >> i & 1) loop_layout(cb, i, VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT, VK_IMAGE_LAYOUT_GENERAL);
    P.loop = 0;
    if (g_gt_on) { char nm[40]; snprintf(nm, sizeof nm, "%s fs %s", g_gt_fmt, g_gt_fs); gt_mark(cb, 'p', g_gt_w, g_gt_h, g_st.draws - g_gt_d0, nm); }
    g_pass_in_frame++; vkq_reset_if(cb);
    if ((g_td_on || g_id_on) && getenv("NXRT_VK_TD_PASSES")) td_pass_copies(cb);
    if (vkv_on()) { for (int i = 0; i < P.ncolor; i++) if (P.ci[i]) vkv_image(cb, P.ci[i], P.clv[i], P.cl0[i], P.cw[i], P.ch[i], i, g_pv_ps, 0); if (P.di) vkv_image(cb, P.di, 0, 0, P.di->w, P.di->h, 9, g_pv_ps, 0); }
    P.open = 0;
    cz_land(cb);
    wb_flush();
    vkf_args_flush(cb);
    vkw_flush(cb);
}
// An attachment's view: one level, the layers the NVN view names (else all from its first), the view's format through the image's fallback, identity swizzle
static VkImageView att_view(vkt_image *im, const tex_t *t, const view_t *v, int has_v, int depth, uint32_t *w, uint32_t *h, uint32_t *nl, VkFormat *fmt, uint32_t *lv, uint32_t *l0) {
    uint32_t level = has_v && v->set_levels ? v->base_level : 0, b0 = has_v && v->set_layers ? v->min_layer : 0;
    if (level >= im->levels) level = im->levels - 1;
    int is3d = im->vtype == VK_IMAGE_VIEW_TYPE_3D;
    uint32_t all = is3d ? mipd(im->depth, level) : im->layers, n = has_v && v->set_layers && v->nlayers ? v->nlayers : all > b0 ? all - b0 : 1;
    if (b0 >= all) b0 = all - 1; if (b0 + n > all) n = all - b0;
    VkFormat f = depth ? im->fi->vk : vkf_view_format(t->d.format, has_v && v->set_format ? v->format : t->d.format);
    *w = mipd(im->w, level); *h = mipd(im->h, level); *nl = n; *fmt = f; *lv = level; *l0 = b0;
    VkImageViewType vt = n > 1 || is3d || im->layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    return vkt_view_raw_(im, f, vt, level, 1, b0, n, depth ? im->aspect : VK_IMAGE_ASPECT_COLOR_BIT, NULL);
}
static void pass_targets(void) {
    memset(P.cv, 0, sizeof P.cv); memset(P.ci, 0, sizeof P.ci); memset(P.cf, 0, sizeof P.cf); memset(P.cz, 0, sizeof P.cz);
    P.dv = VK_NULL_HANDLE; P.di = NULL; P.df = VK_FORMAT_UNDEFINED; P.hd = P.hs = 0; P.ncolor = 0; P.any = 0;
    P.w = P.h = 16384; P.samples = 1;
    for (int i = 0; i < S->nrt && i < 8; i++) {
        if (!S->has_ct[i]) continue;
        const tex_t *t = &S->ct[i];
        int dup = 0; for (int j = 0; j < i; j++) dup |= S->has_ct[j] && S->ct[j].serial == t->serial &&
            (S->has_cview[j] && S->cview[j].set_levels ? S->cview[j].base_level : 0) == (S->has_cview[i] && S->cview[i].set_levels ? S->cview[i].base_level : 0) &&
            (S->has_cview[j] && S->cview[j].set_layers ? S->cview[j].min_layer : 0) == (S->has_cview[i] && S->cview[i].set_layers ? S->cview[i].min_layer : 0);
        if (dup) { RED_ONCE(10, "the same texture level is attached at two colour slots: only the first is attached (nvn_mtl.m rt_dup_slot)"); continue; }
        vkt_undead(t->serial);   // drawn into again: no longer a dead transient target (vk_tex.c sweep_superseded)
        vkt_image *im = vkt_resolve(t);
        if (im && !(im->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) && im->cls == VKT_STORAGE && vkt_to_gpu(t)) im = vkt_resolve(t);
        if (!im) continue;
        vkt_drawn_over(im);
        if (!(im->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) && (im->fi->flags & VKF_COMPRESSED) && !im->bc1 && im->fi->conv == VKF_COPY && im->samples == 1 && vkc_int("cz", 1)) {
            // a block-compressed texture as a target: a stand-in whose texel is a block (above). The view's format says what the shader writes
            const view_t *v = &S->cview[i]; int hv = S->has_cview[i];
            const vkf_info *vf = hv && v->set_format ? vkf_get(v->format) : NULL;
            uint32_t bb = im->fi->vbpb; VkFormat f = vf && !(vf->flags & VKF_COMPRESSED) && vf->vbpb == bb ? vf->vk : bb == 8 ? VK_FORMAT_R16G16B16A16_UINT : bb == 16 ? VK_FORMAT_R32G32B32A32_UINT : VK_FORMAT_UNDEFINED;
            uint32_t w, h, nl, lv, l0; VkFormat unused;
            (void)att_view(im, t, v, hv, 0, &w, &h, &nl, &unused, &lv, &l0);
            cz_img *z = f != VK_FORMAT_UNDEFINED ? cz_get(f, (w + 3) / 4, (h + 3) / 4, nl) : NULL;
            if (!z && f != VK_FORMAT_UNDEFINED) RED_ONCE(125, "a block-compressed render target found no stand-in (%d sizes in use): its draws are lost", g_nczc);
            { static int n; if (n++ < 8) VKLOG("render target ser=%llu %ux%u %s is block compressed: level %u, %u layer%s from %u, the view's format %#x (%s): %s", (unsigned long long)t->serial, w, h, im->fi->name, lv, nl, nl == 1 ? "" : "s", l0,
                  hv && v->set_format ? v->format : 0, vf ? vf->name : "none", z ? "drawn into a stand-in of its blocks and copied in" : "no stand-in could be made, the draws are lost"); }
            if (!z) continue;
            P.cv[i] = z->view; P.cz[i] = z; P.cw[i] = z->w; P.ch[i] = z->h; P.cnl[i] = nl; P.cf[i] = f; P.clv[i] = lv; P.cl0[i] = l0;
            P.ci[i] = im; P.ncolor = i + 1; P.any = 1;
            if (!P.open && vkc_int("cz_fill", 1)) cz_fill(vks_cb(), i);
            if (P.cw[i] < P.w) P.w = P.cw[i]; if (P.ch[i] < P.h) P.h = P.ch[i];
            P.samples = 1;
            continue;
        }
        if (!(im->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) {
            static int n; if (n++ < 8) VKRED("render target ser=%llu %ux%u format %#x (%s) cannot be a colour attachment here (%s): draws to it are lost",
                                             (unsigned long long)t->serial, t->d.width, t->d.height, t->d.format, im->fi->name, im->cls == VKT_STORAGE ? "its content comes from its storage" : "the format cannot");
            continue;
        }
        P.cv[i] = att_view(im, t, &S->cview[i], S->has_cview[i], 0, &P.cw[i], &P.ch[i], &P.cnl[i], &P.cf[i], &P.clv[i], &P.cl0[i]);
        if (!P.cv[i]) continue;
        P.ci[i] = im; P.ncolor = i + 1; P.any = 1; td_note(im);
        if (P.cw[i] < P.w) P.w = P.cw[i]; if (P.ch[i] < P.h) P.h = P.ch[i];
        P.samples = (uint8_t)im->samples;
    }
    if (S->has_dt) {
        const tex_t *t = &S->dt; vkt_undead(t->serial); vkt_image *im = vkt_resolve(t); vkt_drawn_over(im);
        if (im && (im->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) {
            P.dv = att_view(im, t, &S->dview, S->has_dview, 1, &P.dw, &P.dh, &P.dnl, &P.df, &P.dlv, &P.dl0);
            if (P.dv) {
                P.di = im; P.hd = (im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) != 0; P.hs = (im->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) != 0; P.any = 1;
                if (P.dw < P.w) P.w = P.dw; if (P.dh < P.h) P.h = P.dh;
                P.samples = (uint8_t)im->samples;
            }
        } else if (im) RED_ONCE(11, "depth target format %#x cannot be a depth attachment: not attached", t->d.format);
    }
    if (!P.any) { P.w = P.h = 0; }
    P.valid = 1;
}
// Opens the pass over the current targets (loading what they hold). An attachment-less pass covers the viewport (nvn_mtl.m bare_dims)
// A draw whose shaders the live translator (tools/nxshader/nxs_live.py) has not delivered yet waits for them, once per set of programs, instead of being skipped.
// A skipped draw is not always made up for by the next frame: Mario Kart 8 Deluxe renders parts of a course's lighting once as the course loads, and with a cold
// shader cache those draws were skipped, the race stayed black for as long as it ran although every shader had arrived within the first seconds (60 FPS, 700 draws
// a frame, 95 % of the picture black). nxnative translates at first use and the game waits. The translator answers in 0.3 to 1.6 s (it takes the shaders of a
// batch together), so the first load of a course is some seconds longer, once. NXRT_VK_SHADER_WAIT_MS (3000): the longest wait; 0: skipped at once, as before
static uint64_t g_shader_wait_frame;   // waited in this frame so far (vkr_frame starts it again)
static void shader_wait(const vks_shader **sh, int mesh) {
    static int ms = -1; if (ms < 0) ms = getenv("SWR_NXS_LIVE") ? vkc_int("shader_wait_ms", 3000) : 0;
    if (ms <= 0) return;
    static uint64_t waited[4096]; uint64_t h = 1469598103934665603ull;
    for (int s = 0; s < 5; s++) h = (h ^ (uint64_t)(uintptr_t)S->bst[s]) * 1099511628211ull;
    if (!h) h = 1;
    if (g_shader_wait_frame > 1500000000ull) return;   // a frame's waits end after 1.5 s: the rest is skipped as before and looked at again in the next frame (five new programs in one frame of a race were a stop of 2.3 s)
    unsigned k = (unsigned)(h >> 20) & 4095; if (waited[k] == h) return;   // waited for once: a shader that never comes (one the translator fails on) is skipped from then on
    waited[k] = h;
    uint64_t t0 = now_ns(); int all = 0;
    nxs_rt_force_look = 1;
    while (!all && now_ns() - t0 < (uint64_t)ms * 1000000ull) {
        swr_sleep_ms(5);
        for (int s = 0; s < 5; s++) if (S->bst[s] && !sh[s]) sh[s] = prog_stage(S->bst[s], s);
        all = mesh ? sh[4] != NULL : sh[0] && (!S->bst[1] || sh[1] || S->rast_discard);   // the stages the draw cannot go without (a place an earlier program left bound may stay empty)
    }
    nxs_rt_force_look = 0;
    g_shader_wait_frame += now_ns() - t0;
    static uint64_t total, n, said; total += now_ns() - t0; n++;
    if (now_ns() - said > 2000000000ull) { said = now_ns(); VKLOG("draws that waited for their shaders from the live translator so far: %llu, %.1f s in all (the last one %.0f ms, %s)",
                                                                 (unsigned long long)n, total / 1e9, (now_ns() - t0) / 1e6, all ? "they came" : "not all came: skipped"); }
}
// The sizes the game renders at: passes by target size, in the log every 600 frames (which resolution a game really draws its scene at: docked or handheld,
// its dynamic resolution's step, docs/GAMEPLAY_INVESTIGATION.md section 7)
static struct { uint32_t w, h; uint64_t n, nd; } g_rsz[24]; static int g_nrsz;
static void rsz_note(uint32_t w, uint32_t h, int depth) {
    int k = 0; while (k < g_nrsz && (g_rsz[k].w != w || g_rsz[k].h != h)) k++;
    if (k == g_nrsz) { if (g_nrsz == 24) return; g_rsz[k].w = w; g_rsz[k].h = h; g_rsz[k].n = g_rsz[k].nd = 0; g_nrsz++; }
    g_rsz[k].n++; g_rsz[k].nd += depth;
}
static void rsz_log(uint64_t frame, uint64_t frames) {
    char b[700]; int o = 0;
    for (int shown = 0; shown < 8; shown++) {   // the most used sizes first
        int best = -1; for (int k = 0; k < g_nrsz; k++) if (g_rsz[k].n && (best < 0 || g_rsz[k].n > g_rsz[best].n)) best = k;
        if (best < 0) break;
        o += snprintf(b + o, sizeof b - o, "%s%ux%u x%.1f (%.1f with depth)", shown ? ", " : "", g_rsz[best].w, g_rsz[best].h, (double)g_rsz[best].n / frames, (double)g_rsz[best].nd / frames);
        g_rsz[best].n = 0;
    }
    uint32_t mw = 0, mh = 0; for (int k = 0; k < g_nrsz; k++) if (g_rsz[k].nd && (uint64_t)g_rsz[k].w * g_rsz[k].h > (uint64_t)mw * mh) { mw = g_rsz[k].w; mh = g_rsz[k].h; }
    if (o) VKLOG("render sizes up to frame %llu, passes per frame: %s; largest with depth %ux%u", (unsigned long long)frame, b, mw, mh);
    if (g_rp_area_n) { VKLOG("render areas (passes on targets of 16 M pixels or more, NXRT_VK_RP_AREA): %.1f passes a frame within their first draw's scissor, %.1f ended by a draw outside it",
                             (double)g_rp_area_n / frames, (double)g_rp_area_ends / frames); g_rp_area_n = g_rp_area_ends = 0; }
    g_nrsz = 0;
}
static int pass_begin(void) {
    if (P.open) return 1;
    if (!P.valid) pass_targets();
    uint32_t w = P.w, h = P.h;
    if (!P.any) {
        if (S->nrt || S->has_dt) return 0;   // targets set but none could be attached
        w = S->has_vp ? (uint32_t)(S->vp[0][0] + S->vp[0][2]) : 0; h = S->has_vp ? (uint32_t)(S->vp[0][1] + S->vp[0][3]) : 0;
        if (!w || !h) return 0;
        RED_ONCE(12, "attachment-less pass at the viewport's size %ux%u (nvn_mtl.m bare_dims)", w, h);
    }
    VkCommandBuffer cb = vks_cb();
    if (vkc_int("pass_barrier", 1) && vkc_int("barriers", 1) && g_pb_cb == cb && cb && !(g_pbar & (NVN_BARRIER_ORDER_PRIMITIVES_BIT | NVN_BARRIER_ORDER_INDIRECT_DATA_BIT))) {
        vk_mem_barrier(cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT,
                       VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                       VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
        g_disp_chain = 0; g_st.barriers++; g_pb_relaxed++;
    } else {
        if (g_pb_cb != cb) { if (g_ba_line > 0 && g_ba_line < 4096) g_pbr_line[g_ba_line]++; else g_pbr_cb++; } else g_pbr_bits++;
        g_ba_line = 0; g_pass_entry_line = __LINE__; { int keep = g_mip_n; barrier_all(cb); g_mip_n = keep; } g_pb_full++; }   // a pass entry writes no indirect records: the copies made ahead stay valid
    g_pbar = 0; g_pb_cb = VK_NULL_HANDLE;
    if (!((g_pb_relaxed + g_pb_full) % 20000)) { char b[400]; int o = 0; for (int r = 0; r < 6; r++) { int best = 0; for (int i = 1; i < 4096; i++) if (g_pbr_line[i] > g_pbr_line[best]) best = i; if (!g_pbr_line[best]) break; o += snprintf(b + o, sizeof b - o, " line %d: %llu,", best, (unsigned long long)g_pbr_line[best]); g_pbr_line[best] = 0; }
        VKLOG("pass entry full because: game bits %llu, other cb/none %llu,%s", (unsigned long long)g_pbr_bits, (unsigned long long)g_pbr_cb, b); }
    if (!((g_pb_relaxed + g_pb_full) % 20000)) VKLOG("draw-pass entry barriers so far: %llu full, %llu before fragments only (NVN's order)", (unsigned long long)g_pb_full, (unsigned long long)g_pb_relaxed);
    VkRenderingAttachmentInfo ca[8], da = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO}, sa;
    for (int i = 0; i < P.ncolor; i++)
        ca[i] = (VkRenderingAttachmentInfo){VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, P.cv[i], VK_IMAGE_LAYOUT_GENERAL, 0, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED,
                                            VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE, {{{0}}}};
    if (P.dv) da = (VkRenderingAttachmentInfo){VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, P.dv, VK_IMAGE_LAYOUT_GENERAL, 0, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED,
                                               VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE, {{{0}}}};
    sa = da;
    // A layered pass: a vertex shader may pick the layer it draws into (Pokemon Legends Z-A builds its 32x32x32 colour grading table with one instance per plane,
    // vertex shader b29f08619f379a83 writing the layer; drawn into one layer, 31 planes stayed black and the tone mapping gave a black world: nxnative's finding,
    // dm/games/0100F43008C44000/README.md). The pass has as many layers as every attachment's view holds; a shader that writes no layer draws into the first, as before
    uint32_t nlay = 0;
    for (int i = 0; i < P.ncolor; i++) if (P.cv[i] && (!nlay || P.cnl[i] < nlay)) nlay = P.cnl[i];
    if (P.dv && (!nlay || P.dnl < nlay)) nlay = P.dnl;
    if (!nlay || !g_vk.f12.shaderOutputLayer) nlay = 1;
    // A render area for passes on very large targets (nxnative docs/reference/rendering.md, nvn_mtl.m g_rp_aw): a pass on a target of 16 M pixels or more covers only
    // the scissor of the draw that opens it when that is at most half the target; a later draw whose scissor leaves it ends the pass (draw). Splatoon Raiders paints
    // its 6400x6400 RG8 ink map with ~210 one-draw passes a frame, each scissored to the stamp: 5.4-8.5 ms of GPU a frame over the whole target. Every attachment
    // loads and stores, so what lies outside the area is kept as it was. NXRT_VK_RP_AREA=0: whole targets
    VkRect2D area = {{0, 0}, {w, h}}; P.lim = 0;
    if (P.any && (uint64_t)w * h >= 16ull << 20 && S->has_sc && vkc_int("rp_area", 1)) { VkRect2D r;
        if (scissor_rect(w, h, &r) && 2ull * r.extent.width * r.extent.height <= (uint64_t)w * h) { area = r; P.lim = 1; P.area = r; g_rp_area_n++; } }
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0, area, nlay, 0, (uint32_t)P.ncolor, ca, P.hd ? &da : NULL, P.hs ? &sa : NULL};
    if (g_gt_on && vkc_int("gt_pre", 0)) gt_mark(cb, 'b', w, h, 0, "barriers etc. before the next mark's pass");   // swrctl set gt_pre 1: a pass's own time apart from the barriers and transitions recorded before it
    P.loop = 0;
    for (int i = 0; i < P.ncolor; i++) if (P.cv[i] && P.ci[i] && P.ci[i]->loop && P.ci[i]->rest == VK_IMAGE_LAYOUT_GENERAL && P.ci[i]->depth <= 1) {
        loop_layout(cb, i, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT); ca[i].imageLayout = VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT; P.loop |= 1u << i; }
    if (P.loop && !(++g_loop_passes % 20000)) VKLOG("feedback loops: %llu passes in the feedback layout so far", (unsigned long long)g_loop_passes);
    vkCmdBeginRendering(cb, &ri);
    P.open = 1; g_st.passes++; rsz_note(w, h, P.dv != VK_NULL_HANDLE);
    // test: NXRT_VK_TD_ON_TARGET=WxH dumps the textures (with NXRT_VK_TD_PASSES=1 every pass's targets) of the first frame with a pass into a WxH colour target,
    // from that pass on: one-off work whose frame number changes from run to run (Star Fox's glyph batches into its 2048x256 R16F target)
    { static int tw = -1, th, done; static unsigned long long tmin; if (tw < 0) { const char *e = getenv("NXRT_VK_TD_ON_TARGET"); tw = 0; if (e) sscanf(e, "%dx%d@%llu", &tw, &th, &tmin); }
      if (tw && !done && !g_td_on && g_td_now >= tmin && P.ncolor && P.cw[0] == (uint32_t)tw && P.ch[0] == (uint32_t)th) { done = 1; g_td_frame = g_td_now; g_td_on = 1; VKLOG("TD_ON_TARGET: dumping frame %llu from pass %llu", (unsigned long long)g_td_now, (unsigned long long)g_st.passes); } }
    if (vkc_int("prlog", 0) && P.ncolor == 1 && S->has_ct[0] && S->ct[0].serial < 16) VKLOG("prlog: pass into window texture ser%llu (%ux%u)", (unsigned long long)S->ct[0].serial, w, h);
    if (g_gt_on) { g_gt_w = w; g_gt_h = h; g_gt_d0 = g_st.draws; snprintf(g_gt_fmt, sizeof g_gt_fmt, "%s", P.ncolor && P.ci[0] ? P.ci[0]->fi->name : P.di ? P.di->fi->name : "-"); }
    if (g_pd) {
        char b[600]; int o = 0;
        for (int i = 0; i < P.ncolor; i++) if (P.cv[i]) o += snprintf(b + o, sizeof b - o, " c%d=ser%llu/%s/%ux%u", i, (unsigned long long)P.ci[i]->serial, P.ci[i]->fi->name, P.cw[i], P.ch[i]);
        if (P.dv) o += snprintf(b + o, sizeof b - o, " d=ser%llu/%s/%ux%u", (unsigned long long)P.di->serial, P.di->fi->name, P.dw, P.dh);
        PD("pass %llu %ux%u%s", (unsigned long long)g_st.passes, w, h, b);
        for (int i = 0; i < S->nrt; i++) if (S->has_ct[i]) PD("  c%d storage pool %p +%#llx mem %p flags %#x size %#llx image %p", i, (const void *)S->ct[i].pool, (unsigned long long)S->ct[i].off, (const void *)S->ct[i].mem, S->ct[i].d.flags, (unsigned long long)S->ct[i].L.size, (void *)P.ci[i]);
        if (S->has_dt) PD("  d storage pool %p +%#llx mem %p flags %#x size %#llx image %p", (const void *)S->dt.pool, (unsigned long long)S->dt.off, (const void *)S->dt.mem, S->dt.d.flags, (unsigned long long)S->dt.L.size, (void *)P.di);
    }
    return 1;
}

// ---------- Clears (nvn_mtl.m OP_CLEAR_COLOR / OP_CLEAR_DS): NVN clears the whole target level (every layer of its view) within the scissor ----------
static int fmt_int_kind(VkFormat f) {   // 0 float / normalized, 1 unsigned integer, 2 signed integer
    switch (f) {
    case VK_FORMAT_R8_UINT: case VK_FORMAT_R8G8_UINT: case VK_FORMAT_R8G8B8A8_UINT: case VK_FORMAT_R16_UINT: case VK_FORMAT_R16G16_UINT: case VK_FORMAT_R16G16B16A16_UINT:
    case VK_FORMAT_R32_UINT: case VK_FORMAT_R32G32_UINT: case VK_FORMAT_R32G32B32A32_UINT: case VK_FORMAT_A2B10G10R10_UINT_PACK32: case VK_FORMAT_S8_UINT: return 1;
    case VK_FORMAT_R8_SINT: case VK_FORMAT_R8G8_SINT: case VK_FORMAT_R8G8B8A8_SINT: case VK_FORMAT_R16_SINT: case VK_FORMAT_R16G16_SINT: case VK_FORMAT_R16G16B16A16_SINT:
    case VK_FORMAT_R32_SINT: case VK_FORMAT_R32G32_SINT: case VK_FORMAT_R32G32B32A32_SINT: case VK_FORMAT_A2B10G10R10_SINT_PACK32: return 2;
    default: return 0;
    }
}
static unsigned fmt_channels(VkFormat f) {   // the colour channels a format has, as an NVN channel mask (nvn_mtl.m mtl_pf_chmask)
    switch (f) {
    case VK_FORMAT_R8_UNORM: case VK_FORMAT_R8_SNORM: case VK_FORMAT_R8_UINT: case VK_FORMAT_R8_SINT: case VK_FORMAT_R16_UNORM: case VK_FORMAT_R16_SNORM: case VK_FORMAT_R16_SFLOAT:
    case VK_FORMAT_R16_UINT: case VK_FORMAT_R16_SINT: case VK_FORMAT_R32_SFLOAT: case VK_FORMAT_R32_UINT: case VK_FORMAT_R32_SINT: case VK_FORMAT_R8_SRGB: return 0x1;
    case VK_FORMAT_R8G8_UNORM: case VK_FORMAT_R8G8_SNORM: case VK_FORMAT_R8G8_UINT: case VK_FORMAT_R8G8_SINT: case VK_FORMAT_R16G16_UNORM: case VK_FORMAT_R16G16_SNORM:
    case VK_FORMAT_R16G16_SFLOAT: case VK_FORMAT_R16G16_UINT: case VK_FORMAT_R16G16_SINT: case VK_FORMAT_R32G32_SFLOAT: case VK_FORMAT_R32G32_UINT: case VK_FORMAT_R32G32_SINT: return 0x3;
    case VK_FORMAT_R5G6B5_UNORM_PACK16: case VK_FORMAT_B5G6R5_UNORM_PACK16: case VK_FORMAT_B10G11R11_UFLOAT_PACK32: case VK_FORMAT_E5B9G9R9_UFLOAT_PACK32: return 0x7;
    default: return 0xf;
    }
}
static VkClearValue clear_color_value(VkFormat f, const float *rgba, const uint32_t *u, int is_uint) {
    VkClearValue v; int k = fmt_int_kind(f);
    for (int i = 0; i < 4; i++) {
        if (is_uint) { if (k == 0) v.color.float32[i] = (float)u[i]; else v.color.uint32[i] = u[i]; }
        else if (k == 1) v.color.uint32[i] = rgba[i] <= 0 ? 0 : (uint32_t)rgba[i];
        else if (k == 2) v.color.int32[i] = (int32_t)rgba[i];
        else v.color.float32[i] = rgba[i];
    }
    return v;
}
// One attachment cleared within rect: a pass of its own whose load operation clears (the view's format converts the value, sRGB included)
static void clear_pass(VkImageView v, VkFormat f, int ds, int cd, int cs, VkRect2D rect, uint32_t layers, VkClearValue val) {
    pass_end();
    VkCommandBuffer cb = vks_cb();
    barrier_all(cb);
    VkRenderingAttachmentInfo a = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, v, VK_IMAGE_LAYOUT_GENERAL, 0, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED,
                                   VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE, val};
    VkRenderingAttachmentInfo d = a, s = a;
    d.loadOp = cd ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD; s.loadOp = cs ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    VkImageAspectFlags asp = vkf_aspect(f);
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0, rect, layers ? layers : 1, 0, ds ? 0u : 1u, ds ? NULL : &a,
                          ds && (asp & VK_IMAGE_ASPECT_DEPTH_BIT) ? &d : NULL, ds && (asp & VK_IMAGE_ASPECT_STENCIL_BIT) ? &s : NULL};
    if (S->rc_gpu) {   // under a GPU condition: the clear as a command inside the rendering, which conditional rendering can skip (a load op cannot be)
        a.loadOp = d.loadOp = s.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        VkClearAttachment ca; uint32_t nca = 0; VkClearRect cr = {rect, 0, layers ? layers : 1};
        if (!ds) { ca = (VkClearAttachment){VK_IMAGE_ASPECT_COLOR_BIT, 0, val}; nca = 1; }
        else { VkImageAspectFlags m = (cd && (asp & VK_IMAGE_ASPECT_DEPTH_BIT) ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) | (cs && (asp & VK_IMAGE_ASPECT_STENCIL_BIT) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
               if (m) { ca = (VkClearAttachment){m, 0, val}; nca = 1; } }
        vkCmdBeginRendering(cb, &ri);
        if (nca) { rcg_scope rcs = {cb, rcg_begin(cb)}; vkCmdClearAttachments(cb, 1, &ca, 1, &cr); rcg_scope_end(&rcs); }
        vkCmdEndRendering(cb);
    } else { vkCmdBeginRendering(cb, &ri); vkCmdEndRendering(cb); }
    g_st.clears++;
}
static int scissor_rect(uint32_t w, uint32_t h, VkRect2D *r) {   // the scissor within a w × h target; 0 when empty
    int64_t x0 = 0, y0 = 0, x1 = w, y1 = h;
    if (S->has_sc) { x0 = S->sc.x > 0 ? S->sc.x : 0; y0 = S->sc.y > 0 ? S->sc.y : 0; x1 = (int64_t)S->sc.x + S->sc.w; y1 = (int64_t)S->sc.y + S->sc.h; if (x1 > w) x1 = w; if (y1 > h) y1 = h; }
    if (x1 <= x0 || y1 <= y0) return 0;
    *r = (VkRect2D){{(int32_t)x0, (int32_t)y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}};
    return 1;
}
// Partial clears (M6 phase B; nvn_mtl.m clear_color_tri / clear_ds_tri): a colour clear that keeps some channels, or a stencil clear that keeps some bits, is a triangle
// over the target level within the scissor: the clear value (converted for integer targets) through the channel mask, or the masked stencil bits replaced, and depth
// written when it is cleared too (the viewport's depth range is the value). One pass per layer of the attachment
typedef struct { uint32_t fmt; uint8_t ds, kind, samples, cmask, dw, sm, pad[2]; } ckey;
static vk_hmap g_cpipe = {sizeof(ckey)};
static VkPipelineLayout g_cpl; static VkShaderModule g_cmod[4];   // vertex; fragment float / uint / int
static VkPipeline clear_pipe(const ckey *k) {
    VkPipeline p = (VkPipeline)vk_hm_get(&g_cpipe, k);
    if (p) return p;
    if (!g_cpl) {
        VkPushConstantRange pr = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16};
        VkPipelineLayoutCreateInfo lci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 0, NULL, 1, &pr};
        if (vkCreatePipelineLayout(g_vk.dev, &lci, NULL, &g_cpl) != VK_SUCCESS) return VK_NULL_HANDLE;
        const uint32_t *src[4] = {clear_vert_spv, clear_f_frag_spv, clear_u_frag_spv, clear_i_frag_spv};
        size_t sz[4] = {sizeof clear_vert_spv, sizeof clear_f_frag_spv, sizeof clear_u_frag_spv, sizeof clear_i_frag_spv};
        for (int i = 0; i < 4; i++) {
            VkShaderModuleCreateInfo mci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sz[i], src[i]};
            if (vk_module(&mci, &g_cmod[i], "internal-clear", "runtime") != VK_SUCCESS) return VK_NULL_HANDLE;
        }
    }
    VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, g_cmod[0], "main", NULL},
                                             {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, g_cmod[1 + (k->kind < 3 ? k->kind : 0)], "main", NULL}};
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE};
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1, NULL};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, VK_FALSE, VK_FALSE, VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE,
                                                 VK_FRONT_FACE_COUNTER_CLOCKWISE, VK_FALSE, 0, 0, 0, 1.0f};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, (VkSampleCountFlagBits)(k->samples ? k->samples : 1)};
    VkStencilOpState so = {VK_STENCIL_OP_KEEP, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_REPLACE, VK_COMPARE_OP_ALWAYS, 0xff, k->sm, 0};
    VkPipelineDepthStencilStateCreateInfo dss = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, NULL, 0, k->dw, k->dw, VK_COMPARE_OP_ALWAYS, VK_FALSE, k->sm != 0, so, so, 0, 1};
    VkPipelineColorBlendAttachmentState ba = {VK_FALSE, 0, 0, 0, 0, 0, 0, k->cmask};
    VkPipelineColorBlendStateCreateInfo cbs = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, VK_FALSE, 0, k->ds ? 0u : 1u, &ba};
    VkDynamicState dyn[3] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_STENCIL_REFERENCE};
    VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 3, dyn};
    VkFormat cf = (VkFormat)k->fmt; VkImageAspectFlags asp = k->ds ? vkf_aspect(cf) : 0;
    VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, NULL, 0, k->ds ? 0u : 1u, k->ds ? NULL : &cf,
                                        asp & VK_IMAGE_ASPECT_DEPTH_BIT ? cf : VK_FORMAT_UNDEFINED, asp & VK_IMAGE_ASPECT_STENCIL_BIT ? cf : VK_FORMAT_UNDEFINED};
    VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri, 0, k->ds ? 1u : 2u, st, &vi, &ia, NULL, &vp, &rs, &ms, &dss, &cbs, &dy, g_cpl,
                                       VK_NULL_HANDLE, 0, VK_NULL_HANDLE, -1};
    if (vkCreateGraphicsPipelines(g_vk.dev, g_vk.pcache, 1, &ci, NULL, &p) != VK_SUCCESS) { RED_ONCE(23, "the clear-draw pipeline for format %u could not be made: masked clears are lost", k->fmt); return VK_NULL_HANDLE; }
    vkpc_note_created(1); vk_hm_put(&g_cpipe, k, (void *)p);
    return p;
}
static void ds_forget(void);   // the draws' dynamic state cache (g_ds, below)
// ---------- Render conditions on the GPU (NXRT_VK_RC_GPU, default 0 = off) ----------
// A render condition compares two counters in guest memory. Read on the CPU at translation (render_cond), a counter that GPU work recorded earlier in
// the stream writes (a compute shader's results, a report landing at completion) could still hold an older value: Splatoon Raiders read "draw" and then
// "skip" for the same condition within one frame (NXRT_VK_CMP_READS: 6,362 of 116,559 conditions differed once the GPU finished), and objects drew in
// one pose or another from frame to frame. Here a condition read from memory is evaluated by the GPU when it gets there (shaders/rc_eval.comp writes a
// flag into a ring), and the draws and clears under it run inside VK_EXT_conditional_rendering blocks on that flag. Conditions known at translation
// (reports still in flight, occlusion queries) keep the CPU decision. OFF by default (NXRT_VK_RC_GPU=1 or `swrctl set rc_gpu 1` turns it on): A/B on all
// 5 games 2026-11-26 (s2r-builds/checks/rcgpu-ab.txt) found no visible difference and ~0.2 ms GPU a frame in Splatoon / MKW (a dispatch and a full
// barrier per condition, hundreds a frame); the Splatoon flicker it was written for was a missing copy readback (copy_t2t). Kept for a game that needs it
#include "rc_eval_comp.h"
#define RCG_SLOTS 65536
static struct { int state; VkBuffer ring; vk_alloc mem; VkDeviceAddress da; VkPipelineLayout pl; VkPipeline pipe; uint32_t head; uint64_t evals, fails; } g_rcg;
static int rcg_on(void) { static int on = -1; if (on < 0) on = vkc_int("rc_gpu", 0); return on; }
static int rcg_ready(void) {
    if (g_rcg.state) return g_rcg.state == 1;
    g_rcg.state = 2;
    if (!g_vk.has.cond_render || !vkCmdBeginConditionalRenderingEXT || !vkCmdEndConditionalRenderingEXT || !g_vk.f12.bufferDeviceAddress) {
        VKRED("render conditions on the GPU: no VK_EXT_conditional_rendering or buffer device address: decided on the CPU"); return 0; }
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, RCG_SLOTS * 4, VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                              VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
    if (vkCreateBuffer(g_vk.dev, &bci, NULL, &g_rcg.ring) != VK_SUCCESS) return 0;
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(g_vk.dev, g_rcg.ring, &mr);
    if (vk_alloc_mem(&mr, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, &g_rcg.mem)) { VKRED("render conditions on the GPU: no memory for the flag ring: decided on the CPU"); return 0; }
    vkBindBufferMemory(g_vk.dev, g_rcg.ring, g_rcg.mem.mem, g_rcg.mem.off); vk_name((uint64_t)g_rcg.ring, VK_OBJECT_TYPE_BUFFER, "render condition flags");
    VkBufferDeviceAddressInfo ai = {VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, NULL, g_rcg.ring}; g_rcg.da = vkGetBufferDeviceAddress(g_vk.dev, &ai);
    VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 24};
    VkPipelineLayoutCreateInfo lci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 0, NULL, 1, &pr};
    VkShaderModuleCreateInfo mci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof rc_eval_comp_spv, rc_eval_comp_spv}; VkShaderModule m = VK_NULL_HANDLE;
    if (g_rcg.da && vkCreatePipelineLayout(g_vk.dev, &lci, NULL, &g_rcg.pl) == VK_SUCCESS && vkCreateShaderModule(g_vk.dev, &mci, NULL, &m) == VK_SUCCESS) {
        VkComputePipelineCreateInfo cpi = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, NULL, 0, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main", NULL}, g_rcg.pl, VK_NULL_HANDLE, -1};
        if (vkCreateComputePipelines(g_vk.dev, VK_NULL_HANDLE, 1, &cpi, NULL, &g_rcg.pipe) == VK_SUCCESS) g_rcg.state = 1;
    }
    if (m) vkDestroyShaderModule(g_vk.dev, m, NULL);
    if (g_rcg.state == 1) VKLOG("render conditions read from memory are evaluated on the GPU (NXRT_VK_RC_GPU=1; 0, the default: on the CPU)");
    else VKRED("render conditions on the GPU: the pipeline could not be made: decided on the CPU");
    return g_rcg.state == 1;
}
// The condition at addr (counters at addr and addr + 16) evaluated where the GPU reaches this point: its flag slot + 1, 0 when it cannot be (decide on the CPU)
static uint64_t rcg_eval(uint64_t addr, uint32_t mode) {
    if (!rcg_on() || !rcg_ready()) return 0;
    VkBuffer b; VkDeviceSize o;
    if ((addr & 3) || !vkm_use(addr, 24, &b, &o)) { g_rcg.fails++; return 0; }
    VkBufferDeviceAddressInfo ai = {VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, NULL, b}; VkDeviceAddress src = vkGetBufferDeviceAddress(g_vk.dev, &ai);
    if (!src) { g_rcg.fails++; return 0; }
    pass_end();
    VkCommandBuffer cb = vks_cb(); if (!cb) { g_rcg.fails++; return 0; }
    barrier_all(cb);   // what was recorded before has written the counters
    uint32_t slot = g_rcg.head++ % RCG_SLOTS;
    struct { uint64_t s, d; uint32_t mode, pad; } pc = {src + o, g_rcg.da + (uint64_t)slot * 4, mode, 0};
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_rcg.pipe); g_last_pipe = VK_NULL_HANDLE;   // as a game dispatch leaves it
    vkCmdPushConstants(cb, g_rcg.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
    vkCmdDispatch(cb, 1, 1, 1);
    vk_mem_barrier(cb, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_PIPELINE_STAGE_2_CONDITIONAL_RENDERING_BIT_EXT, VK_ACCESS_2_CONDITIONAL_RENDERING_READ_BIT_EXT);
    g_rcg.evals++;
    { uint64_t e = g_rcg.evals; while (e >= 10 && e % 10 == 0) e /= 10; if (e == 1) VKLOG("render conditions on the GPU: %llu evaluated so far (%llu could not be: decided on the CPU)", (unsigned long long)g_rcg.evals, (unsigned long long)g_rcg.fails); }
    return (uint64_t)slot + 1;
}
// Draws and clears under a GPU condition: a conditional rendering block around their commands (begun and ended inside the same rendering)
static int rcg_begin(VkCommandBuffer cb) {
    if (!S->rc_gpu || !cb) return 0;
    VkConditionalRenderingBeginInfoEXT bi = {VK_STRUCTURE_TYPE_CONDITIONAL_RENDERING_BEGIN_INFO_EXT, NULL, g_rcg.ring, (S->rc_gpu - 1) * 4, 0};
    vkCmdBeginConditionalRenderingEXT(cb, &bi); return 1;
}
static void rcg_scope_end(rcg_scope *r) { if (r->on) { vkCmdEndConditionalRenderingEXT(r->cb); r->on = 0; } }
static void clear_draw(vkt_image *im, VkFormat f, uint32_t level, uint32_t l0, uint32_t nl, int ds, int kind, unsigned cmask, int dw, unsigned sm, VkRect2D rect,
                       const uint32_t v[4], float depth, uint32_t stencil) {
    ckey k; memset(&k, 0, sizeof k); k.fmt = (uint32_t)f; k.ds = (uint8_t)ds; k.kind = (uint8_t)kind; k.samples = (uint8_t)im->samples; k.cmask = (uint8_t)cmask; k.dw = (uint8_t)dw; k.sm = (uint8_t)sm;
    VkPipeline p = clear_pipe(&k); if (!p) return;
    pass_end();
    VkCommandBuffer cb = vks_cb();
    barrier_all(cb);
    uint32_t w = mipd(im->w, level), h = mipd(im->h, level);
    VkImageAspectFlags asp = ds ? vkf_aspect(f) : VK_IMAGE_ASPECT_COLOR_BIT;
    for (uint32_t layer = 0; layer < (nl ? nl : 1); layer++) {
        VkImageView view = vkt_view_raw_(im, f, VK_IMAGE_VIEW_TYPE_2D, level, 1, l0 + layer, 1, ds ? im->aspect : VK_IMAGE_ASPECT_COLOR_BIT, NULL);
        if (!view) continue;
        VkRenderingAttachmentInfo a = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, view, VK_IMAGE_LAYOUT_GENERAL, 0, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED,
                                       VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE, {{{0}}}};
        VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0, rect, 1, 0, ds ? 0u : 1u, ds ? NULL : &a, ds && (asp & VK_IMAGE_ASPECT_DEPTH_BIT) ? &a : NULL,
                              ds && (asp & VK_IMAGE_ASPECT_STENCIL_BIT) ? &a : NULL};
        vkCmdBeginRendering(cb, &ri);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p); g_last_pipe = VK_NULL_HANDLE; ds_forget();   // its static state leaves the draws' dynamic state undefined
        VkViewport vp = {0, 0, (float)w, (float)h, ds ? depth : 0, ds ? depth : 1};
        vkCmdSetViewport(cb, 0, 1, &vp); vkCmdSetScissor(cb, 0, 1, &rect);
        vkCmdSetStencilReference(cb, VK_STENCIL_FACE_FRONT_AND_BACK, stencil & 0xff);
        uint32_t pc[4] = {0}; if (v) memcpy(pc, v, 16);
        vkCmdPushConstants(cb, g_cpl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16, pc);
        { rcg_scope rcs = {cb, rcg_begin(cb)}; vkCmdDraw(cb, 3, 1, 0, 0); rcg_scope_end(&rcs); }
        vkCmdEndRendering(cb);
    }
    g_st.clears++;
}
static void clear_color(const p_clear_color *c) {
    if (S->render_skip) { if (g_pd) PD("colour clear skipped by conditional rendering, slot %d", c->index); return; }
    if (!P.valid) pass_targets();
    int i = c->index;
    if (i < 0 || i >= 8 || !P.cv[i]) { if (i < 0 || i >= S->nrt || !S->has_ct[i]) RED_ONCE(20, "colour clear of target %d, which is not set", i); return; }
    unsigned ch = fmt_channels(P.cf[i]);
    if ((c->mask & ch) == 0) return;
    VkRect2D r; if (!scissor_rect(P.cw[i], P.ch[i], &r)) return;
    if ((c->mask & ch) != ch) {   // some channels kept: a clear draw through the channel mask (nvn_mtl.m clear_color_tri)
        int kind = fmt_int_kind(P.cf[i]); uint32_t v[4];
        for (int k = 0; k < 4; k++) { float f = c->rgba[k]; int32_t si;   // integer targets take the value converted, as a clear does
            if (kind == 1) v[k] = f > 0 ? (f < 4294967040.f ? (uint32_t)f : 0xffffffffu) : 0;
            else if (kind == 2) { si = !(f == f) ? 0 : f >= 2147483520.f ? INT32_MAX : f <= -2147483648.f ? INT32_MIN : (int32_t)f; memcpy(&v[k], &si, 4); }
            else memcpy(&v[k], &f, 4); }
        { static int n; if (!n++) VKLOG("colour clear with channel mask %#x: drawn through the mask (the first of its kind)", c->mask); }
        clear_draw(P.ci[i], P.cf[i], P.clv[i], P.cl0[i], P.cnl[i], 0, kind, c->mask & ch, 0, 0, r, v, 0, 0);
    } else { clear_pass(P.cv[i], P.cf[i], 0, 0, 0, r, P.cnl[i], clear_color_value(P.cf[i], c->rgba, NULL, 0)); if (P.cz[i]) cz_land(vks_cb()); }   // a stand-in's clear lands at once
    PD("clear c%d ser%llu to %g,%g,%g,%g mask %#x rect %d,%d %ux%u", i, (unsigned long long)P.ci[i]->serial, c->rgba[0], c->rgba[1], c->rgba[2], c->rgba[3], c->mask, r.offset.x, r.offset.y, r.extent.width, r.extent.height);
}
static void clear_ds(const p_clear_ds *c) {
    if (S->render_skip) { if (g_pd) PD("depth-stencil clear skipped by conditional rendering"); return; }
    if (!P.valid) pass_targets();
    if (!P.dv) return;
    int cd = c->depth_mask && P.hd; unsigned sm = (unsigned)c->stencil_mask & 0xff; int cs = sm && P.hs;
    if (!cd && !cs) return;
    VkRect2D r; if (!scissor_rect(P.dw, P.dh, &r)) return;
    VkClearValue v; v.depthStencil.depth = c->depth < 0 ? 0 : c->depth > 1 ? 1 : c->depth; v.depthStencil.stencil = (uint32_t)c->stencil & 0xff;
    if (cs && sm != 0xff) {   // some stencil bits kept: a clear draw replacing the masked bits, and depth when it is cleared too (nvn_mtl.m clear_ds_tri)
        { static int n; if (!n++) VKLOG("stencil clear with mask %#x: drawn through the mask (the first of its kind)", sm); }
        clear_draw(P.di, P.df, P.dlv, P.dl0, P.dnl, 1, 0, 0, cd, sm, r, NULL, v.depthStencil.depth, v.depthStencil.stencil);
    } else clear_pass(P.dv, P.df, 1, cd, cs, r, P.dnl, v);
    PD("clear depth %d (%g) stencil %d (%u)", cd, c->depth, cs, (unsigned)c->stencil);
}

// ---------- Descriptors (nvn_mtl.m encode_args_) ----------
static inline uint64_t tex_slot_h(int st, unsigned reg) {   // nvn_mtl.m tex_slot_h: combined slots past 31 share their c2 word with an image slot
    return reg >= 32 && reg - 32 < DMSH_C2_IMG_SLOTS && S->img[st][reg - 32] ? S->img[st][reg - 32] : reg < NTEX ? S->tex[st][reg] : 0;
}
static VkSampler samp_get(int sid) {
    samp_par p;
    if (sid <= 0 || !vkt_samp_copy(sid, &p)) return R0.samp;
    VkSampler s = vkt_sampler(&p);
    return s ? s : R0.samp;
}
static int nvn_target_of(VkImageViewType vt, int ms) {
    switch (vt) {
    case VK_IMAGE_VIEW_TYPE_1D: return NVN_TEXTURE_TARGET_1D; case VK_IMAGE_VIEW_TYPE_1D_ARRAY: return NVN_TEXTURE_TARGET_1D_ARRAY;
    case VK_IMAGE_VIEW_TYPE_3D: return NVN_TEXTURE_TARGET_3D; case VK_IMAGE_VIEW_TYPE_CUBE: return NVN_TEXTURE_TARGET_CUBEMAP; case VK_IMAGE_VIEW_TYPE_CUBE_ARRAY: return NVN_TEXTURE_TARGET_CUBEMAP_ARRAY;
    case VK_IMAGE_VIEW_TYPE_2D_ARRAY: return ms ? NVN_TEXTURE_TARGET_2D_MULTISAMPLE_ARRAY : NVN_TEXTURE_TARGET_2D_ARRAY;
    default: return ms ? NVN_TEXTURE_TARGET_2D_MULTISAMPLE : NVN_TEXTURE_TARGET_2D;
    }
}
static VkImageViewType view_type_of_target(int target, VkImageViewType dflt) {
    switch (target) {
    case NVN_TEXTURE_TARGET_1D: return VK_IMAGE_VIEW_TYPE_1D; case NVN_TEXTURE_TARGET_1D_ARRAY: return VK_IMAGE_VIEW_TYPE_1D_ARRAY; case NVN_TEXTURE_TARGET_3D: return VK_IMAGE_VIEW_TYPE_3D;
    case NVN_TEXTURE_TARGET_2D_ARRAY: case NVN_TEXTURE_TARGET_2D_MULTISAMPLE_ARRAY: return VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    case NVN_TEXTURE_TARGET_CUBEMAP: return VK_IMAGE_VIEW_TYPE_CUBE; case NVN_TEXTURE_TARGET_CUBEMAP_ARRAY: return VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
    case NVN_TEXTURE_TARGET_2D: case NVN_TEXTURE_TARGET_2D_MULTISAMPLE: case NVN_TEXTURE_TARGET_RECTANGLE: return VK_IMAGE_VIEW_TYPE_2D;
    }
    return dflt;
}
// The sampled view of texture ID tid as binding b declares it (a 2D texture read as a 2D array and so on: the view's type is the shader's, nvn_mtl.m tex_fit)
// A format of the shader's numeric class (VKS_CT_*) with the same bits: 32-bit components between float, uint and int, 8- and 16-bit integers between uint and
// int (Maxwell hands the shader the register bits; Vulkan wants the view's class to match the declared one). -1 when it already matches or no format keeps the bits
int vkr_fmt_as_ct(int f, int ct) {
    static const int base[4] = {NVN_FORMAT_R8UI, NVN_FORMAT_RG8UI, NVN_FORMAT_RGB8UI, NVN_FORMAT_RGBA8UI};   // 8UI 8I 16F 16 16SN 16UI 16I 32F 32UI 32I
    for (int g = 0; g < 4; g++) {
        int i = f - base[g]; if (i < 0 || i > 9) continue;
        int cls = i == 0 || i == 5 || i == 8 ? VKS_CT_UINT : i == 1 || i == 6 || i == 9 ? VKS_CT_INT : VKS_CT_FLOAT;
        if (cls == ct) return -1;
        if (i >= 7) return base[g] + (ct == VKS_CT_FLOAT ? 7 : ct == VKS_CT_UINT ? 8 : 9);
        if (ct != VKS_CT_FLOAT && cls != VKS_CT_FLOAT) return base[g] + (i <= 1 ? 0 : 5) + (ct == VKS_CT_INT);
        return -1;
    }
    return -1;
}
// g_cur_sh (declared above wb_add): the shader whose descriptor set write_set is filling (for the messages below)
// Depth comparison on a colour texture: the game binds its default 1x1 / 8x8 black and white textures to the shadow samplers of lights without shadows. Vulkan
// leaves that undefined (VUID-vkCmdDrawIndexed-None-06479, in gameplay); the GPU the game was made for compares with the texel's red channel. A 1x1 depth image
// holding the red value of the texture's first texel stands in, one per value (M6), viewed as the shader declares it (M6 phase B: a 2D view under an arrayed or cube
// declaration was VUID-vkCmdDrawIndexed-viewType-07752): six cube-compatible layers, views 2D, 2D array, cube, cube array
typedef struct { float v; VkImage img; vk_alloc mem; VkImageView view[4]; } dcmp_twin;
static dcmp_twin g_dct[8]; static int g_ndct;
static vk_hmap g_dct_of = {8};   // texture serial → its value + 1 (0: not read yet)
static int read_u32(uint64_t a, uint32_t *v);
// NXRT_VK_CMP_READS=1 (test, slow): at each place the replay reads guest memory on the CPU, the bytes now against the bytes once the GPU has finished
// everything recorded so far; a difference means the read depends on GPU work still running (counted and logged per kind). Kinds: 0 render condition,
// 1 storage buffer address in a uniform buffer, 2 multi-draw count, 3 indirect index count, 4 indirect dispatch size, 5 base instance
static void split_now(void);
static void cmp_read(int kind, uint64_t a, uint32_t n) {
    static int on = -1; if (on < 0) on = vkc_int("cmp_reads", 0);
    if (!on || !a || n > 64) return;
    static const char *nm[] = {"render condition", "storage buffer address in a uniform buffer", "multi-draw count", "indirect index count", "indirect dispatch size", "base instance"};
    static uint64_t seen[6], diff[6], t; uint32_t b[16], w;
    for (uint32_t i = 0; i < n / 4; i++) if (!read_u32(a + 4 * i, &b[i])) return;
    split_now(); vks_finish(); seen[kind]++;
    for (uint32_t i = 0; i < n / 4; i++) if (read_u32(a + 4 * i, &w) && w != b[i]) {
        if (diff[kind]++ < 8) VKLOG("cmp_reads: %s at %#llx word %u was %#x, %#x once the GPU finished (pool flags %#x)", nm[kind], (unsigned long long)a, i, b[i], w, vkm_pool_flags_at(a));
        break; }
    if (now_ns() - t > 5000000000ull) { t = now_ns(); VKLOG("cmp_reads: differing / looked at: rc %llu/%llu, sbuf_ubo %llu/%llu, mdi %llu/%llu, icount %llu/%llu, dispatch %llu/%llu, binst %llu/%llu",
        (unsigned long long)diff[0], (unsigned long long)seen[0], (unsigned long long)diff[1], (unsigned long long)seen[1], (unsigned long long)diff[2], (unsigned long long)seen[2],
        (unsigned long long)diff[3], (unsigned long long)seen[3], (unsigned long long)diff[4], (unsigned long long)seen[4], (unsigned long long)diff[5], (unsigned long long)seen[5]); }
}
static VkImageView dcmp_view(vkt_image *im, VkImageViewType vt) {
    int vi = vt == VK_IMAGE_VIEW_TYPE_2D ? 0 : vt == VK_IMAGE_VIEW_TYPE_2D_ARRAY ? 1 : vt == VK_IMAGE_VIEW_TYPE_CUBE ? 2 : vt == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY && g_vk.f10.imageCubeArray ? 3 : -1;
    if (vi < 0) return VK_NULL_HANDLE;
    uint64_t k = im->serial; uintptr_t got = (uintptr_t)vk_hm_get(&g_dct_of, &k);
    float v = 1.0f;
    if (got) memcpy(&v, &(uint32_t){(uint32_t)(got - 1)}, 4);
    else {
        // the first texel: from storage for a texture read from guest memory (its upload may still be in this submission's command buffers: a readback now
        // would see the image before it), else read back; texel (0, 0) is the first bytes in the block-linear layout too
        uint8_t px[16] = {0}; NVNcopyRegion rr = {0, 0, 0, 1, 1, 1}; uint8_t rgba[4] = {255, 0, 0, 0}; int got = -1;
        if (!(im->fi->flags & VKF_COMPRESSED) && im->fi->vbpb <= 16) {
            if (im->cls == VKT_STORAGE && im->mem) { uint32_t w[4]; got = 0; for (unsigned q = 0; q < (im->fi->vbpb + 3) / 4 && !got; q++) got = !read_u32((uint64_t)(uintptr_t)im->mem + 4 * q, &w[q]); if (!got) memcpy(px, w, im->fi->vbpb); got = -got; }
            else got = vkt_readback_region(im, 0, 0, &rr, px, im->fi->vbpb);
        }
        if (!got && !vks_to_rgba8(im->fi->vk, px, 1, rgba)) v = rgba[0] / 255.0f;
        uint32_t bits; memcpy(&bits, &v, 4); vk_hm_put(&g_dct_of, &k, (void *)(uintptr_t)((uintptr_t)bits + 1));
        VKLOG("depth comparison on a colour texture (ser%llu %s %ux%u; shader %s): compared with its red channel, %.3f", (unsigned long long)im->serial, im->fi->name, im->w, im->h,
              g_cur_sh ? g_cur_sh->key : "?", v);
    }
    for (int i = 0; i < g_ndct; i++) if (g_dct[i].v == v) return g_dct[i].view[vi];
    if (g_ndct == 8) return VK_NULL_HANDLE;
    dcmp_twin *t = &g_dct[g_ndct];
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT, VK_IMAGE_TYPE_2D, VK_FORMAT_D32_SFLOAT, {1, 1, 1}, 1, 6, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL,
                            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED};
    if (vkCreateImage(g_vk.dev, &ci, NULL, &t->img) != VK_SUCCESS) return VK_NULL_HANDLE;
    VkMemoryRequirements mr; vkGetImageMemoryRequirements(g_vk.dev, t->img, &mr);
    if (vk_alloc_mem(&mr, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, &t->mem)) { vkDestroyImage(g_vk.dev, t->img, NULL); return VK_NULL_HANDLE; }
    vkBindImageMemory(g_vk.dev, t->img, t->mem.mem, t->mem.off);
    static const VkImageViewType vts[4] = {VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_IMAGE_VIEW_TYPE_CUBE, VK_IMAGE_VIEW_TYPE_CUBE_ARRAY};
    for (int i = 0; i < 4; i++) {
        if (i == 3 && !g_vk.f10.imageCubeArray) continue;
        VkImageViewCreateInfo vci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, t->img, vts[i], VK_FORMAT_D32_SFLOAT, {0}, {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, i < 2 ? 1u : 6u}};
        if (vkCreateImageView(g_vk.dev, &vci, NULL, &t->view[i]) != VK_SUCCESS) return VK_NULL_HANDLE;
    }
    VkCommandBuffer cb = vk_once_begin(); VkImageSubresourceRange sr = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 6};
    vk_image_barrier(cb, t->img, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    vkCmdClearDepthStencilImage(cb, t->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &(VkClearDepthStencilValue){v, 0}, 1, &sr);
    vk_image_barrier(cb, t->img, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                     VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_SHADER_READ_BIT);
    if (vk_once_end(cb)) return VK_NULL_HANDLE;
    t->v = v; g_ndct++;
    return t->view[vi];
}
static VkImageView tex_view(int tid, const vks_bind *b, VkImageLayout *layout, vkt_image **out_im) {
    vkt_reg r; *out_im = NULL;
    int pool_n = vkt_pool_n();
    if (tid <= 0 || (pool_n && tid >= pool_n) || !vkt_reg_copy(tid, &r) || r.gone) return VK_NULL_HANDLE;
    if (r.t.d.target == NVN_TEXTURE_TARGET_BUFFER) { RED_ONCE(30, "a buffer texture in a slot a shader samples as an image: it reads 0 (nvn_mtl.m: dummy)"); return VK_NULL_HANDLE; }
    vkt_image *im = vkt_resolve(&r.t);
    if (!im) return VK_NULL_HANDLE;
    // NXRT_VK_TWINLOG=1 (test): a texture whose resolved image is another serial or format (an alias at its memory, a twin), once per texture ID (2026-11-28)
    { static int tl = -1; if (tl < 0) { const char *e = getenv("NXRT_VK_TWINLOG"); tl = e && *e == '1'; }
      if (tl && (im->serial != r.t.serial || im->d.format != r.t.d.format)) { static uint8_t said[1 << 17]; if (tid < (1 << 17) && !said[tid]) { said[tid] = 1;
          VKLOG("twin: texture ID %d ser%llu fmt %#x %ux%u lv%u at %p resolves to image ser%llu fmt %#x %ux%u lv%u (shader %s binding %u)", tid, (unsigned long long)r.t.serial, r.t.d.format,
                r.t.d.width, r.t.d.height, r.t.d.levels, (const void *)r.t.mem, (unsigned long long)im->serial, im->d.format, im->w, im->h, im->levels, g_cur_sh ? g_cur_sh->key : "?", b->binding); } } }
    view_t v = r.has_view ? r.v : (view_t){0}; int use = r.has_view;
    if (!v.set_format && im->d.format != r.t.d.format) { v.set_format = 1; v.format = (uint16_t)r.t.d.format; use = 1; }   // the texture is the image's twin in another format (vk_tex.c key_of)
    VkImageViewType have = v.set_target ? view_type_of_target(v.target, im->vtype) : im->vtype;
    // NXRT_VK_TYPELOG=1 (test, 2026-12-04): a texture bound under another view type than the shader declares, once per shader + binding: what the translator's
    // 2D guess for a texture with no answer ("has no type in the answer table, using 2D", e.g. a size query alone) really meets
    { static int tl = -1; if (tl < 0) { const char *e = getenv("NXRT_VK_TYPELOG"); tl = e && *e == '1'; }
      if (tl && have != b->vtype && g_cur_sh) {
          static vk_hmap seen = {8}; uint64_t k = 1469598103934665603ull;
          for (const char *c = g_cur_sh->key; *c; c++) k = (k ^ (uint8_t)*c) * 1099511628211ull;
          k ^= (uint64_t)b->binding << 56;
          if (!vk_hm_get(&seen, &k)) { vk_hm_put(&seen, &k, (void *)1);
              VKLOG("typelog: shader %s binding %u declares view type %d, texture ID %d ser%llu is view type %d (%ux%u depth %u layers %u)", g_cur_sh->key, b->binding,
                    (int)b->vtype, tid, (unsigned long long)im->serial, (int)have, im->w, im->h, im->depth, im->layers); } } }
    if (have != b->vtype) { v.set_target = 1; v.target = (uint8_t)nvn_target_of(b->vtype, b->ms); use = 1; }
    if ((im->vtype == VK_IMAGE_VIEW_TYPE_3D) != (b->vtype == VK_IMAGE_VIEW_TYPE_3D)) {
        // 2D_ARRAY_COMPATIBLE alone only permits attachment views. sampled slices need the EXT feature and image flag;
        // 2D-array descriptors of 3D images remain forbidden (VUID-VkDescriptorImageInfo-imageView-06712).
        if (im->vtype == VK_IMAGE_VIEW_TYPE_3D && b->vtype == VK_IMAGE_VIEW_TYPE_2D && g_vk.has.sampler_2d_of_3d) {
            if (!v.set_layers) { v.set_layers = 1; v.min_layer = 0; v.nlayers = 1; }
            { static int n; if (n++ < 12) VKLOG("sampled 3D slice: ser%llu %ux%ux%u mip %u layer %u shader %s binding %u", (unsigned long long)im->serial,
                im->w, im->h, im->depth, v.set_levels ? v.base_level : 0, v.min_layer, g_cur_sh ? g_cur_sh->key : "?", b->binding); }
        } else {
            RED_ONCE(31, "a 3D texture read as another type, or the reverse (texture ID %d, ser%llu %ux%ux%u view type %d; shader %s binding %u declares view type %d): it reads 0", tid,
                     (unsigned long long)im->serial, im->w, im->h, im->depth, (int)have, g_cur_sh ? g_cur_sh->key : "?", b->binding, (int)b->vtype);
            return VK_NULL_HANDLE; }
    }
    if (b->depth && !(im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT)) {
        VkImageView dv = dcmp_view(im, b->vtype);
        if (dv) { *layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL; return dv; }
    }
    int cf = vkr_fmt_as_ct(v.set_format ? v.format : r.t.d.format, b->ct);
    if (cf >= 0 && !(im->aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT))) { v.set_format = 1; v.format = (uint16_t)cf; use = 1; }
    *layout = im->rest; *out_im = im; td_note(im);
    return vkt_view(im, use ? &v : NULL, r.t.set_swz, r.t.swz);
}
// Per-submission memo of tex_view and samp_get: a slot's registration, its image and view are the same for every draw of a submission
// unless the game registers or releases something meanwhile (g_vkt_reg_gen). About 15,000 texture bindings a race frame went through
// the registration copy, image resolve and view lookup each time. NXRT_VK_TEX_MEMO=0 turns it off
extern volatile LONG g_vkt_reg_gen;
typedef struct { uint64_t key; uint32_t sub; LONG gen; VkImageView view; VkImageLayout layout; vkt_image *im; } tex_memo_e;
static tex_memo_e g_tmemo[8192]; static struct { uint32_t key; uint32_t sub; LONG gen; VkSampler s; } g_smemo[2048]; static uint32_t g_memo_sub = 1;
static int memo_on(void) { static int v = -1; if (v < 0) v = vkc_int("tex_memo", 1); return v; }
static VkImageView tex_view_m(int tid, const vks_bind *b, VkImageLayout *layout, vkt_image **out_im) {
    if (!memo_on() || tid <= 0) return tex_view(tid, b, layout, out_im);
    uint64_t key = (uint64_t)(uint32_t)tid | (uint64_t)(b->vtype & 0xff) << 32 | (uint64_t)(b->ms & 1) << 40 | (uint64_t)(b->depth & 1) << 41 | (uint64_t)(b->ct & 0xff) << 42;
    LONG gen = g_vkt_reg_gen; uint64_t h = key * 0x9E3779B97F4A7C15ull; tex_memo_e *e = &g_tmemo[h >> 51];
    if (e->key == key && e->sub == g_memo_sub && e->gen == gen) { *layout = e->layout; *out_im = e->im; return e->view; }
    VkImageView v = tex_view(tid, b, layout, out_im);
    if (g_vkt_reg_gen == gen) { e->key = key; e->sub = g_memo_sub; e->gen = gen; e->view = v; e->layout = *layout; e->im = *out_im; }
    return v;
}
static VkSampler samp_get_m(int sid) {
    if (!memo_on() || sid <= 0) return samp_get(sid);
    LONG gen = g_vkt_reg_gen; uint32_t i = ((uint32_t)sid * 2654435761u) >> 21;
    if (g_smemo[i].key == (uint32_t)sid && g_smemo[i].sub == g_memo_sub && g_smemo[i].gen == gen) return g_smemo[i].s;
    VkSampler s = samp_get(sid);
    if (g_vkt_reg_gen == gen) { g_smemo[i].key = (uint32_t)sid; g_smemo[i].sub = g_memo_sub; g_smemo[i].gen = gen; g_smemo[i].s = s; }
    return s;
}
static VkImageView img_view(int tid, const vks_bind *b) {   // a storage image: one level, identity swizzle, a format storage allows
    vkt_reg r;
    if (tid <= 0 || !vkt_reg_copy(tid, &r) || r.gone || r.t.d.target == NVN_TEXTURE_TARGET_BUFFER) return VK_NULL_HANDLE;
    { void nvn_pool_gpu_written(const void *pool); nvn_pool_gpu_written(r.t.pool); }
    vkt_image *im = vkt_resolve(&r.t);
    if (!im) return VK_NULL_HANDLE;
    if (!(im->usage & VK_IMAGE_USAGE_STORAGE_BIT) && vkt_want_image(&r.t)) { vkt_set_carry_cb(P.open ? VK_NULL_HANDLE : vks_cb()); im = vkt_resolve(&r.t); vkt_set_carry_cb(VK_NULL_HANDLE); }   // bound as an image without the IMAGE flag: an image with storage use from here on (vk_tex.c)
    // A texture read from its storage (CPU-written before its first use) only gets storage use as a GPU texture: Star Fox fills its two 64x64x64 colour LUTs with a compute
    // kernel right after the CPU wrote them, once at start; lost, the LUTs stayed zero and every frame was black. As vkt_to_gpu for render targets (NXRT_VK_TO_GPU)
    if (im && !(im->usage & VK_IMAGE_USAGE_STORAGE_BIT) && im->cls == VKT_STORAGE) { vkt_want_image(&r.t); if (vkt_to_gpu(&r.t)) im = vkt_resolve(&r.t); }
    if (!im) return VK_NULL_HANDLE;
    if (!(im->usage & VK_IMAGE_USAGE_STORAGE_BIT)) { RED_ONCE(32, "image binding of texture ID %d (ser %llu, %ux%u, format %#x, flags %#x, %s) whose image has no storage use: writes are lost", tid, (unsigned long long)r.t.serial, r.t.d.width, r.t.d.height, r.t.d.format, r.t.d.flags, im->cls == VKT_STORAGE ? "read from guest memory" : "a GPU texture"); return VK_NULL_HANDLE; }
    uint32_t level = r.has_view && r.v.set_levels ? r.v.base_level : 0, b0 = r.has_view && r.v.set_layers ? r.v.min_layer : 0;
    VkFormat f = vkf_unorm_of(vkf_view_format(r.t.d.format, r.has_view && r.v.set_format ? r.v.format : r.t.d.format));
    VkImageViewType vt = b->vtype;
    if (vt == VK_IMAGE_VIEW_TYPE_CUBE || vt == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY) vt = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    im->content = 1; td_note(im);
    // a linear texture the CPU can read, written by a shader as an image: read back after the submission like a linear render target.
    // NXRT_VK_IMG_READBACK=0 turns it off (NXRT_VK_WATCH_MEM still logs it then)
    { void rt_readback_note_img(const tex_t *, const view_t *, int); if (!vkc_int("img_readback", 1)) { void watch_mem_tex_pub(const tex_t *); watch_mem_tex_pub(&r.t); } }
    // not for a texture read from its storage (vk_tex.c gives one flagged IMAGE storage use): the CPU's copy is the one that counts, and reading the image back put
    // older pixels over what the CPU had written since (Mario Tennis Fever's glyph cache: "End Practice" drew as "End ractce")
    if (vkc_int("img_readback", 1) && im->cls != VKT_STORAGE) { void rt_readback_note_img(const tex_t *, const view_t *, int); rt_readback_note_img(&r.t, &r.v, r.has_view); }
    return vkt_view_raw_(im, f, vt, level, 1, b0, vt == VK_IMAGE_VIEW_TYPE_2D || vt == VK_IMAGE_VIEW_TYPE_1D || vt == VK_IMAGE_VIEW_TYPE_3D ? 1 : 0, VK_IMAGE_ASPECT_COLOR_BIT, NULL);
}
static VkBufferView tbuf_view(int tid, int ct) {   // a buffer texture: a texel buffer view over the pool mirror, in the shader's numeric class when the bits allow
    vkt_reg r;
    if (tid <= 0 || !vkt_reg_copy(tid, &r) || r.gone || r.t.d.target != NVN_TEXTURE_TARGET_BUFFER || !r.t.mem) return VK_NULL_HANDLE;
    int cf = vkr_fmt_as_ct(r.t.d.format, ct);
    const vkf_info *fi = vkf_get(cf >= 0 ? cf : r.t.d.format);
    if (!fi || !fi->vk || fi->conv != VKF_COPY) { RED_ONCE(33, "buffer texture format %#x has no texel buffer format", r.t.d.format); return VK_NULL_HANDLE; }
    uint64_t n = (uint64_t)r.t.d.width * fi->bpb; if (!n) return VK_NULL_HANDLE;
    if (n / fi->bpb > g_vk.props.limits.maxTexelBufferElements) n = (uint64_t)g_vk.props.limits.maxTexelBufferElements * fi->bpb;
    VkBuffer b; VkDeviceSize o;
    if (!vkm_use((uint64_t)(uintptr_t)r.t.mem, n, &b, &o)) return VK_NULL_HANDLE;
    if (o % g_vk.props.limits.minTexelBufferOffsetAlignment) { RED_ONCE(34, "buffer texture at an offset Vulkan cannot view (%#llx)", (unsigned long long)o); return VK_NULL_HANDLE; }
    VkBufferViewCreateInfo ci = {VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO, NULL, 0, b, fi->vk, o, n};
    VkBufferView v = VK_NULL_HANDLE;
    if (vkCreateBufferView(g_vk.dev, &ci, NULL, &v) == VK_SUCCESS) view_keep(v);
    return v;
}
static int c0_ssbo_base(int st) { return st == 0 ? DMSH_C0_SSBO_VS : st == 1 ? DMSH_C0_SSBO_PS : st == 2 ? DMSH_C0_SSBO_GS : st == 5 ? DMSH_C0_SSBO_CS : -1; }
static uint32_t g_draw_binst, g_dispatch_dim[3];
static void put_range(uint8_t *d, unsigned off, uint64_t a, uint64_t n) { if (off + 12 <= DMSH_DRV_SIZE) { uint32_t s = (uint32_t)n; memcpy(d + off, &a, 8); memcpy(d + off + 8, &s, 4); } }
// A driver segment as the shader reads it (dmsh_abi.h): c0 the buffer tables and per-draw words, c2 the handle tables
// Where the compute driver bank (c0) of the dispatch being recorded sits: its dispatch words are filled on the GPU for an indirect dispatch (dispatch_c0_gpu)
static VkBuffer g_c0_buf; static VkDeviceSize g_c0_off;
static void drv_fill(uint8_t *d, const vks_shader *sh, int st, int bank) {
    memset(d, 0, DMSH_DRV_SIZE);
    if (bank == 0) {
        if (sh->s2cs) {   // the Switch 2 compute bank, packed per program: [0x10][uniforms 16 B each][storage 16 B each][textures 8 B each][images 8 B each]
            for (int r = 0; r < 16 && 0x10u + 16u * r + 16 <= sh->s2_ssbo_base; r++) put_range(d, 0x10 + 16 * r, S->ubo[5][r].addr, S->ubo[5][r].size);
            for (int r = 0; r < 16 && sh->s2_ssbo_base + 16u * r + 16 <= sh->s2_tex_base; r++) put_range(d, sh->s2_ssbo_base + 16 * r, S->ssbo[5][r].addr, S->ssbo[5][r].size);
            for (uint32_t r = 0; r < sh->s2_ntex && sh->s2_tex_base + 8 * r + 4 <= DMSH_DRV_SIZE; r++) { uint32_t h = (uint32_t)S->tex[5][r]; memcpy(d + sh->s2_tex_base + 8 * r, &h, 4); }
            for (uint32_t r = 0; r < 8 && sh->s2_tex_base + 8 * (sh->s2_ntex + r) + 4 <= DMSH_DRV_SIZE; r++) { uint32_t h = (uint32_t)S->img[5][r]; memcpy(d + sh->s2_tex_base + 8 * (sh->s2_ntex + r), &h, 4); }
            return;
        }
        int base = c0_ssbo_base(st);
        if (base >= 0) for (int r = 0; r < DMSH_C0_SSBO_SLOTS; r++) put_range(d, base + DMSH_C0_ROW * r, S->ssbo[st][r].addr, S->ssbo[st][r].size);
        if (st != 5) {
            const float max_point = 2047.0f; memcpy(d + DMSH_C0_POINT_SIZE, &max_point, 4);   // Maxwell's point size limit (nvn_mtl.m)
            memcpy(d + DMSH_C0_BASE_INSTANCE, &g_draw_binst, 4);                              // the draw's base instance, which GLSLC adds to the instance ID
        }
        if (st == 1) { d[DMSH_C0_SAMPLE_TABLE] = 0x88; }                                     // one sample at the pixel's centre (nvn_mtl.m c0_sample_rows)
        if (st == 5) {
            memcpy(d + DMSH_C0_DISPATCH, g_dispatch_dim, 12); memcpy(d + DMSH_C0_DISPATCH_NVN2, g_dispatch_dim, 12);
            for (int r = 0; r < DMSH_C0_CS_UBO_SLOTS; r++) put_range(d, DMSH_C0_CS_UBO + DMSH_C0_ROW * r, S->ubo[5][r].addr, S->ubo[5][r].size);
        }
    } else {
        const uint64_t *tx = S->tex[st], *im = S->img[st];
        for (int r = 0; r < DMSH_C2_IMG_SLOTS; r++) { uint32_t v = (uint32_t)im[r]; memcpy(d + DMSH_C2_IMG + DMSH_C2_ROW * r, &v, 4); }
        for (int r = 0; r < DMSH_C2_TEX_SLOTS; r++) {
            if (r >= 32 && (!tx[r] || (r - 32 < DMSH_C2_IMG_SLOTS && im[r - 32]))) continue;
            uint32_t v = (uint32_t)tx[r]; memcpy(d + DMSH_C2_TEX + DMSH_C2_ROW * r, &v, 4);
        }
        for (int r = 0; r < DMSH_C2_SEP_SLOTS; r++) { uint32_t v = (uint32_t)tx[NVN_SEPTEX_SLOT0 + r]; memcpy(d + DMSH_C2_SEPTEX + DMSH_C2_ROW * r, &v, 4); }
        for (int r = 0; r < DMSH_C2_SEP_SLOTS; r++) { uint32_t v = (uint32_t)S->samp[st][r]; memcpy(d + DMSH_C2_SAMP + DMSH_C2_ROW * r, &v, 4); }
    }
}
// A uniform range: the pool mirror at its offset (uploaded as needed), else a copy (offsets Vulkan cannot bind), else zeros
static VkDescriptorBufferInfo ubo_info(const p_bind_buf *u) {
    VkDescriptorBufferInfo zero = {R0.zero, 0, ZERO_SIZE};
    if (!u->addr || !u->size) return zero;
    VkDeviceSize n = u->size > g_vk.props.limits.maxUniformBufferRange ? g_vk.props.limits.maxUniformBufferRange : u->size;
    VkBuffer b; VkDeviceSize o;
    if (!vkm_use(u->addr, n, &b, &o)) { RED_ONCE(40, "a uniform buffer at %#llx is in no memory pool: it reads zeros", (unsigned long long)u->addr); return zero; }
    if (o % g_vk.props.limits.minUniformBufferOffsetAlignment) {
        RED_ONCE(41, "a uniform buffer at an address Vulkan cannot bind (%#llx): read from a copy of guest memory", (unsigned long long)u->addr);
        uint8_t *p = arena(n, g_vk.props.limits.minUniformBufferOffsetAlignment, &b, &o);
        if (!p) return zero;
        memcpy(p, (const void *)nxrt_g2h(u->addr), (size_t)n);
    }
    return (VkDescriptorBufferInfo){b, o, n};
}
// A stage's descriptor set serves the next draw too when nothing it is made of has changed (gamectl set set_reuse 0, NXRT_VK_SET_REUSE=0: a new set every draw).
// g_bver[st] moves with every bind record that changes stage st's uniform, storage, texture, sampler or image slots or the push constants; the set is also
// made again for another shader, another submission slot (its descriptor pool goes with the slot), another queue's state, a texture (de)registration,
// a memory pool coming or going, or another base instance (c0 holds it). Shaders whose set depends on more never reuse: storage buffers or images the
// shader writes (each use notes a write-back), storage buffers whose address is read from guest memory (VKB_SBUF_UBO), and anything unknown
static uint64_t g_bver[6];
static uint64_t g_n_set_reused;
static struct { const vks_shader *sh; const void *rs; uint64_t ver, seq; LONG regen; uint32_t pgen, binst; VkDescriptorSet ds; } g_lset[6];
static int set_reusable(const vks_shader *sh) {
    if (!sh->ds_reuse) {
        int ok = 1;
        for (int i = 0; i < sh->nb && ok; i++) { const vks_bind *b = &sh->b[i];
            if (b->rw || b->kind == VKB_IMG || b->kind == VKB_SBUF_UBO || b->kind == VKB_GMEM_MAP || b->kind == VKB_GMEM_LOG || b->kind == VKB_UNKNOWN || b->count != 1) ok = 0;
            if (sh->stage == VKS_CS && b->kind == VKB_SBUF && (stage_ro_kb() > 0 || stage_rw_kb() > 0)) ok = 0; }   // staged read-only storage buffers are copied at every dispatch (stage_ro)
        ((vks_shader *)sh)->ds_reuse = ok ? 1 : 2;
    }
    return sh->ds_reuse == 1;
}
// Descriptor set of stage st's shader, filled from the current bindings
static int g_dl_on = -1; static uint64_t g_dl_frame;   // NXRT_VK_DRAWLOG (draw_log below): the frame of the last present
static char g_dl[8][17]; static int g_ndl;
static int dl_find(const char *key) {   // which NXRT_VK_DRAWLOG key this is (-1: none); reads the list the first time
    if (g_dl_on < 0) { g_dl_on = 0; const char *e = getenv("NXRT_VK_DRAWLOG");
        while (e && *e && g_ndl < 8) { if (strlen(e) >= 16) { memcpy(g_dl[g_ndl], e, 16); g_dl[g_ndl][16] = 0; g_ndl++; } e = strchr(e, ','); if (e) e++; }
        g_dl_on = g_ndl > 0; }
    if (key) for (int k = 0; k < g_ndl; k++) if (!strcmp(key, g_dl[k])) return k;
    return -1;
}
static char g_vsnote[256]; static size_t g_vsnote_n;   // the vertex shader's bindings of the draw being recorded (full checkpoints): vk_ck_note
static void vsnote(const char *fmt, ...) {
    if (g_vsnote_n >= sizeof g_vsnote - 1) return;
    va_list ap; va_start(ap, fmt); int k = vsnprintf(g_vsnote + g_vsnote_n, sizeof g_vsnote - g_vsnote_n, fmt, ap); va_end(ap);
    if (k > 0) g_vsnote_n += (size_t)k; if (g_vsnote_n > sizeof g_vsnote - 1) g_vsnote_n = sizeof g_vsnote - 1;
}
// NXRT_VK_PHASES=1: where the replay's time goes, per frame, beside the "replay up to frame" line (exec = all records; draws, of them
// descriptor sets; dispatches; the commits in the middle of a submission)
enum { PH_EXEC, PH_DRAW, PH_WSET, PH_DISP, PH_SPLIT, PH_WS_ALLOC, PH_WS_UBO, PH_WS_SBUF, PH_WS_TEX, PH_WS_UPD, PH_N };
static uint64_t g_ph_ns[PH_N]; static int g_ph_on = -1;
static inline int ph_on(void) { if (g_ph_on < 0) g_ph_on = vkc_int("phases", 0); return g_ph_on; }
// "gamectl set a2c 0" / NXRT_VK_A2C=0: alpha to coverage off (diagnostics). Read through a cached pointer: it is asked on every draw
static inline int a2c_on(void) { static const volatile int *p; if (!p) p = vkc_ptr("a2c", 1); return *p; }
// in TSC cycles (a few ns a read; QueryPerformanceCounter's ~30 ns over ~100k reads a frame made the phases 3-4 ms slower than the replay they measured), ms at the report
#define PH_T() __builtin_ia32_rdtsc()
#define PH0() uint64_t ph0_ = ph_on() ? PH_T() : 0
#define PH1(i) do { if (ph0_) g_ph_ns[i] += PH_T() - ph0_; } while (0)
uint64_t vkm_use_cycles(void);   // vk_mem.c: cycles inside vkm_use with the phases on (the memory sync of every binding)
// ---------- Raw global memory: where the stores went ----------
// A store through a loaded pointer (vk_mem.c vkm_gmem_table) lands in a pool's mirror, at a place known only once the GPU has run it. The shader logs the guest page
// of every such store; the log is read once a frame. Pages seen there are learned (nxnative learns whole pools; pages are enough here, a miss costs one frame of
// write-back, not a wrong picture: the mirror has the bytes either way), and every draw or dispatch of a shader with a write log has the learned pages copied back to
// guest memory like any storage buffer it writes. A page not logged for GM_FORGET frames is forgotten.
enum { GM_PAGES = 2048, GM_RANGES = 96, GM_FORGET = 600, GM_GAP = 4 };
static struct { uint64_t page; uint64_t seen; } g_gmp[GM_PAGES]; static int g_ngmp;
static struct { uint64_t a, n; } g_gmr[GM_RANGES]; static int g_ngmr;
static uint64_t g_gm_load;   // the last frame a shader that loads through raw pointers was bound
int vkr_gmem_loads(void);
static uint64_t g_gm_frame, g_gm_used;   // the frame; the last frame a shader with a write log was bound
static int gmp_cmp(const void *a, const void *b) { uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b; return x < y ? -1 : x > y; }
static uint64_t g_gm_raw_val;   // the timeline value of the last submission with a shader that writes raw global memory (deferred binds: bind_handles_fresh)
static void gm_writes(int *swrites) {
    g_gm_used = g_gm_frame;
    { uint64_t v = vks_recording_value(); if (v > g_gm_raw_val) g_gm_raw_val = v; }
    if (!swrites) return;
    for (int i = 0; i < g_ngmr; i++) { wb_add(g_gmr[i].a, g_gmr[i].n); *swrites = 1; }
}
// 1: [a, a+n) touches a page shaders have written through loaded pointers (the write log, gm_frame) and such a shader's submission has not completed
static int gm_raw_inflight(uint64_t a, uint64_t n) {
    if (!g_ngmp || g_gm_raw_val <= atomic_load(&g_vk.tl_done)) return 0;
    for (uint64_t pg = a >> 12; pg <= (a + (n ? n : 1) - 1) >> 12; pg++) {
        int lo = 0, hi = g_ngmp - 1;   // g_gmp is sorted by page after every change (gm_frame)
        while (lo <= hi) { int m = (lo + hi) / 2; if (g_gmp[m].page == pg) return 1; if (g_gmp[m].page < pg) lo = m + 1; else hi = m - 1; }
    }
    return 0;
}
int vkr_gmem_loads(void) { return g_gm_load && g_gm_load + 2 >= g_gm_frame; }
static void gm_frame(uint64_t frame) {
    g_gm_frame = frame + 1;
    if (g_gm_used + 2 < g_gm_frame && !g_ngmp) return;
    static uint64_t pg[1024]; int full, n = vkm_gmem_log_take(pg, 1024, &full), changed = 0;
    if (full) RED_ONCE(61, "raw global memory: more than 1024 pages written through loaded pointers in a frame; some are not copied back to guest memory");
    for (int i = 0; i < n; i++) { int k = 0; while (k < g_ngmp && g_gmp[k].page != pg[i]) k++;
        if (k == g_ngmp) { VkBuffer b_; VkDeviceSize o_; if (g_ngmp == GM_PAGES || !vkm_addr(pg[i] << 12, 4096, &b_, &o_)) continue; g_gmp[g_ngmp++].page = pg[i]; changed = 1; VKC(VKC_GMEM_LEARN); }
        g_gmp[k].seen = g_gm_frame; }
    for (int k = 0; k < g_ngmp; ) { if (g_gmp[k].seen + GM_FORGET < g_gm_frame) { g_gmp[k] = g_gmp[--g_ngmp]; changed = 1; } else k++; }
    if (!changed) return;
    qsort(g_gmp, (size_t)g_ngmp, sizeof *g_gmp, gmp_cmp);
    g_ngmr = 0;
    for (int k = 0; k < g_ngmp; k++) { uint64_t a = g_gmp[k].page << 12; VkBuffer b_; VkDeviceSize o_;
        if (g_ngmr && a <= g_gmr[g_ngmr - 1].a + g_gmr[g_ngmr - 1].n + GM_GAP * 4096ull && vkm_addr(g_gmr[g_ngmr - 1].a, a + 4096 - g_gmr[g_ngmr - 1].a, &b_, &o_)) { g_gmr[g_ngmr - 1].n = a + 4096 - g_gmr[g_ngmr - 1].a; continue; }
        if (g_ngmr == GM_RANGES) { RED_ONCE(62, "raw global memory: the pages written through loaded pointers make more than %d ranges; the rest is not copied back to guest memory", GM_RANGES); break; }
        g_gmr[g_ngmr].a = a; g_gmr[g_ngmr].n = 4096; g_ngmr++; }
    { static int nlog; if (nlog++ < 12) VKLOG("raw global memory: %d pages in %d ranges are written through loaded pointers (copied back to guest memory with each such draw)", g_ngmp, g_ngmr); }
}
static VkDescriptorSet write_set_(const vks_shader *sh, int st, int *swrites);
extern volatile LONG g_vkt_reg_gen;
// ---------- The pool set: the game's texture and sampler pools as descriptors (vk_shader.c vksh_pool_dsl) ----------
// One set, written as the game registers textures and samplers and updated while bound. Element i of each texture binding is texture ID i viewed as that binding's
// type (nothing where the texture cannot be viewed so), element i of binding 0 sampler ID i. Brought up to date once a submission, before the first draw or dispatch
// of a shader that indexes the pools: the IDs registered or gone since (vk_tex.c vkt_reg_changes), the elements whose image left (vkt_retired: its views go with it),
// the samplers when one was registered. Every registered texture gets its image here, bound by a draw or not: the shader picks the ID on the GPU. Their images count
// as in use each frame (not evicted while a pool shader draws). NXRT_VK_POOLS=0 (gamectl set pools 0): the set is bound as it is and not written again (a test)
static struct { VkDescriptorPool dp; VkDescriptorSet set; int state, n; uint32_t nimg; LONG sgen, fgen; uint64_t seq, frame, writes, syncs, full; int have_s;
                struct bp_ent { VkImageView v[VKSH_POOL_TYPES]; vkt_image *im; } *e; VkSampler s[VKSH_POOL_SAMPLERS]; } g_bp;   // state: 0 not tried, 1 ready, 2 unavailable
static const VkImageViewType g_bp_vt[VKSH_POOL_TYPES] = {VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_IMAGE_VIEW_TYPE_CUBE, VK_IMAGE_VIEW_TYPE_3D};
enum { BP_BATCH = 256 };
static struct { VkWriteDescriptorSet w[BP_BATCH]; VkDescriptorImageInfo ii[BP_BATCH]; int n; } g_bpw;
static void bp_flush(void) { if (g_bpw.n) { vkUpdateDescriptorSets(g_vk.dev, (uint32_t)g_bpw.n, g_bpw.w, 0, NULL); g_bp.writes += (uint64_t)g_bpw.n; g_bpw.n = 0; } }
static void bp_write(uint32_t binding, uint32_t el, VkDescriptorType ty, VkSampler s, VkImageView v, VkImageLayout l) {
    if (g_bpw.n == BP_BATCH) bp_flush();
    int k = g_bpw.n++;
    g_bpw.ii[k] = (VkDescriptorImageInfo){s, v, l};
    g_bpw.w[k] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, g_bp.set, binding, el, 1, ty, &g_bpw.ii[k], NULL, NULL};
}
static void bp_tex(int id) {
    if (id <= 0 || (uint32_t)id >= g_bp.nimg) return;
    if (id >= g_bp.n) { int n = id + 4096; struct bp_ent *ne = realloc(g_bp.e, (size_t)n * sizeof *ne); if (!ne) return; memset(ne + g_bp.n, 0, (size_t)(n - g_bp.n) * sizeof *ne); g_bp.e = ne; g_bp.n = n; }
    struct bp_ent *e = &g_bp.e[id]; vkt_reg r; vkt_image *im = NULL;
    VkImageView v[VKSH_POOL_TYPES] = {0}; VkImageLayout l[VKSH_POOL_TYPES];
    if (vkt_reg_copy(id, &r) && !r.gone && r.t.d.target != NVN_TEXTURE_TARGET_BUFFER) {
        VkImageViewType nat = view_type_of_target(r.has_view && r.v.set_target ? r.v.target : r.t.d.target, VK_IMAGE_VIEW_TYPE_2D);
        int flat = nat == VK_IMAGE_VIEW_TYPE_2D || nat == VK_IMAGE_VIEW_TYPE_2D_ARRAY, cube = nat == VK_IMAGE_VIEW_TYPE_CUBE || nat == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
        int ok[VKSH_POOL_TYPES] = {flat || cube, flat || cube, cube, nat == VK_IMAGE_VIEW_TYPE_3D};
        for (int t = 0; t < VKSH_POOL_TYPES; t++) { if (!ok[t]) continue;
            vks_bind fb; memset(&fb, 0, sizeof fb); fb.kind = VKB_TEX; fb.vtype = g_bp_vt[t]; fb.ct = VKS_CT_FLOAT;
            vkt_image *ti = NULL; l[t] = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            v[t] = tex_view(id, &fb, &l[t], &ti); if (ti) im = ti;
        }
    }
    for (int t = 0; t < VKSH_POOL_TYPES; t++) if (v[t] != e->v[t]) {
        if (!v[t] && !g_vk.has.null_descriptor) continue;   // no null descriptors: the element keeps what it had
        bp_write((uint32_t)(1 + t), (uint32_t)id, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_NULL_HANDLE, v[t], v[t] ? l[t] : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        e->v[t] = v[t];
    }
    e->im = im;
}
static VkDescriptorSet pool_set(void) {
    if (g_bp.state == 2) return VK_NULL_HANDLE;
    if (!g_bp.state) {
        g_bp.state = 2;
        VkDescriptorSetLayout dsl = vksh_pool_dsl(); if (!dsl) return VK_NULL_HANDLE;
        g_bp.nimg = vksh_pool_images();
        VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_SAMPLER, VKSH_POOL_SAMPLERS}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, g_bp.nimg * VKSH_POOL_TYPES}};
        VkDescriptorPoolCreateInfo ci = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT, 1, 2, ps};
        if (vkCreateDescriptorPool(g_vk.dev, &ci, NULL, &g_bp.dp) != VK_SUCCESS) { VKRED("texture pools: no descriptor pool for the pool set"); return VK_NULL_HANDLE; }
        VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, g_bp.dp, 1, &dsl};
        if (vkAllocateDescriptorSets(g_vk.dev, &ai, &g_bp.set) != VK_SUCCESS) { VKRED("texture pools: the pool set could not be allocated"); return VK_NULL_HANDLE; }
        g_bp.state = 1; g_bp.sgen = g_vkt_samp_gen - 1;
    }
    uint64_t seq = vks_take_seq();
    if (g_bp.seq == seq && g_bp.have_s) return g_bp.set;
    g_bp.seq = seq; g_bp.have_s = 1;
    if (!vkc_int("pools", 1) && g_bp.syncs) return g_bp.set;
    uint64_t t0 = now_ns(); g_bp.syncs++;
    static int ids[8192]; int all = 0, n = vkt_reg_changes(ids, 8192, &all);
    const vks_shader *keep = g_cur_sh;
    // images that left since the last time: the elements that showed them are written again (their views go with the image). More than the list holds: every element
    { static vkt_image *ret[512]; int rall = 0, nr = vkt_retired(ret, 512, &rall);
      if (rall) all = 1;
      if (rall || nr) for (int i = 0; i < g_bp.n; i++) { struct bp_ent *e = &g_bp.e[i]; if (!e->im) continue;
          int hit = rall; for (int k = 0; k < nr && !hit; k++) hit = ret[k] == e->im;
          if (!hit) continue;
          for (int t = 0; t < VKSH_POOL_TYPES; t++) if (e->v[t]) e->v[t] = (VkImageView)(uintptr_t)1;   // not a view: whatever bp_tex finds now is written, nothing included
          e->im = NULL; if (!all) bp_tex(i); } }
    if (all) { g_bp.full++; int top = vkt_reg_n(); if ((uint32_t)top > g_bp.nimg) { top = (int)g_bp.nimg; RED_ONCE(123, "texture pools: the game registers texture IDs past the pool set's %u: those read nothing", g_bp.nimg); }
        for (int id = 1; id < top; id++) bp_tex(id); }
    else for (int i = 0; i < n; i++) bp_tex(ids[i]);
    LONG sg = g_vkt_samp_gen;
    if (sg != g_bp.sgen) { g_bp.sgen = sg; int top = vkt_sreg_n(); if (top > VKSH_POOL_SAMPLERS) top = VKSH_POOL_SAMPLERS;
        for (int id = 0; id < top; id++) { VkSampler s = samp_get(id); if (s != g_bp.s[id]) { bp_write(0, (uint32_t)id, VK_DESCRIPTOR_TYPE_SAMPLER, s, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED); g_bp.s[id] = s; } } }
    bp_flush(); g_cur_sh = keep;
    uint64_t fr = vkt_frame_no();
    if (fr != g_bp.frame) { g_bp.frame = fr; for (int i = 0; i < g_bp.n; i++) if (g_bp.e[i].im) vkt_touch(g_bp.e[i].im); }
    { static uint64_t last, ns; ns += now_ns() - t0; if (now_ns() - last > 10000000000ull) { last = now_ns();
        VKLOG("texture pools: %llu descriptors written so far in %llu passes over the changes (%llu over every ID), %.1f ms since the last line; %d texture IDs", (unsigned long long)g_bp.writes, (unsigned long long)g_bp.syncs, (unsigned long long)g_bp.full, ns / 1e6, vkt_reg_n()); ns = 0; } }
    return g_bp.set;
}
static VkDescriptorSet write_set(const vks_shader *sh, int st, int *swrites) {
    PH0();
    static int on = -1; if (on < 0) on = vkc_int("set_reuse", 1);
    uint64_t seq = vks_take_seq(); LONG regen = g_vkt_reg_gen; uint32_t pgen = vkm_pool_gen(), binst = sh->drv_read[0] && st != 5 ? g_draw_binst : 0;
    if (on && st >= 0 && st < 6 && g_vk.has.checkpoints < 2 && !g_dl_on && set_reusable(sh)) {
        if (g_lset[st].ds && g_lset[st].sh == sh && g_lset[st].rs == S && g_lset[st].ver == g_bver[st] && g_lset[st].seq == seq && g_lset[st].regen == regen && g_lset[st].pgen == pgen && g_lset[st].binst == binst) {
            g_n_set_reused++; PH1(PH_WSET); return g_lset[st].ds; }
        VkDescriptorSet r = write_set_(sh, st, swrites);
        g_lset[st].sh = sh; g_lset[st].rs = S; g_lset[st].ver = g_bver[st]; g_lset[st].seq = seq; g_lset[st].regen = regen; g_lset[st].pgen = pgen; g_lset[st].binst = binst; g_lset[st].ds = r;
        PH1(PH_WSET); return r;
    }
    VkDescriptorSet r = write_set_(sh, st, swrites); PH1(PH_WSET); return r;
}
// The 32-bit word stage st's c2 handle table has at byte off, as drv_fill writes bank 2 (0 between its rows and past its end)
static uint32_t c2_word(int st, uint32_t off) {
    if (off % DMSH_C2_ROW) return 0;
    const uint64_t *tx = S->tex[st], *im = S->img[st];
    if (off >= DMSH_C2_TEX && off < DMSH_C2_TEX + DMSH_C2_ROW * DMSH_C2_TEX_SLOTS) {   // combined slots; past 31 they share their word with an image slot, the image wins
        unsigned r = (off - DMSH_C2_TEX) / DMSH_C2_ROW;
        if (r >= 32 && r - 32 < DMSH_C2_IMG_SLOTS && (im[r - 32] || !tx[r])) return (uint32_t)im[r - 32];
        return (uint32_t)tx[r];
    }
    if (off >= DMSH_C2_IMG && off < DMSH_C2_IMG + DMSH_C2_ROW * DMSH_C2_IMG_SLOTS) return (uint32_t)im[(off - DMSH_C2_IMG) / DMSH_C2_ROW];   // (inside the combined range above)
    if (off >= DMSH_C2_SEPTEX && off < DMSH_C2_SEPTEX + DMSH_C2_ROW * DMSH_C2_SEP_SLOTS) return (uint32_t)tx[NVN_SEPTEX_SLOT0 + (off - DMSH_C2_SEPTEX) / DMSH_C2_ROW];
    if (off >= DMSH_C2_SAMP && off < DMSH_C2_SAMP + DMSH_C2_ROW * DMSH_C2_SEP_SLOTS) return (uint32_t)S->samp[st][(off - DMSH_C2_SAMP) / DMSH_C2_ROW];
    return 0;
}
// A texture handle array (VKB_TEX_UBO, VKB_TEX_C2A; vk_shader.c): element k is the texture whose handle word lies at byte c0_off + 8 k of the game's
// uniform slot reg (tex_ubo) or of the c2 table (tex_c2a); its sampler is the handle's own (bits 20-31) or a constant ID. A partially bound binding gets
// the elements inside that buffer or table only (a game's uniform buffer is often much shorter than the 64 KiB the array is sized to); one that is not
// gets all, the rest empty. The image infos live in g_tarr until the set's vkUpdateDescriptorSets (write_set_ empties it). Returns the count written
static VkDescriptorImageInfo g_tarr[16384]; static uint32_t g_ntarr;
static uint32_t tex_arr_fill(const vks_shader *sh, const vks_bind *b, int st, VkDescriptorImageInfo **out) {
    uint32_t n = 0, nh = 0; uint64_t at = 0;
    if (b->kind == VKB_TEX_UBO) {
        const p_bind_buf *u = &S->ubo[st][b->reg];
        if (u->addr && u->size > b->c0_off) { n = (uint32_t)((u->size - b->c0_off) / DMSH_C2_ROW); at = u->addr + b->c0_off; }
    } else n = b->c0_off < DMSH_C2_SAMP + DMSH_C2_ROW * DMSH_C2_SEP_SLOTS ? (DMSH_C2_SAMP + DMSH_C2_ROW * DMSH_C2_SEP_SLOTS - b->c0_off + DMSH_C2_ROW - 1) / DMSH_C2_ROW : 0;
    if (n > b->count) n = b->count;
    uint32_t total = b->partial ? (n ? n : 1) : b->count;   // a partially bound binding still gets one element: a write of 0 descriptors is not allowed
    if (g_ntarr + total > sizeof g_tarr / sizeof *g_tarr) { RED_ONCE(46, "shader %s binding %u: texture handle arrays past %u elements in one set: left unwritten", sh->key, b->binding, (unsigned)(sizeof g_tarr / sizeof *g_tarr)); return 0; }
    VkDescriptorImageInfo *o = *out = &g_tarr[g_ntarr]; g_ntarr += total;
    if (at) cmp_read(1, at, n * DMSH_C2_ROW);
    for (uint32_t k = 0; k < total; k++) {
        o[k] = (VkDescriptorImageInfo){R0.samp, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        if (k >= n) continue;
        uint32_t h = 0;
        if (b->kind == VKB_TEX_UBO) { if (!read_u32(at + (uint64_t)k * DMSH_C2_ROW, &h)) h = 0; }
        else h = c2_word(st, b->c0_off + k * DMSH_C2_ROW);
        int tid = (int)(h & 0xfffff); if (tid <= 0) continue;
        nh++; vkt_image *im = NULL;
        o[k].imageView = tex_view_m(tid, b, &o[k].imageLayout, &im);
        if (!o[k].imageView) o[k].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        if (b->type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) o[k].sampler = samp_get_m(b->samp_kind == VKB_SAMP_ID ? b->samp_reg : (int)((h >> 20) & 0xfff));
    }
    { static struct { const vks_shader *sh; uint32_t binding; } said[16]; static int nsaid; int fresh = 1;   // once per shader and binding
      for (int i = 0; i < nsaid; i++) if (said[i].sh == sh && said[i].binding == b->binding) fresh = 0;
      if (fresh && nsaid < 16) { said[nsaid].sh = sh; said[nsaid].binding = b->binding; nsaid++;
          VKLOG("shader %s binding %u: texture handle array (%s, %u elements): %u written%s, %u with a texture", sh->key, b->binding, b->kind == VKB_TEX_UBO ? "uniform buffer" : "c2 table",
                b->count, total, b->partial ? " (partially bound)" : "", nh); } }
    return total;
}
// Task payloads past Vulkan's 16384 bytes (Switch Sports Resort's water: up to 28 KB; tools/nxshader/nxs_spv.py MeshStage, b64) go through this ring: the task
// shader takes its place from word 0 by an atomic add, the mesh shaders it launches read it there. 64 MB holds over 2,300 of the largest: far more tasks than a GPU
// has in flight at once, so a place is free again long before the ring comes round. Made at the first shader that binds it. What it holds at first does not matter
enum { PAYBUF_WORDS = 1 << 24, PAYBUF_HEAD = 4, PAYBUF_TAIL = 16384 + 256 };   // nxs_spv.py RING_WORDS, RING_HEAD; the tail: one u16-sized payload past the end
static VkBuffer paybuf(void) {
    static int state; static VkBuffer b; static vk_alloc m;
    if (!state) {
        state = mkbuf((VkDeviceSize)(PAYBUF_HEAD + PAYBUF_WORDS + PAYBUF_TAIL) * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &b, &m, "large task payloads") ? -1 : 1;
        if (state > 0) VKLOG("mesh shaders: task payloads over 16 KB go through a %d MB buffer", PAYBUF_WORDS >> 18); else { b = VK_NULL_HANDLE; VKRED("mesh shaders: no memory for the large task payloads: their draws are left out"); }
    }
    return b;
}
static VkDescriptorSet write_set_(const vks_shader *sh, int st, int *swrites) {
    g_ntarr = 0;
    PH0(); VkDescriptorSet ds = dset_alloc(sh->dsl); PH1(PH_WS_ALLOC);
    if (!ds) return VK_NULL_HANDLE;
    int note = st == 0 && (g_vk.has.checkpoints >= 2 || dl_find(sh->key) >= 0);   // the draw log notes only the shaders it watches
    if (note) { g_vsnote_n = 0; g_vsnote[0] = 0; }
    g_cur_sh = sh;
    if (sh->nb > MAXB) { RED_ONCE(42, "shader %s has %d bindings (more than %d)", sh->key, sh->nb, MAXB); return VK_NULL_HANDLE; }
    VkWriteDescriptorSet w[MAXB]; VkDescriptorBufferInfo bi[MAXB]; VkDescriptorImageInfo ii[MAXB]; VkBufferView bv[MAXB];
    int nw = 0;
    for (int i = 0; i < sh->nb; i++) {
        const vks_bind *b = &sh->b[i];
        VkWriteDescriptorSet *x = &w[nw];
        *x = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds, b->binding, 0, 1, b->type, NULL, NULL, NULL};
        if (b->kind == VKB_TEX_POOL || b->kind == VKB_SAMP_POOL) continue;   // in the pool set (pool_set)
        if (b->kind == VKB_TEX_UBO || b->kind == VKB_TEX_C2A) {   // an array of texture handles (tex_arr_fill)
            VkDescriptorImageInfo *ta = NULL; uint32_t tn = tex_arr_fill(sh, b, st, &ta);
            if (!tn) continue;
            x->descriptorCount = tn; x->pImageInfo = ta; nw++; continue;
        }
        if (b->count != 1) { RED_ONCE(43, "shader %s: an array binding (%u elements) is not replayed: left unwritten", sh->key, b->count); continue; }
        uint64_t phb_ = ph_on() ? PH_T() : 0; int phk_ = b->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ? PH_WS_UBO : b->type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ? PH_WS_SBUF : PH_WS_TEX;
        switch (b->type) {
        case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER: {
            VkDescriptorBufferInfo *o = &bi[nw]; *o = (VkDescriptorBufferInfo){R0.zero, 0, ZERO_SIZE};
            if (b->kind == VKB_SUPPORT) *o = (VkDescriptorBufferInfo){R0.support, 0, SUPPORT_SIZE};
            // c[24], the NVN2 push constants. The reflection names the bank two ways: a constant buffer in slot 21, or (compute shaders whose own c0 layout starts with
            // the pushed bytes: nn::ndve's colour conversion and resampler) a driver bank 24. The second was bound to zeros: Ocarina of Time's movie pictures
            // were converted with a zero matrix, black with alpha 1 (nxnative, nvn_refl.m: NVN_RB_PUSH)
            else if ((b->kind == VKB_CBUF && b->reg == DMSH_PUSH_BANK - 3) || (b->kind == VKB_DRV && b->bank == DMSH_PUSH_BANK)) {
                VkBuffer ab; VkDeviceSize ao; uint8_t *d = arena(DMSH_PUSH_SIZE, g_vk.props.limits.minUniformBufferOffsetAlignment, &ab, &ao);
                if (d) { memcpy(d, S->push[st == 5], DMSH_PUSH_SIZE); *o = (VkDescriptorBufferInfo){ab, ao, DMSH_PUSH_SIZE}; }
            }
            else if (b->kind == VKB_CBUF) { if (b->reg >= 0 && b->reg < 16) { *o = ubo_info(&S->ubo[st][b->reg]);
                if (note) vsnote("c%d %llx+%llx%s ", b->reg, (unsigned long long)S->ubo[st][b->reg].addr, (unsigned long long)S->ubo[st][b->reg].size, o->buffer == R0.zero ? "(zeros)" : ""); } }
            else if (b->kind == VKB_C1) { if (sh->c1buf) *o = (VkDescriptorBufferInfo){sh->c1buf, sh->c1off, (sh->c1_len + 15) & ~15u}; }
            else if (b->kind == VKB_DRV && (b->bank == 0 || b->bank == 2) && sh->drv_read[b->bank]) {
                VkBuffer ab; VkDeviceSize ao; uint8_t *d = arena(DMSH_DRV_SIZE, g_vk.props.limits.minUniformBufferOffsetAlignment, &ab, &ao);
                if (d) { drv_fill(d, sh, st, b->bank); *o = (VkDescriptorBufferInfo){ab, ao, DMSH_DRV_SIZE}; if (st == 5 && b->bank == 0) { g_c0_buf = ab; g_c0_off = ao; } }
            }
            x->pBufferInfo = o; break; }
        case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER: {
            VkDescriptorBufferInfo *o = &bi[nw]; *o = (VkDescriptorBufferInfo){R0.sink, 0, ZERO_SIZE};
            const p_bind_buf *u = b->kind == VKB_SBUF && b->reg >= 0 && b->reg < 16 ? &S->ssbo[st][b->reg] : NULL;
            if (b->kind == VKB_UBOP && b->reg >= 0 && b->reg < 16) u = &S->ubo[st][b->reg];   // compute: a uniform slot reached through its address in c0 (DMSH_C0_CS_UBO)
            p_bind_buf ptr_;
            if (b->kind == VKB_SBUF_UBO && b->reg >= 0 && b->reg < 16 && S->ubo[st][b->reg].addr && (uint64_t)b->c0_off + 12 <= S->ubo[st][b->reg].size) {   // address and size kept in the game's own uniform buffer
                uint32_t w_[3]; uint64_t at = S->ubo[st][b->reg].addr + b->c0_off; cmp_read(1, at, 12);
                if (read_u32(at, &w_[0]) && read_u32(at + 4, &w_[1]) && read_u32(at + 8, &w_[2])) { memset(&ptr_, 0, sizeof ptr_); ptr_.addr = (uint64_t)w_[1] << 32 | w_[0]; ptr_.size = w_[2]; u = &ptr_; }
            }
            if (b->kind == VKB_GMEM_MAP || b->kind == VKB_GMEM_LOG) {   // raw global memory: the memory pool table, and the log of the pages written through it
                VkDeviceSize gn; VkBuffer gb = b->kind == VKB_GMEM_MAP ? vkm_gmem_table(&gn) : vkm_gmem_log(&gn);
                if (gb) *o = (VkDescriptorBufferInfo){gb, 0, gn};
                if (b->kind == VKB_GMEM_LOG && gb) gm_writes(swrites);
                if (sh->gmem_load) g_gm_load = g_gm_frame;
                x->pBufferInfo = o; break;
            }
            if (b->kind == VKB_PAYBUF) { VkBuffer pb = paybuf(); if (!pb) return VK_NULL_HANDLE; *o = (VkDescriptorBufferInfo){pb, 0, VK_WHOLE_SIZE}; x->pBufferInfo = o; break; }
            VkBuffer bb; VkDeviceSize oo;
            // A buffer bound with size 0 is still the memory at its address: an NVN shader holds the address (c0) and reads and writes through it, the size is only what the
            // driver tells the shader. Donkey Kong Bananza binds the list its depth-sampling dispatch appends to this way (0x440 bytes the CPU reads back every frame), and
            // bound to nothing it lost every entry. Without a size the binding runs to the end of the pool, at most SBUF_UNSIZED
            uint64_t usz = u ? u->size : 0;
            { int sn = vkc_int("sbuf_null", 0);   // test (swrctl set sbuf_null <bytes>): a draw stage's storage buffer of exactly that size reads as zeros (clouds hunt)
              if (sn && st != 5 && usz == (uint64_t)sn) { x->pBufferInfo = o; break; } }
            if (u && u->addr && !usz) { usz = vkm_room(u->addr); if (usz > SBUF_UNSIZED) usz = SBUF_UNSIZED; VKC(VKC_SBUF_SIZE0);
                { static int said; if (!said++) VKLOG("a storage buffer bound with size 0 (%#llx, shader %s binding %u): bound to the end of its memory pool, %llu bytes (later ones are not logged)", (unsigned long long)u->addr, sh->key, b->binding, (unsigned long long)usz); } }
            if (u && u->addr && usz && vkm_use(u->addr, usz, &bb, &oo)) {
                VkDeviceSize al = g_vk.props.limits.minStorageBufferOffsetAlignment, need = (usz + 255) & ~(VkDeviceSize)255;
                if (oo % al && st == 5 && R0.bounce && usz <= BOUNCE_MAX && g_nbnc < 16) {   // a dispatch (no pass open): through the bounce buffer
                    if (g_bnc_next + need > BOUNCE_SIZE) g_bnc_next = 0;
                    VkDeviceSize bo = g_bnc_next; g_bnc_next += need < al ? al : need;
                    VkCommandBuffer cb = vks_cb(); VkBufferCopy c = {oo, bo, usz}; barrier_all(cb);   // earlier GPU writes of the pool first
                    vkCmdCopyBuffer(cb, bb, R0.bounce, 1, &c);   // dispatch's barrier_all orders it before the shader
                    *o = (VkDescriptorBufferInfo){R0.bounce, bo, usz};
                    if (b->rw) { g_bnc[g_nbnc].src = R0.bounce; g_bnc[g_nbnc].pool = bb; g_bnc[g_nbnc].poff = oo; g_bnc[g_nbnc].boff = bo; g_bnc[g_nbnc].n = usz; g_nbnc++;
                        if (swrites) { *swrites = 1; wb_add(u->addr, usz); } }
                    RED_ONCE(45, "a storage buffer at an address Vulkan cannot bind (%#llx, %#llx bytes, %s; shader %s binding %u): bound through a copy (later ones are not logged)",
                             (unsigned long long)u->addr, (unsigned long long)u->size, b->rw ? "written" : "read only", sh->key, b->binding);
                }
                else if (oo % al) RED_ONCE(44, "a storage buffer at an address Vulkan cannot bind (%#llx, %#llx bytes, %s; shader %s binding %u): not bound",
                                                                                   (unsigned long long)u->addr, (unsigned long long)u->size, b->rw ? "written" : "read only", sh->key, b->binding);
                else {
                    *o = (VkDescriptorBufferInfo){bb, oo, usz};
                    if (b->rw && swrites) { *swrites = 1; wb_add(u->addr, usz); int kb = stage_rw_kb(); VkBuffer sb; VkDeviceSize so;
                        if (st == 5 && usz >= (1u << 20)) { extern uint32_t vkm_pool_flags_at(uint64_t); static int nl; if (nl < 24) { nl++; uint32_t pf = vkm_pool_flags_at(u->addr);
                            VKLOG("written storage buffer %#llx+%llu (shader %s binding %u): pool flags %#x, placed %d, in system memory %d", (unsigned long long)u->addr, (unsigned long long)usz, sh->key, b->binding, pf & 0x7fffffffu, pf >> 31, vkm_placed(u->addr, usz)); } }
                        if (st == 5 && kb > 0 && usz <= (uint64_t)kb << 10 && usz >= (uint64_t)vkc_int("stage_rw_min", 0) << 10 && stage_rw_shader(sh->key) && g_nbnc < 16 && vkm_placed(u->addr, usz) && stage_ro(bb, oo, usz, (uint32_t)g_st.dispatches + 1, &sb, &so)) {
                            *o = (VkDescriptorBufferInfo){sb, so, usz}; g_stage_now = 1; g_stage_rw_n++;
                            g_bnc[g_nbnc].src = sb; g_bnc[g_nbnc].pool = bb; g_bnc[g_nbnc].poff = oo; g_bnc[g_nbnc].boff = so; g_bnc[g_nbnc].n = usz; g_nbnc++; } }
                    else if (st == 5 && !b->rw && b->kind == VKB_SBUF) { int kb = stage_ro_kb(); VkBuffer sb; VkDeviceSize so;
                        if (kb > 0 && usz <= (uint64_t)kb << 10 && vkm_placed(u->addr, usz) && stage_ro(bb, oo, usz, (uint32_t)g_st.dispatches + 1, &sb, &so)) { *o = (VkDescriptorBufferInfo){sb, so, usz}; g_stage_now = 1; } }
                }
            }
            x->pBufferInfo = o; break; }
        case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER: case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE: {
            VkDescriptorImageInfo *o = &ii[nw]; *o = (VkDescriptorImageInfo){R0.samp, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            if (b->kind == VKB_TEX) {
                uint64_t h = tex_slot_h(st, (unsigned)b->reg);
                int tid = (int)(h & 0xfffff), sid = b->samp_kind == VKB_SAMP_SLOT ? (b->samp_reg >= 0 && b->samp_reg < 128 ? (int)((S->samp[st][b->samp_reg] >> 20) & 0xfff) : 0)
                                                  : b->samp_kind == VKB_SAMP_ID ? b->samp_reg : (int)((h >> 20) & 0xfff);
                vkt_image *im;
                o->imageView = tex_view_m(tid, b, &o->imageLayout, &im);
                o->sampler = samp_get_m(sid);
                if (im && P.open && im->loop_ok && sh->stage != VKS_CS) for (int ci_ = 0; ci_ < P.ncolor; ci_++) if (P.ci[ci_] == im) {   // feedback loop (pass_end's note)
                    if (!im->loop) { im->loop = 1; g_loop_new = 1; VKLOG("feedback loops: shader %s samples colour target %d of its own pass (ser%llu %s %ux%u): its passes use the feedback layout from here on", sh->key, ci_, (unsigned long long)im->serial, im->fi->name, im->w, im->h); }
                    if (P.loop >> ci_ & 1) o->imageLayout = VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT; }
                { static int vsnt = -1; if (vsnt < 0) { const char *e = getenv("NXRT_VK_VS_NOTEX"); vsnt = e && *e == '1'; }   // test switch: vertex shaders sample null textures (zeros)
                  if (vsnt && st == 0) { o->imageView = VK_NULL_HANDLE; im = NULL; } }
                { int tn = vkc_int("tex_null", 0), tn2 = vkc_int("tex_null2", 0);   // test (swrctl set tex_null <serial>): that texture samples as zeros everywhere (red shards hunt)
                  if ((tn || tn2) && im && (im->serial == (uint64_t)tn || im->serial == (uint64_t)tn2)) { o->imageView = VK_NULL_HANDLE; im = NULL; } }
                if (note) vsnote("t%u id%d %s%ux%u ", b->binding, tid, im ? "" : "null ", im ? im->w : 0, im ? im->h : 0);
                // NXRT_VK_BINDLOG=<shader key> (test): the first 40 texture descriptors written for that shader, as written (2026-11-28, Splatoon binding 5)
                { static char bl[17]; static int blo = -1; static _Atomic int bln; if (blo < 0) { const char *e = getenv("NXRT_VK_BINDLOG"); blo = e && strlen(e) >= 16; if (blo) memcpy(bl, e, 16); }
                  if (blo && sh && !strcmp(sh->key, bl) && bln < 40) { bln++;
                      VKLOG("bindlog %s: binding %u reg %d handle %#llx tid %d sid %d -> image ser%llu fmt %#x vkfmt %d %ux%u lv%u, view %p, sampler %p, layout %d", sh->key, b->binding, b->reg,
                            (unsigned long long)h, tid, sid, im ? (unsigned long long)im->serial : 0ull, im ? im->d.format : 0, im ? (int)im->fi->vk : -1, im ? im->w : 0, im ? im->h : 0, im ? im->levels : 0,
                            (void *)o->imageView, (void *)o->sampler, (int)o->imageLayout);
                      samp_par q_; if (sid > 0 && vkt_samp_copy(sid, &q_)) VKLOG("bindlog %s: binding %u sampler %d: min %d mag %d wrap %d,%d,%d border %g,%g,%g,%g lod %g..%g bias %g", sh->key, b->binding, sid,
                            q_.minf, q_.magf, q_.ws, q_.wt, q_.wr, q_.border[0], q_.border[1], q_.border[2], q_.border[3], q_.lod_min, q_.lod_max, q_.lod_bias); } }
                if (!o->imageView) o->imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                if ((b->dref || b->plain) && o->imageView) {   // the shader's depth comparison against what is bound: Vulkan leaves a mismatch undefined
                    samp_par sp_; int cmp = sid > 0 && vkt_samp_copy(sid, &sp_) && sp_.cmp_mode == NVN_COMPARE_MODE_COMPARE_R_TO_TEXTURE;
                    int dview = im ? (im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) != 0 : 1;   // no image: the depth-compare view of dcmp_view
                    const char *why = b->dref && !dview ? "a depth comparison on a colour image" : b->dref && !cmp ? "a depth comparison with a sampler that does not compare" :
                                      b->plain && cmp ? "a sample without comparison through a comparing sampler" : NULL;
                    // The console's sampler compares only when the instruction asks for it (TEX.DC): a plain sample through a comparing sampler reads the depth itself.
                    // In Vulkan a comparing sampler under a plain OpImageSample is undefined; on NVIDIA it is the suspect of the GPU freeze (docs/PLAN_NEXT.md 5b).
                    // Such a binding gets the same sampler without comparison. gamectl set plain_nocmp 0 (NXRT_VK_PLAIN_NOCMP=0): the comparing sampler, as before
                    int nocmp = 0;
                    if (b->plain && !b->dref && cmp && vkc_int("plain_nocmp", 1)) { samp_par q = sp_; q.cmp_mode = NVN_COMPARE_MODE_NONE; VkSampler s2 = vkt_sampler(&q); if (s2) { o->sampler = s2; nocmp = 1; g_st.plain_nocmp++; } }
                    // The reverse: a depth comparison (Dref) through a sampler that does not compare is undefined in Vulkan; NVIDIA's driver compares anyway, AMD's does
                    // not (Longshot "amd-fix", vk_draw.cpp; Splatoon has 61 such bindings). Such a binding gets the same sampler comparing: the game's function when
                    // it set one, LEQUAL otherwise. Default on for non-NVIDIA GPUs; NXRT_VK_DREF_CMP=0/1 overrides
                    { static int dc = -1; if (dc < 0) { const char *e = getenv("NXRT_VK_DREF_CMP"); dc = e && *e ? *e != '0' : g_vk.props.vendorID != 0x10de;
                          VKLOG("depth comparisons through a sampler that does not compare: %s (NXRT_VK_DREF_CMP)", dc ? "bound with a comparing copy of it" : "bound as the game set them"); }
                      if (dc && b->dref && !b->plain && !cmp && dview && sid > 0 && vkt_samp_copy(sid, &sp_)) {
                          samp_par q = sp_; q.cmp_mode = NVN_COMPARE_MODE_COMPARE_R_TO_TEXTURE; if (q.cmp_func < 1 || q.cmp_func > 8) q.cmp_func = 4;   // NVN LEQUAL
                          VkSampler s2 = vkt_sampler(&q); if (s2) { o->sampler = s2; nocmp = 2; } } }
                    static uint64_t seen[512]; static int nseen; uint64_t sk = 1469598103934665603ull;   // once per shader, binding and kind
                    for (const char *c = sh->key; *c; c++) sk = (sk ^ (uint8_t)*c) * 1099511628211ull;
                    sk = (sk ^ b->binding) * 1099511628211ull; sk = (sk ^ (uintptr_t)why) * 1099511628211ull;
                    int fresh = why != NULL; for (int k = 0; fresh && k < nseen; k++) if (seen[k] == sk) fresh = 0;
                    if (fresh && nseen < 512) seen[nseen++] = sk; else fresh = 0;
                    if (fresh) {
                        VKLOG("descriptor mismatch: shader %s binding %u (%s%s): %s; texture ID %d ser%llu %s %ux%u, sampler ID %d%s", sh->key, b->binding, b->dref ? "compare" : "", b->dref && b->plain ? " and plain" : b->plain ? "plain" : "",
                              why, tid, im ? (unsigned long long)im->serial : 0ull, im ? im->fi->name : "(depth view)", im ? im->w : 0, im ? im->h : 0, sid, nocmp == 1 ? " (bound without comparison)" : nocmp == 2 ? " (bound with a comparing copy)" : ""); }
                }
            }
            x->pImageInfo = o; break; }
        case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE: {
            VkDescriptorImageInfo *o = &ii[nw]; *o = (VkDescriptorImageInfo){VK_NULL_HANDLE, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL};
            if (b->kind == VKB_IMG && b->reg >= 0 && b->reg < 32) { o->imageView = img_view((int)(S->img[st][b->reg] & 0xfffff), b); if (swrites) *swrites = 1; }
            x->pImageInfo = o; break; }
        case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER: case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER: {
            bv[nw] = b->kind == VKB_TBUF ? tbuf_view((int)(tex_slot_h(st, (unsigned)b->reg) & 0xfffff), b->ct) : VK_NULL_HANDLE;
            x->pTexelBufferView = &bv[nw]; break; }
        default: continue;
        }
        if (phb_) g_ph_ns[phk_] += PH_T() - phb_;
        nw++;
    }
    { PH0(); vkUpdateDescriptorSets(g_vk.dev, (uint32_t)nw, w, 0, NULL); PH1(PH_WS_UPD); }
    return ds;
}

// ---------- Draws (nvn_mtl.m draw_) ----------
static VkFormatFeatureFlags fmt_features(VkFormat f, int buffer) {
    static vk_hmap m = {8};
    uint64_t k = (uint64_t)f | (uint64_t)buffer << 32;
    void *v = vk_hm_get(&m, &k);
    if (v) return (VkFormatFeatureFlags)((uintptr_t)v >> 1);
    VkFormatProperties p; vkGetPhysicalDeviceFormatProperties(g_vk.pd, f, &p);
    VkFormatFeatureFlags r = buffer ? p.bufferFeatures : p.optimalTilingFeatures;
    vk_hm_put(&m, &k, (void *)(((uintptr_t)r << 1) | 1));
    return r;
}
// The inputs whose format's numeric class differs from the declared one in a way Vulkan cannot fetch bit-exactly: the vertex shader variant that declares them
// so (vksh_vin_variant). 32-bit components need none (an integer format read into a float input keeps the bits, and the reverse)
// Dynamic state already set in the command buffer being recorded: a draw sets only what differs from the draw before (most draws repeat their
// neighbours' viewport, depth, stencil and blend state; each vkCmdSet* is a driver call, ~25 a draw). Forgotten when the command buffer changes
// (submission, split, slot) and whenever a pipeline other than a draw's is bound (clear_draw: its static state makes earlier dynamic state undefined).
// gamectl set dyn_dedupe 0 (NXRT_VK_DYN_DEDUPE=0): every draw sets everything, as before
enum { DS_VP, DS_SC, DS_CULL, DS_FRONT, DS_TOPO, DS_BIAS_EN, DS_BIAS, DS_BCOL, DS_DT, DS_DW, DS_DCMP, DS_DBT, DS_ST, DS_SOPF, DS_SOPB, DS_SM0, DS_SM1, DS_RD, DS_RESTART,
       DS_BEN, DS_BEQ, DS_WM, DS_LOGIC_EN, DS_LOGIC, DS_A2C, DS_POLY, DS_DCLAMP, DS_LW, DS_DB, DS_PATCH, DS_VI, DS_VB0, DS_N = DS_VB0 + 17 };
static struct {
    VkCommandBuffer cb; uint64_t seq, valid; int on;
    VkViewport vp; VkRect2D sc; uint32_t cull, front, topo, bias_en, dt, dw, dcmp, dbt, st, rd, restart, logic_en, logic, a2c, poly, dclamp, patch;
    float db[2];
    float bias[3], bcol[4]; uint32_t sopf[4], sopb[4], sm[2][3];
} g_ds;
static void ds_forget(void) { g_ds.valid = 0; }
static void ds_begin(VkCommandBuffer cb) {   // a draw's state goes into cb: what g_ds holds counts only if cb is still the same recording (a slot's buffer is reused by later recordings)
    uint64_t seq = vks_take_seq();
    if (g_ds.cb != cb || g_ds.seq != seq) { g_ds.cb = cb; g_ds.seq = seq; g_ds.valid = 0; g_ds.on = vkc_int("dyn_dedupe", 1); }
}
static inline int ds_same(VkCommandBuffer cb, int slot, void *have, const void *want, size_t n) {   // 1: already set to this in cb (ds_begin first); else records it as set
    (void)cb;
    if (g_ds.on && (g_ds.valid >> slot & 1) && !memcmp(have, want, n)) { g_n_ds_skip++; return 1; }
    g_n_ds_set++;
    memcpy(have, want, n); g_ds.valid |= 1ull << slot; return 0;
}
static inline int ds_once(VkCommandBuffer cb, int slot) { static char none; return ds_same(cb, slot, &none, &none, 0); }   // a state whose value never changes: set once per cb
#define DS_U(cb, slot, field, v, call) do { uint32_t v_ = (uint32_t)(v); if (!ds_same(cb, slot, &g_ds.field, &v_, sizeof v_)) { call; } } while (0)
static const vks_shader *vin_shader(const vks_shader *vs) {
    uint32_t mask = 0; uint8_t ct[32] = {0};
    for (int i = 0; i < vs->nin; i++) {
        int a = vs->in[i].loc, nct; if (a >= 16 || a >= S->nattr || !S->attr[a].fmt) continue;
        int exact; VkFormat f = vkp_vertex_format(S->attr[a].fmt, vs->in[i].ct, &exact);
        if (f && exact) continue;
        if (vkp_vertex_format_natural(S->attr[a].fmt, &nct) && nct != vs->in[i].ct) { mask |= 1u << a; ct[a] = (uint8_t)nct; }
    }
    return mask ? vksh_vin_variant(vs, mask, ct) : vs;
}
// Vertex streams whose stride is not a multiple of 4 (Splatoon Raiders' floor decals: stride 69, RGB32F positions and RG32F UVs): Vulkan reads a 32-bit
// component only from an address that is a multiple of 4 (VK_EXT_legacy_vertex_attributes lifts that; neither driver here has it) and the RTX 5080 read
// three vertices of four wrongly: the decals' UVs broke and each quad drew the atlas's one texel, flat dark grey patches. Such a stream is repacked for the
// draw: each vertex copied from guest memory into a stride rounded up to 4, in this submission's host-visible arena (bind_vertex_buffers). NXRT_VK_VREPACK=0: off
static inline uint32_t vrepack_stride(int st) { uint32_t s = S->stream[st].stride; return (s & 3) && vkc_int("vrepack", 1) ? (s + 3) & ~3u : s; }
static VkVertexInputBindingDescription2EXT g_lvb[17]; static VkVertexInputAttributeDescription2EXT g_lva[32]; static uint32_t g_lnb, g_lna;   // the last vertex input (NXRT_VK_DRAWLOG)
static void set_vertex_input(VkCommandBuffer cb, const vks_shader *vs, vkp_gkey *k, uint32_t *used, int *use_zero) {
    VkVertexInputBindingDescription2EXT vb[17]; VkVertexInputAttributeDescription2EXT va[32];
    uint32_t na = 0, nb = 0; *used = 0; *use_zero = 0;
    for (int i = 0; i < vs->nin && na < 32; i++) {
        int a = vs->in[i].loc, ct = vs->in[i].ct;
        VkFormat f = VK_FORMAT_UNDEFINED; int exact = 1, st = 0; uint32_t off = 0;
        if (a < 16 && a < S->nattr && S->attr[a].fmt) {
            f = vkp_vertex_format(S->attr[a].fmt, ct, &exact); st = S->attr[a].stream; off = S->attr[a].offset;
            if (st >= 16) f = VK_FORMAT_UNDEFINED;
            if (f && !(fmt_features(f, 1) & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT)) { RED_ONCE(50, "vertex format %#x (Vulkan %d) is not a vertex buffer format on this device: the attribute reads zeros", S->attr[a].fmt, f); f = VK_FORMAT_UNDEFINED; }
            if (f && !exact) { g_st.inexact_vertex++; static int n; if (n++ < 8) VKRED("vertex attribute %d: format %#x into a %s input of shader %s cannot keep Maxwell's bits (nvn_mtl.m converts these on the CPU): read as %d",
                                                                                          a, S->attr[a].fmt, ct == VKS_CT_UINT ? "uint" : ct == VKS_CT_INT ? "int" : "float", vs->key, f); }
        }
        if (!f) {   // no attribute: binding 16, the tail of the zero buffer (nvn_mtl.m ZERO_ATTR). An attribute the game never set (format 0) reads the default
                    // vector (0, 0, 0, 1) as raw bits, as the console does: Splatoon Raiders' Slosher projectile depth pass takes opacity from attribute 12.W, which
                    // the draw does not bind, and with W = 0 it discarded every fragment (nxnative "Absent vertex attributes lose W"). A set attribute that cannot be
                    // read here (its stream or format) keeps zeros. NXRT_VK_ABSENT_W=0: zeros for both
            int absent = !(a < 16 && a < S->nattr && S->attr[a].fmt) && vkc_int("absent_w", 1);
            f = ct == VKS_CT_UINT ? VK_FORMAT_R32G32B32A32_UINT : ct == VKS_CT_INT ? VK_FORMAT_R32G32B32A32_SINT : VK_FORMAT_R32G32B32A32_SFLOAT;
            va[na++] = (VkVertexInputAttributeDescription2EXT){VK_STRUCTURE_TYPE_VERTEX_INPUT_ATTRIBUTE_DESCRIPTION_2_EXT, NULL, (uint32_t)a, 16, f, absent ? 0u : 16u};
            *use_zero = 1; continue;
        }
        va[na++] = (VkVertexInputAttributeDescription2EXT){VK_STRUCTURE_TYPE_VERTEX_INPUT_ATTRIBUTE_DESCRIPTION_2_EXT, NULL, (uint32_t)a, (uint32_t)st, f, off};
        *used |= 1u << st;
    }
    for (int st = 0; st < 16; st++) if (*used >> st & 1) {
        uint32_t div = S->stream[st].divisor;
        vb[nb++] = (VkVertexInputBindingDescription2EXT){VK_STRUCTURE_TYPE_VERTEX_INPUT_BINDING_DESCRIPTION_2_EXT, NULL, (uint32_t)st, vrepack_stride(st),
                                                         div ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX, div ? div : 1};
    }
    if (*use_zero) vb[nb++] = (VkVertexInputBindingDescription2EXT){VK_STRUCTURE_TYPE_VERTEX_INPUT_BINDING_DESCRIPTION_2_EXT, NULL, 16, 0, VK_VERTEX_INPUT_RATE_VERTEX, 1};
    if (g_dl_on && dl_find(vs->key) >= 0) { memcpy(g_lvb, vb, nb * sizeof *vb); memcpy(g_lva, va, na * sizeof *va); g_lnb = nb; g_lna = na; }   // for the draw log
    if (g_vkp_dyn.vertex_input) {
        static struct { uint32_t nb, na; VkVertexInputBindingDescription2EXT vb[17]; VkVertexInputAttributeDescription2EXT va[32]; } have, want;
        memset(&want, 0, sizeof want); want.nb = nb; want.na = na; memcpy(want.vb, vb, nb * sizeof *vb); memcpy(want.va, va, na * sizeof *va);
        ds_begin(cb);
        if (!ds_same(cb, DS_VI, &have, &want, sizeof want)) vkCmdSetVertexInputEXT(cb, nb, vb, na, va);
    }
    else {   // baked into the pipeline
        k->nattr = (uint8_t)(na > 16 ? 16 : na); k->nbind = 0;
        for (uint32_t i = 0; i < k->nattr; i++) { k->attr[i].loc = (uint8_t)va[i].location; k->attr[i].bind = (uint8_t)va[i].binding; k->attr[i].fmt = va[i].format; k->attr[i].off = va[i].offset; }
        for (uint32_t i = 0; i < nb; i++) { uint32_t bi = vb[i].binding; k->bind[bi].stride = vb[i].stride; k->bind[bi].rate = (uint8_t)vb[i].inputRate; k->bind[bi].divisor = vb[i].divisor; if (bi + 1 > k->nbind) k->nbind = (uint8_t)(bi + 1); }
    }
}
static int vrepack_copy(uint8_t *dst, uint64_t addr, uint64_t size, uint32_t ss, uint32_t ns, uint64_t nv) {   // guest memory, guarded: 0 when it faulted
    NVN_GUARDED(return 0);
    const uint8_t *src = (const uint8_t *)nxrt_g2h(addr);
    for (uint64_t v = 0; v < nv; v++) { uint64_t left = size - v * ss, k = left < ss ? left : ss; memcpy(dst + v * ns, src + v * ss, k); memset(dst + v * ns + k, 0, ns - k); }
    NVN_GUARD_END(); return 1;
}
static void bind_vertex_buffers(VkCommandBuffer cb, uint32_t used, int use_zero) {
    for (int st = 0; st < 16; st++) if (used >> st & 1) {
        NVNbufferRange r = S->vbuf[st]; VkBuffer b = R0.zero; VkDeviceSize o = 0, n = ZERO_SIZE;
        uint32_t ss = S->stream[st].stride, ns = vrepack_stride(st);
        if (ns != ss && r.address && r.size && ss) {   // repacked into an aligned stride (vrepack_stride)
            uint64_t nv = (r.size + ss - 1) / ss; uint8_t *dst = arena(nv * ns, 16, &b, &o);
            if (dst && vrepack_copy(dst, r.address, r.size, ss, ns, nv)) { n = nv * ns; static uint64_t said; if (!said++) VKLOG("vertex stream with stride %u (not a multiple of 4): repacked to %u for the draw (NXRT_VK_VREPACK=0: off)", ss, ns); }
            else dst = NULL;
            if (!dst) { b = R0.zero; o = 0; n = ZERO_SIZE; }
        }
        else if (r.address && r.size && vkm_use(r.address, r.size, &b, &o)) n = r.size;
        else if (ns == ss) { b = R0.zero; o = 0; n = ZERO_SIZE; if (r.address) RED_ONCE(51, "vertex stream %d at %#llx is in no memory pool: it reads zeros", st, (unsigned long long)r.address); }
        static struct { VkBuffer b; VkDeviceSize o, n; } have[17]; struct { VkBuffer b; VkDeviceSize o, n; } want = {b, o, n};
        ds_begin(cb);
        if (!ds_same(cb, DS_VB0 + st, &have[st], &want, sizeof want)) vkCmdBindVertexBuffers2(cb, (uint32_t)st, 1, &b, &o, &n, NULL);
    }
    if (use_zero) { static struct { VkBuffer b; VkDeviceSize o, n; } have; struct { VkBuffer b; VkDeviceSize o, n; } want = {R0.zero, ZERO_SIZE, ZERO_TAIL};
        ds_begin(cb);
        if (!ds_same(cb, DS_VB0 + 16, &have, &want, sizeof want)) { VkDeviceSize o = ZERO_SIZE, n = ZERO_TAIL; vkCmdBindVertexBuffers2(cb, 16, 1, &R0.zero, &o, &n, NULL); } }
}
static int read_u32(uint64_t a, uint32_t *v) {   // guest memory, guarded
    NVN_GUARDED(return 0);
    memcpy(v, (const void *)nxrt_g2h(a), 4); NVN_GUARD_END(); return 1;
}
// A draw's row in the flight recording: the program it would use and its arguments, whether or not it is made
// A shader's key as a number, parsed once: the flight recorder's row took two strtoull a draw (1.3 % of the translation thread in a Mario Kart World race)
static inline uint64_t sh_keyn(const vks_shader *s) { if (!s) return 0; if (!s->keyn) ((vks_shader *)s)->keyn = vkf_key(s->key); return s->keyn; }
static vkf_row *fl_draw(const p_draw *dw, const p_draw_idx *di) {
    vkf_row *r = vkf_row_next(); if (!r) return NULL;
    const vks_shader *v = dw && dw->prim == DM_PRIM_MESH_TASKS && S->bst[4] ? prog_stage(S->bst[4], 4) : S->bst[0] ? prog_stage(S->bst[0], 0) : NULL, *f = S->bst[1] ? prog_stage(S->bst[1], 1) : NULL;
    r->vs = sh_keyn(v); r->ps = sh_keyn(f); r->pass = (uint32_t)g_st.passes;
    uint64_t ind = dw ? dw->ind : di->ind;
    r->flags = (di ? FL_INDEXED : 0) | (ind ? FL_INDIRECT : 0) | ((dw ? dw->mdi_cnt : di->mdi_cnt) ? FL_MDI : 0) | (dw && dw->prim == DM_PRIM_MESH_TASKS ? FL_MESH : 0);
    r->mdi_i = (uint32_t)(dw ? dw->mdi_i : di->mdi_i);
    if (P.ncolor && P.ci[0]) r->rt = (uint32_t)P.ci[0]->serial;
    if (ind) for (int k = 0; k < (dw ? 4 : 5); k++) read_u32(ind + 4 * (uint64_t)k, &r->a[k]);
    else if (dw) { r->a[0] = (uint32_t)dw->count; r->a[1] = (uint32_t)dw->instances; r->a[2] = (uint32_t)dw->first; r->a[3] = (uint32_t)dw->base_instance; }
    else { r->a[0] = (uint32_t)di->count; r->a[1] = (uint32_t)di->instances; r->a[3] = (uint32_t)di->base_vertex; r->a[4] = (uint32_t)di->base_instance; }
    return r;
}
// ---------- Append counters that are indirect draw arguments ----------
// Donkey Kong Bananza's terrain (docs/GAMEPLAY_INVESTIGATION.md). Every chunk has a 64-byte record in a pool the CPU never touches: the engine's own layout for it is
// one NVNdrawElementsIndirectData, all zero. The depth pre-pass draws the chunk with a passthrough geometry shader that has the record as a written storage buffer: per
// visible triangle it adds 3 to word 0 (ATOMG) and stores the three indices behind the old count into a second buffer. The shading pass then draws that list with
// DrawElementsIndirect(index buffer = the list, arguments = the record), depth EQUAL. Nothing in the game's command stream or on its CPU writes the record again:
// no fill, copy or update, no dispatch, no CPU store (page watches on the records and on the engine's objects for them). Taken literally the count grows without end
// (the list is 15,000 bytes) and the draw has 0 instances; that is what this replay did, and the terrain stayed black: depth from the pre-pass, nothing shaded.
// What the console does to start each frame's list at 0 and to draw it once was not found (see the document for what was ruled out). What a frame needs is certain:
// a list holding this frame's triangles, drawn once. So an indirect draw whose arguments a draw's shader wrote as a storage buffer in the same frame
// - gets one instance when its record says none (written into the record once);
// - has its count set back to 0 when the next frame begins, before anything appends again.
// Records written by compute dispatches or by the CPU are not touched: only a draw-stage storage buffer that is also a draw's arguments. gamectl set append_reset 0
// (NXRT_VK_APPEND_RESET=0) turns it off.
enum { APP_N = 8192 };
static struct { uint64_t addr, bound; uint8_t on; } g_app[APP_N];   // by address: the frame a draw last bound it as a written storage buffer; on: an indirect draw used it
static uint64_t g_app_on[APP_N]; static int g_app_non;               // the ones in use, in order
static uint64_t g_app_frame = 1, g_app_started;                       // vkr_frame's count; the frame whose resets are done
static inline unsigned app_h(uint64_t a) { return (unsigned)(((uint32_t)(a >> 6) * 0x9E3779B1u) >> 19) & (APP_N - 1); }
static int app_find(uint64_t a, int make) {
    unsigned h = app_h(a);
    for (int k = 0; k < 64; k++, h = (h + 1) & (APP_N - 1)) { if (g_app[h].addr == a) return (int)h; if (!g_app[h].addr) { if (!make) return -1; g_app[h].addr = a; g_app[h].bound = 0; g_app[h].on = 0; return (int)h; } }
    return -1;
}
static uint16_t app_regs(const vks_shader *sh) {   // the storage buffer slots a draw's shader writes
    if (!sh->app_look) { uint16_t m = 0; for (int i = 0; i < sh->nb; i++) if (sh->b[i].kind == VKB_SBUF && sh->b[i].rw && sh->b[i].reg >= 0 && sh->b[i].reg < 16) m |= (uint16_t)(1u << sh->b[i].reg);
        ((vks_shader *)sh)->app_regs = m; ((vks_shader *)sh)->app_look = 1; }
    return sh->app_regs;
}
void vkr_fill(uint64_t dst, uint64_t n, uint32_t value);
static int read_u32(uint64_t a, uint32_t *v);
static void app_frame_start(void) {   // the first draw of a frame: the counts the last frame's draws used start again at 0
    g_app_started = g_app_frame;
    int keep = 0;
    for (int i = 0; i < g_app_non; i++) { int h = app_find(g_app_on[i], 0); if (h < 0) continue;
        if (g_app[h].bound + 600 < g_app_frame) { g_app[h].on = 0; continue; }   // not appended to for ten seconds: the game may have given the memory to something else
        vkr_fill(g_app[h].addr, 4, 0); VKC(VKC_APPEND_RESET); g_app_on[keep++] = g_app_on[i]; }
    g_app_non = keep;
}
static void app_draw(const vks_shader *const *sh, uint64_t ind, int indexed) {
    static const volatile int *on; if (!on) on = vkc_ptr("append_reset", 0);
    if (!*on) return;
    if (g_app_started != g_app_frame) app_frame_start();
    for (int s = 0; s < 5; s++) if (sh[s]) { uint16_t m = app_regs(sh[s]); for (int r = 0; m; r++, m >>= 1) if ((m & 1) && S->ssbo[s][r].addr) { int h = app_find(S->ssbo[s][r].addr, 1); if (h >= 0) g_app[h].bound = g_app_frame; } }
    if (!ind) return;
    int h = app_find(ind, 0);
    if (h < 0 || g_app[h].bound + 1 < g_app_frame) return;   // not appended to by a draw of this frame (or the one before: a list may be drawn a frame late)
    if (g_app[h].on || g_app_non == APP_N) return;
    g_app[h].on = 1; g_app_on[g_app_non++] = ind;
    uint32_t inst = 1; if (read_u32(ind + 4, &inst) && !inst) vkr_fill(ind + 4, 4, 1);   // no instances in the record: the list is drawn once
    { static int said; if (!said++) VKLOG("append counters: a draw's shader appends to the arguments of a later indirect %sdraw (%#llx); such counts start each frame at 0, and a record with 0 instances draws once "
                                           "(docs/GAMEPLAY_INVESTIGATION.md; gamectl set append_reset 0 turns it off)", indexed ? "indexed " : "", (unsigned long long)ind); }
}

// ---------- Transform feedback ----------
// A game that skins on the GPU (Pokemon Legends Z-A: about 190 captures a frame) draws each mesh once with a vertex-only program between BeginTransformFeedback and
// EndTransformFeedback, rasterizer discard on, and later draws read the feedback buffers as vertex streams; uncaptured, those streams hold nothing and the characters
// are missing or collapse (nxnative, docs/reference/rendering.md "Transform feedback captured by a vertex entry point"). Here: VK_EXT_transform_feedback. The vertex
// shader's capture variant (vk_shader.c vksh_xfb_variant, the layout from the program's control section) is drawn with the feedback buffers bound, one
// vkCmdBegin/EndTransformFeedback around each draw (no other pipeline may be bound while a capture is active); a capture of several draws continues through the
// counters Vulkan saves at each end. The captured bytes are copied back to guest memory like any GPU write into a pool.
static struct { int active, cont; uint64_t off[4]; VkBuffer cnt; vk_alloc cnt_m; int cnt_state; } g_tf;
static void tf_state(int what) { if (what == 0) { g_tf.cont = 0; memset(g_tf.off, 0, sizeof g_tf.off); } }
static void tf_end(VkCommandBuffer cb) {
    if (!g_tf.active) return;
    VkBuffer c[4] = {g_tf.cnt, g_tf.cnt, g_tf.cnt, g_tf.cnt}; VkDeviceSize co[4] = {0, 4, 8, 12};
    if (g_tf.cnt) vkCmdEndTransformFeedbackEXT(cb, 0, (uint32_t)g_tf.active, c, co); else vkCmdEndTransformFeedbackEXT(cb, 0, 0, NULL, NULL);
    g_tf.active = 0; g_tf.cont = 1;
}
static const uint8_t *tf_ctl(const prog_t *p, const vks_shader *vs) {   // the control section of the program's stage that is vs
    for (unsigned i = 0; p && i < p->nstage && i < 6; i++) if (vksh_get(p, i) == vs) return (const uint8_t *)p->sd[i].control;
    return NULL;
}
static int tf_begin(VkCommandBuffer cb, const vks_xfb *L, uint64_t verts) {
    if (!g_tf.cnt_state) { g_tf.cnt_state = 2;
        VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, 64, VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
        VkMemoryRequirements mr;
        if (vkCreateBuffer(g_vk.dev, &bci, NULL, &g_tf.cnt) == VK_SUCCESS) { vkGetBufferMemoryRequirements(g_vk.dev, g_tf.cnt, &mr);
            if (!vk_alloc_mem(&mr, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, &g_tf.cnt_m)) { vkBindBufferMemory(g_vk.dev, g_tf.cnt, g_tf.cnt_m.mem, g_tf.cnt_m.off); g_tf.cnt_state = 1; } }
        if (g_tf.cnt_state != 1) g_tf.cnt = VK_NULL_HANDLE;
    }
    VkBuffer b[4]; VkDeviceSize o[4], n[4];
    for (int i = 0; i < L->nbuf; i++) {
        if (!S->tfb[i].addr || !S->tfb[i].size || !vkm_use(S->tfb[i].addr, S->tfb[i].size, &b[i], &o[i]) || (o[i] & 3)) {
            RED_ONCE(111, "transform feedback buffer %d (%#llx, %llu bytes) is in no memory pool or not word aligned: the capture is not written", i, (unsigned long long)S->tfb[i].addr, (unsigned long long)S->tfb[i].size);
            return 0; }
        n[i] = S->tfb[i].size;
    }
    vkCmdBindTransformFeedbackBuffersEXT(cb, 0, L->nbuf, b, o, n);
    if (g_tf.cont && g_tf.cnt) { VkBuffer c[4] = {g_tf.cnt, g_tf.cnt, g_tf.cnt, g_tf.cnt}; VkDeviceSize co[4] = {0, 4, 8, 12}; vkCmdBeginTransformFeedbackEXT(cb, 0, L->nbuf, c, co); }
    else { if (g_tf.cont) RED_ONCE(112, "a transform feedback capture continued over several draws without a counter buffer: it starts again at the buffers' start"); vkCmdBeginTransformFeedbackEXT(cb, 0, 0, NULL, NULL); }
    g_tf.active = L->nbuf;
    for (int i = 0; i < L->nbuf; i++) {   // the bytes this draw captures go back to guest memory with the pass's other GPU writes
        uint64_t at = g_tf.off[i], len = verts * L->stride[i];
        if (at >= S->tfb[i].size) continue;
        if (len > S->tfb[i].size - at) len = S->tfb[i].size - at;
        g_tf.off[i] = at + len;
        if (len) wb_add(S->tfb[i].addr + at, len);
    }
    VKC(VKC_TF_CAPTURE);
    return 1;
}
static void tf_end_open(VkCommandBuffer cb) { tf_end(cb); }
// nvnCommandBufferDrawMeshTasksIndirect: the record in the game's memory is {count, first}, written by a culling dispatch earlier in the same submission, so only the
// GPU knows it; Vulkan's indirect mesh draw reads {x, y, z} workgroups. The count is copied on the GPU, outside the pass, into the x of a {x, 1, 1} of a small buffer
// of this layer's, and the draw reads that (nxnative copies the same way for Metal: nvn_geometry.inc mdx_run). A first workgroup other than 0 has no Vulkan parameter
enum { MI_SLOTS = 4096 };
static struct { VkBuffer buf; vk_alloc mem; uint32_t next; int state; } g_mi;   // state: 0 not tried, 1 ready, 2 unavailable
// Copied ahead: at the first indirect mesh draw that has no copy yet, the records of every indirect mesh draw that follows up to the next render target change,
// game barrier, dispatch, copy, clear or wait (nothing in between can write them: NVN orders a pass's writes before indirect reads only through
// ORDER_INDIRECT_DATA) are copied in one go behind one pair of barriers, so the pass is split once, not at every draw. NXRT_VK_MESH_AHEAD=0: one at a time, as before
static const uint8_t *g_walk_next, *g_wstack[8]; static int g_wdepth; static VkCommandBuffer g_mip_cb;
static struct { uint64_t ind; uint32_t k; } g_mip[512]; static uint64_t g_mip_batches, g_mip_hits;
static uint64_t g_ma_stop[128], g_ma_n, g_ma_calls;
static int mesh_ahead(uint64_t ind) {   // the records to copy: this one, then the walk's next records
    int n = 0; g_mip[n++].ind = ind;
    if (!vkc_int("mesh_ahead", 1) || !g_walk_next) return n;
    const uint8_t *p = g_walk_next, *ret[8]; int depth = 0, wd = g_wdepth <= 8 ? g_wdepth : 0; uint64_t rep[64]; int nrep = 0;
    for (int r = 0; r < 8192 && n < 512; r++) {
        op_hdr h; memcpy(&h, p, sizeof h);
        if (h.op >= OP_COUNT_ || h.size < 8 || (h.size & 7) || h.size > (64u << 20)) break;
        const uint8_t *a = p + 8; int stop = 0;
        switch (h.op) {
        case OP_DRAW: { p_draw t; const p_draw *d = draw_rec(a, h.size, &t);
            if (d && d->prim == DM_PRIM_MESH_TASKS && d->ind) { VkBuffer vb; VkDeviceSize vo; int dup = 0;
                for (int i = 0; i < nrep; i++) if (d->ind < rep[i] + 16 && rep[i] < d->ind + 8) { stop = 1; break; }   // a counter report wrote over this record
                if (stop) break;
                for (int i = 0; i < n; i++) if (g_mip[i].ind == d->ind) { dup = 1; break; }
                if (!dup && vkm_use(d->ind, 8, &vb, &vo)) g_mip[n++].ind = d->ind; }
            break; }
        case OP_DRAW_IDX: case OP_PUSH_CONST: case OP_RENDER_COND: case OP_BEGIN: case OP_TF_BIND: case OP_RESET_COUNTER: break;
        case OP_REPORT_COUNTER: { uint64_t ad; memcpy(&ad, a + 8, 8); if (nrep < 64) rep[nrep++] = ad; else stop = 1; break; }   // 16 bytes from the CPU at completion
        case OP_END: if (depth) { p = ret[--depth]; continue; } if (wd) { p = g_wstack[--wd]; continue; } stop = 1; break;
        case OP_JUMP: { const uint8_t *t; memcpy(&t, a, 8); if (!t) { stop = 1; break; } p = t; continue; }
        case OP_CALL: { uint64_t t; memcpy(&t, a, 8); if (!t || depth >= 8) { stop = 1; break; } ret[depth++] = p + h.size; p = (const uint8_t *)(uintptr_t)t; continue; }
        case OP_SIGNAL_EVENT: case OP_WAIT_EVENT: case OP_FENCE_SYNC:
        case OP_COPY_B2B: case OP_UPDATE_UB: case OP_CLEAR_BUF: case OP_SET_RT: case OP_CLEAR_COLOR: case OP_CLEAR_DS: case OP_DISPATCH: case OP_BARRIER:
        case OP_COPY_B2T: case OP_COPY_T2B: case OP_COPY_T2T: case OP_CLEAR_TEX: case OP_DRAW_TEX: case OP_DLSS: stop = 1; break;
        default: break;   // state records (state_op)
        }
        if (stop) { g_ma_stop[h.op < 128 ? h.op : 127]++; break; }
        p += h.size;
    }
    g_ma_n += n; g_ma_calls++;
    if (!(g_ma_calls % 3000)) { char b[300]; int o = 0; for (int i = 0; i < 128; i++) if (g_ma_stop[i]) o += snprintf(b + o, sizeof b - o, " op%d:%llu", i, (unsigned long long)g_ma_stop[i]);
        VKLOG("mesh_ahead: %.2f records a batch; stopped at%s", (double)g_ma_n / g_ma_calls, b); }
    return n;
}
static int mesh_ind(uint64_t ind, VkBuffer *b, VkDeviceSize *o) {
    if (!vkCmdDrawMeshTasksIndirectEXT) { RED_ONCE(121, "indirect task and mesh draws: the device has no vkCmdDrawMeshTasksIndirectEXT, they are not drawn"); return 0; }
    VkBuffer ab; VkDeviceSize ao;
    if (!vkm_use(ind, 8, &ab, &ao)) { RED_ONCE(122, "DrawMeshTasksIndirect record at %#llx is in no memory pool: draw skipped", (unsigned long long)ind); return 0; }
    VkCommandBuffer cb = vks_cb();
    // NXRT_VK_LOG_MESH_FIRST=1 (diagnosis): the record's second word, its first workgroup, as guest memory holds it at replay (the culling pass's value of an
    // earlier frame: indicative only). The task stage draws from 0 whatever it says (nxs_spv.py MeshStage)
    { static int lf = -1; if (lf < 0) { const char *e = getenv("NXRT_VK_LOG_MESH_FIRST"); lf = e && *e == '1'; }
      if (lf) { static uint64_t n, nz, cnz, cn, rf; static uint32_t mx; uint32_t c = 0, f = 0; n++;
          if (read_u32(ind, &c) && read_u32(ind + 4, &f)) { if (c) cn++; if (f) { nz++; if (f > mx) mx = f; } if (c && f) cnz++; } else rf++;
          if (n % 2000 == 0) VKLOG("mesh firsts (guest memory): %llu indirect mesh draws (%llu unreadable, %llu with a count), %llu with a first other than 0 (%llu of them with a count), largest %u",
                                   (unsigned long long)n, (unsigned long long)rf, (unsigned long long)cn, (unsigned long long)nz, (unsigned long long)cnz, mx); } }
    if (g_mi.state == 1 && g_mip_cb == cb) for (int i = 0; i < g_mip_n; i++) if (g_mip[i].ind == ind) { *b = g_mi.buf; *o = (VkDeviceSize)g_mip[i].k * 12; g_mip_hits++; return 1; }
    pass_end();
    if (!g_mi.state) { g_mi.state = 2;
        VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, MI_SLOTS * 12, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
        if (vkCreateBuffer(g_vk.dev, &bci, NULL, &g_mi.buf) == VK_SUCCESS) { VkMemoryRequirements mr; vkGetBufferMemoryRequirements(g_vk.dev, g_mi.buf, &mr);
            if (!vk_alloc_mem(&mr, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, &g_mi.mem)) { vkBindBufferMemory(g_vk.dev, g_mi.buf, g_mi.mem.mem, g_mi.mem.off);
                vkCmdFillBuffer(cb, g_mi.buf, 0, MI_SLOTS * 12, 1); g_mi.state = 1; VKLOG("indirect task and mesh draws: their workgroup counts are copied on the GPU from the game's records"); } }
        if (g_mi.state != 1) VKRED("indirect task and mesh draws: no memory for the argument buffer, they are not drawn"); }
    if (g_mi.state != 1) return 0;
    int n = mesh_ahead(ind);
    barrier_all(cb);   // the dispatch that wrote the records, and an earlier draw that read these slots
    for (int i = 0; i < n; i++) { VkBuffer rb; VkDeviceSize ro; g_mip[i].k = g_mi.next++ % MI_SLOTS;
        if (i == 0) { rb = ab; ro = ao; } else if (!vkm_use(g_mip[i].ind, 8, &rb, &ro)) continue;
        VkBufferCopy c = {ro, (VkDeviceSize)g_mip[i].k * 12, 4}; vkCmdCopyBuffer(cb, rb, g_mi.buf, 1, &c); }
    barrier_all(cb);
    g_mip_n = n; g_mip_cb = cb; g_mip_batches++;   // after barrier_all, which empties the list
    if (!(g_mip_batches % 2000)) VKLOG("indirect mesh draws: %llu copy batches, %llu draws found a copy made ahead", (unsigned long long)g_mip_batches, (unsigned long long)g_mip_hits);
    *b = g_mi.buf; *o = (VkDeviceSize)g_mip[0].k * 12;
    return 1;
}
static void draw(const p_draw *dw, const p_draw_idx *di) {
    vkf_row *fr = fl_draw(dw, di);
    if (S->render_skip) { g_st.draws_skipped++; VKC(VKC_DRAW_RENDER_SKIP); if (fr) fr->flags |= FL_RC_SKIP; return; }
    int prim = dw ? dw->prim : di->prim, expand;
    int mesh = dw && prim == DM_PRIM_MESH_TASKS;
    if (mesh && vkc_int("no_mesh", 0)) return;
    if (mesh) { prim = NVN_DRAW_PRIMITIVE_TRIANGLES; if (!g_vk.has.mesh_shader || !vkCmdDrawMeshTasksEXT) { VKC(VKC_DRAW_NO_MESH); RED_ONCE(96, "task and mesh draws: the device has no VK_EXT_mesh_shader, they are not drawn"); return; }
        if (dw->first) RED_ONCE(97, "a mesh draw from a first workgroup other than 0: Vulkan has no parameter for it, drawn from 0"); }
    uint64_t ind = dw ? dw->ind : di->ind, mdi = dw ? dw->mdi_cnt : di->mdi_cnt; int mdi_i = dw ? dw->mdi_i : di->mdi_i;
    // Indirect-count multi-draws (hle_nvn.c makes max draws of one call, each with the count's address and its index). The count is written by a culling
    // dispatch on the GPU, often in the same submission, so guest memory holds an older frame's: read here it cut or kept the wrong draws, and Ocarina of
    // Time's grass and plants flickered whenever the camera moved. With drawIndirectCount the draw of index 0 makes the whole call with the count read by
    // the GPU and the others are dropped. NXRT_VK_MDI_GPU=0: the count read here, as before
    int mdi_max = dw ? dw->mdi_max : di->mdi_max, mdi_stride = dw ? dw->mdi_stride : di->mdi_stride, mdi_rec = dw ? 16 : 20, mdi_gpu = 0;
    if (mdi && ind && !mesh && vkCmdDrawIndirectCount && vkCmdDrawIndexedIndirectCount && g_vk.f12.drawIndirectCount && mdi_max > 0 &&
        mdi_stride >= mdi_rec && !(mdi_stride & 3) && vkc_int("mdi_gpu", 1)) { int ex; (void)vkp_topology(prim, &ex); mdi_gpu = ex == VKP_EXPAND_NONE; }
    if (mdi_gpu && mdi_i > 0) { if (fr) fr->flags |= FL_MDI_CUT; return; }   // made by the draw of index 0
    if (mdi && !mdi_gpu) { uint32_t cnt; cmp_read(2, mdi, 4); int rd = read_u32(mdi, &cnt);
        if (fr) fr->mdi_cnt = cnt;
        if (rd && (uint32_t)mdi_i >= cnt) { if (fr) { fr->flags |= FL_MDI_CUT; vkf_note_args(fr, ind, dw ? 16 : 20, mdi); } return; }
        RED_ONCE(52, "an indirect-count multi-draw: its count is read from guest memory at replay (a count the GPU writes in the same submission is missed)"); }
    VkPrimitiveTopology topo = vkp_topology(prim, &expand);
    if (expand == VKP_EXPAND_UNSUPPORTED || expand == VKP_EXPAND_LINE_LOOP) { VKC(VKC_DRAW_PRIM); static int n; if (n++ < 4) VKRED("primitive type %d is not drawn", prim); g_st.draws_skipped++; return; }
    if (S->poly.cull == NVN_FACE_FRONT_AND_BACK && !S->rast_discard) return;
    const vks_shader *sh[5] = {0};
    for (int s = 0; s < 5; s++) if (S->bst[s]) sh[s] = prog_stage(S->bst[s], s);
    int no_fs = !mesh && S->bst[1] && !sh[1] && prog_lacks(S->bst[1], 1);
    if (mesh ? !sh[4] : !sh[0] || (S->bst[1] && !sh[1] && !S->rast_discard && !no_fs)) shader_wait(sh, mesh);
    // test (swrctl set hide_lo/hide_hi): of the draws a hidden shader makes in a frame, only ordinals [hide_lo, hide_hi) are hidden (hide_hi 0: all); bisects one draw
    if (vkc_any_hidden() && (fr ? (vkc_hidden(fr->vs) || vkc_hidden(fr->ps)) : (vkc_hidden(vkf_key(sh[0] ? sh[0]->key : NULL)) || vkc_hidden(vkf_key(sh[1] ? sh[1]->key : NULL))))) {
        int lo = vkc_int("hide_lo", 0), hi = vkc_int("hide_hi", 0); int n = g_hide_ord++;
        if (!hi || (n >= lo && n < hi)) { if (fr) fr->flags |= FL_HIDDEN; return; }
        if (g_pd) PD("hidden-shader draw ordinal %d kept (hide_lo %d hide_hi %d)", n, lo, hi);
    }
    if (mesh) {   // a mesh program has no vertex or geometry stage, and a task shader only if it is the same program's: what an earlier program left in those places goes
        sh[0] = sh[2] = NULL;
        if (sh[3] && (sh[3]->mesh != 1 || S->bst[3] != S->bst[4])) sh[3] = NULL;
        if (!sh[4] || sh[4]->mesh != 2) { g_st.skip_no_shader++; g_st.draws_skipped++; skip_why(S->bst[4], 4, "a mesh draw"); return; }
    } else if (sh[4] && sh[4]->mesh) sh[3] = sh[4] = NULL;
    if (!mesh && !no_fs && S->bst[1] && !sh[1]) no_fs = prog_lacks(S->bst[1], 1);   // resolved during the wait
    { static int said; if (no_fs && !said++) VKLOG("a draw with a vertex-only program bound for the fragment stage too: drawn with no fragment shader (depth only)"); }
    if (!mesh && (!sh[0] || (S->bst[1] && !sh[1] && !S->rast_discard && !no_fs))) { g_st.skip_no_shader++; g_st.draws_skipped++; skip_why(!sh[0] ? S->bst[0] : S->bst[1], !sh[0] ? 0 : 1, "a draw"); return; }
    const vks_shader *vs0 = sh[0];
    if (!mesh) sh[0] = vin_shader(sh[0]);
    vks_xfb xl; int tf = 0;
    if (g_tf.active) tf_end(vks_cb());   // a capture left open by a draw that gave up half way
    if (S->tf_on && !mesh && sh[0]) {
        static const volatile int *xon; if (!xon) xon = vkc_ptr("xfb", 1);   // gamectl set xfb 0 (NXRT_VK_XFB=0): captures are not written, as before
        if (!*xon || !vkCmdBeginTransformFeedbackEXT) RED_ONCE(113, "transform feedback is off (%s): captures are not written", *xon ? "the device has no VK_EXT_transform_feedback" : "xfb 0");
        else if (sh[2] || sh[3] || sh[4]) RED_ONCE(114, "transform feedback from a geometry or tessellation stage is not captured yet (vertex shader %s)", sh[0]->key);
        else if (!vksh_xfb_layout(tf_ctl(S->bst[0], vs0), &xl)) RED_ONCE(115, "transform feedback: the control section of vertex shader %s names no capture this replay knows: not written", sh[0]->key);
        else { const vks_shader *x = vksh_xfb_variant(sh[0], &xl); if (x) { sh[0] = x; tf = 1; } }
    }
    if (S->rast_discard) sh[1] = NULL;
    { static const volatile int *ng; if (sh[2]) { if (!ng) ng = vkc_ptr("no_gs", 0); if (*ng) sh[2] = NULL; } }
    if (!mesh) app_draw(sh, ind, di != NULL);
    if (ind && !mesh) { uint32_t inst; if (read_u32(ind + 4, &inst) && !inst) VKC(VKC_IND_INST0); }   // metrics: an indirect draw whose record (as guest memory has it) draws no instance   // gamectl set no_gs 1: draws without their geometry shaders (diagnostic A/B)
    // the render pass, its scissor and viewport (nvn_mtl.m draw_: viewport flipped for the lower-left origin there; Vulkan's y axis runs the other way)
    // With every draw checkpointed: an indirect draw's arguments, as the GPU holds them, copied out first, outside the pass (the pass is ended and begun again). A GPU stuck inside the pass never gets to copies at its end
    if (ind && g_vk.has.checkpoints >= 2) { VkBuffer ab; VkDeviceSize ao; if (vkm_use(ind, dw ? 16 : 20, &ab, &ao)) { pass_end(); vk_ck_args(vks_cb(), vk_ck_next(), ab, ao, dw ? 16 : 20); } }
    VkBuffer mib = VK_NULL_HANDLE; VkDeviceSize mio = 0;
    if (mesh && ind && !mesh_ind(ind, &mib, &mio)) { g_st.draws_skipped++; return; }
    if (!P.open && !pass_begin()) { g_st.skip_no_target++; g_st.draws_skipped++; return; }
    uint32_t tw = P.any ? P.w : (uint32_t)(S->vp[0][0] + S->vp[0][2]), th = P.any ? P.h : (uint32_t)(S->vp[0][1] + S->vp[0][3]);
    VkRect2D sc; if (!scissor_rect(tw, th, &sc)) { if (!S->rast_discard) return; sc = (VkRect2D){{0, 0}, {tw, th}}; }
    if (P.lim && (sc.offset.x < P.area.offset.x || sc.offset.y < P.area.offset.y || sc.offset.x + (int64_t)sc.extent.width > P.area.offset.x + (int64_t)P.area.extent.width ||
                  sc.offset.y + (int64_t)sc.extent.height > P.area.offset.y + (int64_t)P.area.extent.height)) {   // this draw's scissor leaves the pass's render area: a new pass
        pass_end(); if (!pass_begin()) { g_st.skip_no_target++; g_st.draws_skipped++; return; } g_rp_area_ends++; }   // pass_begin takes the same scissor: the new area holds it
    VkViewport vp = S->has_vp ? (VkViewport){S->vp[0][0], S->vp[0][1], S->vp[0][2], S->vp[0][3], S->dr[0], S->dr[1]} : (VkViewport){0, 0, (float)tw, (float)th, S->dr[0], S->dr[1]};
    if (vp.width <= 0 || vp.height == 0) return;
    int flip = !g_origin_ll;
    { uint32_t sw; memcpy(&sw, S->vp_sw[0], 4);
      if (sw == 0x100) flip = !flip;   // NEGATIVE_Y: clip y negated, the viewport flipped about its centre
      else if (sw) RED_ONCE(53, "viewport swizzle %d,%d,%d,%d not implemented (drawn unswizzled)", S->vp_sw[0][0], S->vp_sw[0][1] ^ 2, S->vp_sw[0][2] ^ 4, S->vp_sw[0][3] ^ 6); }
    if (flip) { vp.y += vp.height; vp.height = -vp.height; }
    vp.minDepth = vp.minDepth < 0 ? 0 : vp.minDepth > 1 ? 1 : vp.minDepth; vp.maxDepth = vp.maxDepth < 0 ? 0 : vp.maxDepth > 1 ? 1 : vp.maxDepth;
    VkCommandBuffer cb = vks_cb();
    // M6 phase B: target 0 blending with output 1 as its second source takes the dual-source variant (nvn_mtl.m pso_reads_src1 / fs_dual), an alpha function other than
    // ALWAYS the alpha test variant (nvn_mtl.m atest_key: no test when colour 0 goes to an integer target), with the function and reference as push constants (at_bind)
    int fsv = 0, atest = 0;
    if (sh[1] && P.ncolor && P.cv[0] && (S->chmask.mask & 0xf) && (S->color.blend_en & 1) && (sh[1]->out_mask & 2) && g_vk.f10.dualSrcBlend) {
        blend_st b0 = vkp_adv_blend(S->blend[0]);
        if (vkp_blend_is_src1(b0.src_rgb) || vkp_blend_is_src1(b0.dst_rgb) || vkp_blend_is_src1(b0.src_a) || vkp_blend_is_src1(b0.dst_a)) fsv |= VKSH_FS_DUAL;
    }
    if (sh[1] && S->color.alpha_func && S->color.alpha_func != NVN_ALPHA_FUNC_ALWAYS && (sh[1]->out_mask & 1) && !(P.ncolor && P.cv[0] && fmt_int_kind(P.cf[0]))) fsv |= VKSH_FS_ALPHA;
    // a float output into a uint or sint target stores undefined values (Vulkan converts nothing, Maxwell's ROP truncated towards zero): the int-output variant retypes
    // the output and truncates every store (nvn_mtl.m fs_uint); its out_ct then stops RED_ONCE(55) below
    for (int i = 0; i < P.ncolor && sh[1]; i++) {
        uint32_t m = (S->chmask.mask >> (4 * i)) & 0xf;
        if (!P.cv[i] || !(sh[1]->out_mask >> i & 1)) m = 0;   // only where the target exists and the shader writes it (a partial mask still needs the conversion)
        if (m && sh[1]->out_ct[i] == VKS_CT_FLOAT) { int ik = fmt_int_kind(P.cf[i]); if (ik) fsv |= ik << (2 + 2 * i); }
    }
    if (fsv) { sh[1] = vksh_fs_variant(sh[1], fsv); atest = sh[1]->alpha; }
    // fragment inputs the vertex shader never writes read (0, 0, 0, 1), as on Maxwell (vksh_vout_variant; Splatoon's ground on AMD). Vertex to fragment only
    if (sh[0] && sh[1] && !sh[2] && !sh[3] && !sh[4] && (sh[1]->fin_mask & ~sh[0]->vout_mask)) sh[0] = vksh_vout_variant(sh[0], sh[1]);
    if (g_id_on && sh[1]) sh[1] = vksh_id_variant(sh[1]);
    // pipeline: what is not dynamic here
    vkp_gkey k; memset(&k, 0, sizeof k);
    for (int s = 0; s < 5; s++) k.sh[s] = sh[s];
    k.ncolor = (uint8_t)P.ncolor; for (int i = 0; i < P.ncolor; i++) k.cfmt[i] = P.cv[i] ? (uint32_t)P.cf[i] : 0;
    k.dfmt = P.dv ? (uint32_t)P.df : 0; k.has_depth = (uint8_t)P.hd; k.has_stencil = (uint8_t)P.hs; k.samples = P.samples;
    k.topo_class = g_vkp_dyn.topo_unrestricted ? VKP_TOPO_ANY : (uint8_t)vkp_topology_class(topo);
    k.depth_m1 = !g_depth_zero;
    VkBool32 ben[8]; VkColorBlendEquationEXT beq[8]; VkColorComponentFlags wm[8];
    const vks_shader *fs = sh[1];
    for (int i = 0; i < P.ncolor; i++) {
        uint32_t m = (S->chmask.mask >> (4 * i)) & 0xf;
        if (!P.cv[i] || !fs || !(fs->out_mask >> i & 1)) m = 0;   // an output the shader does not write: Maxwell leaves the target as it was (nvn_mtl.m pso_desc)
        // and none of the components it does not write (vk_shader.c spv_out_components): Vulkan writes undefined values there, AMD its export registers' garbage
        // (Longshot target_write_mask, Lichii #353). Default on for non-NVIDIA GPUs; NXRT_VK_WM_COMPONENTS=0/1 overrides
        { static int wmc = -1; if (wmc < 0) { const char *e = getenv("NXRT_VK_WM_COMPONENTS"); wmc = e && *e ? *e != '0' : g_vk.props.vendorID != 0x10de;
              VKLOG("colour write masks: %s (NXRT_VK_WM_COMPONENTS)", wmc ? "only the components the fragment shader writes" : "as the game set them"); }
          if (wmc && m && fs) { uint32_t c = (fs->out_comp >> (4 * i)) & 0xf; if (c) m &= c; } }
        blend_st bl = vkp_adv_blend(S->blend[i]);
        int en = m && (S->color.blend_en >> i & 1) && (fmt_features(P.cf[i], 0) & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT);
        if (en && (vkp_blend_is_src1(bl.src_rgb) || vkp_blend_is_src1(bl.dst_rgb) || vkp_blend_is_src1(bl.src_a) || vkp_blend_is_src1(bl.dst_a))) {
            if (i == 0 && fs && fs->dual) { static int n; if (!n++) VKLOG("dual-source blending: shader %s's output 1 is target 0's second source", fs->key); }
            else {   // an unwritten second source counts as zero, as nvn_mtl.m blend_zero_src1
                RED_ONCE(54, "dual-source blending (shader %s, target %d): the second source counts as zero (%s)", fs ? fs->key : "-", i, !fs || !(fs->out_mask & 2) ? "the shader does not write output 1" :
                         !g_vk.f10.dualSrcBlend ? "the device has no dual-source blending" : i ? "only target 0 blends with a second source" : "no dual-source variant");
                bl.src_rgb = vkp_blend_zero_src1(bl.src_rgb); bl.dst_rgb = vkp_blend_zero_src1(bl.dst_rgb); bl.src_a = vkp_blend_zero_src1(bl.src_a); bl.dst_a = vkp_blend_zero_src1(bl.dst_a);
            }
        }
        if (m && fs && fs->out_ct[i] == VKS_CT_FLOAT && fmt_int_kind(P.cf[i])) RED_ONCE(55, "shader %s writes float colour %d into an integer target (nvn_mtl.m fs_uint): the values are undefined", fs->key, i);
        ben[i] = en; wm[i] = m;
        beq[i] = (VkColorBlendEquationEXT){vkp_blend_factor(bl.src_rgb), vkp_blend_factor(bl.dst_rgb), vkp_blend_op(bl.eq_rgb), vkp_blend_factor(bl.src_a), vkp_blend_factor(bl.dst_a), vkp_blend_op(bl.eq_a)};
        k.att[i] = (vkp_att){(uint8_t)(g_vkp_dyn.blend_enable ? 0 : en), (uint8_t)(g_vkp_dyn.blend_eq ? 0 : beq[i].srcColorBlendFactor), (uint8_t)(g_vkp_dyn.blend_eq ? 0 : beq[i].dstColorBlendFactor),
                             (uint8_t)(g_vkp_dyn.blend_eq ? 0 : beq[i].srcAlphaBlendFactor), (uint8_t)(g_vkp_dyn.blend_eq ? 0 : beq[i].dstAlphaBlendFactor),
                             (uint8_t)(g_vkp_dyn.blend_eq ? 0 : beq[i].colorBlendOp), (uint8_t)(g_vkp_dyn.blend_eq ? 0 : beq[i].alphaBlendOp), (uint8_t)(g_vkp_dyn.write_mask ? 0 : m)};
    }
    int logic = S->color.logic_op != NVN_LOGIC_OP_COPY && g_vk.f10.logicOp;
    if ((fsv & VKSH_FS_ALPHA) && atest) { static int n; if (!n++) VKLOG("alpha test: function %u, reference %g (shader %s's alpha test variant)", S->color.alpha_func, S->alpha_ref, fs->key); }
    if (!g_vkp_dyn.logic_op_enable) k.logic_en = (uint8_t)logic;
    if (!g_vkp_dyn.logic_op) k.logic_op = (uint8_t)(logic ? vkp_logic_op(S->color.logic_op) : VK_LOGIC_OP_COPY);
    if (!g_vkp_dyn.a2c) k.a2c = S->ms.a2c != 0 && a2c_on();   // "gamectl set a2c 0" / NXRT_VK_A2C=0: alpha to coverage off (diagnostics)
    if (!g_vkp_dyn.polygon_mode) k.poly = (uint8_t)S->poly.mode;
    if (!g_vkp_dyn.depth_clamp) k.depth_clamp = S->depth_clamp != 0 && g_vk.f10.depthClamp;
    // tessellation patch size (nvnCommandBufferSetPatchSize; 3 until the game sets one, as the pipeline had it before): baked, or set below
    uint32_t patch_n = S->patch_size >= 1 && S->patch_size <= 32 ? (uint32_t)S->patch_size : 3;
    if (!g_vkp_dyn.patch_points && sh[3]) k.patch_points = (uint8_t)patch_n;
    uint32_t used; int use_zero;
    if (!mesh) set_vertex_input(cb, sh[0], &k, &used, &use_zero);
    VkPipelineLayout layout;
    // may this draw be skipped while its pipeline compiles? Only when every target it draws into was drawn into in one of the last two frames as well
    // (drawn every frame: it is drawn again next frame). Otherwise it waits (vk_pipe.c vkp_set_must_wait): a label drawn once would stay empty
    int steady = 1;
    if (vkp_wait_new_targets()) {
        uint64_t f = vk_game_frame() + 1;
        vkt_image *tg[9]; int nt = 0;
        for (int i = 0; i < P.ncolor; i++) if (P.ci[i]) tg[nt++] = P.ci[i];
        if (P.di) tg[nt++] = P.di;
        for (int i = 0; i < nt; i++) {
            vkt_image *im = tg[i];
            if (im->rt_frame != f) { im->rt_prev = im->rt_frame; im->rt_frame = f; }
            if (!im->rt_prev || f - im->rt_prev > 2) steady = 0;
        }
    }
    // Two more kinds of draw whose skip can show for longer than its own frame (TOoT-R 4a5dec6, MIT; the second after Eglantine's description, 2026-12-30): one into a
    // part of its target (an atlas: the target is drawn every frame, each part once), and an opaque one that only tests depth against an earlier depth pass
    // (its shape stands in the depth, uncoloured). Waiting for those costs a pause on a first visit, so both are off (NXRT_VK_PIPE_WAIT_PARTIAL=1,
    // NXRT_VK_PIPE_WAIT_DEPTH_EQUAL=1); how many of either were skipped goes to the log (below)
    static int w_part = -1, w_deq; if (w_part < 0) { const char *e = getenv("NXRT_VK_PIPE_WAIT_DEPTH_EQUAL"); w_deq = e && *e == '1'; e = getenv("NXRT_VK_PIPE_WAIT_PARTIAL"); w_part = e && *e == '1'; }
    int partial = P.ncolor && (uint64_t)sc.extent.width * sc.extent.height * 10 < (uint64_t)tw * th * 9;
    int depth_eq = P.ncolor && P.hd && S->ds.dt && !S->ds.dw && vkp_compare(S->ds.df) == VK_COMPARE_OP_EQUAL;
    if ((partial && w_part) || (depth_eq && w_deq)) steady = 0;
    vkp_set_must_wait(!steady);
    VkPipeline pipe = vkp_graphics(&k, &layout);
    vkp_set_must_wait(0);
    if (!pipe) { g_st.skip_no_pipeline++; g_st.draws_skipped++;
        static uint64_t n_part, n_deq, next = 1; n_part += (uint64_t)partial; n_deq += (uint64_t)depth_eq;
        if (n_part + n_deq >= next) { next = 4 * (n_part + n_deq); VKLOG("draws skipped for want of a pipeline so far: %llu into a part of their target, %llu that only test depth for equality (of %llu)",
            (unsigned long long)n_part, (unsigned long long)n_deq, (unsigned long long)g_st.skip_no_pipeline); }
        return; }
    if (pipe != g_last_pipe) { vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe); g_last_pipe = pipe;
        // a pipeline without some of the draws' dynamic states (vk_pipe.c: no blend state without colour targets, no topology, restart or vertex input in a mesh pipeline)
        // applies its static values: what g_ds holds for those no longer counts
        if (!P.ncolor) g_ds.valid &= ~(1ull << DS_BEN | 1ull << DS_BEQ | 1ull << DS_WM);
        if (mesh) g_ds.valid &= ~(1ull << DS_TOPO | 1ull << DS_RESTART | 1ull << DS_VI);
        if (!sh[3] || mesh) g_ds.valid &= ~(1ull << DS_PATCH); }
    if (atest) { uint32_t pc[2] = {S->color.alpha_func, 0}; memcpy(&pc[1], &S->alpha_ref, 4); vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, VKP_ALPHA_PC_SIZE, pc); }
    // dynamic state (only what differs from what cb already has: g_ds)
    ds_begin(cb);
    if (!ds_same(cb, DS_VP, &g_ds.vp, &vp, sizeof vp)) vkCmdSetViewportWithCount(cb, 1, &vp);
    if (!ds_same(cb, DS_SC, &g_ds.sc, &sc, sizeof sc)) vkCmdSetScissorWithCount(cb, 1, &sc);
    if (!ds_once(cb, DS_LW)) vkCmdSetLineWidth(cb, 1.0f);
    DS_U(cb, DS_CULL, cull, vkp_cull(S->poly.cull), vkCmdSetCullMode(cb, (VkCullModeFlags)v_));
    DS_U(cb, DS_FRONT, front, vkp_front_face(S->poly.front, g_queue_origin_ll), vkCmdSetFrontFace(cb, (VkFrontFace)v_));
    DS_U(cb, DS_TOPO, topo, topo, vkCmdSetPrimitiveTopology(cb, topo));
    int cls = vkp_topology_class(topo), pm = S->poly.mode;
    int bias = (S->poly.offset_en & (cls == 0 || pm == NVN_POLYGON_MODE_POINT ? 1 : cls == 1 || pm == NVN_POLYGON_MODE_LINE ? 2 : 4)) != 0;
    DS_U(cb, DS_BIAS_EN, bias_en, bias, vkCmdSetDepthBiasEnable(cb, (VkBool32)v_));
    { float bv[3] = {S->po.units, g_vk.f10.depthBiasClamp ? S->po.clamp : 0.0f, S->po.factor}; if (!ds_same(cb, DS_BIAS, g_ds.bias, bv, sizeof bv)) vkCmdSetDepthBias(cb, bv[0], bv[1], bv[2]); }
    if (!ds_same(cb, DS_BCOL, g_ds.bcol, S->blend_color, sizeof g_ds.bcol)) vkCmdSetBlendConstants(cb, S->blend_color);
    DS_U(cb, DS_DT, dt, P.hd && S->ds.dt, vkCmdSetDepthTestEnable(cb, (VkBool32)v_));
    DS_U(cb, DS_DW, dw, P.hd && S->ds.dw, vkCmdSetDepthWriteEnable(cb, (VkBool32)v_));
    { VkCompareOp cmp = vkp_compare(S->ds.df); if (cmp == VK_COMPARE_OP_EQUAL && vkc_int("eq_as_lequal", 0)) cmp = VK_COMPARE_OP_LESS_OR_EQUAL;   // test: EQUAL passes behind a depth pre-pass as LEQUAL
      DS_U(cb, DS_DCMP, dcmp, cmp, vkCmdSetDepthCompareOp(cb, (VkCompareOp)v_)); }
    { int dbt = S->db_on && P.hd && g_vk.f10.depthBounds && vkCmdSetDepthBounds;   // only with a depth attachment and the feature; else off, as before
      DS_U(cb, DS_DBT, dbt, dbt, vkCmdSetDepthBoundsTestEnable(cb, (VkBool32)v_));
      if (dbt) { float r[2] = {S->db[0] < 0 ? 0 : S->db[0] > 1 ? 1 : S->db[0], S->db[1] < 0 ? 0 : S->db[1] > 1 ? 1 : S->db[1]};
                 if (!ds_same(cb, DS_DB, g_ds.db, r, sizeof r)) vkCmdSetDepthBounds(cb, r[0], r[1]); } }
    DS_U(cb, DS_ST, st, P.hs && S->ds.st, vkCmdSetStencilTestEnable(cb, (VkBool32)v_));
    { uint32_t o[4] = {vkp_stencil_op(S->ds.fail_f), vkp_stencil_op(S->ds.zpass_f), vkp_stencil_op(S->ds.zfail_f), vkp_compare(S->ds.sf_f)};
      if (!ds_same(cb, DS_SOPF, g_ds.sopf, o, sizeof o)) vkCmdSetStencilOp(cb, VK_STENCIL_FACE_FRONT_BIT, (VkStencilOp)o[0], (VkStencilOp)o[1], (VkStencilOp)o[2], (VkCompareOp)o[3]); }
    { uint32_t o[4] = {vkp_stencil_op(S->ds.fail_b), vkp_stencil_op(S->ds.zpass_b), vkp_stencil_op(S->ds.zfail_b), vkp_compare(S->ds.sf_b)};
      if (!ds_same(cb, DS_SOPB, g_ds.sopb, o, sizeof o)) vkCmdSetStencilOp(cb, VK_STENCIL_FACE_BACK_BIT, (VkStencilOp)o[0], (VkStencilOp)o[1], (VkStencilOp)o[2], (VkCompareOp)o[3]); }
    for (int f = 0; f < 2; f++) {
        VkStencilFaceFlags fl = f ? VK_STENCIL_FACE_BACK_BIT : VK_STENCIL_FACE_FRONT_BIT;
        uint32_t m[3] = {S->st_vmask[f] & 0xff, S->st_wmask[f] & 0xff, S->st_ref[f] & 0xff};
        if (!ds_same(cb, DS_SM0 + f, g_ds.sm[f], m, sizeof m)) { vkCmdSetStencilCompareMask(cb, fl, m[0]); vkCmdSetStencilWriteMask(cb, fl, m[1]); vkCmdSetStencilReference(cb, fl, m[2]); }
    }
    DS_U(cb, DS_RD, rd, S->rast_discard != 0, vkCmdSetRasterizerDiscardEnable(cb, (VkBool32)v_));
    int restart = S->restart.on && di;
    if (restart && ((di->itype == NVN_INDEX_TYPE_UNSIGNED_BYTE && S->restart.index != 0xff) || (di->itype == NVN_INDEX_TYPE_UNSIGNED_SHORT && S->restart.index != 0xffff) || (di->itype == NVN_INDEX_TYPE_UNSIGNED_INT && S->restart.index != 0xffffffffu)))
        RED_ONCE(57, "primitive restart index %#x is not the index type's largest value: Vulkan restarts only there", S->restart.index);
    if (restart && (cls != 1 && cls != 2 ? 1 : topo == VK_PRIMITIVE_TOPOLOGY_LINE_LIST || topo == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST || topo == VK_PRIMITIVE_TOPOLOGY_POINT_LIST) && !g_vk.has.prim_list_restart) restart = 0;
    DS_U(cb, DS_RESTART, restart, restart, vkCmdSetPrimitiveRestartEnable(cb, (VkBool32)v_));
    if (P.ncolor) {   // per attachment: the count is part of what is compared (the arrays are zero past it)
        struct { uint32_t n; VkBool32 v[8]; } be = {(uint32_t)P.ncolor, {0}}; struct { uint32_t n; VkColorBlendEquationEXT v[8]; } bq; struct { uint32_t n; VkColorComponentFlags v[8]; } bw = {(uint32_t)P.ncolor, {0}};
        memset(&bq, 0, sizeof bq); bq.n = (uint32_t)P.ncolor;
        for (int i = 0; i < P.ncolor; i++) { be.v[i] = ben[i]; bq.v[i] = beq[i]; bw.v[i] = wm[i]; }
        static struct { uint32_t n; VkBool32 v[8]; } h_be; static struct { uint32_t n; VkColorBlendEquationEXT v[8]; } h_bq; static struct { uint32_t n; VkColorComponentFlags v[8]; } h_bw;
        if (g_vkp_dyn.blend_enable && !ds_same(cb, DS_BEN, &h_be, &be, sizeof be)) vkCmdSetColorBlendEnableEXT(cb, 0, (uint32_t)P.ncolor, ben);
        if (g_vkp_dyn.blend_eq && !ds_same(cb, DS_BEQ, &h_bq, &bq, sizeof bq)) vkCmdSetColorBlendEquationEXT(cb, 0, (uint32_t)P.ncolor, beq);
        if (g_vkp_dyn.write_mask && !ds_same(cb, DS_WM, &h_bw, &bw, sizeof bw)) vkCmdSetColorWriteMaskEXT(cb, 0, (uint32_t)P.ncolor, wm);
    }
    if (g_vkp_dyn.logic_op_enable) DS_U(cb, DS_LOGIC_EN, logic_en, logic, vkCmdSetLogicOpEnableEXT(cb, (VkBool32)v_));
    if (g_vkp_dyn.logic_op) DS_U(cb, DS_LOGIC, logic, logic ? vkp_logic_op(S->color.logic_op) : VK_LOGIC_OP_COPY, vkCmdSetLogicOpEXT(cb, (VkLogicOp)v_));
    if (g_vkp_dyn.a2c) DS_U(cb, DS_A2C, a2c, S->ms.a2c != 0 && a2c_on(), vkCmdSetAlphaToCoverageEnableEXT(cb, (VkBool32)v_));
    if (g_vkp_dyn.polygon_mode) DS_U(cb, DS_POLY, poly, vkp_polygon_mode(S->poly.mode), vkCmdSetPolygonModeEXT(cb, (VkPolygonMode)v_));
    if (g_vkp_dyn.depth_clamp) DS_U(cb, DS_DCLAMP, dclamp, S->depth_clamp != 0 && g_vk.f10.depthClamp, vkCmdSetDepthClampEnableEXT(cb, (VkBool32)v_));
    if (g_vkp_dyn.patch_points && sh[3] && !mesh) DS_U(cb, DS_PATCH, patch, patch_n, vkCmdSetPatchControlPointsEXT(cb, v_));
    bind_vertex_buffers(cb, used, use_zero);
    // the draw's base instance for c0 + 0x644 (an indirect draw's from its record in guest memory)
    g_draw_binst = (uint32_t)(dw ? dw->base_instance : di->base_instance);
    if (ind) { uint32_t bi; cmp_read(5, ind + (dw ? 12 : 16), 4); if (read_u32(ind + (dw ? 12 : 16), &bi)) g_draw_binst = bi; }
    int swrites = 0;
    for (int s = 0; s < 5; s++) if (sh[s]) {
        VkDescriptorSet ds = write_set(sh[s], s, &swrites);
        if (!ds) { g_st.draws_skipped++; return; }
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, (uint32_t)sh[s]->set, 1, &ds, 0, NULL);
    }
    // a feedback loop seen for the first time (write_set_): this draw is made again from the top, in a new pass that has the target in the feedback layout
    if (g_loop_new) { g_loop_new = 0; static int again; if (!again) { again = 1; pass_end(); draw(dw, di); again = 0; return; } }
    { int up = 0; for (int s = 0; s < 5; s++) up |= sh[s] && sh[s]->pool;
      if (up) { VkDescriptorSet ps = pool_set(); if (!ps) { g_st.draws_skipped++; return; } vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, VKSH_POOL_SET, 1, &ps, 0, NULL); } }
    if (g_gt_on) snprintf(g_gt_fs, sizeof g_gt_fs, "%s", sh[1] ? sh[1]->key : "-");
    if (g_pd) {
        char b[400]; int o = 0;
        for (int i = 0; i < P.ncolor; i++) o += snprintf(b + o, sizeof b - o, " a%d{en%d wm%x %d,%d,%d/%d,%d,%d raw%#llx}", i, (int)ben[i], (unsigned)wm[i], beq[i].srcColorBlendFactor, beq[i].dstColorBlendFactor, beq[i].colorBlendOp,
                                                         beq[i].srcAlphaBlendFactor, beq[i].dstAlphaBlendFactor, beq[i].alphaBlendOp, (unsigned long long)*(const uint64_t *)&S->blend[i]);
        PD("draw vs=%s fs=%s prim=%d %s count=%d inst=%u first=%d base_v=%d ind=%#llx | depth t%d w%d f%d stencil %d cull %d front %d | vp %g,%g %gx%g sc %d,%d %ux%u |%s",
           sh[0] ? sh[0]->key : sh[4]->key, sh[1] ? sh[1]->key : "-", prim, di ? (di->itype == 0 ? "u8" : di->itype == 1 ? "u16" : "u32") : "-", dw ? dw->count : di->count,
           (unsigned)((dw ? dw->instances : di->instances) > 0 ? (dw ? dw->instances : di->instances) : 1), dw ? dw->first : 0, di ? di->base_vertex : 0, (unsigned long long)ind,
           P.hd && S->ds.dt, P.hd && S->ds.dw, (int)S->ds.df, P.hs && S->ds.st, (int)S->poly.cull, (int)S->poly.front, vp.x, vp.y, vp.width, vp.height, sc.offset.x, sc.offset.y, sc.extent.width, sc.extent.height, b);
        for (int s = 0; s < 5; s++) if (sh[s]) for (int i = 0; i < sh[s]->nb; i++) {
            const vks_bind *bb = &sh[s]->b[i];
            if (bb->kind == VKB_TEX || bb->kind == VKB_TBUF || bb->kind == VKB_IMG) { uint64_t h = bb->kind == VKB_IMG ? S->img[s][bb->reg] : tex_slot_h(s, (unsigned)bb->reg); vkt_reg r; int tid = (int)(h & 0xfffff);
                int ok = tid > 0 && vkt_reg_copy(tid, &r); vkt_image *im = ok ? vkt_by_serial(r.t.serial) : NULL;
                samp_par sp = {0}; int sok = vkt_samp_copy((int)((h >> 20) & 0xfff), &sp);
                if (sok) PD("    sampler min%d mag%d wrap%d,%d,%d lod %g..%g bias %g aniso %g cmp %d/%d red %d", sp.minf, sp.magf, sp.ws, sp.wt, sp.wr, sp.lod_min, sp.lod_max, sp.lod_bias, sp.aniso, sp.cmp_mode, sp.cmp_func, sp.reduction);
                PD("  st%d b%u %s slot%d tid=%d sid=%d %s ser%llu fmt%#x %ux%ux%u tgt%d lv%u view%d/%d %s", s, bb->binding, bb->kind == VKB_TEX ? "tex" : bb->kind == VKB_TBUF ? "tbuf" : "img", bb->reg, tid, (int)((h >> 20) & 0xfff),
                   ok ? "" : "(none)", ok ? (unsigned long long)r.t.serial : 0ull, ok ? r.t.d.format : 0, ok ? r.t.d.width : 0, ok ? r.t.d.height : 0, ok ? r.t.d.depth : 0, ok ? r.t.d.target : 0, ok ? r.t.d.levels : 0,
                   (int)bb->vtype, ok && r.has_view ? (int)r.v.target : -1, im ? (im->cls == VKT_STORAGE ? "storage" : "gpu") : "-");
                if (ok) PD("    storage pool %p +%#llx mem %p flags %#x layout %d size %#llx image %p", (const void *)r.t.pool, (unsigned long long)r.t.off, (const void *)r.t.mem, r.t.d.flags, r.t.has_layout, (unsigned long long)r.t.L.size, (void *)im); }
            else if (bb->kind == VKB_CBUF || bb->kind == VKB_SBUF) { const p_bind_buf *u = bb->kind == VKB_CBUF ? &S->ubo[s][bb->reg] : &S->ssbo[s][bb->reg];
                float f[8] = {0}; if (u->addr && u->size >= 32) memcpy(f, (const void *)nxrt_g2h(u->addr), 32); else if (u->addr && u->size >= 16) memcpy(f, (const void *)nxrt_g2h(u->addr), 16);
                uint64_t ch = 0; int nonfin = 0, firstbad = -1; float amax = 0;   // whole-buffer FNV-1a, non-finite floats and the largest magnitude (red shards hunt)
                if (u->addr && u->size && u->size <= (64u << 10)) { ch = 1469598103934665603ull; const uint8_t *q = (const uint8_t *)nxrt_g2h(u->addr);
                    for (uint64_t k = 0; k < u->size; k++) { ch ^= q[k]; ch *= 1099511628211ull; }
                    for (uint64_t k = 0; k + 4 <= u->size; k += 4) { float v; memcpy(&v, q + k, 4); if (!isfinite(v)) { if (firstbad < 0) firstbad = (int)k; nonfin++; } else if (fabsf(v) > amax && fabsf(v) < 1e30f) amax = fabsf(v); } }
                { static uint64_t dumped[64]; static int nd; const char *e = getenv("NXRT_VK_PD_CBUF_SIZES");   // test: whole contents of buffers of these sizes, once per hash
                  const char *ev = getenv("NXRT_VK_PD_CBUF_VS");   // test: only the draws of this vertex shader (Splatoon lock-on flicker: c2a3f5f3b97da93b)
                  int vs_ok = !ev || !*ev || (sh[0] && !strcmp(sh[0]->key, ev));
                  if (e && vs_ok && u->addr && u->size && u->size <= (64u << 10)) { char key[24]; snprintf(key, sizeof key, ",%llu,", (unsigned long long)u->size); char lst[256]; snprintf(lst, sizeof lst, ",%s,", e);
                    int seen = 0; for (int i = 0; i < nd; i++) seen |= dumped[i] == ch;
                    if (strstr(lst, key) && !seen && nd < 64) { dumped[nd++] = ch; const float *fv = (const float *)nxrt_g2h(u->addr);
                      for (uint64_t k = 0; k + 16 <= u->size; k += 16) PD("    cbdump size %llu +%#llx: %g %g %g %g", (unsigned long long)u->size, (unsigned long long)k, fv[k/4], fv[k/4+1], fv[k/4+2], fv[k/4+3]); } } }
                PD("  st%d b%u %s slot%d addr=%#llx size=%llu first %g,%g,%g,%g %g,%g,%g,%g ch=%016llx nonfinite %d at %d max %g", s, bb->binding, bb->kind == VKB_CBUF ? "cbuf" : "sbuf", bb->reg, (unsigned long long)u->addr, (unsigned long long)u->size, f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], (unsigned long long)ch, nonfin, firstbad, amax); }
        }
        if (di && di->count > 0 && di->count <= 12) { char t[200]; int o = 0; int isz = di->itype == 0 ? 1 : di->itype == 1 ? 2 : 4;
            for (int k = 0; k < di->count; k++) { uint32_t x = 0; memcpy(&x, (const uint8_t *)nxrt_g2h(di->ibuf + (size_t)k * isz), (size_t)isz); o += snprintf(t + o, sizeof t - o, " %u", x); }
            PD("  indices at %#llx:%s", (unsigned long long)di->ibuf, t); }
        if (sh[0] && S->nattr && S->attr[0].fmt == 0x22) { int st = S->attr[0].stream; const uint8_t *vb = (const uint8_t *)nxrt_g2h(S->vbuf[st].address); char t[300]; int o = 0;
            for (int k = 0; k < 4 && vb && (uint64_t)(k * S->stream[st].stride + 12) <= S->vbuf[st].size; k++) { float f[3]; memcpy(f, vb + k * S->stream[st].stride + S->attr[0].offset, 12); o += snprintf(t + o, sizeof t - o, " (%g,%g,%g)", f[0], f[1], f[2]); }
            PD("  positions:%s", t); }
        if (sh[0]) for (int i = 0; i < sh[0]->nin; i++) { int a = sh[0]->in[i].loc; if (a >= S->nattr) continue;
            int st = S->attr[a].stream & 15; uint32_t v0 = 0; char hx[40] = "-";   // the first vertex's bytes of the attribute
            if (di && di->ibuf && !di->ind && di->count > 0) { int isz = di->itype == 0 ? 1 : di->itype == 1 ? 2 : 4; memcpy(&v0, (const uint8_t *)nxrt_g2h(di->ibuf), (size_t)isz); v0 += (uint32_t)di->base_vertex; }
            else if (dw) v0 = (uint32_t)dw->first;
            uint64_t at = (uint64_t)v0 * S->stream[st].stride + S->attr[a].offset;
            if (S->vbuf[st].address && at + 16 <= S->vbuf[st].size) { const uint8_t *p = (const uint8_t *)nxrt_g2h(S->vbuf[st].address + at); for (int k = 0; k < 16; k++) snprintf(hx + 2 * k, 3, "%02x", p[k]); }
            uint64_t vh = 0, ih = 0;   // FNV-1a of the whole vertex range and of the draw's indices: contents compared across runs (red shards hunt)
            static int pdh = -1; if (pdh < 0) { const char *e = getenv("NXRT_VK_PD_HASH"); pdh = e && *e == '1'; }   // whole-buffer hashes read every vertex buffer: tens of GB resident (memory limit), opt-in
            if (pdh && S->vbuf[st].address && S->vbuf[st].size <= (64u << 20)) { vh = 1469598103934665603ull; const uint8_t *p = (const uint8_t *)nxrt_g2h(S->vbuf[st].address); for (uint64_t k = 0; k < S->vbuf[st].size; k++) { vh ^= p[k]; vh *= 1099511628211ull; } }
            if (pdh && di && di->ibuf && !di->ind && di->count > 0 && di->count < (1u << 24)) { int isz = di->itype == 0 ? 1 : di->itype == 1 ? 2 : 4; ih = 1469598103934665603ull; const uint8_t *p = (const uint8_t *)nxrt_g2h(di->ibuf); for (uint64_t k = 0; k < (uint64_t)di->count * isz; k++) { ih ^= p[k]; ih *= 1099511628211ull; } }
            PD("  in%d fmt%#x off%u stream%u stride%u div%u vb=%#llx/%llu ct%d v%u %s vh=%016llx ih=%016llx", a, S->attr[a].fmt, S->attr[a].offset, S->attr[a].stream,
            S->stream[st].stride, S->stream[st].divisor, (unsigned long long)S->vbuf[st].address, (unsigned long long)S->vbuf[st].size, sh[0]->in[i].ct, v0, hx, (unsigned long long)vh, (unsigned long long)ih); }
    }
    if (vkq_on()) vkq_close(cb);
    if (S->vis_on && P.query < 0) { int q = q_alloc(); if (q >= 0) { vkCmdBeginQuery(cb, R0.qp, (uint32_t)q, 0); P.query = q; g_st.queries++; } }
    // the draw
    uint32_t inst = (uint32_t)((dw ? dw->instances : di->instances) > 0 ? (dw ? dw->instances : di->instances) : 1);
    if (g_vk.has.checkpoints >= 2) { char ck[48]; const vks_shader *vt = sh[0] ? sh[0] : sh[4];   // the pixel shader, and the vertex (or mesh) shader in brackets
        snprintf(ck, sizeof ck, "%s%s%.16s%s", sh[1] ? sh[1]->key : "", sh[1] && vt ? " (vs " : "", vt ? vt->key : "", sh[1] && vt ? ")" : "");
        uint64_t cks = vk_checkpoint(cb, 'd', ck, inst, 0, 0, ind != 0);
        if (cks && sh[0]) { char nb[300]; snprintf(nb, sizeof nb, "%s; %s %u from %d", g_vsnote, di ? "indexed, base vertex" : "vertices", di ? (unsigned)di->count : dw ? (unsigned)dw->count : 0u, di ? (int)di->base_vertex : dw ? (int)dw->first : 0); vk_ck_note(cks, nb); } }
    if (fr) { fr->flags |= FL_DRAWN; fr->binst = g_draw_binst; if (ind) vkf_note_args(fr, ind, dw ? 16 : 20, mdi); g_pv_ps = fr->ps;
        if (vkw_wants(fr->ps) || vkw_wants(fr->vs)) for (int s = 0; s < 2; s++) if (sh[s]) for (int i = 0; i < sh[s]->nb; i++) { const vks_bind *bb = &sh[s]->b[i];
            if (bb->kind == VKB_CBUF && S->ubo[s][bb->reg].addr) vkw_note(cb, fr->vs, s, bb->reg, S->ubo[s][bb->reg].addr, (uint32_t)S->ubo[s][bb->reg].size);
            if (bb->kind == VKB_SBUF && bb->reg >= 0 && bb->reg < 16 && S->ssbo[s][bb->reg].addr) vkw_note(cb, fr->vs, s, 100 + bb->reg, S->ssbo[s][bb->reg].addr, (uint32_t)S->ssbo[s][bb->reg].size); } }
    if (vkq_on() && fr && !vkq_resetting()) vkq_begin(cb, fr->vs, fr->ps, dw ? (uint32_t)dw->count : (uint32_t)di->count, di ? di->base_vertex : dw->first, di ? di->ibuf : 0, (uint32_t)P_index(), fr->rt, P.query < 0);
    // NXRT_VK_REPEAT=<vertex shader key>:<n> (test, the GPU freeze): that shader's direct draws are recorded n times in a row, same state, so a fault that
    // depends on one draw comes n times sooner (the picture changes where they blend)
    int rep = 1;
    { static char rk[17]; static int rn = -1; if (rn < 0) { const char *e = getenv("NXRT_VK_REPEAT"); rn = 0; if (e && strlen(e) > 17 && e[16] == ':') { memcpy(rk, e, 16); rk[16] = 0; rn = atoi(e + 17); } }
      if (rn > 1 && sh[0] && !strcmp(sh[0]->key, rk)) rep = rn; }
    // NXRT_VK_DRAWLOG=KEY[,KEY...] (test, up to 8 shader keys): the first draw whose vertex or pixel shader has one of these keys is logged with its instances,
    // vertices and vertex-stage bindings, and a screenshot of that frame goes beside the log; then how many draws of it in each 5 s that had any.
    // Finds when in a run a shader starts to be drawn
    { static uint64_t dn[8], dt[8], dfirst[8]; char (*dl)[17] = g_dl;
      int k = dl_find(sh[0] ? sh[0]->key : NULL); if (k < 0) k = dl_find(sh[1] ? sh[1]->key : NULL);
      if (k >= 0) {
          uint64_t now = now_ns();
          if (!dfirst[k]++) { VKLOG("drawlog: first draw of %s at frame %llu (vs %s, ps %s), %u instances, %u %s; bound: %s", dl[k], (unsigned long long)g_dl_frame, sh[0] ? sh[0]->key : "-", sh[1] ? sh[1]->key : "-",
                                     inst, di ? (unsigned)di->count : dw ? (unsigned)dw->count : 0u, di ? "indices" : "vertices", g_vsnote); vks_shot_request(""); dt[k] = now;
              char vi[1600]; size_t n = 0; n += (size_t)snprintf(vi + n, sizeof vi - n, "topology %d, expand %d, first %d, base instance %u; attributes", (int)topo, (int)expand, dw ? (int)dw->first : di ? (int)di->base_vertex : 0, g_draw_binst);
              for (uint32_t i = 0; i < g_lna && n < sizeof vi - 64; i++) n += (size_t)snprintf(vi + n, sizeof vi - n, " a%u:s%u fmt%d +%u", g_lva[i].location, g_lva[i].binding, (int)g_lva[i].format, g_lva[i].offset);
              n += (size_t)snprintf(vi + n, sizeof vi - n, "; streams");
              for (uint32_t i = 0; i < g_lnb && n < sizeof vi - 96; i++) { uint32_t s = g_lvb[i].binding; n += (size_t)snprintf(vi + n, sizeof vi - n, " s%u stride %u %s div %u range %#llx+%#llx", s, g_lvb[i].stride,
                  g_lvb[i].inputRate == VK_VERTEX_INPUT_RATE_INSTANCE ? "inst" : "vert", g_lvb[i].divisor, s < 16 ? (unsigned long long)S->vbuf[s].address : 0ull, s < 16 ? (unsigned long long)S->vbuf[s].size : 0ull); }
              VKLOG("drawlog: %s vertex input: %s", dl[k], vi); }
          dn[k]++; if (now - dt[k] > 5000000000ull) { VKLOG("drawlog: %s drawn %llu times in %.1f s (frame %llu)", dl[k], (unsigned long long)dn[k], (now - dt[k]) / 1e9, (unsigned long long)g_dl_frame); dn[k] = 0; dt[k] = now; }
          } }
    if (tf) {
        uint64_t nv = (uint64_t)(dw ? dw->count : di->count) * (uint64_t)(inst ? inst : 1);
        if (ind) { RED_ONCE(116, "an indirect draw captured by transform feedback: the bytes written are taken as the whole buffers"); nv = ~0ull >> 16; }
        else switch (prim) {
            case NVN_DRAW_PRIMITIVE_POINTS: break;
            case NVN_DRAW_PRIMITIVE_LINES: nv &= ~1ull; break;
            case NVN_DRAW_PRIMITIVE_LINE_STRIP: nv = nv > 1 ? 2 * (nv - 1) : 0; break;
            case NVN_DRAW_PRIMITIVE_TRIANGLES: nv -= nv % 3; break;
            default: nv = nv > 2 ? 3 * (nv - 2) : 0; break;   // strips and fans: three vertices a triangle
        }
        tf_begin(cb, &xl, nv);
    }
    rcg_scope rcs __attribute__((cleanup(rcg_scope_end))) = {cb, rcg_begin(cb)};   // the draw under a GPU render condition (rcg_eval); ended on every way out
    if (mesh) {
        static uint64_t nm; if (!(nm++ & 0xfff)) VKLOG("mesh draws so far: %llu; this one %d workgroups, task shader %s, mesh shader %s, fragment shader %s", (unsigned long long)nm, dw->count, sh[3] ? sh[3]->key : "-", sh[4]->key, sh[1] ? sh[1]->key : "-");
        if (mib) vkCmdDrawMeshTasksIndirectEXT(cb, mib, mio, 1, 12); else vkCmdDrawMeshTasksEXT(cb, (uint32_t)dw->count, 1, 1);
    }
    else if (dw) {
        if (ind && expand == VKP_EXPAND_QUADS) {   // no indirect form of the expansion: the arguments as guest memory holds them now (as the indexed count below; M6, gameplay)
            uint32_t a[4] = {0, 1, 0, 0}; for (int k = 0; k < 4; k++) if (!read_u32(ind + 4 * (uint64_t)k, &a[k])) { RED_ONCE(58, "indirect quads whose arguments cannot be read: not drawn"); return; }
            RED_ONCE(57, "indirect quads: drawn with the arguments guest memory holds when they are recorded (%u vertices, %u instances)", a[0], a[1]);
            if (a[1] > 65536) { RED_ONCE(56, "indirect quads with %u instances in guest memory (a count the GPU had not written yet?): not drawn", a[1]); return; }   // #17: a stale count must not keep the GPU busy past Windows' timeout
            if (a[0] >= 4 && a[1]) { vkCmdBindIndexBuffer(cb, R0.quads, 0, VK_INDEX_TYPE_UINT32); vkCmdDrawIndexed(cb, (a[0] / 4 < 65536 ? a[0] / 4 : 65536) * 6, a[1], 0, (int32_t)a[2], a[3]); }
        }
        else if (ind) { VkBuffer b; VkDeviceSize o;
            if (mdi_gpu) { VkBuffer cbuf; VkDeviceSize coff;
                if (vkm_use(ind, (uint64_t)(mdi_max - 1) * (uint64_t)mdi_stride + 16, &b, &o) && vkm_use(mdi, 4, &cbuf, &coff) && !(coff & 3)) {
                    vkCmdDrawIndirectCount(cb, b, o, cbuf, coff, (uint32_t)mdi_max, (uint32_t)mdi_stride); return; }
                RED_ONCE(53, "an indirect-count multi-draw whose records or count are not in one memory pool: only its first draw is made"); }
            if (!vkm_use(ind, 16, &b, &o)) { RED_ONCE(59, "indirect draw arguments at %#llx are in no memory pool", (unsigned long long)ind); return; }
            vkCmdDrawIndirect(cb, b, o, 1, 16); }
        else if (expand == VKP_EXPAND_QUADS) { if (dw->count >= 4) { vkCmdBindIndexBuffer(cb, R0.quads, 0, VK_INDEX_TYPE_UINT32); vkCmdDrawIndexed(cb, (uint32_t)(dw->count / 4) * 6, inst, 0, dw->first, (uint32_t)dw->base_instance); } }
        else if (dw->count > 0) for (int r = 0; r < rep; r++) vkCmdDraw(cb, (uint32_t)dw->count, inst, (uint32_t)dw->first, (uint32_t)dw->base_instance);
    } else {
        int isz = di->itype == NVN_INDEX_TYPE_UNSIGNED_BYTE ? 1 : di->itype == NVN_INDEX_TYPE_UNSIGNED_SHORT ? 2 : 4;
        VkIndexType it = isz == 1 ? VK_INDEX_TYPE_UINT8_EXT : isz == 2 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
        if (isz == 1 && !g_vk.has.index_u8) { RED_ONCE(60, "8-bit indices without VK_EXT_index_type_uint8: not drawn"); return; }
        VkBuffer b; VkDeviceSize o;
        if (expand == VKP_EXPAND_QUADS) {   // indexed quads: expanded from guest memory into a triangle list (nvn_mtl.m nvn_expand_primitive)
            if (ind || di->count < 4) { if (ind) RED_ONCE(61, "indirect indexed quads are not drawn"); return; }
            uint32_t nq = (uint32_t)di->count / 4; uint32_t *d = arena((VkDeviceSize)nq * 24, 16, &b, &o); if (!d) return;
            const uint8_t *src = (const uint8_t *)nxrt_g2h(di->ibuf);
            for (uint32_t q = 0; q < nq; q++) { uint32_t v[4]; for (int j = 0; j < 4; j++) { uint32_t x = 0; memcpy(&x, src + (size_t)(4 * q + j) * isz, (size_t)isz); v[j] = x; }
                d[6 * q] = v[0]; d[6 * q + 1] = v[1]; d[6 * q + 2] = v[2]; d[6 * q + 3] = v[0]; d[6 * q + 4] = v[2]; d[6 * q + 5] = v[3]; }
            vkCmdBindIndexBuffer(cb, b, o, VK_INDEX_TYPE_UINT32);
            vkCmdDrawIndexed(cb, nq * 6, inst, 0, di->base_vertex, (uint32_t)di->base_instance);
        } else {
            uint32_t icount = (uint32_t)(di->count > 0 ? di->count : 1);
            if (ind) cmp_read(3, ind, 4);
            if (ind && !read_u32(ind, &icount)) icount = 4096;   // an indirect draw's index count, as guest memory holds it now
            uint64_t n = (uint64_t)(icount ? icount : 1) * isz;
            if (!vkm_use(di->ibuf, n, &b, &o) && !vkm_use(di->ibuf, (uint64_t)isz, &b, &o)) { RED_ONCE(62, "index buffer at %#llx is in no memory pool", (unsigned long long)di->ibuf); return; }
            if (o % isz) { RED_ONCE(63, "index buffer at an address not aligned to its index size: not drawn"); return; }
            vkCmdBindIndexBuffer(cb, b, o, it);
            if (ind && mdi_gpu) { VkBuffer ab, cbuf; VkDeviceSize ao, coff;
                if (vkm_use(ind, (uint64_t)(mdi_max - 1) * (uint64_t)mdi_stride + 20, &ab, &ao) && vkm_use(mdi, 4, &cbuf, &coff) && !(coff & 3)) vkCmdDrawIndexedIndirectCount(cb, ab, ao, cbuf, coff, (uint32_t)mdi_max, (uint32_t)mdi_stride);
                else { RED_ONCE(53, "an indirect-count multi-draw whose records or count are not in one memory pool: only its first draw is made");
                       if (vkm_use(ind, 20, &ab, &ao)) vkCmdDrawIndexedIndirect(cb, ab, ao, 1, 20); } }
            else if (ind) { VkBuffer ab; VkDeviceSize ao; if (!vkm_use(ind, 20, &ab, &ao)) { RED_ONCE(59, "indirect draw arguments are in no memory pool"); return; } vkCmdDrawIndexedIndirect(cb, ab, ao, 1, 20); }
            else if (di->count > 0) for (int r = 0; r < rep; r++) vkCmdDrawIndexed(cb, (uint32_t)di->count, inst, 0, di->base_vertex, (uint32_t)di->base_instance);
        }
    }
    rcg_scope_end(&rcs);   // inside the rendering still (a pass_end below must not come before it)
    if (g_tf.active) tf_end(cb);
    g_st.draws++;
    (void)swrites;
    if (g_nwb >= 240) pass_end();   // the write-back list is nearly full: record the copies now
}

// ---------- nn::ndve's movie network by the host ----------
// A Switch 2 movie (Ocarina of Time's title and opening, AV1 1920x1080) goes from the decoder's planes to the screen through nn::ndve's model
// (Movie/Ndve/Ndve-Nvn2-vid_seq5.dat), 14 compute dispatches a frame: the colour conversion (49dff010) into an RGBA8 picture, a U-Net of eleven convolutions on tensors of
// 960x540x16 half floats (ba079f68 packs the picture, 5a7d69b0 adds the last convolution to it, into an RGB10A2 picture), and a 4/3 resampler (4f41ccf2) into the
// 2560x1440 texture the game draws. nxnative runs the network as kernels of its own (docs/reference/shaders.md "The NDVE movie network by the host", MIT, (c) seedds);
// the recognition by the model's shader keys is from there. Here the translated convolutions write their tensors through raw global memory (52 MB a frame copied back to
// guest memory and uploaded again: the title ran at 27 FPS, so its 60-picture movie at half speed) and the translated resampler gives garbage (its warp shuffles over
// shared memory need the newer translator). So the host takes the model's place with what it surely computes: the convolutions are skipped, the picture is copied where
// the last one would have added its correction, and the resampler is a linear blit. What is lost is the network's correction (a learned sharpening of the decoded
// picture), not the picture. NXRT_VK_NDVE=0 (gamectl set ndve 0) runs the game's dispatches as they are.
static VkImageLayout xfer_in(VkCommandBuffer cb, vkt_image *im, int dst);
static void xfer_out(VkCommandBuffer cb, vkt_image *im, VkImageLayout l);
static int ndve_kind(const char *key) {   // 1: a convolution (skipped), 2: the picture + correction (a copy), 3: the resampler (a linear blit)
    static const char *conv[] = {"ba079f68ae288dba", "a8b4fb48fee0ccf8", "e2eebd7ba18fe35f", "e6be82d835fbe4d3", "9442573ee4ace011", "0a56002cdc7e1fce", "d15370a382630d4e", "7f7ff0f36b54d90f"};
    if (key[0] == '5' && !strcmp(key, "5a7d69b067a7f011")) return 2;
    if (key[0] == '4' && !strcmp(key, "4f41ccf24f163e0d")) return 3;
    for (unsigned i = 0; i < sizeof conv / sizeof *conv; i++) if (!strcmp(key, conv[i])) return 1;
    return 0;
}
static vkt_image *ndve_image(const vks_shader *cs, int kind) {   // the first texture (kind VKB_TEX) or image (VKB_IMG) the kernel binds
    for (int i = 0; i < cs->nb; i++) { const vks_bind *b = &cs->b[i]; if (b->kind != kind || b->reg < 0 || b->reg >= 32) continue;
        uint64_t h = kind == VKB_IMG ? S->img[5][b->reg] : tex_slot_h(5, (unsigned)b->reg); vkt_reg r; int tid = (int)(h & 0xfffff);
        if (tid <= 0 || !vkt_reg_copy(tid, &r) || r.gone) return NULL;
        vkt_image *im = vkt_resolve(&r.t);
        if (im && kind == VKB_IMG) { { void nvn_pool_gpu_written(const void *pool); nvn_pool_gpu_written(r.t.pool); }
            if (!(im->usage & VK_IMAGE_USAGE_STORAGE_BIT) && vkt_want_image(&r.t)) im = vkt_resolve(&r.t);
            if (im && !(im->usage & VK_IMAGE_USAGE_STORAGE_BIT) && im->cls == VKT_STORAGE && vkt_to_gpu(&r.t)) im = vkt_resolve(&r.t); }   // as img_view   // as img_view: the image the game's kernel would have written (an sRGB texture in its UNORM twin)
        return im; }
    return NULL;
}
static int ndve_host(const vks_shader *cs) {   // 1: the dispatch is done (or dropped) here
    int kind = ndve_kind(cs->key); if (!kind || !vkc_int("ndve", 1)) return 0;
    static int said; if (!said) { said = 1; VKLOG("movie network (nn::ndve): the host converts and scales the pictures itself, the model's convolutions are skipped (NXRT_VK_NDVE=0: the game's dispatches)"); }
    g_st.ndve++;
    if (kind == 1) { PD("dispatch cs=%s: nn::ndve convolution, skipped (the host's movie path)", cs->key); return 1; }
    vkt_image *s = ndve_image(cs, VKB_TEX), *d = ndve_image(cs, VKB_IMG);
    if (!s || !d || s == d || s->samples != 1 || d->samples != 1) { RED_ONCE(96, "movie network: the picture or its destination of kernel %s is not there: the game's dispatch runs", cs->key); return 0; }
    pass_end();
    VkCommandBuffer cb = vks_cb(); barrier_all(cb);
    VkImageLayout ls = xfer_in(cb, s, 0), ld = xfer_in(cb, d, 1);
    VkImageBlit r = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {(int32_t)s->w, (int32_t)s->h, 1}}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {(int32_t)d->w, (int32_t)d->h, 1}}};
    vkCmdBlitImage(cb, s->img, ls, d->img, ld, 1, &r, s->w == d->w && s->h == d->h ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
    xfer_out(cb, d, ld); xfer_out(cb, s, ls);
    d->content = 1; td_note(d);
    PD("dispatch cs=%s: nn::ndve %s by the host, ser%llu %ux%u -> ser%llu %ux%u", cs->key, kind == 2 ? "picture" : "resampler", (unsigned long long)s->serial, s->w, s->h, (unsigned long long)d->serial, d->w, d->h);
    return 1;
}

// ---------- agl's NDSR networks of the "vr" packs by the host ----------
// Ocarina of Time ends its 3D frame with four compute kernels of agl's NDSR library (agl_ndsr_vr.pck, agl_ndsr_vr_light.pck: an anti-aliasing and upscaling network
// written for the Switch 2's tensor cores): two that prepare an RGBA8 picture of the frame, one that packs the frame (the square root of its colour) into an RGB9E5
// texture, and the network itself, from that texture into the R11G11B10F picture the game shows. Translated by this repository's translator build they give noise
// (192- and 128-thread groups with matrix products and warp shuffles over shared memory, as nn::ndve's resampler above): the game ran, and its picture was coloured
// marble. The kernels are recognised by their keys (the packs' compute shaders, from nxnative's shader map of the game, which names a shader by where it came from:
// dm/games/0400486024DEC000/shader_map.tsv; MIT, (c) seedds). The packing kernel's frame is remembered and the network becomes a linear blit of it into the
// network's destination; the others are skipped. What is lost is the network's anti-aliasing (and, with the game's dynamic resolution, its learned upscale: the blit
// scales). NXRT_VK_NDSR=0 (gamectl set ndsr 0): the game's kernels run
static int ndsr_key(const char *key) {
    static const char *k[] = {"04135bb812a0d66e", "1fdc85178b60f6ce", "2f9bca45ef842a3b", "48d00da84b3484df", "6160882513197af3", "7c511cc23ff85d14", "8df148d58b7cbe8e", "927ceaf3cf1be240", "9327ea56aafa15b9",
        "a335c1db6270c355", "aad7ea7e5c02f41d", "b106afba1a18faa9", "bdb298c6aa71a298", "c8b20adc9d4978e0", "d8fffc05afaaa981", "d99fbeeb53d38847", "fa3033d05c0a41d6",
        "14c10aa70b81f04e", "17c6bd35f159a957", "3426ccfe7d691d0f", "3bed6a425f72e4d6", "45f7364945aff920", "49e67caae643e42a", "4aa7eec58d2fa656", "57cdcd5913bd385f", "7a5a51af95b27ae5", "92918e9b7e2f89a4",
        "aec4dfce7ab3cefa", "c16ce0c879c981a3", "caf3a6e1b2f70605", "d17eefaff4f0bc23", "ddc1143b7932a93e", "e30678db92cf66ff", "e4b49569547e3d47", "f0c1f33f84b619dc", "f407ab4429b8eae6", "f8965bffbdf51d78"};
    for (unsigned i = 0; i < sizeof k / sizeof *k; i++) if (key[0] == k[i][0] && !strcmp(key, k[i])) return 1;
    return 0;
}
// The host's stand-in for the NDSR network: FXAA (shaders/aa_fxaa.comp) from the frame into an RGBA16F image of this layer's, then blitted into the
// network's output. The network is a single-frame (spatial) anti-aliasing and upscaling network: it reads only the frame and its weights. Copied
// as it was, the frame kept every jagged and sub-pixel edge, and Ocarina of Time's grass and plants crawled and flickered as the camera moved.
// NXRT_VK_NDSR_AA=0: the plain copy, as before. Returns 0 when it cannot run (the caller copies)
static struct { int state; VkDescriptorSetLayout dsl; VkPipelineLayout pl; VkPipeline pipe; VkSampler samp; VkImage img; VkImageView view; vk_alloc mem; uint32_t w, h; int fresh; } g_aa;
static int ndsr_aa(VkCommandBuffer cb, vkt_image *s, vkt_image *d) {
    if (!vkc_int("ndsr_aa", 1) || g_aa.state == 2) return 0;
    if (!g_aa.state) { g_aa.state = 2;
        VkDescriptorSetLayoutBinding b[2] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}, {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
        VkDescriptorSetLayoutCreateInfo dci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 2, b};
        VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 16};
        VkShaderModuleCreateInfo mci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof aa_fxaa_comp_spv, aa_fxaa_comp_spv}; VkShaderModule m = VK_NULL_HANDLE;
        VkSamplerCreateInfo sci = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, NULL, 0, VK_FILTER_LINEAR, VK_FILTER_LINEAR, VK_SAMPLER_MIPMAP_MODE_NEAREST,
                                   VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, 0, VK_FALSE, 1, VK_FALSE, VK_COMPARE_OP_NEVER, 0, 0, VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK, VK_FALSE};
        if (vkCreateDescriptorSetLayout(g_vk.dev, &dci, NULL, &g_aa.dsl) == VK_SUCCESS && vkCreateSampler(g_vk.dev, &sci, NULL, &g_aa.samp) == VK_SUCCESS &&
            vkCreateShaderModule(g_vk.dev, &mci, NULL, &m) == VK_SUCCESS) {
            VkPipelineLayoutCreateInfo lci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &g_aa.dsl, 1, &pr};
            VkComputePipelineCreateInfo cpi = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, NULL, 0, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main", NULL}};
            if (vkCreatePipelineLayout(g_vk.dev, &lci, NULL, &g_aa.pl) == VK_SUCCESS) { cpi.layout = g_aa.pl;
                if (vkCreateComputePipelines(g_vk.dev, VK_NULL_HANDLE, 1, &cpi, NULL, &g_aa.pipe) == VK_SUCCESS) { g_aa.state = 1; VKLOG("NDSR: the host's stand-in is FXAA on the frame (NXRT_VK_NDSR_AA=0: a plain copy)"); } }
        }
        if (m) vkDestroyShaderModule(g_vk.dev, m, NULL);
        if (g_aa.state != 1) { VKRED("NDSR: the FXAA stand-in could not be made: the frame is copied as it is"); return 0; }
    }
    if (g_aa.w != s->w || g_aa.h != s->h) {   // this layer's image at the frame's size; an old one may still be in use by the GPU, so it is kept (a resize is rare)
        VkImageCreateInfo ic = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_R16G16B16A16_SFLOAT, {s->w, s->h, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT,
                                VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED};
        VkImage img; vk_alloc mem; VkImageView view; VkMemoryRequirements mr;
        if (vkCreateImage(g_vk.dev, &ic, NULL, &img) != VK_SUCCESS) return 0;
        vkGetImageMemoryRequirements(g_vk.dev, img, &mr);
        if (vk_alloc_mem(&mr, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, &mem)) { vkDestroyImage(g_vk.dev, img, NULL); return 0; }
        vkBindImageMemory(g_vk.dev, img, mem.mem, mem.off);
        VkImageViewCreateInfo vc = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, img, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R16G16B16A16_SFLOAT, {0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        if (vkCreateImageView(g_vk.dev, &vc, NULL, &view) != VK_SUCCESS) { vkDestroyImage(g_vk.dev, img, NULL); vk_free_mem(&mem); return 0; }
        g_aa.img = img; g_aa.mem = mem; g_aa.view = view; g_aa.w = s->w; g_aa.h = s->h; g_aa.fresh = 1;
    }
    VkImageView sv = vkt_view_raw_(s, s->fi->vk, VK_IMAGE_VIEW_TYPE_2D, 0, 1, 0, 1, VK_IMAGE_ASPECT_COLOR_BIT, NULL);
    VkDescriptorSet set = sv ? dset_alloc(g_aa.dsl) : VK_NULL_HANDLE;
    if (!set) return 0;
    VkImageLayout sl = s->rest == VK_IMAGE_LAYOUT_GENERAL ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkDescriptorImageInfo si = {g_aa.samp, sv, sl}, oi = {VK_NULL_HANDLE, g_aa.view, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, set, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &si, NULL, NULL},
                                 {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, set, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &oi, NULL, NULL}};
    vkUpdateDescriptorSets(g_vk.dev, 2, w, 0, NULL);
    if (sl != s->rest) vk_image_barrier(cb, s->img, s->aspect, s->rest, sl, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    vk_image_barrier(cb, g_aa.img, VK_IMAGE_ASPECT_COLOR_BIT, g_aa.fresh ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                     VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
    g_aa.fresh = 0;
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_aa.pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_aa.pl, 0, 1, &set, 0, NULL);
    struct { float rx, ry; int32_t w, h; } pc = {1.0f / (float)s->w, 1.0f / (float)s->h, (int32_t)s->w, (int32_t)s->h};
    vkCmdPushConstants(cb, g_aa.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
    vkCmdDispatch(cb, (s->w + 7) / 8, (s->h + 7) / 8, 1);
    g_last_pipe = VK_NULL_HANDLE;   // as the replay does after a compute bind (vk_replay.c dispatch)
    if (sl != s->rest) vk_image_barrier(cb, s->img, s->aspect, sl, s->rest, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
    vk_image_barrier(cb, g_aa.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    VkImageLayout ld = xfer_in(cb, d, 1);
    VkImageBlit bl = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {(int32_t)s->w, (int32_t)s->h, 1}}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {(int32_t)d->w, (int32_t)d->h, 1}}};
    vkCmdBlitImage(cb, g_aa.img, VK_IMAGE_LAYOUT_GENERAL, d->img, ld, 1, &bl, s->w == d->w && s->h == d->h ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
    xfer_out(cb, d, ld);
    return 1;
}
static struct { int tid; uint64_t seq; } g_ndsr;   // the frame the packing kernel read (its texture ID), and the submission it was in
static int ndsr_host(const vks_shader *cs) {   // 1: the dispatch is done (or dropped) here
    if (!ndsr_key(cs->key) || !vkc_int("ndsr", 1)) return 0;
    if (g_pd) for (int i = 0; i < cs->nb; i++) { const vks_bind *b = &cs->b[i]; if ((b->kind != VKB_TEX && b->kind != VKB_IMG) || b->reg < 0 || b->reg >= 32) continue;   // the network's inputs and outputs, for the pass dump
        vkt_reg r; int tid = (int)((b->kind == VKB_TEX ? tex_slot_h(5, (unsigned)b->reg) : (uint64_t)S->img[5][b->reg]) & 0xfffff);
        if (tid > 0 && vkt_reg_copy(tid, &r) && !r.gone) PD("  ndsr %s b%u %s slot%d tid=%d ser%llu fmt%#x %ux%ux%u", cs->key, b->binding, b->kind == VKB_TEX ? "tex" : "img", b->reg, tid, (unsigned long long)r.t.serial, r.t.d.format, r.t.d.width, r.t.d.height, r.t.d.depth); }
    static int said; if (!said) { said = 1; VKLOG("the game's anti-aliasing network (agl NDSR, the vr packs): the host copies the frame itself, the network's kernels are skipped (NXRT_VK_NDSR=0: the game's dispatches)"); }
    vkt_image *d = ndve_image(cs, VKB_IMG);
    if (!d) return 1;   // a kernel with no picture to write: one of the first two, which only feed the others
    int ntex = 0, in_e5 = 0, scene = 0;
    for (int i = 0; i < cs->nb; i++) { const vks_bind *b = &cs->b[i]; if (b->kind != VKB_TEX || b->reg < 0 || b->reg >= 32) continue;
        vkt_reg r; int tid = (int)(tex_slot_h(5, (unsigned)b->reg) & 0xfffff); if (tid <= 0 || !vkt_reg_copy(tid, &r) || r.gone) continue;
        ntex++; if (r.t.d.format == 0x40) in_e5 = 1; else if (r.t.d.format != 0x25 && r.t.d.format != 0x38 && r.t.d.width >= 256) scene = tid; }   // not the RGBA8 picture of the first kernels
    if (d->d.format == 0x40) { if (scene) { g_ndsr.tid = scene; g_ndsr.seq = vks_take_seq(); } PD("dispatch cs=%s: NDSR packing kernel, skipped (the host's path); the frame is texture ID %d", cs->key, scene); return 1; }
    if (!in_e5) { PD("dispatch cs=%s: NDSR kernel, skipped (the host's path)", cs->key); return 1; }
    vkt_reg r; vkt_image *s = g_ndsr.tid && vkt_reg_copy(g_ndsr.tid, &r) && !r.gone ? vkt_resolve(&r.t) : NULL;
    if (!s || s == d || s->samples != 1 || d->samples != 1 || (s->aspect & ~(VkImageAspectFlags)VK_IMAGE_ASPECT_COLOR_BIT)) { RED_ONCE(124, "NDSR: the frame the network %s reads is not known: the game's dispatch runs", cs->key); return 0; }
    pass_end();
    VkCommandBuffer cb = vks_cb(); barrier_all(cb);
    if (ndsr_aa(cb, s, d)) { d->content = 1; td_note(d);
        PD("dispatch cs=%s: NDSR network by the host (FXAA), ser%llu %ux%u -> ser%llu %ux%u", cs->key, (unsigned long long)s->serial, s->w, s->h, (unsigned long long)d->serial, d->w, d->h); return 1; }
    VkImageLayout ls = xfer_in(cb, s, 0), ld = xfer_in(cb, d, 1);
    VkImageBlit bl = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {(int32_t)s->w, (int32_t)s->h, 1}}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {(int32_t)d->w, (int32_t)d->h, 1}}};
    vkCmdBlitImage(cb, s->img, ls, d->img, ld, 1, &bl, s->w == d->w && s->h == d->h ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
    xfer_out(cb, d, ld); xfer_out(cb, s, ls);
    d->content = 1; td_note(d);
    PD("dispatch cs=%s: NDSR network by the host, ser%llu %ux%u -> ser%llu %ux%u", cs->key, (unsigned long long)s->serial, s->w, s->h, (unsigned long long)d->serial, d->w, d->h);
    return 1;
}

// ---------- A big compute kernel's stand-in while its pipeline is made in the background (vk_pipe.c vkp_compute_try) ----------
// A kernel with one texture in and one image out (an upscaler: Splatoon Raiders' agl NDSR network, 1707x960 -> 2560x1440) is stood in for by its texture scaled
// into its image (shaders/cs_standin.comp, with the sRGB decode those networks end with: NXRT_VK_CS_STANDIN_DECODE=0 without); any other shape is skipped. A
// cold start shows the plain scale for as long as the compile takes (27-55 s on NVIDIA for that network) instead of standing still for it
static struct { int state; VkDescriptorSetLayout dsl; VkPipelineLayout pl; VkPipeline pipe; VkImage img; VkImageView view; vk_alloc mem; uint32_t w, h; int fresh; } g_si;
static void cs_standin(const vks_shader *cs) {
    int ntex = 0, nimg = 0;
    for (int i = 0; i < cs->nb; i++) { if (cs->b[i].kind == VKB_TEX) ntex++; else if (cs->b[i].kind == VKB_IMG) nimg++; }
    vkt_image *s = ntex == 1 && nimg == 1 ? ndve_image(cs, VKB_TEX) : NULL, *d = s ? ndve_image(cs, VKB_IMG) : NULL;
    static uint64_t skipped, stood; static const vks_shader *last;
    if (!s || !d || s == d || s->samples != 1 || d->samples != 1 || (s->aspect & ~(VkImageAspectFlags)VK_IMAGE_ASPECT_COLOR_BIT) || (d->aspect & ~(VkImageAspectFlags)VK_IMAGE_ASPECT_COLOR_BIT)) {
        if (!skipped++ || last != cs) VKLOG("compute %s: its pipeline is being made in the background and it is no upscaler (%d textures, %d images): its dispatches are skipped meanwhile", cs->key, ntex, nimg);
        last = cs; return; }
    if (!g_si.state) { g_si.state = 2;
        VkDescriptorSetLayoutBinding b[2] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}, {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
        VkDescriptorSetLayoutCreateInfo dci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 2, b};
        VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 20};
        VkShaderModuleCreateInfo mci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof cs_standin_comp_spv, cs_standin_comp_spv}; VkShaderModule m = VK_NULL_HANDLE;
        if (!g_aa.samp) { VkSamplerCreateInfo sci = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, NULL, 0, VK_FILTER_LINEAR, VK_FILTER_LINEAR, VK_SAMPLER_MIPMAP_MODE_NEAREST,
                                   VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, 0, VK_FALSE, 1, VK_FALSE, VK_COMPARE_OP_NEVER, 0, 0, VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK, VK_FALSE};
                          vkCreateSampler(g_vk.dev, &sci, NULL, &g_aa.samp); }
        if (g_aa.samp && vkCreateDescriptorSetLayout(g_vk.dev, &dci, NULL, &g_si.dsl) == VK_SUCCESS && vkCreateShaderModule(g_vk.dev, &mci, NULL, &m) == VK_SUCCESS) {
            VkPipelineLayoutCreateInfo lci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &g_si.dsl, 1, &pr};
            VkComputePipelineCreateInfo cpi = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, NULL, 0, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main", NULL}};
            if (vkCreatePipelineLayout(g_vk.dev, &lci, NULL, &g_si.pl) == VK_SUCCESS) { cpi.layout = g_si.pl;
                if (vkCreateComputePipelines(g_vk.dev, VK_NULL_HANDLE, 1, &cpi, NULL, &g_si.pipe) == VK_SUCCESS) g_si.state = 1; } }
        if (m) vkDestroyShaderModule(g_vk.dev, m, NULL);
        if (g_si.state != 1) VKRED("compute stand-in could not be made: big kernels' dispatches are skipped while their pipelines compile");
    }
    if (g_si.state != 1) return;
    if (g_si.w != d->w || g_si.h != d->h) {   // an RGBA16F image at the output's size; an old one may still be in use by the GPU, so it is kept (a resize is rare)
        VkImageCreateInfo ic = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_R16G16B16A16_SFLOAT, {d->w, d->h, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT,
                                VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED};
        VkImage img; vk_alloc mem; VkImageView view; VkMemoryRequirements mr;
        if (vkCreateImage(g_vk.dev, &ic, NULL, &img) != VK_SUCCESS) return;
        vkGetImageMemoryRequirements(g_vk.dev, img, &mr);
        if (vk_alloc_mem(&mr, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, &mem)) { vkDestroyImage(g_vk.dev, img, NULL); return; }
        vkBindImageMemory(g_vk.dev, img, mem.mem, mem.off);
        VkImageViewCreateInfo vc = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, img, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R16G16B16A16_SFLOAT, {0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        if (vkCreateImageView(g_vk.dev, &vc, NULL, &view) != VK_SUCCESS) { vkDestroyImage(g_vk.dev, img, NULL); vk_free_mem(&mem); return; }
        g_si.img = img; g_si.mem = mem; g_si.view = view; g_si.w = d->w; g_si.h = d->h; g_si.fresh = 1;
    }
    pass_end();
    VkCommandBuffer cb = vks_cb(); barrier_all(cb);
    VkImageView sv = vkt_view_raw_(s, s->fi->vk, VK_IMAGE_VIEW_TYPE_2D, 0, 1, 0, 1, VK_IMAGE_ASPECT_COLOR_BIT, NULL);
    VkDescriptorSet set = sv ? dset_alloc(g_si.dsl) : VK_NULL_HANDLE;
    if (!set) return;
    VkImageLayout sl = s->rest == VK_IMAGE_LAYOUT_GENERAL ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkDescriptorImageInfo si = {g_aa.samp, sv, sl}, oi = {VK_NULL_HANDLE, g_si.view, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, set, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &si, NULL, NULL},
                                 {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, set, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &oi, NULL, NULL}};
    vkUpdateDescriptorSets(g_vk.dev, 2, w, 0, NULL);
    if (sl != s->rest) vk_image_barrier(cb, s->img, s->aspect, s->rest, sl, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    vk_image_barrier(cb, g_si.img, VK_IMAGE_ASPECT_COLOR_BIT, g_si.fresh ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                     VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
    g_si.fresh = 0;
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_si.pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_si.pl, 0, 1, &set, 0, NULL);
    struct { float rx, ry; int32_t w, h, decode; } pc = {1.0f / (float)d->w, 1.0f / (float)d->h, (int32_t)d->w, (int32_t)d->h, vkc_int("cs_standin_decode", 1)};
    vkCmdPushConstants(cb, g_si.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
    vkCmdDispatch(cb, (d->w + 7) / 8, (d->h + 7) / 8, 1);
    g_last_pipe = VK_NULL_HANDLE;
    if (sl != s->rest) vk_image_barrier(cb, s->img, s->aspect, sl, s->rest, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
    vk_image_barrier(cb, g_si.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    VkImageLayout ld = xfer_in(cb, d, 1);
    VkImageBlit bl = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {(int32_t)d->w, (int32_t)d->h, 1}}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {(int32_t)d->w, (int32_t)d->h, 1}}};
    vkCmdBlitImage(cb, g_si.img, VK_IMAGE_LAYOUT_GENERAL, d->img, ld, 1, &bl, VK_FILTER_NEAREST);
    xfer_out(cb, d, ld);
    d->content = 1; td_note(d);
    if (!stood++ || last != cs) VKLOG("compute %s: stood in for (%ux%u -> %ux%u, scaled%s) while its pipeline is made in the background", cs->key, s->w, s->h, d->w, d->h, vkc_int("cs_standin_decode", 1) ? ", sRGB decoded" : "");
    last = cs;
    PD("dispatch cs=%s: stand-in, ser%llu %ux%u -> ser%llu %ux%u", cs->key, (unsigned long long)s->serial, s->w, s->h, (unsigned long long)d->serial, d->w, d->h);
}

// ---------- Compute (nvn_mtl.m dispatch) ----------
// A dispatch whose compute shader the live translator has not delivered yet waits for it as a draw does (shader_wait, same limits:
// NXRT_VK_SHADER_WAIT_MS, once per program) but with a frame allowance of its own: NXRT_VK_CS_WAIT_FRAME_MS (3000). It shared the draws' 1.5 s,
// and a cold-cache Mario Kart run ran out of it with 8 of 83 dispatches still to come (2026-12-01): what a skipped dispatch would have done once is
// lost, a skipped draw is drawn again next frame. Past the allowance the dispatch is skipped as before. Compute work is often done once: Pokemon Z-A builds the Lumiose station's
// scenery list with two compute passes as the area loads, and with a cold cache they were skipped, so the hall, its pillars and benches
// stayed missing until the game was restarted (2026-12-01). NXRT_VK_CS_WAIT=0: skipped at once, as before
static uint64_t g_cs_wait_frame;   // compute's waits in this frame so far (vkr_frame starts it again)
static const vks_shader *cs_wait(void) {
    static int ms = -1, frame_ms; if (ms < 0) { ms = getenv("SWR_NXS_LIVE") && vkc_int("cs_wait", 1) ? vkc_int("shader_wait_ms", 3000) : 0; frame_ms = vkc_int("cs_wait_frame_ms", 3000); }
    if (ms <= 0 || !S->cprog) return NULL;
    if (g_cs_wait_frame >= (uint64_t)frame_ms * 1000000ull) {
        static uint64_t over; if (!over++) VKLOG("[RED] compute: this frame's wait for shaders from the live translator is used up (%d ms, NXRT_VK_CS_WAIT_FRAME_MS): a dispatch skipped", frame_ms);
        return NULL;
    }
    static uint64_t waited[1024]; uint64_t h = ((uint64_t)(uintptr_t)S->cprog * 1099511628211ull) | 1;
    unsigned k = (unsigned)(h >> 20) & 1023; if (waited[k] == h) return NULL;   // a shader that never comes is skipped from then on
    waited[k] = h;
    const vks_shader *cs = NULL; uint64_t t0 = now_ns();
    nxs_rt_force_look = 1;
    while (!cs && now_ns() - t0 < (uint64_t)ms * 1000000ull) { swr_sleep_ms(5); cs = prog_stage(S->cprog, VKS_CS); }
    nxs_rt_force_look = 0;
    g_cs_wait_frame += now_ns() - t0;
    static uint64_t n, total; n++; total += now_ns() - t0;
    VKLOG("a dispatch waited %.0f ms for its compute shader from the live translator: %s (%llu so far, %.1f s in all)", (now_ns() - t0) / 1e6,
          cs ? cs->key : "it did not come, skipped", (unsigned long long)n, total / 1e9);
    return cs;
}
static void dispatch(const p_dispatch *dp) {
    const vks_shader *cs = S->cprog ? prog_stage(S->cprog, VKS_CS) : NULL;
    if (!cs) cs = cs_wait();
    if (!cs) { g_st.skip_no_shader++; skip_why(S->cprog, VKS_CS, "a dispatch"); return; }
    if (ndve_host(cs) || ndsr_host(cs)) return;
    { static char keys[1024]; static int init; if (!init) { init = 1; const char *e = getenv("NXRT_VK_CS_STANDIN_KEYS"); snprintf(keys, sizeof keys, "%s", e ? e : ""); if (keys[0]) VKLOG("compute: always stood in for %s (NXRT_VK_CS_STANDIN_KEYS, a test)", keys); }
      if (keys[0] && strstr(keys, cs->key)) { cs_standin(cs); return; } }   // test switch: the plain scale instead of the kernel (an upscaler's output suspected, AMD 2026-11-28)
    VkPipelineLayout layout; int pending; VkPipeline pipe = vkp_compute_try(cs, &layout, &pending);
    if (!pipe) { if (pending) cs_standin(cs); return; }
    pass_end();
    if (dp->ind || (dp->x && dp->y && dp->z)) for (int i = 0; i < cs->nfirst; i++) { const p_bind_buf *u = &S->ssbo[5][cs->first[i].reg]; if (u->addr) vkr_fill(u->addr + 4ull * cs->first[i].word, 4, cs->first[i].value); }   // the shader's first invocation's stores, in order (nxs_spv.py FirstStore)
    VkCommandBuffer cb = vks_cb();
    vkf_args_flush(cb);
    { vkf_row *fr = vkf_row_next(); if (fr) { fr->vs = vkf_key(cs->key); fr->flags = FL_DISPATCH | FL_DRAWN | (dp->ind ? FL_INDIRECT : 0); fr->pass = (uint32_t)g_st.passes; fr->a[0] = (uint32_t)dp->x; fr->a[1] = (uint32_t)dp->y; fr->a[2] = (uint32_t)dp->z; } if (vkc_hidden(vkf_key(cs->key))) { if (fr) fr->flags = (fr->flags | FL_HIDDEN) & ~(uint32_t)FL_DRAWN; return; } }
    g_dispatch_dim[0] = (uint32_t)dp->x; g_dispatch_dim[1] = (uint32_t)dp->y; g_dispatch_dim[2] = (uint32_t)dp->z;
    if (dp->ind) cmp_read(4, dp->ind, 12);
    if (dp->ind) for (int i = 0; i < 3; i++) read_u32(dp->ind + 4 * i, &g_dispatch_dim[i]);   // for c0's dispatch words: the record as guest memory holds it now (the GPU copy below replaces them)
    // An indirect dispatch's record is often written by the GPU work just before it (a culling pass sizing the next): read on the CPU here it can be
    // last frame's or 0 (NXRT_VK_CMP_READS found 308 of 3,608 in Ocarina of Time's first scene). So its workgroup counts go into c0 on the GPU, from the
    // record, right before the dispatch, as the console's GPU reads them when the dispatch runs. A fresh set (and c0) for each such dispatch.
    // NXRT_VK_DISPATCH_C0_GPU=0: the CPU's read only, as before
    int c0_gpu = dp->ind && vkc_int("dispatch_c0_gpu", 1);
    if (c0_gpu) { g_bver[5]++; g_c0_buf = VK_NULL_HANDLE; }
    int swrites = 0;
    VkDescriptorSet ds = write_set(cs, 5, &swrites);
    if (!ds) return;
    { extern uint64_t vks_cur_seq(void); uint64_t sq = vks_cur_seq();
      if (!vkc_int("dispatch_order", 1) || !g_disp_chain || g_disp_seq != sq || g_gbar || c0_gpu || g_stage_now) {
          static uint64_t why[5]; why[!g_disp_chain ? 0 : g_disp_seq != sq ? 1 : c0_gpu ? 2 : g_gbar ? 3 : 4]++;
          static uint64_t wl[4096]; if (!g_disp_chain && g_last_ba > 0 && g_last_ba < 4096) wl[g_last_ba]++;
          barrier_all(cb); g_disp_ordered++;
          if (!(g_disp_ordered % 20000)) { char b[300]; int o = 0; for (int r = 0; r < 6; r++) { int best = 0; for (int i = 1; i < 4096; i++) if (wl[i] > wl[best]) best = i; if (!wl[best]) break; o += snprintf(b + o, sizeof b - o, " line %d: %llu,", best, (unsigned long long)wl[best]); wl[best] = 0; } VKLOG("no chain after:%s", b); }
          if (!(g_disp_ordered % 20000)) VKLOG("ordered dispatches: no chain %llu, other submission %llu, c0 from GPU %llu, game barrier %llu", (unsigned long long)why[0], (unsigned long long)why[1], (unsigned long long)why[2], (unsigned long long)why[3]); }
      else g_disp_relaxed++;
      g_gbar = 0; g_disp_seq = sq; g_stage_now = 0;
      if (g_stage_n && !(g_stage_disp % 5000) && g_stage_lastd == (uint32_t)g_st.dispatches + 1) VKLOG("storage buffers staged in VRAM so far: %llu copies (%llu written, copied back), %llu MB, in %llu dispatches (NXRT_VK_STAGE_RO=%d KB, STAGE_RW=%d KB)", (unsigned long long)g_stage_n, (unsigned long long)g_stage_rw_n, (unsigned long long)(g_stage_b >> 20), (unsigned long long)g_stage_disp, stage_ro_kb(), stage_rw_kb());
      if (!((g_disp_relaxed + g_disp_ordered) % 20000)) VKLOG("compute dispatches so far: %llu after a barrier (the game's, other work before them, or switched off), %llu right after another dispatch with none (NVN's order)",
                                                          (unsigned long long)g_disp_ordered, (unsigned long long)g_disp_relaxed); }
    if (c0_gpu && g_c0_buf) { VkBuffer ib; VkDeviceSize io;
        if (vkm_use(dp->ind, 12, &ib, &io)) {
            VkBufferCopy cp[2] = {{io, g_c0_off + DMSH_C0_DISPATCH, 12}, {io, g_c0_off + DMSH_C0_DISPATCH_NVN2, 12}};
            vkCmdCopyBuffer(cb, ib, g_c0_buf, 2, cp);
            vk_mem_barrier(cb, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_UNIFORM_READ_BIT | VK_ACCESS_2_SHADER_READ_BIT);
            { static uint64_t n; if (!n++) VKLOG("indirect dispatches: their workgroup counts are copied into c0 on the GPU (NXRT_VK_DISPATCH_C0_GPU)"); } } }
    for (int i = 0; i < g_nwb; i++) g_wb[i].base = vkm_wb_base(g_wb[i].a, g_wb[i].n);   // the ranges before the shader: only the words it changes go back to guest memory
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe); g_last_pipe = VK_NULL_HANDLE;
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &ds, 0, NULL);
    if (cs->pool) { VkDescriptorSet ps = pool_set(); if (ps) vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, layout, VKSH_POOL_SET, 1, &ps, 0, NULL); }
    if (g_pd) {
        PD("dispatch cs=%s %ux%ux%u ind=%#llx local %ux%ux%u", cs->key, g_dispatch_dim[0], g_dispatch_dim[1], g_dispatch_dim[2], (unsigned long long)dp->ind, cs->local[0], cs->local[1], cs->local[2]);
        for (int i = 0; i < cs->nb; i++) { const vks_bind *bb = &cs->b[i];
            if (bb->kind == VKB_SBUF || bb->kind == VKB_CBUF) { const p_bind_buf *u = bb->kind == VKB_CBUF ? &S->ubo[5][bb->reg] : &S->ssbo[5][bb->reg]; PD("  b%u %s slot%d addr=%#llx size=%llu rw%d", bb->binding, bb->kind == VKB_CBUF ? "cbuf" : "sbuf", bb->reg, (unsigned long long)u->addr, (unsigned long long)u->size, bb->rw); }
            else if (bb->kind == VKB_TEX || bb->kind == VKB_IMG || bb->kind == VKB_TBUF) { uint64_t h = bb->kind == VKB_IMG ? S->img[5][bb->reg] : tex_slot_h(5, (unsigned)bb->reg); vkt_reg r; int tid = (int)(h & 0xfffff); int ok = tid > 0 && vkt_reg_copy(tid, &r);
                PD("  b%u %s slot%d tid=%d ser%llu fmt%#x %ux%u tgt%d", bb->binding, bb->kind == VKB_TEX ? "tex" : bb->kind == VKB_IMG ? "img" : "tbuf", bb->reg, tid, ok ? (unsigned long long)r.t.serial : 0ull, ok ? r.t.d.format : 0, ok ? r.t.d.width : 0, ok ? r.t.d.height : 0, ok ? r.t.d.target : 0); }
            else if (bb->kind == VKB_DRV) PD("  b%u drv c%d read %d (s2 %d ssbo %u tex %u n %u)", bb->binding, bb->bank, cs->drv_read[bb->bank], cs->s2cs, cs->s2_ssbo_base, cs->s2_tex_base, cs->s2_ntex);
        }
    }
    vk_checkpoint(cb, 'c', cs->key, g_dispatch_dim[0], g_dispatch_dim[1], g_dispatch_dim[2], dp->ind != 0);
    if (dp->ind) { VkBuffer b; VkDeviceSize o; if (!vkm_use(dp->ind, 12, &b, &o)) { RED_ONCE(70, "indirect dispatch arguments are in no memory pool"); return; } vkCmdDispatchIndirect(cb, b, o); }
    else if (dp->x > 0 && dp->y > 0 && dp->z > 0) vkCmdDispatch(cb, (uint32_t)dp->x, (uint32_t)dp->y, (uint32_t)dp->z);
    if (g_gt_on) gt_mark(cb, 'd', g_dispatch_dim[0], g_dispatch_dim[1], 0, cs->key);
    g_st.dispatches++;
    int chain = !g_nbnc;   // the bounce copies below end the chain
    if (g_nbnc) {   // written bounced storage buffers back into their pools, before the write-back to guest memory below reads them
        barrier_all(cb);
        for (int i = 0; i < g_nbnc; i++) { VkBufferCopy c = {g_bnc[i].boff, g_bnc[i].poff, g_bnc[i].n}; vkCmdCopyBuffer(cb, g_bnc[i].src, g_bnc[i].pool, 1, &c); }
        g_nbnc = 0;
        if (!g_nwb) barrier_all(cb);
    }
    if (g_nwb) { int direct = 1; for (int i = 0; i < g_nwb && direct; i++) direct = vkm_wb_direct(g_wb[i].a, g_wb[i].n);
        if (!direct) { barrier_all(cb); chain = 0; }   // write-back copies read what the dispatch wrote
        wb_flush(); }
    g_disp_chain = chain;
    if (vkv_on()) for (int i = 0; i < cs->nb; i++) { const vks_bind *bb = &cs->b[i]; vkt_reg rg;
        if (bb->kind == VKB_IMG && bb->reg >= 0 && bb->reg < 32 && vkt_reg_copy((int)(S->img[5][bb->reg] & 0xfffff), &rg)) { vkt_image *im = vkt_by_serial(rg.t.serial);
            if (im) { uint32_t lv = rg.has_view && rg.v.set_levels ? rg.v.base_level : 0, ly = rg.has_view && rg.v.set_layers ? rg.v.min_layer : 0; vkv_image(cb, im, lv, ly, mipd(im->w, lv), mipd(im->h, lv), bb->binding, vkf_key(cs->key), 1); } } }
}

// ---------- Buffer operations in GPU order (the null backend's and track B's effects, now inside the replay's ordering) ----------
void vkr_copy(uint64_t src, uint64_t dst, uint64_t n) {
    g_st.copies++;
    VkBuffer sb, db; VkDeviceSize so, dof;
    VkCommandBuffer cb = vks_cb();
    if (!cb || !n || !vkm_use(src, n, &sb, &so) || !vkm_use(dst, n, &db, &dof)) {   // not two pool ranges: on the CPU, as the null backend does it
        if (vkm_addr(src, n, NULL, NULL) && vkm_addr(dst, n, NULL, NULL)) { dm_guest_write_prepare((void *)(uintptr_t)dst, (size_t)n); memmove((void *)nxrt_g2h(dst), (const void *)nxrt_g2h(src), (size_t)n); vkm_host_wrote(); }
        return;
    }
    pass_end(); barrier_all(cb);
    VkBufferCopy c = {so, dof, n};
    vkCmdCopyBuffer(cb, sb, db, 1, &c);
    vkm_gpu_wrote(dst, n);
}
void vkr_fill(uint64_t dst, uint64_t n, uint32_t value) {
    g_st.fills++;
    VkBuffer db; VkDeviceSize dof; VkCommandBuffer cb = vks_cb();
    if (!n) return;
    if (!cb || (dst & 3) || (n & 3) || !vkm_use(dst, n, &db, &dof)) {
        if (!vkm_addr(dst, n, NULL, NULL)) return;
        dm_guest_write_prepare((void *)(uintptr_t)dst, (size_t)n);
        uint8_t *p = (uint8_t *)nxrt_g2h(dst); for (uint64_t i = 0; i < n; i++) p[i] = (uint8_t)(value >> 8 * (i & 3));
        vkm_host_wrote();
        return;
    }
    pass_end(); barrier_all(cb);
    vkCmdFillBuffer(cb, db, dof, n, value);
    vkm_cpu_also(dst, n, NULL, 1, value);
}
void vkr_update(uint64_t d, uint64_t n, const uint8_t *data) {
    g_st.updates++;
    VkBuffer db; VkDeviceSize dof; VkCommandBuffer cb = vks_cb();
    if (!n) return;
    if (!cb || !vkm_use(d, n, &db, &dof)) {
        /* written into guest memory now, at translation: draws recorded before it in this frame that the GPU has not run yet read the new value.
           Counted (logged with the replay lines); the first ones say where (Splatoon Raiders: a lock-on target's pose flipping between frames, 2026-11-25, suspect) */
        { static uint64_t nh; nh++; if (nh <= 12 || !(nh & (nh - 1))) VKLOG("uniform update written to guest memory at translation, not ordered on the GPU: %#llx, %llu bytes (%s; %llu so far)",
              (unsigned long long)d, (unsigned long long)n, !cb ? "no command buffer" : "address in no GPU buffer", (unsigned long long)nh); }
        if (vkm_addr(d, n, NULL, NULL)) { dm_guest_write_prepare((void *)(uintptr_t)d, (size_t)n); memcpy((void *)nxrt_g2h(d), data, (size_t)n); vkm_host_wrote(); }
        return;
    }
    pass_end(); barrier_all(cb);
    if (!(dof & 3) && !(n & 3) && n <= 65536) vkCmdUpdateBuffer(cb, db, dof, n, data);   // inline in the command buffer
    else { VkBuffer sb; VkDeviceSize so; uint8_t *p = vkm_staging(n, 16, &sb, &so); if (p) { memcpy(p, data, (size_t)n); VkBufferCopy c = {so, dof, n}; vkCmdCopyBuffer(cb, sb, db, 1, &c); } }
    vkm_cpu_also(d, n, data, 0, 0);
}

// ---------- Texture copies and clears (nvn_mtl.m copy_b2t, copy_t2b, copy_t2t, clear_tex) ----------
static const tex_t *snap(const tex_t *t) { return t && t->magic == MAGIC('T', 'E', 'X', 0) && t->serial ? t : NULL; }
// A transfer on an image: GENERAL images stay so; a sampled-only image goes to the transfer layout and back to its resting one
static VkImageLayout xfer_in(VkCommandBuffer cb, vkt_image *im, int dst) {
    if (im->rest == VK_IMAGE_LAYOUT_GENERAL) return VK_IMAGE_LAYOUT_GENERAL;
    VkImageLayout l = dst ? VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    vk_image_barrier(cb, im->img, im->aspect, im->rest, l, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_MEMORY_READ_BIT, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
                     dst ? VK_ACCESS_2_TRANSFER_WRITE_BIT : VK_ACCESS_2_TRANSFER_READ_BIT);
    return l;
}
static void xfer_out(VkCommandBuffer cb, vkt_image *im, VkImageLayout l) {
    if (l == im->rest) return;
    vk_image_barrier(cb, im->img, im->aspect, l, im->rest, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
}
static VkImageAspectFlags copy_aspect(vkt_image *im) { return im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : im->aspect; }
// The buffer side of a copy: SetCopyRowStride / SetCopyImageStride, else tightly packed (nvn_mtl.m copy_b2t)
static int copy_layout(const vkt_image *im, const NVNcopyRegion *r, size_t *row, size_t *img, uint32_t *row_texels, uint32_t *img_rows) {
    const vkf_info *fi = im->fi;
    size_t rows = (size_t)(r->height + fi->bh - 1) / fi->bh;
    *row = S->copy_stride ? (size_t)S->copy_stride : (size_t)((r->width + fi->bw - 1) / fi->bw) * fi->bpb;
    *img = S->copy_img_stride ? (size_t)S->copy_img_stride : *row * rows;
    if (*row % fi->bpb || (*row && *img % *row)) return 0;
    *row_texels = (uint32_t)(*row / fi->bpb * fi->bw); *img_rows = (uint32_t)(*row ? *img / *row * fi->bh : 0);
    return 1;
}
// NXRT_VK_COPYLOG=WxH (diagnostic): every copy into a texture of that size, with its level and region, in the log (Splatoon's 1370x1675 decal atlas: levels 2+ empty)
static int copylog_match(const tex_t *t) { static int on = -1; static unsigned w, h; if (on < 0) { const char *e = getenv("NXRT_VK_COPYLOG"); on = e && sscanf(e, "%ux%u", &w, &h) == 2; }
    return on && t && t->d.width == w && t->d.height == h; }
static void watch_mem_tex(const tex_t *t, const char *use);
static void rt_readback_note(const tex_t *t, const view_t *v, int has_v);
static void copy_b2t(const p_copy_b2t *c) {
    const tex_t *t = snap(c->tex); if (!t) return;
    watch_mem_tex(t, "copy dst (from buffer)");
    PD("copy buffer %#llx -> ser%llu fmt%#x region %d,%d,%d %dx%dx%d", (unsigned long long)c->src, (unsigned long long)t->serial, t->d.format, c->r.xoffset, c->r.yoffset, c->r.zoffset, c->r.width, c->r.height, c->r.depth);
    vkt_image *im = vkt_resolve(t); if (!im) return;
    g_st.tex_copies++;
    if (im->fi->conv != VKF_COPY) { RED_ONCE(80, "buffer→texture copy into a format the device stores converted (%s): not copied", im->fi->name); return; }
    unsigned level = c->has_view && c->view.set_levels ? c->view.base_level : 0, layer0 = c->has_view && c->view.set_layers ? c->view.min_layer : 0;
    if (copylog_match(t)) VKLOG("copylog: buffer %#llx -> ser%llu level %u layer %u region %d,%d,%d %dx%dx%d stride %u/%u (image levels %u)", (unsigned long long)c->src, (unsigned long long)t->serial, level, layer0,
        c->r.xoffset, c->r.yoffset, c->r.zoffset, c->r.width, c->r.height, c->r.depth, (unsigned)S->copy_stride, (unsigned)S->copy_img_stride, im->levels);
    if (level >= im->levels) return;
    size_t row, img; uint32_t rt, ir;
    if (!copy_layout(im, &c->r, &row, &img, &rt, &ir)) { RED_ONCE(81, "buffer→texture copy with strides Vulkan cannot express"); return; }
    int is3d = t->d.target == NVN_TEXTURE_TARGET_3D, nz = c->r.depth > 0 ? c->r.depth : 1;
    VkBuffer b; VkDeviceSize o;
    if (!vkm_use(c->src, img * nz, &b, &o)) { RED_ONCE(82, "buffer→texture copy source is in no memory pool"); return; }
    // a storage-backed texture gets the bytes in its storage too (hle_nvn.c nvn_tex_mirror_b2t), or the next upload from there would drop them
    if (im->cls == VKT_STORAGE && !is3d && nvn_tex_mirror_b2t(t, level, layer0, &c->r, (const uint8_t *)nxrt_g2h(c->src), row, img)) RED_ONCE(83, "a buffer→texture copy into a storage-backed texture could not be written into its storage");
    pass_end();
    VkCommandBuffer cb = vks_cb(); barrier_all(cb);
    VkImageLayout l = xfer_in(cb, im, 1);
    VkBufferImageCopy rg[64]; int n = 0;
    for (int z = 0; z < (is3d ? 1 : nz) && n < 64; z++)
        rg[n++] = (VkBufferImageCopy){o + (VkDeviceSize)z * img, rt, ir, {copy_aspect(im), level, is3d ? 0 : layer0 + c->r.zoffset + z, 1},
                                      {c->r.xoffset, c->r.yoffset, is3d ? c->r.zoffset : 0}, {(uint32_t)c->r.width, (uint32_t)c->r.height, is3d ? (uint32_t)nz : 1}};
    vkCmdCopyBufferToImage(cb, b, im->img, l, (uint32_t)n, rg);
    xfer_out(cb, im, l);
    im->content = 1;
}
static void copy_t2b(const p_copy_b2t *c) {
    const tex_t *t = snap(c->tex); if (!t) return;
    watch_mem_tex(t, "copy src (to buffer)");
    vkt_image *im = vkt_resolve(t); if (!im) return;
    g_st.tex_copies++;
    if (im->fi->conv != VKF_COPY) { RED_ONCE(84, "texture→buffer copy from a format the device stores converted (%s): not copied", im->fi->name); return; }
    unsigned level = c->has_view && c->view.set_levels ? c->view.base_level : 0, layer0 = c->has_view && c->view.set_layers ? c->view.min_layer : 0;
    if (level >= im->levels) return;
    size_t row, img; uint32_t rt, ir;
    if (!copy_layout(im, &c->r, &row, &img, &rt, &ir)) { RED_ONCE(85, "texture→buffer copy with strides Vulkan cannot express"); return; }
    int is3d = t->d.target == NVN_TEXTURE_TARGET_3D, nz = c->r.depth > 0 ? c->r.depth : 1;
    VkBuffer b; VkDeviceSize o;
    if (!vkm_use(c->src, img * nz, &b, &o)) { RED_ONCE(86, "texture→buffer copy destination is in no memory pool"); return; }
    pass_end();
    VkCommandBuffer cb = vks_cb(); barrier_all(cb);
    VkImageLayout l = xfer_in(cb, im, 0);
    VkBufferImageCopy rg[64]; int n = 0;
    for (int z = 0; z < (is3d ? 1 : nz) && n < 64; z++)
        rg[n++] = (VkBufferImageCopy){o + (VkDeviceSize)z * img, rt, ir, {copy_aspect(im), level, is3d ? 0 : layer0 + c->r.zoffset + z, 1},
                                      {c->r.xoffset, c->r.yoffset, is3d ? c->r.zoffset : 0}, {(uint32_t)c->r.width, (uint32_t)c->r.height, is3d ? (uint32_t)nz : 1}};
    vkCmdCopyImageToBuffer(cb, im->img, l, b, (uint32_t)n, rg);
    xfer_out(cb, im, l);
    vkm_gpu_wrote(c->src, img * nz);   // NVN pools are coherent with the CPU: the bytes reach guest memory when the submission completes
}
// M6 phase B: a GPU copy into a texture whose content comes from its storage (VKT_STORAGE), from a source whose content is the GPU's: the destination region is read back
// after the copy into the submission's arena and written into the storage when the submission completes (nvn_mtl.m mirror_readback / mirror_rb_land), so the next upload
// from there keeps the copy. The texture record is copied (the game may finalize it once it has waited)
typedef struct { tex_t t; unsigned level, layer0; NVNcopyRegion r; size_t row, img; const uint8_t *buf; } mirror_rb;
static void mirror_land(void *p) {
    mirror_rb *m = p;
    if (nvn_tex_mirror_b2t(&m->t, m->level, m->layer0, &m->r, m->buf, m->row, m->img)) RED_ONCE(96, "a GPU copy read back into the storage of texture ser=%llu could not be written there", (unsigned long long)m->t.serial);
    else { static int n; if (!n++) VKLOG("a GPU copy into a storage-backed texture (ser=%llu %dx%d): read back into its storage", (unsigned long long)m->t.serial, m->r.width, m->r.height); }
    free(m);
}
static void mirror_readback(VkCommandBuffer cb, vkt_image *im, const tex_t *t, unsigned level, unsigned layer0, const NVNcopyRegion *r) {
    const vkf_info *fi = im->fi; int nz = r->depth > 0 ? r->depth : 1;
    if (fi->conv != VKF_COPY || im->samples > 1 || (im->aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) || t->d.target == NVN_TEXTURE_TARGET_3D || r->width <= 0 || r->height <= 0) {
        RED_ONCE(95, "a GPU copy into a storage-backed texture (format %s) cannot be read back into its storage: the next upload from there drops it", fi->name); return; }
    size_t row = (size_t)((r->width + fi->bw - 1) / fi->bw) * fi->bpb, img = row * (size_t)((r->height + fi->bh - 1) / fi->bh);
    VkBuffer b; VkDeviceSize o; uint8_t *p = rbarena(img * nz, 16, &b, &o);
    if (!p) return;
    barrier_all(cb);   // the copy's writes first
    VkImageLayout l = xfer_in(cb, im, 0);
    VkBufferImageCopy rg[64]; int n = 0;
    for (int z = 0; z < nz && n < 64; z++)
        rg[n++] = (VkBufferImageCopy){o + (VkDeviceSize)z * img, 0, 0, {copy_aspect(im), level, layer0 + r->zoffset + z, 1}, {r->xoffset, r->yoffset, 0}, {(uint32_t)r->width, (uint32_t)r->height, 1}};
    vkCmdCopyImageToBuffer(cb, im->img, l, b, (uint32_t)n, rg);
    xfer_out(cb, im, l);
    vk_mem_barrier(cb, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
    mirror_rb *m = malloc(sizeof *m); *m = (mirror_rb){*t, level, layer0, *r, row, img, p};
    vks_post_fn(mirror_land, m);   // before the arena chunk is returned (subres_done is posted at the end of the submission)
    g_st.tex_copies++;
}
static void copy_t2t(const p_copy_t2t *c) {
    const tex_t *st = snap(c->src), *dt = snap(c->dst); if (!st || !dt) return;
    watch_mem_tex(st, "copy src (texture)"); watch_mem_tex(dt, "copy dst (texture)");
    PD("copy ser%llu %dx%d -> ser%llu %dx%d flags %#x", (unsigned long long)st->serial, c->sr.width, c->sr.height, (unsigned long long)dt->serial, c->dr.width, c->dr.height, c->flags);
    vkt_image *s = vkt_resolve(st), *d = vkt_resolve(dt); if (!s || !d) return;
    // e11 (2026-12-16): a copy between a BC1 image (NXRT_VK_BC1_OPAQUE: opaque ASTC kept as BC1) and one that is not had no case below (the
    // formats differ, the blocks are not the same size) and was dropped: MKW copies one 8192x8192 ASTC texture into another (a sparse one, never
    // BC1) for its trackside ad boards, which then showed whatever their memory held, block noise or black. The BC1 side is made BC3 first.
    // NXRT_VK_BC1_COPY_FIX=0: dropped as before
    if (s->bc1 != d->bc1 && s != d) { static int on = -1; if (on < 0) on = vkc_int("bc1_copy_fix", 1);
        static _Atomic int nlog; int l = atomic_fetch_add(&nlog, 1) < 20;
        if (l) VKLOG("texture copy between a BC1 image and one that is not: ser%llu %ux%u (bc1 %d) -> ser%llu %ux%u (bc1 %d), format %#x -> %#x%s", (unsigned long long)st->serial, s->w, s->h, s->bc1,
                     (unsigned long long)dt->serial, d->w, d->h, d->bc1, st->d.format, dt->d.format, on ? ": the BC1 side made BC3" : ": dropped (NXRT_VK_BC1_COPY_FIX=0)");
        if (on) { if (s->bc1) s = vkt_bc1_demote(st, s); if (d && d->bc1) d = vkt_bc1_demote(dt, d); if (!s || !d) return;
            if (s->bc1 != d->bc1) RED_ONCE(95, "a BC1 image could not be made BC3 for a texture copy (its levels still on the workers): the copy is dropped"); } }
    g_st.tex_copies++;
    unsigned sl = c->has_sv && c->sv.set_levels ? c->sv.base_level : 0, dl = c->has_dv && c->dv.set_levels ? c->dv.base_level : 0;
    unsigned sz0 = c->has_sv && c->sv.set_layers ? c->sv.min_layer : 0, dz0 = c->has_dv && c->dv.set_layers ? c->dv.min_layer : 0;
    if (copylog_match(dt)) VKLOG("copylog: ser%llu %ux%u level %u -> ser%llu level %u src %d,%d %dx%d dst %d,%d %dx%d flags %#x", (unsigned long long)st->serial, st->d.width, st->d.height, sl,
        (unsigned long long)dt->serial, dl, c->sr.xoffset, c->sr.yoffset, c->sr.width, c->sr.height, c->dr.xoffset, c->dr.yoffset, c->dr.width, c->dr.height, c->flags);
    if (sl >= s->levels || dl >= d->levels) return;
    int s3 = st->d.target == NVN_TEXTURE_TARGET_3D, d3 = dt->d.target == NVN_TEXTURE_TARGET_3D, nz = c->sr.depth > 0 ? c->sr.depth : 1;
    static int no_mir = -1; if (no_mir < 0) no_mir = getenv("NXRT_VK_NO_SPMIRROR") != NULL;
    if (d->sp && s->cls == VKT_STORAGE && !no_mir) {   // into a sparse texture from one whose bytes are in memory: the bytes go behind its tiles, and the tiles come from there
        int nvn_tex_mirror_sparse(const tex_t *s, unsigned sl, unsigned ss, const NVNcopyRegion *sr, const tex_t *d, unsigned dl, unsigned ds, const NVNcopyRegion *dr);
        void vkt_sparse_touch(vkt_image *im, unsigned level, unsigned layer, unsigned n);
        static int touch = -1; if (touch < 0) touch = getenv("NXRT_VK_SPTOUCH") != NULL;
        if (!nvn_tex_mirror_sparse(st, sl, sz0, &c->sr, dt, dl, dz0, &c->dr)) { if (touch) { vkt_sparse_touch(d, dl, dz0 + (unsigned)c->dr.zoffset, (unsigned)nz); return; } } else
        RED_ONCE(94, "a texture copy into a sparse texture could not be written through its page table: the GPU copy alone stands");
    }
    int mirror = (c->flags & (NVN_COPY_FLAGS_MIRROR_X_BIT | NVN_COPY_FLAGS_MIRROR_Y_BIT)) != 0, linear = (c->flags & NVN_COPY_FLAGS_LINEAR_FILTER_BIT) != 0;
    int same = c->sr.width == c->dr.width && c->sr.height == c->dr.height && !mirror && s->fi->vk == d->fi->vk, rb = 0;
    // the copy's bytes in the destination's storage when it is storage-backed (hle_nvn.c nvn_tex_mirror_t2t, from the source's storage when that holds its content)
    if (d->cls == VKT_STORAGE && !d3 && same && s->cls == VKT_STORAGE && !s3 && nvn_tex_mirror_t2t(st, sl, sz0, &c->sr, dt, dl, dz0, &c->dr))
        RED_ONCE(90, "a texture copy into a storage-backed texture could not be written into its storage");
    else if (d->cls == VKT_STORAGE) rb = 1;   // the source's content is the GPU's: read back after the copy (nvn_mtl.m mirror_readback)
    pass_end();
    VkCommandBuffer cb = vks_cb(); barrier_all(cb);
    VkImageLayout ls = xfer_in(cb, s, 0), ld = s == d ? ls : xfer_in(cb, d, 1);
    if (s == d && ls != VK_IMAGE_LAYOUT_GENERAL) { RED_ONCE(92, "a texture copied into itself outside the GENERAL layout: not copied"); xfer_out(cb, s, ls); return; }
    VkImageAspectFlags sa = copy_aspect(s), da = copy_aspect(d);
    if ((c->flags & DM_COPY_RESOLVE) && s->samples > 1 && d->samples == 1 && s->fi->vk == d->fi->vk && !(s->aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT))) {
        VkImageResolve r = {{sa, sl, sz0, 1}, {0, 0, 0}, {da, dl, dz0, 1}, {0, 0, 0}, {mipd(s->w, sl), mipd(s->h, sl), 1}};
        vkCmdResolveImage(cb, s->img, ls, d->img, ld, 1, &r);
    } else if (same && s->samples == d->samples) {
        VkImageCopy r[64]; int n = 0;
        if (s3 || d3) r[n++] = (VkImageCopy){{sa, sl, s3 ? 0 : sz0 + c->sr.zoffset, s3 ? 1 : (uint32_t)nz}, {c->sr.xoffset, c->sr.yoffset, s3 ? c->sr.zoffset : 0},
                                             {da, dl, d3 ? 0 : dz0 + c->dr.zoffset, d3 ? 1 : (uint32_t)nz}, {c->dr.xoffset, c->dr.yoffset, d3 ? c->dr.zoffset : 0}, {(uint32_t)c->sr.width, (uint32_t)c->sr.height, s3 && d3 ? (uint32_t)nz : 1}};
        else r[n++] = (VkImageCopy){{sa, sl, sz0 + c->sr.zoffset, (uint32_t)nz}, {c->sr.xoffset, c->sr.yoffset, 0}, {da, dl, dz0 + c->dr.zoffset, (uint32_t)nz}, {c->dr.xoffset, c->dr.yoffset, 0},
                                    {(uint32_t)c->sr.width, (uint32_t)c->sr.height, 1}};
        vkCmdCopyImage(cb, s->img, ls, d->img, ld, (uint32_t)n, r);
    } else if (!(s->fi->flags & VKF_COMPRESSED) && !(d->fi->flags & VKF_COMPRESSED) && s->samples == 1 && d->samples == 1 && !s3 && !d3 && (sa == da)) {
        // scaling, mirroring or a format change: a blit (nvn_mtl.m draws these: copy_t2t_draw)
        int x0 = c->dr.xoffset, y0 = c->dr.yoffset, x1 = c->dr.xoffset + c->dr.width, y1 = c->dr.yoffset + c->dr.height;
        if (c->flags & NVN_COPY_FLAGS_MIRROR_X_BIT) { int t = x0; x0 = x1; x1 = t; }
        if (c->flags & NVN_COPY_FLAGS_MIRROR_Y_BIT) { int t = y0; y0 = y1; y1 = t; }
        int depth = (sa & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) != 0;
        int filt = linear && !depth && (fmt_features(s->fi->vk, 0) & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT);
        VkImageBlit r[64]; int n = 0;
        for (int z = 0; z < nz && n < 64; z++)
            r[n++] = (VkImageBlit){{sa, sl, sz0 + c->sr.zoffset + z, 1}, {{c->sr.xoffset, c->sr.yoffset, 0}, {c->sr.xoffset + c->sr.width, c->sr.yoffset + c->sr.height, 1}},
                                   {da, dl, dz0 + c->dr.zoffset + z, 1}, {{x0, y0, 0}, {x1, y1, 1}}};
        if (depth && s->fi->vk != d->fi->vk) RED_ONCE(93, "a depth copy between different formats: not copied");
        else vkCmdBlitImage(cb, s->img, ls, d->img, ld, (uint32_t)n, r, filt ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
    } else RED_ONCE(94, "texture→texture copy case not replayed: %dx%d→%dx%d flags %#x %s→%s samples %u→%u 3D %d→%d", c->sr.width, c->sr.height, c->dr.width, c->dr.height, c->flags,
                    s->fi->name, d->fi->name, (unsigned)s->samples, (unsigned)d->samples, s3, d3);
    if (s != d) xfer_out(cb, d, ld);
    xfer_out(cb, s, ls);
    d->content = 1;
    if (rb) mirror_readback(cb, d, dt, dl, dz0, &c->dr);
    // into a linear texture the CPU can read whose content is the GPU's: read back after the submission as a linear render target is (the console's pool is shared
    // memory). Splatoon copies its 64x64 RGBA16F field render targets into a second linear pair that the CPU samples for the lock-on chain (F_B231750 from F_931DA00);
    // without it the CPU read stale bytes (an index ramp as half floats) and the chain flipped between lying flat and standing every update.
    // NXRT_VK_COPY_READBACK=0 turns it off
    else if (vkc_int("copy_readback", 1)) rt_readback_note(dt, &c->dv, c->has_dv);
}
// ---------- NVN2's DLSS (hle_nvn.c OP_DLSS): FSR 2 (vk_fsr.cpp), else the scaled copy it used to be ----------
// FSR 2 writes an RGBA16F image of this layer's (the game's output texture need not allow storage writes), blitted into the output's rectangle.
// The inputs go to SHADER_READ_ONLY_OPTIMAL for it (what FSR 2's descriptors say for COMPUTE_READ) and back to their resting layout after.
// Anything it cannot take (a missing input, an input rectangle not at 0,0, multisampling, a context it cannot make) falls back to the scaled
// copy, with a red line once. NXRT_VK_DLSS_FSR=0: always the copy. NXRT_VK_DLSS_JITTER_X / _Y = -1: flip a jitter sign (they are
// passed as the game gives them, as nxnative passes them to MetalFX). NXRT_VK_DLSS_NEAR / _FAR / _FOV: the camera FSR 2 asks for.
VkPhysicalDevice g_vk_pd(void) { return g_vk.pd; }
VkDevice g_vk_dev(void) { return g_vk.dev; }
int vkfsr_half_ok(void) { return g_vk.f10.shaderInt16 != 0; }   // FSR 2's FP16 shader builds use 16-bit integers (tools/build_fsr2.py)
static struct { VkImage img; VkImageView view; vk_alloc mem; uint32_t w, h; int fresh; } g_fsr_out;
typedef struct { VkImage img; VkImageView view; vk_alloc mem; } fsr_old_t;
static void fsr_out_free(void *p) { fsr_old_t *o = (fsr_old_t *)p; vkDestroyImageView(g_vk.dev, o->view, NULL); vkDestroyImage(g_vk.dev, o->img, NULL); vk_free_mem(&o->mem); free(o); }
static int fsr_out_image(uint32_t w, uint32_t h) {
    if (g_fsr_out.img && g_fsr_out.w == w && g_fsr_out.h == h) return 1;
    VkImageCreateInfo ic = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_R16G16B16A16_SFLOAT, {w, h, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT,
                            VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED};
    VkImage img; vk_alloc mem; VkImageView view; VkMemoryRequirements mr;
    if (vkCreateImage(g_vk.dev, &ic, NULL, &img) != VK_SUCCESS) return 0;
    vkGetImageMemoryRequirements(g_vk.dev, img, &mr);
    if (vk_alloc_mem(&mr, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, &mem)) { vkDestroyImage(g_vk.dev, img, NULL); return 0; }
    vkBindImageMemory(g_vk.dev, img, mem.mem, mem.off);
    VkImageViewCreateInfo vc = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, img, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R16G16B16A16_SFLOAT, {0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (vkCreateImageView(g_vk.dev, &vc, NULL, &view) != VK_SUCCESS) { vkDestroyImage(g_vk.dev, img, NULL); vk_free_mem(&mem); return 0; }
    if (g_fsr_out.img) {   // the old one may be in the submission being recorded: freed once that is done
        fsr_old_t *o = (fsr_old_t *)malloc(sizeof *o);
        if (o) { o->img = g_fsr_out.img; o->view = g_fsr_out.view; o->mem = g_fsr_out.mem; vks_post_fn(fsr_out_free, o); }
    }
    g_fsr_out.img = img; g_fsr_out.view = view; g_fsr_out.mem = mem; g_fsr_out.w = w; g_fsr_out.h = h; g_fsr_out.fresh = 1;
    return 1;
}
static float env_f(const char *name, float def) { const char *v = getenv(name); return v && *v ? (float)atof(v) : def; }
static void dlss_copy(const p_dlss *o) {   // what hle_nvn.c recorded before FSR 2: the input rectangle scaled into the output's, linear
    p_copy_t2t c; memset(&c, 0, sizeof c);
    c.src = o->tex[PDLSS_COLOR]; c.dst = o->tex[PDLSS_OUTPUT];
    c.sr = (NVNcopyRegion){o->base[PDLSS_COLOR][0], o->base[PDLSS_COLOR][1], 0, o->iw, o->ih, 1};
    c.dr = (NVNcopyRegion){o->base[PDLSS_OUTPUT][0], o->base[PDLSS_OUTPUT][1], 0, o->ow, o->oh, 1};
    c.flags = NVN_COPY_FLAGS_LINEAR_FILTER_BIT;
    copy_t2t(&c);
}
static int fsr_tex(vkt_image *im, vkfsr_tex *t, VkImageAspectFlags aspect) {
    if (!im) { memset(t, 0, sizeof *t); return 1; }
    t->view = vkt_view_raw_(im, im->real_fmt, VK_IMAGE_VIEW_TYPE_2D, 0, 1, 0, 1, aspect, NULL);
    t->img = im->img; t->fmt = im->real_fmt; t->w = im->w; t->h = im->h;
    return t->view != VK_NULL_HANDLE;
}
static void dlss_replay(const p_dlss *o) {
    const tex_t *t[PDLSS_N]; vkt_image *im[PDLSS_N];
    for (int k = 0; k < PDLSS_N; k++) { t[k] = snap(o->tex[k]); im[k] = t[k] ? vkt_resolve(t[k]) : NULL; }
    static uint64_t n; n++;
    if (n <= 3) VKLOG("DLSS %llu: input %dx%d -> %dx%d, flags %#x, jitter %.3f,%.3f, mv scale %.3f,%.3f, pre-exposure %.3f, reset %u; colour %s depth %s motion %s bias %s exposure %s output %s",
        (unsigned long long)n, o->iw, o->ih, o->ow, o->oh, o->flags, o->jitter[0], o->jitter[1], o->mv[0], o->mv[1], o->pre_exposure, o->reset,
        im[0] ? im[0]->fi->name : "-", im[1] ? im[1]->fi->name : "-", im[2] ? im[2]->fi->name : "-", im[4] ? im[4]->fi->name : "-", im[5] ? im[5]->fi->name : "-", im[3] ? im[3]->fi->name : "-");
    if (!im[PDLSS_COLOR] || !im[PDLSS_OUTPUT] || o->iw <= 0 || o->ih <= 0 || o->ow <= 0 || o->oh <= 0) { RED_ONCE(126, "DLSS without its colour or output, or with no size: nothing written"); return; }
    const char *why = NULL;
    if (!vkc_int("dlss_fsr", 1)) why = "NXRT_VK_DLSS_FSR=0";
    else if (!im[PDLSS_DEPTH] || !im[PDLSS_MOTION]) why = "no depth or motion vectors";
    else {
        for (int k = 0; k < PDLSS_N && !why; k++) if (k != PDLSS_OUTPUT && im[k] && (o->base[k][0] || o->base[k][1])) why = "an input rectangle not at 0,0 (FSR 2 reads its inputs from the corner)";
        for (int k = 0; k < PDLSS_N && !why; k++) if (im[k] && im[k]->samples != 1) why = "a multisampled texture";
        if (!why && (!(im[PDLSS_DEPTH]->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) || (im[PDLSS_COLOR]->aspect & ~(VkImageAspectFlags)VK_IMAGE_ASPECT_COLOR_BIT))) why = "unexpected texture kinds (depth not a depth texture, or colour not colour)";
        if (!why && ((uint32_t)o->iw > im[PDLSS_COLOR]->w || (uint32_t)o->ih > im[PDLSS_COLOR]->h || (uint32_t)(o->base[PDLSS_OUTPUT][0] + o->ow) > im[PDLSS_OUTPUT]->w || (uint32_t)(o->base[PDLSS_OUTPUT][1] + o->oh) > im[PDLSS_OUTPUT]->h)) why = "sizes outside the textures";
        if (!why && !fsr_out_image((uint32_t)o->ow, (uint32_t)o->oh)) why = "its output image could not be made";
    }
    vkfsr_in in; memset(&in, 0, sizeof in);
    if (!why && (!fsr_tex(im[PDLSS_COLOR], &in.color, VK_IMAGE_ASPECT_COLOR_BIT) || !fsr_tex(im[PDLSS_DEPTH], &in.depth, VK_IMAGE_ASPECT_DEPTH_BIT) ||
                 !fsr_tex(im[PDLSS_MOTION], &in.motion, VK_IMAGE_ASPECT_COLOR_BIT) || !fsr_tex(im[PDLSS_BIAS], &in.reactive, VK_IMAGE_ASPECT_COLOR_BIT) ||
                 !fsr_tex(im[PDLSS_EXPOSURE], &in.exposure, VK_IMAGE_ASPECT_COLOR_BIT))) why = "a view of an input could not be made";
    if (why) { RED_ONCE(127, "DLSS: FSR 2 not used (%s): the input is scaled into the output", why); dlss_copy(o); return; }
    in.out = (vkfsr_tex){g_fsr_out.img, g_fsr_out.view, VK_FORMAT_R16G16B16A16_SFLOAT, g_fsr_out.w, g_fsr_out.h};
    in.iw = (uint32_t)o->iw; in.ih = (uint32_t)o->ih; in.ow = (uint32_t)o->ow; in.oh = (uint32_t)o->oh; in.flags = o->flags; in.reset = o->reset != 0;
    in.jitter[0] = o->jitter[0]; in.jitter[1] = o->jitter[1];
    in.jitter_sign[0] = vkc_int("dlss_jitter_x", 1) < 0 ? -1.0f : 1.0f; in.jitter_sign[1] = vkc_int("dlss_jitter_y", 1) < 0 ? -1.0f : 1.0f;
    in.mv_scale[0] = o->mv[0]; in.mv_scale[1] = o->mv[1]; in.pre_exposure = o->pre_exposure;
    in.cam_near = env_f("NXRT_VK_DLSS_NEAR", 0.1f); in.cam_far = env_f("NXRT_VK_DLSS_FAR", 10000.0f); in.cam_fov = env_f("NXRT_VK_DLSS_FOV", 1.0f);
    pass_end();
    VkCommandBuffer cb = vks_cb(); barrier_all(cb);
    vkt_image *ins[] = {im[PDLSS_COLOR], im[PDLSS_DEPTH], im[PDLSS_MOTION], im[PDLSS_BIAS], im[PDLSS_EXPOSURE]};
    for (int k = 0; k < 5; k++) { vkt_image *x = ins[k]; if (!x) continue; int dup = 0; for (int j = 0; j < k; j++) if (ins[j] == x) dup = 1; if (dup) continue;
        vk_image_barrier(cb, x->img, x->aspect, x->rest, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT,
                         VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT); }
    vk_image_barrier(cb, g_fsr_out.img, VK_IMAGE_ASPECT_COLOR_BIT, g_fsr_out.fresh ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                     VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
    g_fsr_out.fresh = 0;
    int ok = vkfsr_eval(cb, &in, &why);
    g_last_pipe = VK_NULL_HANDLE;   // FSR 2 bound its own compute pipelines and descriptor sets
    for (int k = 0; k < 5; k++) { vkt_image *x = ins[k]; if (!x) continue; int dup = 0; for (int j = 0; j < k; j++) if (ins[j] == x) dup = 1; if (dup) continue;
        vk_image_barrier(cb, x->img, x->aspect, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, x->rest, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                         VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT); }
    if (!ok) { RED_ONCE(128, "DLSS: FSR 2 could not run (%s): the input is scaled into the output", why ? why : "?"); dlss_copy(o); return; }
    vk_image_barrier(cb, g_fsr_out.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                     VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    vkt_image *d = im[PDLSS_OUTPUT];
    VkImageLayout ld = xfer_in(cb, d, 1);
    int x0 = o->base[PDLSS_OUTPUT][0], y0 = o->base[PDLSS_OUTPUT][1];
    VkImageBlit bl = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {o->ow, o->oh, 1}}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{x0, y0, 0}, {x0 + o->ow, y0 + o->oh, 1}}};
    vkCmdBlitImage(cb, g_fsr_out.img, VK_IMAGE_LAYOUT_GENERAL, d->img, ld, 1, &bl, VK_FILTER_NEAREST);
    xfer_out(cb, d, ld);
    d->content = 1; td_note(d);
    static int said; if (!said++) VKLOG("DLSS: FSR 2 stands in (%ux%u -> %ux%u, flags %#x)", in.iw, in.ih, in.ow, in.oh, in.flags);
}
static void clear_tex(const p_clear_tex *c) {
    const tex_t *t = snap(c->tex); if (!t) return;
    vkt_image *im = vkt_resolve(t); if (!im) return;
    if (im->fi->flags & VKF_COMPRESSED) { RED_ONCE(100, "a clear of a compressed texture: not cleared"); return; }
    unsigned lv = c->has_view && c->view.set_levels ? c->view.base_level : 0, l0 = c->has_view && c->view.set_layers ? c->view.min_layer : 0;
    if (lv >= im->levels) return;
    uint32_t w = mipd(im->w, lv), h = mipd(im->h, lv);
    int is3d = im->vtype == VK_IMAGE_VIEW_TYPE_3D, nz = c->r.depth > 0 ? c->r.depth : 1;
    VkFormat vf = vkf_view_format(t->d.format, c->has_view && c->view.set_format ? c->view.format : t->d.format);
    int depth = (im->aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) != 0;
    unsigned ch = depth ? 0xf : fmt_channels(vf);
    if ((c->mask & ch) != ch && !depth) RED_ONCE(101, "texture clear with channel mask %#x: cleared whole (a partial mask needs a clear draw)", c->mask);
    int whole = !c->r.xoffset && !c->r.yoffset && (uint32_t)c->r.width >= w && (uint32_t)c->r.height >= h;
    g_st.clears++;
    if (!whole && (im->usage & (depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) && !is3d) {   // a region: a pass with that render area
        VkImageView v = vkt_view_raw_(im, depth ? im->fi->vk : vf, VK_IMAGE_VIEW_TYPE_2D_ARRAY, lv, 1, l0 + c->r.zoffset, (uint32_t)nz, depth ? im->aspect : VK_IMAGE_ASPECT_COLOR_BIT, NULL);
        VkRect2D r = {{c->r.xoffset, c->r.yoffset}, {(uint32_t)c->r.width, (uint32_t)c->r.height}};
        VkClearValue val; if (depth) { val.depthStencil.depth = c->c.f[0]; val.depthStencil.stencil = c->c.u[1]; } else val = clear_color_value(vf, c->c.f, c->c.u, c->is_uint);
        if (v) clear_pass(v, depth ? im->fi->vk : vf, depth, 1, 1, r, (uint32_t)nz, val);
        im->content = 1;
        return;
    }
    if (!whole) RED_ONCE(102, "a region clear of a texture that cannot be an attachment: the whole level is cleared");
    pass_end();
    VkCommandBuffer cb = vks_cb(); barrier_all(cb);
    VkImageLayout l = xfer_in(cb, im, 1);
    VkImageSubresourceRange rr = {im->aspect, lv, 1, is3d ? 0 : l0 + c->r.zoffset, is3d ? 1 : (uint32_t)nz};
    if (depth) { VkClearDepthStencilValue v = {c->c.f[0], c->c.u[1]}; vkCmdClearDepthStencilImage(cb, im->img, l, &v, 1, &rr); }
    else { VkClearValue v = clear_color_value(im->fi->vk, c->c.f, c->c.u, c->is_uint); vkCmdClearColorImage(cb, im->img, l, &v.color, 1, &rr); }
    xfer_out(cb, im, l);
    im->content = 1;
}

// ---------- Counters ----------
// ---------- Conditional rendering (nvn_mtl.m, profile render_cond) ----------
// SetRenderEnableConditional compares the 64-bit counters at rec and rec + 16. agl wraps its clears in this: the CPU sets rec to 1 when a target needs a clear, each clear is
// followed by ReportCounter(TIMESTAMP_TOP, rec), and a timestamp puts 0 in the counter field, so a target already cleared is not cleared again. A report replayed earlier in this
// submission is not in memory yet (it lands when the GPU completes), so it counts here with its known counter 0; a samples-passed result is known only then, and a condition on it
// keeps drawing. Without this the second clear ran and wiped the lit scene between the forward pass and the sky: the title's ground, buildings and kart came out black
static uint64_t *g_rc_pend; static uint32_t g_rc_npend, g_rc_pcap;   // timestamp reports replayed in this submission
static uint64_t *g_rc_occ; static uint32_t g_rc_ocap, g_rc_on;       // addresses ever written by another report (open addressing, a power of two)
static int rc_occ_has(uint64_t a) { if (!g_rc_ocap) return 0; for (uint32_t i = (uint32_t)(a >> 4) & (g_rc_ocap - 1);; i = (i + 1) & (g_rc_ocap - 1)) { if (g_rc_occ[i] == a) return 1; if (!g_rc_occ[i]) return 0; } }
static void rc_occ_add(uint64_t a) {
    if (rc_occ_has(a)) return;
    if ((g_rc_on + 1) * 2 > g_rc_ocap) {
        uint32_t oc = g_rc_ocap, nc = oc ? oc * 2 : 4096; uint64_t *old = g_rc_occ, *t = calloc(nc, 8);
        for (uint32_t k = 0; k < oc; k++) if (old[k]) { uint32_t i = (uint32_t)(old[k] >> 4) & (nc - 1); while (t[i]) i = (i + 1) & (nc - 1); t[i] = old[k]; }
        g_rc_occ = t; g_rc_ocap = nc; free(old);
    }
    uint32_t i = (uint32_t)(a >> 4) & (g_rc_ocap - 1); while (g_rc_occ[i]) i = (i + 1) & (g_rc_ocap - 1);
    g_rc_occ[i] = a; g_rc_on++;
}
// Timestamp reports of earlier submissions that have not completed either: their counter field lands as 0 at completion too, so until then it is known as 0.
// Read from memory meanwhile, a condition over a report of the previous submission saw the value before it (1 instead of 0: NXRT_VK_CMP_READS, 1,550 of
// 140,000 conditions in Ocarina of Time's first scene), and the depth copy agl clears under it was cleared: the sky over the finished scene, the white veil.
// Counted per address; the completion thread queues each landing and this thread takes them off (rc_landed_drain). NXRT_VK_RC_INFLIGHT=0: as before
typedef struct { uint64_t a; uint32_t n; } rc_fl;
static rc_fl *g_rc_fl; static uint32_t g_rc_nfl, g_rc_cfl;   // the translation thread's
static uint64_t g_rc_landq[4096]; static _Atomic uint32_t g_rc_nland; static swr_lock g_rc_lk = SWR_LOCK_INIT; static int g_rc_over;
static void rc_land(void *arg) {   // completion thread: the submission holding a timestamp report at arg has completed
    swr_lock_take(&g_rc_lk);
    uint32_t n = atomic_load(&g_rc_nland); if (n < 4096) { g_rc_landq[n] = (uint64_t)(uintptr_t)arg; atomic_store(&g_rc_nland, n + 1); } else g_rc_over = 1;
    swr_lock_drop(&g_rc_lk);
}
static void rc_landed_drain(void) {
    if (!atomic_load(&g_rc_nland)) return;
    static uint64_t loc[4096]; uint32_t n; int over;
    swr_lock_take(&g_rc_lk); n = atomic_load(&g_rc_nland); memcpy(loc, g_rc_landq, n * 8); atomic_store(&g_rc_nland, 0); over = g_rc_over; g_rc_over = 0; swr_lock_drop(&g_rc_lk);
    if (over) { g_rc_nfl = 0; return; }   // lost track: forget them all (as before this tracking)
    for (uint32_t k = 0; k < n; k++) for (uint32_t i = 0; i < g_rc_nfl; i++) if (g_rc_fl[i].a == loc[k]) { if (!--g_rc_fl[i].n) g_rc_fl[i] = g_rc_fl[--g_rc_nfl]; break; }
}
static int rc_inflight(uint64_t a) { rc_landed_drain(); for (uint32_t i = 0; i < g_rc_nfl; i++) if (g_rc_fl[i].a == a) return 1; return 0; }
static void rc_note(uint64_t a, int timestamp) {
    if (!timestamp) { rc_occ_add(a); return; }
    { static int on = -1; if (on < 0) on = vkc_int("rc_inflight", 1);
      if (on) { rc_landed_drain(); uint32_t i = 0; while (i < g_rc_nfl && g_rc_fl[i].a != a) i++;
          if (i == g_rc_nfl) { if (g_rc_nfl == g_rc_cfl) { g_rc_cfl = g_rc_cfl ? g_rc_cfl * 2 : 256; g_rc_fl = realloc(g_rc_fl, (size_t)g_rc_cfl * sizeof *g_rc_fl); } g_rc_fl[g_rc_nfl++] = (rc_fl){a, 0}; }
          g_rc_fl[i].n++; vks_post_fn(rc_land, (void *)(uintptr_t)a); } }
    for (uint32_t i = 0; i < g_rc_npend; i++) if (g_rc_pend[i] == a) return;
    if (g_rc_npend == g_rc_pcap) { g_rc_pcap = g_rc_pcap ? g_rc_pcap * 2 : 256; g_rc_pend = realloc(g_rc_pend, (size_t)g_rc_pcap * 8); }
    g_rc_pend[g_rc_npend++] = a;
}
static int rc_value(uint64_t a, uint64_t *v) {   // 0: not known at replay
    if (rc_occ_has(a)) return 0;
    for (uint32_t i = g_rc_npend; i-- > 0;) if (g_rc_pend[i] == a) { *v = 0; return 1; }
    if (g_rc_nfl && rc_inflight(a)) { *v = 0; return 1; }
    uint32_t lo = 0, hi = 0;
    if (!read_u32(a, &lo) || !read_u32(a + 4, &hi)) return 0;
    *v = (uint64_t)hi << 32 | lo; return 1;
}
static void report_counter(uint64_t type, uint64_t addr) {
    if (DM_GAME_RENDER_COND) rc_note(addr, type == NVN_COUNTER_TYPE_TIMESTAMP || type == NVN_COUNTER_TYPE_TIMESTAMP_TOP);
    if (type == NVN_COUNTER_TYPE_SAMPLES_PASSED) {
        if (P.query >= 0) { vkCmdEndQuery(vks_cb(), R0.qp, (uint32_t)P.query); q_post(0, (uint32_t)P.query, 0); P.query = -1; }
        q_post(2, 0, addr); return;
    }
    { extern int g_opt_drs;   // the GPU's own time for timestamps (above)
      if (g_opt_drs && g_rqp && g_sub.tq && (type == NVN_COUNTER_TYPE_TIMESTAMP || type == NVN_COUNTER_TYPE_TIMESTAMP_TOP)) {
          rep_post *r = malloc(sizeof *r); r->addr = addr; r->type = (uint32_t)type; r->sub = g_rep_sub; r->tq = g_sub.tq; r->rq = -1;
          if (g_rq_used < RQ_PER) { r->rq = (g_sub.tq - 1) * RQ_PER + g_rq_used++;
              vkCmdWriteTimestamp2(vks_cb(), type == NVN_COUNTER_TYPE_TIMESTAMP_TOP ? VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, g_rqp, (uint32_t)r->rq); }
          vks_post_fn(rep_land, r); return; } }
    if (type != NVN_COUNTER_TYPE_TIMESTAMP && type != NVN_COUNTER_TYPE_TIMESTAMP_TOP) { static uint32_t seen; if (!(seen >> (type & 31) & 1)) { seen |= 1u << (type & 31); VKRED("counter type %llu is reported as 0 (only timestamps and samples passed are counted)", (unsigned long long)type); } }
    vks_post_counter(addr, (uint32_t)type);
}
static void reset_counter(uint64_t type) {
    if (type != NVN_COUNTER_TYPE_SAMPLES_PASSED) return;
    if (P.query >= 0) { vkCmdEndQuery(vks_cb(), R0.qp, (uint32_t)P.query); q_post(0, (uint32_t)P.query, 0); P.query = -1; }
    q_post(1, 0, 0); S->vis_on = 1;
}

// ---------- State records (nvn_mtl.m state_op) ----------
static uint64_t g_defer_binds, g_defer_waits; static void split_now(void);
static void bind_handles_fresh(const p_bind_handles *b) {   // BindTexturesDeferred: the handles at src as they are now (nvn_mtl.m bh_fresh)
    if (b->defer && b->src && b->n > 0 && b->n <= 32) {
        g_defer_binds++;
        // The GPU reads these handles when the draw runs, after the work before it; the game's GPU work writes some of these tables (Ocarina of Time: 666
        // deferred binds a frame). Read here while such writes were still on their way, the draws took the previous frame's textures: the sky drawn over the
        // finished scene (the white and blue veil) and lighting that changed from frame to frame. So when the table has GPU writes in flight, what is recorded
        // goes to the GPU and this thread waits for it to finish and land first. NXRT_VK_DEFER_SYNC=0: read as it is, as before; defer_wait 1 (test): always wait
        // Two kinds of GPU write are known: ranges the replay records as written (storage buffers, copies, fills: vkm_gpu_pending, until their submission
        // completes) and pages shaders write through loaded pointers, which are only learnt from the write log after the fact (gm_raw_inflight: a page
        // written so before, while such a shader's submission is still running). NXRT_VK_DEFER_RAW=0 leaves the second out (a test)
        { extern int vkm_gpu_pending(uint64_t addr, uint64_t len); static uint64_t n_tr, n_raw;
          uint64_t len = 8 * (uint64_t)b->n; int tr = vkc_int("defer_sync", 1) && vkm_gpu_pending(b->src, len), raw = !tr && vkc_int("defer_raw", 1) && gm_raw_inflight(b->src, len);
          n_tr += tr; n_raw += raw;
          if (vkc_int("defer_cmp", 0)) {   // test: what the handles are now against what they are once the GPU has finished all recorded work
              uint64_t before[32]; memcpy(before, (const void *)nxrt_g2h(b->src), len); split_now(); vks_finish(); g_defer_waits++;
              static uint64_t n_diff; static int nlog;
              if (memcmp(before, (const void *)nxrt_g2h(b->src), len)) { n_diff++;
                  if (nlog++ < 40) { const uint64_t *a = (const uint64_t *)nxrt_g2h(b->src); int k = 0; while (k < b->n && before[k] == a[k]) k++;
                      VKLOG("defer_cmp: bind stage %d first %d n %d src %#llx: handle %d was %#llx, after the GPU finished %#llx (pool flags %#x; %llu differ so far)", b->stage, b->first, b->n, (unsigned long long)b->src, k,
                            (unsigned long long)before[k], (unsigned long long)a[k], vkm_pool_flags_at(b->src), (unsigned long long)n_diff); } } }
          else if (vkc_int("defer_wait", 0) || tr || raw) { split_now(); vks_finish(); g_defer_waits++; }
          { static uint64_t t; if (now_ns() - t > 5000000000ull) { t = now_ns(); VKLOG("deferred texture binds so far: %llu, %llu of them waited for GPU writes to their handles (%llu recorded writes, %llu raw pointer writes)", (unsigned long long)g_defer_binds, (unsigned long long)g_defer_waits, (unsigned long long)n_tr, (unsigned long long)n_raw); } } }
        if (g_pd) PD("deferred bind stage %d first %d n %d from %#llx", b->stage, b->first, b->n, (unsigned long long)b->src);
        memcpy((void *)b->h, (const void *)nxrt_g2h(b->src), 8 * (size_t)b->n); }
}
static void state_op(uint32_t op, const void *a) {
    switch (op) {
    case OP_SCISSOR: S->sc = *(const p_scissor *)a; S->has_sc = 1; break;
    case OP_SET_TEX_POOL: case OP_SET_SAMP_POOL: { int tex = op == OP_SET_TEX_POOL, b = nvn_dpool_base(((const p_set_pool *)a)->pool, tex); if (tex) S->tex_base = b; else S->samp_base = b; break; }
    case OP_BIND_PROGRAM: { const p_bind_program *bp = a;
        if (bp->stages & 0x20) S->cprog = bp->prog;
        { int bits = (bp->stages & 0x1f) | (bp->stages & 0x40 ? 8 : 0) | (bp->stages & 0x80 ? 16 : 0);   // NVN2's task and mesh bits: the tessellation stages' places
          for (int st = 0; st < 5; st++) if (bits >> st & 1) S->bst[st] = bp->prog; }
        break; }
    case OP_BIND_STATE: {
        const p_bind_state *b = a; blend_st bs;
        switch (b->kind) {
        case 0: memcpy(&bs, b->bytes, sizeof bs); if (bs.target < 8) S->blend[bs.target] = bs; break;
        case 1: memcpy(&S->color, b->bytes, sizeof S->color); break;
        case 2: memcpy(&S->chmask, b->bytes, sizeof S->chmask); break;
        case 3: memcpy(&S->ms, b->bytes, sizeof S->ms); break;
        case 4: memcpy(&S->poly, b->bytes, sizeof S->poly); break;
        case 5: memcpy(&S->ds, b->bytes, sizeof S->ds); break;
        }
        break; }
    case OP_BIND_VATTR: { const p_bind_vattr *b = a; if (b->n >= 0 && b->n <= 16) { memcpy(S->attr, b->st, 4 * (size_t)b->n); S->nattr = b->n; } break; }
    case OP_BIND_VSTREAM: { const p_bind_vstream *b = a; if (b->n >= 0 && b->n <= 16) { memcpy(S->stream, b->st, 8 * (size_t)b->n); S->nstream = b->n; } break; }
    case OP_BIND_VBUF: case OP_BIND_VBUF1: { p_bind_vbuf tmp; const p_bind_vbuf *b = vbuf_rec(op, a, &tmp); if (b->first >= 0 && b->first + b->n <= 16) memcpy(&S->vbuf[b->first], b->r, sizeof *b->r * (size_t)b->n); break; }
    case OP_BIND_UBO: case OP_BIND_UBO_SMALL: { p_bind_buf tmp; const p_bind_buf *b = bind_buf_rec(op, a, &tmp); if (b->stage >= 0 && b->stage < 6 && b->index >= 0 && b->index < 16) {
        if (memcmp(&S->ubo[b->stage][b->index], b, sizeof *b)) { S->ubo[b->stage][b->index] = *b; g_bver[b->stage]++; } } break; }
    case OP_BIND_SSBO: { const p_bind_buf *b = a; if (b->stage >= 0 && b->stage < 6 && b->index >= 0 && b->index < 16) {
        if (memcmp(&S->ssbo[b->stage][b->index], b, sizeof *b)) { S->ssbo[b->stage][b->index] = *b; g_bver[b->stage]++; } } break; }
    case OP_BIND_TEX: case OP_BIND_TEX1: { p_bind_handles t1; const p_bind_handles *b = bind_rec(op, a, &t1);
        if (b->n < 0 || b->n > 32) { RED_ONCE(110, "a bind record holding count %d: overwritten after it was recorded", b->n); break; }
        bind_handles_fresh(b);
        if (b->stage >= 0 && b->stage < 6 && b->first >= 0 && b->first + b->n <= NTEX && memcmp(&S->tex[b->stage][b->first], b->h, 8 * (size_t)b->n)) { memcpy(&S->tex[b->stage][b->first], b->h, 8 * (size_t)b->n); g_bver[b->stage]++; }
        break; }
    case OP_BIND_SAMP: { const p_bind_handles *b = a; bind_handles_fresh(b); if (b->stage >= 0 && b->stage < 6 && b->first >= 0 && b->first + b->n <= 128 && memcmp(&S->samp[b->stage][b->first], b->h, 8 * (size_t)b->n)) { memcpy(&S->samp[b->stage][b->first], b->h, 8 * (size_t)b->n); g_bver[b->stage]++; } break; }
    case OP_BIND_IMG: { const p_bind_handles *b = a; bind_handles_fresh(b); if (b->stage >= 0 && b->stage < 6 && b->first >= 0 && b->first + b->n <= 32 && memcmp(&S->img[b->stage][b->first], b->h, 8 * (size_t)b->n)) { memcpy(&S->img[b->stage][b->first], b->h, 8 * (size_t)b->n); g_bver[b->stage]++; } break; }
    case OP_STENCIL: { const p_stencil *b = a; for (int f = 0; f < 2; f++) if (b->face & (1 << f)) { if (b->which == 0) S->st_vmask[f] = (uint32_t)b->value_mask; else if (b->which == 1) S->st_wmask[f] = (uint32_t)b->mask; else S->st_ref[f] = (uint32_t)b->ref; } break; }
    case OP_POLY_OFFSET: S->po = *(const p_poly_offset *)a; break;
    case OP_VIEWPORTS: { const p_viewports *b = a; for (int i = 0; i < b->n && b->first + i < 16; i++) memcpy(S->vp[b->first + i], b->v[i], 16); S->has_vp = 1; break; }
    case OP_DEPTH_RANGE: { const p_depth_range *b = a; S->dr[0] = b->n; S->dr[1] = b->f; break; }
    case OP_DEPTH_CLAMP: S->depth_clamp = ((const p_depth_clamp *)a)->on; break;
    case OP_PATCH_SIZE: S->patch_size = ((const p_patch_size *)a)->n; PD("patch size %d", S->patch_size); break;
    case OP_DEPTH_BOUNDS: { const p_depth_bounds *b = (const p_depth_bounds *)a; S->db_on = b->on; S->db[0] = b->lo; S->db[1] = b->hi; PD("depth bounds %d [%g, %g]", b->on, b->lo, b->hi); break; }
    case OP_VP_SWIZZLE: { const p_vp_swizzle *b = a; if (b->first >= 0 && b->first + b->n <= 16) memcpy(S->vp_sw[b->first], b->sw, 4 * (size_t)b->n); break; }
    case OP_BLEND_COLOR: memcpy(S->blend_color, ((const p_blend_color *)a)->rgba, 16); break;
    case OP_ALPHA_REF: S->alpha_ref = ((const p_alpha_ref *)a)->ref; break;
    case OP_COPY_STRIDE: { const p_copy_stride *cs = a; if (cs->image) S->copy_img_stride = cs->stride; else S->copy_stride = cs->stride; break; }
    case OP_TF_STATE: { const p_tf_state *b = a; S->tf_on = b->what == 0 || b->what == 3; tf_state(b->what); PD("transform feedback %s (control buffer %#llx)", b->what == 0 ? "begin" : b->what == 1 ? "end" : b->what == 2 ? "pause" : "resume", (unsigned long long)b->ctl);  break; }
    case OP_PRIM_RESTART: S->restart = *(const p_prim_restart *)a; break;
    case OP_RAST_DISCARD: S->rast_discard = ((const p_rast_discard *)a)->on; break;
    default: break;
    }
}
// Linear render targets the CPU can read (NVN_TEXTURE_FLAGS_LINEAR / LINEAR_RENDER_TARGET in a pool without CPU_NO_ACCESS): on the console the pool is the
// CPU's memory too, so what the GPU draws there is what the CPU reads back (MKW draws its decoded "Motion" animations into an 8x1218 RGBA16F
// linear target and its CPU animation decoder F_83A8CA0 reads the texels: without them the vendors and crowds read stale memory, zeros or garbage, and
// were invisible or stretched over the screen). Each one drawn in a submission is read back into its storage when the submission completes
// (mirror_readback, as for copies). NXRT_VK_RT_READBACK=0 turns it off
static struct { tex_t t; unsigned level, layer; } g_rtrb[32]; static int g_nrtrb;
// NXRT_VK_WATCH_MEM=<hex addr>,<hex len> (debug): logs (once per texture and use) render targets, shader images and copies whose memory overlaps the range
static void watch_mem_tex(const tex_t *t, const char *use) {
    static int init; static uint64_t lo, hi; static uint64_t seen[64]; static int nseen;
    if (!init) { init = 1; const char *e = getenv("NXRT_VK_WATCH_MEM"); if (e) { lo = strtoull(e, (char **)&e, 16); if (*e == ',') hi = lo + strtoull(e + 1, NULL, 16); } }
    if (!hi || !t || !t->mem) return;
    uint64_t a = (uint64_t)(uintptr_t)t->mem, n = (uint64_t)t->d.stride * t->d.height; if (!n) n = (uint64_t)t->d.width * t->d.height * 16;
    if (a >= hi || a + n <= lo) return;
    uint64_t k = t->serial * 1031 + (uint8_t)use[0] * 7 + (uint8_t)use[5]; for (int i = 0; i < nseen; i++) if (seen[i] == k) return;
    if (nseen < 64) seen[nseen++] = k;
    VKLOG("watch mem: %s ser=%llu %ux%u fmt %#x flags %#x stride %u target %d at %p, pool flags %#x", use, (unsigned long long)t->serial, t->d.width, t->d.height, t->d.format, t->d.flags, t->d.stride,
          (int)t->d.target, (void *)t->mem, t->pool ? (unsigned)t->pool->flags : 0u);
}
static void rt_readback_note(const tex_t *t, const view_t *v, int has_v) {
    if (!(t->d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) || !t->pool || (t->pool->flags & NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS) ||
        t->d.target == NVN_TEXTURE_TARGET_3D || !t->mem || !vkc_int("rt_readback", 1)) return;
    unsigned level = has_v && v->set_levels ? v->base_level : 0, layer = has_v && v->set_layers ? v->min_layer : 0;
    for (int i = 0; i < g_nrtrb; i++) if (g_rtrb[i].t.serial == t->serial && g_rtrb[i].level == level && g_rtrb[i].layer == layer) return;
    if (g_nrtrb == 32) { RED_ONCE(97, "more than 32 linear render targets in one submission: the later ones are not read back for the CPU"); return; }
    g_rtrb[g_nrtrb].t = *t; g_rtrb[g_nrtrb].level = level; g_rtrb[g_nrtrb].layer = layer; g_nrtrb++;
}
void rt_readback_note_img(const tex_t *t, const view_t *v, int has_v) {
    watch_mem_tex(t, "shader image");
    static uint64_t seen[64]; static int nseen; int fresh = 1;
    for (int i = 0; i < nseen; i++) if (seen[i] == t->serial) fresh = 0;
    if (fresh && nseen < 64 && (t->d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) && t->pool && !(t->pool->flags & NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS)) {
        seen[nseen++] = t->serial;
        VKLOG("linear texture ser=%llu %ux%u fmt %#x flags %#x at %p written as a shader image: read back for the CPU", (unsigned long long)t->serial, t->d.width, t->d.height, t->d.format, t->d.flags, (void *)t->mem); }
    rt_readback_note(t, v, has_v);
}
void watch_mem_tex_pub(const tex_t *t) { watch_mem_tex(t, "shader image"); }
static void rt_readback_flush(void) {
    static uint64_t n_total; static int logged;
    for (int i = 0; i < g_nrtrb; i++) {
        const tex_t *t = &g_rtrb[i].t; vkt_image *im = vkt_resolve(t); if (!im || !im->content) continue;
        unsigned lv = g_rtrb[i].level; NVNcopyRegion r = {0, 0, 0, (int)(t->d.width >> lv ? t->d.width >> lv : 1), (int)(t->d.height >> lv ? t->d.height >> lv : 1), 1};
        mirror_readback(vks_cb(), im, t, lv, g_rtrb[i].layer, &r); n_total++;
        static uint64_t seen[32]; static int nseen; int fresh = 1;   // each target once (was: the first 8 readbacks)
        for (int k = 0; k < nseen; k++) if (seen[k] == t->serial) fresh = 0;
        if (fresh && nseen < 32) { seen[nseen++] = t->serial; logged++; VKLOG("linear render target ser=%llu %ux%u fmt %#x flags %#x stride %u at %p: read back into its memory for the CPU (as the console's shared memory has it)",
            (unsigned long long)t->serial, t->d.width, t->d.height, t->d.format, t->d.flags, t->d.stride, (void *)t->mem); }
        // NXRT_VK_LRT_VALUES=<n> (test): for the first n readbacks of a target of at most 4 texels, the first 4 words its memory holds now (an earlier
        // readback's: this one lands when its submission completes). Splatoon's exposure from its first frame (2026-11-28)
        { static long lim = -1; static _Atomic long nlog; if (lim < 0) { const char *e = getenv("NXRT_VK_LRT_VALUES"); lim = e ? atol(e) : 0; }
          if (lim > 0 && t->mem && t->d.width * t->d.height <= 4 && nlog < lim) { nlog++; float f[4]; memcpy(f, nxrt_g2h(t->mem), sizeof f);
              VKLOG("linear render target ser=%llu memory: %g %g %g %g", (unsigned long long)t->serial, f[0], f[1], f[2], f[3]); }
          // and up to 128 RGBA32F texels (the histogram): each non-empty texel as index:R/A
          else if (lim > 0 && t->mem && t->d.width * t->d.height <= 128 && t->d.stride >= t->d.width * 16 && nlog < lim) { nlog++; char b[4096]; int o = 0; const float *f = (const float *)nxrt_g2h(t->mem);
              for (uint32_t k = 0; k < t->d.width * t->d.height && o < 4000; k++) if (f[4 * k] != 0 || f[4 * k + 3] != 0) o += snprintf(b + o, sizeof b - o, " %u:%g/%g", k, f[4 * k], f[4 * k + 3]);
              VKLOG("linear render target ser=%llu memory (%ux%u):%s", (unsigned long long)t->serial, t->d.width, t->d.height, o ? b : " all 0"); } }
    }
    g_nrtrb = 0;
}
static void set_rt(const p_set_rt *r) {
    pass_end(); P.valid = 0;
    S->nrt = r->n > 8 ? 8 : r->n < 0 ? 0 : r->n;
    memset(S->has_ct, 0, sizeof S->has_ct);
    for (int i = 0; i < S->nrt; i++) {
        const tex_t *t = snap(r->color[i]);
        if (t) { S->ct[i] = *t; S->has_ct[i] = 1; watch_mem_tex(t, "render target"); rt_readback_note(t, &r->cview[i], r->has_cview[i]); }
        S->cview[i] = r->cview[i]; S->has_cview[i] = r->has_cview[i];
    }
    const tex_t *d = snap(r->depth);
    S->has_dt = d != NULL; if (d) S->dt = *d;
    S->dview = r->dview; S->has_dview = r->has_dview;
}
static void render_cond(const p_render_cond *rc) {   // nvn_mtl.m OP_RENDER_COND: the counters as guest memory holds them at replay
    S->rc_gpu = 0;
    if (rc->mode >= 2) { S->render_skip = rc->mode == 3; if (g_pd) PD("render enable %d", rc->mode == 2); return; }
    cmp_read(0, rc->addr, 8); cmp_read(0, rc->addr + 16, 8);
    uint64_t x = 0, y = 0; int known = rc_value(rc->addr, &x) & rc_value(rc->addr + 16, &y);
    S->render_skip = known && (rc->mode ? x == y : x != y) && !vkc_int("rc_force", 0);   // rc_force 1 (test): every conditional draw is made
    if (known && !vkc_int("rc_force", 0)) {   // read from memory (not a report in flight, not an occlusion query): evaluated on the GPU instead
        int pend = 0; for (uint32_t i = 0; i < g_rc_npend; i++) if (g_rc_pend[i] == rc->addr || g_rc_pend[i] == rc->addr + 16) pend = 1;
        if (!pend && g_rc_nfl && (rc_inflight(rc->addr) || rc_inflight(rc->addr + 16))) pend = 1;
        uint64_t slot = pend ? 0 : rcg_eval(rc->addr, rc->mode);
        if (slot) { S->render_skip = 0; S->rc_gpu = slot; if (g_pd) PD("conditional render on the GPU, flag slot %llu", (unsigned long long)(slot - 1)); }
    }
    if (g_pd) PD("conditional render %s addr=%#llx values %llu / %llu%s%s", rc->mode ? "draw if not equal" : "draw if equal", (unsigned long long)rc->addr, (unsigned long long)x, (unsigned long long)y, known ? "" : " (unknown, drawn)", S->render_skip ? " -> not drawn" : "");
}

// ---------- Events: the GPU waits (nvnCommandBufferWaitEvent) ----------
// On the console the GPU stops at a wait until the event's value meets the condition; the value is written by the CPU (nvnEventSignal) or by GPU work
// (nvnCommandBufferSignalEvent, applied here when its submission completes). Ignored until 2026-11-07, so the GPU ran on into work the game had told it to hold
// back. Here: a GPU signal already recorded will come first in queue order, and a barrier keeps what follows behind what came before; a value only the CPU can
// write is waited for on this thread, after what is recorded so far has gone to the GPU (as the console's GPU would have run it). NXRT_VK_WAIT_EVENT=0: ignored again
static void split_now(void);
static struct { volatile uint32_t *val; uint32_t v; } g_evp[128]; static int g_nevp;   // the value each event will hold once the GPU signals recorded so far land
static uint64_t g_ev_now, g_ev_gpu, g_ev_cpu, g_ev_late, g_ev_ns;
static int ev_meets(uint32_t cur, uint32_t mode, uint32_t v) { return mode == NVN_EVENT_WAIT_MODE_EQUAL ? cur == v : (int32_t)(cur - v) >= 0; }
static void ev_recorded(volatile uint32_t *val, uint32_t mode, uint32_t v) {
    int i = 0; while (i < g_nevp && g_evp[i].val != val) i++;
    if (i == g_nevp) { if (g_nevp < 128) g_nevp++; else i = (int)(g_ev_gpu % 128); g_evp[i].val = val; g_evp[i].v = *val; }
    g_evp[i].v = mode == NVN_EVENT_SIGNAL_MODE_ADD ? g_evp[i].v + v : v;
}
int nvn_aq_park(volatile uint32_t *val, uint32_t mode, uint32_t v, int max_ms);
static uint64_t g_ev_park;
int vkr_event_ready(volatile uint32_t *val, uint32_t mode, uint32_t v) {   // the value meets the wait now, or will once the GPU signals recorded so far have landed
    if (ev_meets(*val, mode, v)) return 1;
    for (int i = 0; i < g_nevp; i++) if (g_evp[i].val == val && ev_meets(g_evp[i].v, mode, v)) return 1;
    return 0;
}
static void wait_event(volatile uint32_t *val, uint32_t mode, uint32_t v) {
    static int max_ms = -1; if (max_ms < 0) { const char *e = getenv("NXRT_VK_WAIT_EVENT_MS"); max_ms = e && atoi(e) > 0 ? atoi(e) : 2000; }   // 250 until 2026-11-18, when a present or the queue's next submission also cut a wait short (hle_nvn.c)
    if (!vkc_int("wait_event", 1) || !val) return;   // gamectl set wait_event 0 (or NXRT_VK_WAIT_EVENT=0): ignored, as before
    static uint64_t last; if (now_ns() - last > 5000000000ull) { last = now_ns(); VKLOG("GPU event waits so far: %llu met already, %llu by GPU signals ahead, %llu by another queue's commands replayed first, %llu for the CPU (%.0f ms waited), %llu not met in time", (unsigned long long)g_ev_now, (unsigned long long)g_ev_gpu, (unsigned long long)g_ev_park, (unsigned long long)g_ev_cpu, g_ev_ns / 1e6, (unsigned long long)g_ev_late); }
    pass_end(); barrier_all(vks_cb());   // what follows waits for what came before, as behind the console's wait
    if (ev_meets(*val, mode, v)) { g_ev_now++; return; }
    for (int i = 0; i < g_nevp; i++) if (g_evp[i].val == val && ev_meets(g_evp[i].v, mode, v)) { g_ev_gpu++; return; }   // a GPU signal ahead in the queue
    static volatile uint32_t *g_ev_nowait[64]; static int g_nnowait;   // events a wait timed out on once: signalled by work replayed later (another NVN queue), never waited for again
    for (int i = 0; i < g_nnowait; i++) if (g_ev_nowait[i] == val) { g_ev_late++; return; }
    // Another NVN queue's commands signal it, and they are not replayed yet: this submission is parked and they go first (hle_nvn.c nvn_aq_park).
    // What this submission recorded before the wait goes to the GPU first (as for a CPU wait below): left in the slot, it could reach the GPU after
    // the other queue's work. Ocarina of Time draws its sky into the scene buffer, waits here, and its opaque pass on another queue then covers it;
    // the sky landing after the scene was the white and blue veil (docs/GAMEPLAY_INVESTIGATION.md section 9). NXRT_VK_PARK_SPLIT=0: as before
    if (vkc_int("park_split", 1)) split_now();
    // NXRT_VK_PARK_FINISH=1 (Ocarina of Time's default, main.c): before parking, what is recorded goes to the GPU and this thread waits until it has finished and
    // its results have landed, so the other queues' work is translated against a finished GPU. Handing it over alone (2) is not enough; nor is a drain once a frame
    { int pf = vkc_int("park_finish", 0); if (pf) { split_now(); if (pf == 2) vks_flush(); else vks_finish(); } }   // test: the GPU drains completely before another queue's work is translated
    if (nvn_aq_park(val, mode, v, max_ms)) {
        if (vkr_event_ready(val, mode, v)) { g_ev_park++; return; }
        g_ev_late++; if (g_nnowait < 64) g_ev_nowait[g_nnowait++] = val;
        if (g_ev_late <= 8 || !(g_ev_late % 1000)) VKRED("a GPU wait on an event at %p (mode %u, value %u, holds %u) was not met by another queue's commands or the CPU in %d ms (or NXRT_AQ_FORCE cut it short): going on, and this event is not waited for again (%llu so far)", (void *)val, mode, v, *val, max_ms, (unsigned long long)g_ev_late);
        return;
    }
    g_ev_cpu++;   // only the CPU can write it: what is recorded goes to the GPU first, then this thread waits
    split_now();
    uint64_t t0 = now_ns(), lim = (uint64_t)max_ms * 1000000ull;
    while (!ev_meets(*val, mode, v) && now_ns() - t0 < lim) swr_yield();
    uint64_t el = now_ns() - t0; g_ev_ns += el;
    if (!ev_meets(*val, mode, v)) { g_ev_late++; if (g_nnowait < 64) g_ev_nowait[g_nnowait++] = val; if (g_ev_late <= 8 || !(g_ev_late % 1000)) VKRED("a GPU wait on an event at %p (mode %u, value %u, holds %u) was not met in %d ms: going on (%llu so far)", (void *)val, mode, v, *val, max_ms, (unsigned long long)g_ev_late); }
}

// ---------- The record walk (nvn_mtl.m mtl_exec; the framing checks of track B's walk) ----------
static void bad_record(const uint8_t *p, op_hdr h, const char *why) {
    if (g_st.bad++ < 8) VKRED("%s at %p (op %u, size %u): the rest of this command list is not replayed", why, (const void *)p, h.op, h.size);
}
static int walk(const uint8_t *p, int depth, uint64_t *budget) {
    for (;;) {
        op_hdr h; memcpy(&h, p, sizeof h);
        if (!(*budget)--) { bad_record(p, h, "more than 16M records in one list (a JUMP loop?)"); return -1; }
        if (h.op >= OP_COUNT_ || h.size < 8 || (h.size & 7) || (h.op != OP_END && h.size > (64u << 20))) { bad_record(p, h, "a malformed record"); return -1; }
        const uint8_t *a = p + 8;
        g_st.records++; g_walk_next = p + h.size;
        switch (h.op) {
        case OP_END: return 0;
        case OP_BEGIN: break;
        case OP_JUMP: { const uint8_t *t; memcpy(&t, a, 8); if (!t) { bad_record(p, h, "a JUMP to 0"); return -1; } p = t; continue; }
        case OP_CALL: { uint64_t t; memcpy(&t, a, 8); if (depth >= 8 || !t) { bad_record(p, h, depth >= 8 ? "CALLs nested deeper than 8" : "a CALL of handle 0"); return -1; }
            if (g_wdepth < 8) g_wstack[g_wdepth] = p + h.size; g_wdepth++;   // mesh_ahead goes on where the walk will return to
            int rr = walk((const uint8_t *)(uintptr_t)t, depth + 1, budget); g_wdepth--; if (rr) return -1; break; }   // a1: command handles are host pointers
        case OP_SIGNAL_EVENT: { volatile uint32_t *val; uint32_t m, v; memcpy(&val, a, 8); memcpy(&m, a + 8, 4); memcpy(&v, a + 12, 4); PD("event signal %p %s %u (holds %u)", (void *)val, m == NVN_EVENT_SIGNAL_MODE_ADD ? "add" : "write", v, val ? *val : 0); if (val) { vks_post_event(val, m == NVN_EVENT_SIGNAL_MODE_ADD ? 1 : 0, v); ev_recorded(val, m, v); } break; }
        case OP_WAIT_EVENT: { volatile uint32_t *val; uint32_t m, v; memcpy(&val, a, 8); memcpy(&m, a + 8, 4); memcpy(&v, a + 12, 4); PD("event wait %p %s %u (holds %u)", (void *)val, m == NVN_EVENT_WAIT_MODE_EQUAL ? "equal" : "at least", v, val ? *val : 0); wait_event(val, m, v); break; }
        case OP_REPORT_COUNTER: { uint64_t t, ad; memcpy(&t, a, 8); memcpy(&ad, a + 8, 8); report_counter(t, ad); break; }
        case OP_RESET_COUNTER: { uint64_t t; memcpy(&t, a, 8); reset_counter(t); break; }
        case OP_FENCE_SYNC: { sync_t *s; memcpy(&s, a, 8); if (s) vk_note_fence_sync(s); break; }
        case OP_COPY_B2B: { uint64_t s_, d, n; memcpy(&s_, a, 8); memcpy(&d, a + 8, 8); memcpy(&n, a + 16, 8); if (g_pd) PD("buffer copy %#llx -> %#llx, %llu bytes", (unsigned long long)s_, (unsigned long long)d, (unsigned long long)n); vkr_copy(s_, d, n); break; }
        case OP_UPDATE_UB: { uint64_t d, n; memcpy(&d, a, 8); memcpy(&n, a + 8, 8);
            if (24 + n > h.size) { bad_record(p, h, "a uniform update longer than its record"); return -1; }
            if (g_pd) { uint32_t w0 = 0, w1 = 0; memcpy(&w0, a + 16, n >= 4 ? 4 : 0); if (n >= 8) memcpy(&w1, a + 20, 4); PD("buffer update %#llx, %llu bytes, first words %#x %#x", (unsigned long long)d, (unsigned long long)n, w0, w1); }
            vkr_update(d, n, a + 16); break; }
        case OP_CLEAR_BUF: { const p_clear_buf *cb = (const p_clear_buf *)a; if (g_pd) PD("buffer fill %#llx, %llu bytes, value %#x", (unsigned long long)cb->addr, (unsigned long long)cb->size, cb->value); vkr_fill(cb->addr, cb->size, cb->value); break; }
        case OP_SET_RT: set_rt((const p_set_rt *)a); maybe_split(); break;
        case OP_CLEAR_COLOR: clear_color((const p_clear_color *)a); break;
        case OP_CLEAR_DS: clear_ds((const p_clear_ds *)a); break;
        case OP_DRAW: { PH0(); p_draw t; draw(draw_rec(a, h.size, &t), NULL); PH1(PH_DRAW); break; }
        case OP_DRAW_IDX: { PH0(); p_draw_idx t; draw(NULL, draw_idx_rec(a, h.size, &t)); PH1(PH_DRAW); break; }
        case OP_DISPATCH: { PH0(); dispatch((const p_dispatch *)a); PH1(PH_DISP); } maybe_split(); break;
        case OP_BARRIER: pass_end(); g_st.barriers++; g_gbar |= (uint32_t)*(const int32_t *)a | 0x80000000u; g_pbar |= (uint32_t)*(const int32_t *)a; break;
        case OP_COPY_B2T: copy_b2t((const p_copy_b2t *)a); break;
        case OP_COPY_T2B: copy_t2b((const p_copy_b2t *)a); break;
        case OP_COPY_T2T: copy_t2t((const p_copy_t2t *)a); break;
        case OP_DLSS: dlss_replay((const p_dlss *)a); break;
        case OP_CLEAR_TEX: clear_tex((const p_clear_tex *)a); break;
        case OP_DRAW_TEX: RED_ONCE(120, "DrawTexture is not replayed yet"); break;
        case OP_RENDER_COND: render_cond((const p_render_cond *)a); break;
        case OP_PUSH_CONST: { const p_push_const *r = (const p_push_const *)a; if ((uint32_t)r->offset + r->size <= DMSH_PUSH_SIZE) { memcpy(S->push[r->compute != 0] + r->offset, r->data, r->size); for (int k = 0; k < 6; k++) g_bver[k]++; } break; }
        case OP_TF_BIND: { const p_tf_bind *b = (const p_tf_bind *)a; if (b->index >= 0 && b->index < 4) { S->tfb[b->index].addr = b->addr; S->tfb[b->index].size = b->size; } PD("transform feedback buffer %d: %#llx, %llu bytes", b->index, (unsigned long long)b->addr, (unsigned long long)b->size); break; }
        default: state_op(h.op, a); break;
        }
        p += h.size;
    }
}
void vkr_exec(const uint8_t *handle) {
    { extern volatile DWORD g_host_focus_tid; g_host_focus_tid = swr_thread_id(); }   // SWR_HOST_PROF: this thread's stacks
    g_st.handles++;
    if (!handle) { op_hdr z = {0, 0}; bad_record(handle, z, "a null command handle"); return; }
    if (!S) S = rs_get(0);
    uint64_t budget = 1u << 24;
    uint64_t tp = vkperf_enabled ? now_ns() : 0;
    PH0(); walk(handle, 0, &budget); PH1(PH_EXEC);
    if (tp) g_perf_cpu += now_ns() - tp;
}

// ---------- Submissions, queues ----------
// A long submission goes to the GPU in pieces: recording and GPU work then overlap, where one whole submission puts them one after the other (26 ms + 18 ms a frame in a race). gamectl set split_ms N, 0 = off
static uint64_t g_split_t; static int g_split_ms; static uint64_t g_splits;
// NXRT_VK_BALLAST_MB=N (test, the GPU freeze): N MB of device memory outside our accounting, written a little by every submission so Windows keeps it
// resident: more pressure on video memory, as if the game needed N MB more. If the freeze comes sooner, memory pressure triggers it
static void ballast_touch(VkCommandBuffer cb) {
    static int st = -1; static VkBuffer b[64]; static int nb;
    if (st < 0) { st = 0; const char *e = getenv("NXRT_VK_BALLAST_MB"); int mb = e ? atoi(e) : 0;
        int mt = vk_mem_type(0xffffffffu, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
        for (int done = 0; mb > 0 && mt >= 0 && done < mb && nb < 64; done += 128) {
            VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, 128u << 20, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
            VkBuffer x; VkDeviceMemory m; if (vkCreateBuffer(g_vk.dev, &bci, NULL, &x) != VK_SUCCESS) break;
            VkMemoryRequirements mr; vkGetBufferMemoryRequirements(g_vk.dev, x, &mr);
            VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, (uint32_t)mt};
            if (vkAllocateMemory(g_vk.dev, &ai, NULL, &m) != VK_SUCCESS) { vkDestroyBuffer(g_vk.dev, x, NULL); break; }
            vkBindBufferMemory(g_vk.dev, x, m, 0); b[nb++] = x; }
        if (nb) { st = 1; VKLOG("ballast for the freeze test: %d MB of device memory kept resident (NXRT_VK_BALLAST_MB)", nb * 128); } }
    if (st == 1) { static uint32_t v; v++; for (int i = 0; i < nb; i++) vkCmdFillBuffer(cb, b[i], ((uint64_t)(v * 4096u) % (128u << 20)) & ~3ull, 4, v); }
}
static void sub_open_rest(void) {
    ballast_touch(vks_cb());
    gt_mark(vks_cb(), 's', 0, 0, 0, "start");
    if (g_tqp) { uint32_t q = g_tq_next++ % NTQ; vkCmdResetQueryPool(vks_cb(), g_tqp, 2 * q, 2); vkCmdWriteTimestamp2(vks_cb(), VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, g_tqp, 2 * q); g_sub.tq = (int)q + 1;
        if (g_rqp) vkCmdResetQueryPool(vks_cb(), g_rqp, RQ_PER * q, RQ_PER); }
    g_rq_used = 0; g_sub.rsub = g_rep_sub;
}
static void split_now(void);
static void maybe_split(void) {
    if (!g_split_ms || P.open) return;
    uint64_t now = now_ns(); if (now - g_split_t < (uint64_t)g_split_ms * 1000000) return;
    split_now();
}
static void split_now_(void);
static void split_now(void) { PH0(); split_now_(); PH1(PH_SPLIT); }
static void split_now_(void) {   // what is recorded so far goes to the GPU, recording goes on in a new slot (no pass may be open)
    g_split_t = now_ns(); g_splits++;
    if (g_nwb) { barrier_all(vks_cb()); wb_flush(); }
    gt_mark(vks_cb(), 'e', 0, 0, 0, "split");
    if (g_sub.tq) vkCmdWriteTimestamp2(vks_cb(), VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, g_tqp, 2 * (uint32_t)(g_sub.tq - 1) + 1);
    subres *r = malloc(sizeof *r); *r = g_sub; memset(&g_sub, 0, sizeof g_sub); vks_post_fn(subres_done, r);
    vks_split();
    P.valid = 0; P.open = 0; P.query = -1; g_last_pipe = VK_NULL_HANDLE; g_nwb = 0; ds_forget();
    sub_open_rest();
}
void vkr_sub_begin(void) {
    g_split_t = now_ns(); g_split_ms = vkc_int("split_ms", 8);
    memset(&g_sub, 0, sizeof g_sub); g_memo_sub++; if (rep_gaps() < 2) g_rep_sub++;   // the texture / sampler memo starts again with each submission
    P.valid = 0; P.open = 0; P.query = -1; g_last_pipe = VK_NULL_HANDLE; g_nwb = 0; g_nrtrb = 0; ds_forget();
    if (!S) S = rs_get(0);
    { extern int nvn_sub_resuming; g_rc_npend = 0; if (!nvn_sub_resuming) { S->render_skip = 0; S->rc_gpu = 0; } }   // the rest of a parked submission keeps its queue's render condition
    // the slot's reset is recorded (VUID-vkResetQueryPool-firstQuery-02741: a host reset may meet the slot's last use still running while loading floods the queue)
    sub_open_rest();
}
void vkr_sub_end(void) {
    pass_end();
    if (g_nrtrb) rt_readback_flush();
    if (g_nwb) { barrier_all(vks_cb()); wb_flush(); }
    gt_mark(vks_cb(), 'e', 0, 0, 0, "end");
    if (g_sub.tq) vkCmdWriteTimestamp2(vks_cb(), VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, g_tqp, 2 * (uint32_t)(g_sub.tq - 1) + 1);
    subres *r = malloc(sizeof *r); *r = g_sub; memset(&g_sub, 0, sizeof g_sub);
    vks_post_fn(subres_done, r);
    P.valid = 0;
}
void vkr_queue_activate(uint64_t serial) { S = rs_get(serial); P.valid = 0; }
void vkr_queue_forget(uint64_t serial) {
    for (rs **pp = &g_states; *pp; pp = &(*pp)->next) if ((*pp)->serial == serial) { rs *s = *pp; *pp = s->next; if (S == s) S = NULL; free(s); break; }
}
void vkr_set_origin_lower_left(int on) { if (g_origin_ll != on) VKLOG("window origin: %s", on ? "lower left (the viewport as given)" : "upper left (the viewport flipped)"); g_origin_ll = on; }
void vkr_set_queue_origin_lower_left(int on) { g_queue_origin_ll = on; }
void vkr_set_depth_zero(int on) { g_depth_zero = on; }

void vkr_stats(vkr_stats_t *s) { *s = g_st; }
static _Atomic long g_pd_req; static _Atomic int g_td_req;
void vkr_passdump_next(long n) { atomic_store(&g_pd_req, n > 0 ? n : 1); }
void vkr_texdump_next(void) { atomic_store(&g_td_req, 1); }
// gamectl rawdump: named images, every layer of level 0, at the end of each of the next frames, beside the log, read with tools/image_raw.py
static uint64_t g_rd_ser[16]; static volatile long g_rd_n, g_rd_frames;
void vkr_rawdump(const uint64_t *ser, int n, long frames) { g_rd_frames = 0; g_rd_n = n > 16 ? 16 : n; for (int i = 0; i < g_rd_n; i++) g_rd_ser[i] = ser[i]; g_rd_frames = frames; }
static void rawdump_frame(uint64_t frame) {
    if (g_rd_frames <= 0) return;
    g_rd_frames--; vks_finish();
    const char *lp = nxrt_log_path();
    for (int i = 0; i < g_rd_n; i++) { vkt_image *im = vkt_by_serial(g_rd_ser[i]);
        if (!im || (im->fi->flags & VKF_COMPRESSED)) { VKLOG("rawdump: ser%llu %s", (unsigned long long)g_rd_ser[i], im ? "block compressed: not dumped" : "no such image"); continue; }
        size_t bytes = (size_t)im->w * im->h * im->fi->vbpb; uint8_t *b = malloc(bytes);
        if (!im->layers) VKLOG("rawdump: ser%llu has 0 layers", (unsigned long long)g_rd_ser[i]);
        for (unsigned l = 0; b && l < im->layers && l < 16; l++) { NVNcopyRegion rg = {0, 0, 0, (int)im->w, (int)im->h, 1}; char path[1200];
            if (vkt_readback_region(im, 0, l, &rg, b, bytes)) { VKLOG("rawdump: ser%llu layer %u: readback failed (%zu bytes)", (unsigned long long)g_rd_ser[i], l, bytes); continue; }
            snprintf(path, sizeof path, "%s.img-%llu-ser%llu-%s-%ux%u-l%u.raw", lp && *lp ? lp : "nxrt", (unsigned long long)frame, (unsigned long long)im->serial, im->fi->name, im->w, im->h, l);
            FILE *f = swr_fopen(path, "wb"); if (f) { fwrite(b, 1, bytes, f); fclose(f); } }
        free(b); }
}
// A frame over 120 ms says what took the time: a stop has one cause or a few, and an average hides them
static void slow_frame(uint64_t frame) {
    extern _Atomic uint64_t g_t_bind, g_n_bind, g_t_gpuwait; uint64_t vkt_up_ns(void);
    static uint64_t t0, pb, pn, pw, pu, pp, pd; static int nlog; uint64_t now = now_ns(), b = atomic_load(&g_t_bind), n = atomic_load(&g_n_bind), w = atomic_load(&g_t_gpuwait), u = vkt_up_ns();
    vkp_stats_t ps; vkp_stats(&ps); struct { uint64_t up_ns; } ms = {vkm_up_ns()};   // not vkm_stats: it walks every pool under the lock, every frame
    static int slow_ms = -1; if (slow_ms < 0) slow_ms = vkc_int("slow_ms", 50);   // NXRT_VK_SLOW_MS: frames longer than this get a line (tools/stutter.py reads them)
    if (vkperf_enabled) {
        void vkm_perf(uint64_t *, uint64_t *); uint64_t vka_perf_ns(void), vkpc_perf_ns(void);
        vkperf_row r = {.time=now, .frame=frame, .interval=t0 ? now-t0 : 0, .cpu=g_perf_cpu,
            .sparse=b, .wait=w, .texture=u, .pipeline=ps.create_ns, .pool=ms.up_ns, .gpu=atomic_load(&g_gpu_ns),
            .astc=vka_perf_ns(), .cache=vkpc_perf_ns()};
        vkm_perf(&r.writeback, &r.wb_bytes); vkperf_push(VKPERF_REPLAY, &r);
    }
    if (t0 && now - t0 > (uint64_t)slow_ms * 1000000 && nlog++ < 20000) VKLOG("slow frame %llu: %.0f ms: sparse binds %.0f ms (%llu), GPU waits %.0f ms, texture uploads %.0f ms, pipelines %.0f ms, pool copies %.0f ms", (unsigned long long)frame, (now - t0) / 1e6, (b - pb) / 1e6, (unsigned long long)(n - pn), (w - pw) / 1e6, (u - pu) / 1e6, (ps.create_ns - pp) / 1e6, (ms.up_ns - pd) / 1e6);
    { int vkf_calltime_frame(char *, size_t); char ct[400];   // every frame, so the next slow one sees its own calls only (NXRT_VK_CALLTIME=1)
      if (vkf_calltime_frame(ct, sizeof ct) && t0 && now - t0 > (uint64_t)slow_ms * 1000000 && nlog <= 20000) VKLOG("slow frame %llu: %s", (unsigned long long)frame, ct); }
    t0 = now; pb = b; pn = n; pw = w; pu = u; pp = ps.create_ns; pd = ms.up_ns;
}
void vkr_frame(uint64_t frame) {
    { static int64_t tl = -1; if (tl < 0) { const char *e = getenv("NXRT_VK_TEST_LOST"); tl = e && *e ? atoll(e) : 0; }   // b17's test: as if the driver reported the loss at this frame
      if (tl > 0 && frame == (uint64_t)tl) vk_lost("a test (NXRT_VK_TEST_LOST)", VK_ERROR_DEVICE_LOST); }
    g_hide_ord = 0;
    g_shader_wait_frame = 0; g_cs_wait_frame = 0;
    if (rep_gaps() >= 2) g_rep_sub++;   // counter reports: a new frame's times start on the guest clock again
    g_app_frame = frame + 2;   // from 1: 0 means "never bound"
    gm_frame(frame);
    static vkr_stats_t prev; static uint64_t pf;
    g_dl_frame = frame;
    slow_frame(frame);
    rawdump_frame(frame);
    vkv_frame(frame);
    vkw_frame(frame);
    vkq_frame(frame); g_pass_in_frame = 0;
    if (g_ntc) { vks_finish(); td_pass_write(frame); }
    if (g_raw_on && g_ntd) {   // NXRT_VK_DUMP_RAW: the small images a dumped frame wrote, every layer of level 0, as they are, read with tools/image_raw.py
        vks_finish();
        for (int i = 0; i < g_ntd; i++) { vkt_image *im = g_td[i];
            if (im->w > 512 || im->h > 512 || (im->fi->flags & VKF_COMPRESSED) || (im->aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT))) continue;
            size_t bytes = (size_t)im->w * im->h * im->fi->vbpb; uint8_t *b = malloc(bytes); const char *lp = nxrt_log_path();
            for (unsigned l = 0; b && l < im->layers && l < 12; l++) { NVNcopyRegion rg = {0, 0, 0, (int)im->w, (int)im->h, 1}; char path[1200];
                if (vkt_readback_region(im, 0, l, &rg, b, bytes)) continue;
                snprintf(path, sizeof path, "%s.img-%llu-ser%llu-%s-%ux%u-l%u.raw", lp && *lp ? lp : "nxrt", (unsigned long long)frame, (unsigned long long)im->serial, im->fi->name, im->w, im->h, l);
                FILE *f = swr_fopen(path, "wb"); if (f) { fwrite(b, 1, bytes, f); fclose(f); } }
            free(b); }
        g_ntd = 0; g_raw_on = 0;
    }
    g_tc_pass = 0;
    gt_frame(frame);
    long pr = atomic_exchange(&g_pd_req, 0); if (pr > 0) { g_pd_frame = frame; g_pd_last = frame + (uint64_t)pr - 1; }   // DM_CTL passdump / texdump: from this frame on
    if (atomic_exchange(&g_td_req, 0)) g_td_frame = frame;
    // NXRT_VK_DUMP_AT_S=<seconds,seconds,...>: at each moment the colour targets of one frame as its passes leave them, then those of the next frame with every pixel shader drawing its
    // number, so a pixel can be traced to its shader (tools/pass_pair.py). By time: a moment's frame number changes from run to run
    { static uint64_t t0, at[16]; static int nat = -1, cur;
      if (nat < 0) { nat = 0; t0 = now_ns(); for (const char *e = getenv("NXRT_VK_DUMP_AT_S"); e && *e && nat < 16; ) { char *q; at[nat++] = strtoull(e, &q, 10); e = *q ? q + 1 : q; } }
      if (cur < nat && now_ns() - t0 >= at[cur] * 1000000000ull) { cur++; g_td_frame = g_pd_frame = g_pd_last = frame; g_id_mode = !getenv("NXRT_VK_DUMP_RAW"); g_no_tex = g_id_mode; VKLOG("dump by time: frame %llu", (unsigned long long)frame); } }
    g_pd = g_pd_frame && frame >= g_pd_frame && frame <= g_pd_last;
    if (g_td_frame && frame == g_td_frame + 1 && g_ntd) {   // the dump frame's images, now that its work is done
        vks_finish();
        for (int i = 0; i < g_ntd; i++) {
            vkt_image *im = g_td[i]; char path[1200]; const char *lp = nxrt_log_path();
            for (unsigned z = 0; z < (im->vtype == VK_IMAGE_VIEW_TYPE_3D ? (im->depth > 4 ? 4 : im->depth) : 1); z++) {
                snprintf(path, sizeof path, "%s.tex-%llu-ser%llu-%s-%ux%u-z%u.png", lp && *lp ? lp : "nxrt", (unsigned long long)g_td_frame, (unsigned long long)im->serial, im->fi->name, im->w, im->h, z);
                VKLOG("texture dump: ser%llu %s %ux%ux%u %s", (unsigned long long)im->serial, im->fi->name, im->w, im->h, im->depth, vks_dump_image(im, z, path) ? "not dumped" : path);
                // NXRT_VK_TD_RAW=1 (test): each uncompressed image's level 0 (this layer / slice) raw beside its PNG, as <png>.raw: what the PNG clips (2026-11-28)
                { static int tr = -1; if (tr < 0) { const char *e = getenv("NXRT_VK_TD_RAW"); tr = e && *e == '1'; }
                  if (tr && !(im->fi->flags & VKF_COMPRESSED) && !(im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) && im->vtype != VK_IMAGE_VIEW_TYPE_3D) {
                      size_t rb = (size_t)im->w * im->h * im->fi->vbpb; uint8_t *raw = malloc(rb); NVNcopyRegion rr = {0, 0, 0, (int)im->w, (int)im->h, 1};
                      if (raw && !vkt_readback_region(im, 0, z, &rr, raw, rb)) { char rp[1210]; snprintf(rp, sizeof rp, "%s.raw", path); FILE *f = swr_fopen(rp, "wb"); if (f) { fwrite(raw, 1, rb, f); fclose(f); } }
                      else VKLOG("texture dump: ser%llu raw readback failed", (unsigned long long)im->serial);
                      free(raw); } }
                if (im->w * im->h <= 16 && im->fi->vbpb <= 16 && !(im->fi->flags & VKF_COMPRESSED) && !(im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT)) {   // tiny ones: the values themselves
                    uint8_t raw[256]; NVNcopyRegion rr = {0, 0, 0, (int)im->w, (int)im->h, 1}; char t[600]; int o = 0;
                    if (!vkt_readback_region(im, 0, 0, &rr, raw, (size_t)im->w * im->h * im->fi->vbpb))
                        for (uint32_t k = 0; k < im->w * im->h * im->fi->vbpb / 4 && o < 560; k++) { float f; uint32_t u; memcpy(&f, raw + 4 * k, 4); memcpy(&u, raw + 4 * k, 4); o += snprintf(t + o, sizeof t - o, " %g(%#x)", f, u); }
                    VKLOG("texture dump: ser%llu values:%s", (unsigned long long)im->serial, t);
                }
                // NXRT_VK_TD_VALUES=<texels> (test): larger float images' values too, as %g (Splatoon's 128x1 exposure histogram, 2026-11-28)
                else { static long tv = -1; if (tv < 0) { const char *e = getenv("NXRT_VK_TD_VALUES"); tv = e ? atol(e) : 0; }
                  if (tv > 0 && im->w * im->h <= (uint32_t)tv && im->fi->vbpb <= 16 && !(im->fi->flags & VKF_COMPRESSED) && !(im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT)) {
                    size_t rb = (size_t)im->w * im->h * im->fi->vbpb, nf = rb / 4; uint8_t *raw = malloc(rb); char *t = malloc(nf * 16 + 1); NVNcopyRegion rr = {0, 0, 0, (int)im->w, (int)im->h, 1};
                    if (raw && t) { size_t o = 0; t[0] = 0;
                        if (!vkt_readback_region(im, 0, 0, &rr, raw, rb)) for (size_t k = 0; k < nf; k++) { float f; memcpy(&f, raw + 4 * k, 4); o += (size_t)snprintf(t + o, nf * 16 + 1 - o, " %.6g", f); }
                        VKLOG("texture dump: ser%llu values (%ux%u, %zu words):%s", (unsigned long long)im->serial, im->w, im->h, nf, t); }
                    free(raw); free(t); } }
            }
        }
        g_ntd = 0;
    }
    if (g_td_on && getenv("NXRT_VK_DUMP_RAW")) { g_raw_on = 1; g_td_frame = 0; }
    g_td_on = g_td_frame && frame == g_td_frame;
    g_td_now = frame;
    g_id_on = g_id_mode && g_td_frame && frame == g_td_frame + 1;
    if (g_pd) PD("---- the frame after present %llu ----", (unsigned long long)frame);

    if (frame % 60 || frame == pf) return;
    static uint64_t pgn, pgs; uint64_t gn = atomic_load(&g_gpu_ns), gs = atomic_load(&g_gpu_subs);
    if (gs > pgs) VKLOG("GPU time up to frame %llu: %.2f ms per frame (%.2f ms per submission, %.1f submissions per frame; timestamps around each submission's replay)",
                        (unsigned long long)frame, (gn - pgn) / 1e6 / (double)(frame - pf), (gn - pgn) / 1e6 / (double)(gs - pgs), (double)(gs - pgs) / (double)(frame - pf));
    pgn = gn; pgs = gs;
    { static uint64_t rf; if (frame - rf >= 600) { rsz_log(frame, frame - rf); rf = frame; } }
    vkr_stats_t s = g_st; uint64_t df = frame - pf; vkp_stats_t ps; vkp_stats(&ps); uint64_t shl, shf; vksh_stats(&shl, &shf);
    VKLOG("replay up to frame %llu, per frame: %.1f draws (%.1f skipped: no shader %llu, no pipeline %llu, no target %llu in all), %.1f passes, %.1f dispatches, %.1f clears, "
          "%.1f texture copies, %.1f buffer copies / updates / fills, %.1f descriptor sets, %.1f write-backs; %llu graphics + %llu compute pipelines (%.1f ms creating, worst %.1f ms), %llu shaders (%llu unusable)",
          (unsigned long long)frame, (double)(s.draws - prev.draws) / df, (double)(s.draws_skipped - prev.draws_skipped) / df, (unsigned long long)s.skip_no_shader,
          (unsigned long long)s.skip_no_pipeline, (unsigned long long)s.skip_no_target, (double)(s.passes - prev.passes) / df, (double)(s.dispatches - prev.dispatches) / df,
          (double)(s.clears - prev.clears) / df, (double)(s.tex_copies - prev.tex_copies) / df, (double)(s.copies + s.updates + s.fills - prev.copies - prev.updates - prev.fills) / df,
          (double)(s.desc_sets - prev.desc_sets) / df, (double)(s.writebacks - prev.writebacks) / df, (unsigned long long)ps.graphics, (unsigned long long)ps.compute,
          ps.create_ns / 1e6, ps.max_ns / 1e6, (unsigned long long)shl, (unsigned long long)shf);
    { static uint64_t pv, pset, pskip, preu, pna, puc, puh, pus; uint64_t vkm_wb_noaccess_bytes(void); uint64_t na = vkm_wb_noaccess_bytes();
      void vkm_use_counts(uint64_t *, uint64_t *, uint64_t *); uint64_t uc_, uh_, us_; vkm_use_counts(&uc_, &uh_, &us_);
      VKLOG("replay calls per frame: dynamic state groups set %.1f, already set %.1f (dyn_dedupe); buffer views made %.1f; descriptor sets reused %.1f (set_reuse); write-backs into CPU_NO_ACCESS pools %.0f KB; memory uses %.0f (fast %.0f, synced %.0f)",
          (double)(g_n_ds_set - pset) / df, (double)(g_n_ds_skip - pskip) / df, (double)(g_n_bview - pv) / df, (double)(g_n_set_reused - preu) / df, (double)(na - pna) / 1024.0 / df, (double)(uc_ - puc) / df, (double)(uh_ - puh) / df, (double)(us_ - pus) / df); puc = uc_; puh = uh_; pus = us_; pv = g_n_bview; pset = g_n_ds_set; pskip = g_n_ds_skip; preu = g_n_set_reused; pna = na; }
    { uint64_t vkp_gpl_stats(uint64_t *, uint64_t *, uint64_t *); uint64_t gl, gf, gns, gp = vkp_gpl_stats(&gl, &gf, &gns);
      if (gl || gf) VKLOG("pipelines linked from parts so far: %llu (%llu made whole instead); %llu parts made, %.0f ms", (unsigned long long)gl, (unsigned long long)gf, (unsigned long long)gp, gns / 1e6); }
    if (s.plain_nocmp) VKLOG("plain samples given a sampler without comparison so far: %llu (plain_nocmp)", (unsigned long long)s.plain_nocmp);
    if (ps.prewarmed) VKLOG("pipelines made ahead by the prewarm up to frame %llu: %llu (%.1f ms on its threads)", (unsigned long long)frame, (unsigned long long)ps.prewarmed, ps.prewarm_ns / 1e6);
    if (ph_on()) { static uint64_t pp[PH_N], pt0, pn0, pu; uint64_t tn = PH_T(), nn = now_ns(); double tsc = pn0 && nn > pn0 ? (double)(tn - pt0) / (double)(nn - pn0) : 0; pt0 = tn; pn0 = nn;
        if (!tsc) tsc = 3.2;   // cycles a ns until two reports give the rate
        double k = 1e6 * (double)df * tsc; uint64_t uc = vkm_use_cycles();
        VKLOG("replay phases per frame: memory sync (vkm_use) %.2f ms", (uc - pu) / k); pu = uc;
        { void vkm_use_paths(uint64_t *, uint64_t *); static uint64_t pc[5], pn_[5]; uint64_t c[5], n[5]; vkm_use_paths(c, n);
          VKLOG("vkm_use paths per frame (ms / uses): fast hit %.2f / %.0f, placed in system memory %.2f / %.0f, placed mirror %.2f / %.0f, other pools %.2f / %.0f, not found %.2f / %.0f",
                (c[0] - pc[0]) / k, (double)(n[0] - pn_[0]) / df, (c[1] - pc[1]) / k, (double)(n[1] - pn_[1]) / df, (c[2] - pc[2]) / k, (double)(n[2] - pn_[2]) / df,
                (c[3] - pc[3]) / k, (double)(n[3] - pn_[3]) / df, (c[4] - pc[4]) / k, (double)(n[4] - pn_[4]) / df);
          for (int i = 0; i < 5; i++) { pc[i] = c[i]; pn_[i] = n[i]; } }
        VKLOG("replay phases per frame: records %.2f ms (draws %.2f, of them descriptor sets %.2f; dispatches %.2f), commits inside submissions %.2f ms; "
              "sets: allocation %.2f, uniform buffers %.2f, storage buffers %.2f, textures and the rest %.2f, vkUpdateDescriptorSets %.2f",
              (g_ph_ns[PH_EXEC] - pp[PH_EXEC]) / k, (g_ph_ns[PH_DRAW] - pp[PH_DRAW]) / k, (g_ph_ns[PH_WSET] - pp[PH_WSET]) / k, (g_ph_ns[PH_DISP] - pp[PH_DISP]) / k, (g_ph_ns[PH_SPLIT] - pp[PH_SPLIT]) / k,
              (g_ph_ns[PH_WS_ALLOC] - pp[PH_WS_ALLOC]) / k, (g_ph_ns[PH_WS_UBO] - pp[PH_WS_UBO]) / k, (g_ph_ns[PH_WS_SBUF] - pp[PH_WS_SBUF]) / k, (g_ph_ns[PH_WS_TEX] - pp[PH_WS_TEX]) / k, (g_ph_ns[PH_WS_UPD] - pp[PH_WS_UPD]) / k);
        memcpy(pp, g_ph_ns, sizeof pp); }
    prev = s; pf = frame;
}

int vkr_init(void) {
    if (vksh_init() || vkpl_init()) return -1;
    if (!g_vk.has.null_descriptor) VKRED("the device has no null descriptors (VK_EXT_robustness2): unbound textures and images are not replayed correctly");
    VkBufferUsageFlags bu = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (mkbuf(ZERO_SIZE + ZERO_TAIL, bu, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &R0.zero, &R0.zero_m, "replay zeros") || mkbuf(ZERO_SIZE, bu, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &R0.sink, &R0.sink_m, "replay write sink") ||
        mkbuf(2048, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &R0.support, &R0.support_m, "support buffer") ||
        mkbuf(65536 * 24, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &R0.quads, &R0.quads_m, "quad indices") ||
        mkbuf(BOUNCE_SIZE, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &R0.bounce, &R0.bounce_m, "storage bounce")) return -1;
    // the support buffer in Ryujinx's layout (nvn_mtl.m support_buf): render scale 1.0 in each of the 73 entries from byte 192, the rest zero
    memset(R0.support_m.map, 0, 2048);
    for (int i = 0; i < 73; i++) { float one = 1.0f; memcpy((uint8_t *)R0.support_m.map + 192 + 16 * i, &one, 4); }
    uint32_t *q = R0.quads_m.map;
    for (uint32_t i = 0; i < 65536; i++) { uint32_t b = 4 * i; q[6 * i] = b; q[6 * i + 1] = b + 1; q[6 * i + 2] = b + 2; q[6 * i + 3] = b; q[6 * i + 4] = b + 2; q[6 * i + 5] = b + 3; }
    VkCommandBuffer cb = vk_once_begin();
    vkCmdFillBuffer(cb, R0.zero, 0, ZERO_SIZE + ZERO_TAIL, 0); vkCmdFillBuffer(cb, R0.sink, 0, ZERO_SIZE, 0);
    { vk_mem_barrier(cb, VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);   // fill, then the update (both clear-stage commands)
      uint32_t def[4] = {0, 0, 0, 0x3f800000u};   // the vertex tail: (0, 0, 0, 1.0f) for absent attributes, then 16 bytes of zeros
      vkCmdUpdateBuffer(cb, R0.zero, ZERO_SIZE, sizeof def, def); }
    vk_mem_barrier(cb, VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT);
    if (vk_once_end(cb)) return -1;
    VkSamplerCreateInfo sci = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, NULL, 0, VK_FILTER_NEAREST, VK_FILTER_NEAREST, VK_SAMPLER_MIPMAP_MODE_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                               VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, 0, VK_FALSE, 1, VK_FALSE, VK_COMPARE_OP_NEVER, 0, VK_LOD_CLAMP_NONE, VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK, VK_FALSE};
    if (vkCreateSampler(g_vk.dev, &sci, NULL, &R0.samp) != VK_SUCCESS) return -1;
    VkQueryPoolCreateInfo qci = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0, VK_QUERY_TYPE_OCCLUSION, NQ, 0};
    if (vkCreateQueryPool(g_vk.dev, &qci, NULL, &R0.qp) != VK_SUCCESS) return -1;
    vkResetQueryPool(g_vk.dev, R0.qp, 0, NQ);
    VkQueryPoolCreateInfo tci = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0, VK_QUERY_TYPE_TIMESTAMP, 2 * NTQ, 0};
    if (g_vk.props.limits.timestampComputeAndGraphics && vkCreateQueryPool(g_vk.dev, &tci, NULL, &g_tqp) == VK_SUCCESS) vkResetQueryPool(g_vk.dev, g_tqp, 0, 2 * NTQ);
    { VkQueryPoolCreateInfo rci = tci; rci.queryCount = RQ_PER * NTQ;   // the counter reports' stamps
      if (g_tqp && vkCreateQueryPool(g_vk.dev, &rci, NULL, &g_rqp) == VK_SUCCESS) vkResetQueryPool(g_vk.dev, g_rqp, 0, RQ_PER * NTQ); else g_rqp = VK_NULL_HANDLE; }
    S = rs_get(0);
    const char *e = getenv("NXRT_VK_PASSDUMP"); if (e) { char *end; g_pd_frame = strtoull(e, &end, 0); g_pd_last = *end == '-' ? strtoull(end + 1, NULL, 0) : g_pd_frame; }
    if ((e = getenv("NXRT_VK_TEXDUMP"))) g_td_frame = strtoull(e, NULL, 0);
    vkpl_prewarm_start();   // M6 phase B: pipelines listed before, made ahead in the background
    return 0;
}
void vkr_shutdown(void) {
    while (g_states) { rs *s = g_states; g_states = s->next; free(s); }
    S = NULL;
    for (uint32_t i = 0; i < g_progc.cap; i++) free(g_progc.vals[i]);
    vk_hm_free(&g_progc);
    while (g_free_chunks) { rchunk *c = g_free_chunks; g_free_chunks = c->next; vkDestroyBuffer(g_vk.dev, c->buf, NULL); vk_free_mem(&c->mem); free(c); }
    while (g_free_rbchunks) { rchunk *c = g_free_rbchunks; g_free_rbchunks = c->next; vkDestroyBuffer(g_vk.dev, c->buf, NULL); vk_free_mem(&c->mem); free(c); }
    while (g_free_pools) { rdpool *p = g_free_pools; g_free_pools = p->next; vkDestroyDescriptorPool(g_vk.dev, p->pool, NULL); free(p); }
    if (R0.qp) vkDestroyQueryPool(g_vk.dev, R0.qp, NULL);
    if (g_gtp) { vkDestroyQueryPool(g_vk.dev, g_gtp, NULL); g_gtp = VK_NULL_HANDLE; }
    if (g_tqp) vkDestroyQueryPool(g_vk.dev, g_tqp, NULL);
    g_tqp = VK_NULL_HANDLE;
    if (R0.samp) vkDestroySampler(g_vk.dev, R0.samp, NULL);
    VkBuffer bs[5] = {R0.zero, R0.sink, R0.support, R0.quads, R0.bounce}; vk_alloc *ms[5] = {&R0.zero_m, &R0.sink_m, &R0.support_m, &R0.quads_m, &R0.bounce_m};
    for (int i = 0; i < 5; i++) if (bs[i]) { vkDestroyBuffer(g_vk.dev, bs[i], NULL); vk_free_mem(ms[i]); }
    memset(&R0, 0, sizeof R0);
    for (int i = 0; i < g_ndct; i++) { for (int j = 0; j < 4; j++) if (g_dct[i].view[j]) vkDestroyImageView(g_vk.dev, g_dct[i].view[j], NULL); vkDestroyImage(g_vk.dev, g_dct[i].img, NULL); vk_free_mem(&g_dct[i].mem); }
    g_ndct = 0; vk_hm_free(&g_dct_of);
    for (uint32_t i = 0; i < g_cpipe.cap; i++) if (g_cpipe.vals[i]) vkDestroyPipeline(g_vk.dev, (VkPipeline)g_cpipe.vals[i], NULL);
    vk_hm_free(&g_cpipe);
    for (int i = 0; i < 4; i++) if (g_cmod[i]) { vkDestroyShaderModule(g_vk.dev, g_cmod[i], NULL); g_cmod[i] = VK_NULL_HANDLE; }
    if (g_cpl) { vkDestroyPipelineLayout(g_vk.dev, g_cpl, NULL); g_cpl = VK_NULL_HANDLE; }
    vkpl_shutdown(); vksh_shutdown();
}
