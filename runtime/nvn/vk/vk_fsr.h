// vk_fsr.cpp: NVN2's DLSS on FSR 2, called by vk_replay.c (dlss_replay). C interface.
#pragma once
#include <stdint.h>
#include "vk_fn.h"

typedef struct { VkImage img; VkImageView view; VkFormat fmt; uint32_t w, h; } vkfsr_tex;   // img NULL: not given
typedef struct {
    vkfsr_tex color, depth, motion, exposure, reactive, out;   // inputs in SHADER_READ_ONLY_OPTIMAL, out in GENERAL (storage)
    uint32_t iw, ih;           // the input rectangle (at 0,0 of the inputs)
    uint32_t ow, oh;           // the output (the network's size; out is that size)
    uint32_t flags;            // NGX feature flags, as the game gave them
    float jitter[2], jitter_sign[2], mv_scale[2], pre_exposure, cam_near, cam_far, cam_fov;
    int reset;
} vkfsr_in;

int vkfsr_eval(VkCommandBuffer cb, const vkfsr_in *in, const char **why);   // 1: recorded; 0: not (why says), the caller copies instead
VkPhysicalDevice g_vk_pd(void);   // vk_replay.c: the device FSR 2 is made for
VkDevice g_vk_dev(void);
