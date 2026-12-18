#!/usr/bin/env python3
"""move_install: an install from before b45 into the one-folder layout, once (b45, 2026-12-15).

    move_install.py plan [--root <folder>]     what would move where; changes nothing
    move_install.py move [--root <folder>]     do it; every step is written to <root>/System/move-journal.json first
    move_install.py undo [--root <folder>]     take the last move back, step by step in reverse
    move_install.py game <dir/Name> <games folder> [--title <name>] [--dry-run]
                                               one game alone into <games folder>/<title>/Game (testing; no shelf, no journal)

The root is SWR_ROOT (default ~/Games/Game Shelf, tools/swrpaths.py). After a move it holds

    Games/<the game's name>/   Game/  Saves/  Screenshots/  Settings/  Prepared graphics/  Logs/      (tools/gamepaths.py)
    Shelf/                     games.json, Covers/, Backups/
    System/                    Translators/, Add Game/, Cache/

How it moves: the games (large) are renamed into place, never copied, so the root must be on the drive that holds them; a
game on another drive stops the move before anything changed. The shelf's own small folders (its list, covers, Add Game's
history, the chip list) are copied, and the old ones are left where they were: delete them when the move has proven itself
(UNINSTALL.md lists them). Nothing is deleted here. A game's own folder that still holds other files afterwards (a
developer's logs) is left as it is, and the plan says so.

Refused: while a game, its preparation or Add Game runs; when the root already is a one-folder install; when two games
would get the same folder name.

Paths written inside the moved files follow: games.json (each game's program, pictures in Covers/), the texture pack's
place in prepare.json, the shader scan's note of where the game's files are, the runtime-swap note, and the app launcher
entries of the games. The shader translations, the pipelines and the texture pack are the same files in a new place:
nothing is prepared again.
"""
import json, os, shutil, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import gamepaths, swrpaths

SHOT_PREFIXES = ('screenshot_', 'F8_')
LOG_NAMES = ('addgame-build.log', 'frames.csv', 'threads.txt', 'nvn_census.tsv')


class Refused(Exception):
    pass


def game_steps(exe, games_dir, title, own_folder=True):
    """-> (new GamePaths, [(old, new)], [left behind]) for one layout-1 game. own_folder: its folder holds no other game, so the
    files not named after it (captures/, reports/, inputs/, memory logs) are its own too"""
    old = gamepaths.of(exe)
    if old.layout != 1: raise Refused('%s is in the new layout already' % exe)
    if not os.path.isfile(exe): raise Refused('%s is not there' % exe)
    n, d = old.name, old.exe_dir
    new = gamepaths.GamePaths(os.path.join(os.path.abspath(games_dir), gamepaths.safe_title(title, n), gamepaths.GAME_DIR, n), 2)
    j = os.path.join
    steps, left = [], []
    # the texture pack: astc_cache beside the program (the runtime's default place) moves to Textures. A pack kept somewhere else
    # (NXRT_VK_ASTC_PACK_DIR in the game's .env) is not the game folder's and stays where it is
    pack = ''
    try:
        with open(old.prepare_json, encoding='utf-8') as f: named = json.load(f)['textures']['identity']['pack']
    except (OSError, ValueError, KeyError, TypeError): named = ''
    if os.path.isdir(old.textures) and (own_folder or os.path.abspath(named or '.') == os.path.abspath(old.textures)): pack = old.textures
    for name in sorted(os.listdir(d)):
        p = j(d, name)
        if pack and os.path.abspath(p) == os.path.abspath(pack): steps.append((p, new.textures)); continue
        if name == n or name in (n + '_code.so', n + '.swap.json', 'addgame-progress.json') or name.startswith((n + '_build', n + '_code.so.')):
            if name == 'addgame-progress.json' and not own_folder: left.append(p); continue
            steps.append((p, j(new.exe_dir, name)))
        elif name.startswith(n + '.prev-'): steps.append((p, j(new.older, name)))
        elif name in (n + '.ini', n + '.env', n + '.hints', n + '.hints.for'): steps.append((p, j(new.settings, name)))
        elif name == n + '_data':
            for sub in sorted(os.listdir(p)):
                q = j(p, sub)
                steps.append((q, new.save if sub == 'save' else new.snapshots if sub == 'save-snapshots' else j(new.data, sub)))
        elif name == n + '_nvn':
            for sub in sorted(os.listdir(p)):
                q = j(p, sub)
                steps.append((q, new.shaders if sub == 'cache' else new.pipelines if sub == 'vk' else
                              j(new.logs, sub) if sub.endswith('.log') else j(new.prepared, sub)))
        elif name == n + '.log' or (name.startswith(n) and name.endswith('.log')): steps.append((p, j(new.logs, name)))
        elif own_folder and name == 'captures' and os.path.isdir(p):
            for sub in sorted(os.listdir(p)):
                shot = sub.startswith(SHOT_PREFIXES) and sub.lower().endswith(('.png', '.jpg'))
                steps.append((j(p, sub), j(new.screenshots, sub) if shot else j(new.logs, 'captures', sub)))
        elif own_folder and (name in ('reports', 'inputs') or name in LOG_NAMES or (name.startswith('mem-') and name.endswith(('.txt', '.stopped')))
                             or name.startswith(('frames-', 'metrics-')) and name.endswith('.csv')):
            steps.append((p, j(new.logs, name)))
        else: left.append(p)
    return new, steps, left


