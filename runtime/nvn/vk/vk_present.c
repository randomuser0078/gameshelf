// The swapchain and the present thread (vk_present.h; docs/m5-vulkan.md §2.3). Behaviour follows nxnative's present queue (nvn_mtl.m present_enqueue,
// mtl_present_wait: a ticket per present, the game's acquire waits for its texture's last ticket); the Vulkan side is written from the specification.
#include "vk_present.h"
#include "vk_flight.h"
#include "vk_submit.h"
#include "vk_window.h"
#include "vk_perf.h"
#include "present_vert.h"
#include "present_frag.h"
#include "overlay_frag.h"
#include "glass_frag.h"
#include "../../overlay.h"   // the in-game overlay (runtime/overlay.c): weak here, the NVN layer also builds without the runtime
#include <math.h>
#ifdef _WIN32
#include <process.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { PQ = 4, NFR = 3, MAXIMG = 8, TRING = 256, STAT_N = 300 };
typedef struct { uint64_t serial, wait_value; double period; int crop[4], has_crop, flip; uint64_t t_enq, frame; } pq_item;
typedef struct { VkCommandPool pool; VkCommandBuffer cb; VkSemaphore acq; VkFence fence; VkDescriptorSet ds; int used; } frame_t;

static struct {
    VkSurfaceKHR surf; VkSwapchainKHR sc; VkFormat fmt; VkExtent2D ext; VkPresentModeKHR mode; int want_mode, pick_mode;
    uint32_t nimg; VkImage img[MAXIMG]; VkImageView view[MAXIMG]; VkSemaphore rdone[MAXIMG]; uint32_t resize_seen; int stale;
    frame_t fr[NFR]; int fi;
    VkPipeline pipe; VkFormat pipe_fmt; VkPipelineLayout pl; VkDescriptorSetLayout dsl; VkDescriptorPool dp; VkSampler samp;
    VkImage dummy; VkImageView dummy_view; vk_alloc dummy_mem;
    pq_item q[PQ]; uint64_t in, read, done; swr_lock lk; swr_cond cv;
    swr_thread *thread; _Atomic int stop; vkp_resolve_fn resolve;
    _Atomic uint64_t count, dropped, stall_ns;
    struct { uint64_t n; double t; } tring[TRING];
    double st_iv[STAT_N]; int st_n; uint64_t st_t0, last_t, acq_ns, src_frames, pattern_frames;
    vkperf_row perf;
    char pacing[160];
    // capture
    _Atomic int cap_want; int cap_ok, cap_w, cap_h; VkBuffer cap_buf; vk_alloc cap_mem; swr_event *cap_ev; uint32_t *cap_px;
    int sharp; float sharpness;   // NXRT_VK_UPSCALE=sharp (the default) / standard, NXRT_VK_SHARPNESS 0..1: present.frag's sharp upscale when the window is larger
    // the in-game overlay: made the first time it shows something. One image the window's size, a staging buffer and a descriptor set per frame slot
    struct { VkPipeline pipe; VkFormat pipe_fmt; VkImage img; vk_alloc mem; VkImageView view; uint32_t w, h; VkDescriptorPool dp;
             VkDescriptorSet ds[NFR]; VkImageView ds_view[NFR]; VkBuffer stg[NFR]; vk_alloc stg_mem[NFR]; size_t stg_size[NFR]; int failed;
             VkPipeline glass; VkFormat glass_fmt; int glass_failed; } ov;
    pq_item last; int have_last;   // the last frame shown: shown again while the game is paused under the menu
} g_p;
// the pause menu's Vsync waiting for the present thread (vkp_set_mode, below); -1 none. __atomic: the layer's builtins
static int g_mode_req = -1;
static int g_modes_seen;   // the VKP_* modes the surface offers, as bits (1 << VKP_*); 0 until the first swapchain
int vkp_modes(void) { return __atomic_load_n(&g_modes_seen, __ATOMIC_ACQUIRE); }
extern int swr_ovl_compose(int w, int h, int game_frame, swr_ovl_frame *f) __attribute__((weak));
extern int swr_ovl_needs_present(void) __attribute__((weak));
extern int swr_ovl_wait_ms(void) __attribute__((weak));
extern void swr_ovl_no_glass(void) __attribute__((weak));

static uint64_t t0_ns;

static VkShaderModule shader(const uint32_t *code, size_t bytes) {
    VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, bytes, code};
    VkShaderModule m = VK_NULL_HANDLE; vk_module(&ci, &m, "internal-present", "runtime"); return m;
}

static int make_pipeline(VkFormat fmt) {
    if (g_p.pipe && g_p.pipe_fmt == fmt) return 0;
    if (g_p.pipe) { vkDestroyPipeline(g_vk.dev, g_p.pipe, NULL); g_p.pipe = VK_NULL_HANDLE; }
    VkShaderModule vs = shader(present_vert_spv, sizeof present_vert_spv), fs = shader(present_frag_spv, sizeof present_frag_spv);
    VkPipelineShaderStageCreateInfo st[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", NULL},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", NULL}};
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE};
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1, NULL};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, VK_FALSE, VK_FALSE, VK_POLYGON_MODE_FILL,
                                                 VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE, VK_FALSE, 0, 0, 0, 1.0f};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendAttachmentState ba = {VK_FALSE, 0, 0, 0, 0, 0, 0, 0xf};
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, VK_FALSE, 0, 1, &ba};
    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 2, dyn};
    VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, NULL, 0, 1, &fmt, VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED};
    VkGraphicsPipelineCreateInfo pci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri, 0, 2, st, &vi, &ia, NULL, &vp, &rs, &ms, NULL, &cb, &ds, g_p.pl,
                                        VK_NULL_HANDLE, 0, VK_NULL_HANDLE, -1};
    VkResult r = vkCreateGraphicsPipelines(g_vk.dev, g_vk.pcache, 1, &pci, NULL, &g_p.pipe);
    void vkpc_note_created(int n); vkpc_note_created(1);
    vkDestroyShaderModule(g_vk.dev, vs, NULL); vkDestroyShaderModule(g_vk.dev, fs, NULL);
    if (r != VK_SUCCESS) { VKRED("cannot create the present pipeline (%d)", r); return -1; }
    g_p.pipe_fmt = fmt;
    return 0;
}

