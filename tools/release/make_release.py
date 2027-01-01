#!/usr/bin/env python3
"""make_release.py: one self-contained Game Shelf folder, ready to test before anything is posted (2026-12-02, checklist a8).

    python3 tools/release/make_release.py [--out DIR] [--gameshelf DIR] [--cache DIR] [--pack DIR]

Builds <out>/GameShelf-<date>-<recomp rev>/:
    recomp/      the recompiler as committed (git archive HEAD: nothing local, no keys, caches or games), plus the two programs
                 built on this PC that git doesn't hold (bin/runtime_linux_x11, bin/oozd), plus python/ (the pinned portable
                 Python, pins.json, sha256-checked; tools/swr-python finds it there)
    gameshelf/   Game Shelf's program (built from its committed source) and its LICENSE; it finds ../recomp by itself
    gameshelf.sh starts it
    BUILD-INFO.md   what is in it: versions, every program's glibc / libstdc++ needs against the floor, and what is not ready yet
    SHA256SUMS   every file's SHA-256 (a15): `sha256sum -c SHA256SUMS` in the folder checks a download
The bundled Python is trimmed of what nothing uses (a12: IDLE, Tk, ensurepip; PYTHON_UNUSED), and the finished folder is scanned
by tools/content_guard.py (d7: game data, keys and generated game code, by name and by content) before it is kept.

--pack DIR (a13): the finished folder is then packed into DIR as the two downloads, <name>-x86_64.AppImage (one file to run) and
<name>-x86_64.tar.gz, with their SHA256SUMS (tools/release/pack_release.py; not when the release was refused).

Nothing is downloaded on a player's PC: the Python download happens HERE, once, into --cache, and is checked against
pins.json before use. The release is refused (exit 1, the report says why) when a commit is missing, a pinned file's checksum
is wrong, or something that must never ship is found (keys, game packages, shader caches). Programs over the glibc floor
don't stop the build: they are listed as "not portable yet", and exit is 2, so a real release can't miss them.
"""
import argparse, datetime, hashlib, io, json, os, re, shutil, stat, subprocess, sys, tarfile, urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
PINS = json.load(open(os.path.join(HERE, 'pins.json'), encoding='utf-8'))
sys.path.insert(0, os.path.dirname(HERE))
import swrpaths        # the games folder (SWR_GAMES): releases, their downloads and the old-Linux sandbox live in it
import content_guard   # tools/content_guard.py (d7): game data, keys and generated game code by name AND content


class Refused(Exception): pass


# gameshelf.sh. 2026-12-15: this Qt brings one desktop theme plugin, the portal's (the desktop's own file browser). A desktop that
# names another one in QT_QPA_PLATFORMTHEME (its system Qt's: qt6ct, kde, qtengine...) left this Qt with none, and Export / Import
# opened Qt's plain built-in file browser. So a theme this folder does not hold is replaced by the portal's.
# a13 (2026-12-16): --tool NAME ARGS runs recomp/tools/NAME with the release's Python instead. Game Shelf starts a job that must
# outlive it this way when it runs from the AppImage (<AppImage> --tool addgame.py ...): the job then holds its own mount of the
# AppImage; the shelf's mount goes when the shelf closes, and took the tools away under a running add. The job's own mount is
# taken away by the starter when the tool ends (found the same day: systemd killed the mount helper first, a dead mount stayed).
STARTER = """#!/bin/sh
# Game Shelf from this folder (it finds ./recomp by itself)
here="$(dirname "$(readlink -f "$0")")"
if [ "$1" = --tool ]; then   # one of the tools in recomp/tools, for Game Shelf's own jobs
  tool="$2"
  case "$tool" in ""|*/*) echo "gameshelf.sh: --tool needs the name of a tool in recomp/tools" >&2; exit 2;; esac
  [ -f "$here/recomp/tools/$tool" ] || { echo "gameshelf.sh: no tool $tool" >&2; exit 2; }
  shift 2
  py="$("$here/recomp/tools/swr-python")" || exit 1
  case "$here/" in "${APPDIR:-/nowhere}"/*) ;; *) exec "$py" -u "$here/recomp/tools/$tool" "$@" ;; esac
  # From the AppImage, as a job of its own: when the tool ends (or the job is stopped) systemd ends the AppImage's mount helper
  # before it has unmounted, which left a dead mount in /tmp for every add. So this shell stays, and takes the mount away itself.
  "$py" -u "$here/recomp/tools/$tool" "$@" &
  child=$!
  trap 'kill -TERM "$child" 2>/dev/null' TERM INT HUP
  rc=0
  while kill -0 "$child" 2>/dev/null; do wait "$child"; rc=$?; done
  for f in fusermount3 fusermount; do
    if command -v "$f" >/dev/null 2>&1; then "$f" -u -z "$APPDIR" 2>/dev/null; break; fi
  done
  exit "$rc"
fi
theme="${QT_QPA_PLATFORMTHEME%%:*}"
if [ -z "$theme" ] || [ ! -e "$here/gameshelf/plugins/platformthemes/libq$theme.so" ]; then
  export QT_QPA_PLATFORMTHEME=xdgdesktopportal
fi
exec "$here/gameshelf/gameshelf" "$@"
"""


def run(cmd, cwd=None):
    r = subprocess.run(cmd, cwd=cwd, capture_output=True)
    if r.returncode: raise Refused('%s failed: %s' % (' '.join(cmd[:3]), r.stderr.decode(errors='replace').strip()[-400:]))
    return r.stdout


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''): h.update(b)
    return h.hexdigest()


