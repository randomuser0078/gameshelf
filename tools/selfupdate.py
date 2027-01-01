#!/usr/bin/env python3
"""selfupdate.py: Game Shelf's own update, for Help > About (2027-01-01). Nothing here runs unless the player presses the button.

    selfupdate.py version                      the version of the release this tool is in
    selfupdate.py check  [--current V]         is there a newer release? one JSON object
    selfupdate.py get    [--current V]         download it, check it, try it; JSON lines (progress), the last one the result
    selfupdate.py swap   [--current V]         put the tried download in the place of this release; one JSON object

What it updates: the release it runs from. The one-file download (the AppImage, $APPIMAGE) is replaced by the new file under the
same name, so shortcuts keep working; the unpacked folder is replaced by the new folder under the same name. The old one is
kept beside it as "<name>.old-<version>": rename it back to undo. A developer's checkout is not a release and is left alone.
The Game Shelf folder (games, saves, settings) is not touched: each game takes the new runtime at its next start, as ever.

Where it asks: the project's page on GitHub, over https, only these addresses: the latest release's description (api.github.com)
and that release's own files. The download must match the release's SHA256SUMS, must be the version the page named, and must
start ("version" above) before anything is replaced. A test can name a folder instead (GAMESHELF_UPDATE_FEED: latest.json and
the files beside it).
"""
import hashlib, json, os, re, shutil, ssl, subprocess, sys, tarfile, urllib.request

REPO = 'randomuser0078/gameshelf'
API = 'https://api.github.com/repos/%s/releases/latest' % REPO
FILES = 'https://github.com/%s/releases/download/' % REPO
PAGE = 'https://github.com/%s/releases' % REPO
HERE = os.path.dirname(os.path.abspath(__file__))
RELEASE = os.path.dirname(os.path.dirname(HERE))          # <release>/recomp/tools
STAGE = '.gameshelf-update'
LIMIT = 2 << 30                                           # no release file is near this
CA_FILES = ('/etc/ssl/certs/ca-certificates.crt', '/etc/pki/tls/certs/ca-bundle.crt', '/etc/ssl/ca-bundle.pem', '/etc/ssl/cert.pem',
            '/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem')


class Stop(Exception):
    pass


def say(o):
    print(json.dumps(o), flush=True)


def own_version():
    try:
        with open(os.path.join(os.path.dirname(HERE), 'runtime', 'version.h'), encoding='utf-8') as f:
            m = re.search(r'^#define GS_VERSION "(\d+\.\d+\.\d+)"', f.read(), re.M)
        return m.group(1) if m else ''
    except OSError:
        return ''


def number(v):
    m = re.fullmatch(r'v?(\d+)\.(\d+)\.(\d+)', v.strip())
    return tuple(int(x) for x in m.groups()) if m else None


def form():
    """-> ('appimage', the file) | ('folder', the release folder) | ('', why this is not a release that can update itself)"""
    image, mount = os.environ.get('APPIMAGE', ''), os.environ.get('APPDIR', '')
    if image and mount and os.path.realpath(HERE).startswith(os.path.realpath(mount) + os.sep):
        image = os.path.realpath(image)
        return ('appimage', image) if os.path.isfile(image) else ('', 'the AppImage file is no longer where it was started from')
    if all(os.path.exists(os.path.join(RELEASE, x)) for x in ('gameshelf.sh', 'BUILD-INFO.md', 'gameshelf', 'recomp')):
        return 'folder', os.path.realpath(RELEASE)
    return '', 'this is a developer build, not a downloaded release'


def context():
    c = ssl.create_default_context()
    if not c.cert_store_stats().get('x509_ca'):           # the bundled Python looks where its own build kept them
        for f in CA_FILES:
            if os.path.isfile(f):
                c.load_verify_locations(f)
                break
    return c


