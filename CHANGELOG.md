# Game Shelf changelog

What changed for players in each version. The version is shown in Game Shelf's Help, at the bottom of the pause menu,
and in Copy diagnostics: please name it in a bug report. (CHANGELOG.txt is the developer log of the SwitchRecomp base
this project grew from.)

## 0.1.27 (2027-01-01)

- Classic, the shelf of game cases, has been polished. Home screen: the game's name is calmer, with a line saying when it was last
  played; the cases mirror faintly in the floor and the red line lights up under the case you point at; Add Game is an empty place
  on the shelf; the time and the button hints are on screen. Options, Help and the other panels come up softly over a darker
  shelf, fade where they scroll, and say at the foot what the buttons do. Pause menu: the red line lights the card, button hints
  are round, and volume, sensitivity and the other number rows show a level.
- Switch Sports Resort, Skateboarding: the sport is made for the Switch 2 Joy-Con's mouse sensor. Without one it is played another
  way, and a page now says how when the sport starts (pull the right stick down to push off, hold R to jump, tilt to turn, hold ZR
  to brake), in the look you chose. Okay closes it; Don't remind me again keeps it away for good.
- Game Shelf can update itself: Help > About > Check for updates. It asks the release page only when you press the button; Update
  downloads the new release, checks it against the release's SHA256SUMS and tries it, and Restart Game Shelf switches to it. The
  AppImage or the release folder keeps its name; the version you had is kept beside it as <name>.old-<version>. Games, saves and
  settings are not touched. A developer's build is left alone.
- Switch 2 Joy-Cons over Bluetooth (0.1.23) have their own page: docs/JOYCON2.md says how to switch them on.
- The first public release since 0.1.20: it brings everything listed under 0.1.21 to 0.1.26 below, among it five new looks for the
  home screen and the pause menu (Layers, Dial, Clean, Cinema, Glass).

## 0.1.26 (2026-12-31)

