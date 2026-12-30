#!/usr/bin/env python3
"""prelaunch: what run-game does before a game starts, and after a start that failed at once.

    prelaunch.py <dir/Name>              runtime swap (if one is due) + save snapshot; prints what it did
    prelaunch.py <dir/Name> --rollback   the runtime swapped in by the last prelaunch back out (the game did not start with it)
    prelaunch.py <dir/Name> --list-saves      the save snapshots as JSON, newest first (Game Shelf's Saves panel)
    prelaunch.py <dir/Name> --restore <name>  that snapshot becomes the save; the save it replaces is kept as a snapshot of its own
    prelaunch.py <dir/Name> --export-save <file.tar.gz> --title-id <id> [--title <name>]
                                              the save into one file to keep or move (b28): save/ and gameshelf-save.json (which
                                              game it is), written beside as .part and renamed when whole
    prelaunch.py <dir/Name> --import-save <file.tar.gz> --title-id <id>
                                              an exported save of the same game becomes the save, through --restore: the save it
                                              replaces is kept as a snapshot (and the imported one stays listed too)
    prelaunch.py <dir/Name> --translator      the shader translator folder for this game's runtime (run-game exports it as
                                              SWR_NXSHADER): a 'prelaunch: ...' line, then SWR_NXSHADER=<folder> (none only when no
                                              translator is installed at all: then the copy beside the game, if any)

Where the save, its snapshots and the kept runtime copies are depends on the game's folder layout (tools/gamepaths.py, b45);
the names below are the old layout's.

Runtime swap: a game's executable is a copy of the runtime (bin/runtime_linux_x11; the game's own code is <Name>_code.so,
which the runtime checks: code of a newer ABI than the runtime is refused). When the runtime was built after the game's copy
and differs from it, the copy is kept as <Name>.prev-<md5 first 8> and the runtime copied in. <Name>.swap.json records the
swap for --rollback. A runtime written less than SETTLE_S ago is left alone (it may be a build in progress), and so is one
tools/runtime_check.py has not passed (bin/runtime-checks.json: pass or warn; PRELAUNCH_ANY_RUNTIME=1 takes any).
In a release (bin/release-runtime.json names the runtime it was made with) every game takes that runtime: release_runtime().

Save snapshot: <Name>_data/save is copied (reflinks on btrfs: nearly free) to <Name>_data/save-snapshots/<YYYYmmdd-HHMMSS>
when it changed since the newest snapshot; the newest KEEP are kept. Only folders named like a snapshot, directly inside
that snapshots folder, are ever removed. A game whose save folder is empty or missing gets none.
"""
import datetime, hashlib, io, json, os, re, shutil, subprocess, sys, tarfile, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gamepaths   # b45: the game's folders in either layout
import cheats_launch   # cheats that are an edit of the save file, made at a start

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RUNTIME = os.path.join(HERE, 'bin', 'runtime_linux_x11')
SETTLE_S = 60
KEEP = 10
SNAP_NAME = re.compile(r'^\d{8}-\d{6}$')
CHEAT_BACKUP = re.compile(r'^before-cheats-\d{8}-\d{6}$')   # cheats_prepare: the no-cheats snapshot. Never pruned; listed first, with a label
CHEATS_USED = 'cheats-used'      # in the game's data folder: written by the runtime the first time any cheat is switched on or gives something
EXPORT_MANIFEST = 'gameshelf-save.json'
IMPORT_MAX_BYTES = 4 << 30      # an imported save, unpacked (the largest of the 7 games' saves is a few MB)
IMPORT_MAX_FILES = 100000


def md5(path):
    h = hashlib.md5()
    with open(path, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''): h.update(b)
    return h.hexdigest()


