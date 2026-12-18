#!/usr/bin/env python3
"""storage: how much disk each shelf game takes, and a clean-up that frees space without changing how any game plays (b18, 2026-12-11).

    storage.py json [--shelf games.json]     every game's use, by part, as JSON (Game Shelf's Options > Storage)
    storage.py list [--shelf games.json]     the same, for people
    storage.py clean <exe> [--dry-run]       remove what the clean-up may remove for that game (see below); prints JSON
    storage.py remove <exe> [--shelf games.json] [--keep-saves] [--dry-run]
                                             uninstall that game (b45): off the shelf's list, its chosen pictures and launcher entry,
                                             and its files; --keep-saves leaves the save and its backups where a later Add Game of
                                             the same game finds them. --dry-run lists what would go. Prints JSON

Disk use is what the files hold on disk (allocated blocks; a file linked twice counts once), split into parts, so a player sees
what the gigabytes are. A game's files are found by its name, not its folder (one folder may hold several games, as on the
developer's PC): <Name>, <Name>_code.so, <Name>_data, <Name>_nvn, <Name>_build, <Name>.* beside it, and its texture pack
(<Name>_nvn/prepare.json says where). Only a folder that holds no other shelf game (nor one in a folder below it) counts its pictures (captures/, reports/)
and its other files.

  game        the game's program, its recompiled code and build files, settings, and the game files read from it (_data)
  graphics    what Add Game and the catch-up prepared (translated shaders, pipelines, textures): made again when missing
  saves       the save and its backups (save-snapshots)
  older       earlier runtime copies kept for going back (<Name>.prev-*) and other kept copies (<Name>_code.so.*)
  pictures    screenshots and reports
  logs        <Name>.log and friends
  other       anything else of the game's (or in its own folder)

The clean-up ("cleanable"): translator results no current shader uses any more. The shader cache keeps three stages
(tools/nxshader/nxs_cache.py): xlate/ and final/ are the translator's own steps, vk/ is what the game loads. When the translator
changes, every shader is translated again and the earlier steps stay behind; nxs_cache.Cache.gc removes exactly those (entries
no vk/ shader names). The game never reads xlate/ or final/ (runtime/nvn/gfx/nxs_rt.c loads vk/ only), and the kept steps
are the ones a later edit of a shader re-uses, so nothing is translated again and nothing plays differently.
It refuses while the game, its preparation or a translation of its shaders runs (a process with the game's program or its
_nvn folder in its command line), and never touches saves, the game's files, vk/, dumps/ or anything not named above.

Uninstall (remove) deletes for good, so it names only what is the game's: see removal(). The game files it was added from
(.nup, .nsp, .xci) are the person's and are never touched; the list as it was is kept as games.json.before-uninstall.
"""
import json, os, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE); sys.path.insert(0, os.path.join(HERE, 'nxshader'))
import gamepaths   # b45: the game's folders in either layout

PARTS = ['game', 'graphics', 'saves', 'older', 'pictures', 'logs', 'other']


def shelf_path():
    import swrpaths
    return swrpaths.SHELF


def load_games(shelf=None):
    try:
        with open(shelf or shelf_path(), encoding='utf-8') as f: games = json.load(f).get('games', [])
    except (OSError, ValueError): return []
    return [g for g in games if g.get('exe')]


class Counter:
    """allocated bytes under paths, each inode once (hard links, a path met twice)"""
    def __init__(self): self.seen = set()

    def file(self, st):
        k = (st.st_dev, st.st_ino)
        if k in self.seen: return 0
        self.seen.add(k)
        return st.st_blocks * 512

    def tree(self, path):
        """bytes under path (a file or a folder; links are not followed)"""
        try: st = os.lstat(path)
        except OSError: return 0
        if not os.path.isdir(path) or os.path.islink(path): return self.file(st)
        total, stack = self.file(st), [path]
        while stack:
            d = stack.pop()
            try: it = os.scandir(d)
            except OSError: continue
            with it:
                for e in it:
                    try:
                        if e.is_dir(follow_symlinks=False): stack.append(e.path); total += self.file(e.stat(follow_symlinks=False))
                        else: total += self.file(e.stat(follow_symlinks=False))
                    except OSError: pass
        return total