// The overlay's pipeline (and the Glass look's pane): the present's vertex shader, a fragment shader of its own, premultiplied blending
static VkResult make_blend_pipeline(VkFormat fmt, const uint32_t *code, size_t bytes, VkPipeline *out) {
    VkShaderModule vs = shader(present_vert_spv, sizeof present_vert_spv), fs = shader(code, bytes);
    VkPipelineShaderStageCreateInfo st[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", NULL},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", NULL}};
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE};
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1, NULL};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, VK_FALSE, VK_FALSE, VK_POLYGON_MODE_FILL,
                                                 VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE, VK_FALSE, 0, 0, 0, 1.0f};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendAttachmentState ba = {VK_TRUE, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_OP_ADD,
                                              VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_OP_ADD, 0x7};   // colour only: the window stays opaque
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, VK_FALSE, 0, 1, &ba};
    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 2, dyn};
    VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, NULL, 0, 1, &fmt, VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED};
    VkGraphicsPipelineCreateInfo pci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri, 0, 2, st, &vi, &ia, NULL, &vp, &rs, &ms, NULL, &cb, &ds, g_p.pl,
                                        VK_NULL_HANDLE, 0, VK_NULL_HANDLE, -1};
    VkResult r = vkCreateGraphicsPipelines(g_vk.dev, g_vk.pcache, 1, &pci, NULL, out);
    vkDestroyShaderModule(g_vk.dev, vs, NULL); vkDestroyShaderModule(g_vk.dev, fs, NULL);
    return r;
}
static int make_ov_pipeline(VkFormat fmt) {
    if (g_p.ov.pipe && g_p.ov.pipe_fmt == fmt) return 0;
    if (g_p.ov.pipe) { vkDestroyPipeline(g_vk.dev, g_p.ov.pipe, NULL); g_p.ov.pipe = VK_NULL_HANDLE; }
    VkResult r = make_blend_pipeline(fmt, overlay_frag_spv, sizeof overlay_frag_spv, &g_p.ov.pipe);
    if (r != VK_SUCCESS) { VKRED("cannot create the overlay pipeline (%d): no overlay", r); g_p.ov.failed = 1; return -1; }
    g_p.ov.pipe_fmt = fmt;
    return 0;
}
// The Glass look's frosted pane (2026-12-31): made when its pause menu is first shown, by nothing else. Without it the menu draws a darker pane
static int make_glass_pipeline(VkFormat fmt) {
    if (g_p.ov.glass_failed) return -1;
    if (g_p.ov.glass && g_p.ov.glass_fmt == fmt) return 0;
    if (g_p.ov.glass) { vkDestroyPipeline(g_vk.dev, g_p.ov.glass, NULL); g_p.ov.glass = VK_NULL_HANDLE; }
    VkResult r = make_blend_pipeline(fmt, glass_frag_spv, sizeof glass_frag_spv, &g_p.ov.glass);
    if (r != VK_SUCCESS) { VKRED("cannot create the glass pipeline (%d): the pause menu goes without its blur", r); g_p.ov.glass = VK_NULL_HANDLE; g_p.ov.glass_failed = 1; if (swr_ovl_no_glass) swr_ovl_no_glass(); return -1; }
    g_p.ov.glass_fmt = fmt;
    return 0;
}
// A resize waits for nothing (2026-12-06, Super+F during play, NVIDIA; the installed runtime too). It used to drain the whole queue while holding
// the queue lock: a game submission already on the GPU that waits for an event signalled by a later submission (NVN events replayed as GPU
// waits on signals ahead) then waited forever, as the later one could not be submitted, and the driver reset the device after ~5 s. Waiting
// for our own newest frames instead hung the game: their GPU work waits on the game, which waits for its next present. So what the old size
// used (swapchain, views, semaphores, the overlay image) is set aside and destroyed 8 presents later: every frame slot has been waited for
// (present_one waits a slot's fence before reusing it) by then, and the presentation engine is long done with it
static void ov_retire_image(void);
static void ov_free_image(void) {
    if (g_p.ov.view) vkDestroyImageView(g_vk.dev, g_p.ov.view, NULL);
    if (g_p.ov.img) { vkDestroyImage(g_vk.dev, g_p.ov.img, NULL); vk_free_mem(&g_p.ov.mem); }
    g_p.ov.view = VK_NULL_HANDLE; g_p.ov.img = VK_NULL_HANDLE; g_p.ov.w = g_p.ov.h = 0;
}
// The overlay image at the window's size (again after a resize: every frame in flight finishes first). 1 = made now (its first upload must cover it all)
static int ov_image(uint32_t w, uint32_t h) {
    if (g_p.ov.img && g_p.ov.w == w && g_p.ov.h == h) return 0;
    if (g_p.ov.img) ov_retire_image();
    if (!g_p.ov.dp) {
        VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, NFR};
        VkDescriptorPoolCreateInfo dp = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, NFR, 1, &ps};
        if (vkCreateDescriptorPool(g_vk.dev, &dp, NULL, &g_p.ov.dp) != VK_SUCCESS) return -1;
        for (int i = 0; i < NFR; i++) { VkDescriptorSetAllocateInfo da = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, g_p.ov.dp, 1, &g_p.dsl}; vkAllocateDescriptorSets(g_vk.dev, &da, &g_p.ov.ds[i]); }
    }
    VkImageCreateInfo ic = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, {w, h, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT,
                            VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED};
    if (vkCreateImage(g_vk.dev, &ic, NULL, &g_p.ov.img) != VK_SUCCESS) { g_p.ov.img = VK_NULL_HANDLE; return -1; }
    VkMemoryRequirements mr; vkGetImageMemoryRequirements(g_vk.dev, g_p.ov.img, &mr);
    if (vk_alloc_mem(&mr, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, &g_p.ov.mem)) { vkDestroyImage(g_vk.dev, g_p.ov.img, NULL); g_p.ov.img = VK_NULL_HANDLE; return -1; }
    vkBindImageMemory(g_vk.dev, g_p.ov.img, g_p.ov.mem.mem, g_p.ov.mem.off);
    VkImageViewCreateInfo vci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, g_p.ov.img, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, {0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCreateImageView(g_vk.dev, &vci, NULL, &g_p.ov.view);
    g_p.ov.w = w; g_p.ov.h = h;
    VKLOG("overlay: %ux%u canvas on the GPU", w, h);
    return 1;
}
// The overlay's part of a present, before the rendering starts: the changed rectangle to the image. -> 1 when it has something to draw
static int ov_prepare(frame_t *f, int fslot, VkCommandBuffer cb, int game_frame, float *dim, float *alpha, float *shift, float glass[6]) {
    if (!swr_ovl_compose || g_p.ov.failed) return 0;
    swr_ovl_frame of;
    if (!swr_ovl_compose((int)g_p.ext.width, (int)g_p.ext.height, game_frame, &of)) return 0;
    if (of.w != (int)g_p.ext.width || of.h != (int)g_p.ext.height || !of.px) return 0;
    int made = ov_image((uint32_t)of.w, (uint32_t)of.h);
    if (made < 0 || make_ov_pipeline(g_p.pipe_fmt)) { g_p.ov.failed = 1; VKRED("overlay: no GPU image for it: no overlay"); return 0; }
    if (made) { of.x0 = 0; of.y0 = 0; of.x1 = of.w; of.y1 = of.h; }
    if (of.x1 > of.x0 && of.y1 > of.y0) {
        uint32_t rw = (uint32_t)(of.x1 - of.x0), rh = (uint32_t)(of.y1 - of.y0); size_t need = (size_t)rw * rh * 4;
        if (g_p.ov.stg_size[fslot] < need) {
            if (g_p.ov.stg[fslot]) { vkDestroyBuffer(g_vk.dev, g_p.ov.stg[fslot], NULL); vk_free_mem(&g_p.ov.stg_mem[fslot]); g_p.ov.stg[fslot] = VK_NULL_HANDLE; g_p.ov.stg_size[fslot] = 0; }
            size_t sz = (size_t)of.w * of.h * 4;   // the whole window: one buffer per slot for good
            VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, sz, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
            if (vkCreateBuffer(g_vk.dev, &bci, NULL, &g_p.ov.stg[fslot]) != VK_SUCCESS) { g_p.ov.stg[fslot] = VK_NULL_HANDLE; g_p.ov.failed = 1; return 0; }
            VkMemoryRequirements mr; vkGetBufferMemoryRequirements(g_vk.dev, g_p.ov.stg[fslot], &mr);
            if (vk_alloc_mem(&mr, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0, &g_p.ov.stg_mem[fslot]) || !g_p.ov.stg_mem[fslot].map) {
                vkDestroyBuffer(g_vk.dev, g_p.ov.stg[fslot], NULL); g_p.ov.stg[fslot] = VK_NULL_HANDLE; g_p.ov.failed = 1; VKRED("overlay: no staging memory: no overlay"); return 0; }
            vkBindBufferMemory(g_vk.dev, g_p.ov.stg[fslot], g_p.ov.stg_mem[fslot].mem, g_p.ov.stg_mem[fslot].off);
            g_p.ov.stg_size[fslot] = sz;
        }
        uint8_t *dst = (uint8_t *)g_p.ov.stg_mem[fslot].map;
        for (uint32_t y = 0; y < rh; y++) memcpy(dst + (size_t)y * rw * 4, of.px + (size_t)(of.y0 + y) * of.stride + of.x0, (size_t)rw * 4);
        vk_image_barrier(cb, g_p.ov.img, VK_IMAGE_ASPECT_COLOR_BIT, made ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                         VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
        VkBufferImageCopy c = {0, rw, rh, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {of.x0, of.y0, 0}, {rw, rh, 1}};
        vkCmdCopyBufferToImage(cb, g_p.ov.stg[fslot], g_p.ov.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
        vk_image_barrier(cb, g_p.ov.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                         VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    }
    if (!of.draw) return 0;
    if (g_p.ov.ds_view[fslot] != g_p.ov.view) {   // this slot's frame has finished (its fence): its set can change
        VkDescriptorImageInfo dii = {g_p.samp, g_p.ov.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, g_p.ov.ds[fslot], 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &dii, NULL, NULL};
        vkUpdateDescriptorSets(g_vk.dev, 1, &w, 0, NULL); g_p.ov.ds_view[fslot] = g_p.ov.view;
    }
    (void)f; *dim = of.dim; *alpha = of.alpha; *shift = of.shift; memcpy(glass, of.glass, sizeof of.glass);
    return 1;
}

static void destroy_swapchain_views(void) {
    for (uint32_t i = 0; i < g_p.nimg; i++) {
        if (g_p.view[i]) vkDestroyImageView(g_vk.dev, g_p.view[i], NULL);
        if (g_p.rdone[i]) vkDestroySemaphore(g_vk.dev, g_p.rdone[i], NULL);
        g_p.view[i] = VK_NULL_HANDLE; g_p.rdone[i] = VK_NULL_HANDLE;
    }
    g_p.nimg = 0;
}
// A replaced swapchain, its views and its "rendering done" semaphores: the last presentations may still wait on those semaphores (no fence
// covers the presentation engine), so they are destroyed only after 8 more presents, at a later resize or at shutdown
enum { RETIRED = 8 };
static struct { VkSwapchainKHR sc; uint32_t n; VkImageView view[MAXIMG]; VkSemaphore rdone[MAXIMG]; VkImage ov_img; VkImageView ov_view; vk_alloc ov_mem; uint64_t at; int busy; } g_retired[RETIRED];
static uint64_t g_presents;   // present_one's submitted presents (the retired things' clock)
static void retired_free(int i) {
    for (uint32_t k = 0; k < g_retired[i].n; k++) { if (g_retired[i].view[k]) vkDestroyImageView(g_vk.dev, g_retired[i].view[k], NULL); if (g_retired[i].rdone[k]) vkDestroySemaphore(g_vk.dev, g_retired[i].rdone[k], NULL); }
    if (g_retired[i].sc) vkDestroySwapchainKHR(g_vk.dev, g_retired[i].sc, NULL);
    if (g_retired[i].ov_view) vkDestroyImageView(g_vk.dev, g_retired[i].ov_view, NULL);
    if (g_retired[i].ov_img) { vkDestroyImage(g_vk.dev, g_retired[i].ov_img, NULL); vk_free_mem(&g_retired[i].ov_mem); }
    memset(&g_retired[i], 0, sizeof g_retired[i]);
}
static void retired_collect(void) {   // what has been set aside 8 presents ago or more
    for (int i = 0; i < RETIRED; i++) if (g_retired[i].busy && g_retired[i].at + 8 <= g_presents) retired_free(i);
}
static int retired_slot(void) {
    retired_collect();
    int oldest = -1;
    for (int i = 0; i < RETIRED; i++) { if (!g_retired[i].busy) { g_retired[i].busy = 1; g_retired[i].at = g_presents; return i; } if (oldest < 0 || g_retired[i].at < g_retired[oldest].at) oldest = i; }
    // eight things set aside within 8 presents (resizes in a burst): the presents may have stopped meanwhile (a minimized window), so the
    // oldest is kept and the newest waits in its place only if its presents went on
    VKLOG("present: 8 swapchains set aside within 8 presents: the oldest (present %llu) destroyed now", (unsigned long long)g_retired[oldest].at);
    retired_free(oldest); g_retired[oldest].busy = 1; g_retired[oldest].at = g_presents; return oldest;
}
static void retire_swapchain(void) {   // the current swapchain set aside (the new one was made with it as oldSwapchain)
    int slot = retired_slot();
    g_retired[slot].sc = g_p.sc; g_retired[slot].n = g_p.nimg;
    for (uint32_t k = 0; k < g_p.nimg; k++) { g_retired[slot].view[k] = g_p.view[k]; g_retired[slot].rdone[k] = g_p.rdone[k]; g_p.view[k] = VK_NULL_HANDLE; g_p.rdone[k] = VK_NULL_HANDLE; }
    g_p.nimg = 0; g_p.sc = VK_NULL_HANDLE;
}
static void ov_retire_image(void) {   // the overlay image at the old size set aside (frames in flight may still sample it)
    int slot = retired_slot();
    g_retired[slot].ov_img = g_p.ov.img; g_retired[slot].ov_view = g_p.ov.view; g_retired[slot].ov_mem = g_p.ov.mem;
    g_p.ov.view = VK_NULL_HANDLE; g_p.ov.img = VK_NULL_HANDLE; memset(&g_p.ov.mem, 0, sizeof g_p.ov.mem); g_p.ov.w = g_p.ov.h = 0;
}

static const char *g_stale_why = "start";   // what asked for the swapchain (the log line)
// (Re)creates the swapchain at the window's current drawable size; 0 = usable, 1 = not now (minimized, zero size), -1 = failed
static int make_swapchain(void) {
    VkSurfaceCapabilitiesKHR caps;
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_vk.pd, g_p.surf, &caps) != VK_SUCCESS) return -1;
    int ww, wh; vkw_pixel_size(&ww, &wh);
    VkExtent2D ext = caps.currentExtent;
    if (ext.width == 0xFFFFFFFFu) { ext.width = (uint32_t)ww; ext.height = (uint32_t)wh; }
    if (!ext.width || !ext.height) return 1;
    if (ext.width < caps.minImageExtent.width) ext.width = caps.minImageExtent.width;
    if (ext.height < caps.minImageExtent.height) ext.height = caps.minImageExtent.height;
    if (ext.width > caps.maxImageExtent.width) ext.width = caps.maxImageExtent.width;
    if (ext.height > caps.maxImageExtent.height) ext.height = caps.maxImageExtent.height;
    if (!g_p.fmt) {
        uint32_t n = 0; vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.pd, g_p.surf, &n, NULL);
        VkSurfaceFormatKHR *f = calloc(n + 1, sizeof *f); vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.pd, g_p.surf, &n, f);
        const VkFormat pref[] = {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_A2B10G10R10_UNORM_PACK32};
        for (unsigned k = 0; k < 3 && !g_p.fmt; k++) for (uint32_t i = 0; i < n; i++) if (f[i].format == pref[k] && f[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) { g_p.fmt = pref[k]; break; }
        if (!g_p.fmt && n) g_p.fmt = f[0].format;
        free(f);
        g_p.pick_mode = 1;
    }
    if (g_p.pick_mode) {   // the first swapchain, and again when the pause menu's Vsync changed (vkp_set_mode)
        g_p.pick_mode = 0;
        uint32_t nm = 0; vkGetPhysicalDeviceSurfacePresentModesKHR(g_vk.pd, g_p.surf, &nm, NULL);
        VkPresentModeKHR *m = calloc(nm + 1, sizeof *m); vkGetPhysicalDeviceSurfacePresentModesKHR(g_vk.pd, g_p.surf, &nm, m);
        VkPresentModeKHR want = g_p.want_mode == VKP_MAILBOX ? VK_PRESENT_MODE_MAILBOX_KHR : g_p.want_mode == VKP_IMMEDIATE ? VK_PRESENT_MODE_IMMEDIATE_KHR : VK_PRESENT_MODE_FIFO_KHR;
        g_p.mode = VK_PRESENT_MODE_FIFO_KHR;
        int seen = 0;
        for (uint32_t i = 0; i < nm; i++) {
            if (m[i] == want) g_p.mode = want;
            seen |= m[i] == VK_PRESENT_MODE_MAILBOX_KHR ? 1 << VKP_MAILBOX : m[i] == VK_PRESENT_MODE_IMMEDIATE_KHR ? 1 << VKP_IMMEDIATE : m[i] == VK_PRESENT_MODE_FIFO_KHR ? 1 << VKP_FIFO : 0;
        }
        __atomic_store_n(&g_modes_seen, seen, __ATOMIC_RELEASE);
        if (g_p.mode != want) VKLOG("present mode %d not offered by the surface: FIFO", want);
        free(m);
    }
    uint32_t nimg = caps.minImageCount < 3 ? 3 : caps.minImageCount;
    if (caps.maxImageCount && nimg > caps.maxImageCount) nimg = caps.maxImageCount;
    VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | (caps.supportedUsageFlags & (VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT));
    VkSwapchainCreateInfoKHR ci = {VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, NULL, 0, g_p.surf, nimg, g_p.fmt, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, ext, 1, usage,
                                   VK_SHARING_MODE_EXCLUSIVE, 0, NULL, caps.currentTransform,
                                   (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR : (VkCompositeAlphaFlagBitsKHR)caps.supportedCompositeAlpha,
                                   g_p.mode, VK_TRUE, g_p.sc};
    VkSwapchainKHR sc = VK_NULL_HANDLE;
    // a resize waits for nothing: the old swapchain, views and semaphores are set aside (retire_swapchain, above). The old way (the whole queue
    // drained under the queue lock, destroyed at once) lost the device if a game wait was pending; its switch is gone (c2)
    VkResult r = vkCreateSwapchainKHR(g_vk.dev, &ci, NULL, &sc);
    retire_swapchain();
    if (r != VK_SUCCESS) { VKRED("vkCreateSwapchainKHR %ux%u failed (%d)", ext.width, ext.height, r); return -1; }
    g_p.sc = sc; g_p.ext = ext;
    vkGetSwapchainImagesKHR(g_vk.dev, sc, &g_p.nimg, NULL);
    if (g_p.nimg > MAXIMG) g_p.nimg = MAXIMG;
    vkGetSwapchainImagesKHR(g_vk.dev, sc, &g_p.nimg, g_p.img);
    for (uint32_t i = 0; i < g_p.nimg; i++) {
        VkImageViewCreateInfo vci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, g_p.img[i], VK_IMAGE_VIEW_TYPE_2D, g_p.fmt, {0},
                                     {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        vkCreateImageView(g_vk.dev, &vci, NULL, &g_p.view[i]);
        VkSemaphoreCreateInfo sci = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        vkCreateSemaphore(g_vk.dev, &sci, NULL, &g_p.rdone[i]);
    }
    g_p.cap_ok = (usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
    g_p.stale = 0;
    VKLOG("swapchain %ux%u, %u images, format %d, %s (%s, present %llu)", ext.width, ext.height, g_p.nimg, g_p.fmt,
          g_p.mode == VK_PRESENT_MODE_MAILBOX_KHR ? "mailbox" : g_p.mode == VK_PRESENT_MODE_IMMEDIATE_KHR ? "immediate" : "FIFO (vsync)", g_stale_why, (unsigned long long)g_presents);
    return make_pipeline(g_p.fmt) ? -1 : 0;
}

static int dcmp(const void *a, const void *b);
// NXRT_VK_SHOWN=1 (test): when each frame really reached the screen (VK_KHR_present_id + VK_KHR_present_wait). The pacing line above is the time of our present
// calls; with FIFO a call can drift inside a refresh without anything on screen changing. A thread waits for each present's id and logs, every 600 frames, the
// intervals between frames shown: a frame repeated on screen (a missed refresh) is an interval near 33 ms
static _Atomic uint64_t g_sh_next, g_sh_sent; static VkSwapchainKHR _Atomic g_sh_sc;
static PFN_vkWaitForPresentKHR p_wait_present;
static int shown_on(void) { static int v = -1; if (v < 0) { v = vkc_int("shown", 0) && g_vk.has.present_id && g_vk.has.present_wait; if (v) { p_wait_present = (PFN_vkWaitForPresentKHR)vkGetDeviceProcAddr(g_vk.dev, "vkWaitForPresentKHR"); v = p_wait_present != NULL; } } return v; }
static unsigned __stdcall shown_main(void *arg) {
    (void)arg; double iv[600]; int n = 0; uint64_t last = 0, id = 1;
    for (;;) {
        while (atomic_load(&g_sh_sent) < id) swr_sleep_ms(1);
        VkSwapchainKHR sc = atomic_load(&g_sh_sc);
        VkResult r = p_wait_present(g_vk.dev, sc, id, 200000000ull);
        uint64_t t = now_ns();
        if (r == VK_TIMEOUT) continue;
        if (r != VK_SUCCESS) { last = 0; id = atomic_load(&g_sh_sent) + 1; continue; }   // swapchain made again: start over from the next present
        if (last) iv[n++] = (t - last) / 1e6;
        last = t; id++;
        if (n == 600) {
            unsigned rep = 0, late = 0; for (int i = 0; i < n; i++) { rep += iv[i] > 25.0; late += iv[i] > 18.0; }
            double sum = 0; for (int i = 0; i < n; i++) sum += iv[i];
            qsort(iv, n, sizeof *iv, dcmp);
            VKLOG("shown on screen: %.2f FPS; interval p50 %.2f / p95 %.2f / p99 %.2f / max %.2f ms; > 18 ms %u, repeated refreshes (> 25 ms) %u of %d", n * 1000.0 / sum, iv[n / 2], iv[n * 95 / 100], iv[n * 99 / 100], iv[n - 1], late, rep, n);
            n = 0;
        }
    }
    return 0;
}
static int dcmp(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }
static void stats(uint64_t now) {
    if (g_p.last_t) { if (!g_p.st_n) g_p.st_t0 = g_p.last_t; g_p.st_iv[g_p.st_n++] = (now - g_p.last_t) / 1e6; }
    g_p.last_t = now;
    // a full window of STAT_N intervals, or, for a game slower than that, what 5 s held: a slow game (Ocarina of Time at 2 FPS) never filled a window and logged no rate
    if (g_p.st_n < STAT_N && (!g_p.st_n || now - g_p.st_t0 < 5000000000ull)) return;
    const int n = g_p.st_n;
    double secs = (now - g_p.st_t0) / 1e9, *v = g_p.st_iv;
    unsigned miss=0, s33=0, s50=0, s100=0;
    for (int i=0; i<n; i++) { miss += v[i] > 1000.0/60; s33 += v[i] > 33; s50 += v[i] > 50; s100 += v[i] > 100; }
    qsort(v, n, sizeof *v, dcmp);
    VKLOG("present: %llu shown (%llu dropped), %.2f per s; interval p50 %.2f / p95 %.2f / p99 %.2f / max %.2f ms; acquire %.2f ms per frame; window %ux%u; "
          "%llu game frames, %llu test pattern", (unsigned long long)atomic_load(&g_p.count), (unsigned long long)atomic_load(&g_p.dropped), n / secs,
          v[n / 2], v[n * 95 / 100], v[n * 99 / 100], v[n - 1], g_p.acq_ns / 1e6 / n, g_p.ext.width, g_p.ext.height,
           (unsigned long long)g_p.src_frames, (unsigned long long)g_p.pattern_frames);
    swr_lock_take(&g_p.lk);
    snprintf(g_p.pacing, sizeof g_p.pacing, "%.2f FPS | p95 %.2f p99 %.2f max %.2f ms | >16.67 %u >33/50/100 %u/%u/%u", n/secs, v[n*95/100], v[n*99/100], v[n-1], miss,s33,s50,s100);
    VKLOG("pacing: %s (last %d intervals)", g_p.pacing, n);
    swr_lock_drop(&g_p.lk);
    g_p.st_n = 0; g_p.acq_ns = 0;
}

static void finish_item(uint64_t n, int dropped) {
    double t = dropped ? -1.0 : (now_ns() - t0_ns) / 1e9;
    g_p.tring[n % TRING].n = n; g_p.tring[n % TRING].t = t;
    swr_lock_take(&g_p.lk); g_p.done = n; swr_cond_wake_all(&g_p.cv); swr_lock_drop(&g_p.lk);
}

// Waits with the high-resolution sleep (swr_hr_sleep_ns: a waitable timer on Windows, where Sleep follows the system timer, 15.6 ms unless
// something raised it; the monotonic clock on Linux), the last 0.3 ms by yielding
static void sleep_until(uint64_t t) {
    for (;;) {
        uint64_t now = now_ns();
        if (now >= t) return;
        uint64_t d = t - now;
        if (d > 600000 && swr_hr_sleep_ns(d - 300000)) continue;
        if (d > 2000000) swr_sleep_ms((DWORD)((d - 1500000) / 1000000)); else swr_yield();
    }
}

// One present: acquire, draw the source (or the test pattern) letterboxed into the swapchain image, submit after the frame's GPU work, present
static int present_one(const pq_item *it, int repeat) {
    { static int every = -1, n; if (every < 0) every = vkc_int("test_recreate", 0); if (every > 0 && g_p.sc && ++n % every == 0) { g_p.stale = 1; g_stale_why = "test"; } }   // NXRT_VK_TEST_RECREATE=N: again every N presents
    { int rq = __atomic_exchange_n(&g_mode_req, -1, __ATOMIC_ACQ_REL); if (rq >= 0 && rq != g_p.want_mode) { g_p.want_mode = rq; g_p.pick_mode = 1; g_p.stale = 1; } }
    if (g_p.stale || vkw_resize_serial() != g_p.resize_seen) { if (!g_p.stale) g_stale_why = "window resized"; g_p.resize_seen = vkw_resize_serial(); int r = make_swapchain(); if (r) return r; }
    if (!g_p.sc) return 1;
    vkf_poll();
    int fslot = g_p.fi; frame_t *f = &g_p.fr[g_p.fi]; g_p.fi = (g_p.fi + 1) % NFR;
    uint64_t ft = vkperf_enabled ? now_ns() : 0;
    if (f->used) { vkWaitForFences(g_vk.dev, 1, &f->fence, VK_TRUE, UINT64_MAX); vkResetFences(g_vk.dev, 1, &f->fence); }
    if (ft) g_p.perf.fence += now_ns() - ft;
    uint64_t a0 = now_ns(); uint32_t idx = 0;
    VkResult r = vkAcquireNextImageKHR(g_vk.dev, g_p.sc, 250000000ull, f->acq, VK_NULL_HANDLE, &idx);
    uint64_t acq = now_ns() - a0; g_p.acq_ns += acq;
    if (vkperf_enabled) g_p.perf.acquire += acq;
    if (r == VK_ERROR_OUT_OF_DATE_KHR) { g_p.stale = 1; g_stale_why = "acquire: out of date"; f->used = 0; vkDestroySemaphore(g_vk.dev, f->acq, NULL); VkSemaphoreCreateInfo sci = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO}; vkCreateSemaphore(g_vk.dev, &sci, NULL, &f->acq); return 1; }
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) { f->used = 0; return 1; }
    if (r == VK_SUBOPTIMAL_KHR) { g_p.stale = 1; g_stale_why = "acquire: suboptimal"; }

    vkp_source src = {0}; int have = it->serial && g_p.resolve && g_p.resolve(it->serial, &src) && src.view;
    float pw = have ? (float)src.w : 1920.0f, ph = have ? (float)src.h : 1080.0f, u0 = 0, v0 = 0, u1 = 1, v1 = 1;
    if (have && it->has_crop && it->crop[2] > 0 && it->crop[3] > 0) {
        u0 = it->crop[0] / pw; v0 = it->crop[1] / ph; u1 = (it->crop[0] + it->crop[2]) / pw; v1 = (it->crop[1] + it->crop[3]) / ph;
        pw = (float)it->crop[2]; ph = (float)it->crop[3];
    }
    if (it->flip && have) { float t = v0; v0 = v1; v1 = t; }   // GL's lower-left origin: the picture is stored bottom up
    float W = (float)g_p.ext.width, H = (float)g_p.ext.height, s = fminf(W / pw, H / ph), vw = floorf(pw * s + 0.5f), vh = floorf(ph * s + 0.5f);
    VkViewport vp = {floorf((W - vw) / 2), floorf((H - vh) / 2), vw, vh, 0, 1};
    VkRect2D sc = {{(int32_t)vp.x, (int32_t)vp.y}, {(uint32_t)vw, (uint32_t)vh}};
    VkDescriptorImageInfo dii = {g_p.samp, have ? src.view : g_p.dummy_view, have ? src.layout : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, f->ds, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &dii, NULL, NULL};
    vkUpdateDescriptorSets(g_vk.dev, 1, &w, 0, NULL);
    if (!repeat) { if (have) g_p.src_frames++; else g_p.pattern_frames++; }

    vkResetCommandPool(g_vk.dev, f->pool, 0);
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL};
    vkBeginCommandBuffer(f->cb, &bi);
    int cap = atomic_load(&g_p.cap_want) && g_p.cap_ok && g_p.cap_buf, fl = have && g_p.cap_ok && vkf_wants();
    float ov_dim = 0, ov_alpha = 1, ov_shift = 0, gl[6] = {0}; int ov = !cap && ov_prepare(f, fslot, f->cb, !repeat && have, &ov_dim, &ov_alpha, &ov_shift, gl);   // a screenshot is taken without the overlay
    if (ov && ov_shift >= 1 && ov_shift < W) {   // the pause menu's Clean look: the picture moved right, cut at the window's edge
        float dx = floorf(ov_shift), x1 = fminf(vp.x + dx + vw, W); vp.x += dx; sc.offset.x = (int32_t)vp.x; sc.extent.width = x1 > vp.x ? (uint32_t)(x1 - vp.x) : 0;
    }
    vk_image_barrier(f->cb, g_p.img[idx], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                     VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, 0, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, g_p.view[idx], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0, VK_NULL_HANDLE,
                                    VK_IMAGE_LAYOUT_UNDEFINED, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE, {{{0, 0, 0, 1}}}};
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0, {{0, 0}, g_p.ext}, 1, 0, 1, &ca, NULL, NULL};
    vkCmdBeginRendering(f->cb, &ri);
    vkCmdBindPipeline(f->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_p.pipe);
    vkCmdSetViewport(f->cb, 0, 1, &vp); vkCmdSetScissor(f->cb, 0, 1, &sc);
    vkCmdBindDescriptorSets(f->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_p.pl, 0, 1, &f->ds, 0, NULL);
    float mode = !have ? 1.0f : g_p.sharp && s > 1.01f ? 2.0f : 0.0f;
    float pc[12] = {u0, v0, u1, v1, mode, (float)(atomic_load(&g_p.count) + 1), pw, ph, g_p.sharpness, 0, 0, 0};
    vkCmdPushConstants(f->cb, g_p.pl, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, pc);
    if (have || !repeat) vkCmdDraw(f->cb, 3, 1, 0, 0);   // shown again with its texture gone: black under the menu, not the test pattern
    if (ov && have && gl[2] > gl[0] && gl[3] > gl[1] && !make_glass_pipeline(g_p.pipe_fmt)) {   // the Glass look's pane: the picture out of focus in a box
        float bx0 = fmaxf(floorf(gl[0]) - 1, 0), by0 = fmaxf(floorf(gl[1]) - 1, 0), bx1 = fminf(ceilf(gl[2]) + 1, W), by1 = fminf(ceilf(gl[3]) + 1, H);
        if (bx1 > bx0 && by1 > by0) {
            VkViewport gvp = {0, 0, W, H, 0, 1}; VkRect2D gsc = {{(int32_t)bx0, (int32_t)by0}, {(uint32_t)(bx1 - bx0), (uint32_t)(by1 - by0)}};
            float du = (u1 - u0) / vp.width, dv = (v1 - v0) / vp.height, gx = u0 - vp.x * du, gy = v0 - vp.y * dv;   // the source rectangle stretched to the whole window
            float gpc[12] = {gx, gy, gx + W * du, gy + H * dv, gl[0], gl[1], gl[2], gl[3], gl[4], fabsf(gl[5] * du), fabsf(gl[5] * dv), ov_alpha};
            vkCmdBindPipeline(f->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_p.ov.glass);
            vkCmdSetViewport(f->cb, 0, 1, &gvp); vkCmdSetScissor(f->cb, 0, 1, &gsc);
            vkCmdPushConstants(f->cb, g_p.pl, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof gpc, gpc);
            vkCmdDraw(f->cb, 3, 1, 0, 0);
        }
    }
    if (ov) {
        VkViewport ovp = {0, 0, W, H, 0, 1}; VkRect2D osc = {{0, 0}, g_p.ext};
        vkCmdBindPipeline(f->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_p.ov.pipe);
        vkCmdSetViewport(f->cb, 0, 1, &ovp); vkCmdSetScissor(f->cb, 0, 1, &osc);
        vkCmdBindDescriptorSets(f->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_p.pl, 0, 1, &g_p.ov.ds[fslot], 0, NULL);
        float opc[12] = {0, 0, 1, 1, ov_dim, ov_alpha, 0, 0, 0, 0, 0, 0};
        vkCmdPushConstants(f->cb, g_p.pl, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof opc, opc);
        vkCmdDraw(f->cb, 3, 1, 0, 0);
    }
    vkCmdEndRendering(f->cb);
    if (cap || fl) {
        vk_image_barrier(f->cb, g_p.img[idx], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
        VkBufferImageCopy c = {0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {g_p.ext.width, g_p.ext.height, 1}};
        if (cap) vkCmdCopyImageToBuffer(f->cb, g_p.img[idx], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_p.cap_buf, 1, &c);
        if (fl) vkf_present(f->cb, g_p.img[idx], g_p.ext, g_p.pipe_fmt, it->frame);
        vk_image_barrier(f->cb, g_p.img[idx], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                         VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, 0, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, 0);
    } else
        vk_image_barrier(f->cb, g_p.img[idx], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                         VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, 0);
    vkEndCommandBuffer(f->cb);

    VkSemaphoreSubmitInfo wait[2] = {{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, NULL, f->acq, 0, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, 0},
                                     {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, NULL, g_vk.tl, it->wait_value, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0}};
    VkSemaphoreSubmitInfo sig = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, NULL, g_p.rdone[idx], 0, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0};
    VkCommandBufferSubmitInfo cbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, NULL, f->cb, 0};
    VkSubmitInfo2 si = {VK_STRUCTURE_TYPE_SUBMIT_INFO_2, NULL, 0, it->wait_value ? 2u : 1u, wait, 1, &cbi, 1, &sig};
    VkPresentInfoKHR pi = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, NULL, 1, &g_p.rdone[idx], 1, &g_p.sc, &idx, NULL};
    uint64_t sh_id = 0; VkPresentIdKHR pid = {VK_STRUCTURE_TYPE_PRESENT_ID_KHR, NULL, 1, &sh_id};
    if (shown_on()) { static int started; if (!started) { started = 1; swr_thread_close(swr_thread_start(shown_main, NULL, 0)); }
        sh_id = atomic_fetch_add(&g_sh_next, 1) + 1; atomic_store(&g_sh_sc, g_p.sc); pi.pNext = &pid; }
    // On one queue a wait for work behind it never ends, so the frame's value must be on the queue first: the flush in present_main can come while the frame is still being recorded or
    // committed. (Not the long-race stall in CHANGES_SWITCH2RECOMP.md: that one outlived this)
    while (it->wait_value && atomic_load(&g_vk.tl_submitted) < it->wait_value && !atomic_load(&g_vk.lost)) { vks_flush(); if (atomic_load(&g_vk.tl_submitted) < it->wait_value) swr_sleep_ms(1); }
    uint64_t qt = vkperf_enabled ? now_ns() : 0;
    swr_lock_take(&g_vk.qlock);
    r = vkQueueSubmit2(g_vk.q, 1, &si, f->fence);
    VkResult pr = r == VK_SUCCESS ? vkQueuePresentKHR(g_vk.q, &pi) : r;
    if (sh_id && pr >= 0) atomic_store(&g_sh_sent, sh_id);
    swr_lock_drop(&g_vk.qlock);
    if (qt) g_p.perf.queue += now_ns() - qt;
    f->used = r == VK_SUCCESS;
    if (f->used) { g_presents++; retired_collect(); }   // things set aside at a resize, 8 presents on
    if (r != VK_SUCCESS) { VKRED("present submit failed (%d)", r); vk_lost("a present", r); return -1; }
    if (pr == VK_ERROR_OUT_OF_DATE_KHR) { g_p.stale = 1; g_stale_why = "present: out of date"; }
    if (pr == VK_SUBOPTIMAL_KHR) { g_p.stale = 1; g_stale_why = "present: suboptimal"; }   // NVIDIA: at the 3rd present of nearly every start
    if (cap) {
        vkWaitForFences(g_vk.dev, 1, &f->fence, VK_TRUE, UINT64_MAX);
        size_t n = (size_t)g_p.ext.width * g_p.ext.height;
        g_p.cap_px = malloc(n * 4); if (g_p.cap_px) memcpy(g_p.cap_px, g_p.cap_mem.map, n * 4);
        g_p.cap_w = (int)g_p.ext.width; g_p.cap_h = (int)g_p.ext.height;
        atomic_store(&g_p.cap_want, 0); swr_event_set(g_p.cap_ev);
    }
    return 0;
}

