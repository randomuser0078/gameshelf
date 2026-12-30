// Pipelines for the replay (vk_pipe.h). The NVN → Vulkan rules follow nxnative's Metal replay (nvn_mtl.m pso_desc and its helpers) where Metal and
// Vulkan meet; the enumerant values are the NVN header's and the Vulkan specification's.
#ifndef _WIN32
#include <unistd.h>
#endif
#include "vk_pipe.h"
#include "vk_hmap.h"
#include "vk_flight.h"
// runtime/main.c: the guest clock holds after 5 s while the game waits on a pipeline compile (a game's watchdog must not see it)
extern void swr_stall_begin(void), swr_stall_end(void);
#define STALL_BEGIN(on) do { if (on) swr_stall_begin(); } while (0)
#define STALL_END(on) do { if (on) swr_stall_end(); } while (0)
#ifdef _WIN32
#include <process.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void vkpc_note_created(int n);
const char *vkpc_path(void); void vkpc_mark_complete(void); int vkpc_complete(void);

vkp_dyn g_vkp_dyn;
static vk_hmap g_layouts = {sizeof(VkDescriptorSetLayout) * 7}, g_gfx = {sizeof(vkp_gkey)}, g_cs = {sizeof(void *)}, g_cs_layouts = {sizeof(VkDescriptorSetLayout)};
static vkp_stats_t g_st;
static int g_failed_mark;
#define PIPE_FAILED ((void *)&g_failed_mark)
static char g_pending_mark;
#define PIPE_PENDING ((void *)&g_pending_mark)   // queued for the async pipeline threads (below)
// M6 phase B: the maps are shared by the replay and the prewarm threads (below); pipelines are made outside the lock, the first one put stays
static swr_lock g_pl = SWR_LOCK_INIT;
static __thread int t_async;    // an async pipeline thread: its time is no stall either
static __thread int t_prewarm;   // this thread is a prewarm thread: its pipelines count apart and are not listed again
static __thread int t_aot_part;   // the ahead-of-time parts pass (gpl_aot): 2 = make only the pre-rasterization part, 3 = only the fragment shader part
static __thread VkPipelineLayout t_aot_lay[4]; static __thread int t_aot_nlay;   // its layouts, made apart and destroyed after each shader
static __thread int t_aot_pool;   // gpl_aot, a vertex shader's second part: laid out as when its fragment shader indexes the texture pool (the pool set in the link)
static __thread int t_cs_phase2;   // in the compute prewarm's phase 2 (cs_prewarm): NXRT_VK_CS_PREWARM_PCACHE=0 makes its pipelines without the pipeline cache (memory test)
static void manifest_note_gfx(const vkp_gkey *k);
static void manifest_note_cs(const vks_shader *cs);

// ---------- Translation ----------
VkCompareOp vkp_compare(int f) { return f >= 1 && f <= 8 ? (VkCompareOp)(f - 1) : VK_COMPARE_OP_ALWAYS; }
VkStencilOp vkp_stencil_op(int o) { return o >= 1 && o <= 8 ? (VkStencilOp)(o - 1) : VK_STENCIL_OP_KEEP; }
VkBlendFactor vkp_blend_factor(int f) {
    switch (f) {
    case NVN_BLEND_FUNC_ZERO: return VK_BLEND_FACTOR_ZERO; case NVN_BLEND_FUNC_ONE: return VK_BLEND_FACTOR_ONE;
    case NVN_BLEND_FUNC_SRC_COLOR: return VK_BLEND_FACTOR_SRC_COLOR; case NVN_BLEND_FUNC_ONE_MINUS_SRC_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case NVN_BLEND_FUNC_SRC_ALPHA: return VK_BLEND_FACTOR_SRC_ALPHA; case NVN_BLEND_FUNC_ONE_MINUS_SRC_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case NVN_BLEND_FUNC_DST_ALPHA: return VK_BLEND_FACTOR_DST_ALPHA; case NVN_BLEND_FUNC_ONE_MINUS_DST_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case NVN_BLEND_FUNC_DST_COLOR: return VK_BLEND_FACTOR_DST_COLOR; case NVN_BLEND_FUNC_ONE_MINUS_DST_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case NVN_BLEND_FUNC_SRC_ALPHA_SATURATE: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    case NVN_BLEND_FUNC_SRC1_COLOR: return VK_BLEND_FACTOR_SRC1_COLOR; case NVN_BLEND_FUNC_ONE_MINUS_SRC1_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
    case NVN_BLEND_FUNC_SRC1_ALPHA: return VK_BLEND_FACTOR_SRC1_ALPHA; case NVN_BLEND_FUNC_ONE_MINUS_SRC1_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
    case NVN_BLEND_FUNC_CONSTANT_COLOR: return VK_BLEND_FACTOR_CONSTANT_COLOR; case NVN_BLEND_FUNC_ONE_MINUS_CONSTANT_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    case NVN_BLEND_FUNC_CONSTANT_ALPHA: return VK_BLEND_FACTOR_CONSTANT_ALPHA; case NVN_BLEND_FUNC_ONE_MINUS_CONSTANT_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
    }
    return VK_BLEND_FACTOR_ONE;   // nvn_mtl.m bfac's default
}
VkBlendOp vkp_blend_op(int e) { return e == 2 ? VK_BLEND_OP_SUBTRACT : e == 3 ? VK_BLEND_OP_REVERSE_SUBTRACT : e == 4 ? VK_BLEND_OP_MIN : e == 5 ? VK_BLEND_OP_MAX : VK_BLEND_OP_ADD; }
int vkp_blend_is_src1(int f) { return f >= NVN_BLEND_FUNC_SRC1_COLOR && f <= NVN_BLEND_FUNC_ONE_MINUS_SRC1_ALPHA; }
int vkp_blend_zero_src1(int f) {
    switch (f) {
    case NVN_BLEND_FUNC_SRC1_COLOR: case NVN_BLEND_FUNC_SRC1_ALPHA: return NVN_BLEND_FUNC_ZERO;
    case NVN_BLEND_FUNC_ONE_MINUS_SRC1_COLOR: case NVN_BLEND_FUNC_ONE_MINUS_SRC1_ALPHA: return NVN_BLEND_FUNC_ONE;
    default: return f;
    }
}
// nvn_mtl.m adv_blend: the Porter-Duff modes with uncorrelated overlap are sums of the source and destination weighted by 1, 0, As, Ad and their
// complements (premultiplied colours); a source that is not premultiplied is multiplied by As first. Other modes keep the state's functions (logged)
blend_st vkp_adv_blend(blend_st b) {
    if (!b.adv) return b;
    enum { Z = NVN_BLEND_FUNC_ZERO, O = NVN_BLEND_FUNC_ONE, SA = NVN_BLEND_FUNC_SRC_ALPHA, ISA = NVN_BLEND_FUNC_ONE_MINUS_SRC_ALPHA, DA = NVN_BLEND_FUNC_DST_ALPHA, IDA = NVN_BLEND_FUNC_ONE_MINUS_DST_ALPHA };
    static const uint8_t pd[][4] = {
        [NVN_BLEND_ADVANCED_MODE_ZERO] = {Z, Z, Z, Z},        [NVN_BLEND_ADVANCED_MODE_SRC] = {O, Z, O, Z},           [NVN_BLEND_ADVANCED_MODE_DST] = {Z, O, Z, O},
        [NVN_BLEND_ADVANCED_MODE_SRC_OVER] = {O, ISA, O, ISA}, [NVN_BLEND_ADVANCED_MODE_DST_OVER] = {IDA, O, IDA, O},
        [NVN_BLEND_ADVANCED_MODE_SRC_IN] = {DA, Z, DA, Z},     [NVN_BLEND_ADVANCED_MODE_DST_IN] = {Z, SA, Z, SA},
        [NVN_BLEND_ADVANCED_MODE_SRC_OUT] = {IDA, Z, IDA, Z},  [NVN_BLEND_ADVANCED_MODE_DST_OUT] = {Z, ISA, Z, ISA},
        [NVN_BLEND_ADVANCED_MODE_SRC_ATOP] = {DA, ISA, Z, O},  [NVN_BLEND_ADVANCED_MODE_DST_ATOP] = {IDA, SA, O, Z},
        [NVN_BLEND_ADVANCED_MODE_XOR] = {IDA, ISA, IDA, ISA},  [NVN_BLEND_ADVANCED_MODE_PLUS] = {O, O, O, O},
        [NVN_BLEND_ADVANCED_MODE_PLUS_CLAMPED] = {O, O, O, O}, [NVN_BLEND_ADVANCED_MODE_PLUS_CLAMPED_ALPHA] = {O, O, O, O},
    };
    const uint8_t *f = b.adv < sizeof pd / sizeof *pd && pd[b.adv][0] ? pd[b.adv] : NULL;
    if (!f || b.adv_ovl || (b.adv_npm && f[0] != O && f[0] != Z)) {
        static uint64_t seen; if (!(seen >> (b.adv & 63) & 1)) { seen |= 1ull << (b.adv & 63);
            VKRED("advanced blend mode %#x (overlap %d, %spremultiplied source) has no fixed-function equivalent: the state's blend functions are used", (unsigned)b.adv, (int)b.adv_ovl, b.adv_npm ? "not " : ""); }
        return b;
    }
    b.src_rgb = b.adv_npm && f[0] == O ? SA : f[0]; b.dst_rgb = f[1]; b.src_a = f[2]; b.dst_a = f[3];
    b.eq_rgb = b.eq_a = NVN_BLEND_EQUATION_ADD;
    return b;
}
VkPrimitiveTopology vkp_topology(int p, int *expand) {
    *expand = VKP_EXPAND_NONE;
    switch (p) {
    case NVN_DRAW_PRIMITIVE_POINTS: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    case NVN_DRAW_PRIMITIVE_LINES: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case NVN_DRAW_PRIMITIVE_LINE_LOOP: *expand = VKP_EXPAND_LINE_LOOP; return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    case NVN_DRAW_PRIMITIVE_LINE_STRIP: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    case NVN_DRAW_PRIMITIVE_TRIANGLES: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    case NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    case NVN_DRAW_PRIMITIVE_TRIANGLE_FAN: case NVN_DRAW_PRIMITIVE_POLYGON: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
    case NVN_DRAW_PRIMITIVE_QUADS: *expand = VKP_EXPAND_QUADS; return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    case NVN_DRAW_PRIMITIVE_QUAD_STRIP: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;   // the same triangles (only flat shading's provoking vertex differs)
    case NVN_DRAW_PRIMITIVE_LINES_ADJACENCY: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY;
    case NVN_DRAW_PRIMITIVE_LINE_STRIP_ADJACENCY: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY;
    case NVN_DRAW_PRIMITIVE_TRIANGLES_ADJACENCY: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY;
    case NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP_ADJACENCY: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY;
    case NVN_DRAW_PRIMITIVE_PATCHES: return VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;
    }
    *expand = VKP_EXPAND_UNSUPPORTED; return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
}
int vkp_topology_class(VkPrimitiveTopology t) {
    switch (t) {
    case VK_PRIMITIVE_TOPOLOGY_POINT_LIST: return 0;
    case VK_PRIMITIVE_TOPOLOGY_LINE_LIST: case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP: case VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY: case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY: return 1;
    case VK_PRIMITIVE_TOPOLOGY_PATCH_LIST: return 3;
    default: return 2;
    }
}
VkCullModeFlags vkp_cull(int f) { return f == NVN_FACE_FRONT ? VK_CULL_MODE_FRONT_BIT : f == NVN_FACE_BACK ? VK_CULL_MODE_BACK_BIT : f == NVN_FACE_FRONT_AND_BACK ? VK_CULL_MODE_FRONT_AND_BACK : VK_CULL_MODE_NONE; }
// nvn_mtl.m's winding rule (draw_): counter-clockwise when the state says CCW, the other way round when the queue's raster origin is lower left. Metal and
// Vulkan both decide facing on the framebuffer after the viewport transform, and the replay's viewport puts the picture where Metal's does (vk_replay.c)
VkFrontFace vkp_front_face(int front, int queue_origin_ll) { return (front == NVN_FRONT_FACE_CCW) != (queue_origin_ll != 0) ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE; }
VkPolygonMode vkp_polygon_mode(int m) { return m == NVN_POLYGON_MODE_POINT ? VK_POLYGON_MODE_POINT : m == NVN_POLYGON_MODE_LINE ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL; }
VkLogicOp vkp_logic_op(int o) { return o >= 0 && o <= 15 ? (VkLogicOp)o : VK_LOGIC_OP_COPY; }   // NVN and Vulkan list the sixteen in the same order

// Vertex formats (nvn_mtl.m vfmt, vfmt_for_ct): NVN 0x01-0x30 are R / RG / RGB / RGBA × {8 unorm, 8 snorm, 8 uint, 8 sint, 16 float, 16 unorm, 16 snorm,
// 16 uint, 16 sint, 32 float, 32 uint, 32 sint}
static const VkFormat VF[4][12] = {
    {VK_FORMAT_R8_UNORM, VK_FORMAT_R8_SNORM, VK_FORMAT_R8_UINT, VK_FORMAT_R8_SINT, VK_FORMAT_R16_SFLOAT, VK_FORMAT_R16_UNORM, VK_FORMAT_R16_SNORM, VK_FORMAT_R16_UINT, VK_FORMAT_R16_SINT, VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32_UINT, VK_FORMAT_R32_SINT},
    {VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8_SNORM, VK_FORMAT_R8G8_UINT, VK_FORMAT_R8G8_SINT, VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R16G16_UNORM, VK_FORMAT_R16G16_SNORM, VK_FORMAT_R16G16_UINT, VK_FORMAT_R16G16_SINT, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32_UINT, VK_FORMAT_R32G32_SINT},
    {VK_FORMAT_R8G8B8_UNORM, VK_FORMAT_R8G8B8_SNORM, VK_FORMAT_R8G8B8_UINT, VK_FORMAT_R8G8B8_SINT, VK_FORMAT_R16G16B16_SFLOAT, VK_FORMAT_R16G16B16_UNORM, VK_FORMAT_R16G16B16_SNORM, VK_FORMAT_R16G16B16_UINT, VK_FORMAT_R16G16B16_SINT, VK_FORMAT_R32G32B32_SFLOAT, VK_FORMAT_R32G32B32_UINT, VK_FORMAT_R32G32B32_SINT},
    {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SNORM, VK_FORMAT_R8G8B8A8_UINT, VK_FORMAT_R8G8B8A8_SINT, VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R16G16B16A16_UNORM, VK_FORMAT_R16G16B16A16_SNORM, VK_FORMAT_R16G16B16A16_UINT, VK_FORMAT_R16G16B16A16_SINT, VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_R32G32B32A32_UINT, VK_FORMAT_R32G32B32A32_SINT},
};
static const uint8_t VB[12] = {1, 1, 1, 1, 2, 2, 2, 2, 2, 4, 4, 4};
uint32_t vkp_vertex_format_size(int f) {
    if (f >= 0x01 && f <= 0x30) return VB[(f - 1) % 12] * ((f - 1) / 12 + 1);
    if (f == 0x3D || f == 0x3E || f == 0x3F || f == 0x69 || f == 0x6A || f == 0x9A) return 4;
    if (f >= 0x51 && f <= 0x68) { int i = (f - 0x51) >> 1; return (uint32_t)((i / 3 + 1) * (1 << (i % 3))); }
    return 0;
}
VkFormat vkp_vertex_format(int f, int ct, int *exact) {
    *exact = 1;
    int n = 0, k = -1;   // components - 1, kind within the 12 (0-11)
    if (f >= 0x01 && f <= 0x30) { n = (f - 1) / 12; k = (f - 1) % 12; }
    else if (f >= 0x51 && f <= 0x68) {   // integers the fetch converts to float without normalizing: Vulkan's scaled formats (8 / 16 bit); 32 bit has none
        int i = (f - 0x51) >> 1, sgn = (f - 0x51) & 1, bits = 8 << (i % 3); n = i / 3;
        static const VkFormat S8[2][4] = {{VK_FORMAT_R8_USCALED, VK_FORMAT_R8G8_USCALED, VK_FORMAT_R8G8B8_USCALED, VK_FORMAT_R8G8B8A8_USCALED}, {VK_FORMAT_R8_SSCALED, VK_FORMAT_R8G8_SSCALED, VK_FORMAT_R8G8B8_SSCALED, VK_FORMAT_R8G8B8A8_SSCALED}};
        static const VkFormat S16[2][4] = {{VK_FORMAT_R16_USCALED, VK_FORMAT_R16G16_USCALED, VK_FORMAT_R16G16B16_USCALED, VK_FORMAT_R16G16B16A16_USCALED}, {VK_FORMAT_R16_SSCALED, VK_FORMAT_R16G16_SSCALED, VK_FORMAT_R16G16B16_SSCALED, VK_FORMAT_R16G16B16A16_SSCALED}};
        if (ct != VKS_CT_FLOAT) *exact = 0;
        if (bits == 8) return S8[sgn][n];
        if (bits == 16) return S16[sgn][n];
        *exact = 0; return VF[n][sgn ? 11 : 10];   // 32-bit: the integers themselves (no conversion to float)
    } else {
        switch (f) {
        case 0x3D: if (ct != VKS_CT_FLOAT) *exact = 0; return ct == VKS_CT_FLOAT ? VK_FORMAT_A2B10G10R10_UNORM_PACK32 : VK_FORMAT_A2B10G10R10_UINT_PACK32;
        case 0x3E: if (ct == VKS_CT_FLOAT) *exact = 0; return VK_FORMAT_A2B10G10R10_UINT_PACK32;
        case 0x69: if (ct != VKS_CT_FLOAT) *exact = 0; return ct == VKS_CT_FLOAT ? VK_FORMAT_A2B10G10R10_SNORM_PACK32 : VK_FORMAT_A2B10G10R10_SINT_PACK32;
        case 0x6A: if (ct == VKS_CT_FLOAT) *exact = 0; return VK_FORMAT_A2B10G10R10_SINT_PACK32;
        case 0x3F: if (ct != VKS_CT_FLOAT) { *exact = 0; return VK_FORMAT_R32_UINT; } return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
        case 0x9A: if (ct != VKS_CT_FLOAT) { *exact = 0; return VK_FORMAT_R8G8B8A8_UINT; } return VK_FORMAT_B8G8R8A8_UNORM;
        }
        return VK_FORMAT_UNDEFINED;
    }
    int is_int = k == 2 || k == 3 || k == 7 || k == 8 || k == 10 || k == 11, is_signed = k == 3 || k == 8 || k == 11;
    if (ct == VKS_CT_FLOAT) {
        if (!is_int) return VF[n][k];
        if (k >= 10) return VF[n][9];   // 32-bit integers into a float input: the same bits as floats
        *exact = 0; return VF[n][k];    // 8 / 16-bit integers into a float input: Maxwell hands over the integer's bits; Vulkan cannot (logged by the caller)
    }
    // an integer input: the format of the same layout with the input's signedness
    int want_signed = ct == VKS_CT_INT;
    if (is_int) {
        if (is_signed == want_signed) return VF[n][k];
        if (k <= 3) { *exact = 0; return VF[n][want_signed ? 3 : 2]; }   // 8 / 16-bit of the other sign: widened the other way
        if (k <= 8) { *exact = 0; return VF[n][want_signed ? 8 : 7]; }
        return VF[n][want_signed ? 11 : 10];                             // 32-bit: the same bits either way
    }
    if (k == 9) return VF[n][want_signed ? 11 : 10];   // 32-bit float into an integer input: the float's bits (exact)
    // normalized or half into an integer input: Maxwell gives the converted float's bits, Vulkan cannot; the raw bytes as integers (nvn_mtl.m's fallback)
    *exact = 0;
    int bits16 = k >= 4;
    return VF[n][bits16 ? (want_signed ? 8 : 7) : (want_signed ? 3 : 2)];
}