# d2 (2026-12-11): committed, but never in a release. Screenshots of the games themselves (the upstream README's: Nintendo's and Game
# Freak's pictures, some of games this project never shipped) belong to their makers; the repository's own publishing is d9's call
# 2026-12-18: nor the old Windows-first toolkit's installers. Install.sh and tool/get_deps.py download compilers and can call sudo,
# which SECURITY.md says nothing here does; README.txt is that toolkit's manual; SwitchRecomp starts a program that is not built.
# Nothing a player runs uses them (they stay in the repository for the tests that do).
LEAVE_OUT = {'recomp': ['launcher', 'docs/images/screenshots', 'docs/images/shelf', 'Install.sh', 'Install.bat', 'SwitchRecomp', 'build_runtime.bat', 'scripts',
                        'tool/get_deps.py', 'README.txt', '.github',
                        # the tests (developers'), and the Windows builds of three vendored libraries in a Linux release
                        'tests', 'runtime/av1/win', 'runtime/vp9/win', 'runtime/opus/win']}


def leave_out(dst, which):
    for rel in LEAVE_OUT.get(which, []):
        p = os.path.join(dst, rel)
        if os.path.isdir(p): shutil.rmtree(p)
        elif os.path.exists(p): os.remove(p)


def git_export(repo, dst):
    """the committed tree only (git archive HEAD), and the commit it is"""
    rev = run(['git', 'rev-parse', '--short=8', 'HEAD'], cwd=repo).decode().strip()
    dirty = run(['git', 'status', '--porcelain', '--untracked-files=no'], cwd=repo).decode().strip()
    data = run(['git', 'archive', '--format=tar', 'HEAD'], cwd=repo)
    bad = content_guard.findings(content_guard.tar_members(io.BytesIO(data)))
    if bad: raise Refused('must never ship, but tracked in %s: %s' % (repo, ', '.join('%s (%s)' % (p, '; '.join(w)) for p, w in bad[:5])))
    with tarfile.open(fileobj=io.BytesIO(data)) as t:
        t.extractall(dst, filter='data')
    return rev, dirty


def pinned(key, cache):
    """the pinned download from the cache (fetched once if missing), checked against its sha256"""
    pin = PINS[key]; os.makedirs(cache, exist_ok=True)
    p = os.path.join(cache, pin['file'])
    if not os.path.isfile(p):
        print('  downloading %s (once, into %s)' % (pin['file'], cache))
        tmp = p + '.part'
        with urllib.request.urlopen(pin['url'], timeout=120) as r, open(tmp, 'wb') as f: shutil.copyfileobj(r, f)
        os.replace(tmp, p)
    got = sha256(p)
    if got != pin['sha256']: raise Refused('%s: sha256 %s, pinned %s (not used)' % (p, got, pin['sha256']))
    return p


def ver(s): return tuple(int(x) for x in s.split('.'))


def elf_needs(path):
    """(max GLIBC_, max GLIBCXX_, [NEEDED], [RUNPATH/RPATH entries]) of an ELF file, or None if it isn't one"""
    with open(path, 'rb') as f:
        if f.read(4) != b'\x7fELF': return None
    t = subprocess.run(['objdump', '-T', path], capture_output=True, text=True).stdout
    p = subprocess.run(['objdump', '-p', path], capture_output=True, text=True).stdout
    g = [ver(v) for v in re.findall(r'\bGLIBC_([0-9.]+)', t)]
    x = [ver(v) for v in re.findall(r'\bGLIBCXX_([0-9.]+)', t)]
    rp = [d for m in re.findall(r'(?:RUNPATH|RPATH)\s+(\S+)', p) for d in m.split(':') if d]
    return (max(g) if g else None, max(x) if x else None, re.findall(r'NEEDED\s+(\S+)', p), rp)


def builder_traces(root):
    """[(file, what)] for every file under root that holds the home folder of whoever runs this, or the e-mail address
    their git commits carry. A compiler writes full source paths into a program (assert, __FILE__), and the home folder
    has the builder's name in it; a release must not say who made it unless they chose to."""
    needles = {'home folder': os.path.expanduser('~').encode()}
    for repo in (REPO,):
        r = subprocess.run(['git', '-C', repo, 'config', 'user.email'], capture_output=True, text=True)
        if r.returncode == 0 and '@' in r.stdout: needles['e-mail address'] = r.stdout.strip().encode()
    needles = {k: v for k, v in needles.items() if len(v) >= 6}
    found = []
    for d, _, names in os.walk(root):
        for n in names:
            p = os.path.join(d, n)
            if os.path.islink(p) or not os.path.isfile(p): continue
            with open(p, 'rb') as f: data = f.read()
            for what, needle in needles.items():
                if needle in data: found.append((os.path.relpath(p, root), what))
    return found

def audit(root):
    """every ELF in the release against the floor: [(relative path, glibc, glibcxx, problems)]"""
    floor, xfloor, allowed = ver(PINS['glibc_floor']), ver(PINS['glibcxx_floor']), set(PINS['allowed_libraries'])
    out = []
    for base, dirs, names in os.walk(root):
        dirs.sort()
        for n in sorted(names):
            p = os.path.join(base, n)
            if os.path.islink(p) or not os.path.isfile(p): continue
            if not (os.stat(p).st_mode & stat.S_IXUSR) and not re.search(r'\.so(\.|$)', n): continue
            e = elf_needs(p)
            if not e: continue
            g, x, needed, runpath = e; rel = os.path.relpath(p, root); probs = []
            if g and g > floor: probs.append('needs glibc %s (floor %s)' % ('.'.join(map(str, g)), PINS['glibc_floor']))
            if x and x > xfloor: probs.append('needs libstdc++ %s (floor %s)' % ('.'.join(map(str, x)), PINS['glibcxx_floor']))
            # a library the release itself contains is fine; anything else must be one the system is expected to have
            # ($ORIGIN = the program's own folder, as the loader reads it)
            def present(q):
                q2 = q.replace('$ORIGIN', base).replace('${ORIGIN}', base)
                dirs = [base, os.path.join(root, 'recomp', 'python', 'lib')] + [r.replace('$ORIGIN', base).replace('${ORIGIN}', base) for r in runpath]
                return os.path.isabs(q2) and os.path.exists(q2) or any(os.path.exists(os.path.join(b, q2)) for b in dirs)
            extra = sorted(q for q in set(needed) - allowed if not present(q))
            out.append((rel, g, x, probs, extra))
    return out