def release_runtime():
    """the md5 of the runtime a release was made with (bin/release-runtime.json, written by make_release.py, which refuses a
    runtime without a passed check), else ''. In a release every game takes that runtime at its next start, whatever the
    file times say and whether or not the game was one of those checked (2026-12-18, decided: the release is the
    checked unit; before, a release shipped no check record, so no game ever took a new runtime, and inside an AppImage
    every file's time is 0). A start that fails at once still puts the old one back (--rollback)."""
    try:
        with open(os.path.join(HERE, 'bin', 'release-runtime.json'), encoding='utf-8') as f: return str(json.load(f).get('md5', ''))
    except (OSError, ValueError, AttributeError): return ''


def swap_due(exe):
    """-> (old md5, new md5, None) when the game's next start swaps bin/runtime_linux_x11 in (swap_runtime's rules, nothing
    changed), else (old md5 or None, None, why or None). Used by swap_runtime and by prepare_game (a19, 2026-12-04: the
    catch-up translates shaders for the runtime the game WILL run, not the one it has until its next start)."""
    if not os.path.isfile(RUNTIME) or not os.path.isfile(exe): return None, None, None
    if time.time() - os.path.getmtime(RUNTIME) < SETTLE_S: return None, None, None
    released = release_runtime()
    if not released and os.path.getmtime(RUNTIME) <= os.path.getmtime(exe): return None, None, None   # the game's copy is as new or newer (a test build put there by hand)
    old, new = md5(exe), md5(RUNTIME)
    if old == new: return old, None, None
    if os.environ.get('PRELAUNCH_ANY_RUNTIME') != '1' and released != new:
        try:
            with open(os.path.join(HERE, 'bin', 'runtime-checks.json'), encoding='utf-8') as f: checked = json.load(f).get(new, {})
        except (OSError, ValueError): checked = {}
        if checked.get('verdict') not in ('pass', 'warn'):
            return old, None, 'a newer runtime (%s) is built but %s: the game keeps its own (tools/runtime_check.py)' % (
                new[:8], 'failed its check' if checked.get('verdict') == 'fail' else 'is not checked yet')
        # a check of some games only (runtime_check --games) says nothing about the others (2026-12-01)
        mine = checked.get('games', {}).get(os.path.basename(exe), {}).get('verdict')
        if mine not in ('pass', 'warn'):
            return old, None, 'a newer runtime (%s) passed its check without this game in it: the game keeps its own' % new[:8]
    try:   # a runtime that failed to start this game once is not tried again (a newer build is)
        with open(exe + '.swap.json', encoding='utf-8') as f: last = json.load(f)
        if last.get('rolledBack') and last.get('newMd5') == new: return old, None, None
    except (OSError, ValueError): pass
    return old, new, None


def swap_runtime(exe):
    old, new, why = swap_due(exe)
    if not new: return why
    keep = gamepaths.of(exe).prev(old[:8])
    os.makedirs(os.path.dirname(keep), exist_ok=True)
    if not os.path.exists(keep): shutil.copy2(exe, keep)
    tmp = exe + '.swap-tmp'
    shutil.copy2(RUNTIME, tmp); os.chmod(tmp, 0o755); os.replace(tmp, exe)
    with open(exe + '.swap.json', 'w', encoding='utf-8') as f:
        json.dump({'old': keep, 'oldMd5': old, 'newMd5': new, 'time': datetime.datetime.now().isoformat(timespec='seconds')}, f, indent=1)
    return 'runtime updated (%s -> %s), the old one kept as %s' % (old[:8], new[:8], os.path.basename(keep))


def rollback(exe):
    try:
        with open(exe + '.swap.json', encoding='utf-8') as f: s = json.load(f)
    except (OSError, ValueError): return None
    if s.get('rolledBack') or not os.path.isfile(s.get('old', '')) or md5(exe) != s.get('newMd5'): return None
    tmp = exe + '.swap-tmp'
    shutil.copy2(s['old'], tmp); os.chmod(tmp, 0o755); os.replace(tmp, exe)
    s['rolledBack'] = datetime.datetime.now().isoformat(timespec='seconds')
    with open(exe + '.swap.json', 'w', encoding='utf-8') as f: json.dump(s, f, indent=1)
    return 'the new runtime (%s) did not start the game: back on %s' % (s['newMd5'][:8], os.path.basename(s['old']))


