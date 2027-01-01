# Installing Game Shelf on Linux

Game Shelf turns Switch and Switch 2 games you dumped yourself, from your own console, into programs that run natively on
your PC. This guide takes you from the download to your first game. It takes about ten minutes of your time, plus the
10 to 60 minutes a game takes to build (it builds on its own while you do something else).

No games, keys or firmware come with Game Shelf, and it downloads nothing while it runs, except its own update when you ask for it
(Help → About → Check for updates).

Windows is not available yet. It is being worked on and will follow.

## What your PC needs

| | Needed | Notes |
|---|---|---|
| **Processor** | 64-bit x86 with AVX2, FMA, F16C and POPCNT | Most processors from about 2013 on (Intel Haswell, AMD Excavator / Zen or newer). Game Shelf checks this at first start and says so plainly if it is too old. |
| **Graphics** | NVIDIA or AMD with Vulkan 1.3 | NVIDIA RTX 20 / GTX 16 or newer, or AMD Radeon RX 6000 or newer (also the Radeon 700M / 800M chips in recent laptops). Older chips without mesh shaders run the games but leave out some scenery (leaves, grass, effects); the first-run check tells you. **Intel graphics is not supported yet** (see [Known issues](KNOWN_ISSUES.md)). |
| **Graphics driver** | NVIDIA's own driver, or Mesa's RADV for AMD | Use a recent driver. The Vulkan loader (`libvulkan.so.1`) must be installed. |
| **Memory** | 16 GB | Choose **Save memory** in the first-run setup on a 16 GB PC. Ocarina of Time and Mario Kart World on a laptop with only an integrated chip need 24 GB, because that chip's video memory comes out of the same memory. |
| **Disk** | 20 GB free to add a game | A built game takes 5 to 25 GB, the largest over 60 GB. Use a Linux file system (ext4, btrfs, xfs…); FAT and exFAT drives can't hold games, and Game Shelf refuses them. |
| **Linux** | glibc 2.35 or newer | Ubuntu 22.04, Debian 12, Fedora 36 and anything newer. X11 and Wayland desktops both work; on Wayland the games run through XWayland, which every common desktop provides. |
| **Sound and controllers** | SDL2 (`libSDL2-2.0.so.0`) | Games use your system's SDL2 for sound and for controllers. Most desktops have it already; the first-run check offers to install it if not. |
| **C compiler** | `gcc` | Only for adding games: each game's code is compiled on your PC. The first-run check offers to install it with your distribution's package manager (it asks first). |

## Your game files

Dump the games from your own console. Game Shelf reads:

- **.nup** (Switch 2): no keys needed.
- **.nsp** (Switch and Switch 2): these are encrypted, so they need your console's keys (`prod.keys`, dumped
  from your own console). Start Game Shelf with the environment variable `SWR_PROD_KEYS` naming the file, for example
  `SWR_PROD_KEYS=~/prod.keys ./GameShelf-*.AppImage`; with the unpacked tar.gz you can instead put the file at
  `keys/prod.keys` inside the `recomp` folder. A package whose sections are not encrypted also needs the `hactool`
  program, which is not included (build it from its source, or install it if your distribution has it); set the
  environment variable `SWR_HACTOOL` if it is not on your PATH.

A .nsp that holds the game together with its update and DLC is read as one package. An update or DLC in a file of its own
can't be added through Game Shelf yet. Card images (.xci) are not read as a game yet: dump the game as .nsp.

## 1. Download and check