static unsigned __stdcall present_main(void *arg) {
    (void)arg;
    swr_thread_name("vk present");
    swr_thread_priority(SWR_PRIO_HIGHEST);
    uint64_t last_present = 0;   // the next present slot (period pacing)
    for (;;) {
        swr_lock_take(&g_p.lk);
        int again = 0;   // the overlay is up and the game is paused under it: show the last frame again with the overlay's change
        while (g_p.read == g_p.in && !atomic_load(&g_p.stop)) {
            swr_cond_wait(&g_p.cv, &g_p.lk, swr_ovl_wait_ms ? (DWORD)swr_ovl_wait_ms() : 100);
            if (g_p.read == g_p.in && g_p.have_last && swr_ovl_needs_present && swr_ovl_needs_present()) { again = 1; break; }
            // the window changed size and no new frame comes (the game paused under the menu, or loading): the last frame again at the new
            // size, else the window stays black (2026-12-06: Display changed from the pause menu)
            if (g_p.read == g_p.in && g_p.have_last && vkw_resize_serial() != g_p.resize_seen) { again = 1; break; }
        }
        if (again) {
            pq_item it = g_p.last; swr_lock_drop(&g_p.lk);
            it.period = 0; it.wait_value = 0;
            if (vkw_is_open() && !vkw_minimized() && present_one(&it, 1) == 1) present_one(&it, 1);
            continue;
        }
        if (atomic_load(&g_p.stop) && g_p.read == g_p.in) { swr_lock_drop(&g_p.lk); break; }
        pq_item it = g_p.q[g_p.read % PQ]; uint64_t n = ++g_p.read;
        swr_cond_wake_all(&g_p.cv);   // room in the queue
        swr_lock_drop(&g_p.lk);
        vks_flush();   // the frame's GPU work goes to the queue before its present
        static int dropping;
        int drop = !vkw_is_open() || vkw_minimized();
        if (drop != dropping) { dropping = drop; VKLOG("present: %s at present %llu", drop ? "window minimized, presents dropped from here" : "presenting again", (unsigned long long)n); }
        if (drop) { atomic_fetch_add(&g_p.dropped, 1); g_p.last_t = 0; g_p.st_n = 0; g_p.acq_ns = 0; last_present = 0; finish_item(n, 1); continue; }
        uint64_t st = atomic_load(&g_p.stall_ns); if (st) sleep_until(now_ns() + st);
        // The game's present period on a fixed cadence: a present is not handed over before its slot (k periods after the first), so a producer that runs
        // ahead is held to the period on any display rate (FIFO then shows it at the next vsync); late frames go at once and the cadence restarts from them
        if (it.period > 0) {
            uint64_t per = (uint64_t)(it.period * 1e9), now = now_ns();
            if (!last_present || now > last_present + 2 * per) last_present = now;
            else { sleep_until(last_present - 500000); }
            last_present += per;
        }
        uint64_t pt = vkperf_enabled ? now_ns() : 0;
        if (pt) memset(&g_p.perf, 0, sizeof g_p.perf);
        int r = present_one(&it, 0);
        if (r == 1) r = present_one(&it, 0);   // the swapchain was out of date: once more at the new size
        if (!r) { g_p.last = it; g_p.have_last = 1; }
        if (r) { if (!atomic_fetch_add(&g_p.dropped, 1)) VKLOG("present %llu dropped (no usable swapchain: %d)", (unsigned long long)n, r); finish_item(n, 1); continue; }
        uint64_t now = now_ns();
        atomic_fetch_add(&g_p.count, 1); atomic_fetch_add(&g_vk.presents, 1);
        if (pt) {
            g_p.perf.time = now; g_p.perf.frame = it.frame; g_p.perf.interval = g_p.last_t ? now-g_p.last_t : 0;
            g_p.perf.cpu = now-pt; g_p.perf.enqueue = now-it.t_enq; g_p.perf.dropped = atomic_load(&g_p.dropped);
            vkperf_push(VKPERF_PRESENT, &g_p.perf);
        }
        stats(now);
        finish_item(n, 0);
    }
    return 0;
}

