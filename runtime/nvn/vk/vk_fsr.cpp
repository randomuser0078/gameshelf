// NVN2's DLSS on AMD FidelityFX Super Resolution 2.2.1 (third_party/fsr2, MIT; 2026-12-01): the temporal upscaler / anti-aliaser stands in
// for Nintendo's DLSS the way nxnative's MetalFX temporal scaler does on Apple (nvn_mtl.m dlss_eval). Before this, each evaluation was a
// linear-filtered copy of the jittered input (hle_nvn.c), and a game using DLSS as anti-aliasing (Star Fox: DLAA 1920x1080, then its own
// upscale to 1440p) showed its per-frame camera jitter as a shaking picture.
//
// vk_replay.c (dlss_replay) resolves the textures, puts them in the read layout and calls vkfsr_eval with an RGBA16F image of its own as
// the output (the game's output texture need not allow storage writes), then blits that into the game's output. Here: one FSR 2 context
// per (output size, maximum input size, flags), up to KEEP of them (a game may run two networks, or switch sizes); an evicted context is
// destroyed after the GPU has finished the submission being recorded (vks_post_fn), since FSR 2's destroy does not wait.
//
// The game's DLSS flags are NGX's feature flags (nxnative nvn_mtl.m): 1 HDR, 2 motion vectors at the input's size, 4 jittered motion vectors,
// 8 inverted depth, 0x20 sharpening, 0x40 auto exposure; each has an FSR 2 counterpart. Switches (NXRT_VK_*, vk_ctl.c): dlss_fsr 0 = the old copy,
// dlss_jitter_x / dlss_jitter_y = -1 to flip a jitter sign, dlss_near / dlss_far / dlss_fov (FSR 2 asks for the camera; DLSS does not give it).
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
extern "C" {
#include "vk_fn.h"
#include "vk_fsr.h"
void vks_post_fn(void (*fn)(void *), void *arg);
}
#include "ffx_fsr2.h"
#include "vk/ffx_fsr2_vk.h"

enum { NGX_HDR = 1, NGX_MV_LOWRES = 2, NGX_MV_JITTERED = 4, NGX_DEPTH_INVERTED = 8, NGX_SHARPEN = 0x20, NGX_AUTO_EXPOSURE = 0x40 };
enum { KEEP = 4 };

struct fsr_ctx {
    int live;
    uint32_t ow, oh, mw, mh, flags;     // the key: output size, maximum input size, NGX flags
    uint64_t used;                      // the last evaluation that used it (for eviction)
    FfxFsr2Context ctx;
    void *scratch;
};
static fsr_ctx g_ctx[KEEP];
static uint64_t g_evals;
static double g_last_ms;

static void destroy_later(void *p) {   // after the GPU finished the submission that may still use it
    fsr_ctx *c = (fsr_ctx *)p;
    ffxFsr2ContextDestroy(&c->ctx);
    free(c->scratch); free(c);
}

static uint32_t fsr_flags(uint32_t ngx, int dynamic) {
    uint32_t f = 0;
    if (ngx & NGX_HDR) f |= FFX_FSR2_ENABLE_HIGH_DYNAMIC_RANGE;
    if (!(ngx & NGX_MV_LOWRES)) f |= FFX_FSR2_ENABLE_DISPLAY_RESOLUTION_MOTION_VECTORS;
    if (ngx & NGX_MV_JITTERED) f |= FFX_FSR2_ENABLE_MOTION_VECTORS_JITTER_CANCELLATION;
    if (ngx & NGX_DEPTH_INVERTED) f |= FFX_FSR2_ENABLE_DEPTH_INVERTED | FFX_FSR2_ENABLE_DEPTH_INFINITE;
    if (ngx & NGX_AUTO_EXPOSURE) f |= FFX_FSR2_ENABLE_AUTO_EXPOSURE;
    if (dynamic) f |= FFX_FSR2_ENABLE_DYNAMIC_RESOLUTION;
    return f;
}

