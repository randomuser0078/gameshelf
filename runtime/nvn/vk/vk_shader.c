// Shaders for the replay (vk_shader.h). The binding kinds and their meaning are nxnative's (nvn_refl.m, nvn_mtl.m encode_args), as nxshader's reflection
// names them (dmsh_abi.h DMSH_KIND_*); the SPIR-V side is read from the module itself (the SPIR-V specification's physical layout).
#include "vk_shader.h"
#include "vk_json.h"
#include "vk_hmap.h"
#include "nxs_rt.h"
#include "vk_perf.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static vk_hmap g_sh = {17};   // key → vks_shader (a failed one stays, marked, so it is not retried)
static swr_lock g_shl = SWR_LOCK_INIT;   // M6 phase B: the table, the variants and the c1 bank, shared by the replay and the pipeline prewarm (vk_pipe.c)
static VkDescriptorSetLayout g_empty;
static uint64_t g_loaded, g_failed;
static struct { VkBuffer buf; vk_alloc mem; VkDeviceSize used, size; } g_c1;   // the c1 bank (host-visible, written once per shader)
static vks_shader g_failed_mark;

int vksh_set_of(int stage) { return stage == VKS_CS ? 0 : stage == VKS_VS ? 0 : stage == VKS_FS ? 1 : stage == VKS_GS ? 2 : stage == VKS_TCS ? 3 : 4; }
VkShaderStageFlagBits vksh_stage_bit(const vks_shader *s) { return s->mesh == 1 ? VK_SHADER_STAGE_TASK_BIT_EXT : s->mesh == 2 ? VK_SHADER_STAGE_MESH_BIT_EXT : vksh_vk_stage(s->stage); }
VkShaderStageFlagBits vksh_vk_stage(int stage) {
    switch (stage) {
    case VKS_VS: return VK_SHADER_STAGE_VERTEX_BIT; case VKS_FS: return VK_SHADER_STAGE_FRAGMENT_BIT; case VKS_GS: return VK_SHADER_STAGE_GEOMETRY_BIT;
    case VKS_TCS: return VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT; case VKS_TES: return VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT; default: return VK_SHADER_STAGE_COMPUTE_BIT;
    }
}
VkDescriptorSetLayout vksh_empty_dsl(void) { return g_empty; }
// ---------- The pool set (vk_shader.h) ----------
// A shader that reads a texture handle from memory (Ocarina of Time's materials: 43 pixel and 7 vertex shaders) indexes the game's whole texture pool by the handle's
// texture ID and its sampler pool by the sampler ID. The translator declares them as arrays of 1,048,576 sampled images and 4,096 samplers in the shader's own set.
// Such a set was allocated for every draw and left unwritten (2 million descriptors a draw, and whatever the shader then sampled: the GPU faulted, "invalid read",
// device lost some seconds into Ocarina's first scene). Here those arrays are one set of this layer's, moved to set VKSH_POOL_SET in the module (vksh_load), written
// as the game registers textures and samplers and updated after it is bound (vk_replay.c pool_set). nxnative does the same with a buffer of resource IDs
// (nvn_mtl.m pool_gpu; MIT, (c) seedds). The layout holds fewer images than the shader's array declares (the device's limit over the four view types); IDs past it read nothing
static VkDescriptorSetLayout g_pool_dsl; static uint32_t g_pool_nimg; static int g_pool_state;   // 0 not tried, 1 ready, 2 unavailable
static const VkImageViewType g_pool_vt[VKSH_POOL_TYPES] = {VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_IMAGE_VIEW_TYPE_CUBE, VK_IMAGE_VIEW_TYPE_3D};
int vksh_pool_binding(VkImageViewType vt) { for (int i = 0; i < VKSH_POOL_TYPES; i++) if (g_pool_vt[i] == vt) return 1 + i; return -1; }
uint32_t vksh_pool_images(void) { return g_pool_nimg; }
VkDescriptorSetLayout vksh_pool_dsl(void) {
    static swr_lock lk = SWR_LOCK_INIT;
    swr_lock_take(&lk);
    if (!g_pool_state) {
        g_pool_state = 2;
        if (!g_vk.f12.descriptorBindingSampledImageUpdateAfterBind || !g_vk.f12.descriptorBindingPartiallyBound || !g_vk.f12.descriptorBindingUpdateUnusedWhilePending)
            VKRED("texture pools: the device cannot update a bound descriptor set (descriptor indexing): shaders that index the game's texture pool are not drawn");
        else {
            VkPhysicalDeviceVulkan12Properties p12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES}; VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &p12};
            vkGetPhysicalDeviceProperties2(g_vk.pd, &p2);
            uint32_t lim = p12.maxDescriptorSetUpdateAfterBindSampledImages < p12.maxPerStageDescriptorUpdateAfterBindSampledImages ? p12.maxDescriptorSetUpdateAfterBindSampledImages : p12.maxPerStageDescriptorUpdateAfterBindSampledImages;
            const char *pe = getenv("NXRT_VK_POOL_LOG2"); int lg = pe ? atoi(pe) : 16; if (lg < 10) lg = 10; if (lg > 20) lg = 20;
            uint32_t n = 1u << lg; while (n > 1024 && (uint64_t)n * VKSH_POOL_TYPES > lim) n >>= 1;
            VkDescriptorSetLayoutBinding b[1 + VKSH_POOL_TYPES]; VkDescriptorBindingFlags bf[1 + VKSH_POOL_TYPES];
            b[0] = (VkDescriptorSetLayoutBinding){0, VK_DESCRIPTOR_TYPE_SAMPLER, VKSH_POOL_SAMPLERS, VK_SHADER_STAGE_ALL, NULL};
            for (int i = 0; i < VKSH_POOL_TYPES; i++) b[1 + i] = (VkDescriptorSetLayoutBinding){(uint32_t)(1 + i), VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, n, VK_SHADER_STAGE_ALL, NULL};
            for (int i = 0; i < 1 + VKSH_POOL_TYPES; i++) bf[i] = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;
            VkDescriptorSetLayoutBindingFlagsCreateInfo fci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO, NULL, 1 + VKSH_POOL_TYPES, bf};
            VkDescriptorSetLayoutCreateInfo dci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, &fci, VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT, 1 + VKSH_POOL_TYPES, b};
            if (vkCreateDescriptorSetLayout(g_vk.dev, &dci, NULL, &g_pool_dsl) == VK_SUCCESS) { g_pool_state = 1; g_pool_nimg = n;
                VKLOG("texture pools: shaders that index the game's texture and sampler pools share one descriptor set (%u textures in each of %d view types, %d samplers)", n, VKSH_POOL_TYPES, VKSH_POOL_SAMPLERS); }
            else VKRED("texture pools: the pool set's layout could not be made (%u textures in each of %d view types)", n, VKSH_POOL_TYPES);
        }
    }
    swr_lock_drop(&lk);
    return g_pool_state == 1 ? g_pool_dsl : VK_NULL_HANDLE;
}
static uint32_t spv_var_of_binding(const uint32_t *w, size_t n, uint32_t binding) {
    for (size_t i = 5; i < n; ) { uint32_t wc = w[i] >> 16, op = w[i] & 0xffff; if (!wc || i + wc > n) return 0;
        if (op == 71 && wc >= 4 && w[i + 2] == 33 && w[i + 3] == binding) return w[i + 1];
        i += wc; }
    return 0;
}
static void spv_rebind(uint32_t *w, size_t n, uint32_t from, uint32_t to) {   // every OpDecorate … Binding from -> to (set 0 only reaches here)
    for (size_t i = 5; i < n; ) { uint32_t wc = w[i] >> 16, op = w[i] & 0xffff; if (!wc || i + wc > n) return;
        if (op == 71 && wc >= 4 && w[i + 2] == 33 && w[i + 3] == from) w[i + 3] = to;
        i += wc; }
}
static void spv_move_var(uint32_t *w, size_t n, uint32_t var, uint32_t set, uint32_t binding) {   // OpDecorate var Binding / DescriptorSet
    for (size_t i = 5; i < n; ) { uint32_t wc = w[i] >> 16, op = w[i] & 0xffff; if (!wc || i + wc > n) return;
        if (op == 71 && wc >= 4 && w[i + 1] == var) { if (w[i + 2] == 33) w[i + 3] = binding; else if (w[i + 2] == 34) w[i + 3] = set; }
        i += wc; }
}
// The array a pool variable declares gets the pool set's length (a new constant for its array type). The translator declares the game's whole pool, 1,048,576 elements, and NVIDIA's driver
// takes host memory for every pipeline in proportion to the declared length (70 to 300 MB a pipeline: Ocarina of Time's 680 prewarmed pipelines took 61 GB of
// system memory in its first minute and the machine ran out of commit minutes later). The module grows by that constant
static uint32_t *spv_pool_len(uint32_t *w, size_t *pn, uint32_t var, uint32_t len) {   // the module, grown by one constant when the array was longer; NULL: not found
    size_t n = *pn; uint32_t pt = 0, at = 0, c = 0; size_t ci = 0, ai = 0;
    for (size_t i = 5; i < n; ) { uint32_t wc = w[i] >> 16, op = w[i] & 0xffff; if (!wc || i + wc > n) return NULL; if (op == 59 && wc >= 4 && w[i + 2] == var) pt = w[i + 1]; i += wc; }
    for (size_t i = 5; pt && i < n; i += w[i] >> 16) if ((w[i] & 0xffff) == 32 && (w[i] >> 16) == 4 && w[i + 1] == pt) at = w[i + 3];
    for (size_t i = 5; at && i < n; i += w[i] >> 16) if ((w[i] & 0xffff) == 28 && (w[i] >> 16) == 4 && w[i + 1] == at) { c = w[i + 3]; ai = i; }
    for (size_t i = 5; c && i < n; i += w[i] >> 16) if ((w[i] & 0xffff) == 43 && (w[i] >> 16) == 4 && w[i + 2] == c) ci = i;
    if (!ci || ci > ai) return NULL;
    if (w[ci + 3] <= len) return w;   // short enough (or already given its own constant by another pool variable of the same type)
    uint32_t *o = malloc((n + 4) * 4); if (!o) return NULL;
    size_t at_ = ci + 4;   // right after the old constant: a new one of the same type, used by this array type only
    memcpy(o, w, at_ * 4); uint32_t id = o[3]++;
    o[at_] = 4u << 16 | 43; o[at_ + 1] = w[ci + 1]; o[at_ + 2] = id; o[at_ + 3] = len;
    memcpy(o + at_ + 4, w + at_, (n - at_) * 4);
    o[ai + 4 + 3] = id;
    free(w); *pn = n + 4;
    return o;
}
void vksh_stats(uint64_t *loaded, uint64_t *failed) { *loaded = g_loaded; *failed = g_failed; }

// ---------- SPIR-V ----------
enum { OP_NAME = 5, OP_TYPE_INT = 21, OP_TYPE_FLOAT = 22, OP_TYPE_IMAGE = 25, OP_TYPE_SAMPLED_IMAGE = 27, OP_TYPE_ARRAY = 28, OP_TYPE_RUNTIME_ARRAY = 29,
       OP_TYPE_POINTER = 32, OP_VARIABLE = 59, OP_DECORATE = 71, DEC_BINDING = 33, DEC_SET = 34 };
static int spv_ok(const uint32_t *w, size_t n) { return n >= 5 && w[0] == 0x07230203u && w[3] > 0 && w[3] < (1u << 22); }

int vkspv_set_descriptor_set(uint32_t *w, size_t n, uint32_t set) {
    if (!spv_ok(w, n)) return -1;
    int changed = 0;
    for (size_t i = 5; i < n; ) {
        uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (!wc || i + wc > n) return -1;
        if (op == OP_DECORATE && wc >= 4 && w[i + 2] == DEC_SET) { w[i + 3] = set; changed++; }
        i += wc;
    }
    return changed;
}

// gl_PerVertex declares ClipDistance[8] and CullDistance[1] (Maxwell has 8 clip distances): more than a device with maxCombinedClipAndCullDistances 8 takes.
// The cull member goes when nothing reaches it (Pokopia never culls by distance): the block's last member, no access chain names it, the block is never
// loaded, stored or built whole. Returns the new word count (*w may be replaced), n when nothing changed, 0 when it cannot be done
// NXRT_VK_NO_INVARIANT=1 (test, the GPU freeze): the Invariant decorations (OpDecorate / OpMemberDecorate ... Invariant) removed from a module, in place.
// The translator marks every vertex shader's position invariant. Returns the new length
static size_t vkspv_strip_invariant(uint32_t *w, size_t n) {
    size_t i = 5, o = 5;
    while (i < n) { uint32_t op = w[i] & 0xffff, ln = w[i] >> 16; if (!ln || i + ln > n) return n;
        int inv = (op == 71 && ln >= 3 && w[i + 2] == 18) || (op == 72 && ln >= 4 && w[i + 3] == 18);
        if (!inv) { if (o != i) memmove(w + o, w + i, ln * 4); o += ln; }
        i += ln; }
    return o;
}
size_t vkspv_trim_cull(uint32_t **pw, size_t n, uint32_t limit) {
    enum { OP_MEMBER_NAME = 6, OP_TYPE_STRUCT = 30, OP_CONSTANT = 43, OP_LOAD = 61, OP_STORE = 62, OP_COPY_MEMORY = 63, OP_ACCESS_CHAIN = 65, OP_IN_BOUNDS_ACCESS_CHAIN = 66,
           OP_MEMBER_DECORATE = 72, OP_COMPOSITE_CONSTRUCT = 80, OP_COPY_OBJECT = 83, DEC_BUILTIN = 11, BI_CLIP = 3, BI_CULL = 4 };
    uint32_t *w = *pw;
    if (!spv_ok(w, n)) return 0;
    uint32_t bound = w[3], st = 0, clip_m = ~0u, cull_m = ~0u;
    for (size_t i = 5; i < n; ) {
        uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (!wc || i + wc > n) return 0;
        if (op == OP_MEMBER_DECORATE && wc >= 5 && w[i + 3] == DEC_BUILTIN && (w[i + 4] == BI_CLIP || w[i + 4] == BI_CULL)) {
            if (st && st != w[i + 1]) return n;   // more than one block declares them: left alone
            st = w[i + 1]; if (w[i + 4] == BI_CLIP) clip_m = w[i + 2]; else cull_m = w[i + 2];
        }
        i += wc;
    }
    if (!st || clip_m == ~0u || cull_m == ~0u || st >= bound) return n;
    uint32_t *def = calloc(bound, sizeof *def), *cval = calloc(bound, sizeof *cval); uint8_t *isc = calloc(bound, 1);
    size_t si = 0; size_t out = 0;
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (op >= OP_TYPE_INT && op <= OP_TYPE_POINTER && wc >= 2 && w[i + 1] < bound) def[w[i + 1]] = (uint32_t)i;
        if (op == OP_TYPE_STRUCT && w[i + 1] == st) si = i;
        if (op == OP_CONSTANT && wc >= 4 && w[i + 2] < bound) { cval[w[i + 2]] = w[i + 3]; isc[w[i + 2]] = 1; }
    }
    uint32_t nmem = si ? (w[si] >> 16) - 2 : 0;
    // the members' array lengths
    uint32_t len[2] = {0, 0}, mem[2] = {clip_m, cull_m};
    for (int k = 0; k < 2 && si; k++) if (mem[k] < nmem) { uint32_t t = w[si + 2 + mem[k]];
        if (t < bound && def[t] && (w[def[t]] & 0xffff) == OP_TYPE_ARRAY && w[def[t] + 3] < bound && isc[w[def[t] + 3]]) len[k] = cval[w[def[t] + 3]]; }
    int ok = si && cull_m == nmem - 1 && len[0] && len[1] && len[0] + len[1] > limit && len[0] <= limit;
    // what refers to the block: pointers to it or to arrays of it, the variables of those
    uint8_t *blk = calloc(bound, 1), *bptr = calloc(bound, 1), *bvar = calloc(bound, 1);   // blk: the block or an array of it
    if (ok) {
        blk[st] = 1;
        for (size_t i = 5; i < n; i += w[i] >> 16) { uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
            if ((op == OP_TYPE_ARRAY || op == OP_TYPE_RUNTIME_ARRAY) && wc >= 3 && w[i + 2] < bound && blk[w[i + 2]] && w[i + 1] < bound) blk[w[i + 1]] = 2;
            if (op == OP_TYPE_POINTER && wc >= 4 && w[i + 3] < bound && blk[w[i + 3]] && w[i + 1] < bound) bptr[w[i + 1]] = blk[w[i + 3]];
            if (op == OP_VARIABLE && wc >= 4 && w[i + 1] < bound && bptr[w[i + 1]] && w[i + 2] < bound) bvar[w[i + 2]] = bptr[w[i + 1]]; }
        for (size_t i = 5; ok && i < n; i += w[i] >> 16) { uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
            if ((op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN) && wc >= 5 && w[i + 3] < bound && bvar[w[i + 3]]) {
                uint32_t k = bvar[w[i + 3]] == 2 ? 5 : 4;   // the member index follows the vertex index of an arrayed block
                if (k < wc && (w[i + k] >= bound || !isc[w[i + k]] || cval[w[i + k]] == cull_m)) ok = 0;
            }
            if ((op == OP_LOAD || op == OP_COMPOSITE_CONSTRUCT || op == OP_COPY_OBJECT) && wc >= 3 && w[i + 1] < bound && blk[w[i + 1]]) ok = 0;
            if ((op == OP_STORE || op == OP_COPY_MEMORY) && wc >= 3 && ((w[i + 1] < bound && bvar[w[i + 1]]) || (w[i + 2] < bound && bvar[w[i + 2]]))) ok = 0;
        }
    }
    if (ok) {   // the struct loses its last word; the member's name and decorations go
        uint32_t *nw = malloc(n * 4);
        memcpy(nw, w, 20); out = 5;
        for (size_t i = 5; i < n; i += w[i] >> 16) {
            uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
            if ((op == OP_MEMBER_DECORATE || op == OP_MEMBER_NAME) && wc >= 3 && w[i + 1] == st && w[i + 2] == cull_m) continue;
            if (i == si) { nw[out] = ((wc - 1) << 16) | op; memcpy(nw + out + 1, w + i + 1, (wc - 2) * 4); out += wc - 1; continue; }
            memcpy(nw + out, w + i, wc * 4); out += wc;
        }
        free(w); *pw = nw;
    }
    free(def); free(cval); free(isc); free(blk); free(bptr); free(bvar);
    return ok ? out : (si && len[0] + len[1] > limit ? 0 : n);
}

typedef struct { uint32_t *w; size_t n, cap; } wbuf;
static void wput(wbuf *b, const uint32_t *x, size_t k) { if (b->n + k > b->cap) { b->cap = (b->n + k) * 2; b->w = realloc(b->w, b->cap * 4); } memcpy(b->w + b->n, x, k * 4); b->n += k; }

// NVN's compiler aggregates an atomic add over a warp: ballot(true), the ballot's highest lane leads and adds its bit count for all of them. After some lanes have
// returned, that ballot never completes on NVIDIA's RTX 50 cards (#12, #21, #22: shader d2c50cca6e386abc, driver 617). Where the add's result is never read, a
// ballot of only the lane's own bit gives the same sum: every lane leads itself and adds 1. Only that shape is rewritten: ballot(true) whose value reaches a
// FindUMsb / FindSMsb and a bit count, the bit count an OpAtomicIAdd whose result goes nowhere (or only into a variable nothing reads). The new word count
// (*pw replaced) and *rewritten ballots; n when nothing changed
size_t vkspv_ballot_per_lane(uint32_t **pw, size_t n, int *rewritten) {
    enum { B_NAME = 5, B_EXT_INST = 12, B_TYPE_INT = 21, B_TYPE_VECTOR = 23, B_TYPE_POINTER = 32, B_CONSTANT_TRUE = 41, B_CONSTANT = 43, B_FUNCTION = 54,
           B_VARIABLE = 59, B_LOAD = 61, B_STORE = 62, B_ACCESS_CHAIN = 65, B_IN_BOUNDS_ACCESS_CHAIN = 66, B_DECORATE = 71, B_COMPOSITE_CONSTRUCT = 80,
           B_COMPOSITE_EXTRACT = 81, B_COPY_OBJECT = 83, B_BITCAST = 124, B_SHL = 196, B_AND = 199, B_BIT_COUNT = 205, B_ATOMIC_IADD = 234, B_BALLOT = 339,
           B_DEC_BUILTIN = 11, B_BI_SUBGROUP_LANE = 41, B_FIND_SMSB = 74, B_FIND_UMSB = 75, MAXB = 32 };
    uint32_t *w = *pw;
    *rewritten = 0;
    if (!spv_ok(w, n)) return n;
    uint32_t bound = w[3], tu = 0, c0 = 0, c1 = 0, lane_var = 0, lane_ptr = 0, nb = 0, bres[MAXB], bat[MAXB];
    size_t first_fn = 0;
    uint32_t *def = calloc(bound, sizeof *def); uint8_t *is_true = calloc(bound, 1);
    for (size_t i = 5; i < n; ) {
        uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (!wc || i + wc > n) { free(def); free(is_true); return n; }
        if ((op == B_TYPE_INT || op == B_TYPE_VECTOR || op == B_TYPE_POINTER) && wc >= 2 && w[i + 1] < bound) def[w[i + 1]] = (uint32_t)i;
        if (op == B_VARIABLE && wc >= 4 && w[i + 2] < bound) def[w[i + 2]] = (uint32_t)i;
        if (op == B_TYPE_INT && wc == 4 && w[i + 2] == 32 && !w[i + 3] && !tu) tu = w[i + 1];
        if (op == B_CONSTANT_TRUE && wc == 3 && w[i + 2] < bound) is_true[w[i + 2]] = 1;
        if (op == B_CONSTANT && wc == 4 && tu && w[i + 1] == tu) { if (w[i + 3] == 0 && !c0) c0 = w[i + 2]; if (w[i + 3] == 1 && !c1) c1 = w[i + 2]; }
        if (op == B_DECORATE && wc == 4 && w[i + 2] == B_DEC_BUILTIN && w[i + 3] == B_BI_SUBGROUP_LANE) lane_var = w[i + 1];
        if (op == B_FUNCTION && !first_fn) first_fn = i;
        if (op == B_BALLOT && wc == 5 && w[i + 4] < bound && is_true[w[i + 4]] && nb < MAXB) { bres[nb] = w[i + 2]; bat[nb++] = (uint32_t)i; }
        i += wc;
    }
    // the lane's index must be an Input uint (as NVN's leader test reads it), the ballot a vector of 4 of them
    if (lane_var && lane_var < bound && def[lane_var]) { uint32_t pt = w[def[lane_var] + 1];
        if (pt < bound && def[pt] && (w[def[pt]] & 0xffff) == B_TYPE_POINTER && w[def[pt] + 3] == tu) lane_ptr = pt; }
    if (!nb || !tu || !lane_ptr || !first_fn) { free(def); free(is_true); return n; }
    // what each ballot's value reaches (bit k for ballot k): D its bits, C a bit count of them, through variables, access chains and bit casts
    uint32_t *D = calloc(bound, 4), *C = calloc(bound, 4), msb = 0, atom = 0, atom_used = 0;
    for (uint32_t k = 0; k < nb; k++) D[bres[k]] |= 1u << k;
    for (int pass = 0, changed = 1; changed && pass < 32; pass++) {
        changed = 0; atom = 0;
        #define FLOW(dst, d, c) do { uint32_t d_ = (d), c_ = (c); if ((D[dst] | d_) != D[dst] || (C[dst] | c_) != C[dst]) { D[dst] |= d_; C[dst] |= c_; changed = 1; } } while (0)
        for (size_t i = 5; i < n; i += w[i] >> 16) {
            uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
            if (op == B_STORE && wc >= 3 && w[i + 1] < bound && w[i + 2] < bound) FLOW(w[i + 1], D[w[i + 2]], C[w[i + 2]]);
            else if ((op == B_LOAD || op == B_ACCESS_CHAIN || op == B_IN_BOUNDS_ACCESS_CHAIN || op == B_COMPOSITE_EXTRACT || op == B_COPY_OBJECT || op == B_BITCAST)
                     && wc >= 4 && w[i + 2] < bound && w[i + 3] < bound) FLOW(w[i + 2], D[w[i + 3]], C[w[i + 3]]);
            else if (op == B_AND && wc == 5 && w[i + 2] < bound && w[i + 3] < bound && w[i + 4] < bound) FLOW(w[i + 2], D[w[i + 3]] | D[w[i + 4]], C[w[i + 3]] | C[w[i + 4]]);
            else if (op == B_BIT_COUNT && wc == 4 && w[i + 2] < bound && w[i + 3] < bound) FLOW(w[i + 2], 0, D[w[i + 3]] | C[w[i + 3]]);
            else if (op == B_EXT_INST && wc == 6 && (w[i + 4] == B_FIND_UMSB || w[i + 4] == B_FIND_SMSB) && w[i + 5] < bound) msb |= D[w[i + 5]];
            else if (op == B_ATOMIC_IADD && wc == 7 && w[i + 6] < bound && C[w[i + 6]]) {
                atom |= C[w[i + 6]];
                // its result read anywhere (beyond a store into a variable nothing else names) keeps those ballots as they are
                uint32_t r = w[i + 2], stored = 0;
                for (size_t j = 5; j < n && !(atom_used & C[w[i + 6]]) ; j += w[j] >> 16) {
                    if (j == i) continue;
                    uint32_t jc = w[j] >> 16, jo = w[j] & 0xffff;
                    for (uint32_t a = 1; a < jc; a++) if (w[j + a] == r) {
                        if (jo == B_STORE && a == 2 && !stored) stored = w[j + 1]; else atom_used |= C[w[i + 6]];
                        break;
                    }
                }
                if (stored) for (size_t j = 5; j < n && !(atom_used & C[w[i + 6]]); j += w[j] >> 16) {
                    uint32_t jc = w[j] >> 16, jo = w[j] & 0xffff;
                    if (jo == B_NAME || (jo == B_VARIABLE && w[j + 2] == stored) || (jo == B_STORE && w[j + 1] == stored)) continue;
                    for (uint32_t a = 1; a < jc; a++) if (w[j + a] == stored) { atom_used |= C[w[i + 6]]; break; }
                }
            }
        }
        #undef FLOW
    }
    uint32_t ok = msb & atom & ~atom_used, vt = 0;
    for (uint32_t k = 0; k < nb; k++) if (ok >> k & 1) {   // the ballot's type: a vector of 4 uints
        vt = w[bat[k] + 1];
        if (!(vt < bound && def[vt] && (w[def[vt]] & 0xffff) == B_TYPE_VECTOR && w[def[vt] + 2] == tu && w[def[vt] + 3] == 4)) ok &= ~(1u << k);
    }
    free(D); free(C); free(is_true);
    if (!ok) { free(def); return n; }
    // the rewrite: the constants 0 and 1 when missing (before the first function), each ballot → this lane's bit in .x
    wbuf o = {0};
    wput(&o, w, 5);
    for (size_t i = 5; i < n; ) {
        uint32_t wc = w[i] >> 16;
        if (i == first_fn) {
            if (!c0) { c0 = bound++; uint32_t c[4] = {4u << 16 | B_CONSTANT, tu, c0, 0}; wput(&o, c, 4); }
            if (!c1) { c1 = bound++; uint32_t c[4] = {4u << 16 | B_CONSTANT, tu, c1, 1}; wput(&o, c, 4); }
        }
        int k = -1;
        for (uint32_t b = 0; b < nb; b++) if (bat[b] == i && (ok >> b & 1)) k = (int)b;
        if (k < 0) { wput(&o, w + i, wc); i += wc; continue; }
        uint32_t lid = bound++, bit = bound++;
        uint32_t ld[4] = {4u << 16 | B_LOAD, tu, lid, lane_var}, sh[5] = {5u << 16 | B_SHL, tu, bit, c1, lid},
                 cc[7] = {7u << 16 | B_COMPOSITE_CONSTRUCT, w[i + 1], w[i + 2], bit, c0, c0, c0};
        wput(&o, ld, 4); wput(&o, sh, 5); wput(&o, cc, 7);
        (*rewritten)++;
        i += wc;
    }
    o.w[3] = bound;
    free(def); free(w);
    *pw = o.w;
    return o.n;
}

