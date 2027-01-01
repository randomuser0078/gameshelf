# Game Shelf

Turn the Switch and Switch 2 games you own, dumped yourself from your own console, into native Linux games.

Game Shelf is a recompiler, not an emulator. A game's code is translated once, ahead of time, into C and compiled into a
real program for your PC; its graphics run on Vulkan through a native version of the console's graphics API. You get a
launcher, **Game Shelf**, that keeps your games as cases on a shelf: add a dump, wait for the build, press Play.

![Moving along the shelf, taking a game off it and opening its case](docs/images/shelf/browse.gif)

> [!IMPORTANT]
> No games, keys or firmware are included. Game Shelf is only for games you own and dumped yourself from your own console,
> with your own console's keys. Do not use it with copies of games you did not buy.
>
> Game Shelf is an independent project. It is not affiliated with, endorsed by or sponsored by Nintendo. Nintendo Switch
> and the names of the games are trademarks of their owners, used here only to say what the software works with.

## New in 0.1.27

- **Six looks.** The home screen and the in-game pause menu can wear one of six looks, each in Dark and Light Mode:
  Classic (the shelf of game cases, now polished), Layers, Dial, Clean, Cinema and Glass. See [Looks](#looks) below.
- **Switch 2 Joy-Cons.** Joy-Con 2 over Bluetooth, as a pair or one each, with motion, HD rumble and the real mouse
  sensor. New, and switched on per game: [Switch 2 Joy-Cons](docs/JOYCON2.md) says how.
- **A polished Classic.** The original look got a calmer home screen (last played line, a mirrored floor, a line of light
  under the case you point at), softer panels with button hints, and a tidier pause menu with level bars.
- **Update from inside Game Shelf.** Help → About → Check for updates: a newer release is downloaded, checked and put in
  place, and the version you had is kept beside it. Only when you press the button.
- **Skateboarding without a Joy-Con 2.** Switch Sports Resort's Skateboarding is played another way on other controllers,
  and the game now says how when the sport starts.

Everything else since the last release is in the [changelog](CHANGELOG.md).

## Games

These games are checked on every release, on an NVIDIA RTX 5080 Laptop GPU and on an AMD Radeon 890M (an integrated chip):

| Game | Tested as | NVIDIA RTX 5080 Laptop | AMD Radeon 890M |
|---|---|---|---|
| The Legend of Zelda: Ocarina of Time | Switch 2, .nup | 60 FPS | 60 FPS |
| Mario Kart World | Switch 2, .nup | 60 FPS | 60 FPS |
| Donkey Kong Bananza | Switch 2, .nup | 60 FPS | 60 FPS |
| Star Fox | Switch 2, .nup | 60 FPS | 60 FPS |
| Splatoon Raiders | Switch 2, .nup | 60 FPS | 60 FPS |
| Pokémon Legends: Z-A | Switch 2 Edition, .nup | 60 FPS | 60 FPS |
| Mario Tennis Fever | Switch 2, .nup | 60 FPS | 60 FPS |
| Nintendo Switch Sports Resort | Switch 2, .nup | 60 FPS | 37 FPS |

The numbers come from the automatic check of each release: [the full table](docs/COMPATIBILITY.md). "Tested as" is the
kind of dump each game was added from. All eight are Switch 2 games added from .nup files; reading .nsp files is covered
by the project's own tests, but no .nsp game and no original Switch game is part of the release check yet. Other games
may work, or may need fixes: every new game so far has found something.

## A look at it

| | |
|---|---|
| ![The shelf](docs/images/shelf/shelf.png) The shelf | ![An open case](docs/images/shelf/case.png) An open case: description, play time, display mode, Play |
| ![Add Game: your game files, read and listed](docs/images/shelf/add-game.png) Add Game: point it at your dumps and pick one; the build runs in the background | ![Pictures: cover, background and cartridge label](docs/images/shelf/pictures.png) Pictures, in an open case: add your own cover, background and cartridge label |
| ![Controls](docs/images/shelf/controls.png) Controls: every button and key can be changed, for all games or one | ![Controller tuning](docs/images/shelf/tuning.png) Controller tuning: dead zones, sensitivity and rumble, kept per controller |
| ![The live controller test](docs/images/shelf/live-test.png) The live test shows what a controller sends, with your tuning applied | ![Help](docs/images/shelf/help.png) Help, in tabs |
| ![Options](docs/images/shelf/options.png) Options | ![The shelf in Light Mode](docs/images/shelf/light-shelf.png) Light Mode |

![Help's tabs: Start here, Saves, Controllers, In a game, Problems, About](docs/images/shelf/help.gif)

\* **Placeholder images.** The covers and backgrounds in these pictures were drawn for this page and are marked
"placeholder image": no game art is included with Game Shelf. On your PC a game gets its cover and background from your
first play of it, or you choose your own under **Pictures** in the game's open case, and you can change them any time.

## Looks

Choose one in **Options → Settings → Look**. The home screen changes at once, with its own animation; the pause menu
follows from the next start of a game. Every look works with a mouse, a keyboard or a controller, in Dark and Light Mode.
Each clip shows the home screen, a game's own options and then that look's pause menu.

| | |
|---|---|
| ![Classic](docs/images/looks/classic.gif) **Classic**: game cases standing on a shelf. The default | ![Layers](docs/images/looks/layers.gif) **Layers**: every game a slanted strip of its own picture |
| ![Dial](docs/images/looks/dial.gif) **Dial**: a metal dial with the game in its lens | ![Clean](docs/images/looks/clean.gif) **Clean**: names on one side, the game on the other |
| ![Cinema](docs/images/looks/cinema.gif) **Cinema**: the game fills the screen, its name large at the bottom | ![Glass](docs/images/looks/glass.gif) **Glass**: the names on a pane of frosted glass |

## What you get

- **Native games.** Each game is its own Linux program, built on your PC from your dump (.nup or .nsp).
- **Game Shelf.** A launcher you can use with a mouse, a keyboard or a controller: covers, play time, earlier saves with
  export and import, per-game controls and settings, storage use and uninstall.
- **Controllers.** Switch Pro Controller and Joy-Cons (with motion, as a pair or one per player), Xbox, PlayStation and
  most others; up to four players; Bluetooth pairing from Game Shelf and from the pause menu. Switch 2 Joy-Cons too,
  with HD rumble and the mouse sensor, once switched on: see [Switch 2 Joy-Cons](docs/JOYCON2.md).
- **Six looks.** Classic, Layers, Dial, Clean, Cinema and Glass, for the home screen and the pause menu.
- **An in-game pause menu.** Volume, frame-rate limit, vsync, display mode, controls and rebinding, controller tuning,
  players, screenshots, restarting the game, an FPS counter and a performance view.
- **Cheats, if you want them.** An optional Cheats page in the pause menu for Ocarina of Time, Pokémon Legends: Z-A, Mario
  Kart World and Mario Tennis Fever: infinite health, magic and rupees, any item from a list, choosing which wild Pokémon
  appear (shiny if you like), unlocking characters, vehicles and courts, and more. Off until you switch it on; your save
  from before is kept. See [Cheats](docs/CHEATS.md).
- **Smooth after the first visit.** Graphics are prepared for your chip when a game is added; the first time you enter a
  new area it can still stutter briefly.
- **Offline.** Games can only reach your own PC (127.0.0.1); nothing is downloaded while you play. See [Security](SECURITY.md).
- **Updates when you ask.** Help → About → Check for updates fetches a newer release, checks it and switches to it, keeping
  the version you had. Game Shelf never looks by itself.

## Getting started

Read the [install guide](docs/INSTALL.md). In short: a 64-bit PC from about 2013 on, an NVIDIA or AMD graphics chip with
Vulkan 1.3, 16 GB of memory, a recent Linux (glibc 2.35 or newer) and `gcc`. Download the AppImage from the
[releases page](https://github.com/randomuser0078/gameshelf/releases), run it, follow the setup steps, add a game.

## Help and bug reports

Check the [known issues](docs/KNOWN_ISSUES.md), then open an [issue](https://github.com/randomuser0078/gameshelf/issues); [Contributing](CONTRIBUTING.md) says what
a good report holds. The launcher's source is in [`launcher/`](launcher/), under the MIT licence. The Discord named in `NOTICE.txt` is the
SwitchRecomp project's, not this one's.

Windows is not available yet; it will follow.

## Documentation

- [Install guide](docs/INSTALL.md)
- [Compatibility](docs/COMPATIBILITY.md) and [known issues](docs/KNOWN_ISSUES.md)
- [Cheats](docs/CHEATS.md)
- [Switch 2 Joy-Cons](docs/JOYCON2.md)
- [Removing Game Shelf](UNINSTALL.md) and [security notes](SECURITY.md)
- [How it works](docs/ARCHITECTURE.md)
- [Developer guide](DEVELOPER_GUIDE.md), [debug switches](docs/DEBUG_SWITCHES.md) and [contributing](CONTRIBUTING.md)
- [Changelog](CHANGELOG.md)

**Inherited files.** Game Shelf grew from SwitchRecomp and its Switch2RECOMP-turbo fork, and some of their documents are
kept for reference and credit: `README.txt`, `CHANGELOG.txt`, `REGRESSION.md` and the other pages in `docs/` (each is
marked at its top). They describe the upstream Windows command-line workflow and name installers and scripts that are
not part of this repository; none of it is needed or supported here. Game Shelf is installed from a release as the
[install guide](docs/INSTALL.md) says.

## Credits and license

**SwitchRecomp by MZ Labs. Copyright 2026 MZ Labs.** Game Shelf grew from it by way of the Switch2RECOMP-turbo fork by
[ChrisColeTech](https://github.com/ChrisColeTech); their credit is kept as their licenses ask. Game Shelf is maintained as
its own project.

The recompiler and the game runtime are distributed under the [GNU AGPL v3](LICENSE.txt) with the additional terms in
[NOTICE.txt](NOTICE.txt). The launcher in [`launcher/`](launcher/) is our own work under the [MIT licence](launcher/LICENSE).
Keep those notices, the MZ Labs credit, and the unchanged, readable SwitchRECOMP startup logo and copyright screen when you
distribute copies or modified builds. Components from other projects keep their own licenses: see
[third-party notices](docs/THIRD_PARTY.md) and [NOTICE.txt](NOTICE.txt).

Ideas and findings from many projects made this possible, among them nxnative (seedds), Eden and Eglantine, Ryujinx,
Lichii, Longshot, Mesa, and the other recompilation projects named in [NOTICE.txt](NOTICE.txt).