VkFormat vkp_vertex_format_natural(int f, int *ct) {
    int exact;
    *ct = VKS_CT_FLOAT;
    if (f >= 0x01 && f <= 0x30) { int k = (f - 1) % 12; *ct = k == 2 || k == 7 || k == 10 ? VKS_CT_UINT : k == 3 || k == 8 || k == 11 ? VKS_CT_INT : VKS_CT_FLOAT; return vkp_vertex_format(f, *ct, &exact); }
    if (f == 0x3E) { *ct = VKS_CT_UINT; return VK_FORMAT_A2B10G10R10_UINT_PACK32; }
    if (f == 0x6A) { *ct = VKS_CT_INT; return VK_FORMAT_A2B10G10R10_SINT_PACK32; }
    return vkp_vertex_format(f, VKS_CT_FLOAT, &exact);   // float formats, the scaled ones, packed float / normalized
}

// ---------- Layouts ----------
VkPipelineLayout vkp_layout(const vks_shader *const sh[5]) {
    VkDescriptorSetLayout s[7];   // the stages' sets, the pool set (vksh_pool_dsl) when a stage indexes the game's pools, then whether the fragment stage takes the alpha test's push constants (M6 phase B)
    for (int i = 0; i < 6; i++) s[i] = vksh_empty_dsl();
    int nset = 1;
    for (int i = 0; i < 5; i++) if (sh[i]) { int set = vksh_set_of(sh[i]->stage); s[set] = sh[i]->dsl; if (set + 1 > nset) nset = set + 1; if (sh[i]->pool) { s[VKSH_POOL_SET] = vksh_pool_dsl(); nset = VKSH_POOL_SET + 1; } }
    int pc = sh[1] && sh[1]->alpha; s[6] = (VkDescriptorSetLayout)(uintptr_t)pc;
    swr_lock_take(&g_pl);
    VkPipelineLayout l = (VkPipelineLayout)vk_hm_get(&g_layouts, s);
    if (l) { swr_lock_drop(&g_pl); return l; }
    VkPushConstantRange pr = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, VKP_ALPHA_PC_SIZE};
    VkPipelineLayoutCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, (uint32_t)nset, s, pc ? 1u : 0u, pc ? &pr : NULL};
    if (vkCreatePipelineLayout(g_vk.dev, &ci, NULL, &l) != VK_SUCCESS) l = VK_NULL_HANDLE;
    else { vk_hm_put(&g_layouts, s, (void *)l); g_st.layouts++; }
    swr_lock_drop(&g_pl);
    return l;
}
VkPipelineLayout vkp_layout_cs(const vks_shader *cs) {
    swr_lock_take(&g_pl);
    VkPipelineLayout l = (VkPipelineLayout)vk_hm_get(&g_cs_layouts, &cs->dsl);
    if (!l) {
        VkDescriptorSetLayout s[VKSH_POOL_SET + 1]; for (int i = 0; i <= VKSH_POOL_SET; i++) s[i] = vksh_empty_dsl();
        s[0] = cs->dsl; if (cs->pool) s[VKSH_POOL_SET] = vksh_pool_dsl();
        VkPipelineLayoutCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, cs->pool ? VKSH_POOL_SET + 1u : 1u, s, 0, NULL};
        if (vkCreatePipelineLayout(g_vk.dev, &ci, NULL, &l) != VK_SUCCESS) l = VK_NULL_HANDLE;
        else { vk_hm_put(&g_cs_layouts, &cs->dsl, (void *)l); g_st.layouts++; }
    }
    swr_lock_drop(&g_pl);
    return l;
}

// ---------- Graphics pipelines ----------
static uint64_t g_ap_ns;   // creation time on the async pipeline threads
// NXRT_VK_PIPE_SLOWLOG=<ms> (default 100, 0 off): every pipeline whose creation took that long is logged with its shaders (which shaders the driver compiles slowly)
static void slowlog(uint64_t d, const vks_shader *const sh[5], int cs) {
    static int ms = -1; if (ms < 0) { const char *e = getenv("NXRT_VK_PIPE_SLOWLOG"); ms = e && *e ? atoi(e) : 100; }
    if (!ms || d < (uint64_t)ms * 1000000ull) return;
    if (cs) VKLOG("pipeline compile: %.0f ms compute %s%s", d / 1e6, sh[0]->key, t_prewarm ? " (prewarm)" : t_async ? " (async)" : "");
    else VKLOG("pipeline compile: %.0f ms vs %s fs %s gs %s ms %s%s", d / 1e6, sh[0] ? sh[0]->key : "-", sh[1] ? sh[1]->key : "-", sh[2] ? sh[2]->key : "-", sh[4] ? sh[4]->key : "-",
               t_prewarm ? " (prewarm)" : t_async ? " (async)" : "");
}
static void note_time(uint64_t t0) {
    uint64_t d = now_ns() - t0;
    if (t_prewarm) { g_st.prewarm_ns += d; return; }   // made ahead of its use: no stall where it is drawn
    if (t_async) { g_ap_ns += d; return; }
    g_st.create_ns += d; if (d > g_st.max_ns) g_st.max_ns = d;
}
// The first of two threads that made the same pipeline keeps it in the map; the other's is destroyed. Returns the one in the map
static VkPipeline put_first(vk_hmap *m, const void *k, VkPipeline p) {
    swr_lock_take(&g_pl);
    void *there = vk_hm_get(m, k);
    if (there && there != PIPE_FAILED && there != PIPE_PENDING) { swr_lock_drop(&g_pl); if (p) vkDestroyPipeline(g_vk.dev, p, NULL); return (VkPipeline)there; }
    vk_hm_put(m, k, p ? (void *)p : PIPE_FAILED);
    swr_lock_drop(&g_pl);
    return p;
}
// ---------- Graphics pipeline libraries (NXRT_VK_GPL=1, VK_EXT_graphics_pipeline_library) ----------
// A pipeline is four parts: vertex input, pre-rasterization shaders, fragment shader, fragment output. Each part is compiled once, kept by what it depends on,
// and a new combination is only linked (about a millisecond against 50-250 ms for a whole pipeline: the hitch at every new place). Layouts are made with
// independent sets, so a part made with one stage's set serves every pipeline with that stage. The linked pipeline keeps its own layout (g_gpl_layouts):
// the replay binds its sets with it. Any part that cannot be made sends the pipeline down the whole-pipeline path, as before
static vk_hmap g_gpl_layouts = {sizeof(vkp_gkey)}, g_gpl_parts = {32}, g_gpl_ilay = {sizeof(VkDescriptorSetLayout) * 7};
static uint64_t g_st_gpl_linked, g_st_gpl_failed, g_st_gpl_parts, g_st_gpl_part_ns;
static int gpl_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("NXRT_VK_GPL"); v = e && atoi(e) > 0 && g_vk.has.gpl; if (v) VKLOG("pipelines are linked from parts (NXRT_VK_GPL)"); } return v; }
static void g_gpl_layout_put(const vkp_gkey *k, VkPipelineLayout l) { swr_lock_take(&g_pl); vk_hm_put(&g_gpl_layouts, k, (void *)l); swr_lock_drop(&g_pl); }
// A layout with independent sets: the given sets, VK_NULL_HANDLE where a part does not use one; push constants for the alpha test when pc.
// Six sets: 0-4 the stages', VKSH_POOL_SET (5) the texture pool's when a stage uses it (2026-12-06: it was left out, so the first draw with a
// pool shader bound set 5 against a layout without it and the NVIDIA driver crashed; the whole-pipeline layout, vkp_layout above, has it)
static VkPipelineLayout gpl_layout(const VkDescriptorSetLayout s5[6], int nset, int pc) {
    VkDescriptorSetLayout key[7]; memcpy(key, s5, 6 * sizeof *s5); key[6] = (VkDescriptorSetLayout)(uintptr_t)(pc | nset << 4);
    if (t_aot_part) {   // not kept: the shader's set layout is destroyed after its parts, and a later one may get the same handle
        VkPushConstantRange pr = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, VKP_ALPHA_PC_SIZE}; VkPipelineLayout l;
        VkPipelineLayoutCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, VK_PIPELINE_LAYOUT_CREATE_INDEPENDENT_SETS_BIT_EXT, (uint32_t)nset, s5, pc ? 1u : 0u, pc ? &pr : NULL};
        if (t_aot_nlay >= 4 || vkCreatePipelineLayout(g_vk.dev, &ci, NULL, &l) != VK_SUCCESS) return VK_NULL_HANDLE;
        return t_aot_lay[t_aot_nlay++] = l;
    }
    swr_lock_take(&g_pl);
    VkPipelineLayout l = (VkPipelineLayout)vk_hm_get(&g_gpl_ilay, key);
    if (!l) {
        VkPushConstantRange pr = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, VKP_ALPHA_PC_SIZE};
        VkPipelineLayoutCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, VK_PIPELINE_LAYOUT_CREATE_INDEPENDENT_SETS_BIT_EXT, (uint32_t)nset, s5, pc ? 1u : 0u, pc ? &pr : NULL};
        if (vkCreatePipelineLayout(g_vk.dev, &ci, NULL, &l) != VK_SUCCESS) l = VK_NULL_HANDLE; else { vk_hm_put(&g_gpl_ilay, key, (void *)l); g_st.layouts++; }
    }
    swr_lock_drop(&g_pl);
    return l;
}
// One part, made once for its key (a 32-byte digest of everything the part depends on)
static _Atomic uint64_t g_aot_parts, g_aot_ns, g_aot_fail;
// Per kind of part (vertex input, pre-rasterization, fragment shader, fragment output): how many made in play, their time, how many took 20 ms or more
// (from the pipeline cache a part takes a few ms; 20+ is a compile: not prepared, or prepared in another state). The slow ones are named (NXRT_VK_GPL_PART_LOG, 100)
static struct { _Atomic uint64_t n, ns, slow, slow_ns; } g_partst[4];
static int part_idx(VkGraphicsPipelineLibraryFlagsEXT w) { return w == VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT ? 0 : w == VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT ? 1 :
                                                         w == VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT ? 2 : 3; }