// A component read past the end of a vector (OpCompositeExtract index >= its size) becomes a 0 of the result type (a6, 2026-12-03). The translator gives a
// texture it has no type for in the answer table 2D ("texture handle 8 ... has no type in the answer table, using 2D"); a shader that then takes the layer or
// depth coordinate reads .z of a 2-vector. spirv-val: "Vector access is out of bounds"; 178 of Splatoon's and 75 of Ocarina's published shaders, none in the
// five other games. NVIDIA's compiler shrugs; RADV crashed inside pipeline creation (Splatoon on the Radeon 890M). Such a read becomes 0 of its type, except
// a read of a size query's result (OpImageQuerySize / OpImageQuerySizeLod: every one of the 256 bad reads, 2026-12-04): 1, what the GPU returns as the depth / layer
// count of a 2D texture (mkw-recomp's TXQ pads a 2D size with 1). The textures these shaders query were 2D where seen bound (NXRT_VK_TYPELOG, a6-plan.md);
// NXRT_VK_OOB_ONE=0: 0 there too (runtime 8b73c48b). The new word count (*pw replaced) and *fixed reads; n when nothing changed
size_t vkspv_fix_oob_extract(uint32_t **pw, size_t n, int *fixed) {
    enum { X_TYPE_FIRST = 19, X_TYPE_LAST = 39, X_TYPE_VECTOR = 23, X_CONSTANT_FIRST = 41, X_CONSTANT_LAST = 52, X_CONSTANT_NULL = 46, X_FUNCTION = 54,
           X_VARIABLE = 59, X_COMPOSITE_EXTRACT = 81, X_COPY_OBJECT = 83, X_CONSTANT = 43, X_QUERY_SIZE_LOD = 103, X_QUERY_SIZE = 104, X_TYPE_INT = 21 };
    static int one = -1; if (one < 0) { const char *e = getenv("NXRT_VK_OOB_ONE"); one = !(e && *e == '0'); }
    uint32_t *w = *pw;
    *fixed = 0;
    if (!spv_ok(w, n)) return n;
    uint32_t bound = w[3];
    size_t first_fn = 0;
    uint32_t *tdef = calloc(bound, sizeof *tdef), *type_of = calloc(bound, sizeof *type_of);
    uint8_t *qsize = calloc(bound, 1);   // ids that are a size query's result
    for (size_t i = 5; i < n; ) {
        uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (!wc || i + wc > n) { free(tdef); free(type_of); free(qsize); return n; }
        if (op >= X_TYPE_FIRST && op <= X_TYPE_LAST && wc >= 2 && w[i + 1] < bound) tdef[w[i + 1]] = (uint32_t)i;
        if (op == X_FUNCTION && !first_fn) first_fn = i;
        if ((op == X_QUERY_SIZE_LOD || op == X_QUERY_SIZE) && wc >= 4 && w[i + 2] < bound) qsize[w[i + 2]] = 1;
        // result type + result id: constants and variables, and every instruction inside a function whose first operand is a type (no other
        // instruction there names a type first: stores, branches, barriers, image writes all start with a value or a label)
        if (wc >= 3 && w[i + 1] < bound && tdef[w[i + 1]] && w[i + 2] < bound &&
            ((op >= X_CONSTANT_FIRST && op <= X_CONSTANT_LAST) || op == X_VARIABLE || first_fn)) type_of[w[i + 2]] = w[i + 1];
        i += wc;
    }
    int nbad = 0;
    for (size_t i = first_fn ? first_fn : n; i < n; i += w[i] >> 16) {
        if ((w[i] & 0xffff) != X_COMPOSITE_EXTRACT || (w[i] >> 16) != 5 || w[i + 3] >= bound) continue;
        uint32_t ct = type_of[w[i + 3]];
        if (ct && tdef[ct] && (w[tdef[ct]] & 0xffff) == X_TYPE_VECTOR && w[i + 4] >= w[tdef[ct] + 3]) nbad++;
    }
    if (!nbad || !first_fn) { free(tdef); free(type_of); free(qsize); return n; }
    // one OpConstantNull per result type (one OpConstant 1 per 32-bit integer type read from a size query), before the first function; each bad extract an
    // OpCopyObject of it (same result id, so nothing else moves)
    uint32_t obound = bound;
    uint32_t *null_of = calloc(obound, sizeof *null_of), *one_of = calloc(obound, sizeof *one_of);
    #define IS_ONE(i) (one && qsize[w[(i) + 3]] && w[(i) + 1] < obound && tdef[w[(i) + 1]] && (w[tdef[w[(i) + 1]]] & 0xffff) == X_TYPE_INT && w[tdef[w[(i) + 1]] + 2] == 32)
    for (size_t i = first_fn; i < n; i += w[i] >> 16) {
        if ((w[i] & 0xffff) != X_COMPOSITE_EXTRACT || (w[i] >> 16) != 5 || w[i + 3] >= obound) continue;
        uint32_t ct = type_of[w[i + 3]];
        if (!(ct && tdef[ct] && (w[tdef[ct]] & 0xffff) == X_TYPE_VECTOR && w[i + 4] >= w[tdef[ct] + 3] && w[i + 1] < obound)) continue;
        if (IS_ONE(i)) { if (!one_of[w[i + 1]]) one_of[w[i + 1]] = bound++; }
        else if (!null_of[w[i + 1]]) null_of[w[i + 1]] = bound++;
    }
    wbuf o = {0};
    wput(&o, w, 5);
    for (size_t i = 5; i < n; ) {
        uint32_t wc = w[i] >> 16;
        if (i == first_fn)
            for (uint32_t t = 0; t < obound; t++) {
                if (null_of[t]) { uint32_t c[3] = {3u << 16 | X_CONSTANT_NULL, t, null_of[t]}; wput(&o, c, 3); }
                if (one_of[t]) { uint32_t c[4] = {4u << 16 | X_CONSTANT, t, one_of[t], 1}; wput(&o, c, 4); } }
        if ((w[i] & 0xffff) == X_COMPOSITE_EXTRACT && wc == 5 && w[i + 3] < obound) {
            uint32_t ct = type_of[w[i + 3]];
            if (ct && tdef[ct] && (w[tdef[ct]] & 0xffff) == X_TYPE_VECTOR && w[i + 4] >= w[tdef[ct] + 3]) {
                uint32_t c[4] = {4u << 16 | X_COPY_OBJECT, w[i + 1], w[i + 2], IS_ONE(i) ? one_of[w[i + 1]] : null_of[w[i + 1]]}; wput(&o, c, 4); (*fixed)++; i += wc; continue; }
        }
        wput(&o, w + i, wc); i += wc;
    }
    o.w[3] = bound;
    #undef IS_ONE
    free(tdef); free(type_of); free(null_of); free(one_of); free(qsize); free(w);
    *pw = o.w;
    return o.n;
}

// a6 2026-12-04: a device without maintenance8 may not take the Offset image operand (a computed offset) on anything but a gather
// (VUID-RuntimeSpirv-Offset-10213: 3 of Splatoon's pixel shaders sample with one, as Maxwell's TEX takes its offset from registers). There the
// operand is dropped, Lichii's way (emit_spirv_image.cpp ImageSampleOffsetAllowed = false): the sample lands at the coordinate without the
// offset, a texel or so off, instead of an invalid module. In place; *dropped counts; the new word count
size_t vkspv_strip_dyn_offset(uint32_t *w, size_t n, int *dropped) {
    *dropped = 0;
    if (!spv_ok(w, n)) return n;
    size_t o = 5;
    for (size_t i = 5; i < n; ) {
        uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (!wc || i + wc > n) return n;   // malformed: left alone (the caller keeps n)
        // the image operand mask's word: sample / fetch / read at +5, the depth-compare samples at +6 (after Dref)
        uint32_t mp = (op >= 87 && op <= 88) || (op >= 91 && op <= 92) || op == 95 || op == 98 ? 5 : (op >= 89 && op <= 90) || (op >= 93 && op <= 94) ? 6 : 0;
        if (mp && wc > mp && (w[i + mp] & 0x10)) {
            uint32_t m = w[i + mp], at = mp + 1 + (m & 0x1 ? 1 : 0) + (m & 0x2 ? 1 : 0) + (m & 0x4 ? 2 : 0) + (m & 0x8 ? 1 : 0);   // Bias, Lod, Grad (2), ConstOffset
            if (at < wc) {
                memmove(w + o, w + i, at * 4); memmove(w + o + at, w + i + at + 1, (wc - at - 1) * 4);
                w[o] = (wc - 1) << 16 | op; w[o + mp] &= ~0x10u; o += wc - 1; i += wc; (*dropped)++; continue;
            }
        }
        if (o != i) memmove(w + o, w + i, wc * 4);
        o += wc; i += wc;
    }
    return o;
}

int vkspv_image_of(const uint32_t *w, size_t n, uint32_t binding, vkspv_img *o) {
    memset(o, 0, sizeof *o); o->binding = binding;
    if (!spv_ok(w, n)) return -1;
    uint32_t bound = w[3], var = 0;
    for (size_t i = 5; i < n; ) {   // the variable decorated with this binding
        uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (!wc || i + wc > n) return -1;
        if (op == OP_DECORATE && wc >= 4 && w[i + 2] == DEC_BINDING && w[i + 3] == binding) { var = w[i + 1]; break; }
        i += wc;
    }
    if (!var || var >= bound) return -1;
    // types by id: what each defines (opcode, operands' offset)
    uint32_t *def = calloc(bound, sizeof *def);   // index of the defining instruction
    for (size_t i = 5; i < n; ) {
        uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (!wc || i + wc > n) break;
        uint32_t res = 0;
        if (op >= OP_TYPE_INT && op <= OP_TYPE_POINTER && wc >= 2) res = w[i + 1];
        else if (op == OP_VARIABLE && wc >= 3) res = w[i + 2];
        if (res && res < bound) def[res] = (uint32_t)i;
        i += wc;
    }
    int rc = -1;
    uint32_t vi = def[var];
    if (vi && (w[vi] & 0xffff) == OP_VARIABLE) {
        uint32_t t = w[vi + 1];
        for (int hop = 0; hop < 8 && t < bound && def[t]; hop++) {
            uint32_t d = def[t], op = w[d] & 0xffff;
            if (op == OP_TYPE_POINTER) t = w[d + 3];
            else if (op == OP_TYPE_ARRAY || op == OP_TYPE_RUNTIME_ARRAY) t = w[d + 2];
            else if (op == OP_TYPE_SAMPLED_IMAGE) t = w[d + 2];
            else if (op == OP_TYPE_IMAGE) {
                o->is_image = 1; o->dim = (uint8_t)w[d + 3]; o->depth = w[d + 4] == 1; o->arrayed = (uint8_t)w[d + 5]; o->ms = (uint8_t)w[d + 6];
                uint32_t st = w[d + 2];
                if (st < bound && def[st]) { uint32_t sd = def[st]; o->ct = (w[sd] & 0xffff) == OP_TYPE_INT ? (w[sd + 3] ? VKS_CT_INT : VKS_CT_UINT) : VKS_CT_FLOAT; }
                break;
            } else break;
        }
        o->found = 1; rc = 0;
        // how the functions sample it: loads of the variable, sampled images made from them, then the sample instructions that read those
        uint32_t ids[64]; int nid = 0; ids[nid++] = var;
        for (size_t i = 5; i < n; ) {
            uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
            if (!wc || i + wc > n) break;
            int in = 0;
            if ((op == 61 /* OpLoad */ || op == 86 /* OpSampledImage */ || op == 100 /* OpImage */ || op == 124 /* OpBitcast */ || op == 83 /* OpCopyObject */) && wc >= 4)
                for (int k = 0; k < nid; k++) in |= w[i + 3] == ids[k];
            if (in && nid < 64) ids[nid++] = w[i + 2];
            if (wc >= 4) {
                int dref = op == 89 || op == 90 || op == 91 || op == 92 || op == 97 || op == 307 || op == 308 || op == 311 || op == 312 || op == 316;
                int plain = op == 87 || op == 88 || op == 93 || op == 94 || op == 96 || op == 305 || op == 306 || op == 309 || op == 310 || op == 315;
                if (dref || plain) for (int k = 1; k < nid; k++) if (w[i + 3] == ids[k]) { if (dref) o->dref = 1; else o->plain = 1; }
            }
            i += wc;
        }
    }
    free(def);
    return rc;
}

static VkImageViewType view_type(uint8_t dim, uint8_t arrayed) {
    switch (dim) {
    case 0: return arrayed ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D;
    case 2: return VK_IMAGE_VIEW_TYPE_3D;
    case 3: return arrayed ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY : VK_IMAGE_VIEW_TYPE_CUBE;
    default: return arrayed ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;   // 2D, rect
    }
}

// ---------- Uniform array indexes held to the array (NXRT_VK_UBO_CLAMP) ----------
// An access chain into a uniform block's array with an index computed at run time gets UMin(index, length - 1) in front of it. The translator reads every
// constant buffer as a 4,096-entry vec4 array (64 KB) at an address it computes; past the array is past the whole 64 KB block, where robust buffer access
// gives no promise. Returns a new module, or NULL when nothing needed it.
// Out-of-bounds texel fetches answer zero, as the console's GPU (and NVIDIA's: Longshot measured an RTX 3090 with robustness off, every texture type,
// past each edge, past the last level and the last sample) answers them. Vulkan leaves them undefined without robustImageAccess; on AMD Splatoon's
// exposure pass read past an image and came out twice as bright (NVIDIA 0.496, Radeon 890M 0.987), and Longshot saw a pale box at the screen's edges
// from Ocarina's fog (Longshot fetch_bounds, emit_spirv_image.cpp FetchInBounds). Each OpImageFetch (and with reads, OpImageRead of a storage image) of
// a 1D / 2D / 3D / Rect / Buffer image, arrayed or not, with a Lod, a Sample or neither becomes:
//   [lod]    lv = QueryLevels img; lok = lod <u lv; lod' = lok ? lod : 0; size = QuerySizeLod img lod'
//   [sample] size = QuerySize img; sok = s <u QuerySamples img; s' = sok ? s : 0
//   in = coord <u size (per component: a negative one is past the end too); coord' = in ? coord : 0; ok = all(in) [&& lok / sok]
//   texel = Fetch img coord' [lod' / s']; result = ok ? texel : 0           (the original result id, so its uses stay)
// so the fetch itself stays inside the image too. A fetch it cannot type (an offset operand, a coordinate that is not a 32-bit integer of the image's
// size, a sampled image without a Lod) is left as it was and counted in *skipped. Returns a new module (caller frees) or NULL when nothing was changed.
static uint32_t *spv_fetch_bounds(const uint32_t *w, size_t n, int reads, size_t *out_n, int *count, int *skipped) {
    *count = 0; *skipped = 0; if (n < 5) return NULL;
    uint32_t bound = w[3]; if (bound > (1u << 22)) return NULL;
    int any = 0; for (size_t i = 5; i < n; ) { uint32_t wc = w[i] >> 16, op = w[i] & 0xffff; if (!wc || i + wc > n) return NULL;
        if (op == 95 || (reads && op == 98)) { any = 1; break; } i += wc; }
    if (!any) return NULL;
    // per id: its type (constants, variables, function-body values), and for type ids what they are
    uint32_t *ty = calloc(bound, 4), *def = calloc(bound, 4); uint8_t *ist = calloc(bound, 1);
    if (!ty || !def || !ist) { free(ty); free(def); free(ist); return NULL; }
    uint32_t tbool = 0, bvec[5] = {0};   // bool, bool vectors by size
    size_t first_fn = 0, cap_end = 0; int has_iq = 0;
    for (size_t i = 5; i < n; ) { uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (op == 17 && wc >= 2) { cap_end = i + wc; if (w[i + 1] == 50) has_iq = 1; }
        else if (op >= 19 && op <= 39 && wc >= 2 && w[i + 1] < bound) { ist[w[i + 1]] = 1; def[w[i + 1]] = (uint32_t)i;   // OpTypeVoid .. OpTypeForwardPointer
            if (op == 20) tbool = w[i + 1];
            if (op == 23 && wc >= 4 && w[i + 2] < bound && w[i + 3] <= 4 && w[i + 2] == tbool && tbool) bvec[w[i + 3]] = w[i + 1]; }
        else if (op == 54 && !first_fn) first_fn = i;
        if (wc >= 3 && w[i + 1] < bound && ist[w[i + 1]] && w[i + 2] < bound && (op == 1 || (op >= 41 && op <= 52) || op == 59 || (first_fn && i > first_fn)))
            ty[w[i + 2]] = w[i + 1];   // (type, result): OpUndef, constants, OpVariable and every value instruction in a function body
        i += wc; }
    // t: a 32-bit integer type (either signedness) of `comps` components (1: a scalar)
    #define FB_I32(t, comps) ((t) && (t) < bound && def[t] && ((comps) == 1 ? (w[def[t]] & 0xffff) == 21 && w[def[t] + 2] == 32 \
        : (w[def[t]] & 0xffff) == 23 && w[def[t] + 3] == (uint32_t)(comps) && w[def[t] + 2] < bound && def[w[def[t] + 2]] && (w[def[w[def[t] + 2]]] & 0xffff) == 21 && w[def[w[def[t] + 2]] + 2] == 32))
    uint32_t nb = bound;   // next new id
    // the types and constants the checks need, made on demand and emitted before the first function
    uint32_t add[256]; int na = 0, ok_all = 1;
    #define FB_NEWTYPE(var, ...) do { if (!(var)) { uint32_t t_[] = {__VA_ARGS__}; if (na + (int)(sizeof t_ / 4) > 256) { ok_all = 0; break; } (var) = nb++; t_[1] = (var); memcpy(add + na, t_, sizeof t_); na += (int)(sizeof t_ / 4); } } while (0)
    uint32_t nulls_t[32], nulls_c[32]; int nn = 0;
    #define FB_NULL(out, t) do { (out) = 0; for (int q_ = 0; q_ < nn; q_++) if (nulls_t[q_] == (t)) (out) = nulls_c[q_]; \
        if (!(out) && nn < 32 && na + 3 <= 256) { (out) = nb++; add[na++] = 46u | 3u << 16; add[na++] = (t); add[na++] = (out); nulls_t[nn] = (t); nulls_c[nn++] = (out); } \
        if (!(out)) ok_all = 0; } while (0)
    // sites first, so the module can be sized
    typedef struct { size_t at; uint32_t lv, lok, l2, sz, sq, sok, s2, in, c2, ok, ok2, f, okv; uint32_t nT, nC, nX, nbool_in; } fb_site;
    size_t cap = 0; int ns = 0; fb_site *S = NULL;
    for (size_t i = first_fn ? first_fn : n; i < n; ) { uint32_t wc = w[i] >> 16, op = w[i] & 0xffff; if (!wc || i + wc > n) break;
        if ((op == 95 || (reads && op == 98)) && wc >= 5 && w[i + 3] < bound && w[i + 4] < bound) {
            uint32_t T = w[i + 1], img = w[i + 3], c = w[i + 4], mask = wc >= 6 ? w[i + 5] : 0, x = 0;
            uint32_t it = ty[img], ct = ty[c]; int good = it && it < bound && def[it] && (w[def[it]] & 0xffff) == 25;
            uint32_t dim = good ? w[def[it] + 3] : 9, arr = good ? w[def[it] + 5] : 0, ms = good ? w[def[it] + 6] : 0, sampled = good ? w[def[it] + 7] : 0;
            int dims = dim == 0 || dim == 5 ? 1 : dim == 1 || dim == 4 ? 2 : dim == 2 ? 3 : 0; if (dims && arr && dim != 2) dims++;
            if (good && (dim == 3 || dim == 6 || !dims || dims > 4)) good = 0;                     // cube, subpass data
            if (good && !FB_I32(ct, dims)) good = 0;                                              // coordinate a 32-bit integer of the image's size
            if (good && (mask & ~0x42u)) good = 0;                                                 // only Lod (2) and Sample (64)
            if (good && mask == 0x42u) good = 0;
            if (good && mask && wc != 7) good = 0;
            if (good && mask) { x = w[i + 6]; if (x >= bound || !FB_I32(ty[x], 1)) good = 0; }   // a 32-bit integer lod / sample
            if (good && mask == 0x40u && !ms) good = 0;
            if (good && !mask && dim != 5 && !ms && sampled != 2) good = 0;                        // a sampled image needs its level for the size
            if (good && mask == 2u && ms) good = 0;
            uint32_t nT = 0; if (good) { uint32_t td = T < bound ? def[T] : 0; if (td && (w[td] & 0xffff) == 23) nT = w[td + 3]; else if (td) nT = 1; if (!nT || nT > 4) good = 0; }
            if (!good) { (*skipped)++; i += wc; continue; }
            if (ns == (int)cap) { cap = cap ? cap * 2 : 16; fb_site *ns_ = realloc(S, cap * sizeof *S); if (!ns_) { ok_all = 0; break; } S = ns_; }
            fb_site *s = &S[ns++]; memset(s, 0, sizeof *s); s->at = i; s->nT = nT; s->nC = (uint32_t)dims; s->nX = mask;
            FB_NEWTYPE(tbool, 20u | 2u << 16, 0);
            if (dims > 1) { FB_NEWTYPE(bvec[dims], 23u | 4u << 16, 0, tbool, (uint32_t)dims); }
            if (nT > 1) { FB_NEWTYPE(bvec[nT], 23u | 4u << 16, 0, tbool, nT); }
            uint32_t z; FB_NULL(z, ct); FB_NULL(z, T); if (mask) FB_NULL(z, ty[x]);
            if (mask == 2) { s->lv = nb++; s->lok = nb++; s->l2 = nb++; }
            s->sz = nb++;
            if (mask == 0x40) { s->sq = nb++; s->sok = nb++; s->s2 = nb++; }
            s->in = nb++; s->c2 = nb++; s->ok = dims > 1 ? nb++ : s->in; s->ok2 = mask ? nb++ : s->ok; s->f = nb++; s->okv = nT > 1 ? nb++ : s->ok2;
            (void)z;
        }
        i += wc; }
    #undef FB_NEWTYPE
    #undef FB_I32
    if (!ns || !ok_all || !first_fn || !cap_end) { free(S); free(ty); free(def); free(ist); return NULL; }
    uint32_t *o = malloc((n + 2 + (size_t)na + (size_t)ns * 64) * 4); if (!o) { free(S); free(ty); free(def); free(ist); return NULL; }
    size_t k = 0, from = 0;
    #define FB_NULLOF(t) ({ uint32_t r_ = 0; for (int q_ = 0; q_ < nn; q_++) if (nulls_t[q_] == (t)) r_ = nulls_c[q_]; r_; })
    memcpy(o, w, cap_end * 4); k = cap_end; from = cap_end;
    if (!has_iq) { o[k++] = 17u | 2u << 16; o[k++] = 50; }                                          // OpCapability ImageQuery
    memcpy(o + k, w + from, (first_fn - from) * 4); k += first_fn - from; from = first_fn;
    memcpy(o + k, add, (size_t)na * 4); k += (size_t)na;                                            // the new types and null constants
    for (int q = 0; q < ns; q++) { fb_site *s = &S[q]; size_t i = s->at; uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        memcpy(o + k, w + from, (i - from) * 4); k += i - from; from = i + wc;
        uint32_t T = w[i + 1], r = w[i + 2], img = w[i + 3], c = w[i + 4], ct = ty[c], x = s->nX ? w[i + 6] : 0, it32 = x ? ty[x] : 0;
        uint32_t bin = s->nC > 1 ? bvec[s->nC] : tbool, lodv = 0, extra = 0;
        if (s->nX == 2) {
            o[k++] = 106u | 4u << 16; o[k++] = it32; o[k++] = s->lv; o[k++] = img;                                   // OpImageQueryLevels
            o[k++] = 176u | 5u << 16; o[k++] = tbool; o[k++] = s->lok; o[k++] = x; o[k++] = s->lv;                   // OpULessThan
            o[k++] = 169u | 6u << 16; o[k++] = it32; o[k++] = s->l2; o[k++] = s->lok; o[k++] = x; o[k++] = FB_NULLOF(it32);
            o[k++] = 103u | 5u << 16; o[k++] = ct; o[k++] = s->sz; o[k++] = img; o[k++] = s->l2;                    // OpImageQuerySizeLod
            lodv = s->l2; extra = s->lok;
        } else {
            o[k++] = 104u | 4u << 16; o[k++] = ct; o[k++] = s->sz; o[k++] = img;                                     // OpImageQuerySize
            if (s->nX == 0x40) {
                o[k++] = 107u | 4u << 16; o[k++] = it32; o[k++] = s->sq; o[k++] = img;                               // OpImageQuerySamples
                o[k++] = 176u | 5u << 16; o[k++] = tbool; o[k++] = s->sok; o[k++] = x; o[k++] = s->sq;
                o[k++] = 169u | 6u << 16; o[k++] = it32; o[k++] = s->s2; o[k++] = s->sok; o[k++] = x; o[k++] = FB_NULLOF(it32);
                lodv = s->s2; extra = s->sok; } }
        o[k++] = 176u | 5u << 16; o[k++] = bin; o[k++] = s->in; o[k++] = c; o[k++] = s->sz;                          // in = coord <u size
        o[k++] = 169u | 6u << 16; o[k++] = ct; o[k++] = s->c2; o[k++] = s->in; o[k++] = c; o[k++] = FB_NULLOF(ct);
        if (s->nC > 1) { o[k++] = 155u | 4u << 16; o[k++] = tbool; o[k++] = s->ok; o[k++] = s->in; }                 // OpAll
        if (extra) { o[k++] = 167u | 5u << 16; o[k++] = tbool; o[k++] = s->ok2; o[k++] = s->ok; o[k++] = extra; }    // OpLogicalAnd
        o[k++] = op | (s->nX ? 7u : 5u) << 16; o[k++] = T; o[k++] = s->f; o[k++] = img; o[k++] = s->c2;              // the fetch, inside the image
        if (s->nX) { o[k++] = s->nX; o[k++] = lodv; }
        if (s->nT > 1) { o[k++] = 80u | (3u + s->nT) << 16; o[k++] = bvec[s->nT]; o[k++] = s->okv; for (uint32_t m = 0; m < s->nT; m++) o[k++] = s->ok2; }   // SPIR-V 1.3: a vector condition
        o[k++] = 169u | 6u << 16; o[k++] = T; o[k++] = r; o[k++] = s->okv; o[k++] = s->f; o[k++] = FB_NULLOF(T);
    }
    #undef FB_NULLOF
    #undef FB_NULL
    memcpy(o + k, w + from, (n - from) * 4); k += n - from;
    o[3] = nb; *out_n = k; *count = ns;
    free(S); free(ty); free(def); free(ist);
    return o;
}

