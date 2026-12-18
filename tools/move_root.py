#!/usr/bin/env python3
"""move_root.py: the Game Shelf folder in another place (b47, 2026-12-15).

    move_root.py plan  ROOT DEST     what a move would do and whether it can be done (JSON on the last line)
    move_root.py move  ROOT DEST     move ROOT to DEST and put right every path its files hold
    move_root.py adopt ROOT          ROOT was moved by hand: put right every path its files hold (nothing when it is where it says)
    [--apps DIR]  the app launcher entries' folder (default ~/.local/share/applications)
    [--progress]  JSON lines while copying: {"copied": bytes, "of": bytes}

A one-folder install (b45) holds everything, but some of its files name the folder itself: the shelf's list (each game's
program), Add Game's notes, each game's record of what was prepared (so nothing is prepared again), two links in each game's
Prepared graphics, and the app launcher entries. System/location says where the folder was when those were last right; adopt
changes that old place into the new one in each of them, and writes the new place down.

move: on the same drive the folder is renamed (instant). To another drive it is copied, the copy checked against the original
(every file, by size), and only then is the original removed; a copy that fails or does not match is removed and the original
stays as it was. Refused while a game, an add or a preparation uses the folder, when DEST exists and is not empty, and when
DEST is inside ROOT. The setting that names the folder (SWR_ROOT in the config) is the caller's to change: Game Shelf does.
Exit 0 done, 1 refused or failed (the reason on stderr and in the JSON), 2 usage."""
import json, os, shutil, subprocess, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import swrpaths, storage

HOME = os.path.expanduser('~')


class Refused(Exception): pass


def tilde(p): return '~' + p[len(HOME):] if p == HOME or p.startswith(HOME + os.sep) else p


def swap(old, new):
    """a function that changes a path at or under old into the same one under new, in both spellings (/home/x and ~)"""
    pairs = [(old, new)]
    if tilde(old) != old: pairs.append((tilde(old), tilde(new)))
    def fix(v):
        for a, b in pairs:
            if v == a or v.startswith(a + '/'): return b + v[len(a):]
        return v
    return fix


def rewrite_json(path, fix):
    try:
        with open(path, encoding='utf-8') as f: text = f.read()
        data = json.loads(text)
    except (OSError, ValueError): return False
    def walk(v):
        if isinstance(v, str): return fix(v)
        if isinstance(v, list): return [walk(x) for x in v]
        if isinstance(v, dict): return {k: walk(x) for k, x in v.items()}
        return v
    out = walk(data)
    if out == data: return False
    tmp = path + '.moving'
    with open(tmp, 'w', encoding='utf-8') as f: f.write(json.dumps(out, indent=1, ensure_ascii=False) + '\n')
    os.replace(tmp, path)
    return True


def json_files(root):
    """the JSON files of root that can hold its path: the shelf's, Add Game's, and each game's own (not its data)"""
    out = []
    for d in (os.path.join(root, 'Shelf'), os.path.join(root, 'Shelf', 'Backups'), os.path.join(root, 'System', 'Add Game')):
        if os.path.isdir(d): out += [os.path.join(d, n) for n in sorted(os.listdir(d)) if n.endswith('.json') or '.json.' in n]
    games = os.path.join(root, 'Games')
    for g in sorted(os.listdir(games)) if os.path.isdir(games) else []:
        for sub in ('Game', 'Prepared graphics', os.path.join('Prepared graphics', 'Shaders'), 'Settings'):   # Shaders/prebuild.json names its sources
            d = os.path.join(games, g, sub)
            if os.path.isdir(d): out += [os.path.join(d, n) for n in sorted(os.listdir(d)) if n.endswith('.json') and os.path.isfile(os.path.join(d, n))]
    return out


def links(root):
    """the links in each game's Prepared graphics/prebuild-view (prepare_game.prebuild_view)"""
    out = []
    games = os.path.join(root, 'Games')
    for g in sorted(os.listdir(games)) if os.path.isdir(games) else []:
        view = os.path.join(games, g, 'Prepared graphics', 'prebuild-view')
        for b, ds, fs in os.walk(view):
            for n in ds + fs:
                p = os.path.join(b, n)
                if os.path.islink(p): out.append(p)
    return out


def adopt(root, apps=None, old=None):
    """-> {'from': old place or None, 'changed': [files put right]}"""
    root = os.path.abspath(root)
    if swrpaths.root_layout(root) != 2 and not os.path.isfile(os.path.join(root, 'layout')): raise Refused('%s is not a Game Shelf folder' % root)
    old = old or swrpaths.recorded_location(root)
    changed = []
    if old and os.path.abspath(old) != root:
        old = os.path.abspath(old); fix = swap(old, root)
        for p in json_files(root):
            if rewrite_json(p, fix): changed.append(p)
        for p in links(root):
            t = os.readlink(p); n = fix(t)
            if n != t:
                os.unlink(p); os.symlink(n, p); changed.append(p)
        apps = apps or os.path.join(os.environ.get('XDG_DATA_HOME') or os.path.join(HOME, '.local', 'share'), 'applications')
        mark = 'X-GameShelf-Data=%s\n' % os.path.join(old, 'Shelf')
        for n in sorted(os.listdir(apps)) if os.path.isdir(apps) else []:
            if not (n.startswith('gameshelf-game-') and n.endswith('.desktop')): continue
            p = os.path.join(apps, n)
            try:
                with open(p, encoding='utf-8') as f: text = f.read()
            except OSError: continue
            if mark not in text: continue   # another shelf's entry
            with open(p + '.moving', 'w', encoding='utf-8') as f: f.write(text.replace(old, root))
            os.replace(p + '.moving', p); changed.append(p)
    os.makedirs(os.path.join(root, 'System'), exist_ok=True)
    with open(os.path.join(root, 'System', 'location'), 'w', encoding='utf-8') as f: f.write(root + '\n')
    return {'from': old if old and os.path.abspath(old) != root else None, 'changed': changed}


