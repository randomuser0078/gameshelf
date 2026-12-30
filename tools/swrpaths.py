"""swrpaths: where things are, from one optional config file (2026-12-01; plan: s2r-builds/research/paths-config-plan.md).

    ~/.config/switchrecomp/paths.env     plain NAME=value lines, '#' comments, '~' allowed; every key optional

    SWR_REPO       this repository (tools, runtime, run-game)          default: the checkout this file is in
    SWR_GAMES      the built games, one folder each (+ translators/, checks/)   default: ~/Games/Game Shelf (Game Shelf's Options
                   or welcome let the person pick it, 2026-12-02; before: ~/Projects/s2r-builds, now pinned in that PC's paths.env)
    SWR_ROOT       the one folder that holds everything (b45: Games/, Shelf/, System/)   default: ~/Games/Game Shelf. It is in use
                   when it holds a file 'layout' saying 2 (new installs, or after tools/move_install.py); then the games are in
                   <root>/Games unless SWR_GAMES names another folder, the shelf's list in <root>/Shelf, the rest in <root>/System
    SWR_NXNATIVE   nxnative's checkout, for its game profiles (optional)       default: ext-ref/nxnative beside this repository
    SWR_DOTNET     the .NET that runs the shader translator                     default: ~/.local/share/dotnet-sdk/dotnet

An environment variable of the same name wins over the file. Missing keys give the paths used before this file existed,
so nothing changes until a key is set.

A separate install (2026-12-15): a second Game Shelf on one PC that shares nothing with the first (a release beside a developer's
checkout). It is one when SWR_INSTALL names its folder, or when the folder that holds this recompiler (a release folder: recomp/
beside gameshelf/) has a file 'separate-install' whose first line is that folder ('.' or a relative path counts from the file's
folder). Then that folder is the root, always in the one-folder layout, the config file is <root>/System/paths.env, and
~/.config/switchrecomp, the old shelf list, the old default folders and a developer's nxnative checkout are never read.
"""
import os

_HERE_REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def separate_install(repo=None, env=None):
    """the separate install's root folder, or None"""
    v = (os.environ if env is None else env).get('SWR_INSTALL')
    if v: return os.path.abspath(os.path.expanduser(v))
    base = os.path.dirname(repo or _HERE_REPO)
    try:
        with open(os.path.join(base, 'separate-install'), encoding='utf-8') as f: v = f.readline().strip()
    except OSError: return None
    return os.path.abspath(os.path.join(base, os.path.expanduser(v))) if v else None


INSTALL = separate_install()
CONFIG = (os.path.join(INSTALL, 'System', 'paths.env') if INSTALL else
          os.path.join(os.environ.get('XDG_CONFIG_HOME') or os.path.expanduser('~/.config'), 'switchrecomp', 'paths.env'))
_DEFAULTS = {
    'SWR_REPO': os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
    'SWR_ROOT': '~/Games/Game Shelf',
    'SWR_GAMES': '~/Games/Game Shelf',
    'SWR_NXNATIVE': os.path.join(os.path.dirname(_HERE_REPO), 'ext-ref', 'nxnative'),
    'SWR_DOTNET': '~/.local/share/dotnet-sdk/dotnet',
}


def _file():
    out = {}
    try:
        with open(CONFIG, encoding='utf-8') as f:
            for line in f:
                line = line.strip()
                if not line or line.startswith('#') or '=' not in line: continue
                k, v = line.split('=', 1)
                v = v.split(' #', 1)[0].strip().strip('"\'')
                if k.strip() in _DEFAULTS and v: out[k.strip()] = v
    except OSError: pass
    return out


def get(name):
    """the path for SWR_REPO / SWR_ROOT / SWR_GAMES / SWR_NXNATIVE / SWR_DOTNET: environment, then the file, then the default"""
    if name == 'SWR_ROOT' and INSTALL: return INSTALL
    if name == 'SWR_NXNATIVE' and INSTALL and not (os.environ.get(name) or _file().get(name)):
        return os.path.join(INSTALL, 'System', 'nxnative')   # not a developer's checkout in the same home (optional: usually not there)
    v = os.environ.get(name) or _file().get(name) or _DEFAULTS[name]
    return os.path.abspath(os.path.expanduser(v))