- Two more looks, in Options > Settings > Look: Cinema (the game fills the screen, its name large at the bottom) and Glass (the names on
  a pane of frosted glass; in a game, the pause menu's pane blurs the picture behind it). Both work in Dark and Light Mode.
- Options, Help and the other panels wear the chosen look, and Add controller is easier to find on the looks' home screens.
- In a look, words on a light game colour are black where white would be hard to read.

## 0.1.25 (2026-12-30)

- Three more looks for the home screen and the pause menu, in Options > Settings > Look: Layers (every game a slanted strip of its own
  picture), Dial (a metal dial with the game in its lens) and Clean (names on one side, the game on the other). Each works in Dark and
  Light Mode. Classic, the shelf of game cases, stays the default. A look arrives with its own animation, and the pause menu follows
  from the next start of a game; the look cannot be changed while a game is running.

## 0.1.24 (2026-12-30)

- NVIDIA graphics cards: a game could crash about 4 seconds after it started, roughly one start in nine (seen in Star Fox and in
  Ocarina of Time). The cause is a timing fault in NVIDIA's driver when the picture output is set up a second time; Game Shelf now
  prepares the driver at the start so that it cannot happen. NXRT_VK_SC_GUARD=0 switches this off.
- The log says what asked for the picture output to be set up again.

## 0.1.23 (2026-12-30)

- Under test, off by default (SWR_JOY2_BLE=1 in a game's .env file): Switch 2 Joy-Cons over Bluetooth, in games and on the home
  screen, as a pair or one each, with motion, HD rumble (each Joy-Con its own side) and the real mouse sensor. Combine Joy-Cons and
  Separate Joy-Cons work as for Switch 1 Joy-Cons, and a mode that takes pairs only asks to combine them. Hold Sync on each the first
  time; with SWR_JOY2_BOND=1 it is then paired with this PC, and a press of a button connects it from then on. The PC's Bluetooth
  timing must be set first (docs to come).
- The check tool (tools/runtime_check.py) now fails a run whose picture stood still, or whose recorded input came late.

## 0.1.22 (2026-12-30)

- Under test, off by default (SWR_SAVE_TX=1 in a game's .env file): a game that dies in the middle of saving finds its last whole
  save at the next start instead of a mix of two.

## 0.1.21 (2026-12-30)

- Switch Sports Resort: Swap Body Type > Mii no longer crashes. Create adds a stock Mii, kept with the save. There is no Mii
  editor, and Mii heads are not drawn (they are the console's own files).
- Sound: loud moments are turned down smoothly instead of being cut off, and the reverb of 5.1 mixes is right.
- The button that closes the pause menu no longer reaches the game for players 2 to 4 or a Joy-Con on its own.
- A moment without graphics memory no longer freezes the game for good.

## 0.1.20 (2026-12-29)

- Cheats are now part of Game Shelf: an optional Cheats page in the pause menu for Ocarina of Time, Pokémon Legends: Z-A,
  Mario Kart World and Mario Tennis Fever. Off until `cheats=1` is put in a game's settings file; the save from before
  the first cheat is kept as the No-cheats snapshot. What each game has and how to switch it on: docs/CHEATS.md.
- The first public release since 0.1.15: it brings everything listed under 0.1.16 to 0.1.19 below.
- Full check of runtime 56f59b42 (2026-12-29): NVIDIA 7 of 8 pass, Pokémon Legends: Z-A a GPU-time warning (3.38 ms
  against 1.67, 60 FPS, cause open); AMD 8 of 8.

## 0.1.19 (2026-12-29)

- Switch Sports Resort: Skateboarding no longer asks to reconnect Switch 2 Joy-Cons. It is played by sliding a Joy-Con 2
  like a mouse: here the right stick (pull it back to push) or the captured PC mouse slides it, holding R lifts it (jump),
  tilting the controller steers and ZR brakes.
- Pause menu: Restart game, above Quit game, closes the game and starts it again.

## 0.1.18 (2026-12-29)

- Switch Sports Resort: Power Cruising no longer freezes the game on NVIDIA, and its water is no longer black on AMD.
- Joy-Con motion no longer stops after a few minutes of play.
- A Bluetooth controller's battery level is shown on the home screen, in Add controller, in Players and in the pause menu,
  with a short note when it runs low.
- Full check of runtime ca025cc0 (2026-12-29): NVIDIA 7 of 8 pass, Z-A a GPU-time warning (3.37 ms against 1.67, cause
  open, 60 FPS); AMD 8 of 8.

## 0.1.17 (2026-12-28)

- After a graphics driver update (or on a game's first plays), games are smooth sooner: the graphics programs a game is
  known to need are now prepared before its few very large ones, and with four background threads instead of two until
  the game's saved set is complete again. Switch Sports Resort on NVIDIA, from nothing saved: full speed after about
  40 seconds, where before it stayed at 35 to 55 FPS with long pauses for minutes.
- Full check of runtime 15937f61 (2026-12-29): NVIDIA 8 of 8 (Z-A's GPU-time warning is the old baseline against the
  new driver), AMD 8 of 8 (Tennis: a memory warning, 1555 MB against a 1250 MB baseline; its warm-up ran exactly as
  before).

## 0.1.16 (2026-12-28)

- Controls, keyboard: an action can have several keys (up to four). Choosing a new key for an action adds it to the keys
  the action already has; choosing one of its own keys takes that key off. This works in Game Shelf's Controls and in
  the pause menu's Controls page. A key still does one action.
- Pause menu, Controls: Apply, Cancel changes, Reset and Back now stay in view under the list, and a change waits for
  Apply (as in Game Shelf) instead of taking effect at once. Reset puts back the open tab only (keyboard or
  controller). Leaving the page or closing the menu with changes not applied asks "Would you like to apply these
  settings?" (Yes / No; Esc goes back to the page).

- Mouse: the mouse is read as raw movement (the desktop's pointer acceleration no longer changes the camera), and it
  turns the camera evenly: a slow and a fast swipe of the same length turn the same amount. Pause menu rows Mouse
  sensitivity and Invert mouse, saved per game. `mouse_input=pointer` in a game's settings file goes back to the old
  reading; Linux only for now.
- Pause menu: reorganised into Input settings (Keyboard and mouse, Controller, Players), Sound and picture (display
  mode, frame-rate limit, vsync and the performance overlay moved here) and Settings. The bindings pages are one list
  grouped by the controller's parts, with the controller drawn beside it and the chosen action lit.
- Game Shelf: Options and Controls are laid out and named the same way (Input settings, Sound and picture, Settings;
  Key bindings and Button bindings), and a Players page sets which controller is which player.

(Runtime 2f3d5a92 was checked on 2026-12-28: all eight games passed on the AMD chip. On the NVIDIA chip, after that
day's driver update to 620.85 had emptied the driver's cache, seven passed and Pokemon Z-A only warned on graphics
time (3.1 to 3.6 ms a frame against a 1.6 ms baseline, 60 FPS); the runtime from before these changes measured the
same 3.3 ms on the new driver. Sports Resort needed three runs to refill its cache before it passed.)

## 0.1.15 (2026-12-18)

(What changed since 0.1.14. Runtime 96145f8e passed its full check on 2026-12-18: all eight games on the NVIDIA and the AMD chip.)

- Game Shelf, Light Mode: the Enter and Esc hints under the cartridge of an open case, and the "Getting ready" bar and
  text shown there while a game's graphics are prepared, are readable again (they were dark on the dark inside of the
  case).
- Adding an .nsp without the console keys, or one that needs hactool, now says where the keys file goes
  (`SWR_PROD_KEYS`) and how to point at hactool (`SWR_HACTOOL`); the old messages named a menu and a script that do
  not exist.
- The programs in a release no longer contain the folder they were built in.
- Documents: the install guide, the uninstall list and the contributing notes were corrected against the programs.

## 0.1.14 (2026-12-16)

(What changed since 0.1.13. Passed its full check on 2026-12-16: runtime 4837bf17 with shader translator 613b2347.)

- Graphics on integrated chips (laptops and handhelds where the graphics share system memory): textures with no
  transparency are kept in a format half the size, with the same picture. Mario Kart World holds about 0.5 GB less memory
  in a race on a Radeon 890M. Graphics cards with their own memory are unchanged.

## 0.1.13 (2026-12-16)

(What changed since 0.1.12. Passed its full check on 2026-12-16: runtime e6b47768 with shader translator 613b2347.)

- Graphics: a texture copy between a texture kept in the smaller BC1 format and one that is not is no longer dropped
  (with BC1 on, Mario Kart World's trackside boards could show noise or black). BC1 itself is still off by default.

## 0.1.12 (2026-12-16)

(What changed since 0.1.11. Passed its full check on 2026-12-16: runtime 6f44ce13 with shader translator 613b2347.)

- Shader translator: six fixes from nxnative (wide multiply-add carry, branch tables chained on newer GPUs, half-float
  matrix rounding, and three smaller ones). About one shader in seven changes; games look the same, with fewer branches
  in many shaders. Every game's shaders are translated again once, quietly, after the update.
- Mario Kart World: the trackside grass no longer flickers (its compute shaders reset their counts correctly).
- After a shader translator update, the graphics pipelines are made again ahead of play too, so the first race or area
  no longer stutters while they compile.
- Screenshots are written on a thread of their own (a 70 ms hitch each before); closing a game writes any picture still
  pending and saves the pipeline cache.
- The pause menu and in-game notes follow Game Shelf's Light Mode.

## 0.1.11 (2026-12-15)

(What changed since 0.1.10. The runtime changes passed their full check as 0.1.11 on 2026-12-16; the rest is checked with the next version.)

- Star Fox: Battle Mode, then GameShare, no longer crashes the game; it goes back to its menu (no other console to share with).
- Ocarina of Time: the game's own sound-queue race (a crash reported entering the adult Lost Woods) is closed: the queue's adder
  takes the queue's lock like the rest of the game does. Needs the game's code built again.
- Sounds that loop only part of themselves (an intro, then a repeating part) now repeat only that part.
- Fewer hitches while playing: the pipeline cache is saved at most every 30 s during play (each save held the graphics
  driver up to 85 ms), and setting up a game's graphics memory waits on the graphics card, not the CPU (Ocarina's
  stutter on an integrated chip about a quarter less).
- Preparing pipelines ahead of time stops when the PC has under 1.5 GB of memory free, instead of pushing it further.
- An update of Game Shelf no longer compiles every game's code from scratch at the next Add Game (the compiled files are
  reused when nothing in them changed).
- A separate install: a release folder holding a file `separate-install` (or `SWR_INSTALL`) is a second Game Shelf on the
  same PC that shares nothing with the first: its own folder, list, settings and games.
- Saves > Export: the suggested file name carries the time, so a second export on one day no longer proposes replacing
  the first; no `:` in it.
- A release on a desktop that names its own Qt theme opens the desktop's file browser, not Qt's plain built-in one.
- Add Game compiles fewer files at once when the PC has little memory free (a 16 GB PC: about 6, not 12), so the add
  fits; it says so when it does. A PC with plenty free adds as fast as before.
- The first run asks where the Game Shelf folder goes, right after Welcome; nothing is made before Next is pressed there.
- Options > Folders > Move Game Shelf folder: the whole folder to another place (another drive: copied, checked, then the
  original removed). A folder moved by hand is found again and its games keep working, with nothing prepared again.
- A Game Shelf folder that is gone at start is asked for, not silently replaced by an empty one.
- A drive that can't hold games (no links: FAT or exFAT USB sticks and SD cards; or mounted noexec) is refused when it is
  chosen for the Game Shelf folder, a move or the games folder, with the reason, before anything is copied.
- A game with no pictures gets its cover, background and cartridge label from its own first play (screenshots taken while
  it runs; the liveliest is used). Pictures you set yourself are never replaced; the Pictures panel changes or removes them.
- Game Shelf as one file: `GameShelf-<date>-<id>-x86_64.AppImage` (mark it executable and run it) beside the `.tar.gz` of
  the same folder. An add started from the one-file download goes on when Game Shelf is closed, like any other.

## 0.1.10 (2026-12-15)

(What changed since 0.1.9; checked 2026-12-15, runtime 22cbd6af; installed 2026-12-15.)

- One Game Shelf folder for new installs (default `~/Games/Game Shelf`): `Games` (a folder per game, under its name, with
  `Saves`, `Screenshots`, `Settings`, `Prepared graphics`, `Game` and `Logs` inside), `Shelf` (the list of games, covers)
  and `System` (translators, Add Game's history, caches). Backing up or moving to another PC is copying that folder;
  removing everything is deleting it. Options > Folders has Open Game Shelf folder.
- An install from before keeps its folders and plays as it did. `tools/move_install.py` moves it into the one folder
  (plan, move, undo); nothing is prepared again.
- Screenshots from the pause menu and F8 go to the game's `Screenshots` folder in the new layout.
- Pause menu: Players > Add a controller pairs, connects and disconnects Bluetooth controllers without leaving the game.
  A paired controller is never forgotten by one press (SWR_BT_PAIR=0 takes the page away).
- Game Shelf: Uninstall in Options > Storage, for each game: uninstall and keep the saves (adding the game again finds
  them), or uninstall everything.

## 0.1.9 (2026-12-15)

(What changed since 0.1.8; checked 2026-12-15, runtime a9751c99; installed 2026-12-15.)

- Mario Tennis Fever no longer hangs the graphics chip on AMD (the tessellation patch size was never set).
- Mario Tennis Fever's glow now draws correctly on AMD (a new per-game profile key, feedback_loop).
- Game Shelf: Memory use in Options > Graphics and as a first-run step (load everything up front, or save memory).
- Game Shelf: a game's case says when it needs a PC with more memory on integrated graphics (Ocarina and Mario Kart
  World: 24 GB).

## 0.1.8 (2026-12-14)

(What changed since 0.1.7; checked 2026-12-14, runtime 5921ea3f; installed 2026-12-15.)

- A game whose graphics device is lost (a driver crash or reset) now ends with a message instead of staying frozen.
- The pause menu's Controls page has Controller and Keyboard tabs, with the actions in two columns, as in Game Shelf's
  Controls panel.
- New switch for saving memory (NXRT_VK_PREWARM_LEAN=1, off by default; Game Shelf's Memory use option will set it):
  with a complete pipeline cache the game leaves out loading every pipeline up front. Measured in real play on NVIDIA: 0.1 to
  2.5 GB less memory, depending on the game.
- Five unused rollback switches were removed from the graphics layer.

## 0.1.7 (2026-12-14)

(What changed since 0.1.6; checked 2026-12-14, runtime a1363d1b.)

- Games use less memory. Each game sets aside one very large block of memory for its own data (2.4 GB in Ocarina of
  Time and Mario Kart World, up to 4.3 GB in Nintendo Switch Sports Resort); the whole block used to be held in
  graphics-driver memory from the start, whether the game had filled it or not. It now stays ordinary game memory,
  and only the part the game has filled counts. Measured on the whole PC with the same build, on and off: about
  1.7 GB more left free in Ocarina of Time, 0.8 GB in Mario Kart World. Speed and picture are unchanged.
  (Switch to get the old behaviour back: NXRT_VK_PLACE_DEFER_MB=0.)

## 0.1.6 (2026-12-14)

(What changed since 0.1.5; checked 2026-12-14, runtime aaf71c62.)

- Linux no longer needs the lowered memory setting (vm.mmap_min_addr) to run a game: the game's memory now sits at a
  base address instead of at fixed low addresses (SWR_IDMEM=1 = the old way). Every game plays the same.
- The Windows build compiles (not yet run on Windows).
- Display modes (fullscreen, borderless, windowed, and switching between them in the pause menu) were tried under
  GNOME's and KDE's window managers: all work, no change was needed.

## 0.1.5 (2026-12-13)

(What changed since 0.1.4; checked 2026-12-14, runtime 391569be.)

- Mario Kart World's two-player split screen no longer shows near-black shadows under the karts, black start plates
  and dark straight-edged bands across the road. The game paints the coarse levels of its baked lighting maps with
  the graphics card while their tiles are still being loaded; a tile loaded just before such a paint and put in place
  just after it lost the paint and kept its older content for the whole race. With two views loading at once this
  happened to over a thousand tiles a race. Such tiles are now read again. (Switches to get the old behaviour back:
  NXRT_VK_SPARSE_POKECHK=0, NXRT_VK_SPARSE_REKEY=0.)

## 0.1.4 (2026-12-12)

(What changed since 0.1.3; checked 2026-12-13, runtime f42c729a.)

- Mario Kart World's two-player split screen runs at 60 frames a second (it was about 40). The game waited each frame
  for its graphics work to be reported done, and that report was 10-18 ms late: some textures the graphics card writes
  back for the game were read from memory that is very slow for the processor to read. They now come back through
  ordinary memory. The same path is used by Donkey Kong Bananza, Nintendo Switch Sports Resort, Ocarina of Time and
  Splatoon.

## 0.1.3 (2026-12-12)

(What changed since 0.1.2; checked 2026-12-12, runtime 46a5d616.)

- Mario Kart World no longer crashes or hangs while a two-player Grand Prix loads.

## 0.1.2 (2026-12-12)

(What changed since 0.1.1.)

- One Joy-Con per player: a lone Joy-Con held upright is shown to the game as one Joy-Con, as on a console, with its own
  buttons, stick and motion. Nintendo Switch Sports Resort's two-player sports (Bowling, including "play simultaneous")
  work with each player holding one Joy-Con.
- Pause menu → Players → Joy-Cons: switch between "In pairs" and "One per player" while the game runs; they reconnect
  in about a second and keep their player numbers (for this run; Game Shelf's Separate / Combine sets the start).
- When a game asks for more players than are connected while Joy-Cons are in use, the Players page opens with "The
  game asks for N players", as the console's controller screen does.

## 0.1.1 (2026-12-11)

(What changed since 0.1.0.)

- A Joy-Con pair now gives the game each Joy-Con's own motion, about 200 readings a second, as a console does: Nintendo
  Switch Sports Resort's Tennis swings the racket with the right Joy-Con.

## 0.1.0 (first version)

Game Shelf turns Switch 2 games you own and dumped yourself into native Linux programs, and keeps them as cases on a shelf.

**Games tested:** The Legend of Zelda: Ocarina of Time, Mario Kart World, Donkey Kong Bananza, Splatoon Raiders,
Mario Tennis Fever, Star Fox, Pokémon Legends: Z-A and Nintendo Switch Sports Resort (menus; motion play needs real
Joy-Cons, not done yet). Each is checked on an NVIDIA and an AMD graphics chip before a version ships.

**Game Shelf**
- Add Game: pick a game file, and the game is built, tested and put on the shelf; its graphics are prepared in the
  background ("playable now, best to wait").
- A guided first start that checks this PC and offers to install what is missing (after you confirm).
- Controls per game or for the whole shelf, controller tuning (dead zones, sensitivity, rumble, motion), up to four
  players, Bluetooth pairing from the shelf, and controller navigation (all but the desktop's file pickers).
- Saves: a backup before every start, Put back, Export and Import.
- Play time, last played first, game language, per-game launcher entries, pictures and screenshots.

**In game**
- A pause menu (Esc or the Home button): settings, sound and picture, controls you can change on the spot, players,
  controller tuning, screenshots and quit.
- An on-screen keyboard when a game asks for text.
- FPS counter with frame graph and a full performance view (F6).
- Pauses by itself when your controller disconnects (and, if you turn it on, when the window loses focus).
- Fullscreen, borderless or windowed (F11).
- A short note the first time an area builds its graphics, so the stutter that comes with it isn't taken for a bug
  (first_play_note=0 in the game's settings turns it off).

**Known issues**
- The first visit to an area can stutter while its graphics are built; later visits are smooth.
- Intel graphics are not supported yet.
