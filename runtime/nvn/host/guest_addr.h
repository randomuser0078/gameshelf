/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the GNU Affero General Public License v3.0, see LICENSE.txt and NOTICE.txt.
   Forks and derived works have to keep the credit to SwitchRecomp by MZ Labs and the startup screen. */
/* a1 (2026-12-11): guest address <-> host pointer for the NVN layer. The game's memory sits at g_mem + its address; in the identity mode
   (renderer=vulkan today, plat_identity_early) g_mem is 0 and both are the identity, so that mode is unchanged. Rule: every value the game
   can see (a pointer it is given back, a GPU address) is the guest address in both modes; host pointers stay inside the layer. A guest
   NULL is a host NULL (the layer's NULL checks keep working); a missed conversion reads a low, unmapped address and crashes at once */
#ifndef NXRT_GUEST_ADDR_H
#define NXRT_GUEST_ADDR_H
#include <stdint.h>
extern uint8_t *g_mem;
static inline void *nxrt_g2h(uint64_t a) { return a ? (void *)(g_mem + a) : (void *)0; }
static inline uint64_t nxrt_h2g(const void *p) { return p ? (uint64_t)((const uint8_t *)p - g_mem) : 0; }
#endif
