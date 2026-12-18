// SWR_VK_MEMTRACE=1 (diagnostics, Linux): which driver object creations grow the process. Wraps the device's create/destroy
// entry points for descriptor set layouts, pipeline layouts, shader modules and pipelines, serializes them under one lock and
// reads the resident set (/proc/self/statm) before and after each call. Writes vk_memtrace.tsv beside the game (one row per
// call that grew the process by SWR_VK_MEMTRACE_MB or more, default 16) and a running total per kind every 200 calls.
#include "vk_fn.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
#include <pthread.h>
#include <unistd.h>
#include <time.h>

static pthread_mutex_t g_mt = PTHREAD_MUTEX_INITIALIZER;
static VkDevice g_dev; void vkf_memtrace_probe(const char *when);
static FILE *g_out; static long g_page; static long long g_thresh;
enum { K_DSL, K_PL, K_SM, K_GP, K_CP, K_N };
static const char *g_kname[K_N] = {"descriptor_set_layout", "pipeline_layout", "shader_module", "graphics_pipeline", "compute_pipeline"};
static long long g_calls[K_N], g_grow[K_N], g_live[K_N], g_ncall, g_cbk[K_N];

static PFN_vkCreateDescriptorSetLayout r_dsl; static PFN_vkDestroyDescriptorSetLayout r_ddsl;
static PFN_vkCreatePipelineLayout r_pl; static PFN_vkDestroyPipelineLayout r_dpl;
static PFN_vkCreateShaderModule r_sm; static PFN_vkDestroyShaderModule r_dsm;
static PFN_vkCreateGraphicsPipelines r_gp; static PFN_vkCreateComputePipelines r_cp; static PFN_vkDestroyPipeline r_dp;

// per set layout: descriptors in all its bindings and binding count, to describe the layouts made from it
enum { NDSL = 8192 }; static VkDescriptorSetLayout g_dh[NDSL]; static uint32_t g_dn[NDSL], g_db[NDSL]; static int g_ndsl;
static void dsl_put(VkDescriptorSetLayout h, uint32_t n, uint32_t b) { if (g_ndsl < NDSL) { g_dh[g_ndsl] = h; g_dn[g_ndsl] = n; g_db[g_ndsl++] = b; } }
static int dsl_find(VkDescriptorSetLayout h) { for (int i = g_ndsl - 1; i >= 0; i--) if (g_dh[i] == h) return i; return -1; }
// Allocation callbacks handed to the driver for the wrapped creations: the bytes it asks for through them, by the
// calling thread (exact, unlike the resident set, which other threads move too). 16-byte header holds the size.
static __thread long long t_cb; static _Atomic long long g_cb_live;
static void *VKAPI_PTR cb_alloc(void *u, size_t n, size_t al, VkSystemAllocationScope sc) { (void)u; (void)sc;
    if (al < 16) al = 16; char *p; if (posix_memalign((void **)&p, al, n + al)) return NULL; *(size_t *)(p + al - 16) = n; *(size_t *)(p + al - 8) = al;
    t_cb += n; g_cb_live += n; return p + al; }
static void VKAPI_PTR cb_free(void *u, void *m) { (void)u; if (!m) return; size_t n = *(size_t *)((char *)m - 16), al = *(size_t *)((char *)m - 8); g_cb_live -= n; free((char *)m - al); }
static void *VKAPI_PTR cb_realloc(void *u, void *o, size_t n, size_t al, VkSystemAllocationScope sc) {
    if (!o) return cb_alloc(u, n, al, sc); if (!n) { cb_free(u, o); return NULL; }
    size_t on = *(size_t *)((char *)o - 16); void *q = cb_alloc(u, n, al, sc); if (q) { memcpy(q, o, on < n ? on : n); cb_free(u, o); } return q; }
