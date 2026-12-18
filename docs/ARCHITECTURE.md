# How Game Shelf works

This is an overview for people who want to read or change the code. Players need none of it: see the
[install guide](INSTALL.md).

A Switch game is two things: its **code** (AArch64 machine code in the package's ExeFS: `main` and its libraries) and its
**data** (models, textures, sounds, movies in the RomFS). Game Shelf translates the code once into a native program for
your PC. The data is never converted as a whole; the game reads it from its original package, and the runtime converts
what it needs (shaders, textures) the first time, or ahead of time while the game is added.

```
 your dump (.nup/.nsp)
        │
        ▼
 ┌─────────────┐  AArch64 → C   ┌─────────┐   C → native   ┌───────────────────────────────┐
 │ recompiler  │ ─────────────▶ │  gcc    │ ─────────────▶ │ <Name>_code.so (the game)     │
 │ (Python)    │                └─────────┘                │  + the runtime (one program)  │
 └─────────────┘                                           └───────────────┬───────────────┘
                                                                           │ system calls, NVN calls
                                                                           ▼
                                     ┌──────────────────────────────────────────────────────┐
                                     │ runtime: Horizon kernel + services, audio, input,     │
                                     │ the NVN layer on Vulkan, overlay and pause menu        │
                                     └──────────────────────────────────────────────────────┘
```

## The parts

| Part | Where | What it does |
|---|---|---|
| Recompiler | `switchrecomp.py`, `a64.py`, `codegen.py`, `brt.py`, `nxloader.py`, `nup.py`, `nsp.py`, `nca.py` | Reads the package, loads the NSO modules, decodes AArch64 (`a64.py`) and writes C (`codegen.py`), one function per guest function, then compiles it with gcc into the game's code module. |
| Game profiles | `profiles/<title id>/game.tsv`, `run.env` | Per-game facts the recompiler and runtime need: code patches at known sites, settings a game must have (Sports Resort must run docked). |
| Runtime | `runtime/` (C) | The program a game runs in. Horizon OS: the kernel and its system calls (`kernel.c`, `svc_*.c`), IPC and the system services (`ipc.c`: file system, input, display, account, audio, network on 127.0.0.1 only). Audio mixing (`audio.c`), movies (VP9, AV1, H.264), input and controllers, the window (`backend_x11.c`), the overlay and pause menu (`overlay.c`). |
| NVN layer | `runtime/nvn/` | Switch games draw through NVN, the console's graphics API. The runtime stands at the point where the game looks NVN up (`runtime/nvn_hook.c`) and hands it its own implementation: `hle_nvn.c` records the game's commands (from nxnative's design), `vk/` plays them back on Vulkan (`vk_mem.c` memory pools, `vk_tex.c` textures, `vk_pipe.c` pipelines, `vk_submit.c` submissions, `vk_present.c` the picture). The game's memory pools are shared with the graphics card where the driver allows it, and CPU writes are tracked page by page (`gfx/nvn_dirty.c`). |
| Shader translator | `tools/nxshader/` + `xlate_bin` | Turns the console's compiled shaders into SPIR-V for Vulkan. It runs ahead of time (Add Game translates every shader a game ships) and live (one the game builds at run time). Each version is **sealed** by content hash and paired with the runtime it was checked with (`tools/translator.py`), so a game always runs the translator its runtime passed with. |
| Textures | `tools/texprep`, `runtime/astc.c`, `runtime/bcn/` | The console's ASTC textures are converted ahead of time into a pack the runtime reads, so a new area doesn't stall on texture decoding. |
| Old renderer | `runtime/gpu*.c`, `shader.c`, `glq*.c`, `edenvk/` | The upstream path that emulates the console GPU's command stream on OpenGL. None of the checked games uses it; it is kept while its future is decided. |
| Tools | `tools/` | Add Game (`addgame.py`), preparing a game's graphics (`prepare_game.py`, `pipeline_seed.py`), launching (`run-game`, `prelaunch.py`), the automatic check (`runtime_check.py`), reports and diagnostics (`report.py`), the setup check (`setup_check.py`), storage and uninstall (`storage.py`), folder moves (`move_root.py`), the content guard (`content_guard.py`), the release builder (`release/`). |
| Game Shelf | `launcher/` | The launcher (C++ and Qt Quick). It runs the tools above as background jobs and starts games through `run-game`. |

## From a dump to a playable game

`tools/addgame.py` does the whole add, step by step, and reports each step to Game Shelf:

1. **Identify.** The title id comes from the package's NPDM; the name and settings from the game's profile.
2. **Build.** The recompiler writes the game's C code and gcc compiles it into `<Name>_code.so`. This is the long step
   (most of the 10 to 60 minutes). The number of compile workers follows the free memory.
3. **Test run.** The game starts once, hidden and muted. Some games unpack code at run time; the runtime saves it, and the
   build runs again with that code compiled in.
4. **Shelf.** The game is put on Game Shelf's list. From here it can be played.
5. **Prepare.** Every shader the game ships is translated, its textures are converted, and graphics pipelines are built
   for the PC's graphics chip (a short hidden run of the game that builds them from a per-game list). Game Shelf shows
   this as Getting ready; Play stops it, and Game Shelf finishes it later in the background.

## When a game runs

`run-game` picks the graphics chip, applies the game's settings, makes a snapshot of the save (Earlier saves), points the
game at its translator and starts it under a memory watchdog. The runtime then:

- loads the game's code module and its data from the original package (read in place, never unpacked),
- runs the game's threads as real threads; system calls go to the runtime's kernel and services,
- receives the game's NVN calls, records them, and turns each submission into Vulkan command buffers on its own thread,
- presents the game's picture with the overlay on top (FPS counter, notes, pause menu),
- writes a log, a frame-time record and, after a crash or a lost graphics card, a report Game Shelf turns into advice.

## Checking a change

Every runtime change is checked on all games before it is installed: `tools/runtime_check.py` plays each game hidden from a
fixed save along a recorded route, measures frame rate, GPU time, memory and sound, takes screenshots, and compares them
with that game's own earlier numbers, on each graphics chip. A change that passes gets the next version number
(`tools/bump_version.py`). The [compatibility table](COMPATIBILITY.md) is made from these checks (`tools/compat_table.py`).

## Where to read more

- [Developer guide](../DEVELOPER_GUIDE.md): building, running from the repository, diagnostics, the rules for changes.
- [Debug switches](DEBUG_SWITCHES.md): the settings that change how the runtime behaves, for tests.
- [Security notes](../SECURITY.md): what games can and cannot reach.