static fsr_ctx *context_for(const vkfsr_in *in, const char **why, int *fresh) {
    uint32_t mw = in->color.w, mh = in->color.h;   // the textures' size: the largest input this network gets (dynamic resolution renders smaller into them)
    fsr_ctx *lru = NULL;
    for (int i = 0; i < KEEP; i++) {
        fsr_ctx *c = &g_ctx[i];
        if (c->live && c->ow == in->ow && c->oh == in->oh && c->mw == mw && c->mh == mh && c->flags == in->flags) { c->used = ++g_evals; return c; }
        if (!lru || !c->live || (lru->live && c->used < lru->used)) lru = c;
    }
    if (lru->live) {   // evict: its resources may be in the submission being recorded, so it goes once that one is done
        fsr_ctx *old = (fsr_ctx *)malloc(sizeof *old);
        if (!old) { *why = "out of memory"; return NULL; }
        memcpy(old, lru, sizeof *old); vks_post_fn(destroy_later, old);
        memset(lru, 0, sizeof *lru);
    }
    size_t n = ffxFsr2GetScratchMemorySizeVK(g_vk_pd());
    void *scratch = calloc(1, n);
    if (!scratch) { *why = "out of memory"; return NULL; }
    FfxFsr2ContextDescription d;
    memset(&d, 0, sizeof d);
    if (ffxFsr2GetInterfaceVK(&d.callbacks, scratch, n, g_vk_pd(), vkGetDeviceProcAddr) != FFX_OK) { free(scratch); *why = "no FSR 2 backend for this device"; return NULL; }
    d.device = ffxGetDeviceVK(g_vk_dev());
    d.maxRenderSize.width = mw; d.maxRenderSize.height = mh;
    d.displaySize.width = in->ow; d.displaySize.height = in->oh;
    d.flags = fsr_flags(in->flags, 1);   // dynamic: the input rectangle may be smaller than the textures (NVN2 reports a range of inputs)
    FfxErrorCode e = ffxFsr2ContextCreate(&lru->ctx, &d);
    if (e != FFX_OK) { free(scratch); *why = "FSR 2 context creation failed"; return NULL; }
    lru->live = 1; lru->ow = in->ow; lru->oh = in->oh; lru->mw = mw; lru->mh = mh; lru->flags = in->flags; lru->scratch = scratch; lru->used = ++g_evals;
    *fresh = 1;
    return lru;
}

static FfxResource res(fsr_ctx *c, const vkfsr_tex *t, const wchar_t *name, FfxResourceStates st) {
    if (!t->img) { FfxResource r; memset(&r, 0, sizeof r); return r; }
    return ffxGetTextureResourceVK(&c->ctx, t->img, t->view, t->w, t->h, t->fmt, name, st);
}

static double now_ms(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6; }

extern "C" int vkfsr_eval(VkCommandBuffer cb, const vkfsr_in *in, const char **why) {
    *why = NULL;
    if (!in->color.img || !in->depth.img || !in->motion.img || !in->out.img) { *why = "colour, depth, motion vectors and output are all needed"; return 0; }
    int fresh = 0;
    fsr_ctx *c = context_for(in, why, &fresh);
    if (!c) return 0;
    FfxFsr2DispatchDescription d;
    memset(&d, 0, sizeof d);
    d.commandList = ffxGetCommandListVK(cb);
    d.color = res(c, &in->color, L"FSR2_InputColor", FFX_RESOURCE_STATE_COMPUTE_READ);
    d.depth = res(c, &in->depth, L"FSR2_InputDepth", FFX_RESOURCE_STATE_COMPUTE_READ);
    d.motionVectors = res(c, &in->motion, L"FSR2_InputMotionVectors", FFX_RESOURCE_STATE_COMPUTE_READ);
    if (!(in->flags & NGX_AUTO_EXPOSURE)) d.exposure = res(c, &in->exposure, L"FSR2_InputExposure", FFX_RESOURCE_STATE_COMPUTE_READ);
    d.reactive = res(c, &in->reactive, L"FSR2_InputReactiveMap", FFX_RESOURCE_STATE_COMPUTE_READ);   // DLSS's bias-current-colour mask: the same 0..1 meaning
    d.output = res(c, &in->out, L"FSR2_OutputUpscaledColor", FFX_RESOURCE_STATE_UNORDERED_ACCESS);
    d.jitterOffset.x = in->jitter[0] * in->jitter_sign[0];
    d.jitterOffset.y = in->jitter[1] * in->jitter_sign[1];
    d.motionVectorScale.x = in->mv_scale[0];
    d.motionVectorScale.y = in->mv_scale[1];
    d.renderSize.width = in->iw; d.renderSize.height = in->ih;
    d.enableSharpening = (in->flags & NGX_SHARPEN) != 0; d.sharpness = 0.5f;
    double t = now_ms();
    d.frameTimeDelta = g_last_ms > 0 && t - g_last_ms < 1000 ? (float)(t - g_last_ms) : 16.7f;
    g_last_ms = t;
    d.preExposure = in->pre_exposure > 0 ? in->pre_exposure : 1.0f;
    d.reset = in->reset || fresh;
    d.cameraNear = in->cam_near; d.cameraFar = in->cam_far; d.cameraFovAngleVertical = in->cam_fov;
    d.viewSpaceToMetersFactor = 1.0f;
    FfxErrorCode e = ffxFsr2ContextDispatch(&c->ctx, &d);
    if (e != FFX_OK) { *why = "FSR 2 dispatch failed"; return 0; }
    return 1;
}