def texture_pack(exe):
    try:
        with open(gamepaths.of(exe).prepare_json, encoding='utf-8') as f: p = json.load(f)['textures']['identity']['pack']
    except (OSError, ValueError, KeyError, TypeError): return ''
    return p if isinstance(p, str) and os.path.isdir(p) else ''


def part_of(name, n):
    """which part a file or folder named `name`, beside the game's program <n>, belongs to (None: not the game's by its name)"""
    if name == n or name in (n + '_code.so', n + '.ini', n + '.hints', n + '.hints.for', n + '.env', n + '_build', n + '.swap.json'):
        return 'game'
    if name == n + '_nvn': return 'graphics'
    if name == n + '_data': return 'data'   # split further: saves and the rest
    if name.startswith(n + '.prev-') or name.startswith(n + '_code.so.'): return 'older'
    if name.startswith(n + '.log') or name.startswith(n + '-run') or (name.startswith(n) and name.endswith('.log')): return 'logs'
    if name.startswith(n + '.') or name.startswith(n + '_') or name.startswith(n + '-'): return 'other'
    return None


def cleanable(exe):
    """bytes the clean-up would free: the translator steps no published shader names (nxs_cache.Cache.gc's rule, read-only)"""
    root = gamepaths.of(exe).shaders
    keep, vk = set(), os.path.join(root, 'vk')
    try: names = os.listdir(vk)
    except OSError: return 0
    for f in names:
        if f.endswith('.json'):
            try:
                with open(os.path.join(vk, f), encoding='utf-8') as fh: c = json.load(fh).get('cache', {})
            except (OSError, ValueError): continue
            keep |= {c.get(k) for k in ('d1', 'd1_first', 'd2')}
    total = 0
    for kind in ('xlate', 'final'):
        top = os.path.join(root, kind)
        try: subs = os.listdir(top)
        except OSError: continue
        for sub in subs:
            try: it = os.scandir(os.path.join(top, sub))
            except OSError: continue
            with it:
                for e in it:
                    if e.name.split('.')[0] not in keep:
                        try: total += e.stat(follow_symlinks=False).st_blocks * 512
                        except OSError: pass
    return total


def game_use(g, all_games, with_cleanable=True):
    exe = os.path.abspath(os.path.expanduser(g['exe']))
    d, n = os.path.dirname(exe), os.path.basename(exe)
    # its own folder: no other game in it, nor in a folder below it (the developer's Ocarina sits above all the others)
    others = [os.path.dirname(os.path.abspath(os.path.expanduser(o['exe']))) for o in all_games if o is not g]
    own_folder = not any(o == d or o.startswith(d + os.sep) for o in others)
    c, parts = Counter(), dict.fromkeys(PARTS, 0)
    pack = texture_pack(exe)
    gp = gamepaths.of(exe)
    if gp.layout == 2: return game_use2(g, gp, c, parts, pack, with_cleanable)
    try: names = sorted(os.listdir(d))
    except OSError: names = []
    for name in names:
        p = os.path.join(d, name)
        if pack and os.path.abspath(p) == os.path.abspath(pack): continue   # counted once, below
        part = part_of(name, n)
        if part == 'data':
            for sub in (os.listdir(p) if os.path.isdir(p) else []):
                parts['saves' if sub in ('save', 'save-snapshots') else 'game'] += c.tree(os.path.join(p, sub))
            continue
        if part is None and own_folder:
            part = 'pictures' if name in ('captures', 'reports') else 'other'
        if part: parts[part] += c.tree(p)
    if pack: parts['graphics'] += c.tree(pack)
    out = {'id': g.get('id', ''), 'title': g.get('title') or n, 'exe': exe, 'name': n, 'ownFolder': own_folder, 'parts': parts,
           'total': sum(parts.values()), 'pack': pack}
    if with_cleanable: out['cleanable'] = cleanable(exe)
    return out


