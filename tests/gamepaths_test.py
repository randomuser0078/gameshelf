#!/usr/bin/env python3
"""tests/gamepaths_test.py: tools/gamepaths.py's two layouts (b45). Layout 1 must give exactly the paths the tools glued
together before; layout 2 the agreed folders. Run: python3 tests/gamepaths_test.py"""
import os, sys, tempfile
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools'))
import gamepaths as gp

bad = ok = 0


def eq(got, want, what):
    global bad, ok
    if got == want: ok += 1
    else: bad += 1; print('FAIL %s: %s, expected %s' % (what, got, want))


with tempfile.TemporaryDirectory() as t:
    t = os.path.realpath(t)
    # layout 1: the old strings, unchanged
    e = os.path.join(t, 'mkw', 'MKW'); os.makedirs(os.path.dirname(e))
    p = gp.of(e)
    eq(p.layout, 1, 'old layout')
    for attr, want in [('code', e + '_code.so'), ('build', e + '_build'), ('data', e + '_data'), ('ini', e + '.ini'), ('env', e + '.env'),
                       ('hints', e + '.hints'), ('log', e + '.log'), ('swap', e + '.swap.json'), ('save', e + '_data/save'),
                       ('snapshots', e + '_data/save-snapshots'), ('game_tsv', e + '_data/game.tsv'), ('nro', e + '_data/nro'),
                       ('pipeline_seed', e + '_data/pipeline-seed.tsv'), ('fonts', e + '_data/fonts'), ('prepared', e + '_nvn'),
                       ('shaders', e + '_nvn/cache'), ('pipelines', e + '_nvn/vk'), ('prepare_json', e + '_nvn/prepare.json'),
                       ('prepare_progress', e + '_nvn/prepare-progress.json'), ('played_on', e + '_nvn/played-on.json'),
                       ('textures', t + '/mkw/astc_cache'), ('screenshots', t + '/mkw/captures'), ('build_log', t + '/mkw/addgame-build.log'),
                       ('reports', t + '/mkw/reports'), ('root', t + '/mkw')]:
        eq(getattr(p, attr), want, 'layout 1 ' + attr)
    eq(p.prev('0123abcd'), e + '.prev-0123abcd', 'layout 1 prev')

    # a folder named Game without the marker, or with another number, is still layout 1
    g = os.path.join(t, 'x', 'Game'); os.makedirs(g)
    eq(gp.layout_of(os.path.join(g, 'X')), 1, 'Game folder, no marker')
    open(os.path.join(g, 'layout'), 'w').write('3\n')
    eq(gp.layout_of(os.path.join(g, 'X')), 1, 'marker of another layout')
    # the marker in a folder of another name does not count
    os.makedirs(os.path.join(t, 'y')); open(os.path.join(t, 'y', 'layout'), 'w').write('2\n')
    eq(gp.layout_of(os.path.join(t, 'y', 'Y')), 1, 'marker outside Game')

    # layout 2
    p = gp.new_game(os.path.join(t, 'Games'), 'Pokémon Legends: Z-A', 'PokemonLegendsZA')
    r = os.path.join(t, 'Games', 'Pokémon Legends Z-A'); e = os.path.join(r, 'Game', 'PokemonLegendsZA')
    eq(p.exe, e, 'new game program'); eq(p.root, r, 'new game folder')
    eq(gp.of(e).layout, 2, 'new game is found as layout 2')
    for attr, want in [('code', e + '_code.so'), ('build', e + '_build'), ('data', r + '/Game/data'), ('game_tsv', r + '/Game/data/game.tsv'),
                       ('ini', r + '/Settings/PokemonLegendsZA.ini'), ('env', r + '/Settings/PokemonLegendsZA.env'),
                       ('hints', r + '/Settings/PokemonLegendsZA.hints'), ('save', r + '/Saves/Current'), ('snapshots', r + '/Saves/Earlier saves'),
                       ('screenshots', r + '/Screenshots'), ('shaders', r + '/Prepared graphics/Shaders'), ('pipelines', r + '/Prepared graphics/Pipelines'),
                       ('textures', r + '/Prepared graphics/Textures'), ('prepare_json', r + '/Prepared graphics/prepare.json'),
                       ('log', r + '/Logs/PokemonLegendsZA.log'), ('build_log', r + '/Logs/addgame-build.log'), ('reports', r + '/Logs/reports')]:
        eq(getattr(gp.of(e), attr), want, 'layout 2 ' + attr)
    eq(p.prev('0123abcd'), r + '/Game/Older versions/PokemonLegendsZA.prev-0123abcd', 'layout 2 prev')
    for d in p.folders(): eq(os.path.isdir(d), True, 'made ' + d)
    eq(os.path.isdir(p.older), False, 'Older versions waits for the first runtime swap')
    # titles a file system would refuse
    eq(gp.new_game(os.path.join(t, 'Games'), '  ../..  ', 'Odd').root, os.path.join(t, 'Games', 'Odd'), 'title of dots and slashes')
    eq(gp.new_game(os.path.join(t, 'Games'), 'A/B\\C?', 'Odd2').root, os.path.join(t, 'Games', 'ABC'), 'title with separators')