static void part_note(VkGraphicsPipelineLibraryFlagsEXT what, uint64_t d, const char *who) {
    static const char *nm[4] = {"vertex input", "pre-rasterization", "fragment shader", "fragment output"};
    int i = part_idx(what); uint64_t n = ++g_partst[i].n; g_partst[i].ns += d;
    if (d >= 20000000ull) { g_partst[i].slow++; g_partst[i].slow_ns += d;
        static _Atomic int said; static int lim = -1; if (lim < 0) { const char *e = getenv("NXRT_VK_GPL_PART_LOG"); lim = e && *e ? atoi(e) : 100; }
        if (atomic_fetch_add(&said, 1) < lim) VKLOG("pipeline part %s took %.0f ms (%s)", nm[i], d / 1e6, who ? who : "-"); }
    static _Atomic uint64_t all; uint64_t a = ++all; (void)n;
    if (a % 100 == 0)
        VKLOG("pipeline parts made in play: vertex input %llu (%.1f s, %llu slow), pre-rasterization %llu (%.1f s, %llu slow), fragment shader %llu (%.1f s, %llu slow), fragment output %llu (%.1f s, %llu slow)",
              (unsigned long long)g_partst[0].n, g_partst[0].ns / 1e9, (unsigned long long)g_partst[0].slow, (unsigned long long)g_partst[1].n, g_partst[1].ns / 1e9, (unsigned long long)g_partst[1].slow,
              (unsigned long long)g_partst[2].n, g_partst[2].ns / 1e9, (unsigned long long)g_partst[2].slow, (unsigned long long)g_partst[3].n, g_partst[3].ns / 1e9, (unsigned long long)g_partst[3].slow);
}
static __thread const char *t_part_who;   // gpl_link: what the part being made is (shader key and state), for part_note
static VkPipeline gpl_part(const uint8_t key[32], VkGraphicsPipelineCreateInfo *ci, VkGraphicsPipelineLibraryFlagsEXT what) {
    if (t_aot_part) {   // gpl_aot: made into the pipeline cache (saved to disk) and let go; play makes it again from there in a few ms
        uint64_t t0 = now_ns(); VkPipeline p = VK_NULL_HANDLE;
        VkGraphicsPipelineLibraryCreateInfoEXT li = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT, ci->pNext, what};
        const void *saved = ci->pNext; ci->pNext = &li; VkPipelineCreateFlags sf = ci->flags;
        ci->flags |= VK_PIPELINE_CREATE_LIBRARY_BIT_KHR | VK_PIPELINE_CREATE_RETAIN_LINK_TIME_OPTIMIZATION_INFO_BIT_EXT;
        VkResult r = vkCreateGraphicsPipelines(g_vk.dev, g_vk.pcache, 1, ci, NULL, &p);
        ci->pNext = saved; ci->flags = sf;
        g_aot_ns += now_ns() - t0;
        if (r != VK_SUCCESS || !p) { g_aot_fail++; return VK_NULL_HANDLE; }
        vkDestroyPipeline(g_vk.dev, p, NULL); g_aot_parts++; vkpc_note_created(1);
        return (VkPipeline)(uintptr_t)1;
    }
    swr_lock_take_shared(&g_pl); void *hit = vk_hm_get(&g_gpl_parts, key); swr_lock_drop_shared(&g_pl);
    if (hit == PIPE_FAILED) return VK_NULL_HANDLE;
    if (hit) return (VkPipeline)hit;
    uint64_t t0 = now_ns();
    VkGraphicsPipelineLibraryCreateInfoEXT li = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT, ci->pNext, what};
    const void *saved = ci->pNext; ci->pNext = &li; VkPipelineCreateFlags sf = ci->flags;
    ci->flags |= VK_PIPELINE_CREATE_LIBRARY_BIT_KHR | VK_PIPELINE_CREATE_RETAIN_LINK_TIME_OPTIMIZATION_INFO_BIT_EXT;
    VkPipeline p = VK_NULL_HANDLE;
    VkResult r = vkCreateGraphicsPipelines(g_vk.dev, g_vk.pcache, 1, ci, NULL, &p);
    ci->pNext = saved; ci->flags = sf;
    if (r != VK_SUCCESS) { static int n; if (n++ < 8) VKRED("pipeline part %#x could not be made (%d): whole pipelines for it", what, r); p = VK_NULL_HANDLE; }
    swr_lock_take(&g_pl);
    void *there = vk_hm_get(&g_gpl_parts, key);
    if (there && there != PIPE_FAILED) { swr_lock_drop(&g_pl); if (p) vkDestroyPipeline(g_vk.dev, p, NULL); return (VkPipeline)there; }
    vk_hm_put(&g_gpl_parts, key, p ? (void *)p : PIPE_FAILED); g_st_gpl_parts++; g_st_gpl_part_ns += now_ns() - t0;
    swr_lock_drop(&g_pl);
    part_note(what, now_ns() - t0, t_part_who);
    return p;
}
static void dig(uint8_t out[32], uint32_t tag, const void *a, size_t na) {   // the part's key: tag + FNV-1a over its inputs, twice with different seeds
    uint64_t h1 = 1469598103934665603ull ^ tag, h2 = 0x9E3779B97F4A7C15ull ^ tag; const uint8_t *p = a;
    for (size_t i = 0; i < na; i++) { h1 = (h1 ^ p[i]) * 1099511628211ull; h2 = (h2 ^ p[i]) * 0x100000001B3ull + 0x632BE59BD9B4E019ull; }
    memset(out, 0, 32); memcpy(out, &tag, 4); memcpy(out + 8, &h1, 8); memcpy(out + 16, &h2, 8); memcpy(out + 24, &na, 8);
}
// The four parts of ci (the whole-pipeline description vkp_graphics built) and their link
static VkPipeline gpl_link(const vkp_gkey *k, VkGraphicsPipelineCreateInfo *ci, VkPipelineLayout *out_layout) {
    int mesh = k->sh[4] && k->sh[4]->mesh, pc = k->sh[1] && k->sh[1]->alpha;
    VkDescriptorSetLayout all[6], pre[6], frag[6]; int nset = 1;
    for (int i = 0; i < 6; i++) { all[i] = vksh_empty_dsl(); pre[i] = frag[i] = VK_NULL_HANDLE; }
    for (int i = 0; i < 5; i++) if (k->sh[i]) { int set = vksh_set_of(k->sh[i]->stage); all[set] = k->sh[i]->dsl; if (set + 1 > nset) nset = set + 1; if (i == 1) frag[set] = k->sh[i]->dsl; else pre[set] = k->sh[i]->dsl;
        if (k->sh[i]->pool) { all[VKSH_POOL_SET] = vksh_pool_dsl(); nset = VKSH_POOL_SET + 1; if (i == 1) frag[VKSH_POOL_SET] = all[VKSH_POOL_SET]; else pre[VKSH_POOL_SET] = all[VKSH_POOL_SET]; } }
    // (the pre-rasterization part's layout has as many sets as the link's: one paired with a fragment shader that indexes the pool has six. Play,
    // 2026-12-06: the ahead-of-time pass made only the other, and those 21 parts compiled in play, up to 2.6 s)
    if (t_aot_part == 2 && t_aot_pool && vksh_pool_dsl()) { all[VKSH_POOL_SET] = vksh_pool_dsl(); nset = VKSH_POOL_SET + 1; }
    // a part's layout has VK_NULL_HANDLE where it uses no set (independent sets): the link's layout has the rest, empty sets where no stage is
    VkPipelineLayout lall = gpl_layout(all, nset, pc), lpre = gpl_layout(pre, nset, pc), lfrag = gpl_layout(frag, nset, pc);
    if (!lall || !lpre || !lfrag) return VK_NULL_HANDLE;
    VkGraphicsPipelineCreateInfo c; VkPipeline parts[4]; uint8_t key[32];
    // vertex input: the input assembly and (unless dynamic) the vertex layout
    { struct { uint8_t mesh, topo, nattr, nbind; uint8_t a[sizeof k->attr + sizeof k->bind]; } in; memset(&in, 0, sizeof in);
      in.mesh = (uint8_t)mesh; in.topo = k->topo_class; in.nattr = k->nattr; in.nbind = k->nbind; memcpy(in.a, k->attr, sizeof k->attr); memcpy(in.a + sizeof k->attr, k->bind, sizeof k->bind);
      dig(key, 1, &in, sizeof in);
      c = (VkGraphicsPipelineCreateInfo){VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, NULL, 0, 0, NULL, ci->pVertexInputState, ci->pInputAssemblyState, NULL, NULL, NULL, NULL, NULL, NULL, ci->pDynamicState, VK_NULL_HANDLE, VK_NULL_HANDLE, 0, VK_NULL_HANDLE, -1};
      char who[160]; snprintf(who, sizeof who, "topology class %d, %d attributes, %d bindings", k->topo_class, k->nattr, k->nbind); t_part_who = who;
      parts[0] = mesh || t_aot_part ? VK_NULL_HANDLE : gpl_part(key, &c, VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT);   // (not in the ahead-of-time pass)
      if (!mesh && !t_aot_part && !parts[0]) return VK_NULL_HANDLE; }
    // pre-rasterization: every stage but the fragment shader, viewport, rasterization, tessellation
    { VkPipelineShaderStageCreateInfo st[5]; uint32_t ns = 0; const void *keys[5] = {0};
      for (uint32_t i = 0; i < ci->stageCount; i++) if (ci->pStages[i].stage != VK_SHADER_STAGE_FRAGMENT_BIT) st[ns++] = ci->pStages[i];
      for (int i = 0; i < 5; i++) if (i != 1) keys[i] = k->sh[i];
      struct { const void *sh[5]; VkPipelineLayout l; uint8_t m1, clamp, poly, patch; } in; memset(&in, 0, sizeof in);
      memcpy(in.sh, keys, sizeof keys); in.l = lpre; in.m1 = k->depth_m1; in.clamp = k->depth_clamp; in.poly = k->poly; in.patch = k->patch_points;
      dig(key, 2, &in, sizeof in);
      c = (VkGraphicsPipelineCreateInfo){VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, ci->pNext, 0, ns, st, NULL, NULL, ci->pTessellationState, ci->pViewportState, ci->pRasterizationState, NULL, NULL, NULL, ci->pDynamicState, lpre, VK_NULL_HANDLE, 0, VK_NULL_HANDLE, -1};
      char who[160]; snprintf(who, sizeof who, "vs %s gs %s mesh %s, depth -1..1 %d, clamp %d, polygon %d, layout sets %s, push %d", k->sh[0] ? k->sh[0]->key : "-", k->sh[2] ? k->sh[2]->key : "-",
                               k->sh[4] ? k->sh[4]->key : "-", k->depth_m1, k->depth_clamp, k->poly, k->sh[1] && k->sh[1]->pool ? "with pool" : "", pc); t_part_who = who;
      if (t_aot_part == 3) parts[1] = VK_NULL_HANDLE;
      else { parts[1] = gpl_part(key, &c, VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT);
             if (!parts[1] || t_aot_part) return parts[1]; } }
    // fragment shader: its stage, depth / stencil, multisampling (and the depth / stencil formats it renders with)
    { VkPipelineShaderStageCreateInfo st[1]; uint32_t ns = 0;
      for (uint32_t i = 0; i < ci->stageCount; i++) if (ci->pStages[i].stage == VK_SHADER_STAGE_FRAGMENT_BIT) st[ns++] = ci->pStages[i];
      const VkPipelineRenderingCreateInfo *ri = ci->pNext; VkPipelineRenderingCreateInfo fri = *ri; fri.colorAttachmentCount = 0; fri.pColorAttachmentFormats = NULL;
      struct { const void *fs; VkPipelineLayout l; uint32_t df; uint8_t hd, hs, samples, a2c; } in; memset(&in, 0, sizeof in);
      in.fs = k->sh[1]; in.l = lfrag; in.df = k->dfmt; in.hd = k->has_depth; in.hs = k->has_stencil; in.samples = k->samples; in.a2c = k->a2c;
      dig(key, 3, &in, sizeof in);
      c = (VkGraphicsPipelineCreateInfo){VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &fri, 0, ns, ns ? st : NULL, NULL, NULL, NULL, NULL, NULL, ci->pMultisampleState, ci->pDepthStencilState, NULL, ci->pDynamicState, lfrag, VK_NULL_HANDLE, 0, VK_NULL_HANDLE, -1};
      char who[160]; snprintf(who, sizeof who, "fs %s, depth format %u (depth %d stencil %d), samples %d, a2c %d, vs pool %d", k->sh[1] ? k->sh[1]->key : "-", k->dfmt, k->has_depth, k->has_stencil, k->samples, k->a2c,
                               k->sh[0] && k->sh[0]->pool); t_part_who = who;
      parts[2] = gpl_part(key, &c, VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT);
      if (!parts[2] || t_aot_part) return parts[2]; }
    // fragment output: the targets' formats, blending, multisampling
    { struct { uint32_t cf[8], df; uint8_t n, hd, hs, samples, a2c, logic_en, logic_op; vkp_att att[8]; } in; memset(&in, 0, sizeof in);
      memcpy(in.cf, k->cfmt, sizeof in.cf); in.df = k->dfmt; in.n = k->ncolor; in.hd = k->has_depth; in.hs = k->has_stencil; in.samples = k->samples; in.a2c = k->a2c; in.logic_en = k->logic_en; in.logic_op = k->logic_op; memcpy(in.att, k->att, sizeof in.att);
      dig(key, 4, &in, sizeof in);
      c = (VkGraphicsPipelineCreateInfo){VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, ci->pNext, 0, 0, NULL, NULL, NULL, NULL, NULL, NULL, ci->pMultisampleState, NULL, ci->pColorBlendState, ci->pDynamicState, VK_NULL_HANDLE, VK_NULL_HANDLE, 0, VK_NULL_HANDLE, -1};
      char who[160]; snprintf(who, sizeof who, "%d colour targets, format 0 %u, depth format %u, samples %d", k->ncolor, k->cfmt[0], k->dfmt, k->samples); t_part_who = who;
      parts[3] = gpl_part(key, &c, VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT);
      if (!parts[3]) return VK_NULL_HANDLE; }
    // the link (no link-time optimization: fast)
    VkPipeline libs[4]; uint32_t nl = 0; for (int i = 0; i < 4; i++) if (parts[i]) libs[nl++] = parts[i];
    VkPipelineLibraryCreateInfoKHR lci = {VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR, NULL, nl, libs};
    c = (VkGraphicsPipelineCreateInfo){VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &lci, 0, 0, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, lall, VK_NULL_HANDLE, 0, VK_NULL_HANDLE, -1};
    { static int lto = -1; if (lto < 0) { const char *e = getenv("NXRT_VK_GPL_LTO"); lto = e && *e == '1'; }   // test (2026-12-06): the link with link-time optimization
      if (lto) c.flags |= VK_PIPELINE_CREATE_LINK_TIME_OPTIMIZATION_BIT_EXT; }
    VkPipeline p = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(g_vk.dev, VK_NULL_HANDLE, 1, &c, NULL, &p) != VK_SUCCESS) { static int n; if (n++ < 8) VKRED("a pipeline could not be linked from its parts: made whole"); return VK_NULL_HANDLE; }
    *out_layout = lall;
    return p;
}
uint64_t vkp_gpl_stats(uint64_t *linked, uint64_t *failed, uint64_t *part_ns) { *linked = g_st_gpl_linked; *failed = g_st_gpl_failed; *part_ns = g_st_gpl_part_ns; return g_st_gpl_parts; }
static __thread struct { vkp_gkey k; VkPipeline p; VkPipelineLayout l; int ok; } t_last;
static __thread int t_must_wait;   // (vkp_set_must_wait, below)   // M6 phase B: consecutive draws often share their pipeline
static int pipe_stats_wanted(const vkp_gkey *k); static void pipe_stats_report(VkPipeline p, const vkp_gkey *k);   // NXRT_VK_PIPE_STATS, below
static VkPipeline make_graphics(const vkp_gkey *k, VkPipelineLayout *layout);
static int ap_on(void);
static VkPipeline ap_request(const vkp_gkey *k, VkPipelineLayout *layout, int queue);
// ---------- Stand-ins (NXRT_VK_GPL_STANDIN=1 with NXRT_VK_GPL=1, off; 2026-12-06) ----------
// A pipeline linked from parts draws at once, and the whole pipeline is made behind it (on the async pipeline threads, after the misses) and takes its
// place: the picture ends as without parts (Ocarina's cave wall, one pipeline the driver draws wrong when linked from parts: research/slow1206),
// a wrong part shows a moment at most. A draw into a target not drawn every frame (t_must_wait: a texture drawn once) never takes a stand-in: it makes
// the whole pipeline on the spot, as a pipeline missing altogether waits (it would keep the stand-in's picture). The prewarm makes whole pipelines.
// The stand-in replaced is destroyed 30 frames later (the GPU may still draw with it). Longshot's "quick pipeline, the worker's full build over it" design
static vk_hmap g_standin = {sizeof(vkp_gkey)};   // g_pl held: the keys whose g_gfx entry is a stand-in
static struct { vkp_gkey *q; int cap, head, n; swr_lock lk; swr_cond cv; swr_thread *th[8]; int nth; _Atomic int stop; } g_up;   // stand-ins whose whole pipeline is still to make (g_up.lk)
static struct { VkPipeline p; uint64_t frame; } *g_ret; static int g_nret, g_cret;   // g_pl held: stand-ins replaced, destroyed later
static _Atomic uint64_t g_st_standin, g_st_upgraded, g_st_up_ns, g_st_up_inline;
static __thread int t_upgrade;   // this make_graphics makes the whole pipeline for a stand-in
static VkPipeline make_graphics(const vkp_gkey *k, VkPipelineLayout *layout);
// Their own threads (NXRT_VK_GPL_STANDIN_THREADS, 3), below normal priority: on the async threads, an area load's new pipelines found half of them in the
// middle of a whole pipeline (the load hold reached its 8 s; parts alone, 3 s)
static _Atomic uint64_t g_last_miss_ns;   // ap_request: when a miss was last queued
int vkp_ap_pending(void);
static unsigned __stdcall up_main(void *a) {
    (void)a; swr_thread_name("vk stand-in upgrades"); swr_thread_priority(SWR_PRIO_BELOW);
    for (;;) {
        // none started while misses wait or within 1 s of the last (an area load): on threads of their own they still slowed the load's
        // own pipelines in the driver, 49 of them 6.8 s against 2.8 s with parts alone (2026-12-06)
        while (!atomic_load(&g_up.stop) && (vkp_ap_pending() > 0 || now_ns() - atomic_load(&g_last_miss_ns) < 1000000000ull)) swr_sleep_ms(50);
        swr_lock_take(&g_up.lk);
        while (!g_up.n && !atomic_load(&g_up.stop)) swr_cond_wait(&g_up.cv, &g_up.lk, SWR_FOREVER);
        if (atomic_load(&g_up.stop)) { swr_lock_drop(&g_up.lk); break; }
        vkp_gkey k = g_up.q[g_up.head]; g_up.head = (g_up.head + 1) % g_up.cap; g_up.n--;
        swr_lock_drop(&g_up.lk);
        swr_lock_take_shared(&g_pl); int still = vk_hm_get(&g_standin, &k) != NULL; swr_lock_drop_shared(&g_pl);
        if (still) { VkPipelineLayout l = vkp_layout(k.sh); t_async = 1; t_upgrade = 1; make_graphics(&k, &l); t_upgrade = 0; }
    }
    return 0;
}
static int standin_on(void) {
    static _Atomic int v = -1; static swr_lock once = SWR_LOCK_INIT;
    if (atomic_load(&v) >= 0) return v;
    swr_lock_take(&once);   // (first called on several async threads at once: the threads start once)
    if (v < 0) { const char *e = getenv("NXRT_VK_GPL_STANDIN"); int on = e && *e == '1' && gpl_on() && ap_on();
        if (on) { int n = 3; if ((e = getenv("NXRT_VK_GPL_STANDIN_THREADS")) && atoi(e) > 0) n = atoi(e) > 8 ? 8 : atoi(e);
            swr_lock_init(&g_up.lk); swr_cond_init(&g_up.cv); g_up.cap = 8192; g_up.q = malloc((size_t)g_up.cap * sizeof *g_up.q);
            for (int i = 0; i < n; i++) g_up.th[g_up.nth++] = swr_thread_start(up_main, NULL, 0);
            VKLOG("pipelines: a new pipeline is linked from parts and drawn at once, its whole pipeline made behind it on %d threads and swapped in (NXRT_VK_GPL_STANDIN)", n); }
        atomic_store(&v, on); }
    swr_lock_drop(&once);
    return v;
}
static void up_push(const vkp_gkey *k);   // (after g_ap, below)
static VkPipeline up_wait(const vkp_gkey *k, VkPipelineLayout *layout);
// NXRT_VK_GPL_STANDIN_MW=1 (test): a draw into a target not drawn every frame takes the stand-in too (after a load every draw is one: they all waited
// for whole pipelines, and the load hold was as long as without parts). A wrong stand-in then stays only in a texture drawn once
static int standin_mw(void) { static int v = -1; if (v < 0) { const char *e = getenv("NXRT_VK_GPL_STANDIN_MW"); v = e && *e == '1'; } return v; }
VkPipeline vkp_graphics(const vkp_gkey *k, VkPipelineLayout *layout) {
    if (t_last.ok && !memcmp(&t_last.k, k, sizeof *k)) { *layout = t_last.l; return t_last.p; }
    *layout = vkp_layout(k->sh);
    swr_lock_take_shared(&g_pl); void *hit = vk_hm_get(&g_gfx, k); void *gl = hit ? vk_hm_get(&g_gpl_layouts, k) : NULL;
    int si = hit && hit != PIPE_PENDING && hit != PIPE_FAILED && g_standin.n && vk_hm_get(&g_standin, k) != NULL; swr_lock_drop_shared(&g_pl);
    if (hit == PIPE_FAILED) return VK_NULL_HANDLE;
    if (hit == PIPE_PENDING) return t_prewarm || t_async ? make_graphics(k, layout) : ap_request(k, layout, 0);
    if (si && t_must_wait && !standin_mw()) {   // a stand-in, and a draw that keeps its picture: it waits for the whole pipeline, made next on the threads
        VkPipeline w = up_wait(k, layout); if (w) return w;
    }
    if (gl) *layout = (VkPipelineLayout)gl;
    if (si) return (VkPipeline)hit;   // (a stand-in is not kept in t_last: it is replaced)
    if (hit) { t_last.k = *k; t_last.p = (VkPipeline)hit; t_last.l = *layout; t_last.ok = 1; return (VkPipeline)hit; }
    if (!t_prewarm && !t_async && ap_on()) return ap_request(k, layout, 1);
    return make_graphics(k, layout);
}
// Maxwell warps have 32 lanes and the translated code assumes it (SHFL, VOTE, 32-bit ballots, the tensor-core emulation's shuffles). RADV runs fragment shaders
// 64 wide and may pick 64 elsewhere: Star Fox's and Splatoon's upscaler networks wrote tiled garbage and Ocarina's and MKW's foliage flickered on the Radeon 890M
// (2026-11-28). Stages using subgroup operations get requiredSubgroupSize 32 where subgroupSizeControl allows it (dkb-pc-recomp pin_subgroup32, maxwell.md 3.4).
// A no-op on NVIDIA (always 32). NXRT_VK_SG_PIN=0 turns it off
static VkShaderStageFlags sg_pin_stages(void) {
    static int init; static VkShaderStageFlags st;
    if (!init) { init = 1;
        VkPhysicalDeviceVulkan13Properties p13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES};
        VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &p13};
        vkGetPhysicalDeviceProperties2(g_vk.pd, &p2);
        int pin = vkc_int("sg_pin", 1);
        int on = pin && g_vk.f13.subgroupSizeControl && p13.minSubgroupSize <= 32 && p13.maxSubgroupSize >= 32;
        st = on ? p13.requiredSubgroupSizeStages : 0;
        // NXRT_VK_SG_PIN=2 (a6 test, 2026-12-03): pin only compute, task and mesh, as Intel's driver allows, so a GPU that can pin every stage
        // shows what the games look like where pixel shaders run at the driver's own width
        if (pin == 2) st &= VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_TASK_BIT_EXT | VK_SHADER_STAGE_MESH_BIT_EXT;
        VKLOG("subgroups: size %u-%u, stages that take a required size %#x; pinning 32 on %#x (NXRT_VK_SG_PIN)", p13.minSubgroupSize, p13.maxSubgroupSize,
              (unsigned)p13.requiredSubgroupSizeStages, (unsigned)st);
    }
    return st;
}
static void sg_pin(VkPipelineShaderStageCreateInfo *st, const vks_shader *s, VkPipelineShaderStageRequiredSubgroupSizeCreateInfo *rq) {
    if (!s || !s->sg_ops || !(sg_pin_stages() & st->stage) || st->pNext) return;
    *rq = (VkPipelineShaderStageRequiredSubgroupSizeCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO, NULL, 32};
    st->pNext = rq;
}
static VkPipeline make_graphics(const vkp_gkey *k, VkPipelineLayout *layout) {
    uint64_t t0 = now_ns();
    VkPipelineShaderStageCreateInfo st[5]; uint32_t ns = 0;
    int mesh = k->sh[4] && k->sh[4]->mesh;   // no vertex input, input assembly or tessellation: those states may not be given
    for (int i = 0; i < 5; i++) if (k->sh[i]) st[ns++] = (VkPipelineShaderStageCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, vksh_stage_bit(k->sh[i]), k->sh[i]->mod, "main", NULL};
    VkPipelineShaderStageRequiredSubgroupSizeCreateInfo sgr[5]; { uint32_t j = 0; for (int i = 0; i < 5; i++) if (k->sh[i]) { sg_pin(&st[j], k->sh[i], &sgr[j]); j++; } }
    VkVertexInputAttributeDescription va[16]; VkVertexInputBindingDescription vb[17]; VkVertexInputBindingDivisorDescriptionKHR vd[17]; uint32_t nvd = 0;
    for (int i = 0; i < k->nattr; i++) va[i] = (VkVertexInputAttributeDescription){k->attr[i].loc, k->attr[i].bind, (VkFormat)k->attr[i].fmt, k->attr[i].off};
    for (int i = 0; i < k->nbind; i++) {
        vb[i] = (VkVertexInputBindingDescription){i, k->bind[i].stride, (VkVertexInputRate)k->bind[i].rate};
        if (k->bind[i].rate && k->bind[i].divisor != 1) vd[nvd++] = (VkVertexInputBindingDivisorDescriptionKHR){i, k->bind[i].divisor};
    }
    VkPipelineVertexInputDivisorStateCreateInfoKHR vds = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO_KHR, NULL, nvd, vd};
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, nvd ? &vds : NULL, 0, k->nbind, vb, k->nattr, va};
    static const VkPrimitiveTopology rep[4] = {VK_PRIMITIVE_TOPOLOGY_POINT_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_PATCH_LIST};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, rep[k->topo_class == VKP_TOPO_ANY ? 2 : k->topo_class & 3], VK_FALSE};
    VkPipelineTessellationStateCreateInfo ts = {VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO, NULL, 0, k->patch_points ? k->patch_points : 3};
    VkPipelineViewportDepthClipControlCreateInfoEXT dcc = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_DEPTH_CLIP_CONTROL_CREATE_INFO_EXT, NULL, VK_TRUE};
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, k->depth_m1 && g_vk.has.depth_clip_control ? &dcc : NULL, 0, 0, NULL, 0, NULL};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, k->depth_clamp, VK_FALSE, vkp_polygon_mode(k->poly ? k->poly : NVN_POLYGON_MODE_FILL),
                                                 VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE, VK_FALSE, 0, 0, 0, 1.0f};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, (VkSampleCountFlagBits)(k->samples ? k->samples : 1), VK_FALSE, 0, NULL, k->a2c, VK_FALSE};
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState cba[8];
    for (int i = 0; i < k->ncolor; i++) {
        const vkp_att *a = &k->att[i];
        cba[i] = (VkPipelineColorBlendAttachmentState){a->blend, (VkBlendFactor)a->src, (VkBlendFactor)a->dst, (VkBlendOp)a->op, (VkBlendFactor)a->srca, (VkBlendFactor)a->dsta, (VkBlendOp)a->opa, a->wmask};
    }
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, k->logic_en, (VkLogicOp)k->logic_op, k->ncolor, cba, {0, 0, 0, 0}};
    VkDynamicState dyn[64]; uint32_t nd = 0;
    static const VkDynamicState always[] = {
        VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT, VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT, VK_DYNAMIC_STATE_LINE_WIDTH, VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
        VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_FRONT_FACE,
        VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY, VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE, VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,
        VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE, VK_DYNAMIC_STATE_DEPTH_BOUNDS, VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE, VK_DYNAMIC_STATE_STENCIL_OP, VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE,
        VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE, VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE};
    for (unsigned i = 0; i < sizeof always / sizeof *always; i++) if (!mesh || (always[i] != VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY && always[i] != VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE)) dyn[nd++] = always[i];
    if (g_vkp_dyn.vertex_input && !mesh) dyn[nd++] = VK_DYNAMIC_STATE_VERTEX_INPUT_EXT;
    if (g_vkp_dyn.blend_enable && k->ncolor) dyn[nd++] = VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT;
    if (g_vkp_dyn.blend_eq && k->ncolor) dyn[nd++] = VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT;
    if (g_vkp_dyn.write_mask && k->ncolor) dyn[nd++] = VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT;
    if (g_vkp_dyn.logic_op_enable) dyn[nd++] = VK_DYNAMIC_STATE_LOGIC_OP_ENABLE_EXT;
    if (g_vkp_dyn.logic_op) dyn[nd++] = VK_DYNAMIC_STATE_LOGIC_OP_EXT;
    if (g_vkp_dyn.a2c) dyn[nd++] = VK_DYNAMIC_STATE_ALPHA_TO_COVERAGE_ENABLE_EXT;
    if (g_vkp_dyn.polygon_mode) dyn[nd++] = VK_DYNAMIC_STATE_POLYGON_MODE_EXT;
    if (g_vkp_dyn.depth_clamp) dyn[nd++] = VK_DYNAMIC_STATE_DEPTH_CLAMP_ENABLE_EXT;
    if (g_vkp_dyn.patch_points && k->sh[3] && !mesh) dyn[nd++] = VK_DYNAMIC_STATE_PATCH_CONTROL_POINTS_EXT;
    VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, nd, dyn};
    VkFormat cf[8]; for (int i = 0; i < k->ncolor; i++) cf[i] = (VkFormat)k->cfmt[i];
    VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, NULL, 0, k->ncolor, cf,
                                        k->has_depth ? (VkFormat)k->dfmt : VK_FORMAT_UNDEFINED, k->has_stencil ? (VkFormat)k->dfmt : VK_FORMAT_UNDEFINED};
    VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri, 0, ns, st, g_vkp_dyn.vertex_input || mesh ? NULL : &vi, mesh ? NULL : &ia, k->sh[3] && !mesh ? &ts : NULL, &vp, &rs, &ms, &ds, &cb, &dy, *layout, VK_NULL_HANDLE, 0, VK_NULL_HANDLE, -1};
    VkPipeline p = VK_NULL_HANDLE;
    if (t_aot_part) { VkPipelineLayout gl = VK_NULL_HANDLE; return gpl_link(k, &ci, &gl); }   // gpl_aot: one part, nothing kept
    int cap = pipe_stats_wanted(k); if (cap) ci.flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR | VK_PIPELINE_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_KHR;
    // NXRT_VK_GPL=1: made from four parts compiled once each and linked (gpl_link, below); the whole pipeline only when that fails
    static int gm = -1, gv = 0; if (gm < 0) { const char *e = getenv("NXRT_VK_GPL_ONLY"); gm = 0; if (e && *e) sscanf(e, "%d/%d", &gm, &gv); }   // test: "m/v" = parts only where hash % m == v
    int gsel = 1; if (gm > 0) { char kk[40]; snprintf(kk, sizeof kk, "%s%s", k->sh[0] ? k->sh[0]->key : "-", k->sh[1] ? k->sh[1]->key : "-");
        uint64_t h = 1469598103934665603ull; for (const char *c = kk; *c; c++) h = (h ^ (uint8_t)*c) * 1099511628211ull; gsel = (int)((h >> 7) % (uint64_t)gm) == gv; }
    if (standin_on() && (t_prewarm || t_upgrade)) gsel = 0;   // stand-ins: the prewarm and the upgrade make whole pipelines
    // mesh pipelines are made whole (NXRT_VK_GPL_MESH=1: from parts): the ahead-of-time pass has no parts for mesh and task shaders (their pairs are
    // not known ahead), and made in play their pre-rasterization parts cost as much as the pipeline (up to 6 s, 2026-12-06 stand-in run)
    { static int gmesh = -1; if (gmesh < 0) { const char *e = getenv("NXRT_VK_GPL_MESH"); gmesh = e && *e == '1'; } if (mesh && !gmesh) gsel = 0; }
    if (!cap && gpl_on() && gsel) {
        VkPipelineLayout gl = VK_NULL_HANDLE;
        p = gpl_link(k, &ci, &gl);
        if (p) { *layout = gl; note_time(t0); g_st_gpl_linked++;
                 swr_lock_take(&g_pl);   // put_first + the layout + the stand-in mark at once: a reader sees all three or none
                 void *there = vk_hm_get(&g_gfx, k); VkPipeline q;
                 if (there && there != PIPE_FAILED && there != PIPE_PENDING) q = (VkPipeline)there;
                 else { vk_hm_put(&g_gfx, k, (void *)p); vk_hm_put(&g_gpl_layouts, k, (void *)gl); if (standin_on()) vk_hm_put(&g_standin, k, (void *)1); q = p; }
                 swr_lock_drop(&g_pl);
                 if (q != p) vkDestroyPipeline(g_vk.dev, p, NULL);
                 else if (standin_on()) { g_st_standin++; up_push(k); }
                 if (q == p) { if (t_prewarm) g_st.prewarmed++; else { g_st.graphics++; manifest_note_gfx(k); } }
                 t_last.ok = 0; return q; }
        g_st_gpl_failed++;
    }
    int stall = !t_prewarm && !t_async; STALL_BEGIN(stall);
    VkResult r = *layout ? vkCreateGraphicsPipelines(g_vk.dev, cap ? VK_NULL_HANDLE : g_vk.pcache, 1, &ci, NULL, &p) : VK_ERROR_INITIALIZATION_FAILED;
    STALL_END(stall);
    if (cap && r == VK_SUCCESS) pipe_stats_report(p, k);
    note_time(t0); slowlog(now_ns() - t0, k->sh, 0);
    if (r != VK_SUCCESS) {
        g_st.failed++;
        VKRED("graphics pipeline (vertex %s fragment %s geometry %s, %u colour targets) could not be created (%d): its draws are skipped",
              k->sh[0] ? k->sh[0]->key : "-", k->sh[1] ? k->sh[1]->key : "-", k->sh[2] ? k->sh[2]->key : "-", k->ncolor, r);
        if (t_upgrade) { swr_lock_take(&g_pl); vk_hm_del(&g_standin, k); swr_lock_drop(&g_pl); return VK_NULL_HANDLE; }   // the stand-in stays
        put_first(&g_gfx, k, VK_NULL_HANDLE); return VK_NULL_HANDLE;
    }
    if (t_upgrade) {   // the stand-in's place: the whole pipeline, its own layout; the stand-in destroyed 30 frames on
        uint64_t f = vk_game_frame(); VkPipeline keep = p;
        swr_lock_take(&g_pl);
        void *old = vk_hm_get(&g_gfx, k);
        if (old && old != PIPE_FAILED && old != PIPE_PENDING && vk_hm_get(&g_standin, k)) {
            vk_hm_put(&g_gfx, k, (void *)p); vk_hm_del(&g_gpl_layouts, k); vk_hm_del(&g_standin, k);
            if (g_nret == g_cret) { g_cret = g_cret ? 2 * g_cret : 64; g_ret = realloc(g_ret, (size_t)g_cret * sizeof *g_ret); }
            g_ret[g_nret].p = (VkPipeline)old; g_ret[g_nret].frame = f; g_nret++;
        } else keep = old && old != PIPE_FAILED && old != PIPE_PENDING ? (VkPipeline)old : VK_NULL_HANDLE;   // done already (the other path): ours goes
        int o = 0; for (int i = 0; i < g_nret; i++) { if (f >= g_ret[i].frame + 30) vkDestroyPipeline(g_vk.dev, g_ret[i].p, NULL); else g_ret[o++] = g_ret[i]; } g_nret = o;
        swr_lock_drop(&g_pl);
        if (keep != p) { vkDestroyPipeline(g_vk.dev, p, NULL); return keep; }
        vkpc_note_created(1); g_st_upgraded++; g_st_up_ns += now_ns() - t0;
        uint64_t n = g_st_upgraded; if (n == 1 || n % 100 == 0) VKLOG("pipelines: %llu stand-ins replaced by their whole pipelines so far (%llu made, %llu on the spot for draws that keep their picture), %.1f s (NXRT_VK_GPL_STANDIN)",
                                                                       (unsigned long long)n, (unsigned long long)g_st_standin, (unsigned long long)g_st_up_inline, g_st_up_ns / 1e9);
        return p;
    }
    VkPipeline q = put_first(&g_gfx, k, p);
    if (q == p) { if (t_prewarm) g_st.prewarmed++; else { g_st.graphics++; manifest_note_gfx(k); } vkpc_note_created(1); }
    return q;
}