def fetch(url, to=None, progress=None):
    """url's bytes (to=None: returned, at most 4 MB) or into the file `to`. https only, redirects included."""
    feed = os.environ.get('GAMESHELF_UPDATE_FEED', '')
    if feed:                                              # a test's folder: the last part of the address is the file's name
        src = open(os.path.join(feed, 'latest.json' if url == API else url.rsplit('/', 1)[1]), 'rb')
        total = os.fstat(src.fileno()).st_size
    else:
        if not url.startswith('https://'):
            raise Stop('not an https address: %s' % url)
        req = urllib.request.Request(url, headers={'User-Agent': 'GameShelf-updater', 'Accept': 'application/vnd.github+json' if url == API else '*/*'})
        src = urllib.request.urlopen(req, timeout=30, context=context())
        if not src.geturl().startswith('https://'):
            raise Stop('the download was sent to an address that is not https')
        total = int(src.headers.get('Content-Length') or 0)
    with src:
        if to is None:
            data = src.read((4 << 20) + 1)
            if len(data) > 4 << 20:
                raise Stop('the answer is too large')
            return data
        done = 0
        with open(to, 'wb') as f:
            while True:
                b = src.read(1 << 20)
                if not b:
                    break
                done += len(b)
                if done > LIMIT:
                    raise Stop('the download is larger than any release')
                f.write(b)
                if progress:
                    progress(done, total)
        if total and done != total:
            raise Stop('the download stopped early (%d of %d bytes)' % (done, total))


def latest(current):
    """what the release page says, as the answer of `check`"""
    kind, target = form()
    out = {'current': current, 'form': kind, 'page': PAGE}
    if not kind:
        return dict(out, state='unsupported', message=target)
    try:
        r = json.loads(fetch(API))
    except Stop as e:
        return dict(out, state='error', message=str(e))
    except Exception as e:                                # no network, a refused certificate, GitHub's hourly limit ...
        return dict(out, state='error', message='The release page could not be read (%s).' % (getattr(e, 'reason', None) or e))
    new, have = number(str(r.get('tag_name', ''))), number(current)
    if not new or not have:
        return dict(out, state='error', message='The release page names no version that can be compared.')
    out['latest'] = '%d.%d.%d' % new
    if new <= have:
        return dict(out, state='latest')
    want = '-x86_64.AppImage' if kind == 'appimage' else '-x86_64.tar.gz'
    files = {a.get('name', ''): a for a in r.get('assets', []) if isinstance(a, dict)}
    name = next((n for n in sorted(files) if n.startswith('GameShelf-') and n.endswith(want)), '')
    if not name or 'SHA256SUMS' not in files:
        return dict(out, state='error', message='Version %s is out, but its page has no download for this kind of install.' % out['latest'])
    for n in (name, 'SHA256SUMS'):
        u = str(files[n].get('browser_download_url', ''))
        if not u.startswith(FILES) or u.rsplit('/', 1)[1] != n:
            return dict(out, state='error', message='The release page names a download outside the project.')
    if not os.access(os.path.dirname(target), os.W_OK):
        return dict(out, state='error', message='Version %s is out, but %s cannot be written to: download it by hand.' % (out['latest'], os.path.dirname(target)))
    return dict(out, state='available', file=name, size=int(files[name].get('size') or 0), url=files[name]['browser_download_url'],
                sums=files['SHA256SUMS']['browser_download_url'], target=target)


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''):
            h.update(b)
    return h.hexdigest()


def clean_env():
    env = dict(os.environ)
    for k in ('APPIMAGE', 'APPDIR', 'ARGV0', 'OWD'):      # the new AppImage sets its own
        env.pop(k, None)
    return env


def tried(cmd, version):
    """the new release must start and be the version the page named"""
    try:
        r = subprocess.run(cmd + ['--tool', 'selfupdate.py', 'version'], capture_output=True, text=True, timeout=120, env=clean_env())
    except (OSError, subprocess.TimeoutExpired) as e:
        raise Stop('the new version did not start (%s)' % e)
    if r.returncode != 0 or r.stdout.strip() != version:
        raise Stop('the new version did not start as %s (it said: %s)' % (version, (r.stdout + r.stderr).strip()[-200:] or 'nothing'))


def get(current):
    a = latest(current)
    if a['state'] != 'available':
        return a
    target, version = a['target'], a['latest']
    stage = os.path.join(os.path.dirname(target), STAGE)
    if os.path.lexists(stage):
        shutil.rmtree(stage)                              # an earlier, unfinished download: only ever this tool's own folder
    os.mkdir(stage)
    free = shutil.disk_usage(stage).free
    if a['size'] and free < a['size'] * (4 if a['form'] == 'folder' else 2):
        raise Stop('not enough free space beside Game Shelf for the download (%d MB free)' % (free >> 20))
    part = os.path.join(stage, a['file'])
    last = [0]

    def progress(done, total):
        if done - last[0] >= 4 << 20 or done == total:
            last[0] = done
            say({'state': 'downloading', 'done': done, 'total': total or a['size']})
    try:
        return staged_from(a, stage, part, progress, current)
    except BaseException:
        shutil.rmtree(stage, ignore_errors=True)          # nothing half-made stays beside Game Shelf
        raise