# checklist a9 (2026-12-03): instructions only x86-64-v3 processors have (AVX2 = ymm integer work, FMA, F16C). A program that
# has them must check the processor first, or an older one dies with "illegal instruction"; the runtime does (runtime/entry.c,
# its message below). The bundled Python is left out: it picks such code at run time itself
V3_INSN = re.compile(r'\b(vfn?m(add|sub)[0-9]{3}[ps][sd]|vcvtph2ps|vcvtps2ph|vp(add|sub|and|or|xor|cmpeq|shufb|maddubs)[a-z]*\s+%ymm)')
CPU_CHECK_TEXT = b'too old for the game runtime'


def processor_audit(root):
    """[(relative path, uses x86-64-v3 instructions, checks the processor first)] for the ELF files outside recomp/python"""
    out = []
    for base, dirs, names in os.walk(root):
        dirs.sort()
        # the bundled Python and Game Shelf's Qt/SDL2 pick such code at run time themselves (only the program itself is looked at)
        if os.path.relpath(base, root).startswith((os.path.join('recomp', 'python'), os.path.join('gameshelf', 'lib'),
                                                   os.path.join('gameshelf', 'plugins'), os.path.join('gameshelf', 'qml'))): continue
        for n in sorted(names):
            p = os.path.join(base, n)
            if os.path.islink(p) or not os.path.isfile(p): continue
            with open(p, 'rb') as f:
                if f.read(4) != b'\x7fELF': continue
            d = subprocess.run(['objdump', '-d', '--no-show-raw-insn', p], capture_output=True, text=True).stdout
            uses = bool(V3_INSN.search(d))
            with open(p, 'rb') as f: checks = CPU_CHECK_TEXT in f.read()
            out.append((os.path.relpath(p, root), uses, checks))
    return out


# Game Shelf's own Qt 6.8.5 LTS + SDL2 2.32.10 (checklist a10/a11, 2026-12-03): built from pinned sources in the Ubuntu 22.04
# sandbox (s2r-builds/research/old-build: run-qt.sh build-qt / build-sdl / build-gameshelf). The release keeps Qt's layout
# (gameshelf/lib, plugins, qml): Qt's libraries and plugins find lib/ relative to themselves, the program has RUNPATH $ORIGIN/lib,
# and nothing is set in the environment (it would leak into the games and tools Game Shelf starts)
OLD_BUILD = os.path.join(swrpaths.GAMES, 'research', 'old-build')
RELEASES = os.path.join(swrpaths.GAMES, 'release')   # where release folders are made, with downloads/ for the pinned archives
QT_PLUGINS = {   # what Game Shelf loads: X11 + Wayland windows, its pictures and icons, typing, the desktop's file dialogs
    'platforms': ['libqxcb.so', 'libqwayland-egl.so', 'libqwayland-generic.so'],
    'xcbglintegrations': None, 'wayland-shell-integration': None, 'wayland-decoration-client': None,
    'wayland-graphics-integration-client': ['libqt-plugin-wayland-egl.so', 'libdmabuf-server.so', 'libdrm-egl-server.so', 'libshm-emulation-server.so'],
    'imageformats': ['libqjpeg.so', 'libqsvg.so', 'libqgif.so', 'libqico.so'], 'iconengines': None,
    'platforminputcontexts': None, 'platformthemes': None,
}
QML_UNUSED = ('QtQuick/Controls/FluentWinUI3', 'QtQuick/Controls/Fusion', 'QtQuick/Controls/Imagine', 'QtQuick/Controls/Universal',
              'QtQuick/Controls/designer', 'QtWayland', 'QtTest', 'QML')
# system libraries that are often NOT installed (xcb-util family, brotli): brought from the sandbox like Lichii does.
# NOT libxkbcommon-x11: it must be the same version as the system's libxkbcommon (a 22.04 copy beside a newer system
# libxkbcommon crashed in xkb_state_update_mask on X11, 2026-12-03); every desktop with libxkbcommon has its -x11 half
BUNDLE_SYSTEM = re.compile(r'^lib(xcb-(cursor|icccm|image|keysyms|render-util|util)|brotli(dec|common))\.so')


def release_version(recomp, gameshelf):
    """b16: the version both halves give (runtime/version.h, gameshelf.pro), refused when they differ or the changelog has no entry for it"""
    def grab(path, pattern):
        try:
            with open(path, encoding='utf-8') as f: m = re.search(pattern, f.read(), re.M)
        except OSError: m = None
        return m.group(1) if m else None
    rv = grab(os.path.join(recomp, 'runtime', 'version.h'), r'^#define GS_VERSION "([^"]+)"')
    gv = grab(os.path.join(gameshelf, 'gameshelf.pro'), r'^VERSION\s*=\s*(\S+)')
    if not rv or not gv: raise Refused('no version (runtime/version.h %s, gameshelf.pro %s)' % (rv, gv))
    if rv != gv: raise Refused('the versions differ: runtime/version.h %s, gameshelf.pro %s' % (rv, gv))
    if not grab(os.path.join(recomp, 'CHANGELOG.md'), r'^## (%s)\b' % re.escape(rv)): raise Refused('CHANGELOG.md has no "## %s" entry' % rv)
    with open(os.path.join(recomp, 'CHANGELOG.md'), encoding='utf-8') as f:   # bump_version.py's placeholder still there
        if 'to be written before a release' in f.read().split('\n## ' + rv, 1)[-1].split('\n## ', 1)[0]:
            raise Refused('CHANGELOG.md: the %s entry still says what changed is to be written' % rv)
    return rv