Each release on the [releases page](https://github.com/randomuser0078/gameshelf/releases) has two downloads with the same contents:

- `GameShelf-<date>-<id>-x86_64.AppImage`: one file you run as it is.
- `GameShelf-<date>-<id>-x86_64.tar.gz`: the same folder, to unpack wherever you like.

Check the download against the release's `SHA256SUMS`:

```sh
sha256sum -c SHA256SUMS --ignore-missing
```

## 2. Start it

**AppImage:**

```sh
chmod +x GameShelf-*-x86_64.AppImage
./GameShelf-*-x86_64.AppImage
```

The AppImage needs FUSE 3 (the `fusermount3` program, package `fuse3`), which Ubuntu, Debian, Fedora and most other
desktops install by default. It does not need the older `libfuse2` that many AppImages ask for. If it stops with
"No suitable fusermount binary found", install `fuse3`, or start it with `--appimage-extract-and-run`, or use the
tar.gz instead.

**tar.gz:**

```sh
tar xf GameShelf-*-x86_64.tar.gz
./GameShelf-*/gameshelf.sh
```

To have Game Shelf in your app launcher, add it there the way your desktop does for any program (most let you drag the
AppImage or `gameshelf.sh` onto the menu editor). Each game can get its own launcher entry later: **Add to app launcher**
in its case.

## 3. First-run setup

The first start shows a welcome page and then walks you through five short steps. Nothing is made or installed until you press Next or say yes.

1. **Game Shelf folder.** Where Game Shelf keeps everything: games, saves, screenshots, settings. The default is
   `~/Games/Game Shelf`. Pick a drive with room. Backing everything up later is copying this one folder.
2. **This PC.** A check of the processor, graphics chips, drivers, the compiler and free space. Red means games can't run
   until it is fixed; Game Shelf offers to install missing packages through your distribution's package manager and shows
   the exact command first.
3. **Memory.** **Load everything up front** (smoothest, needs more memory) or **Save memory** (about 2 to 3 GB less, the
   first visit to an area can pause half a second longer). The picture is the same either way. The one suggested for your
   PC is marked. You can change it later: **Options → Graphics → Memory use**.
4. **Game files.** The folder where you keep your dumps, so they are listed for you. Game Shelf only reads it. You can skip
   this and pick a single file later.
5. **Add a game.** Pick one to start building it.

## 4. Adding a game

Press **+ Add Game** at the end of the shelf (or pick one in the last setup step). Game Shelf:

1. reads the package and says what it is,
2. translates the game's code into C and compiles it for your PC,
3. starts the game once, briefly and quietly, to make sure it runs,
4. puts it on the shelf,
5. prepares its graphics (shaders, textures and pipelines for your graphics chip).

Building takes 10 to 60 minutes, depending on the game and your processor, and keeps going if you close Game Shelf. From
step 4 on the game can be played, but it is best to wait until **Getting ready** is done: before that, new places stutter
while their graphics are made. On a PC with little free memory Game Shelf compiles with fewer workers at once, which takes
longer but fits.

The first time you visit any place in a game it can still stutter briefly; a short note in the game says so. It is smooth
from then on.

## 5. Playing

Take a case off the shelf and press **Play** (the cartridge). The mouse, the keyboard and controllers all work; press
**?** or **F1** in Game Shelf for the shortcuts.

In a game, **Esc** or the controller's **Home** button opens the pause menu: settings, controls, controller tuning,
players, screenshots and quit. **F11** switches full screen.

Controllers: Switch Pro Controller, Joy-Cons (as a pair or one each, with motion), Xbox, PlayStation and most others that
Linux sees. Pair Bluetooth controllers with **+ Add controller** at the bottom left of the shelf.

## Updating

From 0.1.27 on: **Help → About → Check for updates**. If a newer version is out, **Update** downloads it, checks it against
its release and tries it; **Restart Game Shelf** then switches to it. The AppImage file or the release folder keeps its name
and place, so shortcuts keep working, and the version you had is kept beside it as `<name>.old-<version>` (rename it back to
undo; delete it when you are happy). Game Shelf never looks for updates by itself.

By hand, as before: download the new release and start it. Either way it uses the same Game Shelf folder, so your games and
saves stay. A game takes the new version at its next start; if its graphics need preparing again, Game Shelf does that in
the background.

## Removing it

See [Removing Game Shelf](../UNINSTALL.md). To remove one game, use **Options → Storage → Uninstall…**; it asks whether to keep
the saves.

## If something goes wrong

- [Known issues](KNOWN_ISSUES.md) lists what is known and what to do about it.
- When a game ends with an error, Game Shelf shows what happened and what to try. **Copy diagnostics** puts a report on the
  clipboard with your user name and folders taken out; paste it into a bug report, and name the Game Shelf and runtime
  versions from **Help**.
- **Help → Check this PC…** runs the first-run check again.
