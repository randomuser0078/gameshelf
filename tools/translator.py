#!/usr/bin/env python3
"""translator: the shader translator a game runs, as a CHECKED PAIR with its runtime (2026-12-01, paths step 4, option C).

    translator.py                 the repository translator's hash, and whether it is installed
    translator.py --install       install it (what runtime_check does before a check)
    translator.py --verify HASH   recompute an installed translator's hash (exit 1 when it changed)
    translator.py --for NAME MD5  the translator a game NAME whose runtime has md5 MD5 gets (what prelaunch.py asks)
    translator.py --prune [--yes] the installed translators no game's runtime (or .prev- rollback copy) leads to: listed; --yes removes them

The live translator is tools/nxshader (nxs_live.py and the rest) plus runtime/nvn/gfx/dmsh_abi.h, which it reads beside itself
when it is not inside the repository. Before 2026-12-01 every game folder had its own copy (8 copies that drifted).

Now: runtime_check.py installs the repository's translator, sealed, as $SWR_GAMES/translators/<hash>/ (a new folder per content;
an installed one is never changed), runs the check with SWR_NXSHADER pointing at it, and records the hash next to the runtime's
verdict in bin/runtime-checks.json. run-game asks prelaunch.py which translator the game's runtime passed with and exports
SWR_NXSHADER; the runtime (nvn_hook.c) takes that folder first. So a translator edit in the repository reaches the games only
through a check, together with the runtime it was checked with.

Which translator a game gets (for_runtime; 2026-12-02, the per-game copies retired):
  1. the one its runtime passed its check with (runtime-checks.json 'translator'), installed intact;
  2. else the one that runtime RAN WITH in that game folder before checked pairs existed (translators/ran-with.json,
     {game: {runtime md5: hash}}): the per-game copies were sealed here on 2026-12-02 for the .prev- runtimes a rollback
     can bring back, so a rollback gets its own partner, not a newer translator it never ran with;
  3. else the newest checked translator (a runtime nobody checked: a development build, or a game built before its check);
  4. else, when no check has ever run (a fresh install), the repository's translator, installed sealed (said: unchecked).
The build-time shader prebuild (prebuild_all.py, addgame.py) translates with the same folder, so its cache entries carry
the chain the game looks for.
Builds into SWR_GAMES no longer get a copy of the translator (switchrecomp.py copy_nxshader); builds elsewhere still do.

The hash covers every file but __pycache__/*.pyc and python.path (an interpreter hint the build writes), names and contents.
"""
import hashlib, json, os, re, shutil, sys

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(HERE, 'tools'))
import swrpaths

SRC = os.path.join(HERE, 'tools', 'nxshader')
ABI_H = os.path.join(HERE, 'runtime', 'nvn', 'gfx', 'dmsh_abi.h')
ROOT = swrpaths.TRANSLATORS   # <games>/translators, or System/Translators in a one-folder install (b45)
SKIP = {'python.path'}
CHECKS = os.path.join(HERE, 'bin', 'runtime-checks.json')
RAN_WITH = os.path.join(ROOT, 'ran-with.json')
HASH_NAME = re.compile(r'^[0-9a-f]{16}$')


def _files(folder, extra=()):
    """[(relative path, absolute path)] of a translator folder, sorted; extra = more (relative, absolute) pairs"""
    out = list(extra)
    for base, dirs, names in os.walk(folder):
        dirs[:] = sorted(d for d in dirs if d != '__pycache__')
        for n in names:
            if n in SKIP or n.endswith('.pyc'): continue
            p = os.path.join(base, n)
            if os.path.islink(p) or not os.path.isfile(p): continue
            out.append((os.path.relpath(p, folder).replace(os.sep, '/'), p))
    return sorted(set(out))


def _hash(files):
    h = hashlib.sha256()
    for rel, p in files:
        h.update(rel.encode() + b'\0')
        with open(p, 'rb') as f: data = f.read()
        h.update(b'%d\0' % len(data)); h.update(data)
    return h.hexdigest()[:16]


def repo_files():
    extra = [('dmsh_abi.h', ABI_H)] if os.path.isfile(ABI_H) else []
    return _files(SRC, extra)


def repo_hash():
    return _hash(repo_files())


def path_for(h):
    return os.path.join(ROOT, h)