def translator_for(exe, upcoming=False):
    """-> (folder or None, why): the translator this game gets with its runtime (tools/translator.py for_runtime: the one its
    runtime passed its check with; else the one that runtime ran with in this folder before checked pairs; else the newest checked).
    upcoming=True: with the runtime the game's NEXT start will have (swap_due), for work done ahead of that start."""
    sys.path.insert(0, os.path.join(HERE, 'tools'))
    import translator
    rmd5, note = md5(exe), ''
    if upcoming:
        old, new, _ = swap_due(exe)
        if new: rmd5, note = new, 'for runtime %s, which the next start brings (the game has %s): ' % (new[:8], old[:8])
    path, why = translator.for_runtime(os.path.basename(exe), rmd5)
    return path, note + why


def tree_sig(root):
    sig = []
    for base, dirs, names in os.walk(root):
        dirs.sort()
        for n in sorted(names):
            p = os.path.join(base, n)
            try: st = os.stat(p)
            except OSError: continue
            sig.append((os.path.relpath(p, root), st.st_size, st.st_mtime_ns))
    return sig


def snapshot_saves(exe):
    gp = gamepaths.of(exe); save = gp.save; snaps = gp.snapshots
    if not os.path.isdir(save) or not any(os.scandir(save)): return None
    os.makedirs(snaps, exist_ok=True)
    have = sorted(n for n in os.listdir(snaps) if SNAP_NAME.match(n) and os.path.isdir(os.path.join(snaps, n)))
    if have:
        if tree_sig(save) == tree_sig(os.path.join(snaps, have[-1])): return None   # unchanged since the newest (cp -a keeps the times)
    name = datetime.datetime.now().strftime('%Y%m%d-%H%M%S')
    dst = os.path.join(snaps, name)
    if os.path.exists(dst): return None
    r = subprocess.run(['cp', '-a', '--reflink=auto', save, dst], capture_output=True, text=True)
    if r.returncode != 0: return 'save snapshot failed: %s' % r.stderr.strip()[:200]
    have.append(name)
    for old in have[:-KEEP]:
        p = os.path.join(snaps, old)
        if SNAP_NAME.match(old) and os.path.dirname(p) == snaps and not os.path.islink(p): shutil.rmtree(p)
    return 'saves snapshotted to %s' % os.path.relpath(dst, gp.root)


