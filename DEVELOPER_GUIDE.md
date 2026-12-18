# Game Shelf developer guide

Game Shelf is a static recompiler for Switch and Switch 2 games: AArch64 code becomes C (the Python front end), gcc turns
that C into a native module, and a C runtime provides Horizon OS (kernel, IPC, services) and NVN, the console's graphics
API, on Vulkan. [How it works](docs/ARCHITECTURE.md) has the overview; this guide covers building, running from the
repository, testing a change, and how the code and text are written. Linux is the supported platform; the Windows build
is being finished.

Rules of the project:
- The version is in `runtime/version.h` and Game Shelf's `launcher/gameshelf.pro` (shown in Help, the pause menu and
  diagnostics). It goes up by one step after every full check (`tools/bump_version.py`), so each checked runtime has its
  own number. Player-facing changes go in `CHANGELOG.md`.
- New files keep the header `SwitchRecomp - Copyright 2026 MZ Labs` (AGPL v3 with NOTICE.txt). Code ported from
  GPL-3.0-compatible projects keeps its original copyright header and is named in NOTICE.txt.
- No game data, console keys or generated game code ever goes into the repository: the pre-commit hook refuses them
  (`git config core.hooksPath tools/hooks`, then `tools/content_guard.py --staged` runs on every commit).
- A fix is not done until it is explained by a mechanism (a log, a trace, a replay), not by trial and error.
- Players download nothing at run time. Everything a release needs is in the repository or pinned and checked by hash
  when the release is built (`tools/release/pins.json`).

---

## 1. What to install (Linux)

Arch names; use your distribution's equivalents.

```sh
sudo pacman -S --needed gcc python vulkan-headers vulkan-icd-loader glslang libx11 sdl2-compat \
    qt6-base qt6-declarative qt6-svg qt6-wayland libxkbcommon   # for Game Shelf
```

- `gcc`, `python`: the recompiler, the runtime and every game's code.
- `vulkan-headers`, `vulkan-icd-loader`, `glslang`: the NVN layer and its built-in shaders.
- `libx11`, `sdl2`: the window and audio.
- `qt6-base`, `qt6-declarative`, `qt6-svg`, `qt6-wayland`, `libxkbcommon` (qmake6): Game Shelf, built from
  `launcher/`.
- Optional: `mingw-w64-gcc` and `wine` for the Windows build, `gdb` and `renderdoc` for debugging.

The shader translator's program (`tools/nxshader/xlate_bin/dmsh_xlate`) is in the repository, built from the sources and
patch described in `tools/nxshader/xlate_bin/BUILD.txt`.

## 2. Building

From the repository:

```sh
python3 tools/build_nvn.py --linux --jobs 12          # the NVN layer -> build/nvn_lin/libnvn.a (only what changed)
python3 switchrecomp.py --build-runtime --target linux --backend x11 --cc gcc   # -> bin/runtime_linux_x11
```

A game's folder holds `<Name>` (a copy of the runtime), `<Name>_code.so` (the game's code), `<Name>_data/`, its settings
and its logs. That is the flat layout of a developer build; an installed Game Shelf keeps each game as
`Games/<name>/` with `Game/`, `Saves/`, `Settings/`, `Prepared graphics/`, `Screenshots/` and `Logs/`
(`tools/gamepaths.py` knows both). `run-game` starts the game with the runtime the folder holds. A new runtime goes into the game folders only
after it passed its check (section 4), with the old one kept beside it as `<Name>.<md5>-before-<change>` for a rollback.

Game Shelf (the launcher, in `launcher/`): `bin/build` (qmake6 + make), `bin/test`. The case pictures it needs are committed.

A release (maintainers: it needs the Ubuntu 22.04 build sandbox with the pinned Qt and SDL sources, which is not in the
repository): `python3 tools/release/make_release.py --pack <dir>` builds the release folder from committed sources only,
checks every program against the glibc floor (2.35), scans it with the content guard, and packs the AppImage and tar.gz
with their SHA256SUMS.

## 3. Running and adding games from the repository

```sh
python3 tools/addgame.py <package.nup|.nsp>           # the whole add, as Game Shelf runs it (--identify to only look)
tools/run-game <dir/Name> [auto|nvidia|amd|docked|handheld] [seconds]
python3 tools/setup_check.py                          # what Game Shelf's first-run check shows
```

A test run that nobody watches must not take the keyboard, the mouse or a controller from the person at the PC: run it
on a hidden output the way `tools/runtime_check.py` does (its default; `--visible` shows the window).

## 4. Checking a change

`tools/runtime_check.py` is the gate for every runtime change. It installs the runtime and the shader translator into a
sealed folder, plays each game hidden from a fixed save along a recorded route (the recipes, with their saves and input
recordings, live outside the repository because they hold game saves: `checks/recipes/<Name>/`), and compares frame rate,
GPU time, memory, sound and screenshots with that game's own baseline (`--gpu nvidia`, `--gpu amd`). A runtime goes into
the games only after it passed on every chip. Changes that can only affect a few games can be proven with a scoped check
(`--proof`) first, then ride the next full check together with other changes.

Other checks: the tests in `tests/` (`python3 -m pytest tests` for the Python ones), `tools/sanitize_check.py` (an
ASan/UBSan build of the runtime), and `runtime_check.py --code <folder>` for a recompiler change (the games' newly
generated code run with the installed runtime).