def verify(h):
    """True when translators/<h> is there, has nxs_live.py and still hashes to h"""
    p = path_for(h)
    return os.path.isfile(os.path.join(p, 'nxs_live.py')) and _hash(_files(p)) == h


def _seal(files):
    """-> (hash, folder): files [(relative, absolute)] installed sealed as translators/<hash> (an existing intact one is kept)"""
    if not any(rel == 'nxs_live.py' for rel, _ in files): raise RuntimeError('not a translator: no nxs_live.py')
    h = _hash(files); dst = path_for(h)
    if os.path.isdir(dst):
        if verify(h): return h, dst
        raise RuntimeError('%s is there but no longer matches its hash: move it aside (it was changed by hand?)' % dst)
    os.makedirs(ROOT, exist_ok=True)
    tmp = os.path.join(ROOT, '.installing-' + h)
    if os.path.isdir(tmp) and os.path.dirname(os.path.abspath(tmp)) == os.path.abspath(ROOT) and not os.path.islink(tmp):
        shutil.rmtree(tmp)   # an earlier install that stopped half way
    for rel, src in files:
        out = os.path.join(tmp, *rel.split('/'))
        os.makedirs(os.path.dirname(out), exist_ok=True)
        shutil.copy2(src, out)
    if _hash(_files(tmp)) != h: raise RuntimeError('the copy in %s does not match its source (changed while copying?)' % tmp)
    os.rename(tmp, dst)
    return h, dst


def install():
    """-> (hash, folder) of the repository's translator, installed sealed"""
    if not os.path.isfile(os.path.join(SRC, 'nxs_live.py')): raise RuntimeError('no translator in %s' % SRC)
    return _seal(repo_files())


def adopt(folder):
    """-> (hash, folder): an existing translator folder (a game's old copy, dmsh_abi.h inside) installed sealed as it is"""
    return _seal(_files(folder))


def _load(path):
    try:
        with open(path, encoding='utf-8') as f: d = json.load(f)
        return d if isinstance(d, dict) else {}
    except (OSError, ValueError): return {}


def checks():
    return _load(CHECKS)


def ran_with():
    return _load(RAN_WITH)


def record_ran_with(game, rmd5, h):
    """notes that game ran runtime rmd5 with translator h (written whole, then renamed: never half a file)"""
    d = ran_with(); d.setdefault(game, {})[rmd5] = h
    os.makedirs(ROOT, exist_ok=True)
    tmp = RAN_WITH + '.tmp'
    with open(tmp, 'w', encoding='utf-8') as f: json.dump(d, f, indent=1, sort_keys=True); f.write('\n')
    os.replace(tmp, RAN_WITH)


def newest_checked(c=None):
    """the translator of the newest check that passed or warned with one, installed intact; None when there is none"""
    c = checks() if c is None else c
    for rmd5, e in sorted(c.items(), key=lambda kv: str(kv[1].get('date', '')), reverse=True):
        h = e.get('translator')
        if h and (e.get('translators') or {}).get(h, 'pass') in ('pass', 'warn') and verify(h): return h
    return None


def for_runtime(game, rmd5):
    """-> (folder or None, why): the translator game gets with the runtime whose md5 is rmd5 (order: see the top of this file)"""
    c = checks(); note = ''
    h = c.get(rmd5, {}).get('translator')
    if h:
        if verify(h): return path_for(h), 'translator %s (checked with runtime %s)' % (h[:8], rmd5[:8])
        note = 'translator %s (checked with runtime %s) is missing or was changed; ' % (h[:8], rmd5[:8])
    h = ran_with().get(game, {}).get(rmd5)
    if h and verify(h): return path_for(h), note + 'translator %s (the one %s ran runtime %s with before checked pairs)' % (h[:8], game, rmd5[:8])
    h = newest_checked(c)
    if h: return path_for(h), note + 'runtime %s has no checked translator: the newest checked one, %s' % (rmd5[:8], h[:8])
    try:   # no check has ever run here (a fresh install): the repository's translator, sealed, so the game still has one
        h, p = install()
        return p, note + 'no checked translator here yet: the repository\'s, %s (unchecked)' % h[:8]
    except Exception as e:
        return None, note + 'no translator could be installed (%s: %s): the copy beside the game, if there is one' % (type(e).__name__, e)