// Storage buffers of a shader with compare-and-swap loops get Coherent and Volatile. The translator turns the Switch GPU's float atomic add into
// "load, add, OpAtomicCompareExchange, retry if another thread got there first". The reload is a plain load: on NVIDIA it may be served by the SM's
// L1, which does not see other SMs' atomics, so a contended loop can spin on a stale value until the translator's loop guard (1,048,576 tries) lets
// it go without adding. Ocarina of Time sums its scene samples this way (cs 6e28359aa3558f61, the CPU makes the exposure from the sums): lost adds
// gave small sums, a high exposure and a white, washed out picture. Returns a new module (caller frees) or NULL when nothing was changed.
// NXRT_VK_CAS_COHERENT=1: on (off by default: not shown to change anything yet).
static uint32_t *spv_cas_coherent(const uint32_t *w, size_t n, size_t *out_n, int *count) {
    *count = 0; if (n < 5) return NULL;
    int cas = 0; for (size_t i = 5; i < n; ) { uint32_t wc = w[i] >> 16, op = w[i] & 0xffff; if (!wc || i + wc > n) return NULL; if (op == 230 /*OpAtomicCompareExchange*/) { cas = 1; break; } i += wc; }
    if (!cas) return NULL;
    // ids: structs decorated BufferBlock (3) or Block (2); pointers to them in Uniform (2) / StorageBuffer (12); variables of those pointers
    enum { MAXID = 1 << 20 }; if (w[3] > MAXID) return NULL;
    uint8_t *k = calloc(w[3] + 1, 1); if (!k) return NULL;   // 1 BufferBlock struct, 2 Block struct, 4 has Coherent, 8 has Volatile
    for (size_t i = 5; i < n; ) { uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (op == 71 && wc >= 3 && w[i + 1] <= w[3]) { uint32_t d = w[i + 2]; if (d == 3) k[w[i + 1]] |= 1; else if (d == 2) k[w[i + 1]] |= 2; else if (d == 23) k[w[i + 1]] |= 4; else if (d == 21) k[w[i + 1]] |= 8; }
        i += wc; }
    uint32_t *vars = malloc(sizeof *vars * 256); int nv = 0; size_t last_dec = 0;
    uint8_t *ptr = calloc(w[3] + 1, 1);
    for (size_t i = 5; i < n; ) { uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (op == 71 || op == 72) last_dec = i + wc;
        if (op == 32 && wc >= 4 && w[i + 1] <= w[3] && w[i + 3] <= w[3]) {   // OpTypePointer result, storage class, type
            uint32_t sc = w[i + 2], t = w[i + 3]; if ((sc == 2 && (k[t] & 1)) || (sc == 12 && (k[t] & 3))) ptr[w[i + 1]] = 1; }
        if (op == 59 && wc >= 4 && w[i + 1] <= w[3] && w[i + 2] <= w[3] && ptr[w[i + 1]] && nv < 256) vars[nv++] = w[i + 2];   // OpVariable type, result
        i += wc; }
    size_t add = 0; for (int v = 0; v < nv; v++) add += ((k[vars[v]] & 4) ? 0 : 3) + ((k[vars[v]] & 8) ? 0 : 3);
    if (!add || !last_dec) { free(k); free(ptr); free(vars); return NULL; }
    uint32_t *o = malloc((n + add) * 4); if (!o) { free(k); free(ptr); free(vars); return NULL; }
    memcpy(o, w, last_dec * 4); size_t m = last_dec;
    for (int v = 0; v < nv; v++) {
        if (!(k[vars[v]] & 4)) { o[m++] = 3u << 16 | 71; o[m++] = vars[v]; o[m++] = 23; }
        if (!(k[vars[v]] & 8)) { o[m++] = 3u << 16 | 71; o[m++] = vars[v]; o[m++] = 21; }
    }
    memcpy(o + m, w + last_dec, (n - last_dec) * 4); m += n - last_dec;
    *out_n = m; *count = nv; free(k); free(ptr); free(vars); return o;
}
uint32_t *vkspv_clamp_ubo(const uint32_t *w, size_t n, size_t *out_n, int *count) {
    *count = 0;
    if (!spv_ok(w, n)) return NULL;
    uint32_t bound = w[3];
    uint32_t *ty = calloc(bound, 4), *a1 = calloc(bound, 4), *a2 = calloc(bound, 4);   // per id: opcode that made it (types, constants, variables), and two operands
    uint32_t **members = calloc(bound, sizeof *members), *rt = NULL;
    uint32_t glsl = 0; size_t first_fn = 0, imp_at = 0;
    if (!ty || !a1 || !a2 || !members) { free(ty); free(a1); free(a2); free(members); return NULL; }
    for (size_t i = 5; i < n;) {
        uint32_t op = w[i] & 0xffff, wc = w[i] >> 16; if (!wc || i + wc > n) goto bad;
        if (op == 11 && wc >= 3 && !memcmp(&w[i + 2], "GLSL.std.450", 12)) glsl = w[i + 1];
        if (op == 10 || op == 17) imp_at = i + wc;   // after the capabilities and extensions: where an import would go
        if (op == 11) imp_at = i + wc;
        if (op == 54 && !first_fn) first_fn = i;
        if (!first_fn) {
            uint32_t r = 0;
            if (op == 21 || op == 28 || op == 30 || op == 32) r = w[i + 1];        // int, array, struct, pointer: result id first
            else if (op == 43 || op == 59) r = w[i + 2];                             // constant, variable: type first
            if (r && r < bound) {
                ty[r] = op;
                if (op == 21) { a1[r] = w[i + 2]; a2[r] = w[i + 3]; }                // width, signedness
                if (op == 28) { a1[r] = w[i + 2]; a2[r] = w[i + 3]; }                // element, length id
                if (op == 32) { a1[r] = w[i + 2]; a2[r] = w[i + 3]; }                // storage class, pointee
                if (op == 43) { a1[r] = w[i + 1]; a2[r] = w[i + 3]; }                // type, value (low word)
                if (op == 59) { a1[r] = w[i + 1]; a2[r] = w[i + 3]; }                // pointer type, storage class
                if (op == 30) { members[r] = calloc(wc, 4); if (members[r]) { members[r][0] = wc - 2; memcpy(members[r] + 1, &w[i + 2], (wc - 2) * 4); } }
            }
        }
        i += wc;
    }
    if (!first_fn) goto bad;
    // the type of each value made in the functions: (type, result) instructions, the first one naming an id (definitions come before their uses)
    rt = calloc(bound, 4); if (!rt) goto bad;
    for (size_t i = first_fn; i < n;) {
        uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
        if (wc >= 3 && op != 62 && op != 246 && op != 247 && op != 250 && op != 251 && op != 8 && op != 248 && w[i + 2] < bound && !rt[w[i + 2]]) rt[w[i + 2]] = w[i + 1];
        i += wc;
    }
    // new constants (index type, length - 1), made once each; new ids from the bound
    enum { NK = 64 }; uint32_t kt[NK], kv[NK], kid[NK]; int nk = 0;
    size_t cap = n + n / 2 + 64, k = 0; uint32_t *o = malloc(cap * 4); if (!o) goto bad;
    uint32_t nb = bound; int need_imp = !glsl; if (need_imp) glsl = nb++;
    // first pass over the functions: count, to size the output and make the constants
    for (int pass = 0; pass < 2; pass++) {
        k = 0;
        if (pass) {
            memcpy(o, w, 20); k = 5;
            for (size_t i = 5; i < first_fn;) {
                uint32_t wc = w[i] >> 16;
                if (need_imp && i == imp_at) { o[k++] = (6u << 16) | 11; o[k++] = glsl; memcpy(&o[k], "GLSL.std.450\0\0\0\0", 16); k += 4; }
                memcpy(&o[k], &w[i], wc * 4); k += wc; i += wc;
            }
            for (int c = 0; c < nk; c++) { o[k++] = (4u << 16) | 43; o[k++] = kt[c]; o[k++] = kid[c]; o[k++] = kv[c]; }
        }
        for (size_t i = first_fn; i < n;) {
            uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
            size_t at = k;
            if (pass) { memcpy(&o[k], &w[i], wc * 4); k += wc; }
            if ((op == 65 || op == 66) && wc > 4) {   // OpAccessChain, OpInBoundsAccessChain
                uint32_t base = w[i + 3];
                if (base < bound && ty[base] == 59 && a2[base] == 2 /* Uniform */ && a1[base] < bound && ty[a1[base]] == 32) {
                    uint32_t cur = a2[a1[base]];   // the block's type
                    for (uint32_t j = 4; j < wc && cur < bound; j++) {
                        uint32_t idx = w[i + j];
                        if (ty[cur] == 30) {   // struct: a constant member index
                            if (idx >= bound || ty[idx] != 43 || !members[cur] || a2[idx] >= members[cur][0]) { cur = 0; break; }
                            cur = members[cur][1 + a2[idx]]; continue; }
                        if (ty[cur] != 28) break;
                        uint32_t len = a2[cur] < bound && ty[a2[cur]] == 43 ? a2[a2[cur]] : 0;
                        if (len && idx < bound && ty[idx] != 43) {   // computed at run time
                            uint32_t it = rt[idx];   // the index's type
                            if (it && it < bound && ty[it] == 21 && a1[it] == 32) {
                                int c = 0; while (c < nk && !(kt[c] == it && kv[c] == len - 1)) c++;
                                if (c == nk && nk < NK) { kt[nk] = it; kv[nk] = len - 1; kid[nk] = nb++; nk++; }
                                if (c < nk) {
                                    if (!pass) (*count)++;
                                    else {   // UMin before the chain, the chain reads its result
                                        uint32_t t = nb++;
                                        memmove(&o[at + 7], &o[at], wc * 4);
                                        o[at] = (7u << 16) | 12; o[at + 1] = it; o[at + 2] = t; o[at + 3] = glsl; o[at + 4] = 38 /* GLSL.std.450 UMin: a negative index clamps too */; o[at + 5] = idx; o[at + 6] = kid[c];
                                        k += 7; at += 7; o[at + j] = t;
                                        if (k + 64 > cap) { cap *= 2; uint32_t *no = realloc(o, cap * 4); if (!no) { free(o); goto bad; } o = no; }
                                    }
                                }
                            }
                        }
                        cur = a1[cur];
                    }
                }
            }
            if (pass && k + 64 > cap) { cap *= 2; uint32_t *no = realloc(o, cap * 4); if (!no) { free(o); goto bad; } o = no; }
            i += wc;
        }
        if (!*count) { free(o); o = NULL; break; }
        if (!pass) { size_t need = n + (size_t)*count * 7 + (size_t)nk * 4 + 16; if (need > cap) { cap = need; uint32_t *no = realloc(o, cap * 4); if (!no) { free(o); goto bad; } o = no; } }
    }
    if (o) { o[3] = nb; *out_n = k; }
    for (uint32_t i = 0; i < bound; i++) free(members[i]);
    free(ty); free(a1); free(a2); free(members); free(rt);
    return o;
bad:
    if (members) for (uint32_t i = 0; i < bound; i++) free(members[i]);
    free(ty); free(a1); free(a2); free(members); free(rt); *count = 0;
    return NULL;
}