# runtime/game_paths.h must give the same folders as tools/gamepaths.py: one small C program prints them for a game of each layout
import shutil, subprocess
HERE = os.path.dirname(os.path.abspath(__file__))
if shutil.which('gcc'):
    with tempfile.TemporaryDirectory() as t:
        t = os.path.realpath(t)
        src = os.path.join(t, 'p.c')
        with open(src, 'w') as f:
            f.write('#include "game_paths.h"\nint main(int c, char** v) { GamePaths g; game_paths_fill(&g, v[1], v[2]);\n'
                    'printf("%d\\n%s\\n%s\\n%s\\n%s\\n%s\\n%s\\n%s\\n%s\\n", g.layout, g.data, g.settings, g.logs, g.save, g.shots, g.shaders, g.pipelines, g.textures); return c < 3; }\n')
        exe = os.path.join(t, 'p')
        r = subprocess.run(['gcc', '-Wall', '-Werror', '-Wno-format-truncation', '-I', os.path.join(HERE, '..', 'runtime'), src, '-o', exe], capture_output=True, text=True)
        eq(r.returncode, 0, 'game_paths.h compiles alone, no warnings: ' + r.stderr[:300])
        if r.returncode == 0:
            def c_paths(exedir, name, cwd=None):
                return subprocess.run([exe, exedir, name], capture_output=True, text=True, cwd=cwd).stdout.split('\n')[:9]
            old_dir = os.path.join(t, 'mkw'); os.makedirs(old_dir)
            p = gp.of(os.path.join(old_dir, 'MKW'))
            eq(c_paths(old_dir + '/', 'MKW'), ['1', p.data + '/', p.settings + '/', p.logs + '/', p.save + '/', 'captures/', p.shaders, p.pipelines, ''], 'C layout 1')
            p = gp.new_game(os.path.join(t, 'Games'), 'Mario Kart World', 'MKW')
            want = ['2', p.data + '/', p.settings + '/', p.logs + '/', p.save + '/', p.screenshots + '/', p.shaders, p.pipelines, p.textures]
            eq(c_paths(p.exe_dir + '/', 'MKW'), want, 'C layout 2')
            eq(c_paths('', 'MKW', cwd=p.exe_dir), want, 'C layout 2, started from its own folder with no path')
            eq(c_paths('./', 'MKW', cwd=p.exe_dir), want, 'C layout 2, started as ./MKW')
            os.remove(os.path.join(p.exe_dir, 'layout'))
            eq(c_paths(p.exe_dir + '/', 'MKW')[0], '1', 'C: a Game folder without the marker is layout 1')
else:
    print('gamepaths: gcc not found, the C half was not compared')

print('gamepaths: %d passed, %d failed' % (ok, bad))
sys.exit(1 if bad else 0)