// The pause menu's Vsync (b23, ini present_mode): before vkp_init it picks the first mode (NXRT_VK_PRESENT still wins); after, the
// present thread rebuilds the swapchain with it at its next present
void vkp_set_mode(int mode) { __atomic_store_n(&g_mode_req, mode < 0 || mode > 2 ? 0 : mode, __ATOMIC_RELEASE); }
int vkp_init(int mode) {
    t0_ns = now_ns();
    { int rq = __atomic_exchange_n(&g_mode_req, -1, __ATOMIC_ACQ_REL); if (rq >= 0 && !getenv("NXRT_VK_PRESENT")) mode = rq; }
    swr_lock_init(&g_p.lk); swr_cond_init(&g_p.cv);
    g_p.want_mode = mode;
    if (vkw_create_surface(g_vk.inst, &g_p.surf)) return -1;
    VkBool32 ok = VK_FALSE; vkGetPhysicalDeviceSurfaceSupportKHR(g_vk.pd, g_vk.qfam, g_p.surf, &ok);
    if (!ok) { VKRED("queue family %u cannot present to the window", g_vk.qfam); return -1; }
    // Layout, sampler, descriptors, the dummy image the test pattern binds
    VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 1, &b};
    vkCreateDescriptorSetLayout(g_vk.dev, &dl, NULL, &g_p.dsl);
    VkPushConstantRange pcr = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 48};
    const char *e = getenv("NXRT_VK_UPSCALE"); g_p.sharp = !(e && !strcmp(e, "standard"));
    e = getenv("NXRT_VK_SHARPNESS"); g_p.sharpness = e && *e ? (float)atof(e) : 0.5f;
    if (g_p.sharpness < 0) g_p.sharpness = 0; else if (g_p.sharpness > 1) g_p.sharpness = 1;
    VKLOG("present: upscaling to a window larger than the picture %s", g_p.sharp ? "sharp (contrast-adaptive)" : "standard (bilinear)");
    if (g_p.sharp) VKLOG("present: sharpness %.2f (NXRT_VK_SHARPNESS 0..1)", g_p.sharpness);
    VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &g_p.dsl, 1, &pcr};
    vkCreatePipelineLayout(g_vk.dev, &pl, NULL, &g_p.pl);
    VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, NFR};
    VkDescriptorPoolCreateInfo dp = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, NFR, 1, &ps};
    vkCreateDescriptorPool(g_vk.dev, &dp, NULL, &g_p.dp);
    VkSamplerCreateInfo sci = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, NULL, 0, VK_FILTER_LINEAR, VK_FILTER_LINEAR, VK_SAMPLER_MIPMAP_MODE_NEAREST,
                               VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, 0, VK_FALSE, 1, VK_FALSE,
                               VK_COMPARE_OP_NEVER, 0, 0, VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK, VK_FALSE};
    vkCreateSampler(g_vk.dev, &sci, NULL, &g_p.samp);
    VkImageCreateInfo ic = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, {1, 1, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT,
                            VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED};
    vkCreateImage(g_vk.dev, &ic, NULL, &g_p.dummy);
    VkMemoryRequirements mr; vkGetImageMemoryRequirements(g_vk.dev, g_p.dummy, &mr);
    if (vk_alloc_mem(&mr, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, &g_p.dummy_mem)) return -1;
    vkBindImageMemory(g_vk.dev, g_p.dummy, g_p.dummy_mem.mem, g_p.dummy_mem.off);
    VkImageViewCreateInfo vci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, g_p.dummy, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, {0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCreateImageView(g_vk.dev, &vci, NULL, &g_p.dummy_view);
    VkCommandBuffer cb = vk_once_begin();
    vk_image_barrier(cb, g_p.dummy, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, 0,
                     VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    VkClearColorValue black = {{0, 0, 0, 1}}; VkImageSubresourceRange rr = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cb, g_p.dummy, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &rr);
    vk_image_barrier(cb, g_p.dummy, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                     VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    if (vk_once_end(cb)) return -1;
    for (int i = 0; i < NFR; i++) {
        frame_t *f = &g_p.fr[i];
        VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_TRANSIENT_BIT, g_vk.qfam};
        vkCreateCommandPool(g_vk.dev, &pci, NULL, &f->pool);
        VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, f->pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        vkAllocateCommandBuffers(g_vk.dev, &ai, &f->cb);
        VkSemaphoreCreateInfo sc = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO}; vkCreateSemaphore(g_vk.dev, &sc, NULL, &f->acq);
        VkFenceCreateInfo fc = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; vkCreateFence(g_vk.dev, &fc, NULL, &f->fence);
        VkDescriptorSetAllocateInfo da = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, g_p.dp, 1, &g_p.dsl};
        vkAllocateDescriptorSets(g_vk.dev, &da, &f->ds);
    }
    g_p.resize_seen = vkw_resize_serial();
    if (make_swapchain() < 0) return -1;
    g_p.cap_ev = swr_event_make(0, 0);
    atomic_store(&g_p.stop, 0);
    g_p.thread = swr_thread_start(present_main, NULL, 0);
    atomic_store(&g_vk.presenting, g_p.thread != NULL);
    return g_p.thread ? 0 : -1;
}

