// Textures (docs/m5-vulkan.md §4): NVN texture objects -> VkImage / VkImageView. Images are shared by storage, shape, format and usage; textures whose
// content comes from guest memory (packaged layouts, CPU-written ones, and block-compressed ones in a CPU-writable pool even when flagged IMAGE: the icon
// fix, DESIGN D10) are uploaded through s2tex and uploaded again when their pages are written. The texture and sampler registrations (descriptor pools)
// are kept for the replay.
#pragma once
#include "vk_internal.h"
#include "vk_fmt.h"
#include "vk_present.h"
#include "nvn_obj.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { VKT_GPU = 0, VKT_STORAGE = 1, VKT_NVIEWS = 48 };   // content owned by the GPU (render targets, storage images, copies) / read from guest memory
// Feedback loops: on for a title whose profile says feedback_loop (game_profile.h), where the device has VK_EXT_attachment_feedback_loop_layout and is not
// NVIDIA's (its driver reads a target of the open pass as Maxwell does; nothing changes there). NXRT_VK_FEEDBACK_LOOP=0/1 overrides
int vkt_loop_usage(void);
typedef struct vkt_image {
    // identity
    const pool_t *pool; int64_t off; uint64_t mem; nvn_texdesc d;   /* a1: guest address */ int cls, has_layout;
    uint64_t storage;                    // bytes of storage it reads (t->L.size)
    // Vulkan
    uint8_t cube_ok;      // created cube compatible (a cube map, or a square 2D array of six layers or more): cube views of it are valid
    uint8_t superseded;   // a newer texture sits over the same storage: freed once idle (a change of the game's dynamic resolution)
    uint8_t dying;        // picked by sweep_superseded, its g_serial entries not yet removed
    uint8_t loop_ok, loop;   // feedback loops (vk_replay.c loop_on): made with the feedback usage; a draw sampled it while drawing into it, its passes use the feedback layout
    uint8_t attached, drawn_over;   // attached: drawn into once (vkt_drawn_over ran for it); drawn_over: a newer target starting elsewhere was drawn into over its storage
    uint8_t ext_usage;    // made with EXTENDED_USAGE: a use its own format cannot have (an RGB9E5 target drawn through an R32_UI view); views drop what their format cannot (make_view)
    uint64_t last_res;    // the frame of its last vkt_resolve (a draw, copy or bind looked it up); last_frame also counts the pool set's touch of every registered texture
    uint32_t min_lod;   // levels under this one have no memory: its views never reach them (vk_sparse.inc)
    const vkf_info *fi; VkImage img; vk_alloc alloc; VkImageViewType vtype; VkImageAspectFlags aspect; VkFormat real_fmt;   // real_fmt: the format the image was made with (fi->vk, or what stands in for it)
    uint32_t w, h, depth, layers, levels; VkSampleCountFlagBits samples;
    VkImageUsageFlags usage; VkImageLayout rest;   // the layout it is left in between submissions
    VkImageView view;                    // all levels and layers, the format's base mapping
    VkImageView present_view;            // UNORM view for presentation (sRGB content shown as stored)
    struct { uint64_t key; VkImageView v; } views[VKT_NVIEWS]; int nviews;
    // content
    int content;                         // 1 once uploaded, cleared or written by the GPU
    int reup;                            // a level of its last upload got no staging memory (vk_mem.c vkm_staging): its next use uploads it all again
    uint64_t reup_frame;                 // the frame of that upload: once a frame at most (a texture many draws use would read and convert it at each)
    uint64_t stamp; const void *span;    // VKT_STORAGE: dirty-tracker stamp of the last upload
    uint64_t uploads, last_frame, serial;
    uint64_t rt_frame, rt_prev;          // the frame (+1) it was last drawn into, and the one before that (vk_replay.c: may a draw into it be skipped)
    int astc_fast;                       // levels / layers still at the fast ASTC pass
    struct vkt_sparse *sp;               // a sparse image: only the tiles the game maps have memory (vk_sparse.inc)
    uint32_t trim;                       // levels of the game's texture left out at the top (w, h, levels here are the image's): 4 GB of video memory
    struct tex_async *as;                // levels being transcoded on the workers
    uint8_t bc1, bc1_bad, opaque;        // bc1: an opaque ASTC texture kept as BC1 (half of BC3, the same colours); bc1_bad: a level that was not opaque after all; opaque: every level seen so far was
} vkt_image;

