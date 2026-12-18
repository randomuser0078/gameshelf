// NXRT_VK_CALLTIME=1: time spent in the Vulkan calls that go to the driver's kernel side (object creation, memory, binds, submits, waits),
// per calling thread. vk_replay.c's slow-frame line adds the replay thread's top calls of that frame ("vk calls: ..."), so a frame's time
// inside the driver has a name: perf's frame-pointer stacks stop in libnvidia, and its DWARF stacks came back [unknown] (MKW course load,
// 2026-11-28). The wrappers replace the loaded entry points once, right after the device (vk_fn.c), like vk_memtrace.c. Off: no cost.
#include "vk_internal.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <stdatomic.h>

enum { CT_CreateImage, CT_DestroyImage, CT_BindImageMemory, CT_GetImageMemoryRequirements, CT_CreateImageView, CT_DestroyImageView,
       CT_AllocateMemory, CT_FreeMemory, CT_MapMemory, CT_CreateBuffer, CT_DestroyBuffer, CT_BindBufferMemory,
       CT_QueueSubmit2, CT_QueueBindSparse, CT_UpdateDescriptorSets, CT_AllocateDescriptorSets, CT_CreateSampler,
       CT_WaitSemaphores, CT_GetSemaphoreCounterValue, CT_WaitForFences, CT_ResetCommandPool, CT_BeginCommandBuffer, CT_EndCommandBuffer,
       CT_N };
static const char *const ct_name[CT_N] = {"CreateImage", "DestroyImage", "BindImageMemory", "GetImageMemoryRequirements", "CreateImageView", "DestroyImageView",
       "AllocateMemory", "FreeMemory", "MapMemory", "CreateBuffer", "DestroyBuffer", "BindBufferMemory",
       "QueueSubmit2", "QueueBindSparse", "UpdateDescriptorSets", "AllocateDescriptorSets", "CreateSampler",
       "WaitSemaphores", "GetSemaphoreCounterValue", "WaitForFences", "ResetCommandPool", "BeginCommandBuffer", "EndCommandBuffer"};
static _Thread_local uint64_t t_ns[CT_N], t_n[CT_N];
static int g_on;
// Every thread's calls since the last QueueSubmit2 (a slow submit says what changed before it: NVIDIA's submit makes the memory resident)
static _Atomic uint64_t g_since[CT_N], g_since_sparse, g_since_alloc_mb;
static uint64_t g_submit_log_ns;
extern void nxrt_logf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static inline uint64_t ct_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
#define CT_T(k, call) uint64_t t0_ = ct_now(); call; uint64_t d_ = ct_now() - t0_; t_ns[k] += d_; t_n[k]++; atomic_fetch_add(&g_since[k], 1)