def cheats_prepare(exe):
    """Cheats (runtime/cheats.c). With cheats=1 in the game's ini: the save as it is before the first start with cheats
    is kept for good as <snapshots>/before-cheats-<time> (once; --restore before-cheats-<time> brings it back), and the title's
    cheats table (profiles/<title id>/cheats.tsv) is put into the game's data folder when it differs"""
    gp = gamepaths.of(exe)
    try:
        with open(gp.ini, encoding='utf-8', errors='replace') as f: on = bool(re.search(r'^\s*cheats\s*=\s*1\s*$', f.read(), re.M))
    except OSError: on = False
    if not on: return None
    said = []
    save = gp.save; snaps = gp.snapshots
    if os.path.isdir(save) and any(os.scandir(save)):
        os.makedirs(snaps, exist_ok=True)
        have = sorted(n for n in os.listdir(snaps) if CHEAT_BACKUP.match(n) and os.path.isdir(os.path.join(snaps, n)))
        used = os.path.exists(os.path.join(gp.data, CHEATS_USED))
        # Until a cheat has really been used the snapshot follows the save (taken again at a start when the save changed), so it is
        # the save of the last start before the first cheat. From the first use on it is frozen for good.
        stale = bool(have) and not used and tree_sig(os.path.join(snaps, have[-1])) != tree_sig(save)
        if not have or stale:
            dst = os.path.join(snaps, 'before-cheats-' + datetime.datetime.now().strftime('%Y%m%d-%H%M%S'))
            while os.path.exists(dst): time.sleep(1); dst = os.path.join(snaps, 'before-cheats-' + datetime.datetime.now().strftime('%Y%m%d-%H%M%S'))
            r = subprocess.run(['cp', '-a', '--reflink=auto', save, dst], capture_output=True, text=True)
            if r.returncode != 0: return 'the save could not be kept before cheats (%s): cheats stay as they are, the save has NO backup' % r.stderr.strip()[:200]
            said.append('the save from before cheats is kept as %s (the no-cheats snapshot)' % os.path.basename(dst))
            for old in have:      # the older copy it replaces (only while no cheat was ever used)
                q = os.path.join(snaps, old)
                if CHEAT_BACKUP.match(old) and os.path.dirname(q) == snaps and not os.path.islink(q) and q != dst: shutil.rmtree(q)
    tid = None
    try:
        with open(os.path.join(gp.data, 'game.tsv'), encoding='utf-8', errors='replace') as f:
            m = re.search(r'^title_id\s+([0-9A-Fa-f]{16})\s*$', f.read(), re.M); tid = m and m.group(1).upper()
    except OSError: pass
    src = tid and os.path.join(HERE, 'profiles', tid, 'cheats.tsv')
    dst = os.path.join(gp.data, 'cheats.tsv')
    if src and os.path.isfile(src):
        try: same = open(src, 'rb').read() == open(dst, 'rb').read()
        except OSError: same = False
        if not same:
            shutil.copyfile(src, dst + '.new'); os.replace(dst + '.new', dst)
            said.append('cheats table put in')
    # a cheat that is an edit of the save file (tools/cheats_launch.py): made here, at the start, while its row is On in the ini
    try:
        with open(gp.ini, encoding='utf-8', errors='replace') as f: m = re.search(r'^\s*cheat_on\s*=\s*(.*?)\s*$', f.read(), re.M)
    except OSError: m = None
    wanted = [x.split(':')[0] for x in m.group(1).split(',')] if m else []
    if tid == cheats_launch.MKW_TID and 'unlock' in wanted and os.path.isdir(save):
        r = cheats_launch.mkw_unlock(save, gp.data, os.path.join(HERE, 'profiles', tid, 'unlock.tsv'))
        if r: said.append(r)
    return '; '.join(said) or None


def list_saves(exe):
    gp = gamepaths.of(exe); snaps = gp.snapshots
    out = []
    if os.path.isdir(snaps):
        for n in sorted(os.listdir(snaps), reverse=True):
            p = os.path.join(snaps, n)
            pinned = bool(CHEAT_BACKUP.match(n))
            if not (SNAP_NAME.match(n) or pinned) or not os.path.isdir(p): continue
            size = sum(os.path.getsize(os.path.join(b, f)) for b, _, fs in os.walk(p) for f in fs)
            files = tree_sig(p)
            newest = max((m for _, _, m in files), default=0)
            out.append({'name': n, 'taken': datetime.datetime.strptime(n[-15:], '%Y%m%d-%H%M%S').isoformat(), 'bytes': size,
                        'files': len(files), 'saved': datetime.datetime.fromtimestamp(newest / 1e9).isoformat(timespec='seconds') if newest else ''})
            if pinned: out[-1].update(label='No-cheats snapshot', pinned=True)      # the save from before the first cheat: kept for good
    out.sort(key=lambda s: not s.get('pinned'))      # the no-cheats snapshot first, the rest newest first as before
    cur = gp.save
    same = tree_sig(cur) if os.path.isdir(cur) else None
    for s in out: s['current'] = same is not None and tree_sig(os.path.join(snaps, s['name'])) == same
    return out


def not_running(exe):
    if subprocess.run(['pgrep', '-x', os.path.basename(exe)[:15]], capture_output=True).returncode == 0:
        raise SystemExit('%s is running: close it first' % os.path.basename(exe))


