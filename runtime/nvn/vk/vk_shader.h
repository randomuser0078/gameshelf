// Shaders for the replay (docs/m5-replay.md): a program stage's SPIR-V and reflection from nxshader's cache (gfx/nxs_rt.h), turned into a VkShaderModule
// whose descriptors live in the set of its stage (every translated module uses set 0; a pipeline has one set per stage), a descriptor set layout, and
// the binding table the replay fills (what NVN state each binding takes: nxnative's encode_args kinds, as nxs_refl.py names them).
#pragma once
#include "vk_internal.h"
#include "nvn_obj.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { VKS_VS = 0, VKS_FS = 1, VKS_GS = 2, VKS_TCS = 3, VKS_TES = 4, VKS_CS = 5 };   // NVNshaderStage
enum { VKB_SUPPORT = 1, VKB_CBUF, VKB_C1, VKB_DRV, VKB_SBUF, VKB_TEX, VKB_TBUF, VKB_IMG, VKB_UBOP, VKB_SBUF_UBO, VKB_GMEM_MAP, VKB_GMEM_LOG, VKB_TEX_POOL, VKB_SAMP_POOL, VKB_TEX_UBO, VKB_TEX_C2A, VKB_PAYBUF, VKB_UNKNOWN };   // PAYBUF: the ring large task payloads go through (vk_replay.c paybuf).   // GMEM_*: the memory pool table and the write log of raw global memory (vk_mem.c vkm_gmem_table); TEX_UBO / TEX_C2A: arrays of texture handles (vk_replay.c tex_arr_fill)
enum { VKB_SAMP_NONE = 0, VKB_SAMP_TEX, VKB_SAMP_SLOT, VKB_SAMP_ID };   // where a combined image sampler's sampler comes from
enum { VKS_CT_FLOAT = 0, VKS_CT_UINT, VKS_CT_INT };

typedef struct {
    uint32_t binding, count; VkDescriptorType type;
    uint8_t kind, samp_kind, rw, bank;
    int16_t reg, samp_reg;     // NVN slot (uniform / storage / texture / image), sampler slot or ID
    uint16_t c0_off;           // storage buffers: the c0 byte of their address (nxs_refl.py c0_offset)
    // the image the shader declares (SPIR-V OpTypeImage): view type, sampled type, depth comparison, multisample
    VkImageViewType vtype; uint8_t ct, depth, ms, dim;
    uint8_t dref, plain;   // the shader samples it with a depth comparison (OpImage*Dref*), and without one
    uint8_t partial;       // a texture handle array (VKB_TEX_UBO / VKB_TEX_C2A) laid out partially bound: only the elements inside its buffer are written
} vks_bind;