// NXRT_VK_PIPE_STATS=KEY[,KEY...] (test, the GPU freeze): graphics pipelines using one of these shaders are compiled outside the pipeline cache with the driver's
// statistics and internal representations captured (VK_KHR_pipeline_executable_properties): the statistics go to the log, each text representation to
// <log>.pipe-<vertex key>-<executable>-<n>.txt. Shows what the driver made of a shader (registers, local memory, its own code if it gives it)
static int pipe_stats_wanted(const vkp_gkey *k) {
    static char pk[8][17]; static int npk = -1;
    if (npk < 0) { npk = 0; const char *e = getenv("NXRT_VK_PIPE_STATS"); while (e && *e && npk < 8) { if (strlen(e) >= 16) { memcpy(pk[npk], e, 16); pk[npk][16] = 0; npk++; } e = strchr(e, ','); if (e) e++; } }
    if (!npk || !g_vk.has.pipe_exec) return 0;
    for (int s = 0; s < 5; s++) if (k->sh[s]) for (int i = 0; i < npk; i++) if (!strcmp(k->sh[s]->key, pk[i])) return 1;
    return 0;
}
const char *nxrt_log_path(void);
static void pipe_stats_report(VkPipeline p, const vkp_gkey *k) {
    PFN_vkGetPipelineExecutablePropertiesKHR gp = (PFN_vkGetPipelineExecutablePropertiesKHR)vkGetDeviceProcAddr(g_vk.dev, "vkGetPipelineExecutablePropertiesKHR");
    PFN_vkGetPipelineExecutableStatisticsKHR gs = (PFN_vkGetPipelineExecutableStatisticsKHR)vkGetDeviceProcAddr(g_vk.dev, "vkGetPipelineExecutableStatisticsKHR");
    PFN_vkGetPipelineExecutableInternalRepresentationsKHR gr = (PFN_vkGetPipelineExecutableInternalRepresentationsKHR)vkGetDeviceProcAddr(g_vk.dev, "vkGetPipelineExecutableInternalRepresentationsKHR");
    if (!gp || !gs || !gr) { VKRED("pipeline stats: the extension's functions are missing"); return; }
    VkPipelineInfoKHR pi = {VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR, NULL, p}; uint32_t ne = 0; gp(g_vk.dev, &pi, &ne, NULL); if (ne > 8) ne = 8;
    VkPipelineExecutablePropertiesKHR ep[8]; for (uint32_t i = 0; i < ne; i++) ep[i] = (VkPipelineExecutablePropertiesKHR){VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR};
    gp(g_vk.dev, &pi, &ne, ep);
    for (uint32_t e = 0; e < ne; e++) {
        VkPipelineExecutableInfoKHR xi = {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR, NULL, p, e};
        char line[2048]; size_t n = (size_t)snprintf(line, sizeof line, "pipeline stats (vs %s, fs %s) executable %u \"%s\" (stages %#x, subgroup %u):", k->sh[0] ? k->sh[0]->key : "-", k->sh[1] ? k->sh[1]->key : "-", e, ep[e].name, ep[e].stages, ep[e].subgroupSize);
        uint32_t nst = 0; gs(g_vk.dev, &xi, &nst, NULL); if (nst > 32) nst = 32;
        VkPipelineExecutableStatisticKHR st[32]; for (uint32_t i = 0; i < nst; i++) st[i] = (VkPipelineExecutableStatisticKHR){VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR};
        gs(g_vk.dev, &xi, &nst, st);
        for (uint32_t i = 0; i < nst && n < sizeof line - 80; i++) {
            if (st[i].format == VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_FLOAT64_KHR) n += (size_t)snprintf(line + n, sizeof line - n, " %s=%g;", st[i].name, st[i].value.f64);
            else if (st[i].format == VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR) n += (size_t)snprintf(line + n, sizeof line - n, " %s=%lld;", st[i].name, (long long)st[i].value.i64);
            else if (st[i].format == VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_BOOL32_KHR) n += (size_t)snprintf(line + n, sizeof line - n, " %s=%s;", st[i].name, st[i].value.b32 ? "yes" : "no");
            else n += (size_t)snprintf(line + n, sizeof line - n, " %s=%llu;", st[i].name, (unsigned long long)st[i].value.u64);
        }
        VKLOG("%s", line);
        uint32_t nr = 0; gr(g_vk.dev, &xi, &nr, NULL); if (nr > 8) nr = 8;
        VkPipelineExecutableInternalRepresentationKHR ir[8]; for (uint32_t i = 0; i < nr; i++) ir[i] = (VkPipelineExecutableInternalRepresentationKHR){VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INTERNAL_REPRESENTATION_KHR};
        gr(g_vk.dev, &xi, &nr, ir);
        for (uint32_t i = 0; i < nr; i++) ir[i].pData = ir[i].dataSize ? malloc(ir[i].dataSize) : NULL;
        if (nr) gr(g_vk.dev, &xi, &nr, ir);
        for (uint32_t i = 0; i < nr; i++) {
            char path[1200]; const char *lp = nxrt_log_path(); snprintf(path, sizeof path, "%s.pipe-%s-%u-%u.%s", lp && *lp ? lp : "nxrt", k->sh[0] ? k->sh[0]->key : "nokey", e, i, ir[i].isText ? "txt" : "bin");
            FILE *f = ir[i].pData ? swr_fopen(path, "wb") : NULL; if (f) { fwrite(ir[i].pData, 1, ir[i].isText && ir[i].dataSize ? strnlen((const char *)ir[i].pData, ir[i].dataSize) : ir[i].dataSize, f); fclose(f); }
            VKLOG("pipeline stats: executable %u representation %u \"%s\" (%s, %zu bytes)%s%s", e, i, ir[i].name, ir[i].description, ir[i].dataSize, f ? " written to " : "", f ? path : "");
            free(ir[i].pData);
        }
    }
}