static const VkAllocationCallbacks g_cb = {NULL, cb_alloc, cb_realloc, cb_free, NULL, NULL};
// RssAnon / RssFile / RssShmem in kB (driver mappings of /dev/nvidia* count as file or shmem)
static void rss3(long long v[3]) { v[0] = v[1] = v[2] = 0; FILE *f = fopen("/proc/self/status", "r"); char l[128]; if (!f) return;
    while (fgets(l, sizeof l, f)) { if (!strncmp(l, "RssAnon:", 8)) v[0] = atoll(l + 8); else if (!strncmp(l, "RssFile:", 8)) v[1] = atoll(l + 8); else if (!strncmp(l, "RssShmem:", 9)) v[2] = atoll(l + 9); }
    fclose(f); }
static long long rss(void) {
    long a = 0, r = 0; FILE *f = fopen("/proc/self/statm", "r");
    if (f) { if (fscanf(f, "%ld %ld", &a, &r) != 2) r = 0; fclose(f); }
    return (long long)r * g_page;
}
static void totals(void) {
    fprintf(g_out, "# totals after %lld calls, rss %lld MB:", g_ncall, rss() >> 20);
    for (int k = 0; k < K_N; k++) fprintf(g_out, " %s calls=%lld live=%lld grew=%lldMB cb=%lldKB", g_kname[k], g_calls[k], g_live[k], g_grow[k] >> 20, g_cbk[k] >> 10);
    fprintf(g_out, " callback_live=%lldMB", (long long)g_cb_live >> 20);
    fputc('\n', g_out); fflush(g_out);
    { char w[32]; snprintf(w, sizeof w, "after call %lld", g_ncall); vkf_memtrace_probe(w); }
}

static void note(int k, long long before, const char *detail) {
    long long d = rss() - before; long long cbn = t_cb; t_cb = 0; g_cbk[k] += cbn; g_calls[k]++; g_ncall++; if (d > 0) g_grow[k] += d;
    if (d >= g_thresh || cbn >= g_thresh) { fprintf(g_out, "%lld\t%s\t+%lld MB\trss %lld MB\tvia callbacks %lld KB\t%s\n", g_ncall, g_kname[k], d >> 20, (before + d) >> 20, cbn >> 10, detail); fflush(g_out); }
    if (!(g_ncall % 200)) totals();
}