// R: a call with a result, V: one without
#define R(name, ret, params, args) static PFN_vk##name r_##name; static ret VKAPI_CALL w_##name params { ret x_; CT_T(CT_##name, x_ = r_##name args); return x_; }
#define V(name, params, args) static PFN_vk##name r_##name; static void VKAPI_CALL w_##name params { CT_T(CT_##name, r_##name args); }
R(CreateImage, VkResult, (VkDevice d, const VkImageCreateInfo *ci, const VkAllocationCallbacks *a, VkImage *o), (d, ci, a, o))
V(DestroyImage, (VkDevice d, VkImage i, const VkAllocationCallbacks *a), (d, i, a))
R(BindImageMemory, VkResult, (VkDevice d, VkImage i, VkDeviceMemory m, VkDeviceSize off), (d, i, m, off))
V(GetImageMemoryRequirements, (VkDevice d, VkImage i, VkMemoryRequirements *r), (d, i, r))
R(CreateImageView, VkResult, (VkDevice d, const VkImageViewCreateInfo *ci, const VkAllocationCallbacks *a, VkImageView *o), (d, ci, a, o))
V(DestroyImageView, (VkDevice d, VkImageView v, const VkAllocationCallbacks *a), (d, v, a))
static PFN_vkAllocateMemory r_AllocateMemory;
static VkResult VKAPI_CALL w_AllocateMemory(VkDevice d, const VkMemoryAllocateInfo *ai, const VkAllocationCallbacks *a, VkDeviceMemory *o) {
    atomic_fetch_add(&g_since_alloc_mb, ai->allocationSize >> 20); VkResult x_; CT_T(CT_AllocateMemory, x_ = r_AllocateMemory(d, ai, a, o)); return x_;
}
V(FreeMemory, (VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *a), (d, m, a))
R(MapMemory, VkResult, (VkDevice d, VkDeviceMemory m, VkDeviceSize off, VkDeviceSize n, VkMemoryMapFlags f, void **p), (d, m, off, n, f, p))
R(CreateBuffer, VkResult, (VkDevice d, const VkBufferCreateInfo *ci, const VkAllocationCallbacks *a, VkBuffer *o), (d, ci, a, o))
V(DestroyBuffer, (VkDevice d, VkBuffer b, const VkAllocationCallbacks *a), (d, b, a))
R(BindBufferMemory, VkResult, (VkDevice d, VkBuffer b, VkDeviceMemory m, VkDeviceSize off), (d, b, m, off))
// QueueSubmit2 by hand: a slow one (over NXRT_VK_CALLTIME_SUBMIT_MS, 3) gets a line with its shape and every thread's calls since the last submit
// vkQueuePresentKHR: its own time and when the last one ended (the frame goes to the display GPU from here: PRIME on a hybrid laptop)
static PFN_vkQueuePresentKHR r_QueuePresentKHR; static _Atomic uint64_t g_pres_end, g_pres_ns_last, g_pres_n;
static VkResult VKAPI_CALL w_QueuePresentKHR(VkQueue q, const VkPresentInfoKHR *pi) {
    uint64_t t0 = ct_now(); VkResult x = r_QueuePresentKHR(q, pi); uint64_t t1 = ct_now();
    atomic_store(&g_pres_ns_last, t1 - t0); atomic_store(&g_pres_end, t1); atomic_fetch_add(&g_pres_n, 1); return x;
}
static PFN_vkQueueSubmit2 r_QueueSubmit2;
static PFN_vkGetSemaphoreCounterValue r_GetSemaphoreCounterValue;
static VkResult VKAPI_CALL w_QueueSubmit2(VkQueue q, uint32_t n, const VkSubmitInfo2 *s, VkFence f) {
    struct timespec c0, c1; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &c0);
    uint64_t ahead = atomic_load(&g_vk.tl_assigned) - atomic_load(&g_vk.tl_done);   // submissions the GPU has not finished yet (as the completion thread saw it)
    // The GPU's own counter right before and after (submission k signals k): did the driver let this submit go when the GPU finished earlier work?
    uint64_t gv0 = 0, gv1 = 0, subm = atomic_load(&g_vk.tl_submitted); int tl = g_vk.tl != VK_NULL_HANDLE && r_GetSemaphoreCounterValue;
    if (tl) r_GetSemaphoreCounterValue(g_vk.dev, g_vk.tl, &gv0);
    uint64_t pe = atomic_load(&g_pres_end), pn0 = atomic_load(&g_pres_n);
    uint64_t t0 = ct_now(); VkResult x = r_QueueSubmit2(q, n, s, f); uint64_t d = ct_now() - t0;
    uint64_t pn1 = atomic_load(&g_pres_n);
    if (tl) r_GetSemaphoreCounterValue(g_vk.dev, g_vk.tl, &gv1);
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &c1); double cpu_ms = (c1.tv_sec - c0.tv_sec) * 1e3 + (c1.tv_nsec - c0.tv_nsec) / 1e6;
    t_ns[CT_QueueSubmit2] += d; t_n[CT_QueueSubmit2]++;
    uint64_t c[CT_N]; for (int k = 0; k < CT_N; k++) c[k] = atomic_exchange(&g_since[k], 0);
    uint64_t sp = atomic_exchange(&g_since_sparse, 0), mb = atomic_exchange(&g_since_alloc_mb, 0);
    if (d >= g_submit_log_ns) {
        uint32_t cbs = 0, w = 0, sg = 0; for (uint32_t i = 0; i < n; i++) { cbs += s[i].commandBufferInfoCount; w += s[i].waitSemaphoreInfoCount; sg += s[i].signalSemaphoreInfoCount; }
        nxrt_logf("[vk] slow submit %.1f ms (CPU %.1f ms, GPU behind by %llu; GPU pending %lld at start, finished %llu during it; last present ended %.1f ms before, took %.1f ms, %llu presents during it): %u submissions, %u command buffers, %u waits, %u signals; since the last submit: AllocateMemory %llu (%llu MB), FreeMemory %llu, "
                  "CreateImage %llu, BindImageMemory %llu, CreateImageView %llu, DestroyImage %llu, DestroyImageView %llu, QueueBindSparse %llu (%llu binds), CreateBuffer %llu, DestroyBuffer %llu\n",
                  d / 1e6, cpu_ms, (unsigned long long)ahead, (long long)(subm - gv0), (unsigned long long)(gv1 - gv0), pe ? (t0 - pe) / 1e6 : -1.0, atomic_load(&g_pres_ns_last) / 1e6, (unsigned long long)(pn1 - pn0), n, cbs, w, sg, (unsigned long long)c[CT_AllocateMemory], (unsigned long long)mb, (unsigned long long)c[CT_FreeMemory],
                  (unsigned long long)c[CT_CreateImage], (unsigned long long)c[CT_BindImageMemory], (unsigned long long)c[CT_CreateImageView], (unsigned long long)c[CT_DestroyImage],
                  (unsigned long long)c[CT_DestroyImageView], (unsigned long long)c[CT_QueueBindSparse], (unsigned long long)sp, (unsigned long long)c[CT_CreateBuffer], (unsigned long long)c[CT_DestroyBuffer]);
    }
    return x;
}
static PFN_vkQueueBindSparse r_QueueBindSparse;
static VkResult VKAPI_CALL w_QueueBindSparse(VkQueue q, uint32_t n, const VkBindSparseInfo *b, VkFence f) {
    uint64_t binds = 0;
    for (uint32_t i = 0; i < n; i++) { for (uint32_t k = 0; k < b[i].bufferBindCount; k++) binds += b[i].pBufferBinds[k].bindCount;
        for (uint32_t k = 0; k < b[i].imageOpaqueBindCount; k++) binds += b[i].pImageOpaqueBinds[k].bindCount; for (uint32_t k = 0; k < b[i].imageBindCount; k++) binds += b[i].pImageBinds[k].bindCount; }
    atomic_fetch_add(&g_since_sparse, binds);
    VkResult x_; CT_T(CT_QueueBindSparse, x_ = r_QueueBindSparse(q, n, b, f)); return x_;
}
V(UpdateDescriptorSets, (VkDevice d, uint32_t nw, const VkWriteDescriptorSet *w, uint32_t nc, const VkCopyDescriptorSet *c), (d, nw, w, nc, c))
R(AllocateDescriptorSets, VkResult, (VkDevice d, const VkDescriptorSetAllocateInfo *ai, VkDescriptorSet *o), (d, ai, o))
R(CreateSampler, VkResult, (VkDevice d, const VkSamplerCreateInfo *ci, const VkAllocationCallbacks *a, VkSampler *o), (d, ci, a, o))
R(WaitSemaphores, VkResult, (VkDevice d, const VkSemaphoreWaitInfo *wi, uint64_t to), (d, wi, to))
static VkResult VKAPI_CALL w_GetSemaphoreCounterValue(VkDevice d, VkSemaphore s, uint64_t *v) { VkResult x_; CT_T(CT_GetSemaphoreCounterValue, x_ = r_GetSemaphoreCounterValue(d, s, v)); return x_; }
R(WaitForFences, VkResult, (VkDevice d, uint32_t n, const VkFence *f, VkBool32 all, uint64_t to), (d, n, f, all, to))
R(ResetCommandPool, VkResult, (VkDevice d, VkCommandPool p, VkCommandPoolResetFlags fl), (d, p, fl))
R(BeginCommandBuffer, VkResult, (VkCommandBuffer cb, const VkCommandBufferBeginInfo *bi), (cb, bi))
R(EndCommandBuffer, VkResult, (VkCommandBuffer cb), (cb))
#undef R
#undef V

