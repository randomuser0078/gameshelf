#!/usr/bin/env python3
"""switch_list.py: docs/DEBUG_SWITCHES.md, the environment switches the runtime reads (checklist d4 / c2, 2026-12-17).

    python3 tools/switch_list.py           write docs/DEBUG_SWITCHES.md
    python3 tools/switch_list.py --print   print it instead

Found in the runtime's source: getenv("SWR_..." / "NXRT_...") and the graphics layer's vkc_int("name") (= NXRT_VK_NAME).
The best-known switches get a description (KNOWN below, written by hand); every switch is listed with the files that read it
and whether the tools or Game Shelf set it. A KNOWN entry the source no longer reads is left out, so the page never names a
switch that does nothing. Run it after adding or removing a switch.
"""
import argparse, collections, os, re, sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RT = os.path.join(REPO, 'runtime')
OUT = os.path.join(REPO, 'docs', 'DEBUG_SWITCHES.md')
SHELF = os.path.expanduser(os.environ.get('GAMESHELF_SRC') or (os.path.join(REPO, 'launcher') if os.path.isdir(os.path.join(REPO, 'launcher')) else os.path.join(os.path.dirname(REPO), 'gameshelf')))

# The old renderer (the console GPU's command stream emulated on OpenGL, from upstream): none of the checked games uses it
OLD = ('gpu.c', 'gpu_3d.c', 'gpu_engines.c', 'gpu_gl.c', 'gpu_nogl.c', 'shader.c', 'shader_proc.c', 'glq', 'gl_load.c', 'edenvk', 'lsfg')

KNOWN = [
    # (switch, what it does) in the order they appear on the page, grouped by the heading before them
    ('# Players and testers', None),
    ('SWR_DOCKED', '1 = docked mode, 0 = handheld. Game Shelf sets it from the case\'s Display mode.'),
    ('SWR_NO_DIALOGS', '1 = never open a message box (errors go only to the log). For hidden and scripted runs.'),
    ('NXRT_VK_DEVICE', 'The graphics chip to use: vendor:device in hex (as `run-game` lists them), an index, or part of the name.'),
    ('NXRT_VK_SHOT', 'Frame numbers (comma separated) to save as screenshots.'),
    ('NXRT_VK_SHOT_DIR', 'Where NXRT_VK_SHOT writes its pictures.'),
    ('NXRT_VK_GPUTIME_EVERY', 'Write the per-pass GPU time report to the log every N frames.'),
    ('SWR_INPUT_REPLAY', 'Play a recorded input file instead of live input (the checks use it).'),
    ('SWR_INPUT_REPLAY_EXIT', '1 = quit when the replay ends.'),
    ('# Memory', None),
    ('SWR_IDMEM', '1 = the old memory layout (the game\'s addresses are the PC\'s); the default since 0.1.7 is a base address.'),
    ('NXRT_VK_PLACE_DEFER_MB', 'Memory pools of this size or more stay ordinary memory until the game asks for a graphics address in them. 0 = the old way.'),
    ('NXRT_VK_PLACED', '0 = never share the game\'s memory pools with the graphics card (copy them), for comparisons.'),
    ('# Rollback switches for recent fixes (each restores the old way)', None),
    ('NXRT_VK_LOST_EXIT', '0 = after a lost graphics card the game stays open (frozen) instead of closing with a message.'),
    ('NXRT_VK_MIRROR_CACHED', '0 = read GPU results back from write-combined memory (the old, slow way).'),
    ('NXRT_VK_SPARSE_POKECHK', '0 = turn off the re-read of sparse tiles the GPU painted while they loaded.'),
    ('NXRT_VK_SPARSE_REKEY', '0 = see NXRT_VK_SPARSE_POKECHK.'),
    ('NXRT_VK_DLSS_FSR', '0 = a plain scaled copy instead of FSR 2 where a game asks for DLSS.'),
    ('NXRT_SOUND_QUEUE_LOCK', '0 = Ocarina of Time without the lock around the game\'s own sound queue.'),
    ('SWR_AUDIO_KEEP_DEBT', '1 = keep rendering every bit of sound owed after a hitch (the old way).'),
    ('SWR_HID_DISCONNECT_OLD', '1 = ignore a game disconnecting a controller (the old way).'),
    ('SWR_SIX_SIDES', '0 = both Joy-Cons of a pair report the pair\'s one motion (the old way).'),
    ('SWR_JOY_SINGLE', '0 = a lone Joy-Con is reported as a whole pair (the old way).'),
    ('SWR_PLAYERS_PROMPT', '0 = no "the game asks for N players" page.'),
    ('SWR_BT_PAIR', '0 = no controller pairing page in the pause menu.'),
]