static const char *dtype(VkDescriptorType t) {
    switch (t) {
    case VK_DESCRIPTOR_TYPE_SAMPLER: return "sampler"; case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER: return "combined";
    case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE: return "sampled"; case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE: return "storage_img";
    case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER: return "utexel"; case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER: return "stexel";
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER: return "ubo"; case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER: return "ssbo";
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC: return "ubo_dyn"; case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC: return "ssbo_dyn";
    default: return "other";
    }
}
static VkResult VKAPI_PTR w_dsl(VkDevice d, const VkDescriptorSetLayoutCreateInfo *ci, const VkAllocationCallbacks *a, VkDescriptorSetLayout *o) {
    char det[1400]; int n = snprintf(det, sizeof det, "flags %#x bindings %u:", ci->flags, ci->bindingCount);
    const VkDescriptorSetLayoutBindingFlagsCreateInfo *bf = NULL;
    for (const VkBaseInStructure *p = ci->pNext; p; p = p->pNext)
        if (p->sType == VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO) bf = (const void *)p;
    for (uint32_t i = 0; i < ci->bindingCount && n < (int)sizeof det - 48; i++)
        n += snprintf(det + n, sizeof det - n, " b%u:%s x%u%s st%#x%s", ci->pBindings[i].binding, dtype(ci->pBindings[i].descriptorType), ci->pBindings[i].descriptorCount,
                      bf && i < bf->bindingCount && bf->pBindingFlags[i] ? "(f)" : "", ci->pBindings[i].stageFlags, ci->pBindings[i].pImmutableSamplers ? "(imm)" : "");
    uint32_t tot = 0; for (uint32_t i = 0; i < ci->bindingCount; i++) tot += ci->pBindings[i].descriptorCount;
    pthread_mutex_lock(&g_mt); long long b = rss(); VkResult r = r_dsl(d, ci, a ? a : &g_cb, o); if (r == VK_SUCCESS) { g_live[K_DSL]++; dsl_put(*o, tot, ci->bindingCount); } note(K_DSL, b, det); pthread_mutex_unlock(&g_mt);
    return r;
}
static void VKAPI_PTR w_ddsl(VkDevice d, VkDescriptorSetLayout l, const VkAllocationCallbacks *a) {
    pthread_mutex_lock(&g_mt); if (l) g_live[K_DSL]--; r_ddsl(d, l, a ? a : &g_cb); pthread_mutex_unlock(&g_mt);
}
static VkResult VKAPI_PTR w_pl(VkDevice d, const VkPipelineLayoutCreateInfo *ci, const VkAllocationCallbacks *a, VkPipelineLayout *o) {
    char det[300]; uint32_t pc = 0; for (uint32_t i = 0; i < ci->pushConstantRangeCount; i++) pc += ci->pPushConstantRanges[i].size;
    pthread_mutex_lock(&g_mt);
    int n = snprintf(det, sizeof det, "sets %u push %u bytes flags %#x:", ci->setLayoutCount, pc, ci->flags);
    for (uint32_t i = 0; i < ci->setLayoutCount && n < (int)sizeof det - 32; i++) {   // per set: bindings/descriptors, "-" null, "?" not seen
        int k = ci->pSetLayouts[i] ? dsl_find(ci->pSetLayouts[i]) : -2;
        n += k >= 0 ? snprintf(det + n, sizeof det - n, " %u/%u", g_db[k], g_dn[k]) : snprintf(det + n, sizeof det - n, " %s", k == -2 ? "-" : "?"); } long long v0[3], v1[3]; rss3(v0); long long b = rss(); struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
    VkResult r = r_pl(d, ci, a ? a : &g_cb, o); clock_gettime(CLOCK_MONOTONIC, &t1); if (r == VK_SUCCESS) g_live[K_PL]++; rss3(v1);
    { size_t L = strlen(det); snprintf(det + L, sizeof det - L, " | anon %+lld file %+lld shmem %+lld MB | %.1f ms", (v1[0] - v0[0]) >> 10, (v1[1] - v0[1]) >> 10, (v1[2] - v0[2]) >> 10,
                                       (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6); }
    // SWR_VK_MEMTRACE_SWAP=1: on the first few slow layouts, remade with one set at a time swapped for an empty one, timed
    { static int nswap; if (r == VK_SUCCESS && getenv("SWR_VK_MEMTRACE_SWAP") && nswap < 4 && ci->setLayoutCount <= 8 &&
          (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6 > 20) {
        nswap++; VkDescriptorSetLayout e; VkDescriptorSetLayoutCreateInfo eci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        if (r_dsl(d, &eci, &g_cb, &e) == VK_SUCCESS) {
            fprintf(g_out, "# swap test on call %lld (%s):", g_ncall + 1, det);
            for (int k = -1; k < (int)ci->setLayoutCount; k++) {
                VkDescriptorSetLayout sl[8]; memcpy(sl, ci->pSetLayouts, ci->setLayoutCount * sizeof *sl); if (k >= 0) sl[k] = e;
                VkPipelineLayoutCreateInfo c2 = *ci; c2.pSetLayouts = sl; VkPipelineLayout x; struct timespec a0, a1;
                clock_gettime(CLOCK_MONOTONIC, &a0); VkResult rr = r_pl(d, &c2, &g_cb, &x); clock_gettime(CLOCK_MONOTONIC, &a1); if (!rr) r_dpl(d, x, &g_cb);
                fprintf(g_out, " %s%d=%.1fms", k < 0 ? "none" : "set", k < 0 ? 0 : k, (a1.tv_sec - a0.tv_sec) * 1e3 + (a1.tv_nsec - a0.tv_nsec) / 1e6); }
            fputc('\n', g_out); fflush(g_out); r_ddsl(d, e, &g_cb); } } }
    if (r == VK_SUCCESS && getenv("SWR_VK_MEMTRACE_DUP")) {   // the same layout made again at once: its own time and growth, then destroyed
        VkPipelineLayout dup; long long db = rss(); clock_gettime(CLOCK_MONOTONIC, &t0); VkResult r2 = r_pl(d, ci, &g_cb, &dup); clock_gettime(CLOCK_MONOTONIC, &t1);
        long long dd = rss() - db; if (r2 == VK_SUCCESS) r_dpl(d, dup, &g_cb);
        size_t L = strlen(det); snprintf(det + L, sizeof det - L, " | again: %.1f ms %+lld MB", (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6, dd >> 20); }
    note(K_PL, b, det); pthread_mutex_unlock(&g_mt);
    return r;
}
static void VKAPI_PTR w_dpl(VkDevice d, VkPipelineLayout l, const VkAllocationCallbacks *a) {
    pthread_mutex_lock(&g_mt); if (l) g_live[K_PL]--; r_dpl(d, l, a ? a : &g_cb); pthread_mutex_unlock(&g_mt);
}
static VkResult VKAPI_PTR w_sm(VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *o) {
    char det[64]; snprintf(det, sizeof det, "spirv %zu bytes", ci->codeSize);
    pthread_mutex_lock(&g_mt); long long b = rss(); VkResult r = r_sm(d, ci, a ? a : &g_cb, o); if (r == VK_SUCCESS) g_live[K_SM]++; note(K_SM, b, det); pthread_mutex_unlock(&g_mt);
    return r;
}
static void VKAPI_PTR w_dsm(VkDevice d, VkShaderModule m, const VkAllocationCallbacks *a) {
    pthread_mutex_lock(&g_mt); if (m) g_live[K_SM]--; r_dsm(d, m, a ? a : &g_cb); pthread_mutex_unlock(&g_mt);
}
static VkResult VKAPI_PTR w_gp(VkDevice d, VkPipelineCache c, uint32_t n, const VkGraphicsPipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *o) {
    char det[160]; snprintf(det, sizeof det, "count %u stages %u flags %#x library %d cache %d", n, n ? ci[0].stageCount : 0, n ? ci[0].flags : 0,
                            n && (ci[0].flags & VK_PIPELINE_CREATE_LIBRARY_BIT_KHR) ? 1 : 0, c != VK_NULL_HANDLE);
    pthread_mutex_lock(&g_mt); long long b = rss(); VkResult r = r_gp(d, c, n, ci, a ? a : &g_cb, o); if (r == VK_SUCCESS) g_live[K_GP] += n; note(K_GP, b, det); pthread_mutex_unlock(&g_mt);
    return r;
}
static VkResult VKAPI_PTR w_cp(VkDevice d, VkPipelineCache c, uint32_t n, const VkComputePipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *o) {
    char det[64]; snprintf(det, sizeof det, "count %u", n);
    pthread_mutex_lock(&g_mt); long long b = rss(); VkResult r = r_cp(d, c, n, ci, a ? a : &g_cb, o); if (r == VK_SUCCESS) g_live[K_CP] += n; note(K_CP, b, det); pthread_mutex_unlock(&g_mt);
    return r;
}
static void VKAPI_PTR w_dp(VkDevice d, VkPipeline p, const VkAllocationCallbacks *a) {
    pthread_mutex_lock(&g_mt); if (p) g_live[K_GP]--; r_dp(d, p, a ? a : &g_cb); pthread_mutex_unlock(&g_mt);   // graphics and compute share the destroy: counted as graphics
}

void vkf_memtrace_install(void) {
    const char *e = getenv("SWR_VK_MEMTRACE"); if (!e || !atoi(e) || g_out) return;
    g_out = fopen("vk_memtrace.tsv", "w"); if (!g_out) return;
    g_page = sysconf(_SC_PAGESIZE); const char *t = getenv("SWR_VK_MEMTRACE_MB"); g_thresh = (long long)(t ? atoi(t) : 16) << 20;
    fprintf(g_out, "# call\tkind\tgrowth\trss after\tdetail (descriptor types xcount, (f) = binding flags set)\n");
    r_dsl = vkCreateDescriptorSetLayout; vkCreateDescriptorSetLayout = w_dsl; r_ddsl = vkDestroyDescriptorSetLayout; vkDestroyDescriptorSetLayout = w_ddsl;
    r_pl = vkCreatePipelineLayout; vkCreatePipelineLayout = w_pl; r_dpl = vkDestroyPipelineLayout; vkDestroyPipelineLayout = w_dpl;
    r_sm = vkCreateShaderModule; vkCreateShaderModule = w_sm; r_dsm = vkDestroyShaderModule; vkDestroyShaderModule = w_dsm;
    r_gp = vkCreateGraphicsPipelines; vkCreateGraphicsPipelines = w_gp; r_cp = vkCreateComputePipelines; vkCreateComputePipelines = w_cp;
    r_dp = vkDestroyPipeline; vkDestroyPipeline = w_dp;
    fflush(g_out);
}
// SWR_VK_MEMTRACE_PROBE=1: a pool-set-shaped layout (4096 samplers + 4 x 65536 sampled images, update-after-bind, in set 5) made right
// after the device and again whenever vkf_memtrace_probe() is called; its time goes to the trace
void vkf_memtrace_dev(VkDevice d) { g_dev = d; }
void vkf_memtrace_probe(const char *when) {
    if (!g_out || !g_dev || !getenv("SWR_VK_MEMTRACE_PROBE")) return;
    VkDescriptorSetLayoutBinding b[5]; VkDescriptorBindingFlags bf[5];
    b[0] = (VkDescriptorSetLayoutBinding){0, VK_DESCRIPTOR_TYPE_SAMPLER, 4096, VK_SHADER_STAGE_ALL, NULL};
    for (int i = 0; i < 4; i++) b[1 + i] = (VkDescriptorSetLayoutBinding){(uint32_t)(1 + i), VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 65536, VK_SHADER_STAGE_ALL, NULL};
    for (int i = 0; i < 5; i++) bf[i] = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;
    VkDescriptorSetLayoutBindingFlagsCreateInfo fci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO, NULL, 5, bf};
    VkDescriptorSetLayoutCreateInfo pci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, &fci, VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT, 5, b};
    VkDescriptorSetLayoutCreateInfo eci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    VkDescriptorSetLayoutBinding ub = {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo uci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 1, &ub};
    VkDescriptorSetLayout pool, empty, one;
    if (r_dsl(g_dev, &pci, NULL, &pool) || r_dsl(g_dev, &eci, NULL, &empty) || r_dsl(g_dev, &uci, NULL, &one)) { fprintf(g_out, "# probe %s: set layouts failed\n", when); return; }
    VkDescriptorSetLayout sets[6] = {empty, one, empty, empty, empty, pool};
    VkPipelineLayoutCreateInfo lci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 6, sets};
    double ms[3]; for (int k = 0; k < 3; k++) { struct timespec t0, t1; VkPipelineLayout pl; clock_gettime(CLOCK_MONOTONIC, &t0);
        VkResult r = r_pl(g_dev, &lci, NULL, &pl); clock_gettime(CLOCK_MONOTONIC, &t1); ms[k] = (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6; if (!r) r_dpl(g_dev, pl, NULL); }
    fprintf(g_out, "# probe %s: pool-set layout %.2f / %.2f / %.2f ms\n", when, ms[0], ms[1], ms[2]); fflush(g_out);
    r_ddsl(g_dev, pool, NULL); r_ddsl(g_dev, empty, NULL); r_ddsl(g_dev, one, NULL);
}
#else
void vkf_memtrace_install(void) {}
void vkf_memtrace_dev(VkDevice d) { (void)d; }
void vkf_memtrace_probe(const char *when) { (void)when; }
#endif