# layout 2 (b45): the game's folder is its own, and its top folders say what they hold
LAYOUT2_PARTS = {'Game': 'game', 'Settings': 'game', 'Saves': 'saves', 'Screenshots': 'pictures', 'Prepared graphics': 'graphics', 'Logs': 'logs'}


def game_use2(g, gp, c, parts, pack, with_cleanable):
    try: names = sorted(os.listdir(gp.root))
    except OSError: names = []
    for name in names:
        p = os.path.join(gp.root, name)
        if pack and os.path.abspath(p) == os.path.abspath(pack): continue
        if name == 'Game':
            for sub in (os.listdir(p) if os.path.isdir(p) else []):
                q = os.path.join(p, sub)
                older = os.path.abspath(q) == os.path.abspath(gp.older) or sub.startswith(gp.name + '_code.so.')
                parts['older' if older else 'game'] += c.tree(q)
            parts['game'] += c.file(os.lstat(p))
            continue
        parts[LAYOUT2_PARTS.get(name, 'other')] += c.tree(p)
    if pack: parts['graphics'] += c.tree(pack)   # counted once: c knows every inode it met (the pack is inside Prepared graphics by default)
    out = {'id': g.get('id', ''), 'title': g.get('title') or gp.name, 'exe': gp.exe, 'name': gp.name, 'ownFolder': True, 'parts': parts,
           'total': sum(parts.values()), 'pack': pack}
    if with_cleanable: out['cleanable'] = cleanable(gp.exe)
    return out


def busy(exe):
    """why the game's files are in use (its program, its preparation, a translation of its shaders), '' when nothing uses them"""
    exe = os.path.abspath(exe)
    gp = gamepaths.of(exe); nvn = gp.prepared
    mine = ancestors()
    for pid in os.listdir('/proc'):
        if not pid.isdigit() or int(pid) in mine: continue
        try:
            with open('/proc/%s/cmdline' % pid, 'rb') as f: args = f.read().decode('utf-8', 'replace').split('\0')
        except OSError: continue
        try: prog = os.readlink('/proc/%s/exe' % pid)
        except OSError: prog = ''
        if prog == exe or prog.startswith(gp.prev('')): return 'the game is running'
        cmd = ' '.join(args)
        # whole arguments only (or --opt=value): the program itself, or a path inside its _nvn folder (a log viewer on DKB.log is no reason)
        vals = [a.split('=', 1)[1] if a.startswith('--') and '=' in a else a for a in args]
        if any(v == exe or v == nvn or v.startswith(nvn + '/') for v in vals):
            if 'prepare_game' in cmd or 'prebuild' in cmd: return 'the game\'s graphics are being prepared'
            if 'nxs_live' in cmd or 'nxshader' in cmd: return 'the game\'s shaders are being translated'
            if 'storage.py' in cmd: return 'another clean-up of this game is running'
            return 'the game\'s files are in use'
    return ''


def ancestors():
    """this process and its parents (the shell or Game Shelf that started it name the game too)"""
    out, pid = set(), os.getpid()
    while pid > 1 and pid not in out:
        out.add(pid)
        try:
            with open('/proc/%d/status' % pid) as f: pid = next(int(l.split()[1]) for l in f if l.startswith('PPid:'))
        except (OSError, StopIteration, ValueError): break
    return out


def clean(exe, dry_run=False):
    exe = os.path.abspath(os.path.expanduser(exe))
    root = gamepaths.of(exe).shaders
    if not os.path.isfile(os.path.join(root, 'LAYOUT')):
        return {'ok': True, 'freed': 0, 'files': 0, 'note': 'no shader cache'}
    why = busy(exe)
    if why: return {'ok': False, 'freed': 0, 'files': 0, 'error': why}
    if dry_run: return {'ok': True, 'freed': cleanable(exe), 'files': 0, 'dryRun': True}
    import nxs_cache
    try:
        before = cleanable(exe)
        files, _apparent = nxs_cache.Cache(root).gc()
    except Exception as e:   # noqa: BLE001: a layout this code does not know, a file that went away: say so, never half-explain
        return {'ok': False, 'freed': 0, 'files': 0, 'error': '%s: %s' % (type(e).__name__, e)}
    return {'ok': True, 'freed': before - cleanable(exe), 'files': files}