def gameshelf_from_sandbox(dst, src):
    """the sandbox-built Game Shelf with its Qt and SDL2 into dst (= <release>/gameshelf), from the exported source tree src
    (2026-12-15: the sandbox used to build ~/Projects/gameshelf's HEAD whatever --gameshelf said); returns [bundled system
    library names]"""
    out = os.path.join(OLD_BUILD, 'out')
    built = os.path.join(out, 'gameshelf', 'gameshelf')
    if os.path.isfile(built): os.remove(built)   # never an earlier build's program
    r = subprocess.run([os.path.join(OLD_BUILD, 'run-qt.sh'), 'build-gameshelf'], capture_output=True, text=True,
                       env=dict(os.environ, GS_SRC=os.path.abspath(src)))
    if r.returncode != 0 or not os.path.isfile(os.path.join(out, 'gameshelf', 'gameshelf')):
        raise Refused('Game Shelf did not build in the sandbox: %s' % (r.stdout + r.stderr)[-600:])
    qt, sysroot = os.path.join(out, 'qt'), os.path.join(OLD_BUILD, 'ubuntu2204')
    os.makedirs(os.path.join(dst, 'lib'))
    shutil.copy2(os.path.join(out, 'gameshelf', 'gameshelf'), os.path.join(dst, 'gameshelf'))
    for d, keep in QT_PLUGINS.items():
        src = os.path.join(qt, 'plugins', d)
        for n in sorted(os.listdir(src)):
            if keep is None or n in keep:
                os.makedirs(os.path.join(dst, 'plugins', d), exist_ok=True)
                shutil.copy2(os.path.join(src, n), os.path.join(dst, 'plugins', d, n))
    shutil.copytree(os.path.join(qt, 'qml'), os.path.join(dst, 'qml'), symlinks=True,
                    ignore=lambda d, names: [n for n in names if os.path.relpath(os.path.join(d, n), os.path.join(qt, 'qml')) in QML_UNUSED])
    with open(os.path.join(dst, 'qt.conf'), 'w') as f: f.write('[Paths]\nPrefix = .\nPlugins = plugins\nQmlImports = qml\n')
    # the libraries: follow NEEDED from the program, the plugins and the QML modules' own .so files
    where = [os.path.join(qt, 'lib'), os.path.join(out, 'sdl', 'lib'), os.path.join(sysroot, 'usr', 'lib', 'x86_64-linux-gnu')]
    todo = [os.path.join(b, n) for b, _, ns in os.walk(dst) for n in ns if n == 'gameshelf' or n.endswith('.so')]
    have, system = set(), []
    while todo:
        e = elf_needs(todo.pop())
        if not e: continue
        for lib in e[2]:
            if lib in have: continue
            src = next((os.path.join(w, lib) for w in where[:2] if os.path.exists(os.path.join(w, lib))), None)
            if not src and BUNDLE_SYSTEM.match(lib) and os.path.exists(os.path.join(where[2], lib)):
                src = os.path.join(where[2], lib); system.append(lib)
            if not src: continue   # the system's (allowed_libraries), or reported by audit() as missing
            have.add(lib)
            shutil.copy2(os.path.realpath(src), os.path.join(dst, 'lib', lib))
            if lib in system:   # a system library brought along looks beside itself too (one needs another: xcb-image -> xcb-util)
                subprocess.run([os.path.join(sysroot, 'usr', 'bin', 'patchelf'), '--set-rpath', '$ORIGIN', os.path.join(dst, 'lib', lib)], check=True)
            todo.append(os.path.join(dst, 'lib', lib))
    return sorted(system)


# checklist d1 (2026-12-11): the licences of what Game Shelf brings along, which the release shipped without (only Noto Sans'
# had one). Qt 6.8.5 is LGPL-3.0 (dynamic libraries, unmodified, replaceable: lib/ beside the program), so its licence texts go
# along with where its exact source is; Qt's own bundled third-party code (built with -qt-pcre, -qt-harfbuzz, -qt-libpng,
# -qt-libjpeg, -qt-zlib, -bundled-xcb-xinput) is listed from Qt's qt_attribution.json files; SDL2 (zlib licence); and the Ubuntu
# 22.04 system libraries brought along (BUNDLE_SYSTEM) with their Debian copyright files. Everything is read from the sandbox's
# own sources: nothing downloaded
QT_MODULES = ('qtbase', 'qtdeclarative', 'qtsvg', 'qtwayland', 'qtshadertools')
QT_SOURCE_URL = 'https://download.qt.io/archive/qt/6.8/6.8.5/submodules/'
SDL_SOURCE_URL = 'https://github.com/libsdl-org/SDL/releases/download/release-2.32.10/SDL2-2.32.10.tar.gz'
SYSTEM_PACKAGES = {r'^libxcb-cursor\.': 'libxcb-cursor0', r'^libxcb-icccm\.': 'libxcb-icccm4', r'^libxcb-image\.': 'libxcb-image0',
                   r'^libxcb-keysyms\.': 'libxcb-keysyms1', r'^libxcb-render-util\.': 'libxcb-render-util0', r'^libxcb-util\.': 'libxcb-util1',
                   r'^libbrotli(dec|common)\.': 'libbrotli1'}