void vkf_calltime_install(void) {
    const char *e = getenv("NXRT_VK_CALLTIME"); if (!e || *e != '1' || g_on) return;
    g_on = 1;
    { const char *m = getenv("NXRT_VK_CALLTIME_SUBMIT_MS"); g_submit_log_ns = (uint64_t)((m && *m ? atof(m) : 3.0) * 1e6); }
#define W(name) if (vk##name) { r_##name = vk##name; vk##name = w_##name; }
    W(CreateImage) W(DestroyImage) W(BindImageMemory) W(GetImageMemoryRequirements) W(CreateImageView) W(DestroyImageView)
    W(AllocateMemory) W(FreeMemory) W(MapMemory) W(CreateBuffer) W(DestroyBuffer) W(BindBufferMemory)
    W(QueueSubmit2) W(QueueBindSparse) W(UpdateDescriptorSets) W(AllocateDescriptorSets) W(CreateSampler)
    W(QueuePresentKHR) W(WaitSemaphores) W(GetSemaphoreCounterValue) W(WaitForFences) W(ResetCommandPool) W(BeginCommandBuffer) W(EndCommandBuffer)
#undef W
}
// The calling thread's calls since its last call to this: the 4 that took longest, as "name ms (calls), ..." into out; 0 when off
int vkf_calltime_frame(char *out, size_t cap) {
    static _Thread_local uint64_t p_ns[CT_N], p_n[CT_N];
    if (!g_on || !cap) return 0;
    uint64_t d[CT_N], dn[CT_N]; uint64_t all = 0;
    for (int k = 0; k < CT_N; k++) { d[k] = t_ns[k] - p_ns[k]; dn[k] = t_n[k] - p_n[k]; p_ns[k] = t_ns[k]; p_n[k] = t_n[k]; all += d[k]; }
    int o = snprintf(out, cap, "vk calls %.0f ms:", all / 1e6);
    for (int r = 0; r < 4; r++) {
        int best = -1; for (int k = 0; k < CT_N; k++) if (d[k] && (best < 0 || d[k] > d[best])) best = k;
        if (best < 0 || d[best] < 500000) break;   // under 0.5 ms: not worth a word
        if (o > 0 && (size_t)o < cap) o += snprintf(out + o, cap - (size_t)o, " %s %.1f ms (%llu)", ct_name[best], d[best] / 1e6, (unsigned long long)dn[best]);
        d[best] = 0;
    }
    return 1;
}