// What a program captures with transform feedback (vk_shader.c vksh_xfb_layout): per captured output its buffer, location, components and byte offset in the record
typedef struct { uint8_t nbuf, n; uint16_t stride[4]; struct { uint8_t buf, loc, ncomp; uint16_t off; } o[16]; } vks_xfb;
typedef struct vks_shader {
    struct { int reg; uint32_t word, value; } first[8]; int nfirst;   // stores the replay makes before a dispatch (nxs_spv.py FirstStore)
    char key[17]; int stage, set, mesh;   // mesh: 1 a task shader, 2 a mesh shader, in the tessellation stages' places
    VkShaderModule mod;
    VkDescriptorSetLayout dsl;
    int nb; vks_bind *b;
    int nin; struct { uint8_t loc, ct, ncomp; } in[32];   // vertex inputs: location = NVN vertex attribute
    uint32_t out_mask; uint8_t out_ct[8];                   // fragment outputs written
    uint32_t out_comp;                                      // fragment shaders: the components written of outputs 0..7, 4 bits each (spv_out_components)
    uint32_t local[3];                                      // compute work group size
    uint8_t drv_read[3];                                    // driver segments c0 / c2 read at run time
    int s2cs; uint32_t s2_ssbo_base, s2_tex_base, s2_ntex;  // Switch 2 packed compute bank (s2_compute_layout)
    int c1_missing;                                         // a c1 binding but no c1 bytes in the reflection (read as zeros)
    uint32_t c1_len; VkBuffer c1buf; VkDeviceSize c1off;    // the shader's own constant segment, in the c1 bank
    uint64_t uses;
    uint32_t *words; size_t nwords;                         // the module as created (vertex shaders: the source of their input variants)
    struct vks_shader *base;                                // a variant's shader; NULL for one from the cache
    struct { uint64_t key; struct vks_shader *s; } var[8]; int nvar;
    uint8_t dual, alpha; uint32_t fs_flags;                 // a fragment variant: output 1 is Location 0 Index 1; the alpha test reads its push constants; what made it (bit 2 + 2 i: target i's kind, 1 unsigned, 2 signed)
    uint32_t vin_mask; uint8_t vin_ct[32];                  // a vertex input variant: what made it (the pipeline manifest names variants by these)
    uint8_t ds_reuse;                                       // vk_replay.c set_reusable: 0 not looked at yet, 1 its set may serve the next draw, 2 never
    uint8_t app_look; uint16_t app_regs;                    // vk_replay.c app_regs: the storage buffer slots it writes (looked up once)
    uint64_t keyn;                                          // vk_replay.c sh_keyn: the key as a number (0 until asked for)
    uint8_t xfb_state; struct vks_shader *xfb;              // vksh_xfb_variant: 0 not asked for yet, 1 made (xfb), 2 cannot be made
    uint8_t gmem_load;                                      // it loads through pointers it read from memory (raw global memory): the pools it reaches are bound by no one (gfx_vk.c gfx_sub_commit)
    uint8_t pool;                                           // it indexes the game's texture and sampler pools: the pool set is bound with it (vksh_pool_dsl)
    uint32_t spv_words;                                     // the base module's size in words (vk_pipe.c vkp_compute_try: big compute pipelines are made in the background)
    uint8_t sg_ops;                                         // it declares a GroupNonUniform* capability: vk_pipe.c pins its stage to 32 lanes (NXRT_VK_SG_PIN)
    uint32_t vout_mask;                                     // vertex shaders: the generic output Locations it declares (vksh_vout_variant)
    uint32_t fin_mask; uint8_t fin_ct[32], fin_nc[32];      // fragment shaders: the generic input Locations it reads, their component type (VKS_CT_*) and count
    uint32_t vout_added;                                    // a vertex output variant: the Locations it was given (0, 0, 0, 1)
} vks_shader;
int vksh_xfb_layout(const uint8_t *ctl, vks_xfb *L);
const vks_shader *vksh_xfb_variant(const vks_shader *vs, const vks_xfb *L);