def gameshelf_licenses(dst, bundled_system):
    """licenses/qt, licenses/sdl2 and licenses/system into dst (= <release>/gameshelf/licenses); returns the names written"""
    qsrc, ssrc, sysroot = os.path.join(OLD_BUILD, 'src-qt'), os.path.join(OLD_BUILD, 'src-sdl', 'SDL2-2.32.10'), os.path.join(OLD_BUILD, 'ubuntu2204')
    qt = os.path.join(dst, 'qt'); os.makedirs(os.path.join(qt, 'LICENSES'), exist_ok=True)
    sums = {}
    for line in open(os.path.join(OLD_BUILD, 'dl', 'qt-6.8.5', 'SHA256SUMS.pinned'), encoding='utf-8'):
        if line.split(): sums[line.split()[1].lstrip('*')] = line.split()[0]
    attrib = []
    for m in QT_MODULES:
        top = os.path.join(qsrc, '%s-everywhere-src-6.8.5' % m)
        if not os.path.isdir(os.path.join(top, 'LICENSES')): raise Refused('no Qt licence texts in %s (the sandbox\'s Qt source)' % top)
        for n in sorted(os.listdir(os.path.join(top, 'LICENSES'))):   # the same texts in every module: one copy
            if n != 'LicenseRef-Qt-Commercial.txt': shutil.copy2(os.path.join(top, 'LICENSES', n), os.path.join(qt, 'LICENSES', n))
        for b, _, ns in os.walk(top):
            if 'qt_attribution.json' not in ns or os.sep + 'tests' in b[len(top):] or os.sep + 'examples' in b[len(top):]: continue
            try: d = json.load(open(os.path.join(b, 'qt_attribution.json'), encoding='utf-8'))
            except ValueError: continue
            for e in (d if isinstance(d, list) else [d]):
                if not isinstance(e, dict) or not e.get('Name'): continue
                cr = e.get('Copyright', ''); cr = '\n'.join(cr) if isinstance(cr, list) else cr
                attrib.append((m, e['Name'], e.get('Version', ''), e.get('License', ''), e.get('LicenseId', ''), cr.strip()))
    with open(os.path.join(qt, 'THIRD_PARTY.txt'), 'w', encoding='utf-8') as f:
        f.write('Third-party code inside Qt 6.8.5\'s source modules (from their qt_attribution.json files). Qt bundles these and\n'
                'compiles in only what its configuration uses; the licence texts named are in LICENSES/.\n\n')
        for m, n, v, lic, lid, cr in sorted(set(attrib)):
            f.write('%s%s  (Qt module %s)\n  License: %s%s\n%s\n\n' % (n, ' ' + v if v else '', m, lic, ' [%s]' % lid if lid else '',
                                                                   '\n'.join('  ' + c for c in cr.splitlines())))
    with open(os.path.join(qt, 'SOURCE.txt'), 'w', encoding='utf-8') as f:
        f.write('Qt 6.8.5 (The Qt Company Ltd and other contributors), used under the GNU Lesser General Public License v3\n'
                '(LICENSES/LGPL-3.0-only.txt, with GPL-3.0-only.txt it builds on). The libraries in ../../lib, ../../plugins and\n'
                '../../qml are Qt\'s own, built UNMODIFIED from these source archives (Qt\'s configure, release build, open-source):\n\n')
        for m in QT_MODULES:
            n = '%s-everywhere-opensource-src-6.8.5.tar.xz' % m
            f.write('  %s%s\n    sha256 %s\n' % (QT_SOURCE_URL, n, sums.get(n, '(not pinned)')))
        f.write('\nqtbase configure: -release -opensource -confirm-license -qt-pcre -qt-harfbuzz -qt-libpng -qt-libjpeg -qt-zlib\n'
                '-bundled-xcb-xinput (the rest of the line and every module\'s build: tools/release/make_release.py, OLD_BUILD scripts).\n'
                'To use another Qt build: put its libraries in ../../lib (Game Shelf finds them there through its RUNPATH $ORIGIN/lib).\n')
    sdl = os.path.join(dst, 'sdl2'); os.makedirs(sdl, exist_ok=True)
    shutil.copy2(os.path.join(ssrc, 'LICENSE.txt'), os.path.join(sdl, 'LICENSE.txt'))
    ssum = open(os.path.join(OLD_BUILD, 'dl', 'sdl2', 'SHA256SUMS.pinned'), encoding='utf-8').read().split()[0]
    with open(os.path.join(sdl, 'SOURCE.txt'), 'w', encoding='utf-8') as f:
        f.write('SDL 2.32.10 (Simple DirectMedia Layer, (c) Sam Lantinga), zlib licence (LICENSE.txt). libSDL2 in ../../lib is built\n'
                'unmodified from %s\n  sha256 %s\n' % (SDL_SOURCE_URL, ssum))
    written = ['qt', 'sdl2']
    for lib in bundled_system:
        pkg = next((v for k, v in SYSTEM_PACKAGES.items() if re.match(k, lib)), None)
        if not pkg: raise Refused('no licence known for the bundled system library %s: add it to SYSTEM_PACKAGES' % lib)
        cp = os.path.join(sysroot, 'usr', 'share', 'doc', pkg, 'copyright')
        if not os.path.isfile(cp): raise Refused('no copyright file for %s (%s) in the sandbox' % (lib, pkg))
        os.makedirs(os.path.join(dst, 'system'), exist_ok=True)
        shutil.copy2(cp, os.path.join(dst, 'system', '%s.copyright' % pkg))
        if 'system/%s' % pkg not in written: written.append('system/%s' % pkg)
    if bundled_system:
        with open(os.path.join(dst, 'system', 'SOURCE.txt'), 'w', encoding='utf-8') as f:
            f.write('System libraries brought along from Ubuntu 22.04 (they are often not installed): %s.\nEach package\'s Debian '
                    'copyright file is beside this note; their sources: https://archive.ubuntu.com/ubuntu/pool/ (jammy).\n' % ', '.join(bundled_system))
    return written