def explicit(name):
    """the path for name only when the environment or the file sets it, else None"""
    v = os.environ.get(name) or _file().get(name)
    return os.path.abspath(os.path.expanduser(v)) if v else None


def _xdg(var, default):
    return os.environ.get(var) or os.path.expanduser(default)


def claimed(root):
    """True when root belongs to a separate install (b47): it holds System/separate, which that install writes when it makes or
    uses its root. An ordinary install never takes such a folder for its own, even at the default place (2026-12-15: a release put
    at ~/Games/Game Shelf was taken by the developer's install on the same PC for its shelf and system folders)"""
    return os.path.isfile(os.path.join(root, 'System', 'separate'))


def root_layout(root):
    """2 when root is a one-folder install (b45): it holds a file 'layout' whose first line is 2. Else 1: the folders used before.
    A separate install's root is nobody else's: 1 for every other install"""
    try:
        with open(os.path.join(root, 'layout'), encoding='ascii', errors='replace') as f: two = f.readline().strip() == '2'
    except OSError: return 1
    return 2 if two and (INSTALL or not claimed(root)) else 1


def drive_problem(folder):
    """'' when the drive under folder (its nearest existing parent) can hold a Game Shelf folder, else why not, in plain words.
    A game's folder needs links (Prepared graphics) and programs that may run; a USB stick or SD card formatted for cameras and
    Windows (FAT, exFAT) has no links, and a drive mounted noexec runs nothing. Found 2026-12-15: a move to an exFAT SD card
    copied everything and then failed on the first link."""
    import uuid
    up = os.path.abspath(folder)
    while not os.path.isdir(up) and up != os.path.dirname(up): up = os.path.dirname(up)
    try:
        if os.statvfs(up).f_flag & os.ST_NOEXEC: return "programs can't be run from that drive (it is mounted noexec)"
    except OSError: pass
    probe = os.path.join(up, '.gameshelf-probe-' + uuid.uuid4().hex[:8])
    try: os.symlink('probe', probe)
    except PermissionError as e:
        if not os.access(up, os.W_OK): return ''   # not writable: the caller's own check says so
        return "that drive can't hold links, which games need (USB sticks and SD cards are often formatted that way: FAT or exFAT)"
    except OSError as e:
        import errno
        if e.errno in (errno.EPERM, errno.ENOSYS, errno.EOPNOTSUPP): return "that drive can't hold links, which games need (USB sticks and SD cards are often formatted that way: FAT or exFAT)"
        return ''
    else:
        try: os.unlink(probe)
        except OSError: pass
    return ''


def recorded_location(root):
    """where root says it was when its files were last put right (System/location, b47), or None. Other than root itself: the
    folder was moved by hand, and tools/move_root.py adopt puts the paths its files hold right"""
    try:
        with open(os.path.join(root, 'System', 'location'), encoding='utf-8') as f: return f.readline().rstrip('\n') or None
    except OSError: return None


def _resolve():
    """the module's paths, from the config and the root's layout (again after ensure_root made a root)"""
    global REPO, ROOT, ROOT_LAYOUT, GAMES, NXNATIVE, DOTNET, NXNATIVE_GAMES, SHELF_DIR, SHELF, ART, BACKUPS, STATE, CACHE, TRANSLATORS
    REPO = get('SWR_REPO'); NXNATIVE = get('SWR_NXNATIVE'); DOTNET = get('SWR_DOTNET')
    NXNATIVE_GAMES = os.path.join(NXNATIVE, 'dm', 'games')
    ROOT = get('SWR_ROOT'); ROOT_LAYOUT = 2 if INSTALL else root_layout(ROOT)   # a separate install: one folder even before it is made
    if ROOT_LAYOUT == 2:
        # one folder (b45): Games/ (moved elsewhere only when SWR_GAMES says so), Shelf/, System/
        GAMES = explicit('SWR_GAMES') or os.path.join(ROOT, 'Games')
        SHELF_DIR = os.path.join(ROOT, 'Shelf'); ART = 'Covers'; BACKUPS = os.path.join(SHELF_DIR, 'Backups')
        STATE = os.path.join(ROOT, 'System', 'Add Game'); CACHE = os.path.join(ROOT, 'System', 'Cache')
        TRANSLATORS = os.path.join(ROOT, 'System', 'Translators')
    else:
        GAMES = get('SWR_GAMES')
        SHELF_DIR = os.path.join(_xdg('XDG_DATA_HOME', '~/.local/share'), 'gameshelf'); ART = 'art'; BACKUPS = SHELF_DIR
        STATE = os.path.join(_xdg('XDG_STATE_HOME', '~/.local/state'), 'gameshelf')
        CACHE = os.path.join(_xdg('XDG_CACHE_HOME', '~/.cache'), 'gameshelf-recomp')
        TRANSLATORS = os.path.join(GAMES, 'translators')
    SHELF = os.path.join(SHELF_DIR, 'games.json')