void vkp_shutdown(void) {
    if (!g_p.thread) return;
    vkp_flush();
    atomic_store(&g_p.stop, 1);
    swr_lock_take(&g_p.lk); swr_cond_wake_all(&g_p.cv); swr_lock_drop(&g_p.lk);
    swr_thread_join(g_p.thread, 5000); swr_thread_close(g_p.thread); g_p.thread = NULL; atomic_store(&g_vk.presenting, 0);
    swr_lock_take(&g_vk.qlock); vkQueueWaitIdle(g_vk.q); swr_lock_drop(&g_vk.qlock);
    for (int i = 0; i < NFR; i++) { frame_t *f = &g_p.fr[i]; vkDestroyCommandPool(g_vk.dev, f->pool, NULL); vkDestroySemaphore(g_vk.dev, f->acq, NULL); vkDestroyFence(g_vk.dev, f->fence, NULL); }
    destroy_swapchain_views();
    for (int i = 0; i < RETIRED; i++) retired_free(i);   // (before the current one: retired swapchains were its oldSwapchain)
    if (g_p.sc) vkDestroySwapchainKHR(g_vk.dev, g_p.sc, NULL);
    if (g_p.pipe) vkDestroyPipeline(g_vk.dev, g_p.pipe, NULL);
    if (g_p.ov.pipe) vkDestroyPipeline(g_vk.dev, g_p.ov.pipe, NULL);
    if (g_p.ov.glass) vkDestroyPipeline(g_vk.dev, g_p.ov.glass, NULL);
    ov_free_image();
    for (int i = 0; i < NFR; i++) if (g_p.ov.stg[i]) { vkDestroyBuffer(g_vk.dev, g_p.ov.stg[i], NULL); vk_free_mem(&g_p.ov.stg_mem[i]); }
    if (g_p.ov.dp) vkDestroyDescriptorPool(g_vk.dev, g_p.ov.dp, NULL);
    vkDestroyPipelineLayout(g_vk.dev, g_p.pl, NULL); vkDestroyDescriptorPool(g_vk.dev, g_p.dp, NULL); vkDestroyDescriptorSetLayout(g_vk.dev, g_p.dsl, NULL);
    vkDestroySampler(g_vk.dev, g_p.samp, NULL); vkDestroyImageView(g_vk.dev, g_p.dummy_view, NULL); vkDestroyImage(g_vk.dev, g_p.dummy, NULL); vk_free_mem(&g_p.dummy_mem);
    if (g_p.cap_buf) { vkDestroyBuffer(g_vk.dev, g_p.cap_buf, NULL); vk_free_mem(&g_p.cap_mem); }
    if (g_p.surf) vkDestroySurfaceKHR(g_vk.inst, g_p.surf, NULL);
    swr_event_free(g_p.cap_ev);
    memset(&g_p, 0, sizeof g_p);
}