// ---------- Vertex input retyping (vksh_vin_variant) ----------
enum { OP_TYPE_VECTOR = 23, OP_ACCESS_CHAIN = 65, OP_IN_BOUNDS_ACCESS_CHAIN = 66, OP_LOAD = 61, OP_BITCAST = 124, DEC_LOCATION = 30, SC_INPUT = 1 };
uint32_t *vkspv_retype_inputs(const uint32_t *w, size_t n, uint32_t mask, const uint8_t ct[32], size_t *out_n) {
    if (!spv_ok(w, n) || !mask) return NULL;
    uint32_t bound = w[3];
    // what the module defines: scalar types by class, vectors, input pointers, the input variables by location
    uint32_t *def = calloc(bound, sizeof *def), loc_of_var[32] = {0}, scal[3] = {0}, first_var = 0;
    for (size_t i = 5; i < n; ) {
        uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (!wc || i + wc > n) { free(def); return NULL; }
        if (op == OP_DECORATE && wc >= 4 && w[i + 2] == DEC_LOCATION && w[i + 3] < 32) loc_of_var[w[i + 3]] = w[i + 1];   // the last one wins; inputs are checked below
        uint32_t res = 0;
        if (op >= OP_TYPE_INT && op <= OP_TYPE_POINTER && wc >= 2) res = w[i + 1];
        else if (op == OP_VARIABLE && wc >= 4) { res = w[i + 2]; if (!first_var && w[i + 3] != 7) first_var = (uint32_t)i; }
        if (res && res < bound) def[res] = (uint32_t)i;
        if (op == OP_TYPE_INT && wc == 4 && w[i + 2] == 32) scal[w[i + 3] ? VKS_CT_INT : VKS_CT_UINT] = w[i + 1];
        if (op == OP_TYPE_FLOAT && wc == 3 && w[i + 2] == 32) scal[VKS_CT_FLOAT] = w[i + 1];
        i += wc;
    }
    // the input variables to retype (their Location decorations may sit on outputs too: only Input variables count)
    uint32_t var_of[32] = {0}, var_ct[32];
    for (int l = 0; l < 32; l++) {
        if (!(mask >> l & 1)) continue;
        uint32_t v = 0;
        for (size_t i = 5; i < n; i += w[i] >> 16) if ((w[i] & 0xffff) == OP_DECORATE && (w[i] >> 16) >= 4 && w[i + 2] == DEC_LOCATION && w[i + 3] == (uint32_t)l) {
            uint32_t c = w[i + 1]; if (c < bound && def[c] && (w[def[c]] & 0xffff) == OP_VARIABLE && w[def[c] + 3] == SC_INPUT) v = c; }
        if (v) { var_of[l] = v; var_ct[l] = ct[l]; }
    }
    (void)loc_of_var;
    // the new types go right before the first variable retyped; the existing types they name must be defined before that
    first_var = 0;
    for (int l = 0; l < 32; l++) if (var_of[l] && (!first_var || def[var_of[l]] < first_var)) first_var = def[var_of[l]];
    if (!first_var) { free(def); return NULL; }
    for (int k = 0; k < 3; k++) if (scal[k] && def[scal[k]] > first_var) { free(def); return NULL; }
    // new types, placed before the first global variable: the scalars of each class, vectors of them, input pointers to both
    wbuf types = {0}; uint32_t vec_of[3][5] = {{0}}, pv[3][5] = {{0}}, ps[3] = {0};
    for (size_t i = 5; i < n; i += w[i] >> 16) {   // existing vectors and input pointers
        uint32_t op = w[i] & 0xffff;
        for (int k = 0; k < 3; k++) {
            if (op == OP_TYPE_VECTOR && w[i + 2] == scal[k] && w[i + 3] <= 4) vec_of[k][w[i + 3]] = w[i + 1];
            if (op == OP_TYPE_POINTER && w[i + 2] == SC_INPUT && w[i + 3] == scal[k] && scal[k]) ps[k] = w[i + 1];
        }
    }
    for (size_t i = 5; i < n; i += w[i] >> 16) if ((w[i] & 0xffff) == OP_TYPE_POINTER && w[i + 2] == SC_INPUT)
        for (int k = 0; k < 3; k++) for (int c = 2; c <= 4; c++) if (vec_of[k][c] && w[i + 3] == vec_of[k][c]) pv[k][c] = w[i + 1];
    #define NEWT(...) do { uint32_t t_[] = {__VA_ARGS__}; wput(&types, t_, sizeof t_ / 4); } while (0)
    for (int l = 0; l < 32; l++) {
        if (!var_of[l]) continue;
        int k = var_ct[l];
        if (!scal[k]) { scal[k] = bound++; if (k == VKS_CT_FLOAT) NEWT(3u << 16 | OP_TYPE_FLOAT, scal[k], 32); else NEWT(4u << 16 | OP_TYPE_INT, scal[k], 32, k == VKS_CT_INT); }
        if (!ps[k]) { ps[k] = bound++; NEWT(4u << 16 | OP_TYPE_POINTER, ps[k], SC_INPUT, scal[k]); }
        uint32_t pt = w[def[var_of[l]] + 1], pointee = w[def[pt] + 3], pop = w[def[pointee]] & 0xffff, nc = pop == OP_TYPE_VECTOR ? w[def[pointee] + 3] : 1;
        if (nc > 1 && nc <= 4) {
            if (!vec_of[k][nc]) { vec_of[k][nc] = bound++; NEWT(4u << 16 | OP_TYPE_VECTOR, vec_of[k][nc], scal[k], nc); }
            if (!pv[k][nc]) { pv[k][nc] = bound++; NEWT(4u << 16 | OP_TYPE_POINTER, pv[k][nc], SC_INPUT, vec_of[k][nc]); }
        }
    }
    #undef NEWT
    // the rewrite: variables take the new pointer type; access chains into them the scalar pointer; loads through either load the new type and bit-cast
    uint32_t *repl = calloc(bound + 1, sizeof *repl);   // pointer id → class + 1 of what it now points to
    wbuf o = {0};
    wput(&o, w, 5);
    for (size_t i = 5; i < n; ) {
        uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (i == first_var && types.n) wput(&o, types.w, types.n);
        uint32_t x[64]; memcpy(x, w + i, (wc < 64 ? wc : 64) * 4);
        if (wc > 64) { wput(&o, w + i, wc); i += wc; continue; }
        if (op == OP_VARIABLE) {
            for (int l = 0; l < 32; l++) if (var_of[l] && x[2] == var_of[l]) {
                int k = var_ct[l]; uint32_t pointee = w[def[x[1]] + 3], nc = (w[def[pointee]] & 0xffff) == OP_TYPE_VECTOR ? w[def[pointee] + 3] : 1;
                x[1] = nc > 1 ? pv[k][nc] : ps[k]; repl[x[2]] = (uint32_t)k + 1;
            }
            wput(&o, x, wc);
        } else if ((op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN) && x[3] < bound && repl[x[3]]) {
            int k = (int)repl[x[3]] - 1; x[1] = ps[k]; repl[x[2]] = (uint32_t)k + 1;   // one index into a vector: the scalar
            wput(&o, x, wc);
        } else if (op == OP_LOAD && x[3] < bound && repl[x[3]]) {
            int k = (int)repl[x[3]] - 1; uint32_t want = x[1], old = x[2], nid = bound++;
            uint32_t wop = w[def[want]] & 0xffff, nc = wop == OP_TYPE_VECTOR ? w[def[want] + 3] : 1;
            x[1] = nc > 1 ? vec_of[k][nc] : scal[k]; x[2] = nid;
            wput(&o, x, wc);
            uint32_t bc[4] = {4u << 16 | OP_BITCAST, want, old, nid}; wput(&o, bc, 4);
        } else wput(&o, x, wc);
        i += wc;
    }
    o.w[3] = bound;
    free(def); free(repl); free(types.w);
    *out_n = o.n;
    return o.w;
}
// ---------- Default values for outputs nothing writes (vksh_vout_variant) ----------
// A fragment input the previous stage does not write reads (0, 0, 0, 1) on Maxwell (the attribute defaults; Eden's EmitGetAttribute answers the same when
// previous_stage_stores lacks it). Vulkan leaves it undefined: NVIDIA happens to give (0, 0, 0, 1), AMD gives garbage. Splatoon's ground shader 7390c93ec31eaf3e
// multiplies its lighting by input Location 1's w, which its vertex shader c5092faabd9e783f never writes: on the Radeon 890M the ground came out at its clamp
// (1000) on every pixel, the exposure meter saw it and locked at ~18 (NVIDIA 0.35): the whole scene over-bright.
// The generic Input or Output variables of a module by Location: *mask gets their Locations (an array covers its length), and for inputs ct[] / nc[] their
// scalar type (VKS_CT_*) and component count; a Location with a Component decoration, or of a type other than a 32-bit scalar or vector, is left out of
// inputs (outputs still count it as written)
static void spv_interface(const uint32_t *w, size_t n, uint32_t sc, uint32_t *mask, uint8_t ct[32], uint8_t nc[32]) {
    *mask = 0; if (n < 5) return; uint32_t bound = w[3]; if (bound > (1u << 22)) return;
    uint32_t *loc = calloc(bound, 4), *tdef = calloc(bound, 4); uint8_t *skip = calloc(bound, 1), *isvar = calloc(bound, 1);
    uint32_t *cval = calloc(bound, 4);
    if (!loc || !tdef || !skip || !isvar || !cval) goto done;
    for (size_t i = 5; i < n; ) { uint32_t op = w[i] & 0xffff, wc = w[i] >> 16; if (!wc || i + wc > n) goto done;
        if (op == 71 && wc >= 4 && w[i + 1] < bound) { if (w[i + 2] == 30) loc[w[i + 1]] = w[i + 3] + 1; else if (w[i + 2] == 11 || w[i + 2] == 31) skip[w[i + 1]] = 1; }   // Location / BuiltIn, Component
        else if (op >= 19 && op <= 39 && wc >= 2 && w[i + 1] < bound) tdef[w[i + 1]] = (uint32_t)i;
        else if (op == 43 && wc >= 4 && w[i + 2] < bound) cval[w[i + 2]] = w[i + 3];
        else if (op == 59 && wc >= 4 && w[i + 2] < bound && w[i + 3] == sc) isvar[w[i + 2]] = 1;
        else if (op == 54) break;
        i += wc; }
    for (size_t i = 5; i < n; ) { uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
        if (op == 59 && wc >= 4 && w[i + 2] < bound && isvar[w[i + 2]] && loc[w[i + 2]]) {
            uint32_t v = w[i + 2], l = loc[v] - 1, pt = w[i + 1], t = pt < bound && tdef[pt] && (w[tdef[pt]] & 0xffff) == 32 ? w[tdef[pt] + 3] : 0, len = 1;
            if (t < bound && tdef[t] && (w[tdef[t]] & 0xffff) == 28) { uint32_t lc = w[tdef[t] + 3]; len = lc < bound && cval[lc] ? cval[lc] : 1; t = w[tdef[t] + 2]; }   // OpTypeArray
            if (!ct) { for (uint32_t k = 0; k < len && l + k < 32; k++) *mask |= 1u << (l + k); }   // outputs: every Location it covers counts as written
            else if (l < 32 && len == 1 && !skip[v] && t < bound && tdef[t]) {                     // inputs: only plain 32-bit scalars and vectors
                uint32_t td = tdef[t], cnt = 1, st = t; if ((w[td] & 0xffff) == 23) { cnt = w[td + 3]; st = w[td + 2]; }
                uint32_t sd = st < bound ? tdef[st] : 0, k = sd ? w[sd] & 0xffff : 0;
                if (sd && cnt >= 1 && cnt <= 4 && (k == 22 || k == 21) && w[sd + 2] == 32) { *mask |= 1u << l; ct[l] = k == 22 ? VKS_CT_FLOAT : w[sd + 3] ? VKS_CT_INT : VKS_CT_UINT; nc[l] = (uint8_t)cnt; }
            }
        }
        if (op == 54) break;
        i += wc; }
done:
    free(loc); free(tdef); free(skip); free(isvar); free(cval);
}
// The module with a new Output variable at each Location of mask, of type ct[l] x nc[l], given (0, 0, 0, 1) (its first nc[l] components) at the start of the
// entry point's function. New words or NULL
uint32_t *vkspv_add_default_outputs(const uint32_t *w, size_t n, uint32_t mask, const uint8_t ct[32], const uint8_t nc[32], size_t *out_n) {
    if (!mask || n < 5) return NULL;
    uint32_t bound = w[3]; size_t ep = 0, dec_end = 0, glob_end = 0; uint32_t entry = 0;
    uint32_t tsc[3] = {0}, tvec[3][5] = {{0}};   // existing 32-bit float / uint / int scalar types and their vectors
    for (size_t i = 5; i < n; ) { uint32_t op = w[i] & 0xffff, wc = w[i] >> 16; if (!wc || i + wc > n) return NULL;
        if (op == 15 && !ep) { ep = i; entry = w[i + 2]; }
        else if ((op == 71 || op == 72 || op == 73 || op == 74 || op == 332 || op == 5632 || op == 5633) && !glob_end) dec_end = i + wc;
        else if (op == 22 && wc >= 3 && w[i + 2] == 32) tsc[VKS_CT_FLOAT] = w[i + 1];
        else if (op == 21 && wc >= 4 && w[i + 2] == 32) tsc[w[i + 3] ? VKS_CT_INT : VKS_CT_UINT] = w[i + 1];
        else if (op == 23 && wc >= 4 && w[i + 3] <= 4) { for (int k = 0; k < 3; k++) if (tsc[k] && w[i + 2] == tsc[k]) tvec[k][w[i + 3]] = w[i + 1]; }
        else if (op == 54) { glob_end = i; break; }
        i += wc; }
    if (!ep || !dec_end || !glob_end || !entry) return NULL;
    // the entry function's body: past its OpFunction, OpLabel and OpVariables
    size_t body = 0;
    for (size_t i = glob_end; i < n; ) { uint32_t op = w[i] & 0xffff, wc = w[i] >> 16; if (!wc) return NULL;
        if (op == 54 && w[i + 2] == entry) { size_t j = i + wc; while (j < n && (w[j] & 0xffff) != 248) j += w[j] >> 16; if (j >= n) return NULL; j += w[j] >> 16;
            while (j < n && ((w[j] & 0xffff) == 59 || (w[j] & 0xffff) == 8 || (w[j] & 0xffff) == 317)) j += w[j] >> 16; body = j; break; }
        i += wc; }
    if (!body) return NULL;
    uint32_t dec[32 * 4], glob[32 * 40], code[32 * 3], vars[32]; size_t nd = 0, ng = 0, ncd = 0; int nv = 0;
    for (int l = 0; l < 32; l++) { if (!(mask >> l & 1)) continue; int k = ct[l]; uint32_t c = nc[l]; if (k > 2 || c < 1 || c > 4) return NULL;
        if (!tsc[k]) { tsc[k] = bound++; if (k == VKS_CT_FLOAT) { glob[ng++] = 22 | 3u << 16; glob[ng++] = tsc[k]; glob[ng++] = 32; } else { glob[ng++] = 21 | 4u << 16; glob[ng++] = tsc[k]; glob[ng++] = 32; glob[ng++] = k == VKS_CT_INT; } }
        uint32_t t = tsc[k];
        if (c > 1) { if (!tvec[k][c]) { tvec[k][c] = bound++; glob[ng++] = 23 | 4u << 16; glob[ng++] = tvec[k][c]; glob[ng++] = tsc[k]; glob[ng++] = c; } t = tvec[k][c]; }
        uint32_t zero = bound++, one = bound++, val, pt = bound++, var = bound++;
        glob[ng++] = 43 | 4u << 16; glob[ng++] = tsc[k]; glob[ng++] = zero; glob[ng++] = 0;
        glob[ng++] = 43 | 4u << 16; glob[ng++] = tsc[k]; glob[ng++] = one; glob[ng++] = k == VKS_CT_FLOAT ? 0x3f800000u : 1u;
        if (c > 1) { val = bound++; glob[ng++] = 44 | (3u + c) << 16; glob[ng++] = t; glob[ng++] = val; for (uint32_t q = 0; q < c; q++) glob[ng++] = q == 3 ? one : zero; }
        else val = zero;   // a scalar is component x: 0
        glob[ng++] = 32 | 4u << 16; glob[ng++] = pt; glob[ng++] = 3; glob[ng++] = t;          // OpTypePointer Output t
        glob[ng++] = 59 | 4u << 16; glob[ng++] = pt; glob[ng++] = var; glob[ng++] = 3;        // OpVariable Output
        dec[nd++] = 71 | 4u << 16; dec[nd++] = var; dec[nd++] = 30; dec[nd++] = (uint32_t)l;   // OpDecorate Location l
        if (k != VKS_CT_FLOAT) { /* integer outputs need no Flat here: the fragment input carries it */ }
        code[ncd++] = 62 | 3u << 16; code[ncd++] = var; code[ncd++] = val;                     // OpStore var val
        vars[nv++] = var; }
    uint32_t epw = w[ep] >> 16;
    uint32_t *o = malloc((n + nd + ng + ncd + (size_t)nv + 8) * 4); if (!o) return NULL;
    size_t k = 0;
    memcpy(o, w, ep * 4); k = ep;
    o[k++] = (15u | (epw + (uint32_t)nv) << 16); memcpy(o + k, w + ep + 1, (epw - 1) * 4); k += epw - 1; memcpy(o + k, vars, (size_t)nv * 4); k += (size_t)nv;   // OpEntryPoint + the new variables
    memcpy(o + k, w + ep + epw, (dec_end - ep - epw) * 4); k += dec_end - ep - epw;
    memcpy(o + k, dec, nd * 4); k += nd;
    memcpy(o + k, w + dec_end, (glob_end - dec_end) * 4); k += glob_end - dec_end;
    memcpy(o + k, glob, ng * 4); k += ng;
    memcpy(o + k, w + glob_end, (body - glob_end) * 4); k += body - glob_end;
    memcpy(o + k, code, ncd * 4); k += ncd;
    memcpy(o + k, w + body, (n - body) * 4); k += n - body;
    o[3] = bound; *out_n = k;
    return o;
}
static const vks_shader *vout_variant_l(const vks_shader *vs_, uint32_t miss, const vks_shader *fs) {
    vks_shader *vs = (vks_shader *)vs_;
    if (!vs->words) return vs;
    uint64_t key = 1ull << 63 | (uint64_t)miss; for (int l = 0; l < 32; l++) if (miss >> l & 1) key = key * 37 + fs->fin_ct[l] * 5 + fs->fin_nc[l];
    for (int i = 0; i < vs->nvar; i++) if (vs->var[i].key == key) return vs->var[i].s;
    if (vs->nvar == 8) { static int nr; if (nr++ < 4) VKRED("shader %s: more than 8 variants (vertex outputs)", vs->key); return vs; }
    size_t nn; uint32_t *nw = vkspv_add_default_outputs(vs->words, vs->nwords, miss, fs->fin_ct, fs->fin_nc, &nn);
    VkShaderModule mod = VK_NULL_HANDLE; VkShaderModuleCreateInfo mci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, nn * 4, nw};
    if (!nw || vk_module(&mci, &mod, vs->key, "default outputs") != VK_SUCCESS) { free(nw); static int nr; if (nr++ < 4) VKRED("shader %s: outputs %#x could not be added", vs->key, miss); return vs; }
    vks_shader *s = malloc(sizeof *s); *s = *vs;
    s->mod = mod; s->words = nw; s->nwords = nn; s->base = vs->base ? vs->base : vs; s->nvar = 0; s->xfb_state = 0; s->xfb = NULL;
    s->vout_mask = vs->vout_mask | miss; s->vout_added = vs->vout_added | miss;
    vs->var[vs->nvar].key = key; vs->var[vs->nvar].s = s; vs->nvar++;
    static _Atomic int nl; if (nl++ < 24) VKLOG("vertex shader %s: outputs %#x it never writes given (0, 0, 0, 1) for fragment shader %s (NXRT_VK_VOUT_DEFAULTS)", vs->key, miss, fs->key);
    return s;
}
const vks_shader *vksh_vout_variant(const vks_shader *vs, const vks_shader *fs) {
    if (!vs || !fs || vs->stage != VKS_VS) return vs;
    uint32_t miss = fs->fin_mask & ~vs->vout_mask; if (!miss) return vs;
    static int on = -1; if (on < 0) { const char *e = getenv("NXRT_VK_VOUT_DEFAULTS"); on = e && *e ? *e != '0' : g_vk.props.vendorID != 0x10de;
        VKLOG("shaders: fragment inputs no earlier stage writes %s (NXRT_VK_VOUT_DEFAULTS)", on ? "read (0, 0, 0, 1) as on Maxwell (vertex shader variants)" : "left undefined"); }
    if (!on) return vs;
    swr_lock_take(&g_shl); const vks_shader *r = vout_variant_l(vs, miss, fs); swr_lock_drop(&g_shl);
    return r;
}
static const vks_shader *vin_variant_l(const vks_shader *vs_, uint32_t mask, const uint8_t ct[32]) {
    vks_shader *vs = (vks_shader *)vs_;
    if (!mask || !vs->words) return vs;
    uint64_t key = mask; for (int l = 0; l < 32; l++) if (mask >> l & 1) key = key * 31 + ct[l] + 1;
    for (int i = 0; i < vs->nvar; i++) if (vs->var[i].key == key) return vs->var[i].s;
    if (vs->nvar == 8) { static int n; if (n++ < 4) VKRED("shader %s: more than 8 vertex input variants", vs->key); return vs; }
    size_t nn; uint32_t *nw = vkspv_retype_inputs(vs->words, vs->nwords, mask, ct, &nn);
    VkShaderModule mod = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo mci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, nn * 4, nw};
    if (!nw || vk_module(&mci, &mod, vs->key, "vertex inputs retyped") != VK_SUCCESS) { free(nw); static int n; if (n++ < 4) VKRED("shader %s: its inputs %#x could not be retyped", vs->key, mask); return vs; }
    vks_shader *s = malloc(sizeof *s); *s = *vs;
    s->mod = mod; s->words = nw; s->nwords = nn; s->base = vs; s->nvar = 0;
    for (int i = 0; i < s->nin; i++) if (mask >> s->in[i].loc & 1) s->in[i].ct = ct[s->in[i].loc];
    s->vin_mask = mask; memcpy(s->vin_ct, ct, sizeof s->vin_ct);
    vs->var[vs->nvar].key = key; vs->var[vs->nvar].s = s; vs->nvar++;
    static int nl; if (nl++ < 16) VKLOG("vertex shader %s: inputs %#x declared as their formats' types (variant %d)", vs->key, mask, vs->nvar);
    return s;
}
const vks_shader *vksh_vin_variant(const vks_shader *vs, uint32_t mask, const uint8_t ct[32]) {
    if (!mask) return vs;
    swr_lock_take(&g_shl); const vks_shader *r = vin_variant_l(vs, mask, ct); swr_lock_drop(&g_shl);
    return r;
}

// ---------- Fragment variants (M6 phase B): dual-source blending, the alpha test ----------
enum { OP_ENTRY_POINT = 15, OP_TYPE_VOID = 19, OP_TYPE_BOOL = 20, OP_TYPE_STRUCT = 30, OP_CONSTANT = 43, OP_FUNCTION = 54, OP_FUNCTION_END = 56, OP_MEMBER_DECORATE = 72,
       OP_STORE = 62, OP_COPY_MEMORY = 63, OP_CONVERT_F_TO_U = 109, OP_CONVERT_F_TO_S = 110, OP_ISUB = 130, OP_LOGICAL_OR = 166, OP_LOGICAL_AND = 167, OP_INOT_EQUAL = 171, OP_FORD_EQUAL = 180, OP_FORD_LESS = 184, OP_FORD_GREATER = 186, OP_BITWISE_AND = 199,
       OP_SELECTION_MERGE = 247, OP_LABEL = 248, OP_BRANCH_COND = 250, OP_KILL = 252, OP_RETURN = 253,
       DEC_BLOCK = 2, DEC_BUILTIN = 11, DEC_INDEX = 32, DEC_OFFSET = 35, SC_OUTPUT = 3, SC_PUSH = 9 };
