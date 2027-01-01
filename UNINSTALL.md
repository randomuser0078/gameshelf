# Removing Game Shelf

Everything Game Shelf and its games write, so it can be removed completely. Nothing is written outside your home folder,
except the files of the Arch package (below) and the packages you chose to install from Setup.

Close Game Shelf and every game first.

To remove one game only, use **Options → Storage → Uninstall…** on its row: it asks whether to keep the game's saves.

## Keep your saves?

To keep one, use **Earlier saves → Export this save…** in the game's case first, or copy its save folder (below) somewhere
else. Saves you exported are wherever you put them (Documents by default) and are not removed by anything here.

## One folder (installs since version 0.1.10)

Everything is in the Game Shelf folder: **Options → Folders → Open Game Shelf folder** (default `~/Games/Game Shelf`).

| What | Where in that folder |
|---|---|
| A game: its program and code (`Game`), saves (`Saves/Current`, backups in `Saves/Earlier saves`), `Screenshots`, `Settings`, `Prepared graphics`, `Logs` | `Games/<the game's name>/` |
| The shelf: the list of games, your options and controls, covers and pictures you chose | `Shelf/` |
| Shader translators, Add Game's history, the list of graphics chips | `System/` |

Outside it there are only:

| What | Where |
|---|---|
| Per-game app launcher entries (**Add to app launcher** in a case) | `~/.local/share/applications/gameshelf-game-*.desktop` |
| Folder settings, only if you moved the folder or the games | `~/.config/switchrecomp/paths.env` |
| The games, only if you chose another games folder | **Options → Folders → Games folder** |
| Game Shelf itself | the release folder you unpacked, or the `.AppImage` file you downloaded; after an update from Help → About also the earlier version kept beside it, `<name>.old-<version>` |

Removing everything, with the defaults and the release folder unpacked at `~/GameShelf`:

```sh
rm -r ~/"Games/Game Shelf"                 # every game, its saves included: export the saves you want first
rm -f ~/.local/share/applications/gameshelf-game-*.desktop
rm -rf ~/.config/switchrecomp              # only if you made paths.env
rm -r ~/GameShelf                          # the release folder
```

### A second, separate install

A release folder that holds a file `separate-install` (beside `gameshelf.sh`) is a separate install: it uses only the folder that
file names, in the layout above, and never the folders of another Game Shelf on the same PC. Removing it is deleting that folder,
plus its launcher entries in `~/.local/share/applications` (`gameshelf-game-*.desktop` whose `X-GameShelf-Data` line names it).

## Separate folders (installs from before 0.1.10 that were not moved)

Each game's save is in its game folder, in `<Game>_data/save`, with backups beside it in `<Game>_data/save-snapshots`.

| What | Where | Size |
|---|---|---|
| The games: one folder each, with its program, code, saves, prepared graphics and screenshots | the games folder: **Options → Folders → Games folder** (default `~/Games/Game Shelf`) | from a few GB to over 100 GB a game: **Options → Storage** shows each |
| Shader translators the games were checked with (and check runs, on a developer's PC) | `translators/` (and `checks/`) inside the games folder | about 100 MB |
| The shelf: the list of games, your options and controls, covers and pictures you chose | `~/.local/share/gameshelf/` | a few MB |
| Game Shelf's own state: Add Game's last folder and history, the package list cache | `~/.local/state/gameshelf/` | under 1 MB |
| The list of graphics chips (asked again whenever a driver changes) | `~/.cache/gameshelf-recomp/` | under 1 MB |
| Per-game app launcher entries (**Add to app launcher** in a case) | `~/.local/share/applications/gameshelf-game-*.desktop` | tiny |
| Folder settings, only if you made this file | `~/.config/switchrecomp/paths.env` | tiny |
| Game Shelf itself | the release folder you unpacked, or the `.AppImage` file you downloaded | about 300 MB |

```sh
rm -r ~/"Games/Game Shelf"                 # every game, its saves included: export the saves you want first
rm -r ~/.local/share/gameshelf ~/.local/state/gameshelf ~/.cache/gameshelf-recomp
rm -f ~/.local/share/applications/gameshelf-game-*.desktop
rm -rf ~/.config/switchrecomp              # only if you made paths.env
rm -r ~/GameShelf                          # the release folder
```

`./gameshelf.sh --tool move_install.py plan` (from the unpacked tar.gz; `python3 tools/move_install.py plan` in a source
checkout) shows how such an install would move into the one folder, `move` does it and `undo`
takes it back. It copies the three small folders above and leaves the old ones in place: delete them once the moved
install has proven itself.

The game files you dumped from your console (`.nup`, `.nsp`) are yours and stay where you keep them; Game Shelf only
reads them.

If you installed the Arch package instead of a release folder, remove it with `sudo pacman -R gameshelf`
(`pacman -Ql gameshelf` lists its files: the program, its licence, icon, app launcher entry and pictures under `/usr`).

## Left on purpose

- Packages you installed from Setup's **Install** button (the Vulkan driver, a C compiler, desktop helpers) are ordinary system
  packages that other programs use too. Remove them with your distribution's package manager if you want.
- Your graphics driver keeps its own shader cache for every program (NVIDIA: `~/.cache/nvidia`, Mesa: `~/.cache/mesa_shader_cache`).
  It shrinks by itself; deleting it is safe.
