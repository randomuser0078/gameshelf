# Debug switches

The runtime reads these environment variables. They are for testing, comparing and finding bugs; a player never needs
one. Set them in front of a game (`NXRT_VK_SHOT=600 ./Ocarina`) or in the game's `.env` file beside its program.

Made by `tools/switch_list.py` from the source; run it again after adding or removing a switch. 582 switches in all.

## Players and testers

| Switch | What it does |
|---|---|
| `SWR_DOCKED` | 1 = docked mode, 0 = handheld. Game Shelf sets it from the case's Display mode. |
| `SWR_NO_DIALOGS` | 1 = never open a message box (errors go only to the log). For hidden and scripted runs. |
| `NXRT_VK_DEVICE` | The graphics chip to use: vendor:device in hex (as `run-game` lists them), an index, or part of the name. |
| `NXRT_VK_SHOT` | Frame numbers (comma separated) to save as screenshots. |
| `NXRT_VK_SHOT_DIR` | Where NXRT_VK_SHOT writes its pictures. |
| `SWR_INPUT_REPLAY` | Play a recorded input file instead of live input (the checks use it). |
| `SWR_INPUT_REPLAY_EXIT` | 1 = quit when the replay ends. |

## Memory

| Switch | What it does |
|---|---|
| `SWR_IDMEM` | 1 = the old memory layout (the game's addresses are the PC's); the default since 0.1.7 is a base address. |
| `NXRT_VK_PLACE_DEFER_MB` | Memory pools of this size or more stay ordinary memory until the game asks for a graphics address in them. 0 = the old way. |
| `NXRT_VK_PLACED` | 0 = never share the game's memory pools with the graphics card (copy them), for comparisons. |

## Rollback switches for recent fixes (each restores the old way)

| Switch | What it does |
|---|---|
| `NXRT_VK_LOST_EXIT` | 0 = after a lost graphics card the game stays open (frozen) instead of closing with a message. |
| `NXRT_VK_MIRROR_CACHED` | 0 = read GPU results back from write-combined memory (the old, slow way). |
| `NXRT_VK_SPARSE_POKECHK` | 0 = turn off the re-read of sparse tiles the GPU painted while they loaded. |
| `NXRT_VK_SPARSE_REKEY` | 0 = see NXRT_VK_SPARSE_POKECHK. |
| `NXRT_VK_DLSS_FSR` | 0 = a plain scaled copy instead of FSR 2 where a game asks for DLSS. |
| `SWR_AUDIO_KEEP_DEBT` | 1 = keep rendering every bit of sound owed after a hitch (the old way). |
| `SWR_HID_DISCONNECT_OLD` | 1 = ignore a game disconnecting a controller (the old way). |
| `SWR_SIX_SIDES` | 0 = both Joy-Cons of a pair report the pair's one motion (the old way). |
| `SWR_JOY_SINGLE` | 0 = a lone Joy-Con is reported as a whole pair (the old way). |
| `SWR_PLAYERS_PROMPT` | 0 = no "the game asks for N players" page. |
| `SWR_BT_PAIR` | 0 = no controller pairing page in the pause menu. |

## Every switch

"Old renderer" = read only by the upstream OpenGL path, which none of the checked games uses. "Set by" = the tools or
Game Shelf set it for a game; changing those by hand can be undone at the next start.