// ---------- Async graphics pipelines (NXRT_VK_ASYNC_PIPE, default on) ----------
// A pipeline the replay draws with for the first time and that nothing made ahead was compiled on the spot: in a place not visited before (Ocarina of Time's
// Market) frames waited minutes for hundreds of them, one after another, on the replay thread. Now a miss is queued for NXRT_VK_ASYNC_PIPE_THREADS threads
// (default 8) and the replay waits NXRT_VK_ASYNC_PIPE_WAIT ms (default 4) for it; when it is not made by then its draws are skipped until it is (as emulators'
// asynchronous shader building: an object appears a few frames late). Compute pipelines stay synchronous: a skipped dispatch would lose the game's data
static struct { vkp_gkey *q; int cap, head, n; swr_lock lk; swr_cond cv, done; swr_thread *th[16]; int nth; _Atomic int stop; int wait_ms;
                _Atomic uint64_t queued, made, waited_ok, skipped; } g_ap;
static unsigned __stdcall ap_main(void *a) {
    (void)a;
    swr_thread_name("vk async pipelines");
    t_async = 1;
    for (;;) {
        swr_lock_take(&g_ap.lk);
        while (!g_ap.n && !atomic_load(&g_ap.stop)) swr_cond_wait(&g_ap.cv, &g_ap.lk, SWR_FOREVER);
        if (atomic_load(&g_ap.stop)) { swr_lock_drop(&g_ap.lk); break; }
        vkp_gkey k = g_ap.q[g_ap.head]; g_ap.head = (g_ap.head + 1) % g_ap.cap; g_ap.n--;
        swr_lock_drop(&g_ap.lk);
        VkPipelineLayout l = vkp_layout(k.sh);
        int up = 0, done = 0;
        if (g_standin.n) { swr_lock_take_shared(&g_pl); void *h = vk_hm_get(&g_gfx, &k); up = vk_hm_get(&g_standin, &k) != NULL;
                           done = !up && h && h != PIPE_PENDING && h != PIPE_FAILED; swr_lock_drop_shared(&g_pl); }   // (up_wait's: a stand-in's whole pipeline, or made already)
        if (!done) { t_upgrade = up; make_graphics(&k, &l); t_upgrade = 0; }
        atomic_fetch_add(&g_ap.made, 1);
        swr_lock_take(&g_ap.lk); swr_cond_wake_all(&g_ap.done); swr_lock_drop(&g_ap.lk);
    }
    return 0;
}
static int ap_on(void) {
    static int v = -1;
    if (v >= 0) return v;
    const char *e = getenv("NXRT_VK_ASYNC_PIPE"); v = !(e && *e && !atoi(e));
    if (!v) { VKLOG("async pipelines off (NXRT_VK_ASYNC_PIPE=0): first draws wait for their pipelines"); return v; }
    int n = 8; if ((e = getenv("NXRT_VK_ASYNC_PIPE_THREADS")) && atoi(e) > 0) n = atoi(e); if (n > 16) n = 16;   // 8 since 2026-11-24: idle in steady play; a load hold (gfx_vk.c) waits for a whole batch, 75 pipelines 5+ s on 4 threads, 2.9 s on 8
    g_ap.wait_ms = 4; if ((e = getenv("NXRT_VK_ASYNC_PIPE_WAIT")) && *e) g_ap.wait_ms = atoi(e);
    swr_lock_init(&g_ap.lk); swr_cond_init(&g_ap.cv); swr_cond_init(&g_ap.done);
    g_ap.cap = 4096; g_ap.q = malloc((size_t)g_ap.cap * sizeof *g_ap.q);
    for (int i = 0; i < n; i++) g_ap.th[g_ap.nth++] = swr_thread_start(ap_main, NULL, 0);
    VKLOG("async pipelines: a graphics pipeline not made yet is compiled on %d threads; its draws wait up to %d ms, then are skipped until it is ready (NXRT_VK_ASYNC_PIPE=0: wait)", n, g_ap.wait_ms);
    return v;
}
// A draw into a target that is not drawn every frame waits for its pipeline (vk_replay.c sets this for the draw): a texture the game draws once and keeps
// (Ocarina's NAVI name label, 2026-12-03 a5: the text never showed) or a target drawn for the first time would keep the draw's absence for good, where a
// skipped draw into the picture or a shadow map is drawn again a frame later. NXRT_VK_PIPE_WAIT_NEW_TARGETS=0: every draw may be skipped, as before
static _Atomic uint64_t g_mw_draws, g_mw_ns;
void vkp_set_must_wait(int on) { t_must_wait = on; }
// b19: graphics pipelines queued because a draw found none made yet (the async threads' misses), for the overlay's first-play note
uint64_t vkp_pipeline_misses(void) { return atomic_load(&g_ap.queued); }
int vkp_wait_new_targets(void) { static int v = -1; if (v < 0) { const char *e = getenv("NXRT_VK_PIPE_WAIT_NEW_TARGETS"); v = !(e && *e == '0');
    VKLOG("async pipelines: %s", v ? "a draw into a target not drawn every frame waits for its pipeline (NXRT_VK_PIPE_WAIT_NEW_TARGETS=0: skipped as any other)" : "every draw is skipped while its pipeline compiles (NXRT_VK_PIPE_WAIT_NEW_TARGETS=0)"); } return v; }
// A draw that keeps its picture and found a stand-in: its whole pipeline goes to the FRONT of the misses' queue (all the threads, as a miss: made one by
// one on this thread, a load's ~100 of them held the load 8 s) and the draw waits for it (20 s at most), as a draw whose pipeline is missing waits
static VkPipeline up_wait(const vkp_gkey *k, VkPipelineLayout *layout) {
    uint64_t t0 = now_ns();
    swr_lock_take(&g_ap.lk);
    if (g_ap.n < g_ap.cap) { g_ap.head = (g_ap.head + g_ap.cap - 1) % g_ap.cap; g_ap.q[g_ap.head] = *k; g_ap.n++; atomic_fetch_add(&g_ap.queued, 1); swr_cond_wake(&g_ap.cv); }
    swr_lock_drop(&g_ap.lk);
    STALL_BEGIN(1);
    void *hit = NULL; int si = 1;
    while (si && now_ns() - t0 < 20000000000ull) {
        swr_lock_take(&g_ap.lk); swr_cond_wait(&g_ap.done, &g_ap.lk, 5); swr_lock_drop(&g_ap.lk);
        swr_lock_take_shared(&g_pl); hit = vk_hm_get(&g_gfx, k); si = vk_hm_get(&g_standin, k) != NULL; swr_lock_drop_shared(&g_pl);
    }
    STALL_END(1); g_st_up_inline++;
    if (si || !hit || hit == PIPE_FAILED || hit == PIPE_PENDING) return VK_NULL_HANDLE;   // (the caller draws with the stand-in)
    *layout = vkp_layout(k->sh);
    return (VkPipeline)hit;
}
static void up_push(const vkp_gkey *k) {   // a queue that is full leaves the stand-in in place
    swr_lock_take(&g_up.lk);
    if (g_up.q && g_up.n < g_up.cap) { g_up.q[(g_up.head + g_up.n) % g_up.cap] = *k; g_up.n++; swr_cond_wake(&g_up.cv); }
    swr_lock_drop(&g_up.lk);
}
static VkPipeline ap_request(const vkp_gkey *k, VkPipelineLayout *layout, int queue) {
    if (queue) {
        swr_lock_take(&g_ap.lk); swr_lock_take(&g_pl);
        void *there = vk_hm_get(&g_gfx, k);
        int add = !there && g_ap.n < g_ap.cap;
        if (add) { vk_hm_put(&g_gfx, k, PIPE_PENDING); g_ap.q[(g_ap.head + g_ap.n) % g_ap.cap] = *k; g_ap.n++; atomic_fetch_add(&g_ap.queued, 1); swr_cond_wake(&g_ap.cv); atomic_store(&g_last_miss_ns, now_ns()); }
        swr_lock_drop(&g_pl); swr_lock_drop(&g_ap.lk);
        if (!there && !add) return make_graphics(k, layout);   // the queue is full: made here
    }
    // only the draw that queued it waits (a pipeline gets one wait): later draws with it while it compiles are skipped at once, or a frame
    // with a few hundred such draws took a second
    uint64_t t_in = now_ns(), end = t_in + (queue && g_ap.wait_ms > 0 ? (uint64_t)g_ap.wait_ms : 0) * 1000000ull;
    int must = t_must_wait; if (must) end = t_in + 20000ull * 1000000ull;   // a must-wait draw: until it is made (20 s at most: a driver that hangs)
    if (must) STALL_BEGIN(1);   // the guest clock holds over a long wait (runtime/main.c), as for a pipeline made on the spot
    void *hit, *gl;
    for (;;) {
        swr_lock_take_shared(&g_pl); hit = vk_hm_get(&g_gfx, k); gl = vk_hm_get(&g_gpl_layouts, k); swr_lock_drop_shared(&g_pl);
        if (hit != PIPE_PENDING) break;
        uint64_t t = now_ns(); if (t >= end) break;
        // (a must-wait draw looks again every 5 ms: a pipeline a prewarm thread is making wakes nobody)
        DWORD ms = (DWORD)((end - t) / 1000000 + 1); if (must && ms > 5) ms = 5;
        swr_lock_take(&g_ap.lk); swr_cond_wait(&g_ap.done, &g_ap.lk, ms); swr_lock_drop(&g_ap.lk);
    }
    if (must) { STALL_END(1); uint64_t d = now_ns() - t_in, n = atomic_fetch_add(&g_mw_draws, 1) + 1; atomic_fetch_add(&g_mw_ns, d);
        if (n == 1 || n % 200 == 0 || d > 250000000ull)
            VKLOG("async pipelines: a draw into a target not drawn every frame waited %.0f ms for its pipeline (%llu such waits, %.1f s in all)", d / 1e6,
                  (unsigned long long)n, atomic_load(&g_mw_ns) / 1e9); }
    if (hit == PIPE_PENDING || !hit) {
        uint64_t n = atomic_fetch_add(&g_ap.skipped, 1) + 1;
        if (n == 1 || n % 1000 == 0) VKLOG("async pipelines: %llu draws skipped while their pipelines compile so far; %llu queued, %llu made (%.1f s on the threads), %llu ready within the wait",
                                           (unsigned long long)n, (unsigned long long)atomic_load(&g_ap.queued), (unsigned long long)atomic_load(&g_ap.made), g_ap_ns / 1e9, (unsigned long long)atomic_load(&g_ap.waited_ok));
        return VK_NULL_HANDLE;
    }
    if (hit == PIPE_FAILED) return VK_NULL_HANDLE;
    atomic_fetch_add(&g_ap.waited_ok, 1);
    if (must && g_standin.n && !standin_mw()) {   // made as a stand-in while this draw waited: a draw that keeps its picture waits for the whole one (as vkp_graphics)
        swr_lock_take_shared(&g_pl); int si = vk_hm_get(&g_standin, k) != NULL; swr_lock_drop_shared(&g_pl);
        if (si) { VkPipeline w = up_wait(k, layout); if (w) return w; }
    }
    if (gl) *layout = (VkPipelineLayout)gl;
    return (VkPipeline)hit;
}
// The load hold (gfx_vk.c gfx_present): the pipelines queued here and not made yet, and a wait until there are none (or max_ns has passed) → those left
uint64_t vkp_ap_made(void) { return atomic_load(&g_ap.made); }
int vkp_ap_pending(void) { return g_ap.nth ? (int)(atomic_load(&g_ap.queued) - atomic_load(&g_ap.made)) : 0; }
int vkp_ap_drain(uint64_t max_ns) {
    if (!g_ap.nth) return 0;
    uint64_t end = now_ns() + max_ns;
    swr_lock_take(&g_ap.lk);
    for (;;) {
        int left = (int)(atomic_load(&g_ap.queued) - atomic_load(&g_ap.made));
        uint64_t t = now_ns();
        if (left <= 0 || t >= end) { swr_lock_drop(&g_ap.lk); return left > 0 ? left : 0; }
        swr_cond_wait(&g_ap.done, &g_ap.lk, (DWORD)((end - t) / 1000000 + 1));
    }
}
static void ap_stop(void) {
    if (!g_ap.nth) return;
    swr_lock_take(&g_ap.lk); atomic_store(&g_ap.stop, 1); swr_cond_wake_all(&g_ap.cv); swr_lock_drop(&g_ap.lk);
    for (int i = 0; i < g_ap.nth; i++) { swr_thread_join(g_ap.th[i], SWR_FOREVER); swr_thread_close(g_ap.th[i]); }
    free(g_ap.q); g_ap.q = NULL; g_ap.nth = 0;
    if (g_up.nth) { swr_lock_take(&g_up.lk); atomic_store(&g_up.stop, 1); swr_cond_wake_all(&g_up.cv); swr_lock_drop(&g_up.lk);
        for (int i = 0; i < g_up.nth; i++) { swr_thread_join(g_up.th[i], SWR_FOREVER); swr_thread_close(g_up.th[i]); } g_up.nth = 0; }
    free(g_up.q); g_up.q = NULL; g_up.n = 0;
}