# ---- uninstall (b45, 2026-12-15): a game off the shelf and off the disk, with or without its saves ----
OWN_FOLDER_NAMES = ('captures', 'reports', 'inputs', 'astc_cache', 'addgame-build.log', 'addgame-progress.json', 'frames.csv', 'threads.txt', 'nvn_census.tsv')


def removal(exe, all_games, keep_saves):
    """-> (paths to delete, paths kept) for the game. Only what is the game's own is named: in layout 2 its folder's contents; in
    layout 1 the files named after it beside its program, its texture pack, and, when no other game shares the folder, the
    pictures, reports and logs a run leaves there. Never the game files it was added from, and nothing that is not named here."""
    gp = gamepaths.of(exe); j = os.path.join
    doomed, kept = [], []
    if gp.layout == 2:
        for name in sorted(os.listdir(gp.root)):
            p = j(gp.root, name)
            (kept if keep_saves and os.path.abspath(p) == os.path.abspath(gp.saves) else doomed).append(p)
        return doomed, kept
    d, n = gp.exe_dir, gp.name
    others = [os.path.dirname(os.path.abspath(os.path.expanduser(o['exe']))) for o in all_games
              if os.path.abspath(os.path.expanduser(o['exe'])) != gp.exe]
    own_folder = not any(o == d or o.startswith(d + os.sep) for o in others)
    for name in sorted(os.listdir(d)):
        p = j(d, name)
        if name == n + '_data' and keep_saves and os.path.isdir(p):
            for sub in sorted(os.listdir(p)): (kept if sub in ('save', 'save-snapshots') else doomed).append(j(p, sub))
        elif name == n or name.startswith((n + '.', n + '_', n + '-')): doomed.append(p)   # stricter than part_of: 'OcarinaTwo.log' is not Ocarina's
        elif own_folder and (name in OWN_FOLDER_NAMES or (name.startswith('mem-') and name.endswith(('.txt', '.stopped')))): doomed.append(p)
    return doomed, kept