def export_save(exe, dest, title_id, title=''):
    """the save as one .tar.gz (b28): gameshelf-save.json first (which game, when), then save/ with its files' times"""
    save = gamepaths.of(exe).save
    if not os.path.isdir(save) or not os.listdir(save): raise SystemExit('there is no save to export yet')
    not_running(exe)
    files = tree_sig(save)
    manifest = json.dumps({'format': 1, 'title_id': title_id.lower(), 'title': title, 'files': len(files),
                           'bytes': sum(n for _, n, _ in files),
                           'exported': datetime.datetime.now().isoformat(timespec='seconds')}, indent=1).encode()
    part = dest + '.part'
    try:
        with tarfile.open(part, 'w:gz') as t:
            info = tarfile.TarInfo(EXPORT_MANIFEST); info.size = len(manifest); info.mtime = int(time.time()); info.mode = 0o644
            t.addfile(info, io.BytesIO(manifest))
            t.add(save, arcname='save')
        os.replace(part, dest)
    except OSError as e:
        if os.path.isfile(part): os.remove(part)
        raise SystemExit('could not write %s (%s)' % (dest, e.strerror or e))
    return 'exported the save (%d files) to %s' % (len(files), dest)


def import_save(exe, src, title_id):
    """an exported save (export_save) of this game becomes the save: unpacked into a new snapshot, checked, then restore()"""
    try: t = tarfile.open(src, 'r:gz')
    except (OSError, tarfile.TarError): raise SystemExit('%s is not a save exported by Game Shelf' % os.path.basename(src))
    with t:
        try: members = t.getmembers()
        except (OSError, tarfile.TarError, EOFError): raise SystemExit('%s is damaged (cut short?)' % os.path.basename(src))
        man = next((m for m in members if m.name == EXPORT_MANIFEST and m.isfile() and m.size < 65536), None)
        if man is None: raise SystemExit('%s is not a save exported by Game Shelf' % os.path.basename(src))
        try: info = json.loads(t.extractfile(man).read())
        except ValueError: raise SystemExit('%s is not a save exported by Game Shelf' % os.path.basename(src))
        if info.get('format') != 1: raise SystemExit('this save was exported by a newer Game Shelf')
        if str(info.get('title_id', '')).lower() != title_id.lower():
            raise SystemExit('this save is from another game (%s)' % (info.get('title') or info.get('title_id') or 'unknown'))
        keep, size = [], 0
        for m in members:
            if m is man: continue
            parts = m.name.split('/')
            if parts[0] != 'save' or '..' in parts or m.name.startswith('/') or not (m.isfile() or m.isdir()):
                raise SystemExit('%s holds something other than a save (%s)' % (os.path.basename(src), m.name[:80]))
            size += m.size; keep.append(m)
        if not any(m.isfile() for m in keep): raise SystemExit('%s holds no save files' % os.path.basename(src))
        if size > IMPORT_MAX_BYTES or len(keep) > IMPORT_MAX_FILES: raise SystemExit('%s is far too large for a save' % os.path.basename(src))
        not_running(exe)
        snaps = gamepaths.of(exe).snapshots
        os.makedirs(snaps, exist_ok=True)
        name = datetime.datetime.now().strftime('%Y%m%d-%H%M%S')
        while os.path.exists(os.path.join(snaps, name)):
            time.sleep(1); name = datetime.datetime.now().strftime('%Y%m%d-%H%M%S')
        work = os.path.join(snaps, name + '.importing')   # not a snapshot name: never listed, never pruned
        if os.path.exists(work): raise SystemExit('%s is in the way (an earlier import stopped?)' % work)
        os.mkdir(work)
        try:
            t.extractall(work, members=keep, filter='data')
            os.rename(os.path.join(work, 'save'), os.path.join(snaps, name))
            os.rmdir(work)
        except (OSError, tarfile.TarError, EOFError) as e:
            if os.path.isdir(work) and os.path.dirname(work) == snaps: shutil.rmtree(work)
            raise SystemExit('could not unpack %s (%s)' % (os.path.basename(src), e))
    return 'imported %s as snapshot %s; %s' % (os.path.basename(src), name, restore(exe, name))


