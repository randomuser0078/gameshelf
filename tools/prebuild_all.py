#!/usr/bin/env python3
"""prebuild_all: bring every shelf game's build-time shaders and textures up to date, one game after another, quietly.

    prebuild_all.py <dir/Name> [<dir/Name> ...] [--jobs N]

Game Shelf starts it a minute after it opens (a systemd user job, gameshelf-prebuild, at the lowest priority) and stops it
when a game starts or an add begins. Work that is current costs a few seconds a game (nxs_prebuild keeps the scan and checks
each translation's chain). Each game is translated with the translator it runs (tools/translator.py for_runtime, 2026-12-02:
before, the repository's, which a check had not passed yet); since 2026-12-04 (a19) the one it WILL run: when its next start
swaps a newer checked runtime in (tools/prelaunch.py swap_due), that runtime's translator. What it catches up on: shaders new to the cache after a translator update, a game whose files or
captured code changed, a game added with --no-shaders. Stopped in the middle, it picks up again next time: a shader counts
as translated only once its .json names the current chain.
"""
import os, re, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, 'nxshader')); sys.path.insert(0, os.path.dirname(HERE))
sys.path.insert(0, HERE); import swrpaths   # ~/.config/switchrecomp/paths.env
import gamepaths   # b45: the game's folders in either layout
DOTNET = swrpaths.DOTNET


def vulkan(exe):
    try:
        with open(gamepaths.of(exe).ini, encoding='utf-8', errors='replace') as f: return bool(re.search(r'^renderer=vulkan\s*$', f.read(), re.M))
    except OSError: return False


def main():
    import argparse
    ap = argparse.ArgumentParser(description='Bring the build-time shaders of the given games up to date, one after another.')
    ap.add_argument('games', nargs='*', metavar='dir/Name', help="a game's executable (as in games.json); none: nothing to do")
    ap.add_argument('--jobs', type=int, default=4, help='translations at once (default 4)')
    a = ap.parse_args(); args = a.games; jobs = a.jobs   # an unknown option: usage and exit 2 (it used to be taken for a game and skipped)
    import prepare_game
    for exe in args:
        exe = os.path.abspath(os.path.expanduser(exe)); name = os.path.basename(exe); d = os.path.dirname(exe)
        if not os.path.isfile(exe) or not vulkan(exe) or not os.path.isdir(gamepaths.of(exe).data): continue
        t0 = time.time()
        def say(s, name=name): print('%s: %s' % (name, s), flush=True)
        # prepare_game (2026-12-03): the shaders as before (translated with the translator this game runs from its next start on, that runtime's checked one,
        # so the entries carry the chain the game looks for), then the textures into its pack. The same code as Add Game's last step,
        # so an add that Play stopped is finished here. Each part skips itself when it is ready
        # (prepare_game.prepare: one progress for the shelf to show under the game, while there is real work)
        prepare_game.prepare(exe, prepare_game.PARTS, jobs, 2, say)
        print('%s: done in %.0f s' % (name, time.time() - t0), flush=True)
    return 0


if __name__ == '__main__':
    sys.exit(main())
