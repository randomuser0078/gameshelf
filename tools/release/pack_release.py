#!/usr/bin/env python3
"""pack_release.py: a release folder (make_release.py's) as downloads (a13, 2026-12-15).

    pack_release.py RELEASE_FOLDER --out DIR [--packer 'CMD ...'] [--cache DIR]

Writes into DIR:
    <name>-x86_64.AppImage   one file: mark it executable and run it. The same folder, read-only inside, with the pinned
                             AppImage runtime in front (tools/release/pins.json, sha256-checked like the bundled Python)
    <name>-x86_64.tar.gz     the same folder for unpacking anywhere (run gameshelf.sh in it)
    SHA256SUMS               of the two

Both are ORDINARY installs: games, saves and settings go to the Game Shelf folder the first run asks for, never beside the
program (an AppImage can't be written to). Nothing in the folder is changed: the AppImage adds AppRun, a launcher entry and the
icon around it.
The image is made with mksquashfs (zstd): --packer 'CMD' called as CMD <folder> <image file>, else the one on PATH, else the one in
the release's own Ubuntu 22.04 build sandbox (make_release.OLD_BUILD, where Game Shelf's Qt is built; network off, the folder
read-only). Times and owners are fixed, so the same folder packs to the same image.
make_release.py --pack DIR does this right after it has made the folder.
Exit 0 done, 1 refused or failed, 2 usage."""
import argparse, gzip, hashlib, os, shlex, shutil, subprocess, sys, tarfile, tempfile
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import make_release

APPRUN = '''#!/bin/sh
# Game Shelf from inside the AppImage (the release folder is in ./release)
here="$(dirname "$(readlink -f "$0")")"
exec "$here/release/gameshelf.sh" "$@"
'''
DESKTOP = '''[Desktop Entry]
Type=Application
Name=Game Shelf
Comment=Take a recompiled Switch 2 game off the shelf and play it
Exec=AppRun
Icon=gameshelf
Terminal=false
Categories=Game;
StartupWMClass=gameshelf
'''


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''): h.update(b)
    return h.hexdigest()


MKSQUASHFS = ['-comp', 'zstd', '-Xcompression-level', '19', '-b', '1M', '-all-root', '-noappend', '-no-progress', '-mkfs-time', '0', '-all-time', '0']


def image_command(app, sq, packer=None):
    """the command that packs folder app into image sq: the given packer, mksquashfs on PATH, or the build sandbox's; None = none"""
    if packer: return shlex.split(packer) + [app, sq]
    if shutil.which('mksquashfs'): return ['mksquashfs', app, sq] + MKSQUASHFS
    root = os.path.join(make_release.OLD_BUILD, 'ubuntu2204')
    if not shutil.which('bwrap') or not os.path.isfile(os.path.join(root, 'usr', 'bin', 'mksquashfs')): return None
    return ['bwrap', '--unshare-user', '--uid', '0', '--gid', '0', '--unshare-pid', '--unshare-ipc', '--unshare-uts', '--unshare-net',
            '--die-with-parent', '--new-session', '--bind', root, '/', '--dev', '/dev', '--proc', '/proc', '--tmpfs', '/tmp', '--tmpfs', '/run',
            '--clearenv', '--setenv', 'HOME', '/root', '--setenv', 'LANG', 'C.UTF-8', '--setenv', 'PATH', '/usr/sbin:/usr/bin:/sbin:/bin',
            '--ro-bind', app, '/in', '--bind', os.path.dirname(sq), '/out', 'mksquashfs', '/in', '/out/' + os.path.basename(sq)] + MKSQUASHFS