def rewrite_json(path, fix):
    """path's JSON with fix(value) applied to every string in it; -> (old text, new text) or None when nothing changed or unreadable"""
    try:
        with open(path, encoding='utf-8') as f: text = f.read()
        data = json.loads(text)
    except (OSError, ValueError): return None
    def walk(v):
        if isinstance(v, str): return fix(v)
        if isinstance(v, list): return [walk(x) for x in v]
        if isinstance(v, dict): return {k: walk(x) for k, x in v.items()}
        return v
    out = json.dumps(walk(data), indent=1, ensure_ascii=False) + '\n'
    return (text, out) if json.loads(out) != data else None


def game_rewrites(old, new, pack_old):
    """[(file in its NEW place, fix)] for the paths a moved game's own files hold"""
    view_data = os.path.join(new.prepared, 'prebuild-view', new.name + '_data')   # prepare_game.prebuild_view
    pairs = [(old.data, view_data), (old.exe + '.prev-', os.path.join(new.older, old.name + '.prev-'))]
    if pack_old: pairs.insert(0, (pack_old, new.textures))
    def swap_pairs(v):
        for a, b in pairs:
            if v == a or v.startswith(a + os.sep) or (a.endswith('-') and v.startswith(a)): return b + v[len(a):]
        return v
    return [(new.prepare_json, swap_pairs), (os.path.join(new.shaders, 'prebuild.json'), swap_pairs), (new.swap, swap_pairs)]


class Mover:
    """does the steps and remembers them, so each can be taken back"""
    def __init__(self, journal=None, dry=False, say=print):
        self.journal, self.dry, self.say, self.done = journal, dry, say, []

    def _note(self, entry):
        self.done.append(entry)
        if self.journal and not self.dry:
            os.makedirs(os.path.dirname(self.journal), exist_ok=True)
            tmp = self.journal + '.tmp'
            with open(tmp, 'w', encoding='utf-8') as f: json.dump({'steps': self.done}, f, indent=1)
            os.replace(tmp, self.journal)

    def mkdirs(self, d):
        made = []
        while d and not os.path.isdir(d): made.append(d); d = os.path.dirname(d)
        for x in reversed(made):
            if not self.dry: os.mkdir(x)
            self._note(['mkdir', x])

    def rmdir_if_empty(self, d):
        if self.dry or not os.path.isdir(d) or os.path.islink(d) or os.listdir(d): return
        self._note(['rmdir', d]); os.rmdir(d)

    def rename(self, src, dst):
        if os.path.lexists(dst): raise Refused('%s is in the way of %s' % (dst, src))
        self.say('  %s\n    -> %s' % (src, dst))
        self.mkdirs(os.path.dirname(dst))
        self._note(['rename', src, dst])   # noted first: a rename that happened is always in the journal
        if not self.dry: os.rename(src, dst)

    def copy(self, src, dst):
        if os.path.lexists(dst): raise Refused('%s is in the way of a copy of %s' % (dst, src))
        self.say('  copy %s\n    -> %s' % (src, dst))
        self.mkdirs(os.path.dirname(dst))
        self._note(['copy', src, dst])
        if not self.dry: (shutil.copytree(src, dst, symlinks=True) if os.path.isdir(src) else shutil.copy2(src, dst))

    def write(self, path, old_text, new_text):
        self.say('  paths updated in %s' % path)
        self._note(['write', path, old_text])
        if not self.dry:
            tmp = path + '.tmp'
            with open(tmp, 'w', encoding='utf-8') as f: f.write(new_text)
            os.replace(tmp, path)

    def create(self, path, text):
        self.mkdirs(os.path.dirname(path))
        self._note(['create', path])
        if not self.dry:
            with open(path, 'w', encoding='utf-8') as f: f.write(text)


