# Security

What Game Shelf and its games can and cannot do on your PC. Each point says where it is enforced, so it can be checked.

## Games stay offline

A recompiled game gets real sockets only so that the games that talk to themselves over the network stack work (Star Fox's
event loop wakes itself through two local sockets). Everything else is refused:

- only `127.0.0.0/8` is reachable: a connect or send to any other address fails with "network unreachable";
- a game that listens on "any address" listens on `127.0.0.1` only, so nothing on your network can reach it;
- IPv4 only; no name lookups.

Enforced in the runtime, `runtime/svc_core.c` (`sk_addr_in`, used by every bind, connect and sendto). `SWR_SOCKETS=0` refuses
every socket.

## Game Shelf's own update

Game Shelf reaches the network in one place only, and only when you press the button: **Help → About → Check for updates**
(`tools/selfupdate.py`). Nothing is checked or downloaded by itself.

- The check reads the latest release's description from `api.github.com`; nothing about you, your games or your PC is sent.
- **Update** downloads that release's file over https, from this project's release page only. It must match the release's
  `SHA256SUMS`, must be the version the page named and must start before anything is replaced. This guards against a
  broken or swapped download; it cannot guard against a release that was itself published by someone who took over the
  project's account.
- The version you had is kept beside the new one as `<name>.old-<version>`; rename it back to undo. Your Game Shelf folder
  (games, saves, settings) is not touched.

Apart from this, nothing is downloaded on a player's PC.

## Nothing runs as root, with one exception you start yourself

Game Shelf, Add Game and every game run as you. One thing can ask for administrator rights, through polkit's own
password prompt: **Install, in Setup.** When something a game needs is missing (a Vulkan driver, a C compiler, desktop helpers), Setup shows
the exact packages and the command first; only after you press Install does it run your distribution's package manager
through `pkexec`, with those package names and nothing else.

No system setting is changed to play: since 0.1.6 a game's memory sits at a base address, so the kernel's low-address
protection (`vm.mmap_min_addr`) stays as it is. The helper and polkit rule that older versions shipped for that are gone.

## The Hyprland request

On Hyprland, a game in borderless mode asks Hyprland over its own control socket to maximize the game's window, because
some setups (the Omarchy distribution's window rules, for one) ignore a window's own request. The command is fixed and names only the game's own process
(`window = "pid:<the game's pid>"`); nothing from the game goes into it. `SWR_HYPR_MAX=0` turns it off
(`runtime/backend_x11.c`, `hypr_max`).

## What a game is

A game on the shelf is your own dump, translated into native code and compiled on your PC by Add Game. It runs as an ordinary
program with your user's rights, without a sandbox: like any program you run, it can read and write your files. Only add games
you dumped yourself, and only use this project's own tools to build them.

## Files you give Game Shelf

- **Save import** accepts only a Game Shelf export of the same game: plain files and folders under `save/`, no links, no
  absolute paths, no `..`; the save it replaces is kept so the import can be undone (`tools/prelaunch.py`).
- **Copy diagnostics** takes your home folder, user name and computer name out of the report before it reaches the clipboard
  (`tools/report.py`, `scrub`).

## Releases

Every release folder has `SHA256SUMS` for all its files: `sha256sum -c SHA256SUMS` in the folder checks a download. Releases are
not signed yet. Everything a release bundles (Python, Qt, SDL2) is built or fetched once, on the release PC, from pinned
sources checked against their SHA-256, and the finished folder is scanned so that no keys, game data or game code can ship.

## Reporting a problem

Report a security problem privately: on the project's GitHub page (https://github.com/randomuser0078/gameshelf), open the **Security** tab and choose
**Report a vulnerability**. Only the maintainers see it. Please do not open a public issue for it. Everything else goes
to the [issues](https://github.com/randomuser0078/gameshelf/issues).