def is_fresh():
    """True on a PC with no install from before b45: no one-folder root yet, no old shelf list, no games folder named in the
    config, and nothing in the root folder. Only such a PC gets the one-folder layout by itself; an older install keeps its
    folders until tools/move_install.py moves it."""
    if INSTALL: return root_layout(ROOT) != 2   # a separate install is always one folder, whatever else this PC holds
    if ROOT_LAYOUT == 2 or claimed(ROOT): return False   # a separate install's folder is not ours to make ours
    old_shelf = os.path.join(_xdg('XDG_DATA_HOME', '~/.local/share'), 'gameshelf', 'games.json')
    if os.path.isfile(old_shelf) or explicit('SWR_GAMES'): return False
    try: return not os.listdir(ROOT)
    except FileNotFoundError: return True
    except OSError: return False


ROOT_FOLDERS = ('Games', os.path.join('Shelf', 'Covers'), os.path.join('Shelf', 'Backups'), os.path.join('System', 'Translators'),
                os.path.join('System', 'Add Game'), os.path.join('System', 'Cache'))


def make_root(root):
    """the one-folder layout's folders and marker in root (kept when there)"""
    for d in ROOT_FOLDERS: os.makedirs(os.path.join(root, d), exist_ok=True)
    with open(os.path.join(root, 'layout'), 'w', encoding='ascii') as f: f.write('2\n')
    mark_root(root)


def mark_root(root):
    """root's own notes (b47), written when missing: where it is (System/location), and for a separate install that it is one"""
    loc = os.path.join(root, 'System', 'location')
    if not os.path.isfile(loc):
        with open(loc, 'w', encoding='utf-8') as f: f.write(os.path.abspath(root) + '\n')
    if INSTALL and os.path.abspath(root) == INSTALL and not claimed(root):
        with open(os.path.join(root, 'System', 'separate'), 'w', encoding='utf-8') as f:
            f.write('This Game Shelf folder belongs to the separate install whose program is in %s\n' % os.path.dirname(_HERE_REPO))


def ensure_root():
    """on a fresh PC (is_fresh) make the one-folder root and switch this module's paths to it; -> the root's layout (1 or 2).
    Game Shelf does the same at its first start (library.cpp); this is for Add Game run from a terminal before it."""
    if is_fresh():
        make_root(ROOT); _resolve()
    elif ROOT_LAYOUT == 2 and os.path.isdir(os.path.join(ROOT, 'System')): mark_root(ROOT)   # a root from before b47 gets its notes
    return ROOT_LAYOUT


_resolve()

if __name__ == '__main__':
    if INSTALL: print('separate install: %s' % INSTALL)
    print('config: %s (%s)' % (CONFIG, 'found' if os.path.isfile(CONFIG) else 'not there: defaults'))
    for k in _DEFAULTS: print('%-13s %s' % (k, get(k)))
    print('%-13s %s' % ('layout', '2: one folder' if ROOT_LAYOUT == 2 else '1: the folders used before'))
    for k in ('GAMES', 'SHELF', 'STATE', 'CACHE', 'TRANSLATORS'): print('%-13s %s' % (k.lower(), globals()[k]))