// A compute pipeline being made is PIPE_PENDING in g_cs: a second thread that needs it waits for the first (the replay used to compile its own copy beside the
// prewarm's: Splatoon Raiders' upscaler, 27 s on the replay thread while the prewarm thread made the same pipeline), a prewarm thread moves on
static VkPipeline cs_make(const vks_shader *cs, VkPipelineLayout layout) {   // the caller has put PIPE_PENDING
    uint64_t t0 = now_ns();
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, NULL, 0,
                                      {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_COMPUTE_BIT, cs->mod, "main", NULL}, layout, VK_NULL_HANDLE, -1};
    VkPipelineShaderStageRequiredSubgroupSizeCreateInfo sgr; sg_pin(&ci.stage, cs, &sgr);   // 32 lanes, as Maxwell (see sg_pin)
    VkPipeline p = VK_NULL_HANDLE;
    vkp_gkey sk; memset(&sk, 0, sizeof sk); sk.sh[0] = cs; int cap = pipe_stats_wanted(&sk);   // NXRT_VK_PIPE_STATS names compute shaders too (the report's "vs" is the compute shader)
    if (cap) ci.flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR | VK_PIPELINE_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_KHR;
    int stall = !t_prewarm && !t_async; STALL_BEGIN(stall);
    static int pw_pc = -1; if (pw_pc < 0) { const char *e = getenv("NXRT_VK_CS_PREWARM_PCACHE"); pw_pc = !(e && *e == '0'); }
    VkResult r = layout ? vkCreateComputePipelines(g_vk.dev, cap || (t_cs_phase2 && !pw_pc) ? VK_NULL_HANDLE : g_vk.pcache, 1, &ci, NULL, &p) : VK_ERROR_INITIALIZATION_FAILED;
    STALL_END(stall);
    if (cap && r == VK_SUCCESS) pipe_stats_report(p, &sk);
    note_time(t0); { const vks_shader *s1[5] = {cs}; slowlog(now_ns() - t0, s1, 1); }
    if (r != VK_SUCCESS) { g_st.failed++; VKRED("compute pipeline %s could not be created (%d): its dispatches are skipped", cs->key, r); put_first(&g_cs, &cs, VK_NULL_HANDLE); return VK_NULL_HANDLE; }
    VkPipeline q = put_first(&g_cs, &cs, p);
    if (q == p) { if (t_prewarm) g_st.prewarmed++; else { g_st.compute++; manifest_note_cs(cs); } vkpc_note_created(1); }
    return q;
}
// 1: this thread now makes it (PIPE_PENDING put); 0: there (*hit) or someone else makes it (*hit == PIPE_PENDING)
static int cs_claim(const vks_shader *cs, void **hit) {
    swr_lock_take(&g_pl); *hit = vk_hm_get(&g_cs, &cs); int mine = !*hit; if (mine) vk_hm_put(&g_cs, &cs, PIPE_PENDING); swr_lock_drop(&g_pl);
    return mine;
}
VkPipeline vkp_compute(const vks_shader *cs, VkPipelineLayout *layout) {
    *layout = vkp_layout_cs(cs);
    void *hit;
    for (uint64_t t0 = 0;;) {
        if (cs_claim(cs, &hit)) return cs_make(cs, *layout);
        if (hit == PIPE_FAILED) return VK_NULL_HANDLE;
        if (hit != PIPE_PENDING) return (VkPipeline)hit;
        if (t_prewarm) return VK_NULL_HANDLE;   // another thread makes it
        if (!t0) { t0 = now_ns(); if (!t_async) STALL_BEGIN(1); }
        swr_sleep_ms(1);
        swr_lock_take_shared(&g_pl); hit = vk_hm_get(&g_cs, &cs); swr_lock_drop_shared(&g_pl);
        if (hit != PIPE_PENDING) { if (!t_async) STALL_END(1); { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16) VKLOG("compute pipeline %s: waited %.0f ms for the thread making it", cs->key, (now_ns() - t0) / 1e6); }
                                   return hit == PIPE_FAILED || !hit ? VK_NULL_HANDLE : (VkPipeline)hit; }
    }
}
// Big compute pipelines in the background (NXRT_VK_CS_BG_WORDS, default 200000 words; 0 = off): a compute shader that large whose pipeline is not made yet is made
// on a thread of its own and the dispatch is told so (*pending) instead of waiting. Splatoon Raiders' agl NDSR upscaler (c1b8edc09e3313b1, a network of ~2.3 M
// words) took 27-55 s to compile on a cold NVIDIA cache, and the game stood still for it; the caller stands in for it meanwhile (vk_replay.c dispatch)
static unsigned __stdcall cs_bg_main(void *a) {
    const vks_shader *cs = a; t_async = 1;
    swr_thread_name("vk big compute pipeline");
    uint64_t t0 = now_ns(); VkPipeline p = cs_make(cs, vkp_layout_cs(cs));
    VKLOG("compute pipeline %s (%u words) made in the background in %.1f s%s", cs->key, cs->spv_words, (now_ns() - t0) / 1e9, p ? "" : ": FAILED");
    return 0;
}
VkPipeline vkp_compute_try(const vks_shader *cs, VkPipelineLayout *layout, int *pending) {
    *pending = 0;
    swr_lock_take_shared(&g_pl); void *hit = vk_hm_get(&g_cs, &cs); swr_lock_drop_shared(&g_pl);
    if (hit == PIPE_PENDING) { *layout = vkp_layout_cs(cs); *pending = 1; return VK_NULL_HANDLE; }
    int big = vkc_int("cs_bg_words", 200000);
    if (hit || !big || cs->spv_words < (uint32_t)big) return vkp_compute(cs, layout);
    *layout = vkp_layout_cs(cs);
    if (!cs_claim(cs, &hit)) { if (hit == PIPE_PENDING) { *pending = 1; return VK_NULL_HANDLE; } return hit == PIPE_FAILED ? VK_NULL_HANDLE : (VkPipeline)hit; }
    swr_thread *th = swr_thread_start(cs_bg_main, (void *)cs, 0);
    if (!th) return cs_make(cs, *layout);
    swr_thread_close(th);
    VKLOG("compute pipeline %s (%u words) is made in the background: its dispatches are stood in for until it is ready (NXRT_VK_CS_BG_WORDS=0: wait)", cs->key, cs->spv_words);
    *pending = 1; return VK_NULL_HANDLE;
}

void vkp_stats(vkp_stats_t *s) { *s = g_st; }

// ---------- M6 phase B: the pipeline manifest and the prewarm ----------
// Every graphics and compute pipeline the replay makes is listed in pipelines.tsv beside the pipeline cache (vk_pcache.c's folder), device-independently: its shaders
// by key with the variants that made them, then the rest of its key in hex (trailing zeros left out). At start two threads at below-normal priority make every
// pipeline listed there and in a seed list (NXRT_VK_PIPELINE_SEED: the same format from any device, e.g. one the installer ships) whose shaders the cache has, in the
// order listed, while the game boots and loads: a pipeline made ahead is found where it is first drawn, so an empty pipeline cache no longer stalls that frame (M5-C,
// M6 phase A: single stalls up to ~2 s in the first minute). The replay's own misses are still made on the spot. NXRT_VK_PREWARM=0 turns the prewarm off,
// NXRT_VK_MANIFEST=0 the listing. Lines: G <vs> <fs> <gs> <tcs> <tes> <key hex> / C <cs>, tab-separated; a shader is "-", <key>, <key>/v<mask hex>:<types>, <key>/f<flags>
static swr_lock g_mf_lk = SWR_LOCK_INIT; static FILE *g_mf; static int g_mf_state;   // 0 not opened yet, 1 open, -1 off
static vk_hmap g_mf_seen = {8};   // the lines listed already (by hash)
static uint64_t line_hash(const char *l) { return vk_hm_hash(l, (uint32_t)strlen(l)) | 1; }
static int manifest_path(char *out, size_t n) {
    const char *pc = vkpc_path(); if (!pc || !pc[0]) return -1;
    char dir[1100]; snprintf(dir, sizeof dir, "%s", pc); size_t l = strlen(dir); swr_dirname(dir); if (strlen(dir) == l) return -1;
    snprintf(out, n, "%s" SWR_SEP "pipelines.tsv", dir);
    return 0;
}
static int sh_desc(const vks_shader *s, char *o, size_t n) {
    if (!s) return snprintf(o, n, "-");
    int k = snprintf(o, n, "%s", s->key);
    if (s->vin_mask) { k += snprintf(o + k, n - k, "/v%x:", s->vin_mask); for (int l = 0; l < 32; l++) if (s->vin_mask >> l & 1) k += snprintf(o + k, n - k, "%u", s->vin_ct[l]); }
    if (s->fs_flags) k += snprintf(o + k, n - k, "/f%u", s->fs_flags);
    return k;
}
static void manifest_add(const char *line) {   // appended and flushed at once: a run that is killed keeps what it listed
    uint64_t h = line_hash(line);
    swr_lock_take(&g_mf_lk);
    if (!g_mf_state) {
        const char *e = getenv("NXRT_VK_MANIFEST"); char p[1200];
        g_mf_state = (e && *e && !atoi(e)) || manifest_path(p, sizeof p) || !(g_mf = swr_fopen(p, "ab")) ? -1 : 1;
    }
    if (g_mf_state > 0 && !vk_hm_get(&g_mf_seen, &h)) { vk_hm_put(&g_mf_seen, &h, (void *)1); fputs(line, g_mf); fputc('\n', g_mf); fflush(g_mf); }
    swr_lock_drop(&g_mf_lk);
}
static void manifest_note_gfx(const vkp_gkey *k) {
    char l[2048]; int o = snprintf(l, sizeof l, "G");
    for (int i = 0; i < 5; i++) { l[o++] = '\t'; o += sh_desc(k->sh[i], l + o, sizeof l - (size_t)o); }
    const uint8_t *t = (const uint8_t *)k + offsetof(vkp_gkey, cfmt); size_t tn = sizeof *k - offsetof(vkp_gkey, cfmt);
    while (tn && !t[tn - 1]) tn--;
    l[o++] = '\t'; for (size_t i = 0; i < tn && o + 3 < (int)sizeof l; i++) o += snprintf(l + o, sizeof l - (size_t)o, "%02x", t[i]);
    manifest_add(l);
}
static void manifest_note_cs(const vks_shader *cs) { char l[64]; snprintf(l, sizeof l, "C\t%s", cs->key); manifest_add(l); }
static void manifest_close(void) {
    swr_lock_take(&g_mf_lk);
    if (g_mf) fclose(g_mf);
    g_mf = NULL; g_mf_state = 0; vk_hm_free(&g_mf_seen);
    swr_lock_drop(&g_mf_lk);
}

typedef struct { char sh[5][64]; uint8_t tail[sizeof(vkp_gkey)]; uint16_t tn; uint8_t cs; } pw_ent;
static struct { pw_ent *e; int n, cap; _Atomic int next, skipped, threads; _Atomic int stop; swr_thread *th[8]; int nth; uint64_t t0;
                char (*ck)[17]; int nck; _Atomic int cnext, cmade, cfail; int cbuilt; swr_lock clk; FILE *cdone; uint64_t ct0;
                _Atomic unsigned char *late; _Atomic int lnext, nlate; } g_pw;   // late: the listed big compute pipelines, made after the graphics ones (pw_main)