def game_runtimes(games=None):
    """{(game name, runtime md5)} of every game in SWR_GAMES (a <Name> beside <Name>.ini, one folder deep, checks/ left out)
    and of its <Name>.prev-* rollback copies"""
    games = games or swrpaths.GAMES; out = set()
    for base in [games] + [os.path.join(games, d) for d in sorted(os.listdir(games)) if d != 'checks' and d != 'translators']:
        if not os.path.isdir(base) or os.path.islink(base): continue
        for n in sorted(os.listdir(base)):
            if not n.endswith('.ini'): continue
            name = n[:-4]; exe = os.path.join(base, name)
            if not os.path.isfile(exe): continue
            for f in [exe] + [os.path.join(base, x) for x in sorted(os.listdir(base)) if x.startswith(name + '.prev-')]:
                if os.path.isfile(f) and not os.path.islink(f): out.add((name, _md5(f)))
    import gamepaths   # b45: games in their own <Title>/Game folder (the loop above finds none of them: their .ini is in Settings)
    for gp in gamepaths.games_in(games):
        if gp.layout != 2: continue
        prevs = [os.path.join(gp.older, x) for x in sorted(os.listdir(gp.older)) if x.startswith(gp.name + '.prev-')] if os.path.isdir(gp.older) else []
        for f in [gp.exe] + prevs:
            if os.path.isfile(f) and not os.path.islink(f): out.add((gp.name, _md5(f)))
    return out


def _md5(path):
    m = hashlib.md5()
    with open(path, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''): m.update(b)
    return m.hexdigest()


def kept_on_purpose():
    """{hash: why} from ROOT/kept.json (2026-12-11): translators kept for debugging, e.g. the only way to rebuild an old generation
    of a game's shaders byte for byte once its cache copy is gone; prune never lists them"""
    try:
        with open(os.path.join(ROOT, 'kept.json')) as f: d = json.load(f)
    except (OSError, ValueError):
        return {}
    return {h: str(w) for h, w in d.items() if HASH_NAME.match(h)} if isinstance(d, dict) else {}


def prune(remove=False):
    """-> (kept {hash: why}, unused [hash]): the installed translators some game's runtime or rollback copy leads to, the newest
    checked one and the repository's are kept; the rest are listed, and removed when remove is True"""
    keep = {}
    for game, rmd5 in game_runtimes():
        p, why = for_runtime(game, rmd5)
        if p: keep.setdefault(os.path.basename(p), '%s %s: %s' % (game, rmd5[:8], why))
    h = newest_checked()
    if h: keep.setdefault(h, 'the newest checked one')
    keep.setdefault(repo_hash(), 'the repository\'s (a check may be using it)')
    for h, why in kept_on_purpose().items(): keep.setdefault(h, 'kept on purpose: %s' % why)
    unused = []
    if os.path.isdir(ROOT):
        for n in sorted(os.listdir(ROOT)):
            p = os.path.join(ROOT, n)
            if HASH_NAME.match(n) and n not in keep and os.path.isdir(p) and not os.path.islink(p): unused.append(n)
    if remove:
        for n in unused: shutil.rmtree(os.path.join(ROOT, n))
    return keep, unused


def main():
    a = sys.argv[1:]
    if a[:1] == ['--install']:
        h, p = install(); print('%s %s' % (h, p)); return 0
    if a[:1] == ['--verify'] and len(a) == 2:
        ok = verify(a[1]); print('%s: %s' % (a[1], 'intact' if ok else 'MISSING OR CHANGED')); return 0 if ok else 1
    if a[:1] == ['--for'] and len(a) == 3:
        p, why = for_runtime(a[1], a[2]); print(why); print(p or '-'); return 0 if p else 1
    if a[:1] == ['--prune'] and a[1:] in ([], ['--yes']):
        keep, unused = prune(remove=a[1:] == ['--yes'])
        for h, why in sorted(keep.items()): print('keep   %s  %s' % (h, why))
        for h in unused: print('%s %s' % ('removed' if a[1:] else 'unused ', h))
        if unused and not a[1:]: print('(--prune --yes removes the unused ones)')
        return 0
    if a: sys.exit(__doc__)
    h = repo_hash(); print('repository translator %s: %s' % (h, 'installed at ' + path_for(h) if os.path.isdir(path_for(h)) else 'not installed yet'))
    return 0


if __name__ == '__main__':
    sys.exit(main())