// The non-builtin Output variables by Location (-1 when absent; -2 when a location holds more than one; a second blend source, Index 1, is not counted); returns how many
static int spv_outputs(const uint32_t *w, size_t n, int32_t var_at[8]) {
    uint32_t bound = w[3]; int cnt = 0;
    uint8_t *out = calloc(bound, 1), *bi = calloc(bound, 1);
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
        if (op == OP_VARIABLE && wc >= 4 && w[i + 3] == SC_OUTPUT && w[i + 2] < bound) out[w[i + 2]] = 1;
        if (op == OP_DECORATE && wc >= 3 && (w[i + 2] == DEC_BUILTIN || (w[i + 2] == DEC_INDEX && wc >= 4 && w[i + 3] == 1)) && w[i + 1] < bound) bi[w[i + 1]] = 1;
    }
    for (int l = 0; l < 8; l++) var_at[l] = -1;
    for (size_t i = 5; i < n; i += w[i] >> 16)
        if ((w[i] & 0xffff) == OP_DECORATE && (w[i] >> 16) >= 4 && w[i + 2] == DEC_LOCATION && w[i + 1] < bound && out[w[i + 1]] && !bi[w[i + 1]] && w[i + 3] < 8) {
            uint32_t l = w[i + 3]; var_at[l] = var_at[l] == -1 ? (int32_t)w[i + 1] : -2; cnt++;
        }
    free(out); free(bi);
    return cnt;
}
// Dual-source blending (nxshader's DualSource pass, nxnative's fs_dual): output 1 becomes Location 0 Index 1, the second source of target 0. Only for a shader writing
// exactly outputs 0 and 1. New words or NULL
uint32_t *vkspv_dual_source(const uint32_t *w, size_t n, size_t *out_n) {
    if (!spv_ok(w, n)) return NULL;
    int32_t at[8]; if (spv_outputs(w, n, at) != 2 || at[0] < 0 || at[1] < 0) return NULL;
    wbuf o = {0}; wput(&o, w, 5);
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        uint32_t wc = w[i] >> 16;
        if ((w[i] & 0xffff) == OP_DECORATE && wc == 4 && w[i + 1] == (uint32_t)at[1] && w[i + 2] == DEC_LOCATION) {
            uint32_t d[8] = {4u << 16 | OP_DECORATE, w[i + 1], DEC_LOCATION, 0, 4u << 16 | OP_DECORATE, w[i + 1], DEC_INDEX, 1}; wput(&o, d, 8);
        } else wput(&o, w + i, wc);
    }
    *out_n = o.n; return o.w;
}
// integer attachments consume register bits, not float-to-integer conversions. the translator's float output is
// only a register container (also see Eglantine's EmitSetFragColor). kinds: 1 unsigned, 2 signed, 0 unchanged.
uint32_t *vkspv_int_outputs(const uint32_t *w, size_t n, const int kinds[8], size_t *out_n) {
    if (!spv_ok(w, n)) return NULL;
    uint32_t bound = w[3], *def = calloc(bound, sizeof *def), f32 = 0;
    uint32_t iscal[2] = {0}, ivec[2][5] = {{0}}, ivp[2][5] = {{0}}, isp[2] = {0};
    for (size_t i = 5; i < n; ) {
        uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (!wc || i + wc > n) { free(def); return NULL; }
        if (op >= OP_TYPE_VOID && op <= OP_TYPE_POINTER && wc >= 2 && w[i + 1] < bound) def[w[i + 1]] = (uint32_t)i;
        if ((op == OP_VARIABLE || op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN) && wc >= 4 && w[i + 2] < bound) def[w[i + 2]] = (uint32_t)i;
        if (op == OP_TYPE_INT && wc == 4 && w[i + 2] == 32 && w[i + 3] < 2) iscal[w[i + 3]] = w[i + 1];
        if (op == OP_TYPE_FLOAT && wc == 3 && w[i + 2] == 32) f32 = w[i + 1];
        i += wc;
    }
    // the existing int32 vectors, and the Output pointers to them and to the scalars (a second declaration of a non-aggregate type is invalid)
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (op == OP_TYPE_VECTOR && wc == 4) for (int k = 0; k < 2; k++) if (iscal[k] && w[i + 2] == iscal[k] && w[i + 3] >= 2 && w[i + 3] <= 4) ivec[k][w[i + 3]] = w[i + 1];
    }
    for (size_t i = 5; i < n; i += w[i] >> 16)
        if ((w[i] & 0xffff) == OP_TYPE_POINTER && (w[i] >> 16) == 4 && w[i + 2] == SC_OUTPUT)
            for (int k = 0; k < 2; k++) {
                if (iscal[k] && w[i + 3] == iscal[k]) isp[k] = w[i + 1];
                for (int c = 2; c <= 4; c++) if (ivec[k][c] && w[i + 3] == ivec[k][c]) ivp[k][c] = w[i + 1];
            }
    // the outputs to retype, and their shape
    int32_t at[8]; spv_outputs(w, n, at);
    uint32_t var_of[8] = {0}; int k_of[8] = {0}, nc_of[8] = {0}, any = 0;
    for (int l = 0; l < 8; l++) {
        if (!kinds[l]) continue;
        if (kinds[l] < 1 || kinds[l] > 2) { free(def); return NULL; }
        if (at[l] < 0) { free(def); return NULL; }   // absent, or more than one output at the location: no variant
        uint32_t vi = def[at[l]], pt = vi ? w[vi + 1] : 0, pti = pt < bound ? def[pt] : 0;
        if (!pti || (w[pti] & 0xffff) != OP_TYPE_POINTER || w[pti + 2] != SC_OUTPUT) { free(def); return NULL; }
        uint32_t vt = w[pti + 3], vti = vt < bound ? def[vt] : 0;
        if (vti && (w[vti] & 0xffff) == OP_TYPE_FLOAT && w[vti + 2] == 32) nc_of[l] = 1;
        else if (vti && (w[vti] & 0xffff) == OP_TYPE_VECTOR && f32 && w[vti + 2] == f32 && w[vti + 3] >= 2 && w[vti + 3] <= 4) nc_of[l] = (int)w[vti + 3];
        else { free(def); return NULL; }
        var_of[l] = (uint32_t)at[l]; k_of[l] = kinds[l] - 1; any = 1;
    }
    if (!any) { free(def); return NULL; }
    // the new types go right before the first retyped variable; the existing types they name must be defined before that
    size_t first_var = 0;
    for (int l = 0; l < 8; l++) if (var_of[l] && (!first_var || def[var_of[l]] < first_var)) first_var = def[var_of[l]];
    // An integer type the module declares after the first output is moved to before it (a type may stand anywhere before its first use, and a second declaration
    // of a scalar or vector type is invalid): the scalar first, then its vectors. Ocarina of Time's shader that writes the blocks of a compressed volume
    size_t hoist[16]; int nhoist = 0;
    for (int k = 0; k < 2; k++) if (iscal[k] && def[iscal[k]] > first_var) hoist[nhoist++] = def[iscal[k]];
    for (int k = 0; k < 2; k++) for (int c = 2; c <= 4; c++) if (ivec[k][c] && def[ivec[k][c]] > first_var) hoist[nhoist++] = def[ivec[k][c]];
    for (int k = 0; k < 2; k++) if (isp[k] && def[isp[k]] > first_var) hoist[nhoist++] = def[isp[k]];   // and the Output pointers to them
    for (int k = 0; k < 2; k++) for (int c = 2; c <= 4; c++) if (ivp[k][c] && def[ivp[k][c]] > first_var) hoist[nhoist++] = def[ivp[k][c]];
    wbuf types = {0};
    #define NEWT(...) do { uint32_t t_[] = {__VA_ARGS__}; wput(&types, t_, sizeof t_ / 4); } while (0)
    for (int l = 0; l < 8; l++) {
        if (!var_of[l]) continue;
        int k = k_of[l], nc = nc_of[l];
        if (!iscal[k]) { iscal[k] = bound++; NEWT(4u << 16 | OP_TYPE_INT, iscal[k], 32, k); }
        if (!isp[k]) { isp[k] = bound++; NEWT(4u << 16 | OP_TYPE_POINTER, isp[k], SC_OUTPUT, iscal[k]); }
        if (nc > 1) {
            if (!ivec[k][nc]) { ivec[k][nc] = bound++; NEWT(4u << 16 | OP_TYPE_VECTOR, ivec[k][nc], iscal[k], (uint32_t)nc); }
            if (!ivp[k][nc]) { ivp[k][nc] = bound++; NEWT(4u << 16 | OP_TYPE_POINTER, ivp[k][nc], SC_OUTPUT, ivec[k][nc]); }
        }
    }
    #undef NEWT
    // stores preserve the bits; loads cast back so reads of the original output (including alpha tests) keep their type
    uint32_t *repl = calloc(bound + 1, sizeof *repl);   // pointer id -> class + 1 of what it now points to
    wbuf o = {0};
    wput(&o, w, 5);
    int bad = 0;
    for (size_t i = 5; i < n && !bad; ) {
        uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (!wc || i + wc > n) { bad = 1; break; }
        if (i == first_var) { for (int h = 0; h < nhoist; h++) wput(&o, w + hoist[h], w[hoist[h]] >> 16); if (types.n) wput(&o, types.w, types.n); }
        { int moved = 0; for (int h = 0; h < nhoist; h++) moved |= hoist[h] == i; if (moved) { i += wc; continue; } }
        if (wc > 64) { wput(&o, w + i, wc); i += wc; continue; }
        uint32_t x[64] = {0}; memcpy(x, w + i, wc * 4);
        if (op == OP_VARIABLE && wc >= 4) {
            for (int l = 0; l < 8; l++) if (var_of[l] && x[2] == var_of[l]) {
                if (wc != 4) { bad = 1; break; }   // an initializer would need retyping too
                x[1] = nc_of[l] > 1 ? ivp[k_of[l]][nc_of[l]] : isp[k_of[l]];
                repl[x[2]] = (uint32_t)k_of[l] + 1;
            }
            wput(&o, x, wc);
        } else if ((op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN) && wc >= 5 && x[3] < bound && repl[x[3]]) {
            if (wc != 5) { bad = 1; break; }
            int k = (int)repl[x[3]] - 1; x[1] = isp[k]; repl[x[2]] = (uint32_t)k + 1;   // one index into a vector: the scalar
            wput(&o, x, wc);
        } else if (op == OP_LOAD && wc >= 4 && x[3] < w[3] && repl[x[3]]) {
            int k = (int)repl[x[3]] - 1;
            uint32_t ti = def[x[1]], nc = (w[ti] & 0xffff) == OP_TYPE_VECTOR ? w[ti + 3] : 1;
            uint32_t old_type = x[1], old_id = x[2];
            x[1] = nc > 1 ? ivec[k][nc] : iscal[k]; x[2] = bound++;
            wput(&o, x, wc);
            uint32_t cv[4] = {4u << 16 | 124 /* OpBitcast */, old_type, old_id, x[2]};
            wput(&o, cv, 4);
        } else if ((op == OP_STORE || op == OP_COPY_MEMORY) && x[1] < bound && repl[x[1]]) {
            if (op == OP_COPY_MEMORY || wc != 3) bad = 1;   // a copy keeps the source's float type: no variant
            else {
                int k = (int)repl[x[1]] - 1;
                uint32_t pt = w[def[x[1]] + 1], nc = 1;
                if (pt < bound && def[pt] && (w[def[pt]] & 0xffff) == OP_TYPE_POINTER) {
                    uint32_t vt = w[def[pt] + 3];
                    if (vt < bound && def[vt] && (w[def[vt]] & 0xffff) == OP_TYPE_VECTOR) nc = w[def[vt] + 3];
                }
                uint32_t want = nc > 1 ? ivec[k][nc] : iscal[k], nid = bound++;
                uint32_t cv[4] = {4u << 16 | 124 /* OpBitcast */, want, nid, x[2]};
                wput(&o, cv, 4);
                uint32_t st[3] = {3u << 16 | OP_STORE, x[1], nid};
                wput(&o, st, 3);
            }
        } else wput(&o, x, wc);
        i += wc;
    }
    if (bad) { free(def); free(repl); free(types.w); free(o.w); return NULL; }
    o.w[3] = bound;
    free(def); free(repl); free(types.w);
    *out_n = o.n;
    return o.w;
}
// The alpha test (nxnative's dmsh_alpha.py library, as nvn_mtl.m at_fn / at_bind use it): before each return of the entry point, colour 0's alpha is compared with the
// reference by NVN's alpha function, both in a push constant block {uint function; float reference;} (fragment stage, offset 0, 8 bytes), and the fragment is discarded
// when the comparison fails. The function and reference are data, so one pipeline serves every value. Functions NEVER = 1 … ALWAYS = 8: function − 1 is a mask of
// less (1), equal (2), greater (4). Needs colour 0 as a float vec4 output. New words or NULL
uint32_t *vkspv_alpha_test(const uint32_t *w, size_t n, size_t *out_n) {
    if (!spv_ok(w, n)) return NULL;
    int32_t at[8]; spv_outputs(w, n, at);
    if (at[0] < 0) return NULL;
    uint32_t bound = w[3], *def = calloc(bound, sizeof *def), entry = 0, f32 = 0, u32 = 0, tbool = 0, pof = 0;
    size_t first_type = 0, first_fn = 0;
    for (size_t i = 5; i < n; ) {
        uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (!wc || i + wc > n) { free(def); return NULL; }
        if (op >= OP_TYPE_VOID && op <= OP_TYPE_POINTER && wc >= 2 && w[i + 1] < bound) { def[w[i + 1]] = (uint32_t)i; if (!first_type) first_type = i; }
        if (op == OP_VARIABLE && wc >= 4 && w[i + 2] < bound) def[w[i + 2]] = (uint32_t)i;
        if (op == OP_ENTRY_POINT && wc >= 3 && !entry) entry = w[i + 2];
        if (op == OP_TYPE_FLOAT && wc == 3 && w[i + 2] == 32) f32 = w[i + 1];
        if (op == OP_TYPE_INT && wc == 4 && w[i + 2] == 32 && !w[i + 3]) u32 = w[i + 1];
        if (op == OP_TYPE_BOOL && wc == 2) tbool = w[i + 1];
        if (op == OP_FUNCTION && !first_fn) first_fn = i;
        i += wc;
    }
    // colour 0: an Output pointer to a vector of 4 floats
    uint32_t vi = def[at[0]], pt = vi ? w[vi + 1] : 0, pti = pt < bound ? def[pt] : 0, vt = pti && (w[pti] & 0xffff) == OP_TYPE_POINTER ? w[pti + 3] : 0, vti = vt < bound ? def[vt] : 0;
    int ok = entry && f32 && first_type && first_fn && vti && (w[vti] & 0xffff) == OP_TYPE_VECTOR && w[vti + 2] == f32 && w[vti + 3] == 4;
    for (size_t i = 5; ok && i < n; i += w[i] >> 16)   // an existing Output float pointer (a second declaration of a non-aggregate type is invalid)
        if ((w[i] & 0xffff) == OP_TYPE_POINTER && w[i + 2] == SC_OUTPUT && w[i + 3] == f32) pof = w[i + 1];
    free(def);
    if (!ok) return NULL;
    // new ids, declarations and decorations
    wbuf ty = {0}, dec = {0};
    #define T_(...) do { uint32_t t_[] = {__VA_ARGS__}; wput(&ty, t_, sizeof t_ / 4); } while (0)
    if (!u32) { u32 = bound++; T_(4u << 16 | OP_TYPE_INT, u32, 32, 0); }
    if (!tbool) { tbool = bound++; T_(2u << 16 | OP_TYPE_BOOL, tbool); }
    if (!pof) { pof = bound++; T_(4u << 16 | OP_TYPE_POINTER, pof, SC_OUTPUT, f32); }
    uint32_t st = bound++, pst = bound++, pu = bound++, pfl = bound++, var = bound++, c[5];
    T_(4u << 16 | OP_TYPE_STRUCT, st, u32, f32); T_(4u << 16 | OP_TYPE_POINTER, pst, SC_PUSH, st);
    T_(4u << 16 | OP_TYPE_POINTER, pu, SC_PUSH, u32); T_(4u << 16 | OP_TYPE_POINTER, pfl, SC_PUSH, f32);
    T_(4u << 16 | OP_VARIABLE, pst, var, SC_PUSH);
    for (uint32_t k = 0; k < 5; k++) { c[k] = bound++; T_(4u << 16 | OP_CONSTANT, u32, c[k], k); }
    #undef T_
    uint32_t d[] = {3u << 16 | OP_DECORATE, st, DEC_BLOCK, 5u << 16 | OP_MEMBER_DECORATE, st, 0, DEC_OFFSET, 0, 5u << 16 | OP_MEMBER_DECORATE, st, 1, DEC_OFFSET, 4};
    wput(&dec, d, sizeof d / 4);
    // the rewrite: decorations before the first type, declarations before the first function, the test before each return of the entry point
    wbuf o = {0}; wput(&o, w, 5);
    uint32_t in_fn = 0;
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (i == first_type) wput(&o, dec.w, dec.n);
        if (i == first_fn) wput(&o, ty.w, ty.n);
        if (op == OP_FUNCTION) in_fn = w[i + 2];
        if (op == OP_RETURN && in_fn == entry) {
            uint32_t pf = bound++, f = bound++, pr = bound++, r = bound++, pa = bound++, a = bound++, m = bound++, lt = bound++, eq = bound++, gt = bound++;
            uint32_t b0 = bound++, h0 = bound++, p0 = bound++, b1 = bound++, h1 = bound++, p1 = bound++, b2 = bound++, h2 = bound++, p2 = bound++, q = bound++, pass = bound++;
            uint32_t ok_l = bound++, kill_l = bound++;
            uint32_t s[] = {
                5u << 16 | OP_ACCESS_CHAIN, pu, pf, var, c[0],   4u << 16 | OP_LOAD, u32, f, pf,
                5u << 16 | OP_ACCESS_CHAIN, pfl, pr, var, c[1],  4u << 16 | OP_LOAD, f32, r, pr,
                5u << 16 | OP_ACCESS_CHAIN, pof, pa, (uint32_t)at[0], c[3], 4u << 16 | OP_LOAD, f32, a, pa,
                5u << 16 | OP_ISUB, u32, m, f, c[1],
                5u << 16 | OP_FORD_LESS, tbool, lt, a, r, 5u << 16 | OP_FORD_EQUAL, tbool, eq, a, r, 5u << 16 | OP_FORD_GREATER, tbool, gt, a, r,
                5u << 16 | OP_BITWISE_AND, u32, b0, m, c[1], 5u << 16 | OP_INOT_EQUAL, tbool, h0, b0, c[0], 5u << 16 | OP_LOGICAL_AND, tbool, p0, h0, lt,
                5u << 16 | OP_BITWISE_AND, u32, b1, m, c[2], 5u << 16 | OP_INOT_EQUAL, tbool, h1, b1, c[0], 5u << 16 | OP_LOGICAL_AND, tbool, p1, h1, eq,
                5u << 16 | OP_BITWISE_AND, u32, b2, m, c[4], 5u << 16 | OP_INOT_EQUAL, tbool, h2, b2, c[0], 5u << 16 | OP_LOGICAL_AND, tbool, p2, h2, gt,
                5u << 16 | OP_LOGICAL_OR, tbool, q, p0, p1, 5u << 16 | OP_LOGICAL_OR, tbool, pass, q, p2,
                3u << 16 | OP_SELECTION_MERGE, ok_l, 0, 4u << 16 | OP_BRANCH_COND, pass, ok_l, kill_l,
                2u << 16 | OP_LABEL, kill_l, 1u << 16 | OP_KILL, 2u << 16 | OP_LABEL, ok_l};
            wput(&o, s, sizeof s / 4);
        }
        if (op == OP_FUNCTION_END) in_fn = 0;
        if (op == OP_ENTRY_POINT && w[i + 2] == entry && w[1] >= 0x00010400) {   // SPIR-V 1.4 on: an entry point lists every global it uses
            uint32_t h = (wc + 1) << 16 | op; wput(&o, &h, 1); wput(&o, w + i + 1, wc - 1); wput(&o, &var, 1); continue;
        }
        wput(&o, w + i, wc);
    }
    o.w[3] = bound;
    free(ty.w); free(dec.w);
    *out_n = o.n; return o.w;
}
// ---------- Capabilities the device lacks (a6, 2026-12-03) ----------
// The shader cache is shared by every GPU, and a module's capabilities are whatever the translator chose: the NVIDIA-only GeometryShaderPassthroughNV /
// ShaderViewportMaskNV of Mario Tennis Fever's and Splatoon's passthrough geometry shaders crashed RADV inside pipeline creation (the prewarm made them
// at start on the Radeon 890M). Vulkan leaves a module with a capability the device has not enabled undefined, and drivers do not check: so the
// runtime does. The first such capability's name (the module is refused, its draws skipped, said in the log), NULL when the device has them all.
// NVIDIA has every one of these, so nothing changes there. NXRT_VK_CAP_CHECK=0 hands every module to the driver as before.
static const char *spv_missing_cap(const uint32_t *w, size_t nw) {
    static int on = -1; if (on < 0) { const char *e = getenv("NXRT_VK_CAP_CHECK"); on = !(e && *e == '0'); }
    if (!on || nw < 5) return NULL;
    const VkPhysicalDeviceFeatures *f = &g_vk.f10; const VkPhysicalDeviceVulkan12Features *f12 = &g_vk.f12; const vk_caps *h = &g_vk.has;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, n = w[i] >> 16; if (!n || i + n > nw) break;
        if (op == 17 && n >= 2) {   // OpCapability
            const char *m = NULL;
            switch (w[i + 1]) {
            case 2: if (!f->geometryShader) m = "geometry shaders"; break;
            case 3: if (!f->tessellationShader) m = "tessellation shaders"; break;
            case 9: if (!f12->shaderFloat16) m = "16-bit floats in shaders"; break;
            case 10: if (!f->shaderFloat64) m = "64-bit floats in shaders (shaderFloat64)"; break;
            case 11: if (!f->shaderInt64) m = "64-bit integers in shaders"; break;
            case 12: if (!f12->shaderBufferInt64Atomics && !f12->shaderSharedInt64Atomics) m = "64-bit integer atomics"; break;
            case 22: if (!f->shaderInt16) m = "16-bit integers in shaders"; break;
            case 39: if (!f12->shaderInt8) m = "8-bit integers in shaders"; break;
            case 53: if (!h->xfb) m = "transform feedback"; break;
            case 54: if (!h->xfb_streams) m = "geometry streams"; break;
            case 55: if (!f->shaderStorageImageReadWithoutFormat) m = "formatless storage image reads"; break;
            case 56: if (!f->shaderStorageImageWriteWithoutFormat) m = "formatless storage image writes"; break;
            case 69: case 70: case 5254: if (!f12->shaderOutputViewportIndex || !f12->shaderOutputLayer) m = "viewport index / layer outputs"; break;
            case 5251: if (!h->gs_passthrough_nv) m = "NVIDIA's passthrough geometry shaders (VK_NV_geometry_shader_passthrough)"; break;
            case 5255: if (!h->viewport_array2_nv) m = "NVIDIA's viewport masks (VK_NV_viewport_array2)"; break;
            case 5283: if (!h->mesh_shader) m = "mesh shaders (VK_EXT_mesh_shader)"; break;
            case 5378: if (!h->fs_interlock) m = "fragment shader interlock"; break;
            case 6033: if (!h->atomic_fadd) m = "float atomic add (VK_EXT_shader_atomic_float)"; break;
            }
            if (m) return m;
        } else if (op == 54) break;   // OpFunction: capabilities come first
        i += n;
    }
    return NULL;
}

