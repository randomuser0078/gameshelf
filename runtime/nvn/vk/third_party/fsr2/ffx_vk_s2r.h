/* s2r (2026-12-01): force-included into vk/ffx_fsr2_vk.cpp only (tools/build_nvn.py). The runtime loads Vulkan itself (vk_fn.c: VK_NO_PROTOTYPES,
   every entry point a function pointer of the usual name), so AMD's backend must call through those pointers, not link vk* symbols. */
#pragma once
extern "C" {
#include "vk_fn.h"
}