| Switch | Read in | Set by | |
|---|---|---|---|
| `NXRT_AQ_FORCE` | `nvn/hle_nvn.c` | tools |  |
| `NXRT_AQ_PARK` | `nvn/hle_nvn.c` | tools |  |
| `NXRT_DIRTY_INDEX` | `nvn/gfx/nvn_dirty.c` | tools |  |
| `NXRT_EXIT_AT_PRESENT` | `nvn/hle_nvn.c` | tools |  |
| `NXRT_FRAME_DRAIN_US` | `patches.c` | tools |  |
| `NXRT_FRAME_STEP_MAX` | `patches.c` | tools |  |
| `NXRT_FRAME_STEP_STALL` | `patches.c` | tools |  |
| `NXRT_GFX` | `backend_win32.c`, `backend_x11.c`, `nvn/gfx/gfx_select.c` and 1 more | tools |  |
| `NXRT_OOT_STATE_LOG` | `patches.c` | tools |  |
| `NXRT_PIPELINES_ONLY` | `nvn/vk/gfx_vk.c`, `nvn/vk/vk_pipe.c`, `nvn_hook.c` | tools |  |
| `NXRT_RENDER_SCALE` | `patches.c` | tools |  |
| `NXRT_RESERVE_CORE` | `main.c`, `nvn/host/swr_cores.h` | tools |  |
| `NXRT_SHADERS` | `nvn/gfx/gfx_null.c` | tools |  |
| `NXRT_SHADER_BUILD` | `nvn/gfx/nxs_rt.c` | tools |  |
| `NXRT_SHADER_CACHE` | `nvn/gfx/nxs_rt.c`, `nvn_hook.c` | tools |  |
| `NXRT_SHADER_DUMP` | `nvn/gfx/nxs_rt.c` | tools |  |
| `NXRT_SHADER_JOBS` | `nvn/gfx/nxs_rt.c` | tools |  |
| `NXRT_SHADER_TOOL` | `nvn/gfx/nxs_rt.c`, `nvn_hook.c` | tools |  |
| `NXRT_TEX_LRT_CPU` | `nvn/hle_nvn.c` | tools |  |
| `NXRT_TEX_ORDER` | `main.c`, `nvn/gfx/nvn_texio.c` | tools |  |
| `NXRT_TEX_OWNER` | `nvn/hle_nvn.c` | tools |  |
| `NXRT_TEX_REWRITE` | `nvn/host/nvn_host.c` | tools |  |
| `NXRT_THREAD_PRIO` | `nvn/host/swr_sync.h` | tools |  |
| `NXRT_VK_A2C` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_ABSENT_W` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_AFTERMATH` | `nvn/vk/vk_aftermath.c` | tools |  |
| `NXRT_VK_AFTERMATH_LINES` | `nvn/vk/vk_aftermath.c` |  |  |
| `NXRT_VK_AFTERMATH_WAIT_S` | `nvn/vk/vk_dev.c` | tools |  |
| `NXRT_VK_APPEND_RESET` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_AQ_TRACE` | `nvn/hle_nvn.c` |  |  |
| `NXRT_VK_ASTC_CACHE` | `nvn/vk/vk_astc.cpp`, `nvn/vk/vk_tex.c` | tools |  |
| `NXRT_VK_ASTC_PACK` | `nvn/vk/vk_astc.cpp` | tools |  |
| `NXRT_VK_ASTC_PACK_DIR` | `nvn/vk/vk_astc.cpp`, `nvn_hook.c` | tools |  |
| `NXRT_VK_ASTC_PACK_MB` | `nvn/vk/vk_astc.cpp` | tools |  |
| `NXRT_VK_ASYNC_MIN` | `nvn/vk/vk_tex.c` | tools |  |
| `NXRT_VK_ASYNC_PIPE` | `nvn/vk/vk_pipe.c` | tools |  |
| `NXRT_VK_ASYNC_PIPE_THREADS` | `nvn/vk/vk_pipe.c` | tools |  |
| `NXRT_VK_ASYNC_PIPE_WAIT` | `nvn/vk/vk_pipe.c` | tools |  |
| `NXRT_VK_BALLAST_MB` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_BALLOT_FIX` | `nvn/vk/vk_shader.c` | tools | old renderer |
| `NXRT_VK_BARRIERS` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_BARRIER_SKIP_LINE` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_BATCH` | `nvn/vk/vk_submit.c` | tools |  |
| `NXRT_VK_BC1_COPY_FIX` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_BC1_FORCE` | `nvn/vk/vk_tex.c` |  |  |
| `NXRT_VK_BC1_OPAQUE` | `nvn/vk/vk_tex.c` |  |  |
| `NXRT_VK_BINDLOG` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_CACHE_DIR` | `nvn/vk/vk_astc.cpp`, `nvn/vk/vk_pcache.c`, `nvn_hook.c` | tools |  |
| `NXRT_VK_CALLTIME` | `nvn/vk/vk_calltime.c` | tools |  |
| `NXRT_VK_CALLTIME_SUBMIT_MS` | `nvn/vk/vk_calltime.c` | tools |  |
| `NXRT_VK_CAP_CHECK` | `nvn/vk/vk_shader.c` | tools | old renderer |
| `NXRT_VK_CAS_COHERENT` | `nvn/vk/vk_shader.c` | tools | old renderer |
| `NXRT_VK_CB_RELEASE` | `nvn/vk/vk_submit.c` | tools |  |
| `NXRT_VK_CHECKPOINTS` | `nvn/vk/vk_dev.c` | tools |  |
| `NXRT_VK_CMP_READS` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_COMPLETION_SLEEP` | `nvn/vk/vk_submit.c` | tools |  |
| `NXRT_VK_COPYLOG` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_COPY_READBACK` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_CPU_EFFECTS` | `nvn/vk/gfx_vk.c` | tools |  |
| `NXRT_VK_CS_BG_WORDS` | `nvn/vk/vk_pipe.c` | tools |  |
| `NXRT_VK_CS_INLINE` | `nvn/vk/vk_shader.c` | tools | old renderer |
| `NXRT_VK_CS_PREWARM_PCACHE` | `nvn/vk/vk_pipe.c` | tools |  |
| `NXRT_VK_CS_STANDIN_DECODE` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_CS_STANDIN_KEYS` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_CS_WAIT` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_CS_WAIT_FRAME_MS` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_CZ` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_CZ_FILL` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_DEAD_KEEP_MB` | `nvn/vk/vk_tex.c` | tools |  |
| `NXRT_VK_DEAD_MIN` | `nvn/vk/vk_tex.c` | tools |  |
| `NXRT_VK_DEAD_SWEEP` | `nvn/vk/vk_tex.c` | tools |  |
| `NXRT_VK_DEFER` | `nvn/vk/vk_defer.c` | tools |  |
| `NXRT_VK_DEFER_CMP` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_DEFER_RAW` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_DEFER_SYNC` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_DEFER_WAIT` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_DEVICE` | `nvn/vk/gfx_vk.c` | tools |  |
| `NXRT_VK_DEVICE_MB` | `nvn/vk/vk_dev.c` | tools |  |
| `NXRT_VK_DISPATCH_C0_GPU` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_DISPATCH_ORDER` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_DLSS_FSR` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_DLSS_JITTER_X` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_DLSS_JITTER_Y` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_DRAWLOG` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_DREF_CMP` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_DUMP_AT_S` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_DUMP_RAW` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_DYN_DEDUPE` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_E5_ATTACH` | `nvn/vk/vk_tex.c` | tools |  |
| `NXRT_VK_EQ_AS_LEQUAL` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_EVICT` | `nvn/vk/vk_tex.c` | tools |  |
| `NXRT_VK_FEEDBACK_LOOP` | `nvn/vk/vk_tex.c` | tools |  |
| `NXRT_VK_FETCH_BOUNDS` | `nvn/vk/vk_shader.c` | tools | old renderer |
| `NXRT_VK_FLIGHT` | `nvn/vk/vk_flight.c` |  |  |
| `NXRT_VK_FORMAT_SHARE` | `nvn/vk/vk_tex.c` | tools |  |
| `NXRT_VK_FULLSCREEN` | `nvn/vk/gfx_vk.c` | tools |  |
| `NXRT_VK_GE_WAVE32` | `nvn/vk/vk_dev.c` | tools |  |
| `NXRT_VK_GMEM_DIRECT` | `nvn/vk/vk_mem.c` |  |  |
| `NXRT_VK_GMEM_HINTS` | `nvn/vk/vk_mem.c` | tools |  |
| `NXRT_VK_GMEM_INCR` | `nvn/vk/vk_mem.c` | tools |  |
| `NXRT_VK_GMEM_INCR_CHECK` | `nvn/vk/vk_mem.c` | tools |  |
| `NXRT_VK_GMEM_ONCE` | `nvn/vk/vk_mem.c` | tools |  |
| `NXRT_VK_GMEM_PAGES` | `nvn/vk/vk_mem.c` | tools |  |
| `NXRT_VK_GPL` | `nvn/vk/vk_pipe.c` | tools |  |
| `NXRT_VK_GPL_AOT` | `nvn/vk/vk_pipe.c` | tools |  |
| `NXRT_VK_GPL_AOT_LIST` | `nvn/vk/vk_pipe.c` | tools |  |
| `NXRT_VK_GPL_LTO` | `nvn/vk/vk_pipe.c` | tools |  |
| `NXRT_VK_GPL_MESH` | `nvn/vk/vk_pipe.c` | tools |  |
| `NXRT_VK_GPL_ONLY` | `nvn/vk/vk_pipe.c` | tools |  |
| `NXRT_VK_GPL_PART_LOG` | `nvn/vk/vk_pipe.c` | tools |  |
| `NXRT_VK_GPL_STANDIN` | `nvn/vk/vk_pipe.c` | tools |  |
| `NXRT_VK_GPL_STANDIN_MW` | `nvn/vk/vk_pipe.c` | tools |  |
| `NXRT_VK_GPL_STANDIN_THREADS` | `nvn/vk/vk_pipe.c` | tools |  |
| `NXRT_VK_GS_PT_EMU` | `nvn/vk/vk_shader.c` | tools | old renderer |
| `NXRT_VK_GT_PRE` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_HEADLESS` | `nvn/vk/gfx_vk.c` | tools |  |
| `NXRT_VK_HIDE` | `nvn/vk/vk_ctl.c` | tools |  |
| `NXRT_VK_HIDE_HI` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_HIDE_LO` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_HILITE` | `nvn/vk/vk_shader.c` | tools | old renderer |
| `NXRT_VK_HOST_MB` | `nvn/vk/vk_dev.c` | tools |  |
| `NXRT_VK_HOT_GAP` | `nvn/vk/vk_mem.c` |  |  |
| `NXRT_VK_IMAGE_NOFLAG` | `nvn/vk/vk_tex.c` |  |  |
| `NXRT_VK_IMG_READBACK` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_LAZY_READAHEAD` | `nvn/gfx/nvn_dirty.c` | tools |  |
| `NXRT_VK_LAZY_WRITE_ONE` | `nvn/gfx/nvn_dirty.c` | tools |  |
| `NXRT_VK_LOAD_HOLD` | `nvn/vk/gfx_vk.c` |  |  |
| `NXRT_VK_LOAD_HOLD_MIN` | `nvn/vk/gfx_vk.c` |  |  |
| `NXRT_VK_LOAD_HOLD_MS` | `nvn/vk/gfx_vk.c` |  |  |
| `NXRT_VK_LOD_MAX` | `nvn/vk/vk_tex.c` |  |  |
| `NXRT_VK_LOGNEW` | `nvn/vk/vk_tex.c` | tools |  |
| `NXRT_VK_LOG_MESH_FIRST` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_LOG_RT` | `nvn/vk/vk_tex.c` | tools |  |
| `NXRT_VK_LOST_EXIT` | `nvn/vk/vk_dev.c` | tools |  |
| `NXRT_VK_LRT_VALUES` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_MANIFEST` | `nvn/vk/vk_pipe.c` | tools |  |
| `NXRT_VK_MAXRECONV` | `nvn/vk/vk_shader.c` | tools | old renderer |
| `NXRT_VK_MAX_BUFFER_MB` | `nvn/vk/vk_mem.c` | tools |  |
| `NXRT_VK_MDI_GPU` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_MEMREPORT` | `nvn/vk/vk_dev.c` | tools |  |
| `NXRT_VK_MESH_AHEAD` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_MIN_FEATURES` | `nvn/vk/vk_dev.c` | tools |  |
| `NXRT_VK_MIRROR_CACHED` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_NAN_GUARD` | `nvn/vk/vk_shader.c` | tools | old renderer |
| `NXRT_VK_NAN_MINMAX` | `nvn/vk/vk_shader.c` | tools | old renderer |
| `NXRT_VK_NDSR` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_NDSR_AA` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_NDVE` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_NOINLINE` | `nvn/vk/vk_shader.c` | tools | old renderer |
| `NXRT_VK_NOINLINE_STAGES` | `nvn/vk/vk_shader.c` | tools | old renderer |
| `NXRT_VK_NO_ALIAS` | `nvn/vk/vk_mem.c` | tools |  |
| `NXRT_VK_NO_EXT` | `nvn/vk/vk_dev.c` | tools |  |
| `NXRT_VK_NO_GS` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_NO_INVARIANT` | `nvn/vk/vk_shader.c` | tools | old renderer |
| `NXRT_VK_NO_MESH` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_NO_SPMIRROR` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_OCC_FORCE` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_OCC_LOG` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_OOB_FIX` | `nvn/vk/vk_shader.c` | tools | old renderer |
| `NXRT_VK_OOB_ONE` | `nvn/vk/vk_shader.c` | tools | old renderer |
| `NXRT_VK_OPAQUE_SCAN` | `nvn/vk/vk_tex.c` |  |  |
| `NXRT_VK_OVERLAP_INDEX` | `nvn/vk/vk_tex.c` | tools |  |
| `NXRT_VK_PAR` | `nvn/vk/vk_mem.c` |  |  |
| `NXRT_VK_PARK_FINISH` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_PARK_SPLIT` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_PAR_READ` | `nvn/vk/vk_tex.c` | tools |  |
| `NXRT_VK_PAR_READ_KB` | `nvn/vk/vk_tex.c` |  |  |
| `NXRT_VK_PASSDUMP` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_PASS_BARRIER` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_PCACHE_GAP_MS` | `nvn/vk/vk_pcache.c` | tools |  |
| `NXRT_VK_PCACHE_QUIET_MS` | `nvn/vk/vk_pcache.c` | tools |  |
| `NXRT_VK_PD_CBUF_SIZES` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_PD_CBUF_VS` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_PD_HASH` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_PENDING_DIRECT` | `nvn/vk/vk_mem.c` |  |  |
| `NXRT_VK_PENDING_MERGE` | `nvn/vk/vk_mem.c` |  |  |
| `NXRT_VK_PF_ALL` | `nvn/vk/vk_tex.c` | tools |  |
| `NXRT_VK_PF_FAST` | `nvn/vk/vk_tex.c` |  |  |
| `NXRT_VK_PF_HINT` | `nvn/vk/vk_tex.c` |  |  |
| `NXRT_VK_PF_LIN_MB` | `nvn/vk/vk_tex.c` |  |  |
| `NXRT_VK_PF_RETRY` | `nvn/vk/vk_tex.c` | tools |  |
| `NXRT_VK_PF_TAKE` | `nvn/vk/vk_astc.cpp` | tools |  |
| `NXRT_VK_PF_WHY_KEYS` | `nvn/vk/vk_tex.c` | tools |  |
| `NXRT_VK_PHASES` | `nvn/vk/vk_mem.c`, `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_PIPELINE_SEED` | `nvn/vk/vk_pipe.c`, `nvn_hook.c` | tools |  |
| `NXRT_VK_PIPE_SLOWLOG` | `nvn/vk/vk_pipe.c` | tools |  |
| `NXRT_VK_PIPE_STATS` | `nvn/vk/vk_dev.c`, `nvn/vk/vk_pipe.c` | tools |  |
| `NXRT_VK_PIPE_WAIT_NEW_TARGETS` | `nvn/vk/vk_pipe.c` | tools |  |
| `NXRT_VK_PLACED` | `nvn/vk/vk_mem.c` | tools |  |
| `NXRT_VK_PLACED_MIRROR` | `nvn/vk/vk_mem.c` | tools |  |
| `NXRT_VK_PLACED_SEEN` | `nvn/vk/vk_mem.c` |  |  |
| `NXRT_VK_PLACED_SPARSE` | `nvn/vk/vk_mem.c` | tools |  |
| `NXRT_VK_PLACED_VRAM` | `nvn/vk/vk_mem.c` | tools |  |
| `NXRT_VK_PLACED_VRAM_FLAGS` | `nvn/vk/vk_mem.c` |  |  |
| `NXRT_VK_PLACED_VRAM_MIN_KB` | `nvn/vk/vk_mem.c` |  |  |
| `NXRT_VK_PLACED_VRAM_SIZES` | `nvn/vk/vk_mem.c` | tools |  |
| `NXRT_VK_PLACE_DEFER_MB` | `nvn/vk/vk_mem.c` | tools |  |
| `NXRT_VK_PLAIN_NOCMP` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_PM_BAR_EACH` | `nvn/vk/vk_mem.c` |  |  |
| `NXRT_VK_PM_COMMIT_SYNC` | `nvn/vk/vk_mem.c` |  |  |
| `NXRT_VK_PM_FLAGS` | `nvn/vk/vk_mem.c` | tools |  |
| `NXRT_VK_PM_I0` | `nvn/vk/vk_mem.c` |  |  |
| `NXRT_VK_PM_I1` | `nvn/vk/vk_mem.c` |  |  |
| `NXRT_VK_PM_LAZY` | `nvn/vk/vk_mem.c` | tools |  |
| `NXRT_VK_PM_LAZY_MIN_KB` | `nvn/vk/vk_mem.c` | tools |  |
| `NXRT_VK_PM_MAX_KB` | `nvn/vk/vk_mem.c` |  |  |
| `NXRT_VK_PM_MERGE` | `nvn/vk/vk_mem.c` | tools |  |
| `NXRT_VK_PM_MIN_KB` | `nvn/vk/vk_mem.c` |  |  |
| `NXRT_VK_PM_VERIFY` | `nvn/vk/vk_mem.c` |  |  |
| `NXRT_VK_POOLS` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_POOL_CENSUS` | `nvn/vk/vk_mem.c` |  |  |
| `NXRT_VK_POOL_LOG2` | `nvn/vk/vk_shader.c` | tools | old renderer |
| `NXRT_VK_POS_INVARIANT` | `nvn/vk/vk_shader.c` | tools | old renderer |
| `NXRT_VK_PREFETCH_MB` | `nvn/vk/vk_astc.cpp` | tools |  |
| `NXRT_VK_PRESENT` | `nvn/vk/gfx_vk.c`, `nvn/vk/vk_present.c` | tools |  |
| `NXRT_VK_PRESENT_FINISH` | `nvn/vk/gfx_vk.c` |  |  |
| `NXRT_VK_PREWARM` | `nvn/vk/vk_pipe.c` | tools |  |
| `NXRT_VK_PREWARM_CS` | `nvn/vk/vk_pipe.c` | tools |  |
| `NXRT_VK_PREWARM_LEAN` | `nvn/vk/vk_pipe.c` | tools, Game Shelf |  |
| `NXRT_VK_PREWARM_MIN_FREE_MB` | `nvn/vk/vk_pipe.c` | tools |  |
| `NXRT_VK_PREWARM_THREADS` | `nvn/vk/vk_pipe.c`, `nvn_hook.c` | tools |  |
| `NXRT_VK_PRLOG` | `nvn/vk/gfx_vk.c`, `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_RC_FORCE` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_RC_GPU` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_RC_INFLIGHT` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_REFRESH_LEVELS` | `nvn/vk/vk_tex.c` |  |  |
| `NXRT_VK_REG_LOCK` | `nvn/vk/vk_tex.c` |  |  |
| `NXRT_VK_REPEAT` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_REP_GAPS` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_ROBUST` | `nvn/vk/vk_dev.c` | tools |  |
| `NXRT_VK_RP_AREA` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_RT_READBACK` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_RUMBLE_CURVE` | `backend_x11.c` |  |  |
| `NXRT_VK_RUMBLE_HIGH` | `backend_x11.c` |  |  |
| `NXRT_VK_RUMBLE_MIN_MS` | `backend_x11.c` |  |  |
| `NXRT_VK_RUMBLE_STRENGTH` | `backend_x11.c` |  |  |
| `NXRT_VK_SBUF_NULL` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_SCAN_PAGES` | `nvn/vk/vk_mem.c` | tools |  |
| `NXRT_VK_SET_REUSE` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_SG_PIN` | `nvn/vk/vk_pipe.c` | tools |  |
| `NXRT_VK_SHADER_WAIT_MS` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_SHARPNESS` | `nvn/vk/vk_present.c` | tools |  |
| `NXRT_VK_SHOT` | `nvn/vk/vk_shot.c` | tools |  |
| `NXRT_VK_SHOT_ASYNC` | `nvn/vk/vk_shot.c` | tools |  |
| `NXRT_VK_SHOT_DIR` | `nvn/vk/vk_shot.c` | tools |  |
| `NXRT_VK_SHOT_EVERY` | `nvn/vk/vk_shot.c` | tools |  |
| `NXRT_VK_SHOT_FILE` | `nvn/vk/vk_shot.c` | tools |  |
| `NXRT_VK_SHOT_WINDOW` | `nvn/vk/vk_shot.c` | tools |  |
| `NXRT_VK_SHOWN` | `nvn/vk/vk_present.c` |  |  |
| `NXRT_VK_SJ_THREADS` | `nvn/vk/vk_sparse.inc` |  |  |
| `NXRT_VK_SLOW_MS` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_SMALL_PACK` | `nvn/vk/vk_astc.cpp`, `nvn/vk/vk_tex.c` | tools |  |
| `NXRT_VK_SPARSE` | `nvn/vk/vk_dev.c` | tools |  |
| `NXRT_VK_SPARSE_GPU_WAIT` | `nvn/vk/vk_mem.c` | tools |  |
| `NXRT_VK_SPARSE_MB` | `nvn/vk/vk_sparse.inc` | tools |  |
| `NXRT_VK_SPARSE_POKECHK` | `nvn/vk/vk_sparse.inc` | tools |  |
| `NXRT_VK_SPARSE_REKEY` | `nvn/vk/vk_sparse.inc` | tools |  |
| `NXRT_VK_SPARSE_WCHECK` | `nvn/vk/vk_sparse.inc` |  |  |
| `NXRT_VK_SPLIT_MS` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_SPTOUCH` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_SPV_DIR` | `nvn/vk/vk_shader.c` | tools | old renderer |
| `NXRT_VK_SPV_DUMP` | `nvn/vk/vk_aftermath.c` | tools |  |
| `NXRT_VK_SP_OVERLAY` | `nvn/hle_nvn.c` | tools |  |
| `NXRT_VK_STAGE_RO` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_STAGE_RW` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_STAGE_RW_MIN` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_STAGE_RW_SHADERS` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_STAGING_MB` | `nvn/vk/vk_mem.c`, `nvn_hook.c` | tools |  |
| `NXRT_VK_SYNC` | `nvn/vk/gfx_vk.c` | tools |  |
| `NXRT_VK_SYNC_CHUNK` | `nvn/vk/vk_mem.c` |  |  |
| `NXRT_VK_TD_LEVEL` | `nvn/vk/vk_shot.c` |  |  |
| `NXRT_VK_TD_ON_TARGET` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_TD_PASSES` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_TD_RAW` | `nvn/vk/vk_replay.c`, `nvn/vk/vk_shot.c` | tools |  |
| `NXRT_VK_TD_VALUES` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_TEST_LOST` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_TEXDUMP` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_TEX_ARRAYS` | `nvn/vk/vk_shader.c` | tools | old renderer |
| `NXRT_VK_TEX_LIVE_MAP` | `nvn/vk/vk_tex.c` |  |  |
| `NXRT_VK_TEX_MEMO` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_TEX_NULL` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_TEX_NULL2` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_TEX_POOL_RULE` | `nvn/vk/vk_tex.c` | tools |  |
| `NXRT_VK_TEX_PREFETCH` | `nvn/vk/vk_tex.c` | tools |  |
| `NXRT_VK_TEX_TRIM` | `nvn/vk/vk_tex.c` | tools |  |
| `NXRT_VK_TILE_SKIP` | `nvn/vk/vk_sparse.inc` | tools |  |
| `NXRT_VK_TIMELINE` | `nvn/vk/vk_submit.c` |  |  |
| `NXRT_VK_TO_GPU` | `nvn/vk/vk_tex.c` | tools |  |
| `NXRT_VK_TWINLOG` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_TYPELOG` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_UBO_CLAMP` | `nvn/vk/vk_shader.c` | tools | old renderer |
| `NXRT_VK_UPLOAD_MB` | `nvn/vk/vk_mem.c` | tools |  |
| `NXRT_VK_UPSCALE` | `nvn/vk/vk_present.c` | tools |  |
| `NXRT_VK_UP_BARRIER` | `nvn/vk/vk_submit.c` |  |  |
| `NXRT_VK_UP_BATCH_FROM_MB` | `nvn/vk/vk_submit.c` |  |  |
| `NXRT_VK_UP_BATCH_MB` | `nvn/vk/vk_submit.c` |  |  |
| `NXRT_VK_USE_FAST` | `nvn/vk/vk_mem.c` |  |  |
| `NXRT_VK_USE_SEEN` | `nvn/vk/vk_mem.c` |  |  |
| `NXRT_VK_VALIDATION` | `nvn/vk/gfx_vk.c` | tools |  |
| `NXRT_VK_VOUT_DEFAULTS` | `nvn/vk/vk_shader.c` | tools | old renderer |
| `NXRT_VK_VREPACK` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_VS_NOTEX` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_WAIT_EVENT` | `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_WAIT_EVENT_MS` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_WATCH_MEM` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_WBLOG` | `nvn/vk/vk_mem.c`, `nvn/vk/vk_replay.c` |  |  |
| `NXRT_VK_WBLOG_REC` | `nvn/vk/vk_mem.c` |  |  |
| `NXRT_VK_WB_LAZY` | `nvn/vk/vk_mem.c` |  |  |
| `NXRT_VK_WB_LAZY_PAGE` | `nvn/vk/vk_mem.c` |  |  |
| `NXRT_VK_WB_NOACCESS` | `nvn/vk/vk_mem.c` |  |  |
| `NXRT_VK_WB_OFF` | `nvn/vk/vk_mem.c` |  |  |
| `NXRT_VK_WB_RING` | `nvn/vk/vk_mem.c` |  |  |
| `NXRT_VK_WB_SHADOW_SKIP` | `nvn/vk/vk_mem.c` | tools |  |
| `NXRT_VK_WB_WHOLE` | `nvn/vk/vk_mem.c` |  |  |
| `NXRT_VK_WINDOW` | `nvn/vk/gfx_vk.c` | tools |  |
| `NXRT_VK_WM_COMPONENTS` | `nvn/vk/vk_replay.c` | tools |  |
| `NXRT_VK_XFB` | `nvn/vk/vk_replay.c` |  |  |
| `SWR_2D_SLOW` | `gpu_engines.c` | tools | old renderer |
| `SWR_APPEARANCE` | `overlay.c` | tools, Game Shelf |  |
| `SWR_APPLET_ONE` | `kernel.c` | tools |  |
| `SWR_ASTC_BC` | `gpu_gl.c` | tools | old renderer |
| `SWR_ASTC_CPU` | `gpu_gl.c` | tools | old renderer |
| `SWR_ASTC_NATIVE` | `gpu_gl.c` | tools | old renderer |
| `SWR_ASTC_RGBA` | `gpu_gl.c` | tools | old renderer |
| `SWR_ASYNC_RT_FLUSH` | `gpu_gl.c` | tools | old renderer |
| `SWR_ASYNC_SUBMIT` | `nvn/hle_nvn.c` | tools |  |
| `SWR_ASYNC_VIDEO_FREE` | `vp9video.inc` | tools |  |
| `SWR_AUDIO_CAPTURE` | `audio.c` | tools |  |
| `SWR_AUDIO_EOS_RESET` | `audio.c` | tools |  |
| `SWR_AUDIO_FREE_RESETS` | `audio.c` | tools |  |
| `SWR_AUDIO_FX_METER` | `audio.c` | tools |  |
| `SWR_AUDIO_KEEP_DEBT` | `main.c` | tools |  |
| `SWR_AUDIO_LOG_STARTS` | `audio.c` | tools |  |
| `SWR_AUDIO_QUEUE_MS` | `audio.c` | tools |  |
| `SWR_AUDIO_QUEUE_OLD` | `audio.c` | tools |  |
| `SWR_AUDIO_REPEAT_REGION` | `audio.c` | tools |  |
| `SWR_AUDIO_SPLIT_FILTER` | `audio.c` | tools |  |
| `SWR_AUDIO_SPLIT_TRACE` | `audio.c` | tools |  |
| `SWR_AUDIO_VOICE_TRACE` | `audio.c` | tools |  |
| `SWR_AUDIO_ZERO_LOG` | `audio.c` | tools |  |
| `SWR_AV1` | `svc_ns2.c` | tools |  |
| `SWR_BT_PAIR` | `overlay.c` | tools |  |
| `SWR_CB3_LOG` | `gpu.c`, `gpu_3d.c`, `gpu_engines.c` and 1 more | tools | old renderer |
| `SWR_CONTROLLER_BACKGROUND` | `backend_win32.c` |  |  |
| `SWR_CONTROLLER_SELFTEST` | `backend_win32.c` | tools |  |
| `SWR_CONTROLLER_TRACE` | `backend_win32.c`, `controller_sony_win32.h`, `svc_hid.c` | tools |  |
| `SWR_CORE_PREEMPT` | `kernel.c` | tools |  |
| `SWR_CORE_SCHED` | `kernel.c` | tools |  |
| `SWR_CORE_SPIN_MS` | `kernel.c` | tools |  |
| `SWR_CPU_PRETEND_MISSING` | `entry.c` | tools |  |
| `SWR_CRASH_WAIT` | `plat.c` | tools |  |
| `SWR_CS_FULL_COPY` | `gpu_gl.c` | tools | old renderer |
| `SWR_CS_NO_GPUCOPY` | `gpu_gl.c` | tools | old renderer |
| `SWR_CS_SYNC` | `gpu_gl.c` | tools | old renderer |
| `SWR_CV_TRACE` | `kernel.c` | tools |  |
| `SWR_DECODE_THREADS` | `gpu_gl.c` | tools | old renderer |
| `SWR_DEPTH_REGS` | `gpu_gl.c` | tools | old renderer |
| `SWR_DMA_SLOW` | `gpu_engines.c` | tools | old renderer |
| `SWR_DOCKED` | `main.c` | tools, Game Shelf |  |
| `SWR_DRV_EXCL` | `gpu_gl.c` | tools | old renderer |
| `SWR_DUMPMEM` | `svc_ns2.c` | tools |  |
| `SWR_DUMPTEX` | `gpu_gl.c` | tools | old renderer |
| `SWR_DUMP_AMP` | `gpu_gl.c` | tools | old renderer |
| `SWR_DUMP_CS` | `gpu_gl.c` | tools | old renderer |
| `SWR_DUMP_SHADERS` | `gpu_gl.c` | tools | old renderer |
| `SWR_DUMP_TEX` | `gpu_gl.c` | tools | old renderer |
| `SWR_EVK_ASTC` | `edenvk/glue/edenvk_glue.cpp` |  | old renderer |
| `SWR_EVK_DUMP` | `edenvk/glue/edenvk_glue.cpp` |  | old renderer |
| `SWR_EVK_NO_NATIVE_ASTC` | `edenvk/src/video_core/vulkan_common/vulkan_device.h` |  | old renderer |
| `SWR_EVK_NO_NATIVE_BC` | `edenvk/src/video_core/vulkan_common/vulkan_device.h` |  | old renderer |
| `SWR_EVK_SHOT` | `edenvk/glue/edenvk_glue.cpp` |  | old renderer |
| `SWR_EVK_SHOT_FULL` | `edenvk/glue/edenvk_glue.cpp` |  | old renderer |
| `SWR_EVK_TWS0` | `edenvk/src/video_core/texture_cache/image_info.cpp` |  | old renderer |
| `SWR_FIND` | `svc_ns2.c` | tools |  |
| `SWR_FIRST_PLAY_NOTE` | `overlay.c` | tools |  |
| `SWR_FOCUS_TO_GAME` | `svc_core.c` | tools |  |
| `SWR_FONT_HEADER` | `main.c` | tools |  |
| `SWR_FRAME_CSV` | `kernel.c`, `nvn/vk/vk_perf.c` | tools |  |
| `SWR_FS_MISS_ALL` | `kernel.c` | tools |  |
| `SWR_FS_REQUEST` | `backend_x11.c` | tools |  |
| `SWR_GAME` | `overlay.c` | tools |  |
| `SWR_GBUF_RANGE_HI` | `shader.c` | tools | old renderer |
| `SWR_GOB_CLASSIC` | `gpu.h` | tools |  |
| `SWR_GPU` | `backend_win32.c`, `backend_x11.c`, `nvn_hook.c` and 1 more | tools |  |
| `SWR_GPU_ID` | `overlay.c` | tools |  |
| `SWR_GPU_PROF` | `gpu_gl.c` | tools | old renderer |
| `SWR_GYRO_DIR_ROWS` | `svc_hid.c` | tools |  |
| `SWR_GYRO_OLD` | `backend_x11.c`, `svc_hid.c` | tools |  |
| `SWR_HEAP8` | `main.c` | tools |  |
| `SWR_HID_DISCONNECT_OLD` | `svc_hid.c` | tools |  |
| `SWR_HID_STYLE_EVERY` | `svc_hid.c` | tools |  |
| `SWR_HOST_BT` | `plat.c` | tools |  |
| `SWR_HOST_PROF` | `nvn/host/nvn_host.c` | tools |  |
| `SWR_HOST_PROF_THREAD` | `nvn/host/nvn_host.c` | tools |  |
| `SWR_HYPR_MAX` | `backend_x11.c` | tools |  |
| `SWR_IDMEM` | `plat.c` | tools |  |
| `SWR_IMG_LEVEL_2D_ONLY` | `gpu_gl.c` | tools | old renderer |
| `SWR_IMU` | `svc_hid.c` | tools |  |
| `SWR_IMU_FAKE` | `backend_x11.c` | tools |  |
| `SWR_IMU_LOG` | `svc_hid.c` | tools |  |
| `SWR_IMU_PEEK` | `svc_hid.c` | tools |  |
| `SWR_INPUT_CLOCK` | `svc_hid.c` | tools |  |
| `SWR_INPUT_EXCLUSIVE` | `backend_win32.c` | tools |  |
| `SWR_INPUT_FILE` | `backend_win32.c` | tools |  |
| `SWR_INPUT_RECORD` | `svc_hid.c` | tools |  |
| `SWR_INPUT_REPLAY` | `kernel.c`, `svc_hid.c` | tools |  |
| `SWR_INPUT_REPLAY_EXIT` | `svc_hid.c` | tools |  |
| `SWR_INTERP_FN` | `kernel.c` | tools |  |
| `SWR_JOYDUAL_SIDES` | `svc_hid.c` | tools |  |
| `SWR_JOY_SINGLE` | `svc_hid.c` | tools |  |
| `SWR_LAYDBG` | `gpu_gl.c` | tools | old renderer |
| `SWR_LEVEL_COPY` | `gpu_gl.c` | tools | old renderer |
| `SWR_LOG_FILE` | `plat.c` | tools |  |
| `SWR_LOG_WRITETEXELS` | `nvn/hle_nvn.c` | tools |  |
| `SWR_LSFG_DUMP` | `lsfg.c` |  | old renderer |
| `SWR_LSFG_SHOT` | `gpu_gl.c` | tools | old renderer |
| `SWR_LUT_LINEAR` | `gpu_gl.c` | tools | old renderer |
| `SWR_MAP_LIMIT` | `kernel.c` | tools |  |
| `SWR_MEMORY_CAP_GB` | `nvn/vk/vk_dev.c` |  |  |
| `SWR_MEM_QUERY` | `nvn/host/swr_mem.h` | tools |  |
| `SWR_METH_AFTER` | `gpu.c`, `gpu_engines.c` | tools | old renderer |
| `SWR_METH_LOG` | `gpu.c`, `gpu_engines.c` | tools | old renderer |
| `SWR_METRICS` | `kernel.c` | tools |  |
| `SWR_MIPGEN_BLIT` | `gpu_gl.c` | tools | old renderer |
| `SWR_MME_TRACE` | `gpu_engines.c` | tools | old renderer |
| `SWR_MME_TRACE3D` | `gpu_engines.c` | tools | old renderer |
| `SWR_MME_VERIFY` | `gpu_engines.c` | tools | old renderer |
| `SWR_MOTION` | `backend_x11.c` | tools |  |
| `SWR_NO_AESNI` | `nsp.c` | tools |  |
| `SWR_NO_AMPERE_COMPUTE` | `gpu_engines.c` | tools | old renderer |
| `SWR_NO_ASYNC_VIDEO_FREE` | `vp9video.inc` | tools |  |
| `SWR_NO_CLEARMERGE` | `gpu_gl.c` | tools | old renderer |
| `SWR_NO_CLIPCONTROL` | `gpu_gl.c` | tools | old renderer |
| `SWR_NO_COMPUTE` | `gpu_gl.c` | tools | old renderer |
| `SWR_NO_CUBE_MIPGEN` | `gpu_gl.c` | tools | old renderer |
| `SWR_NO_DIALOGS` | `backend_win32.c`, `plat.c` | tools, Game Shelf |  |
| `SWR_NO_DRAW_WRITEBACK` | `gpu_gl.c` | tools | old renderer |
| `SWR_NO_DRIVER_CHECK` | `gpu_gl.c` | tools | old renderer |
| `SWR_NO_FD_FIX` | `kernel.c` | tools |  |
| `SWR_NO_FENCE_FIX` | `kernel.c` | tools |  |
| `SWR_NO_FINITE` | `shader.c` | tools | old renderer |
| `SWR_NO_GLQ` | `glq.c` | tools | old renderer |
| `SWR_NO_GLTHREAD` | `backend_x11.c` | tools |  |
| `SWR_NO_GPU_PROF` | `gpu_gl.c` | tools | old renderer |
| `SWR_NO_GPU_WATCH` | `gpu_gl.c` | tools | old renderer |
| `SWR_NO_HANDLE_FIX` | `gpu_gl.c` | tools | old renderer |
| `SWR_NO_HEAP_LOCK` | `kernel.c` | tools |  |
| `SWR_NO_HLE` | `kernel.c` | tools |  |
| `SWR_NO_IMG_LEVEL` | `gpu_gl.c` | tools | old renderer |
| `SWR_NO_LAZY` | `plat.c` |  |  |
| `SWR_NO_LOD_RT` | `gpu_gl.c` | tools | old renderer |
| `SWR_NO_LONG_SHADERS` | `gpu_gl.c` | tools | old renderer |
| `SWR_NO_LUT16` | `gpu_gl.c` | tools | old renderer |
| `SWR_NO_MESH` | `gpu_gl.c` | tools | old renderer |
| `SWR_NO_MME_MEMO` | `gpu_engines.c` | tools | old renderer |
| `SWR_NO_MULTIBIND` | `gpu_gl.c` | tools | old renderer |
| `SWR_NO_NXS_LIVE` | `nvn_hook.c` | tools |  |
| `SWR_NO_OPUS_MGR` | `svc_core.c` | tools |  |
| `SWR_NO_ORIGIN` | `gpu_gl.c` | tools | old renderer |
| `SWR_NO_PRECISE_VS` | `shader.c` | tools | old renderer |
| `SWR_NO_RTCROP` | `gpu_gl.c` | tools | old renderer |
| `SWR_NO_RTVOL` | `gpu_gl.c` | tools | old renderer |
| `SWR_NO_RT_ALIAS` | `gpu_gl.c` | tools | old renderer |
| `SWR_NO_RT_MIPS` | `gpu_gl.c` | tools | old renderer |
| `SWR_NO_RT_SNAPSHOT` | `gpu_gl.c` | tools | old renderer |
| `SWR_NO_RT_TRUST` | `gpu_gl.c` | tools | old renderer |
| `SWR_NO_SAMPLER` | `kernel.c` | tools |  |
| `SWR_NO_SAMPLE_CHECK` | `gpu_gl.c` | tools | old renderer |
| `SWR_NO_SEA_FIX` | `gpu_gl.c` | tools | old renderer |
| `SWR_NO_SEM_HOLD` | `gpu_gl.c` | tools | old renderer |
| `SWR_NO_SEP` | `gpu_gl.c` | tools | old renderer |
| `SWR_NO_SONY_HID` | `backend_win32.c` |  |  |
| `SWR_NO_SSBO_CACHE` | `gpu_gl.c` | tools | old renderer |
| `SWR_NO_TEXVIEW` | `gpu_gl.c` | tools | old renderer |
| `SWR_NO_TEX_MEMO` | `gpu_gl.c` | tools | old renderer |
| `SWR_NO_UBO_RING` | `gpu_gl.c` | tools | old renderer |
| `SWR_NO_VP9_FRAME_CACHE` | `vp9video.inc` | tools |  |
| `SWR_NO_VS_LAYER` | `gpu_gl.c` | tools | old renderer |
| `SWR_NO_VT` | `gpu_gl.c` | tools | old renderer |
| `SWR_NO_VT_LOD` | `gpu_gl.c` | tools | old renderer |
| `SWR_NO_XMON` | `main.c` | tools |  |
| `SWR_NS2_IMG_LAYERS` | `svc_ns2.c` | tools |  |
| `SWR_NS2_STRICT` | `svc_core.c`, `svc_ns2.c` | tools |  |
| `SWR_NVN_CALLS` | `nvn_hook.c` | tools |  |
| `SWR_NVN_CENSUS` | `nvn_hook.c` | tools |  |
| `SWR_NVN_DIAGNOSTIC_PREFIX` | `nvn_hook.c` | tools |  |
| `SWR_NVN_INTERVAL_BT` | `nvn/hle_nvn.c` |  |  |
| `SWR_NVN_STACKS` | `nvn_hook.c` | tools |  |
| `SWR_NXSHADER` | `nvn_hook.c` | tools |  |
| `SWR_NXS_LIVE` | `nvn/gfx/nxs_rt.c`, `nvn/vk/vk_replay.c` | tools |  |
| `SWR_OLD_RT_SWIZZLE` | `gpu_gl.c` | tools | old renderer |
| `SWR_OVL_SCRIPT` | `overlay.c` | tools |  |
| `SWR_PACE` | `nvn_glue.c` | tools |  |
| `SWR_PAD_BOTH` | `svc_hid.c` | tools |  |
| `SWR_PARK_MS` | `gpu.c` | tools | old renderer |
| `SWR_PEEK` | `svc_ns2.c` | tools |  |
| `SWR_PL2010_LAYOUT` | `main.c` | tools |  |
| `SWR_PLAYERS_PROMPT` | `kernel.c` | tools |  |
| `SWR_PROD_KEYS` | `nsp.c` | tools |  |
| `SWR_PYTHON` | `nvn_hook.c` | tools, Game Shelf |  |
| `SWR_QMD_LOG` | `gpu_engines.c` | tools | old renderer |
| `SWR_RDOC` | `nvn/vk/vk_ctl.c` | tools |  |
| `SWR_RDOC_PATH` | `nvn/vk/vk_ctl.c` | tools |  |
| `SWR_REC` | `backend_win32.c` |  |  |
| `SWR_REC_MP4_CLASICO` | `rec_win32.c` |  |  |
| `SWR_REC_RAW` | `rec_win32.c` | tools |  |
| `SWR_REPORT_BUTTON` | `backend_x11.c` | tools |  |
| `SWR_REPORT_CMD` | `report.c` | tools |  |
| `SWR_RES_TEST` | `gpu_gl.c` | tools | old renderer |
| `SWR_ROMFS_NSP` | `svc_fs.c` | tools |  |
| `SWR_ROMFS_NUP` | `svc_fs.c` | tools |  |
| `SWR_RTDBG` | `gpu_gl.c` | tools | old renderer |
| `SWR_SEMDBG` | `gpu.c` | tools | old renderer |
| `SWR_SEM_TIMEOUT_MS` | `gpu.c` | tools | old renderer |
| `SWR_SHADER_DYNSTACK` | `shader.c` | tools | old renderer |
| `SWR_SHADER_NOSTRUCT` | `shader.c` | tools | old renderer |
| `SWR_SHADER_PROC` | `gpu_gl.c` | tools | old renderer |
| `SWR_SHADER_SWITCH` | `shader.c` | tools | old renderer |
| `SWR_SHADER_THREADS` | `gpu_gl.c` | tools | old renderer |
| `SWR_SHARED_CB` | `gpu_gl.c` | tools | old renderer |
| `SWR_SHOT8_EVERY` | `gpu_gl.c` | tools | old renderer |
| `SWR_SHOT8_TEST` | `gpu_gl.c` | tools | old renderer |
| `SWR_SHOW_RT` | `gpu_gl.c` | tools | old renderer |
| `SWR_SHP_CRASH_TEST` | `shader_proc.c` |  | old renderer |
| `SWR_SIX_SIDES` | `svc_hid.c` | tools |  |
| `SWR_SM86_TRACE` | `sm86.c` | tools |  |
| `SWR_SNORM_FLOAT` | `gpu_gl.c` | tools | old renderer |
| `SWR_SOCKETS` | `svc_core.c` | tools |  |
| `SWR_SPARSE_MB` | `svc_ns2.c` | tools |  |
| `SWR_STALL_FREEZE_MS` | `main.c` | tools |  |
| `SWR_STPL_STUB` | `svc_core.c` | tools |  |
| `SWR_SYNC_READBACK` | `gpu_gl.c` | tools | old renderer |
| `SWR_SYNC_SHADERS` | `gpu_gl.c` | tools | old renderer |
| `SWR_TDUMP_AT` | `backend_x11.c` | tools |  |
| `SWR_TDUMP_EVERY` | `backend_x11.c` | tools |  |
| `SWR_TEST_PLAYERS` | `backend_x11.c` | tools |  |
| `SWR_TEXOFF_EMUL` | `gpu_gl.c` | tools | old renderer |
| `SWR_TEXT_PROMPT` | `kernel.c`, `plat.c` | tools |  |
| `SWR_TEX_BUDGET_MB` | `gpu_gl.c` | tools | old renderer |
| `SWR_TIC` | `gpu_gl.c` | tools | old renderer |
| `SWR_TICK_HZ` | `main.c` | tools |  |
| `SWR_TIMERSLACK_NS` | `plat.c` | tools |  |
| `SWR_TRACE` | `gpu_gl.c` | tools | old renderer |
| `SWR_TRACE_FN` | `kernel.c` | tools |  |
| `SWR_TRACE_FN_AFTER` | `kernel.c` | tools |  |
| `SWR_TRACE_FN_LR` | `kernel.c` | tools |  |
| `SWR_TRACE_FN_N` | `kernel.c` | tools |  |
| `SWR_TRACE_FN_RAW` | `kernel.c` | tools |  |
| `SWR_TRACE_FN_SP` | `kernel.c` | tools |  |
| `SWR_TRACE_FS` | `gpu_gl.c` | tools | old renderer |
| `SWR_TRACE_HID` | `kernel.c` | tools |  |
| `SWR_TRACE_HID_N` | `kernel.c` | tools |  |
| `SWR_TRACE_NVOS` | `kernel.c` | tools |  |
| `SWR_TRACE_OFF` | `gpu.c`, `gpu_engines.c`, `ipc.c` and 1 more | tools |  |
| `SWR_TRACE_VP9` | `host1x.c`, `vp9video.inc` | tools |  |
| `SWR_TRACE_VP9_DELAY_MS` | `vp9video.inc` | tools |  |
| `SWR_UNRES` | `kernel.c` | tools |  |
| `SWR_VB_BUDGET_MB` | `gpu_gl.c` | tools | old renderer |
| `SWR_VDEC_BLANK` | `svc_ns2.c` | tools |  |
| `SWR_VDEC_OLD_FLUSH` | `svc_ns2.c` | tools |  |
| `SWR_VDEC_WORKER` | `svc_ns2.c` | tools |  |
| `SWR_VI2_MAX_RES` | `svc_ns2.c` | tools |  |
| `SWR_VI2_SLOTS` | `svc_ns2.c` | tools |  |
| `SWR_VIC_FMT` | `host1x.c` | tools |  |
| `SWR_VK_MEMTRACE` | `nvn/vk/vk_memtrace.c` | tools |  |
| `SWR_VK_MEMTRACE_DUP` | `nvn/vk/vk_memtrace.c` | tools |  |
| `SWR_VK_MEMTRACE_MB` | `nvn/vk/vk_memtrace.c` | tools |  |
| `SWR_VK_MEMTRACE_PROBE` | `nvn/vk/vk_memtrace.c` | tools |  |
| `SWR_VK_MEMTRACE_SWAP` | `nvn/vk/vk_memtrace.c` | tools |  |
| `SWR_VP9_FRAME_CACHE` | `vp9video.inc` | tools |  |
| `SWR_VP9_JOB_CSV` | `vp9video.inc` | tools |  |
| `SWR_VP9_PIC_HASH` | `vp9video.inc` | tools |  |
| `SWR_VP9_THREADS` | `svc_ns2.c`, `vp9video.inc` | tools |  |
| `SWR_VT` | `main.c` | tools |  |
| `SWR_VT_SCALE` | `main.c` | tools |  |
| `SWR_VT_TEXELS_LOG2` | `gpu_gl.c` | tools | old renderer |
| `SWR_WAITPROF` | `kernel.c` | tools |  |
| `SWR_WARP_BARRIER` | `gpu_gl.c` | tools | old renderer |
| `SWR_WLOG_SNAP` | `nvn/host/nvn_host.c` | tools |  |
| `SWR_WLOG_STEP` | `nvn/host/nvn_host.c` | tools |  |
| `SWR_WW` | `backend_win32.c`, `plat.c` |  |  |
| `SWR_XMON` | `main.c` | tools |  |