static void pw_read(const char *path, const char *what) {   // the entries of one list (lines seen before are not listed again)
    FILE *f = swr_fopen(path, "rb"); if (!f) return;
    char l[2048]; int n0 = g_pw.n;
    while (fgets(l, sizeof l, f)) {
        size_t len = strlen(l); while (len && (l[len - 1] == '\n' || l[len - 1] == '\r')) l[--len] = 0;
        if (!len || (l[0] != 'G' && l[0] != 'C') || l[1] != '\t') continue;
        uint64_t h = line_hash(l);
        swr_lock_take(&g_mf_lk); int seen = vk_hm_get(&g_mf_seen, &h) != NULL; if (!seen) vk_hm_put(&g_mf_seen, &h, (void *)1); swr_lock_drop(&g_mf_lk);
        if (seen) continue;
        if (g_pw.n == g_pw.cap) { g_pw.cap = g_pw.cap ? 2 * g_pw.cap : 256; g_pw.e = realloc(g_pw.e, (size_t)g_pw.cap * sizeof *g_pw.e); }
        pw_ent *e = &g_pw.e[g_pw.n]; memset(e, 0, sizeof *e);
        char *f2 = l + 2, *tab; int i = 0;
        e->cs = l[0] == 'C';
        for (; i < (e->cs ? 1 : 6) && f2; i++) {
            tab = strchr(f2, '\t'); if (tab) *tab = 0;
            if (i < 5) snprintf(e->sh[i], sizeof e->sh[i], "%s", f2);
            else for (size_t k = 0; f2[2 * k] && f2[2 * k + 1] && k < sizeof e->tail; k++) { unsigned v; if (sscanf(f2 + 2 * k, "%2x", &v) != 1) break; e->tail[k] = (uint8_t)v; e->tn = (uint16_t)(k + 1); }
            f2 = tab ? tab + 1 : NULL;
        }
        if (strlen(e->sh[0]) < 16 && strlen(e->sh[4]) < 16) continue;   // a mesh pipeline has no vertex shader: left out of the list they were made in the race, 300 to 500 ms each
        g_pw.n++;
    }
    fclose(f);
    VKLOG("pipeline prewarm: %d pipelines listed in %s (%s)", g_pw.n - n0, path, what);
}
static const vks_shader *pw_shader(const char *d, int *missing) {   // "-" → NULL; a missing shader sets *missing
    if (!strcmp(d, "-") || !d[0]) return NULL;
    char key[17]; memcpy(key, d, 16); key[16] = 0;
    const vks_shader *s = vksh_by_key(key);
    if (!s) { *missing = 1; return NULL; }
    const char *v = strstr(d, "/v");
    if (v) {
        char *end; uint32_t mask = (uint32_t)strtoul(v + 2, &end, 16); uint8_t ct[32] = {0};
        if (*end == ':') { end++; for (int l = 0; l < 32; l++) if (mask >> l & 1) { if (*end < '0' || *end > '2') { *missing = 1; return NULL; } ct[l] = (uint8_t)(*end++ - '0'); } }
        s = vksh_vin_variant(s, mask, ct);
    }
    const char *f = strstr(d, "/f");
    if (f) s = vksh_fs_variant(s, atoi(f + 2));
    return s;
}
// ---------- Phase 2: every compute shader of the cache (NXRT_VK_PREWARM_CS, default 1) ----------
// A compute pipeline depends on its shader alone, so all of them can be made before the game needs them: in a place not visited before
// the replay made them on the spot (Hyrule Field with no caches: 13.7 s of them, single frames up to 7.5 s). The keys done go to
// <pipeline cache>.csdone: a later start skips them (the pipeline cache answers those in a few ms); the list is emptied with the cache.
// Each key is also written there as "?<key>" BEFORE its compile: a key tried on an earlier start and never finished (the driver ran out of memory or time and
// the game was stopped: RADV on Ocarina's d15370a382630d4e, >8 GB even with its helpers inlined) is left out from then on, and only made if the game needs it
int nxs_list(const char *stage, char (**out)[17]); void nxs_release(const char *key);
void vkpc_stats(uint64_t *created, uint64_t *saves, uint64_t *bytes, uint64_t *loaded);
static int cs_prewarm_on(void) { const char *e = getenv("NXRT_VK_PREWARM_CS"); return !(e && *e && !atoi(e)); }
static void cs_list_build(void) {   // g_pw.clk held
    uint64_t t0 = now_ns(); char (*all)[17] = NULL; int n = nxs_list("cs", &all);
    vk_hmap done = {17}; char path[MAX_PATH * 3] = "";
    const char *pc = vkpc_path();
    if (pc && pc[0]) { snprintf(path, sizeof path, "%s.csdone", pc);
#ifndef _WIN32
        // until c3 the cache path was built with '\\' and plain fopen took "vk\\pipelines-....csdone" for one file name beside the folder
        // (2026-12-03); a list kept under that name is moved in, so nothing is made again
        char old[MAX_PATH * 3]; snprintf(old, sizeof old, "%s", path);
        char *bs = strrchr(old, '/'); if (bs) *bs = '\\';
        if (bs) { FILE *t = swr_fopen(path, "rb"); if (t) fclose(t); else if (!rename(old, path)) VKLOG("compute prewarm: its list moved to %s", path); }
#endif
    }
    uint64_t loaded = 0, x1, x2, x3; vkpc_stats(&x1, &x2, &x3, &loaded);
    int had = 0, stuck = 0; vk_hmap tried = {17};
    if (path[0] && loaded) { FILE *f = swr_fopen(path, "rb"); char l[64];
        while (f && fgets(l, sizeof l, f)) { int q = l[0] == '?'; if (strlen(l + q) >= 16) { char k[17]; memcpy(k, l + q, 16); k[16] = 0;
            if (q) vk_hm_put(&tried, k, (void *)1); else if (!vk_hm_get(&done, k)) { vk_hm_put(&done, k, (void *)1); had++; } } } if (f) fclose(f); }
    if (path[0]) g_pw.cdone = swr_fopen(path, loaded ? "ab" : "wb");   // no pipeline cache loaded: the list starts again
    g_pw.ck = malloc((size_t)(n ? n : 1) * 17); g_pw.nck = 0;
    for (int i = 0; i < n; i++) if (!vk_hm_get(&done, all[i])) {
        if (vk_hm_get(&tried, all[i])) { if (stuck++ < 8) VKLOG("compute prewarm: %s left out: tried on an earlier start, never finished", all[i]); continue; }
        memcpy(g_pw.ck[g_pw.nck++], all[i], 17); }
    free(all); vk_hm_free(&done); vk_hm_free(&tried); g_pw.ct0 = now_ns(); g_pw.cbuilt = 1;
    VKLOG("compute prewarm: %d compute shaders in the cache, %d made on this device before, %d left out (never finished before), %d to make (%.1f s to list; NXRT_VK_PREWARM_CS=0: off)",
          n, had, stuck, g_pw.nck, (now_ns() - t0) / 1e9);
}
static void cs_prewarm(void) {
    if (!cs_prewarm_on()) return;
    swr_lock_take(&g_pw.clk); if (!g_pw.cbuilt) cs_list_build(); swr_lock_drop(&g_pw.clk);
    t_cs_phase2 = 1;
    for (;;) {
        int i = atomic_fetch_add(&g_pw.cnext, 1);
        if (i >= g_pw.nck || atomic_load(&g_pw.stop)) break;
        swr_lock_take(&g_pw.clk); if (g_pw.cdone) { fprintf(g_pw.cdone, "?%s\n", g_pw.ck[i]); fflush(g_pw.cdone); } swr_lock_drop(&g_pw.clk);
        const vks_shader *cs = vksh_prewarm(g_pw.ck[i]); VkPipelineLayout l; VkPipeline p = VK_NULL_HANDLE;
        if (cs && cs->stage == VKS_CS) p = vkp_compute(cs, &l);
        if (p) { atomic_fetch_add(&g_pw.cmade, 1); swr_lock_take(&g_pw.clk); if (g_pw.cdone) { fprintf(g_pw.cdone, "%s\n", g_pw.ck[i]); fflush(g_pw.cdone); } swr_lock_drop(&g_pw.clk); }
        else atomic_fetch_add(&g_pw.cfail, 1);
        int d = atomic_load(&g_pw.cmade) + atomic_load(&g_pw.cfail);
        if (d % 500 == 0 || d == g_pw.nck) VKLOG("compute prewarm: %d of %d done (%d could not be made), %.0f s", d, g_pw.nck, (int)atomic_load(&g_pw.cfail), (now_ns() - g_pw.ct0) / 1e9);
    }
}
// ---------- Phase 3: pipeline parts for every graphics shader of the cache, ahead of time (NXRT_VK_GPL_AOT=1 with NXRT_VK_GPL=1, off; 2026-12-06) ----------
// The play-session stutter is pipelines for shaders this PC never compiled (research/slow1206: 0 of 158 were new mixes of known shaders), and a
// pipeline part costs about what a whole pipeline does, so parts only help when they exist BEFORE play. In the pipelines-only run (NXRT_PIPELINES_ONLY=1)
// this pass makes, for every vertex and fragment shader of the cache that no listed pipeline uses (phase 1 makes those with their real state), its
// pre-rasterization or fragment-shader part into the pipeline cache and lets it go; in play (NXRT_VK_GPL=1) gpl_part makes the same part again from the
// cache in a few ms and the pipeline is linked. The state a part depends on that a shader alone does not give (depth format, samples, the partner
// stage's sets) is taken from the most common pipeline of the list (pipelines.tsv and the seed, or NXRT_VK_GPL_AOT_LIST): a pipeline in another state
// misses and is compiled in play as today. Keys done go to <pipeline cache>.gpldone ("?key" before, "key" after, as the compute prewarm's .csdone).
// Measured first (pw-184304): Ocarina's 3329 listed pipelines as parts 65 s and 198 MB on 8 threads -> all ~51,000 shaders ~20 min, ~3.5-4 GB
void vksh_aot_drop(const char *key); int vkpc_save_now(void);
static struct { int built, ok, n, listed_skip; char (*k)[17]; _Atomic int next, made, fail; vkp_gkey tmpl; FILE *done; uint64_t t0; } g_aot;
static int aot_on(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("NXRT_VK_GPL_AOT"), *po = getenv("NXRT_PIPELINES_ONLY");
        v = e && atoi(e) > 0;
        if (v && !(po && *po == '1')) { VKLOG("pipeline parts ahead of time: only in the pipelines-only run (NXRT_PIPELINES_ONLY=1); off"); v = 0; }
        if (v && !gpl_on()) { VKLOG("pipeline parts ahead of time: needs NXRT_VK_GPL=1 and a device with graphics pipeline libraries; off"); v = 0; } }
    return v;
}
static int aot_template(const char *path, char *tail_out, char *vs_out, char *fs_out, int *n_out) {   // the most common state of the list's plain vs + fs pipelines
    FILE *f = swr_fopen(path, "rb"); if (!f) return 0;
    enum { MAXT = 512 }; static char tails[MAXT][200]; static char vs[MAXT][17], fs[MAXT][17]; static int cnt[MAXT]; int nt = 0, n = 0; char l[2048];
    while (fgets(l, sizeof l, f)) {
        char *c[7]; int nc = 0; char *q = l; size_t len = strlen(l); while (len && (l[len - 1] == '\n' || l[len - 1] == '\r')) l[--len] = 0;
        if (l[0] != 'G' || l[1] != '\t') continue;
        for (char *t = q; nc < 7; ) { c[nc++] = t; t = strchr(t, '\t'); if (!t) break; *t++ = 0; }
        if (nc < 7 || strlen(c[1]) != 16 || strlen(c[2]) != 16 || strcmp(c[3], "-") || strcmp(c[4], "-") || strcmp(c[5], "-") || strlen(c[6]) >= 200) continue;
        n++; int i = 0; for (; i < nt; i++) if (!strcmp(tails[i], c[6])) break;
        if (i == nt) { if (nt == MAXT) continue; snprintf(tails[nt], 200, "%s", c[6]); memcpy(vs[nt], c[1], 17); memcpy(fs[nt], c[2], 17); cnt[nt++] = 0; }
        cnt[i]++;
    }
    fclose(f);
    int best = -1; for (int i = 0; i < nt; i++) if (best < 0 || cnt[i] > cnt[best]) best = i;
    if (best < 0) return 0;
    strcpy(tail_out, tails[best]); memcpy(vs_out, vs[best], 17); memcpy(fs_out, fs[best], 17); *n_out = n;
    return cnt[best];
}
static void aot_build(void) {   // g_pw.clk held
    g_aot.built = 1; uint64_t t0 = now_ns();
    char tail[200] = "", tv[17], tf[17], mp[1200] = ""; int n = 0, c = 0; const char *from = getenv("NXRT_VK_GPL_AOT_LIST");
    if (from && *from) c = aot_template(from, tail, tv, tf, &n);
    else { if (!manifest_path(mp, sizeof mp)) { c = aot_template(mp, tail, tv, tf, &n); from = mp; }
           const char *sd = getenv("NXRT_VK_PIPELINE_SEED"); if (!c && sd && *sd) { c = aot_template(sd, tail, tv, tf, &n); from = sd; } }
    if (!c) { VKLOG("pipeline parts ahead of time: no pipeline list to take the common state from (pipelines.tsv, the seed, NXRT_VK_GPL_AOT_LIST); off"); return; }
    vkp_gkey k; memset(&k, 0, sizeof k); uint8_t *t = (uint8_t *)&k + offsetof(vkp_gkey, cfmt); size_t tmax = sizeof k - offsetof(vkp_gkey, cfmt);
    for (size_t i = 0; tail[2 * i] && tail[2 * i + 1] && i < tmax; i++) { unsigned v; if (sscanf(tail + 2 * i, "%2x", &v) != 1) break; t[i] = (uint8_t)v; }
    int miss = 0; k.sh[0] = pw_shader(tv, &miss); k.sh[1] = pw_shader(tf, &miss);
    if (miss || !k.sh[0] || !k.sh[1]) { VKLOG("pipeline parts ahead of time: the common pipeline's shaders (%s, %s) are not in the cache; off", tv, tf); return; }
    g_aot.tmpl = k;
    // the shaders phase 1 makes with their real state are left out
    vk_hmap listed = {17}; for (int i = 0; i < g_pw.n; i++) if (!g_pw.e[i].cs) for (int s = 0; s < 5; s++) if (strlen(g_pw.e[i].sh[s]) >= 16) { char key[17]; memcpy(key, g_pw.e[i].sh[s], 16); key[16] = 0; vk_hm_put(&listed, key, (void *)1); }
    char (*vs)[17] = NULL, (*ps)[17] = NULL; int nv = nxs_list("vs", &vs), np = nxs_list("ps", &ps);
    char path[MAX_PATH * 3] = ""; const char *pc = vkpc_path(); vk_hmap done = {17}, tried = {17}; int had = 0, stuck = 0;
    uint64_t loaded = 0, x1, x2, x3; vkpc_stats(&x1, &x2, &x3, &loaded);
    if (pc && pc[0]) snprintf(path, sizeof path, "%s.gpldone", pc);
    if (path[0] && loaded) { FILE *f = swr_fopen(path, "rb"); char l[64];
        while (f && fgets(l, sizeof l, f)) { int q = l[0] == '?'; if (strlen(l + q) >= 16) { char kk[17]; memcpy(kk, l + q, 16); kk[16] = 0;
            if (q) vk_hm_put(&tried, kk, (void *)1); else if (!vk_hm_get(&done, kk)) { vk_hm_put(&done, kk, (void *)1); had++; } } } if (f) fclose(f); }
    if (path[0]) g_aot.done = swr_fopen(path, loaded ? "ab" : "wb");
    g_aot.k = malloc((size_t)(nv + np + 1) * 17); g_aot.n = 0;
    for (int pass = 0; pass < 2; pass++) { char (*a)[17] = pass ? vs : ps; int na = pass ? nv : np;   // fragment shaders first: most of the compile time
        for (int i = 0; i < na; i++) {
            if (vk_hm_get(&listed, a[i])) { g_aot.listed_skip++; continue; }
            if (vk_hm_get(&done, a[i])) continue;
            if (vk_hm_get(&tried, a[i])) { stuck++; continue; }
            memcpy(g_aot.k[g_aot.n++], a[i], 17); } }
    free(vs); free(ps); vk_hm_free(&listed); vk_hm_free(&done); vk_hm_free(&tried);
    g_aot.ok = 1; g_aot.t0 = now_ns();
    VKLOG("pipeline parts ahead of time: %d vertex + %d fragment shaders in the cache, %d used by listed pipelines (made with their own state), %d made on this device before, "
          "%d left out (never finished before), %d to make; common state from %s (%d of %d plain pipelines, vs %s fs %s) (%.1f s to list; NXRT_VK_GPL_AOT)",
          nv, np, g_aot.listed_skip, had, stuck, g_aot.n, from, c, n, tv, tf, (now_ns() - t0) / 1e9);
}
static void gpl_aot(void) {
    if (!aot_on()) return;
    swr_lock_take(&g_pw.clk); if (!g_aot.built) aot_build(); swr_lock_drop(&g_pw.clk);
    if (!g_aot.ok) return;
    for (;;) {
        int i = atomic_fetch_add(&g_aot.next, 1);
        if (i >= g_aot.n || atomic_load(&g_pw.stop)) break;
        const char *key = g_aot.k[i];
        swr_lock_take(&g_pw.clk); if (g_aot.done) { fprintf(g_aot.done, "?%s\n", key); fflush(g_aot.done); } swr_lock_drop(&g_pw.clk);
        const vks_shader *s = vksh_prewarm(key); int ok = 0;
        if (s && (s->stage == VKS_VS || s->stage == VKS_FS) && !s->mesh) {
            vkp_gkey k = g_aot.tmpl; if (s->stage == VKS_VS) k.sh[0] = s; else k.sh[1] = s;
            for (int pool = 0; pool < (s->stage == VKS_VS ? 2 : 1); pool++) {   // a vertex shader: also as paired with a fragment shader that indexes the pool
                VkPipelineLayout l = VK_NULL_HANDLE; t_aot_part = s->stage == VKS_VS ? 2 : 3; t_aot_nlay = 0; t_aot_pool = pool;
                int r = make_graphics(&k, &l) != VK_NULL_HANDLE; if (!pool) ok = r;
                t_aot_part = 0; t_aot_pool = 0; for (int j = 0; j < t_aot_nlay; j++) vkDestroyPipelineLayout(g_vk.dev, t_aot_lay[j], NULL); t_aot_nlay = 0;
            }
        }
        if (s) vksh_aot_drop(key);
        int m = ok ? atomic_fetch_add(&g_aot.made, 1) + 1 : 0; if (!ok) atomic_fetch_add(&g_aot.fail, 1);
        if (ok) { swr_lock_take(&g_pw.clk); if (g_aot.done) { fprintf(g_aot.done, "%s\n", key); fflush(g_aot.done); } swr_lock_drop(&g_pw.clk); }
        int d = atomic_load(&g_aot.made) + atomic_load(&g_aot.fail);
        if (d % 1000 == 0 || d == g_aot.n) {
            uint64_t x1, x2, bytes, x3; vkpc_stats(&x1, &x2, &bytes, &x3);
            VKLOG("pipeline parts ahead of time: %d of %d done (%d could not be made), %.0f s, %.1f s of part creation (NXRT_VK_GPL_AOT)", d, g_aot.n, (int)atomic_load(&g_aot.fail),
                  (now_ns() - g_aot.t0) / 1e9, g_aot_ns / 1e9);
            printf("pipelines: parts ahead of time %d of %d, %.0f s\n", d, g_aot.n, (now_ns() - g_aot.t0) / 1e9); fflush(stdout); }
        if (m && m % 10000 == 0) vkpc_save_now();   // a run stopped partway keeps most of what it made (.gpldone says made)
    }
}