def main(argv=None):
    ap = argparse.ArgumentParser(description='Pack a release folder as an AppImage and a tar.gz.')
    ap.add_argument('release'); ap.add_argument('--out', required=True)
    ap.add_argument('--packer', help="the command that makes the squashfs image, called as CMD <folder> <image>; default: mksquashfs on PATH, else the build sandbox's")
    ap.add_argument('--cache', default=os.path.expanduser('~/Projects/s2r-builds/release/downloads'))
    a = ap.parse_args(argv)
    rel = os.path.abspath(a.release); name = os.path.basename(rel.rstrip('/'))
    for need in ('gameshelf.sh', 'gameshelf/gameshelf', 'recomp/tools/addgame.py', 'SHA256SUMS'):
        if not os.path.exists(os.path.join(rel, need)): print('pack_release: %s is not a release folder (no %s)' % (rel, need), file=sys.stderr); return 1
    if os.path.exists(os.path.join(rel, 'separate-install')):
        print('pack_release: this folder is a separate install (it has separate-install): pack the release as make_release.py left it', file=sys.stderr); return 1
    os.makedirs(a.out, exist_ok=True)
    image, tgz = os.path.join(a.out, name + '-x86_64.AppImage'), os.path.join(a.out, name + '-x86_64.tar.gz')
    for p in (image, tgz):
        if os.path.exists(p): print('pack_release: %s exists already' % p, file=sys.stderr); return 1
    try: runtime = make_release.pinned('appimage_runtime', a.cache)
    except make_release.Refused as e: print('pack_release: refused: %s' % e, file=sys.stderr); return 1
    print('[1/3] the AppImage folder')
    with tempfile.TemporaryDirectory(dir=a.out, prefix='.packing-') as tmp:
        app = os.path.join(tmp, 'GameShelf.AppDir'); os.makedirs(app)
        subprocess.run(['cp', '-a', '--reflink=auto', rel, os.path.join(app, 'release')], check=True)
        with open(os.path.join(app, 'AppRun'), 'w') as f: f.write(APPRUN)
        os.chmod(os.path.join(app, 'AppRun'), 0o755)
        with open(os.path.join(app, 'gameshelf.desktop'), 'w') as f: f.write(DESKTOP)
        shutil.copyfile(os.path.join(HERE, 'gameshelf.svg'), os.path.join(app, 'gameshelf.svg'))
        os.symlink('gameshelf.svg', os.path.join(app, '.DirIcon'))
        print('[2/3] the image (zstd; a minute or two)')
        sq = os.path.join(tmp, 'image.sqfs')
        cmd = image_command(app, sq, a.packer)
        if not cmd: print('pack_release: no mksquashfs (not on PATH, not in the build sandbox %s): give --packer' % make_release.OLD_BUILD, file=sys.stderr); return 1
        try: r = subprocess.run(cmd, stdout=subprocess.DEVNULL if not a.packer else None)
        except FileNotFoundError: print('pack_release: %s is not installed: give --packer' % cmd[0], file=sys.stderr); return 1
        if r.returncode != 0 or not os.path.isfile(sq): print('pack_release: the image could not be made', file=sys.stderr); return 1
        with open(image + '.part', 'wb') as out:
            for part in (runtime, sq):
                with open(part, 'rb') as f: shutil.copyfileobj(f, out, 1 << 20)
        os.chmod(image + '.part', 0o755); os.replace(image + '.part', image)
    print('[3/3] the tar.gz')
    def plain(ti):   # the same archive from the same folder: no owner names, the files' own modes
        ti.uid = ti.gid = 0; ti.uname = ti.gname = ''
        return ti
    with open(tgz + '.part', 'wb') as raw, gzip.GzipFile(filename='', mode='wb', compresslevel=6, fileobj=raw, mtime=0) as z, \
         tarfile.open(fileobj=z, mode='w') as t:   # (no time or name in the gzip header: the same folder, the same file)
        def add(path, arc):   # names in order, whatever order the disk lists them in
            t.add(path, arcname=arc, recursive=False, filter=plain)
            if os.path.isdir(path) and not os.path.islink(path):
                for n in sorted(os.listdir(path)): add(os.path.join(path, n), arc + '/' + n)
        add(rel, name)
    os.replace(tgz + '.part', tgz)
    # d1: the AppImage runtime's own notices (MIT, with musl, libfuse LGPL-2.1, squashfuse, zstd and zlib built in), beside the downloads
    lic_src, lic_dst = os.path.join(HERE, 'licenses', 'appimage-runtime'), os.path.join(a.out, 'licenses', 'appimage-runtime')
    if not os.path.isfile(os.path.join(lic_src, 'libfuse-LGPL2.txt')): print('pack_release: %s is missing: the AppImage must not ship without its runtime\'s notices' % lic_src, file=sys.stderr); return 1
    shutil.rmtree(lic_dst, ignore_errors=True); shutil.copytree(lic_src, lic_dst)
    # d1: Qt is LGPL and ships as programs, so its exact source goes beside the downloads (and SDL's with it): the archives
    # the release's Qt was built from, checked against their pinned sums. Upload the folder with the release.
    src_dst = os.path.join(a.out, 'sources'); shutil.rmtree(src_dst, ignore_errors=True); os.makedirs(src_dst)
    for sub in ('qt-6.8.5', 'sdl2'):
        d = os.path.join(make_release.OLD_BUILD, 'dl', sub)
        try: lines = open(os.path.join(d, 'SHA256SUMS.pinned'), encoding='utf-8').read().split('\n')
        except OSError: print('pack_release: %s has no pinned source archives: the release must not go out without Qt\'s source' % d, file=sys.stderr); return 1
        for line in lines:
            if not line.strip(): continue
            want, n = line.split()[0], os.path.basename(line.split()[-1].lstrip('*'))
            if sha256(os.path.join(d, n)) != want: print('pack_release: %s does not match its pinned sum' % n, file=sys.stderr); return 1
            shutil.copy2(os.path.join(d, n), os.path.join(src_dst, n))
    with open(os.path.join(src_dst, 'README.txt'), 'w', encoding='utf-8') as f:
        f.write('The source of the Qt 6.8.5 modules and of SDL 2.32.10 that this Game Shelf release contains as programs, unmodified,\n'
                'as their projects published them (LGPL-3.0 and zlib licences; see gameshelf/licenses in the release).\n'
                'Everything else in the release has its source inside it (the recomp folder) or named in THIRD_PARTY.md.\n')
    with open(os.path.join(a.out, 'SHA256SUMS'), 'w') as f:
        for p in (image, tgz): f.write('%s  %s\n' % (sha256(p), os.path.basename(p)))
    for p in (image, tgz): print('-> %s  %.0f MB' % (p, os.path.getsize(p) / 1e6))
    return 0


if __name__ == '__main__':
    sys.exit(main())
