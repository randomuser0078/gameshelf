#!/usr/bin/env python3
"""tests/test_separate_install.py: a separate install (tools/swrpaths.py, 2026-12-15) shares nothing with the install a PC already
has: its root is its own folder in the one-folder layout, and the usual config file, the old shelf list and the games folder named
there are not read. Run: python3 tests/test_separate_install.py"""
import json, os, shutil, subprocess, sys, tempfile
HERE = os.path.dirname(os.path.abspath(__file__)); TOOLS = os.path.join(HERE, '..', 'tools')
bad = ok = 0


def eq(got, want, what):
    global bad, ok
    if got == want: ok += 1
    else: bad += 1; print('FAIL %s: %s, expected %s' % (what, got, want))


CODE = ('import json, swrpaths as s; before = [s.SHELF, s.GAMES, s.ROOT_LAYOUT]; l = s.ensure_root(); '
        'print(json.dumps(dict(install=s.INSTALL, config=s.CONFIG, root=s.ROOT, layout=l, games=s.GAMES, shelf=s.SHELF, state=s.STATE, '
        'cache=s.CACHE, translators=s.TRANSLATORS, repo=s.REPO, before=before, nxnative=s.NXNATIVE)))')


def ask(tools, home, **env):
    e = {'PATH': os.environ['PATH'], 'HOME': home}; e.update(env)
    r = subprocess.run([sys.executable, '-c', CODE], cwd=tools, env=e, capture_output=True, text=True)
    return json.loads(r.stdout) if r.returncode == 0 else {'error': r.stderr[-300:]}


def main():
    with tempfile.TemporaryDirectory() as t:
        t = os.path.realpath(t)
        # a PC with an install from before: a config naming a games folder and a recompiler, and the old shelf list
        home = os.path.join(t, 'home'); old_games = os.path.join(t, 'old-games')
        os.makedirs(os.path.join(home, '.config', 'switchrecomp')); os.makedirs(os.path.join(home, '.local', 'share', 'gameshelf')); os.makedirs(old_games)
        with open(os.path.join(home, '.config', 'switchrecomp', 'paths.env'), 'w') as f: f.write('SWR_GAMES="%s"\nSWR_REPO="%s"\n' % (old_games, t + '/dev-repo'))
        with open(os.path.join(home, '.local', 'share', 'gameshelf', 'games.json'), 'w') as f: f.write('[]')
        # a release folder: recomp/tools beside the marker
        rel = os.path.join(t, 'rel', 'Program'); tools = os.path.join(rel, 'recomp', 'tools'); os.makedirs(tools)
        shutil.copy2(os.path.join(TOOLS, 'swrpaths.py'), tools)

        d = ask(tools, home)
        eq(d.get('install'), None, 'no marker: not a separate install')
        eq(d.get('games'), old_games, 'no marker: the config names the games folder')
        eq(d.get('layout'), 1, 'no marker: the old install keeps its layout')

        with open(os.path.join(rel, 'separate-install'), 'w') as f: f.write('..\n')
        root = os.path.join(t, 'rel')
        d = ask(tools, home)
        eq(d.get('install'), root, 'marker: the root, relative to the marker')
        eq(d.get('before'), [root + '/Shelf/games.json', root + '/Games', 2], 'marker: its own folders even before the root is made')
        eq(d.get('nxnative'), root + '/System/nxnative', "marker: not a developer's nxnative")
        eq(d.get('layout'), 2, 'marker: one folder, made though the PC has an old install and the root is not empty')
        eq(d.get('config'), root + '/System/paths.env', 'marker: its own config')
        eq(d.get('games'), root + '/Games', 'marker: the games folder of the old config is not used')
        eq(d.get('shelf'), root + '/Shelf/games.json', 'marker: its own shelf list')
        eq(d.get('state'), root + '/System/Add Game', 'marker: state'); eq(d.get('cache'), root + '/System/Cache', 'marker: cache')
        eq(d.get('translators'), root + '/System/Translators', 'marker: translators')
        eq(d.get('repo'), os.path.join(rel, 'recomp'), "marker: its own recompiler, not the old config's")
        eq(open(os.path.join(root, 'layout')).read(), '2\n', 'marker: the layout file')
        eq(os.listdir(old_games), [], 'marker: nothing written to the old games folder')
        eq(os.listdir(os.path.join(home, '.local', 'share', 'gameshelf')), ['games.json'], 'marker: nothing written beside the old shelf list')

        with open(os.path.join(root, 'System', 'paths.env'), 'w') as f: f.write('SWR_GAMES="%s"\n' % (t + '/big-disk'))
        eq(ask(tools, home).get('games'), t + '/big-disk', "marker: its own config can move the games")
        os.remove(os.path.join(root, 'System', 'paths.env'))

        with open(os.path.join(rel, 'separate-install'), 'w') as f: f.write(t + '/elsewhere\n')
        eq(ask(tools, home).get('root'), t + '/elsewhere', 'marker: an absolute path')
        other = os.path.join(t, 'by-env')
        d = ask(tools, home, SWR_INSTALL=other)
        eq((d.get('root'), d.get('layout'), d.get('games')), (other, 2, other + '/Games'), 'SWR_INSTALL wins over the marker')
        os.remove(os.path.join(rel, 'separate-install'))
        d = ask(tools, home, SWR_INSTALL=other, SWR_ROOT=t + '/ignored')
        eq(d.get('root'), other, 'SWR_INSTALL wins over SWR_ROOT')
    print('separate install: %d passed, %d failed' % (ok, bad))
    return bad


import unittest


class SeparateInstall(unittest.TestCase):
    def test_separate_install(self):
        self.assertEqual(main(), 0)


if __name__ == '__main__':
    sys.exit(1 if main() else 0)