void vkp_set_resolver(vkp_resolve_fn fn) { g_p.resolve = fn; }

uint64_t vkp_enqueue(uint64_t serial, double period, uint64_t wait_value, const int crop[4], int flip) {
    if (!g_p.thread) return 0;
    swr_lock_take(&g_p.lk);
    while (g_p.in - g_p.read >= PQ) swr_cond_wait(&g_p.cv, &g_p.lk, 100);   // only when the present thread is a whole queue behind
    pq_item *it = &g_p.q[g_p.in % PQ];
    { extern uint64_t vk_game_frame(void); memset(it, 0, sizeof *it); it->frame = vk_game_frame(); } it->serial = serial; it->period = period; it->wait_value = wait_value; it->flip = flip; it->t_enq = now_ns();
    if (crop) { memcpy(it->crop, crop, sizeof it->crop); it->has_crop = 1; }
    uint64_t tk = ++g_p.in;
    swr_cond_wake_all(&g_p.cv);
    swr_lock_drop(&g_p.lk);
    return tk;
}
void vkp_wait(uint64_t tk) {
    if (!g_p.thread || !tk) return;
    swr_lock_take(&g_p.lk);
    while (g_p.done < tk && g_p.thread) swr_cond_wait(&g_p.cv, &g_p.lk, 100);
    swr_lock_drop(&g_p.lk);
}
void vkp_flush(void) { swr_lock_take_shared(&g_p.lk); uint64_t h = g_p.in; swr_lock_drop_shared(&g_p.lk); vkp_wait(h); }
uint64_t vkp_count(void) { return atomic_load(&g_p.count); }
uint64_t vkp_dropped(void) { return atomic_load(&g_p.dropped); }
double vkp_presented_time(uint64_t n) { return g_p.tring[n % TRING].n == n ? g_p.tring[n % TRING].t : 0; }
void vkp_set_stall(uint64_t ns) { atomic_store(&g_p.stall_ns, ns); }
void vkp_info(int *w, int *h, int *mode, VkFormat *fmt) {
    if (w) *w = (int)g_p.ext.width; if (h) *h = (int)g_p.ext.height;
    if (mode) *mode = g_p.mode == VK_PRESENT_MODE_MAILBOX_KHR ? VKP_MAILBOX : g_p.mode == VK_PRESENT_MODE_IMMEDIATE_KHR ? VKP_IMMEDIATE : VKP_FIFO;
    if (fmt) *fmt = g_p.fmt;
}
void vkp_stats_line(char *out, size_t n) {
    swr_lock_take_shared(&g_p.lk);
    snprintf(out, n, "%s | %llu dropped, %ux%u", g_p.pacing, (unsigned long long)atomic_load(&g_p.dropped), g_p.ext.width, g_p.ext.height);
    swr_lock_drop_shared(&g_p.lk);
}