def undo(journal, say=print):
    with open(journal, encoding='utf-8') as f: steps = json.load(f)['steps']
    for s in reversed(steps):
        kind = s[0]
        if kind == 'rename':
            if os.path.lexists(s[2]) and not os.path.lexists(s[1]): os.rename(s[2], s[1]); say('  back: %s' % s[1])
        elif kind == 'copy':
            if os.path.isdir(s[2]) and not os.path.islink(s[2]): shutil.rmtree(s[2])
            elif os.path.lexists(s[2]): os.remove(s[2])
        elif kind == 'write':
            if os.path.isfile(s[1]):
                with open(s[1], 'w', encoding='utf-8') as f: f.write(s[2])
        elif kind == 'create':
            if os.path.isfile(s[1]): os.remove(s[1])
        elif kind == 'rmdir':
            os.makedirs(s[1], exist_ok=True)
        elif kind == 'mkdir':
            try: os.rmdir(s[1])
            except OSError: say('  kept (not empty): %s' % s[1])
    os.replace(journal, journal + '.undone')


def same_drive(a, b):
    while not os.path.exists(b): b = os.path.dirname(b)
    return os.stat(a).st_dev == os.stat(b).st_dev


def move_game(m, exe, games_dir, title, own_folder=True):
    old = gamepaths.of(exe)
    new, steps, left = game_steps(exe, games_dir, title, own_folder)
    if os.path.lexists(new.root) and os.listdir(new.root): raise Refused('%s exists already' % new.root)
    pack_old = next((a for a, b in steps if b == new.textures), '')
    for a, b in steps:
        if not same_drive(a, new.root): raise Refused('%s is on another drive than %s: a game is renamed into place, never copied' % (a, new.root))
    m.say('%s -> %s' % (exe, new.root))
    m.mkdirs(new.exe_dir)
    m.create(os.path.join(new.exe_dir, gamepaths.MARKER), '2\n')
    for a, b in steps: m.rename(a, b)
    for emptied in (old.data, old.prepared, os.path.join(old.exe_dir, 'captures'), old.exe_dir): m.rmdir_if_empty(emptied)
    for d in new.folders(): m.mkdirs(d)
    for path, fix in game_rewrites(old, new, pack_old):
        if m.dry: continue
        r = rewrite_json(path, fix)
        if r: m.write(path, r[0], r[1])
    for p in left: m.say('  left where it is: %s' % p)
    return new


def busy_reason(games):
    if os.environ.get('SWR_MOVE_SKIP_BUSY') == '1': return ''   # the tests: a made-up install, whatever runs on this PC
    import storage
    for g in games:
        why = storage.busy(os.path.expanduser(g['exe']))
        if why: return '%s: %s' % (g.get('title') or g['exe'], why)
    import subprocess
    if subprocess.run(['pgrep', '-f', 'tools/addgame.py'], capture_output=True).returncode == 0: return 'Add Game is running'
    if subprocess.run(['pgrep', '-x', 'gameshelf'], capture_output=True).returncode == 0: return 'Game Shelf is open: close it first'
    return ''