def restore(exe, name):
    """the snapshot <name> becomes the save. Nothing is deleted: the save it replaces moves into the snapshots (named by the time now)"""
    name = os.path.basename(name)
    gp = gamepaths.of(exe); snaps = gp.snapshots; src = os.path.join(snaps, name); save = gp.save
    if not (SNAP_NAME.match(name) or CHEAT_BACKUP.match(name)) or not os.path.isdir(src): raise SystemExit('no snapshot %s' % name)
    not_running(exe)
    staged = save + '.restoring'
    if os.path.exists(staged): raise SystemExit('%s is in the way (an earlier restore stopped?)' % staged)
    r = subprocess.run(['cp', '-a', '--reflink=auto', src, staged], capture_output=True, text=True)
    if r.returncode != 0: raise SystemExit('copy failed: %s' % r.stderr.strip()[:200])
    if os.path.isdir(save) and any(os.scandir(save)):
        keep = os.path.join(snaps, datetime.datetime.now().strftime('%Y%m%d-%H%M%S'))
        while os.path.exists(keep): time.sleep(1); keep = os.path.join(snaps, datetime.datetime.now().strftime('%Y%m%d-%H%M%S'))
        os.rename(save, keep)
        kept = os.path.basename(keep)
    else:
        if os.path.isdir(save): os.rmdir(save)   # empty
        kept = None
    os.rename(staged, save)
    return 'restored the save of %s%s' % (name, '; the one it replaced is kept as %s' % kept if kept else '')


def main():
    if len(sys.argv) < 2: sys.exit(__doc__)
    exe = os.path.abspath(sys.argv[1])
    if '--list-saves' in sys.argv[2:]:
        print(json.dumps(list_saves(exe))); return 0
    if '--restore' in sys.argv[2:]:
        i = sys.argv.index('--restore')
        if i + 1 >= len(sys.argv): sys.exit('--restore <snapshot name>')
        print('prelaunch: ' + restore(exe, sys.argv[i + 1])); return 0
    def arg(flag):
        i = sys.argv.index(flag)
        if i + 1 >= len(sys.argv): sys.exit('%s needs a value' % flag)
        return sys.argv[i + 1]
    if '--export-save' in sys.argv[2:] or '--import-save' in sys.argv[2:]:
        if '--title-id' not in sys.argv: sys.exit('--title-id <id> is needed')
        tid = arg('--title-id')
        if '--export-save' in sys.argv[2:]:
            print('prelaunch: ' + export_save(exe, os.path.abspath(arg('--export-save')), tid, arg('--title') if '--title' in sys.argv else ''))
        else:
            print('prelaunch: ' + import_save(exe, os.path.abspath(arg('--import-save')), tid))
        return 0
    if '--translator' in sys.argv[2:]:
        try: path, why = translator_for(exe)
        except Exception as e: path, why = None, 'translator lookup failed (%s: %s): the copy in the game folder' % (type(e).__name__, e)
        print('prelaunch: ' + why)
        if path: print('SWR_NXSHADER=' + path)
        return 0
    if '--rollback' in sys.argv[2:]:
        msg = rollback(exe)
        if msg: print('prelaunch: ' + msg)
        return 0
    for step in (swap_runtime, snapshot_saves, cheats_prepare):
        try:
            msg = step(exe)
            if msg: print('prelaunch: ' + msg)
        except Exception as e:   # never stops a launch
            print('prelaunch: %s skipped (%s: %s)' % (step.__name__, type(e).__name__, e))
    return 0


if __name__ == '__main__':
    sys.exit(main())