// ---------- Fragment colour outputs: the components written, the NaN guard (Longshot "amd-fix", mma_layout.h) ----------
// The translator stores colour outputs a component at a time (OpAccessChain %out %int_c, OpStore). Which components of Location 0..7 a fragment shader writes,
// 4 bits each (bit 0 = R): a whole-variable store, or an index that is not a constant, counts as all four. A target's write mask keeps only those: Maxwell
// leaves the others as they were, Vulkan writes undefined values there and AMD its export registers' garbage (Longshot target_write_mask, Lichii #353;
// 2,964 of Ocarina's and 560 of Splatoon's fragment shaders write only some components, most often RGB without alpha)
static uint32_t spv_out_components(const uint32_t *w, size_t n) {
    if (!spv_ok(w, n)) return 0xffffffffu;
    uint32_t bound = w[3]; int8_t *loc = malloc(bound); uint8_t *isout = calloc(bound, 1), *bi = calloc(bound, 1); uint32_t *cval = calloc(bound, 4), *acbase = calloc(bound, 4), *acidx = calloc(bound, 4);
    uint32_t res = 0xffffffffu;
    if (!loc || !isout || !bi || !cval || !acbase || !acidx) goto done;
    memset(loc, -1, bound); res = 0;
    for (size_t i = 5; i < n; ) { uint32_t op = w[i] & 0xffff, wc = w[i] >> 16; if (!wc || i + wc > n) { res = 0xffffffffu; goto done; }
        if (op == OP_VARIABLE && wc >= 4 && w[i + 3] == SC_OUTPUT && w[i + 2] < bound) isout[w[i + 2]] = 1;
        else if (op == OP_DECORATE && wc >= 4 && w[i + 2] == DEC_LOCATION && w[i + 1] < bound && w[i + 3] < 8) loc[w[i + 1]] = (int8_t)w[i + 3];
        else if (op == OP_DECORATE && wc >= 3 && w[i + 2] == DEC_BUILTIN && w[i + 1] < bound) bi[w[i + 1]] = 1;
        else if (op == OP_CONSTANT && wc == 4 && w[i + 2] < bound) cval[w[i + 2]] = w[i + 3] + 1;   // +1: 0 = not a 32-bit constant
        else if ((op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN) && wc >= 4 && w[i + 2] < bound) { acbase[w[i + 2]] = w[i + 3] + 1; acidx[w[i + 2]] = wc >= 5 ? w[i + 4] : 0; }
        else if (op == OP_STORE && wc >= 3 && w[i + 1] < bound) {
            uint32_t p = w[i + 1], var = p, bits = 0xf;
            if (acbase[p]) { var = acbase[p] - 1; uint32_t ix = acidx[p]; bits = ix && ix < bound && cval[ix] && cval[ix] - 1 < 4 ? 1u << (cval[ix] - 1) : 0xf; }
            if (var < bound && isout[var] && !bi[var] && loc[var] >= 0) res |= bits << (4 * loc[var]);
        }
        i += wc; }
done:
    free(loc); free(isout); free(bi); free(cval); free(acbase); free(acidx);
    return res;
}
// NaN guard: each 32-bit float stored into a colour output (Location in locmask) becomes NMin(NMax(x, 0), 1e30) + NMax(NMin(x, 0), -1e30): NaN -> 0, infinities
// -> +-1e30, every other value unchanged. One NaN texel spreads through bloom / blur / downsample averages into glowing blocks (Ocarina's flowers on AMD, Longshot
// issue 606, NX2navi patch 0027). Only outputs whose target is a float format: an integer target's float output is a register container of bits
// (vkspv_int_outputs), so fs_variant_l guards only the float ones. New words or NULL (nothing to guard); *sites / *skipped count the stores
static uint32_t *spv_nan_guard(const uint32_t *w, size_t n, uint32_t locmask, size_t *out_n, int *sites, int *skipped) {
    enum { OPX_EXT_INST_IMPORT = 11, OPX_EXT_INST = 12, OPX_MEMORY_MODEL = 14, OPX_FADD = 129, GLSL_NMIN = 79, GLSL_NMAX = 80 };
    *sites = *skipped = 0;
    if (!spv_ok(w, n) || !locmask) return NULL;
    uint32_t bound = w[3], glsl = 0, f32 = 0;
    int8_t *loc = malloc(bound); uint8_t *isout = calloc(bound, 1), *bi = calloc(bound, 1), *ptr_f32 = calloc(bound, 1); uint32_t *ptype = calloc(bound, 4), *acbase = calloc(bound, 4), *ptr_pointee = calloc(bound, 4);
    uint32_t *res = NULL; wbuf o = {0};
    if (!loc || !isout || !bi || !ptr_f32 || !ptype || !acbase || !ptr_pointee) goto done;
    memset(loc, -1, bound);
    for (size_t i = 5; i < n; ) { uint32_t op = w[i] & 0xffff, wc = w[i] >> 16; if (!wc || i + wc > n) goto done;
        if (op == OPX_EXT_INST_IMPORT && wc >= 3 && !memcmp(&w[i + 2], "GLSL.std.450", 12)) glsl = w[i + 1];
        else if (op == OP_TYPE_FLOAT && wc == 3 && w[i + 2] == 32 && !f32) f32 = w[i + 1];
        else if (op == OP_TYPE_POINTER && wc == 4 && w[i + 1] < bound) ptr_pointee[w[i + 1]] = w[i + 3];
        else if (op == OP_VARIABLE && wc >= 4 && w[i + 3] == SC_OUTPUT && w[i + 2] < bound) { isout[w[i + 2]] = 1; ptype[w[i + 2]] = w[i + 1]; }
        else if (op == OP_DECORATE && wc >= 4 && w[i + 2] == DEC_LOCATION && w[i + 1] < bound && w[i + 3] < 8) loc[w[i + 1]] = (int8_t)w[i + 3];
        else if (op == OP_DECORATE && wc >= 3 && w[i + 2] == DEC_BUILTIN && w[i + 1] < bound) bi[w[i + 1]] = 1;
        else if ((op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN) && wc >= 4 && w[i + 2] < bound) { acbase[w[i + 2]] = w[i + 3] + 1; ptype[w[i + 2]] = w[i + 1]; }
        i += wc; }
    if (!f32) goto done;
    for (uint32_t t = 0; t < bound; t++) if (ptr_pointee[t] == f32) ptr_f32[t] = 1;
    uint32_t nb = bound, imp = glsl ? glsl : nb++, c0 = nb++, cbig = nb++, cneg = nb++;
    int consts_done = 0, any = 0;
    wput(&o, w, 5);
    for (size_t i = 5; i < n; ) { uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
        if (op == OPX_MEMORY_MODEL && !glsl) { uint32_t h[6] = {6u << 16 | OPX_EXT_INST_IMPORT, imp, 0, 0, 0, 0}; memcpy(&h[2], "GLSL.std.450\0\0\0", 16); wput(&o, h, 6); }
        if (op == OP_FUNCTION && !consts_done) { uint32_t c[12] = {4u << 16 | OP_CONSTANT, f32, c0, 0u, 4u << 16 | OP_CONSTANT, f32, cbig, 0x7149f2cau, 4u << 16 | OP_CONSTANT, f32, cneg, 0xf149f2cau}; wput(&o, c, 12); consts_done = 1; }
        if (op == OP_STORE && wc >= 3 && w[i + 1] < bound) {
            uint32_t p = w[i + 1], var = acbase[p] ? acbase[p] - 1 : p;
            if (var < bound && isout[var] && !bi[var] && loc[var] >= 0 && (locmask >> loc[var] & 1)) {
                if (ptype[p] < bound && ptr_f32[ptype[p]]) {
                    uint32_t a = nb++, b = nb++, c = nb++, d = nb++, e = nb++, x = w[i + 2];
                    uint32_t g[33] = {7u << 16 | OPX_EXT_INST, f32, a, imp, GLSL_NMAX, x, c0,   7u << 16 | OPX_EXT_INST, f32, b, imp, GLSL_NMIN, a, cbig,
                                      7u << 16 | OPX_EXT_INST, f32, c, imp, GLSL_NMIN, x, c0,   7u << 16 | OPX_EXT_INST, f32, d, imp, GLSL_NMAX, c, cneg,
                                      5u << 16 | OPX_FADD, f32, e, b, d};
                    wput(&o, g, 33); wput(&o, &w[i], wc); o.w[o.n - wc + 2] = e; (*sites)++; any = 1; i += wc; continue;
                }
                (*skipped)++;   // a whole vector, or a type other than a 32-bit float: as translated
            }
        }
        wput(&o, w + i, wc); i += wc; }
    if (!any) { free(o.w); goto done; }
    o.w[3] = nb; *out_n = o.n; res = o.w;
done:
    free(loc); free(isout); free(bi); free(ptr_f32); free(ptype); free(acbase); free(ptr_pointee);
    return res;
}
static int nan_guard_on(void) {   // default on for non-NVIDIA GPUs; NXRT_VK_NAN_GUARD=0/1 overrides
    static int on = -1; if (on < 0) { const char *e = getenv("NXRT_VK_NAN_GUARD"); on = e && *e ? *e != '0' : g_vk.props.vendorID != 0x10de;
        VKLOG("shaders: float colour outputs %s (NXRT_VK_NAN_GUARD)", on ? "carry no NaN or infinity (NaN -> 0, +-1e30)" : "as translated"); }
    return on;
}
static const vks_shader *fs_variant_l(const vks_shader *fs_, int flags) {
    vks_shader *fs = (vks_shader *)fs_;
    if (!flags || !fs->words || fs->stage != VKS_FS) return fs;
    uint64_t key = (1ull << 32) | (unsigned)flags;
    for (int i = 0; i < fs->nvar; i++) if (fs->var[i].key == key) return fs->var[i].s;
    if (fs->nvar == 8) return fs;
    size_t n = fs->nwords, nn = 0; uint32_t *w = NULL; int dual = 0, alpha = 0, ik = 0;
    int kinds[8] = {0};   // bits 2 + 2 i: target i's kind, 1 = unsigned, 2 = signed (vk_replay asks for the kind its format has)
    for (int i = 0; i < 8; i++) { kinds[i] = (int)(((unsigned)flags >> (2 + 2 * i)) & 3u); ik |= kinds[i] != 0; }
    if (flags & VKSH_FS_DUAL) {
        if ((w = vkspv_dual_source(fs->words, n, &nn))) { n = nn; dual = 1; }
        else { static int k; if (k++ < 8) VKRED("shader %s: no dual-source variant (it does not write exactly outputs 0 and 1): the second source counts as zero", fs->key); }
    }
    if (flags & VKSH_FS_ALPHA) {
        uint32_t *a = vkspv_alpha_test(w ? w : fs->words, n, &nn);
        if (a) { free(w); w = a; n = nn; alpha = 1; }
        else { static int k; if (k++ < 8) VKRED("shader %s: no alpha test variant (its colour 0 is not a float vec4): drawn without the test", fs->key); }
    }
    if (ik) {
        uint32_t *a = vkspv_int_outputs(w ? w : fs->words, n, kinds, &nn);
        if (a) { free(w); w = a; n = nn; }
        else { free(w); w = NULL; static int k; if (k++ < 8) VKRED("shader %s: no integer-output variant (its float stores could not be retyped): the values stay undefined", fs->key); }
    }
    if (w && nan_guard_on()) {   // the NaN guard again, for the outputs whose target is a float format
        uint32_t lm = 0; for (int i = 0; i < 8; i++) if (!kinds[i]) lm |= 1u << i;
        size_t gn = 0; int gs = 0, gk = 0; uint32_t *g = spv_nan_guard(w, n, lm, &gn, &gs, &gk);
        if (g) { free(w); w = g; n = gn; }
    }
    VkShaderModule mod = VK_NULL_HANDLE;
    const char *what = ik ? dual && alpha ? "dual source + alpha test + int outputs" : dual ? "dual source + int outputs" : alpha ? "alpha test + int outputs" : "int outputs"
                          : dual && alpha ? "dual source + alpha test" : dual ? "dual source" : "alpha test";
    VkShaderModuleCreateInfo mci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, n * 4, w};
    if (!w || vk_module(&mci, &mod, fs->key, what) != VK_SUCCESS) { free(w); fs->var[fs->nvar].key = key; fs->var[fs->nvar].s = fs; fs->nvar++; return fs; }   // the base, remembered
    vks_shader *s = malloc(sizeof *s); *s = *fs;
    s->mod = mod; s->words = w; s->nwords = n; s->base = fs; s->nvar = 0; s->dual = dual; s->alpha = alpha; s->fs_flags = (uint32_t)flags;
    if (dual) s->out_mask = fs->out_mask & ~2u;   // output 1 is target 0's second source now, not a target of its own
    for (int i = 0; i < 8; i++) if (kinds[i]) s->out_ct[i] = (uint8_t)kinds[i];   // vk_replay's checks see the conversion, and stop asking for it
    fs->var[fs->nvar].key = key; fs->var[fs->nvar].s = s; fs->nvar++;
    static int nl; if (nl++ < 16) VKLOG("fragment shader %s: %s%s%s%s variant", fs->key, dual ? "dual-source" : "", dual && alpha ? " + " : "", alpha ? "alpha test" : "", ik ? (dual || alpha ? " + int outputs" : "int outputs") : "");
    return s;
}
// ---------- Transform feedback: the capture variant of a vertex shader ----------
// An NVN program's control section says what its last vertex-processing stage captures (nxnative dmsh_build.py tf_layout, docs/reference/rendering.md "Transform
// feedback captured by a vertex entry point"; MIT, (c) seedds): u16 strides at +0x6dc, per-buffer output counts at +0x6e8, the buffer count at +0x6ec, and per buffer b
// the output locations (0x20 + n) at +0xdc + 0x80 b with their component counts, a byte each, at +0x4dc + 0x80 b; a buffer's outputs are interleaved in that order.
// Vulkan captures whole output variables, and the translator's outputs are float vec4s, so each captured output gets a variable of its own with as many components as
// the layout names (XfbBuffer, XfbStride, Offset), stored from the original at every return of the entry point. Returns 0 when the section names no capture
int vksh_xfb_layout(const uint8_t *ctl, vks_xfb *L) {
    memset(L, 0, sizeof *L);
    if (!ctl) return 0;
    unsigned nb = ctl[0x6ec]; if (!nb || nb > 4) return 0;
    for (unsigned b = 0; b < nb; b++) {
        uint16_t st; memcpy(&st, ctl + 0x6dc + 2 * b, 2); unsigned cnt = ctl[0x6e8 + b], off = 0;
        L->stride[b] = st;
        for (unsigned i = 0; i < cnt; i++) {
            unsigned loc = ctl[0xdc + 0x80 * b + i], nc = ctl[0x4dc + 0x80 * b + i];
            if (loc < 0x20 || loc >= 0x40 || nc < 1 || nc > 4 || L->n == 16) return 0;   // a built-in (position, point size) or a form not met yet
            L->o[L->n].buf = (uint8_t)b; L->o[L->n].loc = (uint8_t)(loc - 0x20); L->o[L->n].ncomp = (uint8_t)nc; L->o[L->n].off = (uint16_t)off; L->n++; off += 4 * nc;
        }
        if (off > st) return 0;
    }
    L->nbuf = (uint8_t)nb;
    return L->n > 0;
}
static uint32_t *vkspv_xfb(const uint32_t *w, size_t n, const vks_xfb *L, size_t *out_n) {
    enum { OP_CAPABILITY_ = 17, OP_EXEC_MODE_ = 16, OP_TYPE_FLOAT_ = 22, OP_TYPE_VECTOR_ = 23, OP_TYPE_POINTER_ = 32, OP_VARIABLE_ = 59, OP_LOAD_ = 61, OP_DECORATE_ = 71, OP_COMPOSITE_EXTRACT_ = 81,
           OP_VECTOR_SHUFFLE_ = 79, DEC_LOCATION_ = 30, DEC_XFB_BUFFER_ = 36, DEC_XFB_STRIDE_ = 37, CAP_XFB_ = 53, MODE_XFB_ = 11 };
    if (!spv_ok(w, n)) return NULL;
    uint32_t bound = w[3], f32 = 0, vec[5] = {0}, ptr[5] = {0}, entry = 0, used_loc = 0;
    uint32_t *loc_of = calloc(bound, 4), *type_of = calloc(bound, 4), *is_out = calloc(bound, 4), *ptr_to = calloc(bound, 4);
    size_t last_cap = 0, entry_at = 0, last_dec = 0, first_fn = 0;
    for (size_t i = 5; i < n; ) {
        uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (!wc || i + wc > n) goto fail;
        if (op == OP_CAPABILITY_) last_cap = i + wc;
        if (op == OP_ENTRY_POINT && !entry) { entry = w[i + 2]; entry_at = i; }
        if (op == OP_DECORATE_ || op == OP_MEMBER_DECORATE) last_dec = i + wc;
        if (op == OP_DECORATE_ && wc == 4 && w[i + 2] == DEC_LOCATION_ && w[i + 1] < bound) loc_of[w[i + 1]] = w[i + 3] + 1;
        if (op == OP_TYPE_FLOAT_ && w[i + 2] == 32) f32 = w[i + 1];
        if (op == OP_TYPE_VECTOR_ && f32 && w[i + 2] == f32 && w[i + 3] <= 4) vec[w[i + 3]] = w[i + 1];
        if (op == OP_TYPE_POINTER_ && w[i + 1] < bound) { ptr_to[w[i + 1]] = w[i + 3]; if (w[i + 2] == SC_OUTPUT) { if (w[i + 3] == f32) ptr[1] = w[i + 1]; for (int c = 2; c <= 4; c++) if (vec[c] && w[i + 3] == vec[c]) ptr[c] = w[i + 1]; } }
        if (op == OP_VARIABLE_ && wc >= 4 && w[i + 3] == SC_OUTPUT && w[i + 2] < bound) { is_out[w[i + 2]] = 1; type_of[w[i + 2]] = w[i + 1]; }
        if (op == OP_FUNCTION && !first_fn) first_fn = i;
        i += wc;
    }
    if (!f32 || !vec[4] || !entry || !first_fn || !last_dec || !last_cap) goto fail;
    uint32_t src[16] = {0};
    for (uint32_t id = 0; id < bound; id++) if (is_out[id] && loc_of[id]) {
        if (loc_of[id] - 1 < 32) used_loc |= 1u << (loc_of[id] - 1);
        for (int k = 0; k < L->n; k++) if (L->o[k].loc == loc_of[id] - 1) { if (ptr_to[type_of[id]] != vec[4]) goto fail; src[k] = id; }
    }
    for (int k = 0; k < L->n; k++) if (!src[k]) goto fail;   // the shader does not write an output the layout captures
    wbuf decs = {0}, types = {0}, stores = {0};
    uint32_t nv[16], iface[16]; int nif = 0;
    #define PUT(b, ...) do { uint32_t t_[] = {__VA_ARGS__}; wput(&(b), t_, sizeof t_ / 4); } while (0)
    for (int k = 0; k < L->n; k++) {
        int nc = L->o[k].ncomp; uint32_t var = src[k];
        if (nc < 4) {
            if (nc == 1 && !ptr[1]) { ptr[1] = bound++; PUT(types, 4u << 16 | OP_TYPE_POINTER_, ptr[1], SC_OUTPUT, f32); }
            if (nc > 1 && !vec[nc]) { vec[nc] = bound++; PUT(types, 4u << 16 | OP_TYPE_VECTOR_, vec[nc], f32, (uint32_t)nc); }
            if (nc > 1 && !ptr[nc]) { ptr[nc] = bound++; PUT(types, 4u << 16 | OP_TYPE_POINTER_, ptr[nc], SC_OUTPUT, vec[nc]); }
            var = bound++; PUT(types, 4u << 16 | OP_VARIABLE_, ptr[nc], var, SC_OUTPUT);
            int fl = 31; while (fl >= 0 && (used_loc >> fl & 1)) fl--; if (fl < 0) { free(decs.w); free(types.w); free(stores.w); goto fail; }
            used_loc |= 1u << fl; PUT(decs, 4u << 16 | OP_DECORATE_, var, DEC_LOCATION_, (uint32_t)fl);
            iface[nif++] = var;
        }
        nv[k] = var;
        PUT(decs, 4u << 16 | OP_DECORATE_, var, DEC_XFB_BUFFER_, L->o[k].buf);
        PUT(decs, 4u << 16 | OP_DECORATE_, var, DEC_XFB_STRIDE_, L->stride[L->o[k].buf]);
        PUT(decs, 4u << 16 | OP_DECORATE_, var, DEC_OFFSET, L->o[k].off);
    }
    wbuf o = {0}; wput(&o, w, 5);
    int in_entry = 0;
    for (size_t i = 5; i < n; ) {
        uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (i == last_cap) PUT(o, 2u << 16 | OP_CAPABILITY_, CAP_XFB_);
        if (i == last_dec) wput(&o, decs.w, decs.n);
        if (i == first_fn) wput(&o, types.w, types.n);
        if (op == OP_FUNCTION) in_entry = w[i + 2] == entry;
        if (i == entry_at) {   // the new variables join the interface; the execution mode follows the entry points
            uint32_t h = (wc + (uint32_t)nif) << 16 | OP_ENTRY_POINT; wput(&o, &h, 1); wput(&o, w + i + 1, wc - 1); wput(&o, iface, (size_t)nif);
            PUT(o, 3u << 16 | OP_EXEC_MODE_, entry, MODE_XFB_);
            i += wc; continue;
        }
        if (op == OP_RETURN && in_entry) for (int k = 0; k < L->n; k++) if (nv[k] != src[k]) {
            uint32_t ld = bound++, v = bound++; int nc = L->o[k].ncomp;
            PUT(o, 4u << 16 | OP_LOAD_, vec[4], ld, src[k]);
            if (nc == 1) PUT(o, 5u << 16 | OP_COMPOSITE_EXTRACT_, f32, v, ld, 0);
            else { uint32_t x[8] = {(5u + (uint32_t)nc) << 16 | OP_VECTOR_SHUFFLE_, vec[nc], v, ld, ld, 0, 1, 2}; wput(&o, x, 5 + (size_t)nc); }
            PUT(o, 3u << 16 | OP_STORE, nv[k], v);
        }
        wput(&o, w + i, wc); i += wc;
    }
    #undef PUT
    o.w[3] = bound;
    free(decs.w); free(types.w); free(stores.w); free(loc_of); free(type_of); free(is_out); free(ptr_to);
    *out_n = o.n; return o.w;
fail:
    free(loc_of); free(type_of); free(is_out); free(ptr_to);
    return NULL;
}
// The variant of vertex shader vs that captures layout L (remembered per shader; the layout is the program's, and a vertex shader is met with one). NULL when none can be made
const vks_shader *vksh_xfb_variant(const vks_shader *vs_, const vks_xfb *L) {
    vks_shader *vs = (vks_shader *)vs_;
    if (vs->xfb_state) return vs->xfb_state == 1 ? vs->xfb : NULL;
    size_t nn = 0; uint32_t *w = g_vk.has.xfb ? vkspv_xfb(vs->words, vs->nwords, L, &nn) : NULL;
    VkShaderModule mod = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo mci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, nn * 4, w};
    if (!w || vk_module(&mci, &mod, vs->key, "transform feedback") != VK_SUCCESS) {
        free(w); vs->xfb_state = 2;
        static int k; if (k++ < 8) VKRED("shader %s: no transform feedback variant (%s): its captures are not written", vs->key, !g_vk.has.xfb ? "the device has no VK_EXT_transform_feedback" : "its outputs are not what the control section names");
        return NULL;
    }
    vks_shader *s = malloc(sizeof *s); *s = *vs;
    s->mod = mod; s->words = w; s->nwords = nn; s->base = vs->base ? vs->base : vs; s->nvar = 0; s->xfb_state = 0; s->xfb = NULL;
    vs->xfb = s; vs->xfb_state = 1;
    static int nl; if (nl++ < 16) VKLOG("vertex shader %s: transform feedback variant (%d outputs into %d buffers, strides %u/%u/%u/%u)", vs->key, L->n, L->nbuf, L->stride[0], L->stride[1], L->stride[2], L->stride[3]);
    return s;
}
// A pixel shader that draws a number as a flat colour: 1 + n / 32 in each channel, 5 bits a channel, which R11G11B10F keeps exactly (NXRT_VK_DUMP_AT_S, tools/pass_pair.py)
const vks_shader *vksh_id_variant(const vks_shader *fs) {
    enum { MAXID = 4096 }; static const vks_shader *from[MAXID], *to[MAXID]; static int n;
    swr_lock_take(&g_shl);
    const vks_shader *r = NULL;
    for (int i = 0; i < n && !r; i++) if (from[i] == fs) r = to[i];
    if (!r && n < MAXID) {
        uint32_t id = (uint32_t)n, bits[3];
        for (int i = 0; i < 3; i++) { float v = 1.0f + (float)((id >> (5 * i)) & 31) / 32.0f; memcpy(&bits[i], &v, 4); }
        static const uint32_t head[] = {0x07230203, 0x00010300, 0, 14, 0, 0x00020011, 1, 0x0003000E, 0, 1, 0x0006000F, 4, 1, 0x6E69616D, 0, 2, 0x00030010, 1, 7, 0x00040047, 2, 30, 0,
                                        0x00020013, 3, 0x00030021, 4, 3, 0x00030016, 5, 32, 0x00040017, 6, 5, 4, 0x00040020, 7, 3, 6, 0x0004003B, 7, 2, 3};
        enum { HN = sizeof head / 4 };
        uint32_t m[HN + 36], k = HN; memcpy(m, head, sizeof head);
        for (int i = 0; i < 3; i++) { m[k++] = 0x0004002B; m[k++] = 5; m[k++] = 8 + (uint32_t)i; m[k++] = bits[i]; }
        m[k++] = 0x0004002B; m[k++] = 5; m[k++] = 11; m[k++] = 0x3F800000;
        m[k++] = 0x0007002C; m[k++] = 6; m[k++] = 12; m[k++] = 8; m[k++] = 9; m[k++] = 10; m[k++] = 11;
        m[k++] = 0x00050036; m[k++] = 3; m[k++] = 1; m[k++] = 0; m[k++] = 4; m[k++] = 0x000200F8; m[k++] = 13; m[k++] = 0x0003003E; m[k++] = 2; m[k++] = 12; m[k++] = 0x000100FD; m[k++] = 0x00010038;
        VkShaderModuleCreateInfo mci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, k * 4, m};
        VkShaderModule mod;
        if (vk_module(&mci, &mod, fs->key, "flat colour id") == VK_SUCCESS) {
            vks_shader *s = malloc(sizeof *s); *s = *fs; s->mod = mod; s->base = fs; s->nvar = 0; s->words = NULL; s->nwords = 0;
            from[n] = fs; to[n] = s; n++; r = s;
            VKLOG("shader id %u = %s", id, fs->key);
        }
    }
    swr_lock_drop(&g_shl);
    return r ? r : fs;
}
const vks_shader *vksh_fs_variant(const vks_shader *fs, int flags) {
    if (!flags) return fs;
    swr_lock_take(&g_shl); const vks_shader *r = fs_variant_l(fs, flags); swr_lock_drop(&g_shl);
    return r;
}

// ---------- The c1 bank ----------
static int c1_store(vks_shader *s, const uint8_t *data, uint32_t len) {
    VkDeviceSize need = ((VkDeviceSize)len + 255) & ~(VkDeviceSize)255, align = g_vk.props.limits.minUniformBufferOffsetAlignment;
    if (align < 256) align = 256;
    if (!g_c1.buf || g_c1.used + need > g_c1.size) {
        // a new bank; the old one stays (shaders keep their slices for the run)
        VkDeviceSize sz = 4u << 20; if (need > sz) sz = need;
        VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, sz, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
        VkBuffer b; vk_alloc m;
        if (vkCreateBuffer(g_vk.dev, &bci, NULL, &b) != VK_SUCCESS) return -1;
        VkMemoryRequirements mr; vkGetBufferMemoryRequirements(g_vk.dev, b, &mr);
        if (vk_alloc_mem(&mr, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0, &m)) { vkDestroyBuffer(g_vk.dev, b, NULL); return -1; }
        vkBindBufferMemory(g_vk.dev, b, m.mem, m.off);
        memset(m.map, 0, (size_t)sz);
        vk_name((uint64_t)b, VK_OBJECT_TYPE_BUFFER, "c1 bank");
        g_c1.buf = b; g_c1.mem = m; g_c1.used = 0; g_c1.size = sz;
    }
    VkDeviceSize off = (g_c1.used + align - 1) / align * align;
    memcpy((uint8_t *)g_c1.mem.map + off, data, len);
    g_c1.used = off + need;
    s->c1buf = g_c1.buf; s->c1off = off; s->c1_len = len;
    return 0;
}