def move_all(root, dry, say=print):
    if swrpaths.root_layout(root) == 2: raise Refused('%s is a one-folder install already' % root)
    old_shelf_dir, old_state, old_cache, old_tr = swrpaths.SHELF_DIR, swrpaths.STATE, swrpaths.CACHE, swrpaths.TRANSLATORS
    try:
        with open(swrpaths.SHELF, encoding='utf-8') as f: shelf_text = f.read()
        shelf = json.loads(shelf_text)
    except FileNotFoundError: shelf_text, shelf = '', {'games': []}
    games = [g for g in shelf.get('games', []) if g.get('exe')]
    why = busy_reason(games)
    if why and not dry: raise Refused(why)
    exes = [os.path.abspath(os.path.expanduser(g['exe'])) for g in games]
    titles = [gamepaths.safe_title(g.get('title') or '', os.path.basename(e)) for g, e in zip(games, exes)]
    if len(set(t.lower() for t in titles)) != len(titles): raise Refused('two games would get the same folder name: %s' % ', '.join(sorted(titles)))
    m = Mover(os.path.join(root, 'System', 'move-journal.json'), dry, say)
    for d in swrpaths.ROOT_FOLDERS: m.mkdirs(os.path.join(root, d))
    games_dir = os.path.join(root, 'Games')
    for g, exe, title in zip(games, exes, titles):
        if gamepaths.of(exe).layout == 2: continue
        d = os.path.dirname(exe)
        own = not any(o != exe and (os.path.dirname(o) == d or os.path.dirname(o).startswith(d + os.sep)) for o in exes)
        new = move_game(m, exe, games_dir, title, own)
        g['exe'] = new.exe.replace(os.path.expanduser('~'), '~', 1)
    # the shelf's own small folders: copied, the old ones stay
    say('the shelf, Add Game\'s history and the chip list (copied; the old folders stay)')
    for kind in ('cover', 'screenshot', 'label'):
        for g in shelf.get('games', []):
            v = g.get(kind) or ''
            if v.startswith('art/'): g[kind] = 'Covers/' + v[4:]
    if os.path.isdir(os.path.join(old_shelf_dir, 'art')):
        for n in sorted(os.listdir(os.path.join(old_shelf_dir, 'art'))): m.copy(os.path.join(old_shelf_dir, 'art', n), os.path.join(root, 'Shelf', 'Covers', n))
    if os.path.isdir(old_shelf_dir):
        for n in sorted(os.listdir(old_shelf_dir)):
            if n.startswith('games.json.'): m.copy(os.path.join(old_shelf_dir, n), os.path.join(root, 'Shelf', 'Backups', n))
    if shelf_text:
        m.create(os.path.join(root, 'Shelf', 'games.json'), json.dumps(shelf, indent=2, ensure_ascii=False) + '\n')
        m.create(os.path.join(root, 'Shelf', 'Backups', 'games.json.before-move'), shelf_text)
    for src_dir, dst_dir in ((old_state, os.path.join(root, 'System', 'Add Game')), (old_cache, os.path.join(root, 'System', 'Cache'))):
        if os.path.isdir(src_dir):
            for n in sorted(os.listdir(src_dir)): m.copy(os.path.join(src_dir, n), os.path.join(dst_dir, n))
    if os.path.isdir(old_tr):
        for n in sorted(os.listdir(old_tr)):
            if not same_drive(os.path.join(old_tr, n), root): m.copy(os.path.join(old_tr, n), os.path.join(root, 'System', 'Translators', n))
            else: m.rename(os.path.join(old_tr, n), os.path.join(root, 'System', 'Translators', n))
    # the games' app launcher entries name the shelf's folder
    apps = os.path.join(os.environ.get('XDG_DATA_HOME') or os.path.expanduser('~/.local/share'), 'applications')
    if os.path.isdir(apps):
        for n in sorted(os.listdir(apps)):
            if not (n.startswith('gameshelf-game-') and n.endswith('.desktop')): continue
            p = os.path.join(apps, n)
            with open(p, encoding='utf-8') as f: text = f.read()
            new_text = text.replace(old_shelf_dir, os.path.join(root, 'Shelf'))
            if new_text != text: m.write(p, text, new_text)
    # last: the marker. From here on every tool and Game Shelf use the root
    m.create(os.path.join(root, 'layout'), '2\n')
    if swrpaths.explicit('SWR_GAMES'):
        say('NOTE: %s names a games folder (SWR_GAMES). Remove that line so the games in %s are used.' % (swrpaths.CONFIG, games_dir))
    say('%s. Old small folders left in place: %s, %s, %s' % ('nothing was changed (plan)' if dry else 'moved', old_shelf_dir, old_state, old_cache))


def main(argv):
    if not argv or argv[0] in ('-h', '--help'): print(__doc__); return 0
    cmd, rest = argv[0], argv[1:]
    opt = lambda flag: rest[rest.index(flag) + 1] if flag in rest and rest.index(flag) + 1 < len(rest) else None
    root = os.path.abspath(os.path.expanduser(opt('--root') or swrpaths.ROOT))
    try:
        if cmd in ('plan', 'move'): move_all(root, cmd == 'plan'); return 0
        if cmd == 'undo':
            undo(os.path.join(root, 'System', 'move-journal.json')); print('taken back'); return 0
        if cmd == 'game' and len(rest) >= 2:
            exe = os.path.abspath(os.path.expanduser(rest[0]))
            move_game(Mover(None, '--dry-run' in rest), exe, rest[1], opt('--title') or os.path.basename(exe)); return 0
    except Refused as e:
        print('not moved: %s' % e); return 1
    print(__doc__); return 2


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
