# Game Shelf

The launcher for the Game Shelf recompiler: it adds the Switch and Switch 2 games you dumped from your own console,
builds them into native Linux games, and keeps them as cases on a shelf. It is only for games you own; no games, keys or
firmware are included. Game Shelf is an independent project, not affiliated with or endorsed by Nintendo.

Players: get the release (AppImage or tar.gz) from the project's [releases](https://github.com/randomuser0078/gameshelf/releases) and read the
[install guide](https://github.com/randomuser0078/gameshelf/blob/main/docs/INSTALL.md). Bug reports go to its [issues](https://github.com/randomuser0078/gameshelf/issues).
This folder is the launcher's source: C++ and Qt Quick (Qt 6), under the MIT licence (`LICENSE` here), in the same repository
as the recompiler it runs.

## What it does

- A first-run setup, a welcome page and five steps: the Game Shelf folder, a check of the PC (processor, graphics, drivers, compiler,
  space) with an offer to install missing packages through the distribution's package manager, the memory mode, the
  folder of game files, the first game.
- **+ Add Game**: runs the recompiler's `tools/addgame.py` in the background and shows its steps; then prepares the
  game's graphics, and catches up on that later if Play interrupts it.
- Cases: Play, play time, display mode, earlier saves (with export and import), pictures (cover, background, label;
  made from the game's first play when there are none), per-game controls, an app launcher entry.
- Options: folders (and moving them), graphics, memory use, sounds, appearance, language, storage and uninstall.
- Controllers: a bar of connected controllers drawn by kind, Bluetooth pairing, a live controller test, button and key
  bindings, Joy-Con pairs or single Joy-Cons.
- Everything works with the mouse, the keyboard or a controller (the left stick moves a pointer, the right stick scrolls).

## Where things are kept

Everything is in the Game Shelf folder (default `~/Games/Game Shelf`): `Games/<name>/` per game, `Shelf/` for the list of
games (`games.json`), options, controls and chosen pictures, `System/` for shader translators and Add Game's history.
Installs older than 0.1.10 keep the list in `~/.local/share/gameshelf/games.json`; that still works.

Play runs the recompiler's `tools/run-game` for the game. The window steps aside while the game runs and returns when it
exits.

## Keys

| Key | Does |
| --- | --- |
| ← → | Move along the shelf |
| Enter | Take the game off the shelf, then play it |
| Esc | Put the game back, or close a panel; on the shelf, ask to exit Game Shelf |
| S | Earlier saves of the open game |
| P | Pictures of the open game |
| O | Options |
| C | Controls |
| F11 | Full screen on or off |
| ? or F1 | Help |
| Q | Quit |

## Build

Needs Qt 6 (qtbase, qtdeclarative, qtsvg) with qmake6, SDL 2, xkbcommon and a C++17 compiler.

```sh
bin/build      # build/gameshelf  (--windowed to start in a window)
bin/test
bin/install    # Arch: builds the package and installs it with pacman (asks for your password)
```

The release build (with Qt bundled) is made by the recompiler's `tools/release/make_release.py`.

The pictures in `src/generated/` (the case plastic and its layout) are committed. They were rendered in Blender by
`bin/render-room` (`tools/scene.py`, `tools/case-skin.py`); a re-render needs a paid asset kit (the Stylized Home Interior
Kit) that is not in this repository, so leave them as they are unless you have it.

Interface sounds are made by `tools/make-sounds.py`. The repository's pre-commit hook (`git config core.hooksPath tools/hooks`, at the repository's top) runs
`tools/content_guard.py`, which refuses commits with game art or game data.

## Licence

MIT (`LICENSE`). Qt is used under the LGPL-3.0 and SDL under the zlib licence; the release carries their notices.