static int hexval(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

// ---------- From a module and its reflection ----------
static int stage_of(const char *s) {
    return !strcmp(s, "vs") ? VKS_VS : !strcmp(s, "ps") ? VKS_FS : !strcmp(s, "gs") ? VKS_GS : !strcmp(s, "cs") ? VKS_CS : !strcmp(s, "hs") || !strcmp(s, "tcs") || !strcmp(s, "ts") ? VKS_TCS : !strcmp(s, "ds") || !strcmp(s, "tes") || !strcmp(s, "ms") ? VKS_TES : -1;
}
static VkDescriptorType desc_type(const char *d) {
    if (!strcmp(d, "uniform_buffer")) return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    if (!strcmp(d, "storage_buffer")) return VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    if (!strcmp(d, "combined_image_sampler")) return VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    if (!strcmp(d, "sampled_image")) return VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    if (!strcmp(d, "sampler")) return VK_DESCRIPTOR_TYPE_SAMPLER;
    if (!strcmp(d, "storage_image")) return VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    if (!strcmp(d, "uniform_texel_buffer")) return VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
    if (!strcmp(d, "storage_texel_buffer")) return VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
    return VK_DESCRIPTOR_TYPE_MAX_ENUM;
}
static int ct_of(const char *t) { return !t ? VKS_CT_FLOAT : !strcmp(t, "uint") ? VKS_CT_UINT : !strcmp(t, "int") ? VKS_CT_INT : VKS_CT_FLOAT; }

void vksh_free(vks_shader *s) {
    if (!s || s == &g_failed_mark) return;
    if (s->mod) vkDestroyShaderModule(g_vk.dev, s->mod, NULL);
    for (int i = 0; i < s->nvar; i++) if (s->var[i].s != s) vksh_free(s->var[i].s);   // a variant that could not be made is the shader itself
    if (s->dsl && !s->base) vkDestroyDescriptorSetLayout(g_vk.dev, s->dsl, NULL);
    if (!s->base) free(s->b);
    free(s->words); free(s);
}

// Helper calls inlined before the driver sees them (NXRT_VK_CS_INLINE, default on for non-NVIDIA GPUs, compute shaders only): SPIRV-Tools' optimizer, opened at
// run time (no build dependency), with merge-return + exhaustive inlining + dead-function removal. RADV 26.2.5 inlining the translator's helpers itself
// (one value-returning helper called 288 times, a void one with an early return 32 times) took >15 GB for Ocarina's 3f18f89630c05813 and never finished;
// inlined first it compiles in 5.7 s / 518 MB, e6be82d835fbe4d3 >4 GB -> 1.2 GB (research/session-2026-11-29.md). NVIDIA compiles the originals fine.
// Any failure (no library, the pass refuses) keeps the module as translated
typedef struct spv_optimizer_t spv_optimizer_t; typedef struct { uint32_t *code; size_t wordCount; } spvo_binary_t; typedef void *spvo_options;
static struct {
    swr_lock l; int tried, ok;
    spv_optimizer_t *(*create)(int env); void (*destroy)(spv_optimizer_t *); int (*reg)(spv_optimizer_t *, const char *);
    int (*run)(spv_optimizer_t *, const uint32_t *, size_t, spvo_binary_t **, spvo_options); void (*bdestroy)(spvo_binary_t *);
    spvo_options (*ocreate)(void); void (*odestroy)(spvo_options);
} g_spvo = {SWR_LOCK_INIT};
static int spvo_load(void) {
    swr_lock_take(&g_spvo.l);
    if (!g_spvo.tried) {
        g_spvo.tried = 1;
        static const char *names[] = {"libSPIRV-Tools-opt.so", "SPIRV-Tools-opt.dll", "SPIRV-Tools-shared.dll"};
        swr_lib h = NULL; for (int i = 0; i < 3 && !h; i++) h = swr_lib_open(names[i]);
        swr_lib hb = swr_lib_open("libSPIRV-Tools.so"); if (!hb) hb = h;   // spvBinaryDestroy and the options live in the base library on Linux
        if (h && hb) {
            *(void **)&g_spvo.create = swr_lib_sym(h, "spvOptimizerCreate"); *(void **)&g_spvo.destroy = swr_lib_sym(h, "spvOptimizerDestroy");
            *(void **)&g_spvo.reg = swr_lib_sym(h, "spvOptimizerRegisterPassFromFlag"); *(void **)&g_spvo.run = swr_lib_sym(h, "spvOptimizerRun");
            *(void **)&g_spvo.bdestroy = swr_lib_sym(hb, "spvBinaryDestroy");
            *(void **)&g_spvo.ocreate = swr_lib_sym(hb, "spvOptimizerOptionsCreate"); *(void **)&g_spvo.odestroy = swr_lib_sym(hb, "spvOptimizerOptionsDestroy");
            g_spvo.ok = g_spvo.create && g_spvo.destroy && g_spvo.reg && g_spvo.run && g_spvo.bdestroy && g_spvo.ocreate && g_spvo.odestroy;
        }
        VKLOG("shaders: compute helper inlining %s (NXRT_VK_CS_INLINE)", g_spvo.ok ? "with SPIRV-Tools' optimizer" : "OFF: SPIRV-Tools' optimizer library not found");
    }
    swr_lock_drop(&g_spvo.l);
    return g_spvo.ok;
}
// The inlined modules are kept in <shader cache>/vk/inl/<key>-<hash of the input words>-v<pass version>.spv: the pass takes up to ~23 s on the biggest
// shaders and every start makes the modules again (the pipeline cache only saves the driver's compile). The hash covers the words as they reach the pass,
// so a retranslated shader or a changed rewrite above (NXRT_VK_NAN_MINMAX, NXRT_VK_FETCH_BOUNDS) never picks up a stale file
#define SPV_INLINE_VER 1
#define SPV_SEP SWR_SEP   // host/swr_fs.h
static void inl_fix(char *p) {   // the cache folder may be written with backslashes (nxs_rt.c's own reads convert them)
#ifndef _WIN32
    for (; *p; p++) if (*p == '\\') *p = '/';
#else
    (void)p;
#endif
}
static void inl_path(char *p, size_t n, const char *key, uint64_t h) {
    snprintf(p, n, "%s" SPV_SEP "vk" SPV_SEP "inl" SPV_SEP "%s-%016llx-v%d.spv", nxs_rt_cache_dir(), key, (unsigned long long)h, SPV_INLINE_VER); inl_fix(p);
}
static uint32_t *inl_read(const char *path, size_t *out_n) {
    FILE *f = swr_fopen(path, "rb"); if (!f) return NULL;
    uint32_t *o = NULL; long sz = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1; rewind(f);
    if (sz > 20 && sz % 4 == 0 && (o = malloc((size_t)sz)) && fread(o, 1, (size_t)sz, f) == (size_t)sz && o[0] == 0x07230203u) *out_n = (size_t)sz / 4;
    else { free(o); o = NULL; }
    fclose(f); return o;
}
static void inl_write(const char *path, const uint32_t *w, size_t nw) {   // a temporary file renamed into place: the two prewarm threads never see half a file
    char dir[1200]; snprintf(dir, sizeof dir, "%s" SPV_SEP "vk" SPV_SEP "inl", nxs_rt_cache_dir()); inl_fix(dir); swr_mkdir(dir);
    char tmp[1300]; snprintf(tmp, sizeof tmp, "%s.tmp%p", path, (void *)&tmp);
    FILE *f = swr_fopen(tmp, "wb"); if (!f) return;
    int ok = fwrite(w, 4, nw, f) == nw; ok = fclose(f) == 0 && ok;
    if (!ok || !swr_rename(tmp, path)) swr_remove(tmp);
}
static uint32_t *spv_inline_calls(const char *key, const uint32_t *w, size_t nw, size_t *out_n) {   // NULL: keep w
    size_t calls = 0;
    for (size_t i = 5; i < nw; ) { uint32_t op = w[i] & 0xffff, n = w[i] >> 16; if (!n || i + n > nw) return NULL; if (op == 57) calls++; i += n; }   // OpFunctionCall
    if (!calls) return NULL;
    uint64_t h = 1469598103934665603ull; for (size_t i = 0; i < nw; i++) h = (h ^ w[i]) * 1099511628211ull;
    char path[1300]; inl_path(path, sizeof path, key, h);
    { static _Atomic uint64_t hits; uint32_t *c = inl_read(path, out_n);
      if (c) { uint64_t m = ++hits; if (m == 1 || m % 500 == 0) VKLOG("shaders: %llu compute shaders' inlined modules read from the cache so far (vk/inl; NXRT_VK_CS_INLINE)", (unsigned long long)m); return c; } }
    if (!spvo_load()) return NULL;
    uint64_t t0 = now_ns(); uint32_t *o = NULL;
    spv_optimizer_t *opt = g_spvo.create(25);   // SPV_ENV_VULKAN_1_3
    spvo_options opts = g_spvo.ocreate(); spvo_binary_t *b = NULL;
    if (opt && opts && g_spvo.reg(opt, "--merge-return") && g_spvo.reg(opt, "--inline-entry-points-exhaustive") && g_spvo.reg(opt, "--eliminate-dead-functions")
        && g_spvo.run(opt, w, nw, &b, opts) == 0 && b && b->code && b->wordCount > 5 && (o = malloc(b->wordCount * 4))) {
        memcpy(o, b->code, b->wordCount * 4); *out_n = b->wordCount;
        inl_write(path, o, *out_n);
    }
    if (b) g_spvo.bdestroy(b);
    if (opts) g_spvo.odestroy(opts);
    if (opt) g_spvo.destroy(opt);
    static _Atomic uint64_t mods, fails, ns; uint64_t m = o ? ++mods : 0; ns += now_ns() - t0;
    if (!o) { if (fails++ < 4) VKRED("shader %s: its %zu helper calls could not be inlined (NXRT_VK_CS_INLINE); compiled as translated", key, calls); }
    else if (m == 1 || m % 200 == 0 || now_ns() - t0 > 2000000000ull)
        VKLOG("shader %s: %zu helper calls inlined in %.1f s, %zu -> %zu words (%llu compute shaders so far, %.1f s in all; NXRT_VK_CS_INLINE)", key, calls,
              (now_ns() - t0) / 1e9, nw, *out_n, (unsigned long long)m, ns / 1e9);
    return o;
}

vks_shader *vksh_make(const char *key, const uint8_t *spv, size_t spv_size, const char *json, size_t json_size, const char **why) {
    *why = NULL;
    vj *j = vj_parse(json, json_size);
    if (!j) { *why = "its reflection is not JSON"; return NULL; }
    vks_shader *s = calloc(1, sizeof *s);
    snprintf(s->key, sizeof s->key, "%s", key);
    s->stage = stage_of(vj_str(vj_get(j, "stage"), ""));
    { const char *st = vj_str(vj_get(j, "stage"), ""); s->mesh = !strcmp(st, "ts") ? 1 : !strcmp(st, "ms") ? 2 : 0; }
    { const vj *fs_ = vj_get(j, "first_store"); for (int i = 0; fs_ && i < fs_->n && s->nfirst < 8; i++) { const vj *e = vj_at(fs_, i);
        s->first[s->nfirst].reg = (int)vj_int(vj_get(e, "reg"), 0); s->first[s->nfirst].word = (uint32_t)vj_int(vj_get(e, "word"), 0); s->first[s->nfirst].value = (uint32_t)vj_int(vj_get(e, "value"), 0); s->nfirst++; } }
    if (s->stage < 0) { *why = "unknown stage"; goto fail; }
    s->set = vksh_set_of(s->stage);
    size_t nw = spv_size / 4;
    uint32_t *w = malloc(spv_size); memcpy(w, spv, spv_size);
    { const char *od = getenv("NXRT_VK_SPV_DIR");   // test switch: <dir>/<key>.spv replaces the translated module (same interface; the edits below still apply)
      if (od && *od) { char p[1200]; snprintf(p, sizeof p, "%s" SWR_SEP "%s.spv", od, key); FILE *f = swr_fopen(p, "rb");
        if (f) { fseek(f, 0, SEEK_END); long fl = ftell(f); fseek(f, 0, SEEK_SET); uint32_t *ow = fl > 20 && !(fl & 3) ? malloc((size_t)fl) : NULL;
            if (ow && fread(ow, 1, (size_t)fl, f) == (size_t)fl && ow[0] == 0x07230203u) { free(w); w = ow; nw = (size_t)fl / 4; VKLOG("shader %s: SPIR-V replaced from %s (%ld bytes)", key, p, fl); } else free(ow);
            fclose(f); } } }
    if (vkspv_set_descriptor_set(w, nw, (uint32_t)s->set) < 0) { free(w); *why = "malformed SPIR-V"; goto fail; }
    // c13 (2026-12-08): a passthrough geometry shader on a chip without VK_NV_geometry_shader_passthrough becomes an ordinary one (vk_gs_pt.c;
    // Donkey Kong Bananza's terrain on AMD). NVIDIA keeps the module as translated. NXRT_VK_GS_PT_EMU=0: refused as before
    if (s->stage == VKS_GS && !g_vk.has.gs_passthrough_nv) {
        static int on = -1; if (on < 0) { const char *e = getenv("NXRT_VK_GS_PT_EMU"); on = !(e && *e == '0'); }
        size_t gn = 0; int fwd = 0; uint32_t *gw = on ? vkspv_gs_passthrough_emu(w, nw, &gn, &fwd) : NULL;
        if (gw) { free(w); w = gw; nw = gn; static _Atomic int said; if (said++ < 16)
            VKLOG("shader %s: passthrough geometry shader made an ordinary one (%d forwarded input%s; the chip has no VK_NV_geometry_shader_passthrough)", key, fwd, fwd == 1 ? "" : "s"); }
    }
    { const char *miss = spv_missing_cap(w, nw);
      if (miss) { free(w); static char b[16][192]; static _Atomic int bi; char *o = b[bi++ & 15];
          snprintf(o, 192, "it needs %s, which this graphics chip does not have", miss); *why = o; goto fail; } }
    { static int oob = -1; if (oob < 0) { const char *e = getenv("NXRT_VK_OOB_FIX"); oob = !(e && *e == '0'); }   // =0: the module as translated
      if (oob) { int nf = 0; size_t fn = vkspv_fix_oob_extract(&w, nw, &nf);
          if (nf) { nw = fn; static _Atomic int shaders; int k = ++shaders;
              if (k <= 8 || k % 50 == 0) VKLOG("shader %s: %d read%s past the end of a vector made 0, or 1 for a size query (a texture the translator had no type for; %d shaders so far)", key, nf, nf > 1 ? "s" : "", k); } } }
    if (!g_vk.has.maint8) { int nd = 0; size_t dn = vkspv_strip_dyn_offset(w, nw, &nd);
        if (nd) { nw = dn; static _Atomic int shaders; int k = ++shaders;
            if (k <= 8 || k % 50 == 0) VKLOG("shader %s: %d computed sample offset%s dropped (the device has no maintenance8; %d shaders so far)", key, nd, nd > 1 ? "s" : "", k); } }
    { static int ni = -1; if (ni < 0) { const char *e = getenv("NXRT_VK_NO_INVARIANT"); ni = e && *e == '1'; } if (ni && s->stage == VKS_VS) nw = vkspv_strip_invariant(w, nw); }
    if (s->stage != VKS_FS && s->stage != VKS_CS && g_vk.props.limits.maxCombinedClipAndCullDistances) {
        size_t tn = vkspv_trim_cull(&w, nw, g_vk.props.limits.maxCombinedClipAndCullDistances);
        if (tn) nw = tn; else { static int n; if (n++ < 4) VKRED("shader %s: more clip and cull distances than the device takes, and the cull ones are used", key); }
    }
    static int ballot_fix = -1;   // NXRT_VK_BALLOT_FIX=0 leaves the ballots as translated (to compare)
    if (ballot_fix < 0) { const char *e = getenv("NXRT_VK_BALLOT_FIX"); ballot_fix = !(e && *e == '0'); }
    if (ballot_fix) {
        int nb = 0; size_t bn = vkspv_ballot_per_lane(&w, nw, &nb);
        if (nb) { nw = bn; VKLOG("shader %s: %d subgroup ballot%s for a counter made per lane (RTX 50 hang, #12)", key, nb, nb > 1 ? "s" : ""); }
    }
    static int ubo_clamp = -1;   // NXRT_VK_UBO_CLAMP=1: uniform array indexes computed at run time held to the array (the GPU freeze, step 5b)
    if (ubo_clamp < 0) { const char *e = getenv("NXRT_VK_UBO_CLAMP"); ubo_clamp = e && *e == '1'; }
    { static int on = -1; if (on < 0) { const char *e = getenv("NXRT_VK_CAS_COHERENT"); on = e && atoi(e) != 0; }
      size_t cn = 0; int nc = 0; uint32_t *cw = on ? spv_cas_coherent(w, nw, &cn, &nc) : NULL;
      if (cw) { free(w); w = cw; nw = cn; static _Atomic int said; if (said++ < 4) VKLOG("shader %s: compare-and-swap loops, %d storage buffers made coherent and volatile (NXRT_VK_CAS_COHERENT=1: on)", key, nc); } }
    if (ubo_clamp) {
        size_t cn = 0; int nc = 0; uint32_t *cw = vkspv_clamp_ubo(w, nw, &cn, &nc);
        if (cw) { free(w); w = cw; nw = cn; static _Atomic uint64_t ns, nidx; uint64_t k2 = atomic_fetch_add(&ns, 1) + 1, i2 = atomic_fetch_add(&nidx, (uint64_t)nc) + (uint64_t)nc;
            if (k2 <= 4 || !(k2 % 500)) VKLOG("uniform indexes held to their arrays: shader %s, %d (%llu shaders, %llu indexes so far)", key, nc, (unsigned long long)k2, (unsigned long long)i2); }
    }
    // bindings
    const vj *bs = vj_get(j, "bindings");
    s->nb = bs ? bs->n : 0; s->b = calloc(s->nb ? s->nb : 1, sizeof *s->b);
    VkDescriptorSetLayoutBinding *lb = calloc(s->nb ? s->nb : 1, sizeof *lb);
    int nlb = 0, npoolv = 0; uint32_t poolv[8], poolb[8];
    for (int i = 0; i < s->nb; i++) {
        const vj *e = vj_at(bs, i), *nv = vj_get(e, "nvn"); vks_bind *b = &s->b[i];
        b->binding = (uint32_t)vj_int(vj_get(e, "binding"), 0); b->count = (uint32_t)vj_int(vj_get(e, "count"), 1);
        b->type = desc_type(vj_str(vj_get(e, "descriptor"), ""));
        if (vj_int(vj_get(e, "set"), 0) != 0) { *why = "a descriptor outside set 0"; free(w); free(lb); goto fail; }
        if (b->type == VK_DESCRIPTOR_TYPE_MAX_ENUM) { *why = "an unknown descriptor type"; free(w); free(lb); goto fail; }
        const char *k = vj_str(vj_get(nv, "kind"), "?");
        b->reg = (int16_t)vj_int(vj_get(nv, "reg"), 0); b->bank = (uint8_t)vj_int(vj_get(nv, "bank"), 0);
        b->kind = !strcmp(k, "support") ? VKB_SUPPORT : !strcmp(k, "cbuf") ? VKB_CBUF : !strcmp(k, "c1") ? VKB_C1 : !strcmp(k, "drvcb") ? VKB_DRV : !strcmp(k, "sbuf") ? VKB_SBUF :
                  !strcmp(k, "tex") ? VKB_TEX : !strcmp(k, "tbuf") ? VKB_TBUF : !strcmp(k, "img") ? VKB_IMG : !strcmp(k, "ubo_ptr") ? VKB_UBOP : !strcmp(k, "sbuf_ubo") ? VKB_SBUF_UBO :
                  !strcmp(k, DMSH_KIND_GMEM_MAP) ? VKB_GMEM_MAP : !strcmp(k, DMSH_KIND_GMEM_LOG) ? VKB_GMEM_LOG :
                  !strcmp(k, DMSH_KIND_TEX_POOL) ? VKB_TEX_POOL : !strcmp(k, DMSH_KIND_SAMP_POOL) ? VKB_SAMP_POOL : !strcmp(k, "payload_buf") ? VKB_PAYBUF : VKB_UNKNOWN;
        // Reflections made before nxs_refl.py named them: the translator's sentinel uniform slot (DMSH_GMEM_MAP_CB_SLOT) read as a storage buffer kept in uniform slot 252
        if (b->kind == VKB_SBUF_UBO && b->reg == DMSH_GMEM_MAP_CB_SLOT - 3) b->kind = vj_int(vj_get(nv, "off"), 0) == DMSH_GMEM_LOG_CB_OFFSET * 4 ? VKB_GMEM_LOG : VKB_GMEM_MAP;
        // Arrays of texture handles the shader indexes at run time (2026-12-07): tex_ubo = the handles in the game's uniform slot reg from byte off,
        // tex_c2a = in the c2 handle table from byte off; element k = the word at off + 8 k (Ocarina of Time's 6a550ea91da18723 computes
        // byte offset / 8; nxs_refl.py sizes the array to the 64 KiB of a uniform buffer or to the end of c2). vk_replay.c tex_arr_fill writes them.
        // NXRT_VK_TEX_ARRAYS=0: left unknown, bound as empty, as before
        if ((!strcmp(k, DMSH_KIND_TEX_UBO) || !strcmp(k, DMSH_KIND_TEX_C2A)) && (b->type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || b->type == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE)) {
            static int on = -1; if (on < 0) { const char *e = getenv("NXRT_VK_TEX_ARRAYS"); on = !(e && *e == '0'); VKLOG("texture handle arrays (tex_ubo, tex_c2a): %s (NXRT_VK_TEX_ARRAYS)", on ? "bound" : "left empty"); }
            if (on) {
                b->kind = !strcmp(k, DMSH_KIND_TEX_UBO) ? VKB_TEX_UBO : VKB_TEX_C2A;
                if (b->kind == VKB_TEX_UBO && (b->reg < 0 || b->reg >= 16)) b->kind = VKB_UNKNOWN;
            }
        }
        if (b->kind == VKB_UNKNOWN) { static int n; if (n++ < 16) VKRED("shader %s binding %u: kind %s is not replayed yet (bound as empty)", key, b->binding, k); }
        b->rw = vj_true(vj_get(nv, "rw")); b->c0_off = (uint16_t)vj_int(vj_get(nv, "c0_offset"), 0);
        if (b->kind == VKB_SBUF_UBO || b->kind == VKB_TEX_UBO || b->kind == VKB_TEX_C2A) b->c0_off = (uint16_t)vj_int(vj_get(nv, "off"), 0);   // sbuf_ubo: where in uniform slot reg the buffer's address and size are; tex arrays: element 0's handle word
        const vj *sm = vj_get(nv, "sampler");
        if (sm) { const char *sk = vj_str(vj_get(sm, "kind"), ""); b->samp_reg = (int16_t)vj_int(vj_get(sm, "reg"), 0);
            b->samp_kind = !strcmp(sk, "samp_tex") ? VKB_SAMP_TEX : !strcmp(sk, "samp") ? VKB_SAMP_SLOT : !strcmp(sk, "samp_id") ? VKB_SAMP_ID : VKB_SAMP_NONE;
            if (b->kind == VKB_TEX_UBO && !strcmp(sk, DMSH_KIND_SAMP_UBO)) {   // a combined handle: its sampler ID is in the same word (bits 20-31)
                if (b->samp_reg != b->reg || vj_int(vj_get(sm, "off"), 0) != b->c0_off) { static int n; if (n++ < 8) VKRED("shader %s binding %u: a texture array whose samplers are in another word (not replayed: each element's own handle gives it)", key, b->binding); }
                b->samp_kind = VKB_SAMP_TEX; } }
        else if (b->type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) { b->samp_kind = VKB_SAMP_TEX; b->samp_reg = b->reg; }
        vkspv_img im; b->vtype = VK_IMAGE_VIEW_TYPE_2D;
        if (!vkspv_image_of(w, nw, b->binding, &im) && im.is_image) { b->dim = im.dim; b->vtype = view_type(im.dim, im.arrayed); b->ct = im.ct; b->depth = im.depth; b->ms = im.ms; b->dref = im.dref; b->plain = im.plain; }
        if (b->kind == VKB_TEX_POOL || b->kind == VKB_SAMP_POOL) {   // into the pool set (above), out of this shader's own
            int pb = b->kind == VKB_SAMP_POOL ? 0 : vksh_pool_binding(b->vtype); uint32_t var = spv_var_of_binding(w, nw, b->binding);
            if (pb < 0 || !var || npoolv == 8 || !vksh_pool_dsl()) { *why = pb < 0 ? "a texture pool of a view type the pool set has not" : "a texture pool binding that cannot be served"; free(w); free(lb); goto fail; }
            poolv[npoolv] = var; poolb[npoolv++] = (uint32_t)pb; s->pool = 1;
            continue;
        }
        lb[nlb++] = (VkDescriptorSetLayoutBinding){b->binding, b->type, b->count, (VkShaderStageFlags)vksh_stage_bit(s), NULL};
    }
    for (int i = 0; i < npoolv; i++) spv_move_var(w, nw, poolv[i], VKSH_POOL_SET, poolb[i]);
    // Compact binding numbers. The translator numbers bindings by adding up array lengths, so whatever follows a texture pool array
    // (1,048,576 images) lands past binding 2,000,000 (Ocarina of Time: fp_c4 at 2101267). The pool arrays leave this set above, but
    // the numbers after them stayed, and NVIDIA's driver sizes a pipeline layout's tables by the highest binding: ~125 ms and tens to
    // hundreds of MB of host memory per layout, never given back (the memory that took the machine). Bindings from 65536 up get the
    // next free numbers, in the module (its Binding decorations), this set's layout and the table the replay writes descriptors by.
    { uint32_t next = 0; int big = 0;
      for (int i = 0; i < nlb; i++) { if (lb[i].binding < 65536) { if (lb[i].binding + 1 > next) next = lb[i].binding + 1; } else big = 1; }
      for (int i = 0; big && i < nlb; i++) if (lb[i].binding >= 65536) {
          uint32_t old = lb[i].binding, nb = next++;
          spv_rebind(w, nw, old, nb); lb[i].binding = nb;
          for (int k = 0; k < s->nb; k++) if (s->b[k].binding == old && s->b[k].kind != VKB_TEX_POOL && s->b[k].kind != VKB_SAMP_POOL) s->b[k].binding = nb;
      }
      if (big) { static _Atomic int said; if (!said++) VKLOG("shader %s: binding numbers past 65535 compacted (the first of such shaders; NVIDIA layouts sized by the highest binding)", key); } }
    for (int i = 0; i < npoolv; i++) { uint32_t *pw = spv_pool_len(w, &nw, poolv[i], vksh_pool_images());
        if (pw) w = pw; else { static int said; if (!said++) VKLOG("shader %s: a pool array keeps its declared length (its length constant was not found)", s->key); } }
    // interface
    const vj *in = vj_get(j, "inputs");
    for (int i = 0; in && i < in->n && s->stage == VKS_VS && s->nin < 32; i++) {
        const vj *e = vj_at(in, i);
        s->in[s->nin].loc = (uint8_t)vj_int(vj_get(e, "location"), 0); s->in[s->nin].ct = (uint8_t)ct_of(vj_str(vj_get(e, "type"), "float"));
        s->in[s->nin].ncomp = (uint8_t)vj_int(vj_get(e, "components"), 4); s->nin++;
    }
    const vj *out = vj_get(j, "outputs");
    for (int i = 0; out && i < out->n && s->stage == VKS_FS; i++) {
        const vj *e = vj_at(out, i); int l = vj_int(vj_get(e, "location"), -1);
        if (l >= 0 && l < 8) { s->out_mask |= 1u << l; s->out_ct[l] = (uint8_t)ct_of(vj_str(vj_get(e, "type"), "float")); }
    }
    { const vj *nt = vj_get(vj_get(j, "translator"), "notes");   // the translator's note of a load at an address the shader read from memory
      for (int i = 0; nt && i < nt->n && !s->gmem_load; i++) { const char *t = vj_str(vj_at(nt, i), ""); if (strstr(t, "\"Load\" traced to no storage buffer")) s->gmem_load = 1; } }
    const vj *ls = vj_get(j, "local_size");
    for (int i = 0; i < 3; i++) s->local[i] = (uint32_t)vj_int(vj_at(ls, i), 1);
    const vj *dr = vj_get(j, "drv_reads");
    for (int i = 0; dr && i < dr->n; i++) { int bank = atoi(dr->keys[i]); if (bank >= 0 && bank < 3) s->drv_read[bank] = 1; }
    const vj *s2 = vj_get(j, "s2_compute_layout");
    if (s2) { s->s2cs = 1; s->s2_ssbo_base = (uint32_t)vj_int(vj_get(s2, "ssbo_base"), 0); s->s2_tex_base = (uint32_t)vj_int(vj_get(s2, "tex_base"), 0); s->s2_ntex = (uint32_t)vj_int(vj_get(s2, "n_tex"), 0); }
    // c1: the bytes nxshader took from the shader's record (its translation job), published beside the reflection
    int has_c1 = 0; for (int i = 0; i < s->nb; i++) has_c1 |= s->b[i].kind == VKB_C1;
    if (has_c1) {
        const char *hex = vj_str(vj_get(j, "c1"), NULL);
        if (!hex) { s->c1_missing = 1; static int n; if (n++ < 8) VKRED("shader %s reads its c1 segment but the reflection has no \"c1\" (an older nxshader publish): it reads zeros", key); }
        else {
            size_t hl = strlen(hex) / 2; uint8_t *c1 = malloc(hl ? hl : 1);
            for (size_t k = 0; k < hl; k++) { int a = hexval(hex[2 * k]), b = hexval(hex[2 * k + 1]); c1[k] = (uint8_t)(a < 0 || b < 0 ? 0 : a * 16 + b); }
            if (hl && c1_store(s, c1, (uint32_t)hl)) VKRED("shader %s: no memory for its c1 segment", key);
            free(c1);
        }
    }
    // NXRT_VK_HILITE=<file of keys, one per line>: those pixel shaders draw their line number as a flat colour, read back with NXRT_VK_TD_PASSES: which material is which pixel
    if (s->stage == VKS_FS && getenv("NXRT_VK_HILITE")) {
        static char *keys; static long nk;
        if (!keys) { FILE *h = swr_fopen(getenv("NXRT_VK_HILITE"), "rb"); if (h) { fseek(h, 0, SEEK_END); nk = ftell(h); fseek(h, 0, SEEK_SET); keys = calloc(1, nk + 1); fread(keys, 1, nk, h); fclose(h); } }
        const char *hit = keys ? strstr(keys, key) : NULL;
        if (hit) {
            uint32_t id = (uint32_t)((hit - keys) / 17), bits[3];
            for (int i = 0; i < 3; i++) { float v = 1.0f + (float)((id >> (5 * i)) & 31) / 32.0f; memcpy(&bits[i], &v, 4); }
            static const uint32_t head[] = {0x07230203, 0x00010300, 0, 14, 0, 0x00020011, 1, 0x0003000E, 0, 1, 0x0006000F, 4, 1, 0x6E69616D, 0, 2, 0x00030010, 1, 7, 0x00040047, 2, 30, 0,
                                            0x00020013, 3, 0x00030021, 4, 3, 0x00030016, 5, 32, 0x00040017, 6, 5, 4, 0x00040020, 7, 3, 6, 0x0004003B, 7, 2, 3};
            enum { HN = sizeof head / 4 };
            uint32_t *m = malloc((HN + 36) * 4); memcpy(m, head, sizeof head); uint32_t n = HN;
            for (int i = 0; i < 3; i++) { m[n++] = 0x0004002B; m[n++] = 5; m[n++] = 8 + i; m[n++] = bits[i]; }
            m[n++] = 0x0004002B; m[n++] = 5; m[n++] = 11; m[n++] = 0x3F800000;
            m[n++] = 0x0007002C; m[n++] = 6; m[n++] = 12; m[n++] = 8; m[n++] = 9; m[n++] = 10; m[n++] = 11;
            m[n++] = 0x00050036; m[n++] = 3; m[n++] = 1; m[n++] = 0; m[n++] = 4; m[n++] = 0x000200F8; m[n++] = 13; m[n++] = 0x0003003E; m[n++] = 2; m[n++] = 12; m[n++] = 0x000100FD; m[n++] = 0x00010038;
            free(w); w = m; nw = n;
        }
    }
    // NXRT_VK_NOINLINE=<words> (default 100000, 0 off): a function whose calls would add that many words when inlined (calls x its size, 2 calls or more,
    // 1000 words or more) is marked DontInline for the driver. The translator's raw global memory load is a ~4,700-word function a shader calls up to
    // hundreds of times; NVIDIA inlines every call: 16-22 s per mesh pipeline, 6 s for a vertex shader, about 1 s and 0.4 s with the calls kept
    // (tools/pipe_bench, no caches). Below the threshold inlining was as fast or faster (compute shaders with a few such loads)
    { static long lim = -1; if (lim < 0) { const char *e = getenv("NXRT_VK_NOINLINE"); lim = e && *e ? atol(e) : 100000; }
      uint32_t bound = nw > 3 ? w[3] : 0;
      // NXRT_VK_NOINLINE_STAGES: the stages it applies to (t task, m mesh, v vertex, f fragment, c compute, g other; default all)
      static char stg[16] = "?"; if (stg[0] == '?') { const char *e = getenv("NXRT_VK_NOINLINE_STAGES"); snprintf(stg, sizeof stg, "%s", e && *e ? e : "v"); }   // vertex only by default: as calls, compute shaders flickered (Hyrule Field bloom and particles every other frame) and mesh shaders drew stray glow sprites every other frame; vertex shaders measured identical frames
      char sc = s->mesh == 1 ? 't' : s->mesh == 2 ? 'm' : s->stage == VKS_VS ? 'v' : s->stage == VKS_FS ? 'f' : s->stage == VKS_CS ? 'c' : 'g';
      if (!strchr(stg, sc)) bound = 0;
      if (lim > 0 && bound) {
          // A function with subgroup operations, barriers, atomics, derivatives or implicit-LOD sampling (or calling one) keeps being inlined: the translated
          // code counts on the warp staying together as on Maxwell, which inlining kept and a real call did not (a culling compute shader's ballot
          // helpers as calls: Hyrule Field's bloom and particles alternated every frame)
          uint32_t *calls = calloc(bound, 4), *size = calloc(bound, 4); uint8_t *spec = calloc(bound, 1);
          uint32_t cur = 0, start = 0; int marked = 0, nedge = 0, cap = 0; uint32_t (*edge)[2] = NULL;
          for (uint32_t i = 5; calls && size && spec && i < nw && (w[i] >> 16); i += w[i] >> 16) {
              uint32_t op = w[i] & 0xffff;
              if (op == 57 && i + 3 < nw && w[i + 3] < bound) { calls[w[i + 3]]++;
                  if (cur) { if (nedge == cap) { cap = cap ? 2 * cap : 256; edge = realloc(edge, (size_t)cap * sizeof *edge); } edge[nedge][0] = cur; edge[nedge][1] = w[i + 3]; nedge++; } }
              else if (op == 54 && i + 2 < nw && w[i + 2] < bound) { cur = w[i + 2]; start = i; }
              else if (op == 56 && cur) { size[cur] = i - start; cur = 0; }
              else if (cur && ((op >= 207 && op <= 215) || (op >= 224 && op <= 242) || (op >= 261 && op <= 271) || (op >= 333 && op <= 366) ||
                               (op >= 4421 && op <= 4432) || op == 87 || op == 89 || op == 91 || op == 93 || op == 105 || op == 5380 || op == 5381)) spec[cur] = 1;
          }
          for (int ch = 1; ch && spec;) { ch = 0; for (int e = 0; e < nedge; e++) if (spec[edge[e][1]] && !spec[edge[e][0]]) { spec[edge[e][0]] = 1; ch = 1; } }
          for (uint32_t i = 5; calls && size && spec && i < nw && (w[i] >> 16); i += w[i] >> 16)
              if ((w[i] & 0xffff) == 54 && i + 3 < nw && w[i + 2] < bound) { uint32_t f = w[i + 2];
                  if (!spec[f] && calls[f] >= 2 && size[f] >= 1000 && (uint64_t)calls[f] * size[f] >= (uint64_t)lim) { w[i + 3] = (w[i + 3] & ~1u) | 2u; marked++; } }
          free(calls); free(size); free(spec); free(edge);
          // NXRT_VK_MAXRECONV (default 1): a module with functions kept as calls asks for maximal reconvergence (SPV_KHR_maximal_reconvergence,
          // MaximallyReconvergesKHR): its threads come back together after a call and a branch as Maxwell's warp did, which the translated code's
          // votes, ballots and shuffles count on. 0 off, 2 every module
          static int mrc = -1; if (mrc < 0) { const char *e = getenv("NXRT_VK_MAXRECONV"); mrc = e && *e ? atoi(e) : 0; }   // off by default: it did not stop the compute or mesh artefacts
          if (g_vk.has.max_reconv && (mrc == 2 || (mrc == 1 && marked))) {
              uint32_t capend = 0, mdend = 0, entry = 0;
              for (uint32_t i = 5; i < nw && (w[i] >> 16); i += w[i] >> 16) { uint32_t op = w[i] & 0xffff;
                  if (op == 17) capend = i + (w[i] >> 16);
                  else if (op == 15) { mdend = i + (w[i] >> 16); if (!entry) entry = w[i + 2]; }
                  else if (op == 16 || op == 331) mdend = i + (w[i] >> 16);
                  else if (op == 54) break; }
              if (capend && mdend > capend && entry) {
                  static const char ext[] = "SPV_KHR_maximal_reconvergence"; uint32_t sw = (uint32_t)(sizeof ext + 3) / 4;
                  uint32_t add = 1 + sw + 3, *nwv = malloc((nw + add) * 4), k = 0;
                  memcpy(nwv, w, capend * 4); k = capend;
                  nwv[k++] = (1 + sw) << 16 | 10; memset(nwv + k, 0, sw * 4); memcpy(nwv + k, ext, sizeof ext); k += sw;   // OpExtension (10)
                  memcpy(nwv + k, w + capend, (mdend - capend) * 4); k += mdend - capend;
                  nwv[k++] = 3u << 16 | 16; nwv[k++] = entry; nwv[k++] = 6023;                                              // OpExecutionMode MaximallyReconvergesKHR
                  memcpy(nwv + k, w + mdend, (nw - mdend) * 4); k += nw - mdend;
                  free(w); w = nwv; nw = k;
                  static _Atomic int said; if (!said++) VKLOG("shader %s: maximal reconvergence asked for (NXRT_VK_MAXRECONV=%d; the first such shader)", s->key, mrc);
              }
          }
          if (marked) { static _Atomic uint64_t n; uint64_t k = ++n; if (k == 1 || k % 500 == 0) VKLOG("shader %s: %d functions kept as calls (DontInline, NXRT_VK_NOINLINE=%ld; %llu shaders so far)", s->key, marked, lim, (unsigned long long)k); }
      } }
    // Vulkan objects
    // NaN-dropping min / max / saturate. Maxwell's FMNMX returns the operand that is not NaN and .SAT turns NaN into 0; the translator's GLSL.std.450 FMin /
    // FMax / FClamp leave NaN undefined: NVIDIA happens to return the other operand, AMD returns the NaN, and one NaN pixel then spreads through bloom, temporal
    // and exposure passes (Splatoon on the Radeon 890M: scene black in handheld mode, washed out docked; Longshot "amd-fix, Lichii #432/#437", dkb-pc-recomp
    // maxwell.md 3.1). FMin 37 -> NMin 79, FMax 40 -> NMax 80, FClamp 43 -> NClamp 81 (same operands). Default on for non-NVIDIA GPUs (NVIDIA already behaves so,
    // and a rewrite there would only invalidate its pipeline cache); NXRT_VK_NAN_MINMAX=0/1 overrides
    { static int on = -1; if (on < 0) { const char *e = getenv("NXRT_VK_NAN_MINMAX"); on = e && *e ? *e != '0' : g_vk.props.vendorID != 0x10de;
        VKLOG("shaders: min / max / saturate %s (NXRT_VK_NAN_MINMAX)", on ? "drop NaN as Maxwell (NMin / NMax / NClamp)" : "as translated (FMin / FMax / FClamp)"); }
      if (on) { uint32_t glsl = 0; uint64_t nrw = 0;
        for (size_t i = 5; i < nw; ) { uint32_t op = w[i] & 0xffff, n = w[i] >> 16; if (!n || i + n > nw) break;
            if (op == 11 && n >= 3 && !memcmp(&w[i + 2], "GLSL.std.450", 12)) glsl = w[i + 1];
            else if (op == 12 && n >= 5 && glsl && w[i + 3] == glsl) { uint32_t *x = &w[i + 4]; if (*x == 37) { *x = 79; nrw++; } else if (*x == 40) { *x = 80; nrw++; } else if (*x == 43) { *x = 81; nrw++; } }
            i += n; }
        (void)nrw; } }
    // Out-of-bounds texel fetches answer zero (spv_fetch_bounds). Default on for non-NVIDIA GPUs (NVIDIA's answer zero already); NXRT_VK_FETCH_BOUNDS=0 off,
    // 1 texel fetches, 2 storage image reads (OpImageRead) as well
    { static int lvl = -1; if (lvl < 0) { const char *e = getenv("NXRT_VK_FETCH_BOUNDS"); lvl = e && *e ? atoi(e) : g_vk.props.vendorID != 0x10de;
        VKLOG("shaders: out-of-bounds %s (NXRT_VK_FETCH_BOUNDS=%d)", lvl >= 2 ? "texel fetches and storage image reads answer 0" : lvl ? "texel fetches answer 0" : "fetches as translated", lvl); }
      if (lvl > 0) { size_t fn_ = 0; int fc = 0, fsk = 0; uint32_t *fw = spv_fetch_bounds(w, nw, lvl >= 2, &fn_, &fc, &fsk);
        if (fw) { free(w); w = fw; nw = fn_; }
        static _Atomic uint64_t tot, totsk, mods; if (fc || fsk) { uint64_t m = ++mods; tot += (uint64_t)fc; totsk += (uint64_t)fsk;
            if (fsk && totsk == (uint64_t)fsk) VKLOG("shader %s: %d fetches left unchecked (NXRT_VK_FETCH_BOUNDS: a form the check does not handle; the first such shader)", s->key, fsk);
            if (m == 1 || m % 500 == 0) VKLOG("shaders: %llu fetches bounds-checked, %llu left, in %llu shaders so far (NXRT_VK_FETCH_BOUNDS)", (unsigned long long)tot, (unsigned long long)totsk, (unsigned long long)m); } } }
    // gl_Position Invariant (vertex, geometry, tessellation and mesh stages). Games draw a depth pre-pass, then the colour pass with depth EQUAL; Maxwell computes the
    // same position both times, AMD's compiler may not without Invariant, and the colour pass is then rejected in spots (holes onto the bright sky, blown up by bloom:
    // Longshot "amd-fix", NX2navi patch 0007). After each BuiltIn Position decoration (OpDecorate var / OpMemberDecorate block member) its Invariant one.
    // Default on for every GPU since 2026-12-03 (was: non-NVIDIA only): NVIDIA's compiler does it too. RTX 5080 Laptop, driver 615.78, Ocarina of Time's
    // Kokiri Forest: one purple flower at a time flashed pure white with a bloom halo for single frames, every few seconds, on runtimes from 12-01 and
    // 12-03; with only this on, none in 40 captures (research/white-flowers-2026-12-03.md). NXRT_VK_POS_INVARIANT=0/1 overrides
    { static int on = -1; if (on < 0) { const char *e = getenv("NXRT_VK_POS_INVARIANT"); on = e && *e ? *e != '0' : 1;
        VKLOG("shaders: gl_Position %s (NXRT_VK_POS_INVARIANT)", on ? "decorated Invariant" : "as translated"); }
      if (on && s->stage != VKS_FS && s->stage != VKS_CS && s->mesh != 1) {
        size_t at[4]; uint32_t add[4][4]; int na = 0;
        for (size_t i = 5; i < nw && na < 4; ) { uint32_t op = w[i] & 0xffff, n = w[i] >> 16; if (!n || i + n > nw) break;
            if (op == 71 && n >= 4 && w[i + 2] == 11 && w[i + 3] == 0) { at[na] = i + n; add[na][0] = 71u | 3u << 16; add[na][1] = w[i + 1]; add[na][2] = 18; add[na][3] = 0; na++; }
            else if (op == 72 && n >= 5 && w[i + 3] == 11 && w[i + 4] == 0) { at[na] = i + n; add[na][0] = 72u | 4u << 16; add[na][1] = w[i + 1]; add[na][2] = w[i + 2]; add[na][3] = 18; na++; }
            else if (op == 54) break;
            i += n; }
        if (na) { size_t extra = 0; for (int k = 0; k < na; k++) extra += add[k][0] >> 16;
            uint32_t *nw2 = malloc((nw + extra) * 4);
            if (nw2) { size_t o = 0, from = 0; for (int k = 0; k < na; k++) { memcpy(nw2 + o, w + from, (at[k] - from) * 4); o += at[k] - from; from = at[k];
                    memcpy(nw2 + o, add[k], (add[k][0] >> 16) * 4); o += add[k][0] >> 16; }
                memcpy(nw2 + o, w + from, (nw - from) * 4); o += nw - from; free(w); w = nw2; nw = o; } } } }
    // Subgroup operations (OpCapability GroupNonUniform..Quad, 61-68): the translated code assumes Maxwell's 32-lane warps (SHFL, VOTE, ballots, the tensor-core
    // emulation's shuffles); vk_pipe.c pins such stages to 32 lanes where the driver allows it (RADV runs fragment shaders, and may run others, 64 wide)
    for (size_t i = 5; i < nw; ) { uint32_t op = w[i] & 0xffff, n = w[i] >> 16; if (!n) break;
        if (op == 17 && n >= 2 && w[i + 1] >= 61 && w[i + 1] <= 68) { s->sg_ops = 1; break; }
        if (op == 54) break;   // OpFunction: past the capabilities
        i += n; }
    // the generic interface (vksh_vout_variant): what a vertex shader writes, what a fragment shader reads
    if (s->stage == VKS_VS && !s->mesh) spv_interface(w, nw, 3, &s->vout_mask, NULL, NULL);
    else if (s->stage == VKS_FS) spv_interface(w, nw, 1, &s->fin_mask, s->fin_ct, s->fin_nc);
    if (s->stage == VKS_CS) {   // helper calls inlined first (spv_inline_calls)
        static int on = -1; if (on < 0) { const char *e = getenv("NXRT_VK_CS_INLINE"); on = e && *e ? *e != '0' : g_vk.props.vendorID != 0x10de; }
        size_t inl_n = 0; uint32_t *inl = on ? spv_inline_calls(s->key, w, nw, &inl_n) : NULL;
        if (inl) { free(w); w = inl; nw = inl_n; }
    }
    // fragment shaders: the components each colour output gets (target write masks), and the NaN guard in the base module only: its variants start from the
    // unguarded words, an integer target's output being a container of bits (fs_variant_l guards the float ones again)
    uint32_t *gw = NULL; size_t gn = 0;
    if (s->stage == VKS_FS) { s->out_comp = spv_out_components(w, nw);
        if (nan_guard_on()) { int gs = 0, gk = 0; gw = spv_nan_guard(w, nw, 0xff, &gn, &gs, &gk);
            static _Atomic uint64_t mods, tot, totk; if (gs || gk) { uint64_t m = ++mods; tot += (uint64_t)gs; totk += (uint64_t)gk;
                if (gk && totk == (uint64_t)gk) VKLOG("shader %s: %d colour stores left unguarded (NXRT_VK_NAN_GUARD: not a 32-bit float component; the first such shader)", s->key, gk);
                if (m == 1 || m % 500 == 0) VKLOG("shaders: %llu colour stores NaN-guarded, %llu left, in %llu fragment shaders so far (NXRT_VK_NAN_GUARD)", (unsigned long long)tot, (unsigned long long)totk, (unsigned long long)m); } } }
    else s->out_comp = 0xffffffffu;
    VkShaderModuleCreateInfo mci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, (gw ? gn : nw) * 4, gw ? gw : w};
    VkResult r = vk_module(&mci, &s->mod, s->key, "base");
    free(gw);
    s->spv_words = (uint32_t)nw;
    if (s->stage == VKS_VS || s->stage == VKS_FS) { s->words = w; s->nwords = nw; } else free(w);   // the sources of their variants
    if (r != VK_SUCCESS) { free(lb); *why = "vkCreateShaderModule failed"; goto fail; }
    VkDescriptorSetLayoutCreateInfo dci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, (uint32_t)nlb, lb};
    // texture handle arrays (VKB_TEX_UBO / VKB_TEX_C2A) are partially bound: the replay writes the elements that lie inside their buffer or table only
    VkDescriptorBindingFlags *lbf = NULL; VkDescriptorSetLayoutBindingFlagsCreateInfo bfi = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO, NULL, 0, NULL};
    if (g_vk.f12.descriptorBindingPartiallyBound)
        for (int i = 0; i < nlb; i++) for (int k = 0; k < s->nb; k++)
            if (s->b[k].binding == lb[i].binding && (s->b[k].kind == VKB_TEX_UBO || s->b[k].kind == VKB_TEX_C2A) && lb[i].descriptorCount > 1) {
                if (!lbf) lbf = calloc((size_t)nlb, sizeof *lbf);
                if (lbf) lbf[i] = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT;
                if (lbf) s->b[k].partial = 1;
            }
    if (lbf) { bfi.bindingCount = (uint32_t)nlb; bfi.pBindingFlags = lbf; dci.pNext = &bfi; }
    r = vkCreateDescriptorSetLayout(g_vk.dev, &dci, NULL, &s->dsl);
    free(lbf); free(lb);
    if (r != VK_SUCCESS) { *why = "vkCreateDescriptorSetLayout failed"; goto fail; }
    vj_free(j);
    return s;