def tree(root):
    """{relative path: size, or the link's target, or 'dir'} and the bytes in all"""
    out, total = {}, 0
    for b, ds, fs in os.walk(root):
        for n in ds + fs:
            p = os.path.join(b, n); r = os.path.relpath(p, root)
            if os.path.islink(p): out[r] = 'link ' + os.readlink(p)
            elif os.path.isdir(p): out[r] = 'dir'
            else:
                size = os.lstat(p).st_size; out[r] = size; total += size
        ds[:] = [d for d in ds if not os.path.islink(os.path.join(b, d))]
    return out, total


def in_use(root):
    """why root can't be moved now, '' when nothing uses it"""
    for unit in ('gameshelf-addgame', 'gameshelf-prebuild', 'gameshelf-pipelines'):
        try:
            if subprocess.run(['systemctl', '--user', 'is-active', '--quiet', unit], timeout=10).returncode == 0: return 'a game is being added or prepared'
        except (OSError, subprocess.TimeoutExpired): pass
    games = os.path.join(root, 'Games')
    for g in sorted(os.listdir(games)) if os.path.isdir(games) else []:
        d = os.path.join(games, g, 'Game')
        for n in sorted(os.listdir(d)) if os.path.isdir(d) else []:
            p = os.path.join(d, n)
            if os.path.isfile(p) and os.access(p, os.X_OK) and not n.endswith('.so') and '.' not in n:
                why = storage.busy(p)
                if why: return '%s: %s' % (g, why)
    return ''


def plan(root, dest):
    """-> {'root', 'dest', 'same_drive', 'bytes', 'free'}; Refused with the reason when it can't be done"""
    root, dest = os.path.abspath(root), os.path.abspath(os.path.expanduser(dest))
    if not os.path.isfile(os.path.join(root, 'layout')): raise Refused('%s is not a Game Shelf folder' % root)
    if dest == root: raise Refused('That is where the folder is now')
    if dest.startswith(root + os.sep): raise Refused('The new place is inside the folder itself')
    if root.startswith(dest + os.sep): raise Refused('The folder is inside that place already: choose a folder of its own')
    if os.path.lexists(dest) and (not os.path.isdir(dest) or os.listdir(dest)): raise Refused('%s exists and is not empty: choose a new folder name' % dest)
    up = os.path.dirname(dest)
    while not os.path.isdir(up) and up != os.path.dirname(up): up = os.path.dirname(up)
    if not os.access(up, os.W_OK | os.X_OK): raise Refused("Game Shelf can't write to %s" % up)
    why = swrpaths.drive_problem(up)
    if why: raise Refused('The folder can\'t go there: %s' % why)
    why = in_use(root)
    if why: raise Refused('The folder is in use (%s): close it first' % why)
    same = os.stat(root).st_dev == os.stat(up).st_dev
    _, total = tree(root)
    free = shutil.disk_usage(up).free
    if not same and free < total + (1 << 30):
        raise Refused('Not enough room there: the folder is %.1f GB, %.1f GB is free' % (total / 1e9, free / 1e9))
    return {'root': root, 'dest': dest, 'same_drive': same, 'bytes': total, 'free': free}


def move(root, dest, apps=None, progress=None):
    p = plan(root, dest); root, dest = p['root'], p['dest']
    os.makedirs(os.path.dirname(dest), exist_ok=True)
    made = not os.path.lexists(dest)
    if p['same_drive']:
        if not made: os.rmdir(dest)
        os.rename(root, dest)
    else:
        done = [0]
        def copy(src, dst):
            shutil.copy2(src, dst, follow_symlinks=False)
            if not os.path.islink(src):
                done[0] += os.lstat(src).st_size
                if progress: progress(done[0], p['bytes'])
        try:
            if not made: os.rmdir(dest)
            shutil.copytree(root, dest, symlinks=True, copy_function=copy)
            a, b = tree(root)[0], tree(dest)[0]
            if a != b:
                diff = sorted(set(a.items()) ^ set(b.items()))[:3]
                raise Refused('The copy does not match the original (%s): the original is untouched' % ', '.join(str(d[0]) for d in diff))
        except BaseException:
            if os.path.isdir(dest): shutil.rmtree(dest, ignore_errors=True)
            raise
        shutil.rmtree(root)
    r = adopt(dest, apps, old=root)
    r.update(p)
    return r


def main():
    args = sys.argv[1:]
    def opt(name):
        if name in args:
            i = args.index(name); v = args[i + 1]; del args[i:i + 2]; return v
    apps = opt('--apps'); show = '--progress' in args
    if show: args.remove('--progress')
    last = [0]
    def progress(done, of):
        if done - last[0] >= (64 << 20) or done == of:
            last[0] = done; print(json.dumps({'copied': done, 'of': of}), flush=True)
    try:
        if len(args) == 3 and args[0] == 'plan': out = plan(args[1], args[2])
        elif len(args) == 3 and args[0] == 'move': out = move(args[1], args[2], apps, progress if show else None)
        elif len(args) == 2 and args[0] == 'adopt': out = adopt(args[1], apps)
        else:
            print(__doc__, file=sys.stderr); return 2
    except Refused as e:
        print(str(e), file=sys.stderr); print(json.dumps({'ok': False, 'error': str(e)})); return 1
    except OSError as e:
        print('%s' % e, file=sys.stderr); print(json.dumps({'ok': False, 'error': str(e)})); return 1
    out['ok'] = True
    print(json.dumps(out)); return 0


if __name__ == '__main__': sys.exit(main())
