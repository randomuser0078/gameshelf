# Contributing

Thanks for wanting to help. Bug reports from real play are the most useful thing right now; code is welcome too.

## Reporting a bug

1. Check [Known issues](docs/KNOWN_ISSUES.md) first.
2. After a game ended with an error, press **Copy diagnostics** on the red bar in Game Shelf; otherwise press F12
   in the game, which saves a report folder in the game's `Logs/reports/`. Either leaves out your home folder, user name
   and computer name.
3. Open an [issue](https://github.com/randomuser0078/gameshelf/issues) with: what you did, what happened, what you expected, the report, and the Game Shelf and runtime
   versions from **Help**. Name your graphics chip and driver if the report doesn't.

Never attach game files, keys, saves from someone else, or screenshots of copyrighted material beyond what shows the bug.
Do not ask for or share game dumps or keys in issues: such posts are deleted.

## Adding support for a new game

Every game so far has needed something: a service the runtime lacked, an NVN function, a shader case. The way in:

1. Add the game with `tools/addgame.py` and run it; read its log (`vk:` and `[RED]` lines) and the last run's verdict.
2. Find the cause and fix it in the runtime or the recompiler, in general terms where possible. Per-game facts go in
   `profiles/<title id>/` (a code patch at a known site, a setting the game needs), never as a check on a game's name
   inside the runtime.
3. Check that a fix for one game breaks none of the others. The full check (`tools/runtime_check.py`) plays every checked
   game from saves and recorded input that are not in this repository, so the maintainer runs it; say in your pull request
   which games you could try yourself.

## Code changes

- Read the [developer guide](DEVELOPER_GUIDE.md), especially section 7 (how code, comments and text are written): new
  code should read like the code around it.
- Install the pre-commit hook once: `git config core.hooksPath tools/hooks`. It refuses commits that hold game data,
  keys or generated game code.
- One change per pull request, explained by its mechanism: what was wrong, why, and how the log, a trace or a measurement
  shows it is fixed. Say which games and chips you ran it on.
- Every runtime change is checked on all supported games before it is merged; the maintainer runs that check on NVIDIA
  and AMD if you can't.
- A fix that changes behavior keeps a switch for the old way while it is new (see [debug switches](docs/DEBUG_SWITCHES.md)).
- Player-facing changes get a line in `CHANGELOG.md`, in plain words.

## Licence

The recompiler and runtime are AGPL-3.0 with the additional terms in [NOTICE.txt](NOTICE.txt); Game Shelf (the
launcher) is MIT. By contributing you agree your contribution is published under the licence of the part you change.
Code ported from other projects must come from a compatible licence (GPL-3.0, MIT, BSD, Apache-2.0, zlib…), keep its
copyright header, and be named in NOTICE.txt.