fail:
    vj_free(j); vksh_free(s);
    return NULL;
}

static vks_shader *get_l(const nxs_shader *n) {   // g_shl held
    vks_shader *s = vk_hm_get(&g_sh, n->key);
    if (s == &g_failed_mark) return NULL;
    if (!s) {
        const char *why = NULL;
        s = vksh_make(n->key, n->spv, n->spv_size, n->json, n->json_size, &why);
        if (!s) { g_failed++; VKC(VKC_SHADER_UNUSABLE); VKRED("shader %s cannot be used: %s; its draws are skipped", n->key, why ? why : "?"); vk_hm_put(&g_sh, n->key, &g_failed_mark); return NULL; }
        g_loaded++;
        vk_hm_put(&g_sh, n->key, s);
        { char k[128]; int o = 0; int cnt[VKB_UNKNOWN + 1] = {0}; for (int i = 0; i < s->nb; i++) cnt[s->b[i].kind]++;
          static const char *nm[] = {"", "support", "cbuf", "c1", "drv", "sbuf", "tex", "tbuf", "img", "ubop", "sbuf_ubo", "gmem_map", "gmem_log", "tex_pool", "samp_pool", "tex_ubo", "tex_c2a", "payload_buf", "?"};
          for (int i = 1; i <= VKB_UNKNOWN; i++) if (cnt[i]) o += snprintf(k + o, sizeof k - o, " %s %d", nm[i], cnt[i]);
          VKLOG("shader %s (%s):%s%s%s", n->key, s->stage == VKS_VS ? "vertex" : s->stage == VKS_FS ? "fragment" : s->stage == VKS_CS ? "compute" : s->stage == VKS_GS ? "geometry" : "tessellation", k,
                s->drv_read[0] || s->drv_read[2] ? " (reads driver segments)" : "", s->s2cs ? " (Switch 2 compute bank)" : ""); }
    }
    s->uses++;
    return s;
}
const vks_shader *vksh_get(const prog_t *p, unsigned i) {
    const nxs_shader *n = NULL;
    if (!p || nxs_resolve(p, i, &n) != 1 || !n) return NULL;
    swr_lock_take(&g_shl); vks_shader *s = get_l(n); swr_lock_drop(&g_shl);
    return s;
}
const vks_shader *vksh_by_key(const char *key) {
    const nxs_shader *n = nxs_peek(key);
    if (!n) return NULL;
    swr_lock_take(&g_shl); vks_shader *s = get_l(n); swr_lock_drop(&g_shl);
    return s;
}

// The compute pipeline prewarm (vk_pipe.c): the shader of this key made (as vksh_by_key), then the cache entry's module and reflection given back:
// this shader's objects are made, and a later lookup finds them by key before it reads either (get_l). Keeps the prewarm of every compute shader
// from holding ~430 MB of SPIR-V and reflection it never needs again
const vks_shader *vksh_prewarm(const char *key) {
    const nxs_shader *n = nxs_peek(key);
    if (!n) return NULL;
    swr_lock_take(&g_shl); vks_shader *s = get_l(n); if (s) nxs_release(key); swr_lock_drop(&g_shl);
    return s;
}

// The ahead-of-time parts pass (vk_pipe.c gpl_aot, NXRT_VK_GPL_AOT=1, pipelines-only run): a shader it loaded only for its parts is let go
// again (module, set layout, reflection), so 51,000 shaders are not all held at once. Only one nothing else used (uses == 1: that load)
void vksh_aot_drop(const char *key) {
    swr_lock_take(&g_shl);
    vks_shader *s = vk_hm_get(&g_sh, key);
    if (s && s != &g_failed_mark && s->uses == 1 && !s->nvar && !s->xfb) { vk_hm_del(&g_sh, key); vksh_free(s); }
    swr_lock_drop(&g_shl);
}

int vksh_init(void) {
    VkDescriptorSetLayoutCreateInfo dci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 0, NULL};
    return vkCreateDescriptorSetLayout(g_vk.dev, &dci, NULL, &g_empty) == VK_SUCCESS ? 0 : -1;
}
void vksh_shutdown(void) {
    for (uint32_t i = 0; i < g_sh.cap; i++) if (g_sh.vals[i]) vksh_free(g_sh.vals[i]);
    vk_hm_free(&g_sh);
    if (g_empty) vkDestroyDescriptorSetLayout(g_vk.dev, g_empty, NULL);
    g_empty = VK_NULL_HANDLE;
}