def scan():
    """{switch: set of runtime files that read it}"""
    found = collections.defaultdict(set)
    for d, ds, fs in os.walk(RT):
        ds[:] = [x for x in ds if not x.startswith(('build', 'obj_')) and x not in ('lin', 'win')]
        for f in fs:
            if not f.endswith(('.c', '.h', '.cpp', '.inc')): continue
            p = os.path.join(d, f)
            t = open(p, errors='replace').read()
            rel = os.path.relpath(p, RT)
            for m in re.findall(r'getenv\w*\(\s*"((?:SWR|NXRT)_[A-Z0-9_]+)"', t): found[m].add(rel)
            for m in re.findall(r'\bvkc_(?:int|ptr)\(\s*"([a-z0-9_]+)"', t): found['NXRT_VK_' + m.upper()].add(rel)
    return found


def named_in(root, exts, skip):
    """the switches named anywhere under root (tools, docs, Game Shelf)"""
    names = set()
    if not os.path.isdir(root): return names
    for d, ds, fs in os.walk(root):
        ds[:] = [x for x in ds if x not in ('.git', 'node_modules', '__pycache__') and not x.startswith('build')]
        if any(s in os.path.relpath(d, root).split(os.sep) for s in skip): continue
        for f in fs:
            if not f.endswith(exts): continue
            try: t = open(os.path.join(d, f), errors='replace').read()
            except OSError: continue
            names.update(re.findall(r'\b((?:SWR|NXRT)_[A-Z0-9_]+)\b', t))
    return names


def page(found):
    tools = named_in(REPO, ('.py', '.sh', ''), ('runtime', 'docs', 'third_party', 'external', 'python'))
    shelf = named_in(SHELF, ('.cpp', '.h', '.qml'), ())
    old = lambda s: all(any(o in f for o in OLD) for f in found[s])
    L = ['# Debug switches', '',
         'The runtime reads these environment variables. They are for testing, comparing and finding bugs; a player never needs',
         'one. Set them in front of a game (`NXRT_VK_SHOT=600 ./Ocarina`) or in the game\'s `.env` file beside its program.', '',
         'Made by `tools/switch_list.py` from the source; run it again after adding or removing a switch. %d switches in all.' % len(found), '']
    for name, what in KNOWN:
        if what is None:
            if L[-1] != '': L.append('')
            L += ['## ' + name[2:], '', '| Switch | What it does |', '|---|---|']
            continue
        if name in found: L.append('| `%s` | %s |' % (name, what))
    L += ['', '## Every switch', '',
          '"Old renderer" = read only by the upstream OpenGL path, which none of the checked games uses. "Set by" = the tools or',
          'Game Shelf set it for a game; changing those by hand can be undone at the next start.', '',
          '| Switch | Read in | Set by | |', '|---|---|---|---|']
    for s in sorted(found):
        files = ', '.join('`%s`' % f for f in sorted(found[s])[:3]) + (' and %d more' % (len(found[s]) - 3) if len(found[s]) > 3 else '')
        by = ', '.join(x for x, hit in (('tools', s in tools), ('Game Shelf', s in shelf)) if hit)
        L.append('| `%s` | %s | %s | %s |' % (s, files, by, 'old renderer' if old(s) else ''))
    return '\n'.join(L) + '\n'


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--print', action='store_true')
    a = ap.parse_args()
    text = page(scan())
    if a.print: sys.stdout.write(text)
    else:
        open(OUT, 'w', encoding='utf-8').write(text)
        print('wrote', OUT)
    return 0


if __name__ == '__main__':
    sys.exit(main())