int vkp_capture_next(uint32_t **pixels, int *w, int *h, int *bgr, uint32_t timeout_ms) {
    *pixels = NULL;
    if (!g_p.cap_ok) return -1;
    size_t need = (size_t)4096 * 4096 * 4;   // up to a 4K window
    if (!g_p.cap_buf) {
        VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, need, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
        vkCreateBuffer(g_vk.dev, &bci, NULL, &g_p.cap_buf);
        VkMemoryRequirements mr; vkGetBufferMemoryRequirements(g_vk.dev, g_p.cap_buf, &mr);
        if (vk_alloc_mem(&mr, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0, &g_p.cap_mem)) return -1;
        vkBindBufferMemory(g_vk.dev, g_p.cap_buf, g_p.cap_mem.mem, g_p.cap_mem.off);
    }
    free(g_p.cap_px); g_p.cap_px = NULL;
    swr_event_reset(g_p.cap_ev); atomic_store(&g_p.cap_want, 1);
    if (!swr_event_wait(g_p.cap_ev, timeout_ms) || !g_p.cap_px) { atomic_store(&g_p.cap_want, 0); return -1; }
    *pixels = g_p.cap_px; g_p.cap_px = NULL; *w = g_p.cap_w; *h = g_p.cap_h; *bgr = g_p.fmt == VK_FORMAT_B8G8R8A8_UNORM;
    return 0;
}
