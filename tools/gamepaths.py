"""gamepaths: where one game's files are, in either folder layout (b45, 2026-12-15). Every tool asks here instead of
gluing '<exe>_data' or '<exe>.ini' together itself, so the layout is decided in one place.

    p = gamepaths.of('/games/Mario Kart World/Game/MKW')     # or the old '/games/mkw/MKW'
    p.ini, p.save, p.shaders, p.log ...

Layout 1 (every install before b45, and a developer's PC): all beside the program, told apart by name.

    <dir>/<Name>  <Name>_code.so  <Name>_build/  <Name>_data/{exefs,fonts,game.tsv,save,save-snapshots,...}
          <Name>.ini  <Name>.env  <Name>.hints  <Name>.log  <Name>_nvn/{cache,vk,prepare.json}  astc_cache/  captures/

Layout 2 (new installs): one folder per game under its real name, sorted by what a person looks for.

    <Title>/Game/                the program, <Name>_code.so, <Name>_build/, data/ (the game files read from the dump),
                                 Older versions/ (runtime copies kept for going back), and the marker file 'layout'
    <Title>/Saves/               Current/ (the save) and Earlier saves/ (its snapshots)
    <Title>/Screenshots/
    <Title>/Settings/            <Name>.ini, .env, .hints
    <Title>/Prepared graphics/   Shaders/, Pipelines/, Textures/, and what was prepared (prepare.json ...)
    <Title>/Logs/                <Name>.log, Add Game's build log, reports/

A game is in layout 2 when its program's folder is named Game and holds a file 'layout' whose first line is 2. Anything else
is layout 1, so a game nobody moved keeps working exactly as before. runtime/game_paths.h and Game Shelf's GamePaths follow
the same rules; tests/gamepaths_test.py holds all three to one table.
"""
import os

MARKER = 'layout'
GAME_DIR = 'Game'


def layout_of(exe):
    """1 or 2 for the game whose program is exe (see the rules above)"""
    d = os.path.dirname(os.path.abspath(exe))
    if os.path.basename(d) != GAME_DIR: return 1
    try:
        with open(os.path.join(d, MARKER), encoding='ascii', errors='replace') as f: return 2 if f.readline().strip() == '2' else 1
    except OSError: return 1


class GamePaths:
    """the paths of one game; attributes only, nothing is created or read here"""

    def __init__(self, exe, layout=None):
        exe = os.path.abspath(exe)
        self.exe = exe
        self.name = n = os.path.basename(exe)
        self.exe_dir = d = os.path.dirname(exe)
        self.layout = layout or layout_of(exe)
        j = os.path.join
        self.code = exe + '_code.so'
        self.build = exe + '_build'
        self.swap = exe + '.swap.json'
        if self.layout == 2:
            self.root = r = os.path.dirname(d)
            self.data = j(d, 'data')
            self.older = j(d, 'Older versions')
            self.settings = s = j(r, 'Settings')
            self.saves = j(r, 'Saves')
            self.save = j(r, 'Saves', 'Current')
            self.snapshots = j(r, 'Saves', 'Earlier saves')
            self.screenshots = j(r, 'Screenshots')
            self.prepared = g = j(r, 'Prepared graphics')
            self.shaders = j(g, 'Shaders')
            self.pipelines = j(g, 'Pipelines')
            self.textures = j(g, 'Textures')
            self.logs = l = j(r, 'Logs')
            self.run_dir = l          # the working folder of a run: developer dumps and measuring files land in Logs
            self.reports = j(l, 'reports')
        else:
            self.root = d
            self.data = exe + '_data'
            self.older = d
            self.settings = s = d
            self.saves = self.data
            self.save = j(self.data, 'save')
            self.snapshots = j(self.data, 'save-snapshots')
            self.screenshots = j(d, 'captures')
            self.prepared = g = exe + '_nvn'
            self.shaders = j(g, 'cache')
            self.pipelines = j(g, 'vk')
            self.textures = j(d, 'astc_cache')
            self.logs = l = d
            self.run_dir = d
            self.reports = j(d, 'reports')
        self.ini = j(s, n + '.ini')
        self.env = j(s, n + '.env')
        self.hints = j(s, n + '.hints')
        self.log = j(l, n + '.log')
        self.build_log = j(l, 'addgame-build.log')
        self.game_tsv = j(self.data, 'game.tsv')
        self.pipeline_seed = j(self.data, 'pipeline-seed.tsv')
        self.fonts = j(self.data, 'fonts')
        self.nro = j(self.data, 'nro')
        self.prepare_json = j(g, 'prepare.json')
        self.prepare_progress = j(g, 'prepare-progress.json')
        self.played_on = j(g, 'played-on.json')

    def prev(self, md5_8):
        """the runtime copy kept for going back, by the first 8 of its md5"""
        return os.path.join(self.older, '%s.prev-%s' % (self.name, md5_8))

    def folders(self):
        """the folders a new game needs before its first run, outermost first (layout 2 writes the marker with new_game)"""
        return [self.exe_dir, self.data, self.settings, self.save, self.snapshots, self.screenshots, self.prepared, self.logs]


def of(exe, layout=None):
    return GamePaths(exe, layout)


def games_in(games_dir):
    """every built game under games_dir, as GamePaths: layout 2 folders (<Title>/Game with the marker; a game per .ini in its
    Settings), and layout 1 games beside their <Name>.ini in games_dir itself or one folder below"""
    out = []
    try: subs = sorted(os.listdir(games_dir))
    except OSError: return out
    for base in [games_dir] + [os.path.join(games_dir, d) for d in subs]:
        if not os.path.isdir(base): continue
        g = os.path.join(base, GAME_DIR)
        two = layout_of(os.path.join(g, 'x')) == 2
        where, exe_dir = (os.path.join(base, 'Settings'), g) if two else (base, base)
        try: names = sorted(os.listdir(where))
        except OSError: continue
        for n in names:
            if n.endswith('.ini') and os.path.isfile(os.path.join(exe_dir, n[:-4])): out.append(GamePaths(os.path.join(exe_dir, n[:-4])))
    return out


def new_game(games_dir, title, name):
    """-> GamePaths of a new layout-2 game <games_dir>/<title>/Game/<name>, its folders and marker made. title is the folder's
    name as a person sees it: characters no file system takes are dropped, and an empty result falls back to name."""
    return make_layout2(os.path.join(os.path.abspath(games_dir), safe_title(title, name), GAME_DIR, name))


def safe_title(title, fallback):
    """title as a folder name: characters no file system takes dropped; empty -> fallback"""
    return ''.join(c for c in title if c not in '/\\:*?"<>|' and ord(c) >= 32).strip(' .') or fallback


def make_layout2(exe):
    """-> GamePaths of the layout-2 game whose program is (or will be) exe, a path ending in Game/<Name>: its folders and marker made"""
    d = os.path.dirname(os.path.abspath(exe))
    if os.path.basename(d) != GAME_DIR: raise ValueError('%s is not in a folder named %s' % (exe, GAME_DIR))
    os.makedirs(d, exist_ok=True)
    with open(os.path.join(d, MARKER), 'w', encoding='ascii') as f: f.write('2\n')
    p = GamePaths(exe, 2)
    for x in p.folders(): os.makedirs(x, exist_ok=True)
    return p


if __name__ == '__main__':
    import sys
    for a in sys.argv[1:]:
        p = of(a)
        print('%s: layout %d' % (a, p.layout))
        for k, v in sorted(vars(p).items()):
            if k not in ('layout', 'name'): print('  %-17s %s' % (k, v))