# checklist a12 (2026-12-09): parts of the bundled Python nothing here uses: the IDLE editor, Tk (tkinter, turtle and the Tcl/Tk
# libraries only they load), ensurepip (players never make a venv), the test suite and the hello-world modules. Paths under
# recomp/python; a name missing from the archive is fine (test/ is already left out of the stripped build)
PYTHON_UNUSED = ['bin/idle3', 'bin/idle3.14', 'lib/python3.14/idlelib', 'lib/python3.14/tkinter', 'lib/python3.14/turtledemo',
                 'lib/python3.14/turtle.py', 'lib/python3.14/ensurepip', 'lib/python3.14/test', 'lib/python3.14/__phello__',
                 'lib/libtcl9.0.so', 'lib/libtcl9tk9.0.so', 'lib/tcl9', 'lib/tcl9.0', 'lib/tk9.0', 'lib/itcl4.3.8', 'lib/thread3.0.6',
                 # 2026-12-18 (45 MB): the interpreter a second time as a library (bin/python3.14 is whole by itself and no
                 # extension module links it), pip (nothing is ever installed into this Python), what only building C
                 # extensions needs, and the terminal database and man page of an interactive session
                 'lib/libpython3.14.so.1.0', 'lib/libpython3.14.so', 'lib/libpython3.so', 'lib/pkgconfig',
                 'lib/python3.14/site-packages/pip', 'lib/python3.14/site-packages/pip-26.3.dist-info',
                 'bin/pip', 'bin/pip3', 'bin/pip3.14', 'bin/python3-config', 'bin/python3.14-config',
                 'include', 'share', 'lib/python3.14/config-3.14-x86_64-linux-gnu']
PYTHON_UNUSED_GLOB = re.compile(r'^_tkinter\.cpython-.*\.so$')   # in lib/python3.14/lib-dynload


def trim_python(py):
    """removes PYTHON_UNUSED from the extracted Python at py; returns the bytes freed"""
    def size(p):
        if os.path.islink(p) or os.path.isfile(p): return os.lstat(p).st_size
        return sum(os.lstat(os.path.join(b, n)).st_size for b, ds, ns in os.walk(p) for n in ns + ds)
    targets = [os.path.join(py, r) for r in PYTHON_UNUSED]
    dyn = os.path.join(py, 'lib', 'python3.14', 'lib-dynload')
    if os.path.isdir(dyn): targets += [os.path.join(dyn, n) for n in sorted(os.listdir(dyn)) if PYTHON_UNUSED_GLOB.match(n)]
    freed = 0
    for t in targets:
        if not os.path.lexists(t): continue
        if not os.path.realpath(t).startswith(os.path.realpath(py) + os.sep): raise Refused('%s points outside the bundled Python' % t)
        freed += size(t)
        if os.path.isdir(t) and not os.path.islink(t): shutil.rmtree(t)
        else: os.remove(t)
    return freed