int vkt_init(void);
void vkt_shutdown(void);
void vkt_tex_init(const tex_t *t);
void vkt_tex_release(const tex_t *t);
void vkt_tex_cpu_written(const tex_t *t);
int vkt_tex_gpu_owned(uint64_t serial);
void vkt_drop_pool(const void *pool);
void vkt_reg_tex(int id, const tex_t *t, const view_t *v, int image);
void vkt_reg_tex_gone(int id);
void vkt_reg_samp(int id, const samp_par *p);
void vkt_set_pool_n(int n);
void vkt_read_texels(const tex_t *t, unsigned level, unsigned layer0, const NVNcopyRegion *r, uint8_t *dst, size_t row, size_t img);

// The replay's side (M5-C). vkt_resolve: the host image of a texture, created, uploaded or uploaded again as needed (inside a submission the uploads go into
// its upload command buffer; outside one they are submitted and waited for)
vkt_image *vkt_resolve(const tex_t *t);
// e11: a BC1 image (opaque ASTC kept as BC1) made BC3 now, and its texture never BC1 again; the image the texture resolves to after (still BC1 if it could not be made again yet)
vkt_image *vkt_bc1_demote(const tex_t *t, vkt_image *im);
int vkt_to_gpu(const tex_t *t);       // a texture read from its storage that is drawn into now: 1 when its next resolve gives a GPU image
void vkt_set_carry_cb(VkCommandBuffer cb);   // the replay's main command buffer for content carried into a new storage image (NULL: the upload buffer)
int vkt_want_image(const tex_t *t);   // a texture used as an image without NVN_TEXTURE_FLAGS_IMAGE: 1 when its next resolve gives an image with storage use
VkImageView vkt_view(vkt_image *im, const view_t *v, int set_swz, uint16_t swz);   // NULL view = the default; fallbacks apply (vkf_view_format)
VkSampler vkt_sampler(const samp_par *p);
typedef struct { tex_t t; view_t v; uint8_t has_view, image, live, gone; } vkt_reg;
int vkt_reg_n(void); int vkt_sreg_n(void);                // texture and sampler IDs the registries hold (IDs below these)
void vkt_drawn_over(vkt_image *im);                   // im is drawn into: older images its storage covers from another start are dead (sweep_superseded)
void vkt_undead(uint64_t serial);                    // a colour / depth attachment: off the dead transient targets (sweep_superseded)
int vkt_retired(vkt_image **out, int max, int *all);     // the images that left (evicted, superseded, their pool finalized) since the last call: pointers to compare, not to follow
int vkt_reg_changes(int *ids, int max, int *all);         // the texture IDs registered or gone since the last call
uint64_t vkt_frame_no(void); void vkt_touch(vkt_image *im);   // the frame count images are aged by; an image in use this frame
extern volatile LONG g_vkt_free_gen, g_vkt_samp_gen;      // move when an image leaves / a sampler is registered
// The replay's views of exact parameters: identity swizzle unless m is given (attachments and storage images must have it), cached with the image's views
VkImageView vkt_view_raw_(vkt_image *im, VkFormat f, VkImageViewType vt, uint32_t base_level, uint32_t nlevels, uint32_t base_layer, uint32_t nlayers, VkImageAspectFlags aspect, const VkComponentMapping *m);
int vkt_reg_copy(int id, vkt_reg *out);          // a registration copied under the table's lock (the game thread may grow the table meanwhile); 0 when none
int vkt_samp_copy(int id, samp_par *out);
int vkt_pool_n(void);
// The image of a serial (the textures the replay resolved), or NULL
vkt_image *vkt_by_serial(uint64_t serial);
const vkt_reg *vkt_reg_get(int id);
const samp_par *vkt_samp_get(int id);
void vkt_in_submission(void);   // at gfx_sub_begin: finished ASTC high-quality passes go into this submission (within the upload budget)
void vkt_frame(uint64_t frame);
int vkt_present_source(uint64_t serial, vkp_source *out);   // vk_present.c's resolver
// Readback of an image's subresource into host memory (tests, ReadTexels of GPU-owned textures); synchronous. 0 on success
int vkt_readback(vkt_image *im, unsigned level, unsigned layer, uint8_t *dst, size_t size);
// The same for a region of one level, x / y / z offsets and size in texels, rows packed; the image's own format and aspect (depth when it has one)
int vkt_readback_region(vkt_image *im, unsigned level, unsigned layer, const NVNcopyRegion *r, uint8_t *dst, size_t size);
typedef struct { uint64_t images, image_bytes, uploads, reuploads, upload_bytes, upload_ns, shared_hits, astc_fast, astc_high, cpu_written, evicted, samplers; } vkt_stats_t;
void vkt_stats(vkt_stats_t *s);

#ifdef __cplusplus
}
#endif