## 5. Diagnostics users send

**Copy diagnostics** in Game Shelf (or `tools/report.py --diagnostics <dir/Name>`) puts together, with the user's name and folders
taken out:

| Part | What to look for |
| --- | --- |
| The game's log | The first lines: runtime version, graphics chip, driver, memory mode. `vk:` lines about lost devices, pools that could not be shared, pipelines that failed. |
| The last run's verdict | How the game ended: quit, crash (with the faulting address and the guest function), a lost graphics card (with the NVIDIA Xid or the AMD reset), out of memory. |
| `threads.txt` | Written every 15 s: every guest thread's state. A game thread waiting on a mutex or event points to the stuck service. |
| Frame times | The frame-time record of the run. |

[Debug switches](docs/DEBUG_SWITCHES.md) lists the environment variables that change the runtime's behavior for a test,
including the rollback switch of every recent fix. Notes on the upstream OpenGL renderer, its F5 traces and its old open
bugs are in [docs/OLD_RENDERER.md](docs/OLD_RENDERER.md).

## 6. Known open problems

See [Known issues](docs/KNOWN_ISSUES.md). For developers in particular: Intel graphics is not supported (the NVN layer
has not been brought up on ANV), the first visit to a place still translates some shaders live, and the Windows build
(same runtime, `backend_win32.c`) is in testing.

---

## 7. How code, comments and text are written

Everything in the project should read like one person wrote it. New code that looks generated stands out right away
next to the old code, so match what is already there.

### 7.1 Code
- **Plain C (C99 with GNU extensions)** in the runtime and **Python 3** in the recompiler. No C++ except where a
  library needs it (`lsfg_spvc.cpp`, `bcn/`).
- **Dense layout, like the surrounding code.** Short functions on one line, several statements per line when they
  belong together, braces on the same line, no blank lines inside functions:
  ```c
  static u32 hkey(u64 gva){ return (u32)((gva>>8)^(gva>>20))&(TEXH-1); }
  if(!t || t->target!=GL_TEXTURE_2D) return 0;
  u32 lw=t->w>>l, lh=t->h>>l; if(!lw) lw=1; if(!lh) lh=1;
  ```
- **Types:** `u8 u16 u32 u64 i32 i64`. GL names are `GLuint`, `GLenum` and so on.
- **Names:** lowercase with underscores, short and specific (`tex_from_tic`, `bl_level_size`, `cs_cb_read`). Globals
  start with `g_`, counters for the stats with `st_`. Locals can be one or two letters when their use is obvious
  (`t` texture, `r` registers, `c` context, `w`/`h` sizes).
- **Logging:** `LOG(...)` for facts the user's log needs, limited with a static counter so it can't flood:
  ```c
  { static int said; if(said<4){ said++; LOG("gpu: compute readback in flight for 4 s, letting %d held fence write(s) go\n",n); } }
  ```
  Log lines start with the subsystem (`gpu:`, `audio:`, `nvdrv:`) and say what happened in plain words.
- **Switches:** a new behavior that could break something gets an `SWR_NO_...` environment switch to turn it off,
  read once into a static.
- **No new dependencies**, no new files for small things, no abstraction layers, no defensive checks for cases that
  can't happen, no dead code left behind. Change only what the fix needs.
- **Every new file** starts with the three-line MZ Labs header (copy it from any `runtime/*.c`).

### 7.2 Comments
- **Lowercase, short, in English**, written like notes from the person who debugged it. A comment says **why** the
  code does something, or what broke without it, usually naming the game:
  ```c
  /* reads past the bound size give 0 on hw. the ring had an older upload there: tomodachi's mii shaders read past
     a small bound buffer and got leftovers from other draws */
  /* glGen*: object names don't need the GL thread's answer right away. I grab 256 at a time, so making textures and
     buffers mid frame doesn't drain the queue every time */
  ```
- First person ("I", "we") is fine. Contractions are fine.
- **No comments that repeat the code** (`/* increment the counter */`), no section-by-section narration, no
  "Note:", "IMPORTANT:", "TODO: consider", no emoji, no banners other than the existing
  `/* ============================================================ name */` ones.
- **Don't describe history in the code** ("this was changed to...", "previously..."). Comments describe the code as
  it is. History goes in the commit message.
- **No bug IDs or chat references** ("as discussed", "per the user's request", "fix #3").

### 7.3 Changelog entries
`CHANGELOG.md` is written for players: one fact per entry, the symptom first and then what changed, naming the game
and the graphics chip where it matters ("Mario Kart World: the trackside grass no longer flickers"), in plain words
with no sales tone. An entry that only a developer can read belongs in the commit message.

---

## 8. Working method

1. Reproduce from the report's files: the Copy diagnostics text first, then the game's log.
2. Find the first wrong thing (first wrong draw, first stalled thread, first slow pass) and its inputs.
3. Prove the cause: a switch from `docs/DEBUG_SWITCHES.md`, a replay, or a trace comparison. Say what is proven and
   what is a guess.
4. Fix it in `runtime/`, build the runtime (section 2) and run the check (section 4). Add a `CHANGELOG.md` line when a
   player would notice the change.
