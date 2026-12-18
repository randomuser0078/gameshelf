/* The keys of nxnative's game profile the graphics layer reads. Per title they come from the game profile
   (<game>_data/game.tsv, runtime/profile.c; profiles/<title id>/game.tsv in the repository), read in nvn_host.c. */
#pragma once
/* app_pool: the application pool; a virtual pool larger than it is sparse. Default the Switch 2's 9 GB */
unsigned long long dm_game_app_pool(void);
#define DM_GAME_APP_POOL dm_game_app_pool()
#define DM_GAME_RENDER_COND 1
/* tex_flush_upload / tex_dirty_upload (nxnative's profile keys): the CPU writes a texture's storage after creating it for GPU use, and the texture is read again at the
   flush that covers it (and, dirty: when its pages were written). On for the titles nxnative's profiles turn it on for (nvn_host.c dm_game_tex_rewrite): Ocarina of Time
   and Tears of the Kingdom write their terrain's height, blend and hole maps this way. NXRT_TEX_REWRITE=0/1 overrides */
int dm_game_tex_rewrite(void);
/* feedback_loop (ours, 2026-12-15): draws of this title sample a colour target of their own pass and need what they read to be what the pass wrote (Mario Tennis
   Fever's tiled lighting). Per title because each such pass costs a decompress of its target on AMD: on for every game it took 3 to 15% more GPU time on the 890M
   (full check of ae2e101c). vk_tex.c vkt_loop_usage; NXRT_VK_FEEDBACK_LOOP=0/1 overrides */
int dm_game_feedback_loop(void);
#define DM_GAME_TEX_FLUSH_UPLOAD dm_game_tex_rewrite()
#define DM_GAME_TEX_DIRTY_UPLOAD dm_game_tex_rewrite()
