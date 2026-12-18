#!/usr/bin/env python3
"""pipeline_seed: a game's pipeline list (what the runtime made while it was played: <Name>_nvn/vk/pipelines.tsv) as the seed list its profile
ships, profiles/<title id>/pipeline-seed.tsv. prepare_game copies it beside a new game, where the runtime reads it (nvn_hook.c), and has every
pipeline on it made before the game is first played (2026-12-03, a5 step 2).

    pipeline_seed.py <dir/Name> [<dir/Name> ...]     the games' lists into their profiles (merged with what the profile has: nothing is lost)

A line is a pipeline's shader hashes and fixed-function state (the runtime's own manifest format, any graphics card): no game content.
"""
import os, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import prepare_game


def lines(path):
    try:
        with open(path, encoding='utf-8', errors='replace') as f:
            return [l.rstrip('\r\n') for l in f if l[:2] in ('G\t', 'C\t')]
    except OSError: return []


def main():
    if len(sys.argv) < 2: print(__doc__); return 2
    for exe in sys.argv[1:]:
        exe = os.path.abspath(os.path.expanduser(exe)); tid = prepare_game.title_id(exe)
        if not tid: print('%s: no title id (its _data/game.tsv)' % exe); continue
        mine = lines(os.path.join(prepare_game.gamepaths.of(exe).pipelines, 'pipelines.tsv'))
        dst = os.path.join(os.path.dirname(HERE), 'profiles', tid, 'pipeline-seed.tsv')
        had = lines(dst); seen = set(had); new = [l for l in mine if l not in seen]
        if not new: print('%s: %d pipelines, nothing new' % (tid, len(had))); continue
        keep = had + new
        g = sum(1 for l in keep if l[0] == 'G')
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        with open(dst + '.tmp', 'w', encoding='utf-8') as f:
            f.write('# %s pipeline seed: %d graphics + %d compute pipelines this game made while played (tools/pipeline_seed.py, %s).\n'
                    '# The runtime makes them before play (prepare_game, NXRT_PIPELINES_ONLY) and at start. Shader hashes and state only.\n'
                    % (tid, g, len(keep) - g, time.strftime('%Y-%m-%d')))
            f.write('\n'.join(keep) + '\n')
        os.replace(dst + '.tmp', dst)
        print('%s: %d pipelines (%d new) -> %s' % (tid, len(keep), len(new), os.path.relpath(dst, os.path.dirname(HERE))))
    return 0


if __name__ == '__main__':
    sys.exit(main())