int vksh_init(void);
void vksh_shutdown(void);
int vksh_set_of(int stage);                          // descriptor set of a stage's resources
VkDescriptorSetLayout vksh_empty_dsl(void);
// The game's texture and sampler pools, indexed by a handle the shader reads from memory (dmsh_abi.h DMSH_KIND_TEX_POOL / SAMP_POOL): one descriptor set every such
// shader shares, bound as set VKSH_POOL_SET. Binding 0: the samplers; binding 1 + k: the textures as view type k of vksh_pool_binding (2D, 2D array, cube, 3D)
enum { VKSH_POOL_SET = 5, VKSH_POOL_SAMPLERS = 4096, VKSH_POOL_TYPES = 4 };
VkDescriptorSetLayout vksh_pool_dsl(void);          // VK_NULL_HANDLE when the device cannot have it
uint32_t vksh_pool_images(void);                    // elements of each texture binding
int vksh_pool_binding(VkImageViewType vt);          // the binding of a view type, -1 when the pool set has none for it
// Stage i of program p (SetShaders' order): the shader, or NULL while it is missing from the cache (logged, dumped and requested by nxs_rt once)
const vks_shader *vksh_get(const prog_t *p, unsigned i);
const vks_shader *vksh_by_key(const char *key);   // M6 phase B: the same by shader key (the pipeline prewarm); NULL, quietly, when the cache has no such shader
const vks_shader *vksh_prewarm(const char *key);   // the same, then the cache's copy of its module and reflection given back (the compute prewarm)
// The same from a module and its reflection (tests; the cache's entries come through here too). NULL with *why set when they cannot be used
vks_shader *vksh_make(const char *key, const uint8_t *spv, size_t spv_size, const char *json, size_t json_size, const char **why);
void vksh_free(vks_shader *s);
VkShaderStageFlagBits vksh_vk_stage(int stage);
VkShaderStageFlagBits vksh_stage_bit(const vks_shader *s);   // the stage as Vulkan knows it, task and mesh included
void vksh_stats(uint64_t *loaded, uint64_t *failed);
// A vertex shader whose inputs at the locations of `mask` are declared with component type ct[location] (VKS_CT_*) instead, each load bit-cast back to the type
// the body uses: a vertex format of another numeric class then hands the shader Maxwell's register bits (an RGBA16I attribute sign-extended into a uint input,
// a normalized one as float bits). The base shader when mask is 0 or the module cannot be retyped (logged)
const vks_shader *vksh_vin_variant(const vks_shader *vs, uint32_t mask, const uint8_t ct[32]);
// A vertex shader that also writes (0, 0, 0, 1) to each generic output Location the fragment shader fs reads and vs does not declare: what Maxwell gives an
// attribute nothing wrote; Vulkan leaves such an input undefined (AMD: garbage). vs itself when nothing is missing or the variant cannot be made
const vks_shader *vksh_vout_variant(const vks_shader *vs, const vks_shader *fs);
uint32_t *vkspv_add_default_outputs(const uint32_t *words, size_t nwords, uint32_t mask, const uint8_t ct[32], const uint8_t nc[32], size_t *out_n);   // the edit itself (tests)
// M6 phase B: a fragment shader for dual-source blending (VKSH_FS_DUAL: output 1 as target 0's second source), the alpha test (VKSH_FS_ALPHA: colour 0's alpha
// compared with the reference by NVN's function, both in fragment push constants {uint function; float reference;}, before each return; the fragment discarded when it
// fails) and / or float outputs retyped into integer ones (bits 2 + 2 i: target i's kind, 1 = unsigned, 2 = signed, the kind its format asks for; every float store
// to the output is bitcast to preserve the untyped GPU register, and loads are bitcast back). The base shader
// when no variant can be made (logged once)
enum { VKSH_FS_DUAL = 1, VKSH_FS_ALPHA = 2 };
const vks_shader *vksh_fs_variant(const vks_shader *fs, int flags);
const vks_shader *vksh_id_variant(const vks_shader *fs);
uint32_t *vkspv_dual_source(const uint32_t *words, size_t nwords, size_t *out_n);   // the edits themselves (tests): new words, or NULL
uint32_t *vkspv_alpha_test(const uint32_t *words, size_t nwords, size_t *out_n);
uint32_t *vkspv_int_outputs(const uint32_t *words, size_t nwords, const int kinds[8], size_t *out_n);   // the edits themselves (tests): new words, or NULL
// The retyping itself (tests): new words, or NULL
uint32_t *vkspv_retype_inputs(const uint32_t *words, size_t nwords, uint32_t mask, const uint8_t ct[32], size_t *out_n);

// SPIR-V helpers (vk_shader.c): descriptor set decorations moved to set; per binding the declared image type. Exposed for the tests
int vkspv_set_descriptor_set(uint32_t *words, size_t nwords, uint32_t set);   // decorations changed, or -1 when the module is malformed
typedef struct { uint32_t binding; uint8_t found, dim, arrayed, ms, depth, ct, is_image, dref, plain; } vkspv_img;   // dref / plain: sampled with / without a depth comparison
int vkspv_image_of(const uint32_t *words, size_t nwords, uint32_t binding, vkspv_img *out);   // 0 when the binding exists
// gl_PerVertex's CullDistance member removed when the clip and cull arrays exceed limit and nothing reads or writes it: the new word count (*words replaced),
// nwords when nothing needed changing, 0 when it could not be done
size_t vkspv_trim_cull(uint32_t **words, size_t nwords, uint32_t limit);
// vk_gs_pt.c (c13): a passthrough geometry shader as an ordinary one, for chips without VK_NV_geometry_shader_passthrough; NULL = a shape it does not know
uint32_t *vkspv_gs_passthrough_emu(const uint32_t *words, size_t nwords, size_t *out_n, int *forwarded);
// A warp-aggregated atomic counter's ballot(true) made the lane's own bit when the add's result is unused (#12: RTX 50 cards hang on that ballot after early
// returns): the new word count (*words replaced) and *rewritten ballots, nwords when nothing changed
size_t vkspv_ballot_per_lane(uint32_t **words, size_t nwords, int *rewritten);

#ifdef __cplusplus
}
#endif