// e9 (2026-12-16; Longshot 9b634238, ProjectReLink 4aa719ac: ideas only): a brake on the prewarm when the PC is nearly out of memory. Every 64
// entries it reads MemAvailable; under NXRT_VK_PREWARM_MIN_FREE_MB (default 1536, 0 = off) it stops making pipelines ahead (the rest are made
// where first drawn, as in the lean mode) instead of pushing the PC into swap or the memory watchdog. A PC with memory to spare never reaches it.
// Where /proc/meminfo cannot be read (Windows) there is no brake
static _Atomic int g_pw_mem_stop;
static int pw_low_memory(void) {
    static long min_mb = -1; if (min_mb < 0) { const char *e = getenv("NXRT_VK_PREWARM_MIN_FREE_MB"); min_mb = e && *e ? atol(e) : 1536; if (min_mb < 0) min_mb = 0; }
    if (!min_mb) return 0;
    FILE *f = fopen("/proc/meminfo", "r"); if (!f) return 0;
    char line[128]; long kb = -1;
    while (fgets(line, sizeof line, f)) if (sscanf(line, "MemAvailable: %ld kB", &kb) == 1) break;
    fclose(f);
    return kb >= 0 && kb / 1024 < min_mb;
}

static int pw_big_cs(const vks_shader *cs) { int big = vkc_int("cs_bg_words", 200000); return big && cs->spv_words >= (uint32_t)big; }
static unsigned __stdcall pw_main(void *a) {
    (void)a;
    swr_thread_name("vk pipeline prewarm");
    swr_thread_priority(SWR_PRIO_BELOW);
    t_prewarm = 1;
    for (;;) {
        int i = atomic_fetch_add(&g_pw.next, 1);
        if (i >= g_pw.n || atomic_load(&g_pw.stop) || atomic_load(&g_pw_mem_stop)) break;
        if (i % 64 == 0 && pw_low_memory()) {
            if (!atomic_exchange(&g_pw_mem_stop, 1))
                VKLOG("pipeline prewarm stopped at %d of %d: the PC has less than NXRT_VK_PREWARM_MIN_FREE_MB of memory available; the rest are made where first drawn", i, g_pw.n);
            break;
        }
        pw_ent *e = &g_pw.e[i]; int missing = 0; VkPipelineLayout l;
        if (e->cs) { const vks_shader *cs = pw_shader(e->sh[0], &missing);
            if (!cs) { atomic_fetch_add(&g_pw.skipped, 1); continue; }
            // A big compute pipeline (cs_bg_words and up: the upscaler networks of Sports Resort and Splatoon Raiders, 30 to 75 s each on a cold NVIDIA
            // cache) is left for after the graphics ones: listed first with the other compute pipelines, a handful of them kept both prewarm threads
            // busy for minutes while 3075 graphics pipelines waited (Sports Resort after a driver update, 2026-12-28: 41 of 3129 made in 150 s, the
            // rest compiled where drawn, 35 to 55 FPS). The game does not wait for a big one anyway: its dispatch is stood in for until it is ready
            // (vkp_compute_try). NXRT_VK_PREWARM_BIG_CS_LAST=0: in the list's order, as before
            if (g_pw.late && pw_big_cs(cs)) { atomic_store(&g_pw.late[i], 1); atomic_fetch_add(&g_pw.nlate, 1); continue; }
            vkp_compute(cs, &l); continue; }
        vkp_gkey k; memset(&k, 0, sizeof k);
        for (int s = 0; s < 5 && !missing; s++) k.sh[s] = pw_shader(e->sh[s], &missing);
        if (missing || (!k.sh[0] && !k.sh[4])) { atomic_fetch_add(&g_pw.skipped, 1); continue; }
        memcpy((uint8_t *)&k + offsetof(vkp_gkey, cfmt), e->tail, e->tn);
        vkp_graphics(&k, &l);
    }
    // the big compute pipelines left for now (above): every thread takes them from here once the list is through
    if (g_pw.late && !atomic_load(&g_pw_mem_stop)) {
        static _Atomic int said; if (atomic_load(&g_pw.nlate) && !atomic_exchange(&said, 1))
            VKLOG("pipeline prewarm: the listed graphics pipelines are through; now the big compute pipelines left for last (NXRT_VK_PREWARM_BIG_CS_LAST=0: in the list's order)");
        for (;;) {
            int i = atomic_fetch_add(&g_pw.lnext, 1);
            if (i >= g_pw.n || atomic_load(&g_pw.stop)) break;
            if (!atomic_load(&g_pw.late[i])) continue;
            int missing = 0; VkPipelineLayout l; const vks_shader *cs = pw_shader(g_pw.e[i].sh[0], &missing);
            if (cs) vkp_compute(cs, &l);
        }
    }
    if (!atomic_load(&g_pw_mem_stop)) { cs_prewarm(); gpl_aot(); }
    if (atomic_fetch_sub(&g_pw.threads, 1) == 1 && !atomic_load(&g_pw.stop) && !atomic_load(&g_pw_mem_stop)) {
        vkpc_mark_complete();
        VKLOG("pipeline prewarm done: %llu of %d listed made ahead (%.1f s of creation on %d background threads), %d skipped (their shaders are not in the cache: another game version), "
              "the rest there already; %.1f s after start", (unsigned long long)g_st.prewarmed, g_pw.n, g_st.prewarm_ns / 1e9, g_pw.nth, (int)g_pw.skipped, (now_ns() - g_pw.t0) / 1e9);
    }
    return 0;
}
void vkpl_prewarm_start(void) {
    const char *e = getenv("NXRT_VK_PREWARM");
    if (e && *e && !atoi(e)) { VKLOG("pipeline prewarm off (NXRT_VK_PREWARM=0)"); return; }
    // a28, lean: the prewarm holds every pipeline the game is known to make for the whole run (2 to 4 GB of driver memory: Ocarina 8.5 -> 6.4 GB,
    // Mario Kart World 12 -> 7.9 GB of the PC on NVIDIA). With a complete pipeline cache on disk a pipeline made where it is first drawn costs a
    // cache lookup (0.6 to 69 ms in a whole run), so NXRT_VK_PREWARM_LEAN=1 leaves the prewarm out then, and only then (vk_pcache.c, the mark).
    // Never in the pipelines-only run: that run is what completes the cache.
    const char *ln = getenv("NXRT_VK_PREWARM_LEAN"), *po = getenv("NXRT_PIPELINES_ONLY");
    if (ln && atoi(ln) > 0 && !(po && *po == '1')) {
        if (vkpc_complete()) { VKLOG("pipeline prewarm left out (NXRT_VK_PREWARM_LEAN=1): this device's pipeline cache is complete, pipelines are made from it where they are first drawn"); return; }
        VKLOG("NXRT_VK_PREWARM_LEAN=1, but this device's pipeline cache is empty or was never completed (a new driver, a new game): the prewarm runs this time");
    }
    char p[1200];
    if (!manifest_path(p, sizeof p)) pw_read(p, "pipelines made here before");
    if ((e = getenv("NXRT_VK_PIPELINE_SEED")) && *e) pw_read(e, "the seed list, NXRT_VK_PIPELINE_SEED");
    // Compute entries go first, each list's order kept otherwise: a compute pipeline the replay misses is made on the spot and stalls its frame, a graphics one
    // is made asynchronously (vk_pipe.c ap_*; its draws are skipped meanwhile). Ocarina of Time with no caches, Hyrule Field: compute listed among the graphics
    // entries was not reached in time, 91 made on the spot (14 s, single frames up to 12.6 s); listed first, 0 (playable 19 s after arrival instead of 37 s)
    if (g_pw.n) {
        pw_ent *s = malloc((size_t)g_pw.n * sizeof *s); int o = 0;
        if (s) { for (int pass = 1; pass >= 0; pass--) for (int i = 0; i < g_pw.n; i++) if (g_pw.e[i].cs == pass) s[o++] = g_pw.e[i];
                 memcpy(g_pw.e, s, (size_t)g_pw.n * sizeof *s); free(s); }
    }
    if (!g_pw.n && !cs_prewarm_on() && !aot_on()) return;   // (the ahead-of-time parts pass runs on these threads too)
    swr_lock_init(&g_pw.clk);
    { const char *bl = getenv("NXRT_VK_PREWARM_BIG_CS_LAST"); if (!(bl && *bl == '0') && g_pw.n) g_pw.late = calloc((size_t)g_pw.n, 1); }
    // NXRT_VK_PREWARM_THREADS (default 2 while a game runs, 4 while its pipeline cache is not complete; the pipelines-only run before play, 4): 1 to 8
    g_pw.nth = 2;
#ifndef _WIN32
    // A pipeline cache that is empty or was never completed (a new driver, a new game): 4 threads on a PC with 8 or more logical CPUs, so the
    // listed pipelines are there sooner. Sports Resort from an empty NVIDIA cache, 2026-12-28: 2 threads had its 3075 graphics pipelines after
    // 65 s (53.9 FPS over the check's 150 s), 4 after 37 s (60.0 FPS, every frame of the baseline). With a completed cache 2, as before
    if (!vkpc_complete() && sysconf(_SC_NPROCESSORS_ONLN) >= 8) g_pw.nth = 4;
#endif
    if ((e = getenv("NXRT_VK_PREWARM_THREADS")) && atoi(e) > 0) g_pw.nth = atoi(e) > 8 ? 8 : atoi(e);
    VKLOG("pipeline prewarm: %d threads (%s; NXRT_VK_PREWARM_THREADS)", g_pw.nth, vkpc_complete() ? "this device's pipeline cache is complete" : "this device's pipeline cache is empty or was never completed");
    g_pw.t0 = now_ns(); atomic_store(&g_pw.threads, g_pw.nth);
    for (int i = 0; i < g_pw.nth; i++) g_pw.th[i] = swr_thread_start(pw_main, NULL, 0);
}
int vkp_prewarm_running(void) { return atomic_load(&g_pw.threads) > 0; }   // vk_pcache.c: the prewarm's threads are still making pipelines
// The pipelines-only run (gfx_vk.c vk_pipelines_only): how far the prewarm is, and whether its threads are done
int vkpl_prewarm_progress(int *g_done, int *g_total, int *c_done, int *c_total, int *c_listed) {
    int n = g_pw.n, nx = atomic_load(&g_pw.next);
    *g_total = n; *g_done = nx < n ? nx : n;
    *c_listed = g_pw.cbuilt; *c_total = g_pw.nck; *c_done = atomic_load(&g_pw.cmade) + atomic_load(&g_pw.cfail);
    return g_pw.nth && atomic_load(&g_pw.threads) == 0;
}
static void prewarm_stop(void) {
    atomic_store(&g_pw.stop, 1);
    for (int i = 0; i < 8; i++) if (g_pw.th[i]) { swr_thread_join(g_pw.th[i], SWR_FOREVER); swr_thread_close(g_pw.th[i]); g_pw.th[i] = NULL; }
    if (g_pw.cdone) fclose(g_pw.cdone);
    free(g_pw.e); free(g_pw.ck); free(g_pw.late); memset(&g_pw, 0, sizeof g_pw);
}

int vkpl_init(void) {
    VkPhysicalDeviceExtendedDynamicState3FeaturesEXT e3 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT};
    VkPhysicalDeviceExtendedDynamicState2FeaturesEXT e2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT, &e3};
    VkPhysicalDeviceVertexInputDynamicStateFeaturesEXT vid = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_INPUT_DYNAMIC_STATE_FEATURES_EXT, &e2};
    VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &vid};
    vkGetPhysicalDeviceFeatures2(g_vk.pd, &f2);
    VkPhysicalDeviceExtendedDynamicState3PropertiesEXT p3 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_PROPERTIES_EXT};
    VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &p3};
    vkGetPhysicalDeviceProperties2(g_vk.pd, &p2);
    memset(&g_vkp_dyn, 0, sizeof g_vkp_dyn);
    // what vk_dev.c enabled (every feature of these extensions the device reports) and whose entry points loaded
    g_vkp_dyn.vertex_input = g_vk.has.vertex_input_dynamic && vid.vertexInputDynamicState && vkCmdSetVertexInputEXT;
    if (g_vk.has.eds3) {
        g_vkp_dyn.blend_enable = e3.extendedDynamicState3ColorBlendEnable && vkCmdSetColorBlendEnableEXT;
        g_vkp_dyn.blend_eq = e3.extendedDynamicState3ColorBlendEquation && vkCmdSetColorBlendEquationEXT;
        g_vkp_dyn.write_mask = e3.extendedDynamicState3ColorWriteMask && vkCmdSetColorWriteMaskEXT;
        g_vkp_dyn.logic_op_enable = e3.extendedDynamicState3LogicOpEnable && vkCmdSetLogicOpEnableEXT && g_vk.f10.logicOp;
        g_vkp_dyn.a2c = e3.extendedDynamicState3AlphaToCoverageEnable && vkCmdSetAlphaToCoverageEnableEXT;
        g_vkp_dyn.polygon_mode = e3.extendedDynamicState3PolygonMode && vkCmdSetPolygonModeEXT;
        g_vkp_dyn.depth_clamp = e3.extendedDynamicState3DepthClampEnable && vkCmdSetDepthClampEnableEXT && g_vk.f10.depthClamp;
        g_vkp_dyn.topo_unrestricted = p3.dynamicPrimitiveTopologyUnrestricted;
    }
    g_vkp_dyn.logic_op = g_vk.has.eds2_logic_op && vkCmdSetLogicOpEXT;
    g_vkp_dyn.patch_points = g_vk.has.eds2_patch_points && vkCmdSetPatchControlPointsEXT;
    VKLOG("replay pipelines: dynamic vertex input %d, blend enable / equation / write mask %d/%d/%d, logic op %d/%d, alpha to coverage %d, polygon mode %d, depth clamp %d, unrestricted topology %d",
          g_vkp_dyn.vertex_input, g_vkp_dyn.blend_enable, g_vkp_dyn.blend_eq, g_vkp_dyn.write_mask, g_vkp_dyn.logic_op_enable, g_vkp_dyn.logic_op, g_vkp_dyn.a2c,
          g_vkp_dyn.polygon_mode, g_vkp_dyn.depth_clamp, g_vkp_dyn.topo_unrestricted);
    return 0;
}
void vkpl_shutdown(void) {
    prewarm_stop();
    ap_stop();
    t_last.ok = 0;
    for (uint32_t i = 0; i < g_gfx.cap; i++) if (g_gfx.vals[i] && g_gfx.vals[i] != PIPE_FAILED && g_gfx.vals[i] != PIPE_PENDING) vkDestroyPipeline(g_vk.dev, (VkPipeline)g_gfx.vals[i], NULL);
    for (int i = 0; i < g_nret; i++) vkDestroyPipeline(g_vk.dev, g_ret[i].p, NULL); free(g_ret); g_ret = NULL; g_nret = g_cret = 0; vk_hm_free(&g_standin);
    for (uint32_t i = 0; i < g_cs.cap; i++) if (g_cs.vals[i] && g_cs.vals[i] != PIPE_FAILED && g_cs.vals[i] != PIPE_PENDING) vkDestroyPipeline(g_vk.dev, (VkPipeline)g_cs.vals[i], NULL);
    for (uint32_t i = 0; i < g_layouts.cap; i++) if (g_layouts.vals[i]) vkDestroyPipelineLayout(g_vk.dev, (VkPipelineLayout)g_layouts.vals[i], NULL);
    for (uint32_t i = 0; i < g_cs_layouts.cap; i++) if (g_cs_layouts.vals[i]) vkDestroyPipelineLayout(g_vk.dev, (VkPipelineLayout)g_cs_layouts.vals[i], NULL);
    vk_hm_free(&g_gfx); vk_hm_free(&g_cs); vk_hm_free(&g_layouts); vk_hm_free(&g_cs_layouts);
    memset(&g_st, 0, sizeof g_st);
    manifest_close();
}