def write_sums(root):
    """checklist a15: SHA256SUMS in root for every regular file under it (sha256sum -c SHA256SUMS checks them); returns the count"""
    rows = []
    for base, dirs, names in os.walk(root):
        dirs.sort()
        for n in sorted(names):
            p = os.path.join(base, n)
            if os.path.islink(p) or not os.path.isfile(p): continue
            rel = os.path.relpath(p, root)
            if rel == 'SHA256SUMS': continue
            rows.append('%s  %s' % (sha256(p), rel))
    with open(os.path.join(root, 'SHA256SUMS'), 'w', encoding='utf-8') as f: f.write('\n'.join(rows) + '\n')
    return len(rows)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--out', default=RELEASES)
    ap.add_argument('--gameshelf', default=(os.path.join(REPO, 'launcher') if os.path.isdir(os.path.join(REPO, 'launcher')) else os.path.join(os.path.dirname(REPO), 'gameshelf')),
                    help="the launcher's source: launcher/ in this repository, else a checkout of its own")
    ap.add_argument('--cache', default=os.path.join(RELEASES, 'downloads'))
    ap.add_argument('--pack', metavar='DIR', help='then pack the folder into DIR as an AppImage and a tar.gz (pack_release.py)')
    a = ap.parse_args()
    for tool in ('git', 'objdump'):
        if not shutil.which(tool): sys.exit('make_release: %s is needed' % tool)
    rev = run(['git', 'rev-parse', '--short=8', 'HEAD'], cwd=REPO).decode().strip()
    name = 'GameShelf-%s-%s' % (datetime.date.today().strftime('%Y%m%d'), rev)
    dst = os.path.join(a.out, name); tmp = dst + '.making'
    for d in (dst, tmp):
        if os.path.exists(d): sys.exit('make_release: %s is there already: move it aside first' % d)
    os.makedirs(tmp)
    notes, report = [], []
    try:
        print('[1/5] the recompiler (git archive HEAD)')
        rrev, rdirty = git_export(REPO, os.path.join(tmp, 'recomp'))
        leave_out(os.path.join(tmp, 'recomp'), 'recomp')
        if rdirty: notes.append('The recompiler had changes not committed: they are NOT in this release.')
        for b in ('runtime_linux_x11', 'oozd'):   # built on this PC; git doesn't hold them
            src = os.path.join(REPO, 'bin', b)
            if not os.path.isfile(src): raise Refused('%s is not built' % src)
            os.makedirs(os.path.join(tmp, 'recomp', 'bin'), exist_ok=True)
            shutil.copy2(src, os.path.join(tmp, 'recomp', 'bin', b))
        # texprep (prepare_game's textures; tools/texprep/build.sh: portable like the runtime, glibc 2.35, no libzstd). Built here
        # from the runtime's objects; without it the textures are converted while the game runs (a new area waits on them)
        src = os.path.join(REPO, 'tools', 'texprep', 'texprep')
        if not os.path.isfile(src): raise Refused('%s is not built (tools/texprep/build.sh)' % src)
        shutil.copy2(src, os.path.join(tmp, 'recomp', 'tools', 'texprep', 'texprep'))
        # the three as new as the sources beside them: trinity.build_oozd rebuilds an oozd older than its sources, which on a
        # player's PC rewrote a file SHA256SUMS lists, or failed without g++ (tar.gz only; the AppImage's times are all 0)
        for b in ('bin/runtime_linux_x11', 'bin/oozd', 'tools/texprep/texprep'): os.utime(os.path.join(tmp, 'recomp', b))
        # the runtime this release is made with: every game takes it at its next start (prelaunch.release_runtime). Only one that
        # passed its check: nothing else may reach a player's games
        rbytes = open(os.path.join(tmp, 'recomp', 'bin', 'runtime_linux_x11'), 'rb').read()
        rmd5 = hashlib.md5(rbytes).hexdigest()
        try:
            with open(os.path.join(REPO, 'bin', 'runtime-checks.json'), encoding='utf-8') as f: verdict = json.load(f).get(rmd5, {}).get('verdict')
        except (OSError, ValueError): verdict = None
        if verdict not in ('pass', 'warn'): raise Refused('the runtime (%s) has not passed tools/runtime_check.py' % rmd5[:8])
        with open(os.path.join(tmp, 'recomp', 'bin', 'release-runtime.json'), 'w', encoding='utf-8') as f: json.dump({'md5': rmd5}, f)
        print('[2/5] Python (pinned, sha256-checked)')
        with tarfile.open(pinned('python', a.cache)) as t:
            t.extractall(os.path.join(tmp, 'recomp'), filter='tar')   # -> recomp/python (symlinks inside it kept)
        if not os.path.isfile(os.path.join(tmp, 'recomp', 'python', 'bin', 'python3')): raise Refused('the Python archive has no python/bin/python3')
        freed = trim_python(os.path.join(tmp, 'recomp', 'python'))
        # d1: the notices of the libraries linked into that Python (OpenSSL, SQLite, ncurses...), which its own archive leaves out
        lic = os.path.join(HERE, 'licenses', 'python-libraries')
        if not os.path.isfile(os.path.join(lic, 'SOURCE.txt')): raise Refused('%s is missing' % lic)
        shutil.copytree(lic, os.path.join(tmp, 'recomp', 'python', 'licenses'))
        print('  trimmed %.1f MB nothing uses (IDLE, Tk, ensurepip)' % (freed / 1e6))
        print('[3/5] Game Shelf (built from its committed source)')
        grev, gdirty = git_export(a.gameshelf, os.path.join(tmp, 'gameshelf-src'))
        if gdirty: notes.append('Game Shelf had changes not committed: they are NOT in this release.')
        version = release_version(os.path.join(tmp, 'recomp'), os.path.join(tmp, 'gameshelf-src'))   # b16: one number, or no release
        print('  version %s' % version)
        os.makedirs(os.path.join(tmp, 'gameshelf'))
        bundled_system = gameshelf_from_sandbox(os.path.join(tmp, 'gameshelf'), os.path.join(tmp, 'gameshelf-src'))   # with its own Qt 6.8.5 + SDL2 (a10/a11)
        shutil.copy2(os.path.join(tmp, 'gameshelf-src', 'LICENSE'), os.path.join(tmp, 'gameshelf', 'LICENSE'))
        if os.path.isdir(os.path.join(tmp, 'gameshelf-src', 'fonts')):   # the bundled Noto Sans' license (OFL 1.1) and source note
            os.makedirs(os.path.join(tmp, 'gameshelf', 'licenses', 'noto-sans'))
            for n in ('OFL.txt', 'SOURCE.txt'):
                shutil.copy2(os.path.join(tmp, 'gameshelf-src', 'fonts', n), os.path.join(tmp, 'gameshelf', 'licenses', 'noto-sans', n))
        look_ofl = sorted(n for n in os.listdir(os.path.join(tmp, 'gameshelf-src', 'fonts')) if n.startswith('OFL-')) if os.path.isdir(os.path.join(tmp, 'gameshelf-src', 'fonts')) else []
        if look_ofl:   # the looks' fonts: one licence each, and the note saying which files were cut
            os.makedirs(os.path.join(tmp, 'gameshelf', 'licenses', 'look-fonts'))
            for n in look_ofl + ['SOURCE.txt']:
                shutil.copy2(os.path.join(tmp, 'gameshelf-src', 'fonts', n), os.path.join(tmp, 'gameshelf', 'licenses', 'look-fonts', n))
        shutil.rmtree(os.path.join(tmp, 'gameshelf-src'))
        lic = gameshelf_licenses(os.path.join(tmp, 'gameshelf', 'licenses'), bundled_system)   # d1: Qt, SDL2, system libraries
        print('  licences: %s' % ', '.join(lic))
        with open(os.path.join(tmp, 'gameshelf.sh'), 'w') as f:
            f.write(STARTER)
        os.chmod(os.path.join(tmp, 'gameshelf.sh'), 0o755)
        shutil.copy2(os.path.join(tmp, 'recomp', 'CHANGELOG.md'), os.path.join(tmp, 'CHANGELOG.md'))   # b16: what changed, for players
        shutil.copy2(os.path.join(tmp, 'recomp', 'UNINSTALL.md'), os.path.join(tmp, 'UNINSTALL.md'))   # b18: every folder written, for a clean removal
        shutil.copy2(os.path.join(tmp, 'recomp', 'SECURITY.md'), os.path.join(tmp, 'SECURITY.md'))   # d10: what the games and Game Shelf can do
        for n in ('LICENSE.txt', 'NOTICE.txt'): shutil.copy2(os.path.join(tmp, 'recomp', n), os.path.join(tmp, n))   # where a stranger looks first
        shutil.copy2(os.path.join(tmp, 'recomp', 'docs', 'THIRD_PARTY.md'), os.path.join(tmp, 'THIRD_PARTY.md'))   # Help's About names it beside NOTICE.txt
        with open(os.path.join(HERE, 'README.txt.in'), encoding='utf-8') as f: readme = f.read().replace('{version}', version)
        with open(os.path.join(tmp, 'README.txt'), 'w', encoding='utf-8') as f: f.write(readme)
        bad = content_guard.findings(content_guard.on_disk([tmp]))   # d7: the whole folder as it will ship, by name and content
        if bad: raise Refused('must never ship, but in the release: %s' % ', '.join('%s (%s)' % (p, '; '.join(w)) for p, w in bad[:5]))
        mine = builder_traces(tmp)   # nothing of the person who built it: their home folder, their e-mail address
        if mine: raise Refused('the builder\'s own details are in the release (%s): %s' % (', '.join(sorted({w for _, w in mine})), ', '.join(p for p, _ in mine[:8])))
        print('[4/5] what every program needs (floor glibc %s, libstdc++ %s)' % (PINS['glibc_floor'], PINS['glibcxx_floor']))
        found = audit(tmp)
        over = [r for r in found if r[3]]
        print('[5/5] the report')
        lines = ['# %s' % name, '',
                 'Made %s by tools/release/make_release.py.' % datetime.datetime.now().strftime('%Y-%m-%d %H:%M'), '',
                 '- version: Game Shelf %s (CHANGELOG.md)' % version,
                 '- recompiler: commit %s%s' % (rrev, ' (with uncommitted changes left out)' if rdirty else ''),
                 '- Game Shelf: commit %s%s' % (grev, ' (with uncommitted changes left out)' if gdirty else ''),
                 '- Python: %s (sha256 %s), trimmed by %.1f MB (IDLE, Tk, ensurepip: tools/release/make_release.py PYTHON_UNUSED)'
                 % (PINS['python']['file'], PINS['python']['sha256'][:16], freed / 1e6), '',
                 'Every file is listed with its SHA-256 in SHA256SUMS: `sha256sum -c SHA256SUMS` in this folder checks them.', '',
                 'As downloads this folder is packed by tools/release/pack_release.py: `%s-x86_64.AppImage` (one file: this folder, read-only, '
                 'behind the AppImage runtime %s, sha256 %s) and `%s-x86_64.tar.gz` (this folder). Either way games, saves and settings '
                 'go to the Game Shelf folder the first run asks for.' % (name, PINS['appimage_runtime']['file'], PINS['appimage_runtime']['sha256'][:16], name), '',
                 '## Portability: glibc %s / libstdc++ %s floor' % (PINS['glibc_floor'], PINS['glibcxx_floor']), '',
                 '%d programs and libraries checked; %d over the floor.' % (len(found), len(over)), '']
        if over:
            lines += ['Not portable yet (build these in the older-Linux environment, s2r-builds/research/old-build):', '']
            lines += ['- `%s`: %s' % (r[0], '; '.join(r[3])) for r in over] + ['']
        extra = [r for r in found if r[4]]
        if extra:
            lines += ['Needs libraries the release does not bring (the system must have them):', '']
            lines += ['- `%s`: %s' % (r[0], ', '.join(r[4])) for r in extra] + ['']
        cpu = processor_audit(tmp)
        v3 = [r for r in cpu if r[1]]
        lines += ['## Processor', '', 'Needs x86-64-v3 (AVX2, FMA, F16C, POPCNT: Intel Core from 2013, AMD from 2015) for these; '
                  '%d of %d programs and libraries checked (bundled Python, Qt and SDL2 not counted).' % (len(v3), len(cpu)), '']
        lines += ['- `%s`: %s' % (r[0], 'checks the processor at start and says why it stops' if r[2]
                                  else '**does not check first: an older processor gets "illegal instruction"**') for r in v3]
        lines += ['']
        lines += ['## Game Shelf\'s Qt and SDL2', '', 'Qt 6.8.5 LTS and SDL2 2.32.10, built from pinned sources in the Ubuntu 22.04 sandbox; '
                  'system libraries brought along (often not installed): %s.' % (', '.join(bundled_system) or 'none'), '']
        lines += ['## Notes', ''] + (['- ' + n for n in notes] or ['- none'])
        open(os.path.join(tmp, 'BUILD-INFO.md'), 'w').write('\n'.join(lines) + '\n')
        print('  SHA256SUMS: %d files' % write_sums(tmp))   # last, so it covers BUILD-INFO.md too
        os.replace(tmp, dst)
    except Refused as e:
        print('make_release: refused: %s (the half-made folder is %s)' % (e, tmp)); return 1
    print('\n'.join(lines))
    print('\n-> %s' % dst)
    if a.pack and over:
        print('make_release: not packed: %d programs need a newer glibc than the floor (BUILD-INFO.md lists them)' % len(over)); return 2
    if a.pack:
        import pack_release
        if pack_release.main([dst, '--out', a.pack, '--cache', a.cache]) != 0: return 1
    return 2 if over else 0


if __name__ == '__main__':
    sys.exit(main())