def staged_from(a, stage, part, progress, current):
    target, version = a['target'], a['latest']
    fetch(a['url'], part, progress)
    sums = fetch(a['sums']).decode('utf-8', 'replace')
    want = next((l.split()[0] for l in sums.splitlines() if l.split()[1:] and l.split()[-1].lstrip('*') == a['file']), '')
    if not re.fullmatch(r'[0-9a-f]{64}', want) or sha256(part) != want:
        raise Stop('the download does not match the checksum of its release: nothing was changed')
    say({'state': 'checking'})
    if a['form'] == 'appimage':
        os.chmod(part, 0o755)
        staged = part
        tried([staged], version)
    else:
        with tarfile.open(part) as t:
            tops = {m.name.split('/', 1)[0] for m in t.getmembers()}
            if len(tops) != 1 or not re.fullmatch(r'GameShelf-[A-Za-z0-9.-]+', next(iter(tops))):
                raise Stop('the download is not a Game Shelf release folder')
            t.extractall(stage, filter='data')            # refuses names that leave the folder, links out of it, devices
        os.remove(part)
        staged = os.path.join(stage, next(iter(tops)))
        tried([os.path.join(staged, 'gameshelf.sh')], version)
    with open(os.path.join(stage, 'ready.json'), 'w', encoding='utf-8') as f:
        json.dump({'version': version, 'staged': staged, 'target': target, 'form': a['form']}, f)
    return {'state': 'ready', 'current': current, 'latest': version, 'form': a['form'], 'page': PAGE}


def swap(current):
    kind, target = form()
    if not kind:
        raise Stop(target)
    stage = os.path.join(os.path.dirname(target), STAGE)
    try:
        with open(os.path.join(stage, 'ready.json'), encoding='utf-8') as f:
            r = json.load(f)
    except (OSError, ValueError):
        raise Stop('there is no checked download to switch to')
    staged = r.get('staged', '')
    if r.get('target') != target or r.get('form') != kind or os.path.dirname(os.path.abspath(staged)) != stage or not os.path.exists(staged):
        raise Stop('the checked download does not belong to this Game Shelf')
    if kind == 'folder':                                   # what the player's install keeps inside the release folder
        mark = os.path.join(target, 'separate-install')
        if os.path.isfile(mark):
            shutil.copy2(mark, os.path.join(staged, 'separate-install'))
    old = '%s.old-%s' % (target, current or 'version')
    n = 1
    while os.path.lexists(old):
        n += 1
        old = '%s.old-%s-%d' % (target, current or 'version', n)
    os.rename(target, old)
    try:
        os.rename(staged, target)
    except OSError as e:
        os.rename(old, target)                            # as it was
        raise Stop('the new version could not be put in place (%s): nothing was changed' % e)
    shutil.rmtree(stage, ignore_errors=True)
    return {'state': 'swapped', 'current': current, 'latest': r.get('version', ''), 'old': old, 'start': target if kind == 'appimage' else os.path.join(target, 'gameshelf.sh')}


def main(argv):
    if len(argv) < 2 or argv[1] not in ('version', 'check', 'get', 'swap'):
        print(__doc__)
        return 2
    if argv[1] == 'version':
        print(own_version())
        return 0
    current = argv[argv.index('--current') + 1] if '--current' in argv[:-1] else own_version()
    try:
        say({'check': latest, 'get': get, 'swap': swap}[argv[1]](current))
        return 0
    except Stop as e:
        say({'state': 'error', 'current': current, 'page': PAGE, 'message': str(e)[:1].upper() + str(e)[1:] + '.'})
    except Exception as e:
        say({'state': 'error', 'current': current, 'page': PAGE, 'message': 'The update stopped: %s. Nothing was changed.' % e})
    return 1


if __name__ == '__main__':
    sys.exit(main(sys.argv))