def remove(exe, shelf=None, keep_saves=False, dry_run=False):
    """the game off the shelf's list (the list as it was kept in its backups folder), its chosen pictures and app launcher entry,
    then its files (removal). -> {'ok', 'freed', 'keptSaves': where the saves are, or ''} or {'ok': False, 'error'}"""
    import shutil, swrpaths
    exe = os.path.abspath(os.path.expanduser(exe))
    shelf = shelf or shelf_path()
    try:
        with open(shelf, encoding='utf-8') as f: text = f.read()
        root = json.loads(text)
    except (OSError, ValueError) as e: return {'ok': False, 'error': 'the list of games could not be read (%s)' % e}
    games = [g for g in root.get('games', []) if g.get('exe')]
    entry = next((g for g in games if os.path.abspath(os.path.expanduser(g['exe'])) == exe), None)
    if entry is None: return {'ok': False, 'error': 'this game is not on the shelf'}
    why = busy(exe)
    if why: return {'ok': False, 'error': why}
    try: doomed, kept = removal(exe, games, keep_saves) if os.path.isdir(os.path.dirname(exe)) else ([], [])
    except OSError as e: return {'ok': False, 'error': '%s: %s' % (type(e).__name__, e)}
    gp = gamepaths.of(exe)
    has_saves = keep_saves and any(os.path.isdir(k) and any(os.scandir(k)) for k in kept)
    c = Counter(); freed = sum(c.tree(p) for p in doomed)
    if dry_run: return {'ok': True, 'dryRun': True, 'freed': freed, 'delete': doomed, 'keep': kept}
    # 1. off the list (so a shelf that reloads never shows a game whose files are going), the old list kept
    shelf_dir = os.path.dirname(os.path.abspath(shelf))
    backups = swrpaths.BACKUPS if os.path.abspath(swrpaths.SHELF) == os.path.abspath(shelf) else shelf_dir
    os.makedirs(backups, exist_ok=True)
    with open(os.path.join(backups, 'games.json.before-uninstall'), 'w', encoding='utf-8') as f: f.write(text)
    root['games'] = [g for g in root.get('games', []) if g is not entry]
    tmp = shelf + '.tmp'
    with open(tmp, 'w', encoding='utf-8') as f: json.dump(root, f, indent=2, ensure_ascii=False); f.write('\n')
    os.replace(tmp, shelf)
    # 2. its pictures in the shelf's own folder (a picture kept elsewhere is the person's), and its app launcher entry
    for kind in ('cover', 'screenshot', 'label'):
        v = entry.get(kind) or ''
        p = os.path.abspath(os.path.join(shelf_dir, os.path.expanduser(v))) if v else ''
        if p and os.path.dirname(p) in (os.path.join(shelf_dir, 'art'), os.path.join(shelf_dir, 'Covers')) and os.path.isfile(p):
            freed += c.file(os.lstat(p)); os.remove(p)
    apps = os.path.join(os.environ.get('XDG_DATA_HOME') or os.path.expanduser('~/.local/share'), 'applications')
    launcher = os.path.join(apps, 'gameshelf-game-%s.desktop' % entry.get('id', ''))
    if entry.get('id') and os.path.isfile(launcher):
        try:
            with open(launcher, encoding='utf-8') as f: mine = 'X-GameShelf-Data=%s\n' % shelf_dir in f.read()
        except OSError: mine = False
        if mine: os.remove(launcher)
    # 3. the files
    errors = []
    for p in doomed:
        try:
            if os.path.isdir(p) and not os.path.islink(p): shutil.rmtree(p)
            else: os.remove(p)
        except OSError as e: errors.append('%s (%s)' % (p, e.strerror or e))
    for d in ([gp.data, gp.exe_dir] if gp.layout == 1 else [gp.root]):   # folders left empty go too; one with saves or other files stays
        try: os.rmdir(d)
        except OSError: pass
    out = {'ok': not errors, 'freed': freed, 'keptSaves': (gp.saves if gp.layout == 2 else gp.data) if has_saves else ''}
    if errors: out['error'] = 'some files could not be removed: ' + '; '.join(errors[:3])
    return out


def main(argv):
    if not argv or argv[0] in ('-h', '--help'): print(__doc__); return 0
    cmd, rest = argv[0], argv[1:]
    shelf = rest[rest.index('--shelf') + 1] if '--shelf' in rest and rest.index('--shelf') + 1 < len(rest) else None
    if cmd in ('json', 'list'):
        games = load_games(shelf)
        use = [game_use(g, games) for g in games]
        if cmd == 'json':
            print(json.dumps({'games': use, 'total': sum(u['total'] for u in use), 'cleanable': sum(u['cleanable'] for u in use)}))
            return 0
        gb = lambda b: '%.1f GB' % (b / (1 << 30))
        for u in use:
            print('%-40s %9s   %s   clean-up frees %s' % (u['title'][:40], gb(u['total']),
                                                        ', '.join('%s %s' % (k, gb(v)) for k, v in u['parts'].items() if v >= 1 << 26), gb(u['cleanable'])))
        return 0
    if cmd == 'clean' and rest and not rest[0].startswith('--'):
        r = clean(rest[0], '--dry-run' in rest)
        print(json.dumps(r))
        return 0 if r['ok'] else 1
    if cmd == 'remove' and rest and not rest[0].startswith('--'):
        r = remove(rest[0], shelf, '--keep-saves' in rest, '--dry-run' in rest)
        print(json.dumps(r))
        return 0 if r['ok'] else 1
    print(__doc__); return 2


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
