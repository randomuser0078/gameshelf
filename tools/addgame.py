#!/usr/bin/env python3
"""add a game: one command from a game package (.nup / .nsp, or a folder with exefs/ + romfs/) to a native Linux
build that Game Shelf lists with a Play button.

    addgame.py <package>                     identify, profile, recompile, translate the shaders, put it on the shelf
    addgame.py <package> --identify          only say what the package is and what would happen (JSON, for the shelf)

Steps, each written to --status (JSON, replaced atomically) for Game Shelf to show, and as plain lines on stdout:
  1 identify   the title id from the package's NPDM; the name from the game's profile. Then the checks that would stop the
               add later (disk space, gcc, the runtime built, the game not running) stop it now; a runtime older than its
               sources, no shader translator or no fonts are warnings
  2 profile    ours (profiles/<title id>/game.tsv), else nxnative's (ext-ref/nxnative/dm/games/<title id>/game.tsv) copied in,
               else none: the game runs on the general defaults, which may not be enough (said in the result)
  3 build      switchrecomp.py into <builds>/<dir>/<Name>, the game's INI written first with renderer=vulkan (new builds
               default to OpenGL). The full log is <dir>/addgame-build.log
  4 capture    the game runs once (windowed, muted, up to CAPTURE_S seconds): a game that decodes code at run time (Mario
               Tennis Fever) hands it to ldr:ro, the runtime saves it to <Name>_data/nro/ and the build runs again with it
               compiled in (otherwise it would run interpreted: a black screen). Stops early once the game draws
  5 shelf      the entry in Game Shelf's games.json (a backup beside it first), replaced if the id is there already. From here the
               game can be played (since 2026-12-03; before, only after the shaders)
  6 prepare    state "preparing": tools/prepare_game.py, the same code as Game Shelf's background catch-up: the shaders
               (nxs_prebuild, with the translator the game will run; after the test run, so a CRA archive (Mario Tennis Fever) is
               read through the code that run saved) and the textures (tools/texprep, into the game's pack). Game Shelf says the
               game is playable but best left until this is done; Play stops it, and the catch-up finishes it later
A failure stops at its step with the reason and the log's last lines in the status, so a problem can be read without
digging. No files are deleted: a rebuild of a game that has a build folder needs --rebuild and writes over it.

Done steps are recorded in <dir>/addgame-progress.json; --resume skips them (a failed or interrupted add picks up at the
step that stopped: the build itself reuses the objects it compiled already). The test run changes no
system setting and asks for no password (since 0.1.6 the game's memory sits at a base address, not at page 0). The PC does not go to sleep on idle while an add runs (systemd-inhibit). The test
run also gives the health verdict (status "health", and on the shelf entry): starts / starts with problems / does not start.
The build's estimate comes from earlier adds (~/.local/state/gameshelf/addgame-history.json: seconds per MB of code), a
desktop notification says when it is done or failed, and nxnative's code patches for the game (patches.py, Mac only, not
imported) are summarized from their BINDING list in a warning.
"""
import argparse, datetime, json, os, re, shutil, signal, subprocess, sys, time

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))   # the repository
HOME = os.path.expanduser('~')
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import swrpaths   # ~/.config/switchrecomp/paths.env; missing keys = the paths used before
import gamepaths  # b45: a game's folders in either layout
# a PC with no install from before b45 gets the one-folder layout. Not when a game file is only looked at (--identify, which Game
# Shelf runs while its first run still asks where the folder goes, b47): nothing is made before the person said where
if '--identify' not in sys.argv[1:]: swrpaths.ensure_root()
BUILDS = swrpaths.GAMES
NXNATIVE_GAMES = swrpaths.NXNATIVE_GAMES
SHELF = swrpaths.SHELF
DOTNET = swrpaths.DOTNET   # only for a translator of the .NET kind; the native one (2026-12-02) needs none
import translator   # the shader translator each game runs (tools/translator.py)
TRANSLATOR_BIN = os.path.join(HERE, 'tools', 'nxshader', 'xlate_bin')


def translator_runs():
    """the repository's translator can run here: its native build, or its .NET build and a dotnet to run it"""
    sys.path.insert(0, os.path.join(HERE, 'tools', 'nxshader'))
    import nxs_front
    if nxs_front.native_exe(TRANSLATOR_BIN): return True
    return os.path.isfile(os.path.join(TRANSLATOR_BIN, 'dmsh_xlate.dll')) and (os.path.isfile(DOTNET) or bool(shutil.which('dotnet')))
RUNTIME = os.path.join(HERE, 'bin', 'runtime_linux_x11')
# stand-ins for the system fonts (FontStandard.ttf ...), small enough for games' font engines: the repository's copy (third_party/
# shared-fonts, 2026-12-02: before, only the first PC's games folder had them), else <games folder>/shared-fonts
FONTS = next((d for d in (os.path.join(HERE, 'third_party', 'shared-fonts'), os.path.join(BUILDS, 'shared-fonts'))
              if os.path.isfile(os.path.join(d, 'FontStandard.ttf'))), os.path.join(BUILDS, 'shared-fonts'))
STEPS = ['identify', 'profile', 'build', 'capture', 'shelf', 'prepare']
CAPTURE_S = 75        # longest test run; most games draw within 10 s
CAPTURE_ROUNDS = 2    # a module compiled in may load another one
FREE_GB = 30   # C code, objects and the code library of a large game, with room to spare
BUILD_RUNTIME = 'python3 tools/build_nvn.py --linux && python3 switchrecomp.py --build-runtime --target linux --backend x11 --cc gcc'
# what to do about a missing runtime: a release has no sources to build it from the way a checkout does (2026-12-18)
RUNTIME_HOW = ('Build it first: ' + BUILD_RUNTIME) if os.path.exists(os.path.join(HERE, '.git')) else \
    'A part of Game Shelf is missing. Download Game Shelf again, then add the game once more.'

INI = """; %(title)s - SwitchRecomp settings (written by addgame.py; the game rewrites it with every option explained at its first start)
[Display]
docked=1
fullscreen=1
language=1
[Graphics]
renderer=vulkan
"""

sys.path.insert(0, HERE)


class Failed(Exception):
    """a step that cannot go on: what went wrong, in words, and where to look"""
    def __init__(self, message, detail=''):
        super().__init__(message); self.message = message; self.detail = detail


class Status:
    def __init__(self, path):
        self.path = path
        self.s = {'state': 'starting', 'step': 0, 'steps': len(STEPS), 'stepName': '', 'percent': 0, 'message': '', 'detail': '',
                  'warnings': [], 'started': datetime.datetime.now().isoformat(timespec='seconds'), 'pid': os.getpid()}

    def set(self, **kw):
        self.s.update(kw); self.s['updated'] = datetime.datetime.now().isoformat(timespec='seconds')
        if not self.path: return
        os.makedirs(os.path.dirname(self.path), exist_ok=True)
        tmp = self.path + '.tmp'
        with open(tmp, 'w', encoding='utf-8') as f: json.dump(self.s, f, indent=1, ensure_ascii=False)
        os.replace(tmp, self.path)

    def step(self, name, message):
        i = STEPS.index(name) + 1
        # 'preparing': the game is on the shelf already and can be played; Game Shelf shows it with Play, and Play stops this step
        self.set(state='preparing' if name == 'prepare' else 'running', step=i, stepName=name, message=message, detail='', percent=0)
        say('[%d/%d] %s' % (i, len(STEPS), message))

    def warn(self, text):
        self.s['warnings'].append(text); self.set(); say('warning: ' + text)


def say(text):
    print(text, flush=True)


def inhibit_sleep(info):
    """no sleep on idle while the add runs (closing the lid still sleeps): the lock ends with this process"""
    try:
        return subprocess.Popen(['systemd-inhibit', '--what=sleep:idle', '--who=Add Game', '--mode=block',
                                 '--why=Recompiling %s' % info['name'], 'cat'], stdin=subprocess.PIPE,
                                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    except OSError: return None


HISTORY = os.path.join(swrpaths.STATE, 'addgame-history.json')


def code_mb(info):
    return info.get('codeMB') or 0


def history():
    try:
        with open(HISTORY, encoding='utf-8') as f: return json.load(f)
    except (OSError, ValueError): return []


def remember(step, seconds, info, fresh=True):
    """how long a step took for how much code, for the next add's estimate (the last 50 kept)"""
    h = history() + [{'step': step, 'seconds': round(seconds), 'codeMB': round(code_mb(info), 1), 'fresh': fresh,
                      'game': info.get('titleId'), 'date': datetime.date.today().isoformat()}]
    os.makedirs(os.path.dirname(HISTORY), exist_ok=True)
    tmp = HISTORY + '.tmp'
    with open(tmp, 'w', encoding='utf-8') as f: json.dump(h[-50:], f, indent=1)
    os.replace(tmp, HISTORY)


def estimate_min(step, info, fresh=True):
    """minutes a step should take, from earlier adds' seconds per MB of code (a fresh build is not compared with a reused one); None without any"""
    rates = [r['seconds'] / r['codeMB'] for r in history() if r['step'] == step and r.get('codeMB') and r.get('fresh', True) == fresh]
    if not rates or not code_mb(info): return None
    rates.sort(); rate = rates[len(rates) // 2]
    return max(1, round(rate * code_mb(info) / 60))


def notify(title, body, urgent=False):
    """a desktop notification (the shelf may be closed while an add runs); nothing if it cannot be shown"""
    try:
        subprocess.run(['notify-send', '-a', 'Game Shelf', '-i', 'applications-games', '-u', 'critical' if urgent else 'normal', title, body],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=10)
    except (OSError, subprocess.TimeoutExpired): pass


class Progress:
    """the steps an add of this game finished, in <dir>/addgame-progress.json, for --resume"""
    def __init__(self, info, fresh):
        self.path = os.path.join(info['buildDir'], 'addgame-progress.json'); self.d = {}
        if not fresh:
            try:
                with open(self.path, encoding='utf-8') as f: self.d = json.load(f)
            except (OSError, ValueError): self.d = {}
            if self.d.get('titleId') != info['titleId']: self.d = {}
        self.d.update(titleId=info['titleId'], package=info['package'])
        self.d.setdefault('done', [])

    def has(self, step): return step in self.d['done']

    def mark(self, step):
        if step not in self.d['done']: self.d['done'].append(step)
        self.d['updated'] = datetime.datetime.now().isoformat(timespec='seconds')
        os.makedirs(os.path.dirname(self.path), exist_ok=True)
        tmp = self.path + '.tmp'
        with open(tmp, 'w', encoding='utf-8') as f: json.dump(self.d, f, indent=1)
        os.replace(tmp, self.path)


def read_tsv(path):
    out = {}
    with open(path, encoding='utf-8', errors='replace') as f:
        for line in f:
            if line.startswith('#') or '\t' not in line: continue
            k, v = line.rstrip('\n').split('\t', 1)
            out.setdefault(k.strip(), v.strip())
    return out


def out_name(name):
    """'Mario Tennis Fever' -> 'MarioTennisFever' (the executable's name), 'Pokémon Legends: Z-A' -> 'PokemonLegendsZA'"""
    import unicodedata
    ascii_ = unicodedata.normalize('NFKD', name).encode('ascii', 'ignore').decode()
    words = re.findall(r'[A-Za-z0-9]+', ascii_)
    n = ''.join(w[:1].upper() + w[1:] for w in words)
    return n[:40] or 'Game'


def identify(package):
    """-> dict: what the package is and where it would go"""
    import nxloader
    if not os.path.exists(package): raise Failed('The file %s does not exist' % package)
    import contextlib
    try:
        with contextlib.redirect_stdout(sys.stderr):   # the loader's own notes ("patch applied") stay out of --identify's JSON
            mods, npdm, romfs = nxloader.load_program(package)
        info = nxloader.parse_npdm(npdm)
    except Exception as e:
        raise Failed('The package could not be read: %s' % e,
                     'It may be incomplete (a truncated copy), encrypted with keys this PC does not have, or not a game package.')
    tid = '%016X' % info['title_id']
    ours = os.path.join(HERE, 'profiles', tid, 'game.tsv')
    theirs = os.path.join(NXNATIVE_GAMES, tid, 'game.tsv')
    profile = 'ours' if os.path.isfile(ours) else 'nxnative' if os.path.isfile(theirs) else 'none'
    meta = read_tsv(ours if profile == 'ours' else theirs) if profile != 'none' else {}
    name = meta.get('name') or (info['name'] if info['name'] not in ('', 'Application') else '') or \
        os.path.splitext(os.path.basename(os.path.normpath(package)))[0]
    name = re.sub(r'\s*\[[0-9A-Fa-f]{16}\].*$', '', name).strip() or name   # "Game [0100...][v1]" file names
    exe_name = out_name(name)
    existing = find_shelf_entry(tid, exe_name)
    if existing:   # a game on the shelf keeps its folder and executable name (dkb/DKB, not dkb/DonkeyKongBananza)
        build_dir, exe_name = os.path.dirname(existing['exe']), os.path.basename(existing['exe'])
    else:
        # a one-folder install (b45): <Games>/<the game's name>/Game, sorted folders beside it; else as before, <games>/<name>
        build_dir = os.path.join(BUILDS, gamepaths.safe_title(name, exe_name), gamepaths.GAME_DIR) if swrpaths.ROOT_LAYOUT == 2 else os.path.join(BUILDS, exe_name.lower())
    return {'titleId': tid, 'name': name, 'exeName': exe_name, 'profile': profile, 'profileVersion': meta.get('package', ''),
            'modules': [m.name for m in mods], 'codeMB': round(sum(m.text[1] for m in mods) / 2**20 + captured_mb(build_dir, exe_name), 1),
            'buildDir': build_dir, 'exe': os.path.join(build_dir, exe_name),
            'built': os.path.isfile(os.path.join(build_dir, exe_name)), 'onShelf': bool(existing), 'package': os.path.abspath(package),
            'nxnativePatches': os.path.isfile(os.path.join(NXNATIVE_GAMES, tid, 'patches.py'))}


def captured_mb(build_dir, exe_name):
    """code an earlier test run saved (<Name>_data/nro): it is compiled in too"""
    d = gamepaths.of(os.path.join(build_dir, exe_name)).nro
    try: return sum(os.path.getsize(os.path.join(d, n)) for n in os.listdir(d) if n.endswith('.nro')) / 2**20
    except OSError: return 0


def find_shelf_entry(tid, exe_name):
    try:
        with open(SHELF, encoding='utf-8') as f: games = json.load(f).get('games', [])
    except (OSError, ValueError): return None
    for g in games:
        exe = os.path.expanduser(g.get('exe', ''))
        if g.get('titleId', '').upper() == tid or os.path.basename(exe) == exe_name:
            return dict(g, exe=exe)
    return None


def write_run_env(tid, path):
    """a26: the profile's run.env (switches the game needs on every run, e.g. SWR_DOCKED=1) into <Name>.env beside the game. A .env
    already there keeps its other lines; for a variable the profile sets, the profile's line replaces the old one. -> the variables written"""
    src = os.path.join(HERE, 'profiles', tid, 'run.env')
    if not os.path.isfile(src): return []
    with open(src, encoding='utf-8') as f: prof = f.read().splitlines()
    var = lambda l: l.strip().removeprefix('export ').split('=', 1)[0].strip() if '=' in l and not l.lstrip().startswith('#') else None
    mine = [v for v in map(var, prof) if v]
    head = '# from profiles/%s/run.env (Add Game):' % tid
    old, keep = None, []
    if os.path.isfile(path):
        with open(path, encoding='utf-8') as f: old = f.read()
        keep = [l for l in old.splitlines() if var(l) not in mine and l not in prof and l != head]   # the profile's own lines come back below
    lines = keep + ([head] if keep else []) + prof
    if old == '\n'.join(lines) + '\n': return mine   # already so
    tmp = path + '.tmp'
    with open(tmp, 'w', encoding='utf-8') as f: f.write('\n'.join(lines) + '\n')
    os.replace(tmp, path)
    say('  run switches from the profile: %s' % ' '.join(mine))
    return mine


def import_profile(info, st):
    tid = info['titleId']
    if info['profile'] == 'ours':
        say('  profile: profiles/%s (ours)' % tid); return
    if info['profile'] == 'none':
        st.warn('No profile for %s: it is built on the general defaults. If it does not start, the profile is the first thing to look at '
                '(memory layout, modules, shader location).' % tid); return
    src = os.path.join(NXNATIVE_GAMES, tid, 'game.tsv'); dst_dir = os.path.join(HERE, 'profiles', tid)
    os.makedirs(dst_dir, exist_ok=True)
    try: rev = subprocess.run(['git', '-C', NXNATIVE_GAMES, 'log', '-1', '--format=%h'], capture_output=True, text=True).stdout.strip()
    except OSError: rev = '?'
    lines = ['# %s: imported from nxnative dm/games/%s/game.tsv (MIT, (c) seedds) at %s by tools/addgame.py on %s.\n'
             % (info['name'], tid, rev or '?', datetime.date.today().isoformat()),
             '# The Mac-only keys (ipa, app_category) are left out; the rest is nxnative\'s, unchanged.\n']
    with open(src, encoding='utf-8') as f:
        for line in f:
            if line.split('\t', 1)[0] in ('ipa', 'app_category'): continue
            lines.append(line)
    with open(os.path.join(dst_dir, 'game.tsv'), 'w', encoding='utf-8') as f: f.writelines(lines)
    say('  profile: imported from nxnative into profiles/%s' % tid)
    if info['nxnativePatches']:
        what = nxnative_patches(tid)
        st.set(nxnativePatches=what)
        st.warn('nxnative patches this game\'s own code on the Mac (not imported; leads if something misbehaves)%s'
                % (': ' + '; '.join('%s (%s)' % (w, p) for p, w in what[:5]) + (' and %d more' % (len(what) - 5) if len(what) > 5 else '') if what else ''))


def nxnative_patches(tid):
    """what nxnative's patches.py for this game does, from its BINDING list: [(purpose, what)]. Read as syntax, never run"""
    import ast
    try:
        with open(os.path.join(NXNATIVE_GAMES, tid, 'patches.py'), encoding='utf-8') as f: tree = ast.parse(f.read())
    except (OSError, SyntaxError, ValueError): return []
    out = []
    for node in tree.body:
        if not (isinstance(node, ast.Assign) and any(getattr(t, 'id', '') == 'BINDING' for t in node.targets)): continue
        for d in getattr(node.value, 'elts', []):
            if not isinstance(d, ast.Dict): continue
            f = {k.value: v.value for k, v in zip(d.keys, d.values)
                 if isinstance(k, ast.Constant) and isinstance(v, ast.Constant) and isinstance(v.value, str)}
            what = f.get('what') or (f.get('why', '').split(';')[0].split(',')[0][:80])   # 'what' may be a name set elsewhere
            if what: out.append((f.get('purpose', 'other'), what.split(':')[0].strip()))
    doc = (ast.get_docstring(tree) or '').strip().split('\n')[0].rstrip('.')
    if not out and doc: out = [('code', doc[:100])]   # BINDING built elsewhere: the file's own one-line summary
    if not out:   # else which kinds of patch the file registers
        kinds = {'FRAME_STEP': ('frame rate', 'frame step'), 'MATCH_FRAME_STEP': ('frame rate', 'frame step'),
                 'CUTS': ('code', 'instructions cut'), 'MATCH_CUTS': ('code', 'instructions cut'),
                 'STUBS': ('code', 'code replaced'), 'MATCH_STUBS': ('code', 'code replaced')}
        names = {t.id for n in tree.body if isinstance(n, ast.Assign) for t in n.targets if isinstance(t, ast.Name)}
        out = sorted({kinds[k] for k in names if k in kinds})
    return out


def newest_source(root, exts=('.c', '.h', '.cpp', '.m')):
    t = 0
    for base, dirs, names in os.walk(root):
        dirs[:] = [d for d in dirs if not d.startswith('.') and d not in ('build', 'third_party', 'external')]
        for n in names:
            if n.endswith(exts):
                try: t = max(t, os.path.getmtime(os.path.join(base, n)))
                except OSError: pass
    return t


def preflight(info, a, st, prog):
    """what would stop the add later, checked before the long build: a reason to stop now (Failed), or a warning"""
    d = info['buildDir']
    if not prog.has('build'):
        if free_gb(d) < FREE_GB:
            raise Failed('Not enough disk space: %.0f GB free, about %d GB needed for the build' % (free_gb(d), FREE_GB),
                         'Free some space on the drive that holds %s and add the game again.' % BUILDS)
        if not shutil.which('gcc'):
            # the system's own gcc (chosen 2026-12-02): Game Shelf's This PC offers to install it; else the distro's command
            try:
                import setup_check
                inst = setup_check.installer()
                pk = setup_check.PACKAGES['compiler'].get(inst['manager'], [])
                how = ('Install it with: %s %s' % (setup_check.MANAGERS[inst['manager']][2], ' '.join(pk))) if pk else ''
            except Exception: how = ''
            raise Failed('The C compiler (gcc) is not installed',
                         (how + '. ' if how else '') + 'Game Shelf can install it for you: Help, then Check this PC.')
    if not os.path.isfile(RUNTIME):
        raise Failed('Game Shelf\'s game runtime is missing (%s)' % RUNTIME, RUNTIME_HOW)
    try:
        running = subprocess.run(['pgrep', '-x', info['exeName'][:15]], capture_output=True).returncode == 0
    except OSError: running = False
    if running and os.path.isfile(info['exe']):
        raise Failed('%s is running: close it first' % info['name'], 'The build replaces its program and the test run starts it again.')
    # Only in a developer's checkout: a release ships the runtime its check passed with, and its source files carry the time the
    # release was packed (all "newer" than the runtime), so there the warning was false and its advice (rebuild) no use (a5, 2026-12-03)
    newest = newest_source(os.path.join(HERE, 'runtime')) if os.path.exists(os.path.join(HERE, '.git')) else 0
    if newest > os.path.getmtime(RUNTIME) + 60:
        st.warn('The runtime was changed after it was last built (%s): this game gets the built one. Rebuild it first for the changes: '
                + BUILD_RUNTIME
                % datetime.datetime.fromtimestamp(os.path.getmtime(RUNTIME)).strftime('%b %d %H:%M'))
    if not a.no_shaders and not translator_runs():
        st.warn('The shader translator cannot run here (%s): the shaders are translated while the game runs (slow first minutes)' % TRANSLATOR_BIN)
    if not os.path.isdir(FONTS):
        st.warn('No stand-in fonts in %s: the game gets a desktop font, which some games cannot load' % FONTS)


def free_gb(path):
    while not os.path.exists(path): path = os.path.dirname(path)
    return shutil.disk_usage(path).free / 2 ** 30


def run_logged(cmd, cwd, log_path, on_line, env=None):
    """the command's output into the log and through on_line; -> (exit code, last 40 lines)"""
    tail = []
    with open(log_path, 'a', encoding='utf-8') as log:
        log.write('\n$ %s\n' % ' '.join(cmd)); log.flush()
        p = subprocess.Popen(cmd, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace', env=env, bufsize=1)
        for line in p.stdout:
            log.write(line); log.flush()
            line = line.rstrip('\n'); tail = (tail + [line])[-40:]
            on_line(line)
        return p.wait(), tail


def build(info, a, st, again=False):
    d = info['buildDir']; name = info['exeName']
    if info['built'] and not a.rebuild and not a.resume and not again:
        raise Failed('%s is built already in %s' % (info['name'], d), 'Add it again with "rebuild" to compile it once more (its saves and settings stay).')
    if free_gb(d) < FREE_GB:
        raise Failed('Not enough disk space: %.0f GB free, about %d GB needed for the build' % (free_gb(d), FREE_GB))
    os.makedirs(d, exist_ok=True)
    if swrpaths.ROOT_LAYOUT == 2 and os.path.basename(d) == gamepaths.GAME_DIR and not os.path.isfile(os.path.join(d, name)):
        gamepaths.make_layout2(os.path.join(d, name))   # a new game in a one-folder install: its folders and marker, before anything is written
    gp = gamepaths.of(os.path.join(d, name))
    ini = gp.ini
    if not os.path.exists(ini):
        with open(ini, 'w', encoding='utf-8') as f: f.write(INI % {'title': info['name']})
    write_run_env(info['titleId'], gp.env)
    if not os.path.isfile(RUNTIME):
        raise Failed('Game Shelf\'s game runtime is missing (%s)' % RUNTIME, RUNTIME_HOW)
    log = gp.build_log
    st.set(log=log, buildDir=d)
    jobs = build_jobs(a.jobs)
    if jobs < a.jobs: print('  compiling %d at a time, not %d: this PC has %.1f GB of memory free' % (jobs, a.jobs, mem_available_mb() / 1024), flush=True)
    cmd = [sys.executable, '-u', os.path.join(HERE, 'switchrecomp.py'), info['package'], '-o', name, '--outdir', d, '--target', 'linux',
           '--backend', 'x11', '--cc', 'gcc', '--no-shaders', '--runtime', RUNTIME, '--jobs', str(jobs)]
    phase = {'p': 0.0}
    def on_line(line):
        m = re.search(r'C generated: (\d+)/(\d+)', line)
        if m: pct = 2 + 8 * int(m.group(1)) / max(int(m.group(2)), 1)
        else:
            m = re.search(r'compiled (\d+)/(\d+) \((\d+)s\)', line)
            if m:
                k, n, t = int(m.group(1)), int(m.group(2)), int(m.group(3)); pct = 10 + 88 * k / max(n, 1)
                left = t * (n - k) / max(k, 1)
                st.set(percent=round(pct, 1), detail='Compiling: %d of %d files, about %d min left' % (k, n, max(1, round(left / 60)))); phase['p'] = pct; return
            elif line.startswith('Linking'): pct = 98
            elif line.startswith('Analyzing'): pct = 1
            else: return
        phase['p'] = pct; st.set(percent=round(pct, 1), detail=line.strip())
    code, tail = run_logged(cmd, HERE, log, on_line)
    if code != 0 or not os.path.isfile(os.path.join(d, name)):
        reason = next((l for l in reversed(tail) if l.startswith(('Cannot load', 'C compiler', 'Error', 'error', 'Traceback'))), '')
        raise Failed('The build failed%s' % (': ' + reason if reason else ' (exit code %d)' % code), '\n'.join(tail[-15:]))
    install_fonts(info, st)


def install_fonts(info, st):
    """the stand-in system fonts into <Name>_data/fonts (the runtime's pl:u serves them). Without them the runtime falls back to a desktop
    TTF, which some games' font engines are too small to load (Mario Tennis Fever: 50 KB, every glyph lookup missed, a boot hang)"""
    dst = gamepaths.of(info['exe']).fonts
    if not os.path.isdir(FONTS):
        st.warn('No stand-in fonts in %s: the game gets a desktop font, which some games cannot load' % FONTS); return
    os.makedirs(dst, exist_ok=True)
    for f in sorted(os.listdir(FONTS)):
        if f.lower().endswith(('.ttf', '.bfttf')) and not os.path.exists(os.path.join(dst, f)):
            shutil.copyfile(os.path.join(FONTS, f), os.path.join(dst, f))


def game_env(info):
    """the environment of a test run: <Name>.env beside the game (plain VAR=value lines, as run-game reads it), no sound,
    and a crash only ends the run"""
    env = dict(os.environ)
    try:
        with open(gamepaths.of(info['exe']).env, encoding='utf-8') as f:
            for line in f:
                line = line.strip()
                if line and not line.startswith('#') and '=' in line:
                    k, v = line.split('=', 1); env[k.strip()] = v.strip().strip('"\'')
    except OSError: pass
    env.update(SDL_AUDIODRIVER='dummy', SWR_NO_DIALOGS='1', SWR_FIRST_PLAY_NOTE='0', SWR_TEXT_PROMPT='0', SDL_NO_SIGNAL_HANDLERS='1')
    return env


class Health:
    """what one test run showed, from the game's log: the verdict and its reasons in words"""
    def __init__(self):
        self.frames = []; self.fatal = ''; self.svc_break = 0; self.device_lost = 0; self.red = 0; self.not_impl = set()
        self.failed_shaders = 0; self.movie = ''; self.ended_itself = None; self.seconds = 0

    def line(self, line):
        m = re.search(r'gpu: frames=(\d+).*?failed shader (\d+)', line)
        if m: self.frames.append(int(m.group(1))); self.failed_shaders = max(self.failed_shaders, int(m.group(2))); return
        if 'FATAL:' in line and not self.fatal: self.fatal = line.split('FATAL:', 1)[1].strip()
        elif 'called svcBreak' in line: self.svc_break += 1
        elif 'device lost' in line: self.device_lost += 1
        elif '[RED]' in line: self.red += 1
        elif '[not implemented]' in line:
            m = re.search(r'\[not implemented\] (\S+)', line)
            if m: self.not_impl.add(m.group(1))
        elif 'unsupported' in line and 'movie' in line and not self.movie: self.movie = line.split(']', 1)[-1].strip()

    def drawn(self): return bool(self.frames) and max(self.frames) > 0

    def verdict(self):
        """hard problems -> does not start; soft ones -> starts, with problems. [RED] lines and services not implemented are
        in every game that plays well (Ocarina: 4 and 2), so they are only noted (\'info\'), not counted against it"""
        hard, soft, info = [], [], []
        if self.fatal: hard.append(self.fatal)
        elif self.ended_itself is not None: hard.append('The game closed by itself after %.0f s (exit code %s)' % (self.seconds, self.ended_itself))
        if self.svc_break and 'svcBreak' not in self.fatal: hard.append('The game stopped itself (svcBreak)')
        if self.device_lost: hard.append('The GPU stopped responding (device lost)')
        if not self.drawn(): hard.append('No picture in %.0f s' % self.seconds)
        elif len(self.frames) >= 3 and self.frames[-1] == self.frames[-2] == self.frames[-3]:
            soft.append('The picture stopped updating (frozen at frame %d)' % self.frames[-1])
        if self.movie: soft.append(self.movie)
        if self.failed_shaders: soft.append('%d draws skipped: their shaders failed to translate' % self.failed_shaders)
        if self.red: info.append('%d [RED] lines in the log' % self.red)
        if self.not_impl: info.append('services not implemented: %s' % ', '.join(sorted(self.not_impl)[:6]))
        if hard: v, label = 'nostart', 'Does not start'
        elif soft: v, label = 'problems', 'Starts, with problems'
        else: v, label = 'starts', 'Starts and draws'
        return {'verdict': v, 'label': label, 'notes': (hard + soft)[:6], 'info': info, 'seconds': round(self.seconds),
                'date': datetime.date.today().isoformat()}


def capture_run(info, st, round_no):
    """run the game once; -> (the module files it saved (new names in <Name>_data/nro/), Health)"""
    d = info['buildDir']; name = info['exeName']; exe = os.path.join(d, name)
    gp = gamepaths.of(exe); nro_dir = gp.nro
    before = set(os.listdir(nro_dir)) if os.path.isdir(nro_dir) else set()
    game_log = gp.log
    env = game_env(info)
    h = Health(); t0 = time.time(); pos = 0; drawn = 0; last_new = None; saved = set()
    with open(gp.build_log, 'a', encoding='utf-8') as log:
        log.write('\n$ %s --fullscreen=0   (test run %d)\n' % (exe, round_no)); log.flush()
        p = subprocess.Popen([exe, '--fullscreen=0'], cwd=gp.run_dir, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)
        def read_log():
            nonlocal pos, drawn, last_new
            try:
                if os.path.getmtime(game_log) < t0: return
                with open(game_log, encoding='utf-8', errors='replace') as f:
                    if os.path.getsize(game_log) < pos: pos = 0
                    f.seek(pos); chunk = f.read(); pos = f.tell()
            except OSError: return
            for line in chunk.splitlines():
                h.line(line)
                m = re.search(r'gpu: frames=(\d+)', line)
                if m and int(m.group(1)) > 0: drawn += 1
                if 'ro: module saved' in line: log.write(line + '\n'); last_new = time.time() - t0
                if 'FATAL:' in line or 'called svcBreak' in line or 'device lost' in line: log.write(line + '\n')
        try:
            while p.poll() is None:
                time.sleep(0.5); t = time.time() - t0
                read_log()
                st.set(percent=round(min(100, 100 * t / CAPTURE_S), 1),
                       detail='The game is running in a window for a moment to find code it unpacks itself (%d s)' % t)
                if t > CAPTURE_S: break
                if drawn >= 2 and (last_new is None or t - last_new > 5): break   # drawing for ~10 s, nothing new lately
            if p.poll() is not None: h.ended_itself = p.returncode
        finally:
            if p.poll() is None:
                try: os.killpg(p.pid, signal.SIGINT)
                except OSError: pass
                try: p.wait(15)
                except subprocess.TimeoutExpired:
                    os.killpg(p.pid, signal.SIGKILL); p.wait()
        h.seconds = time.time() - t0
        time.sleep(0.3); read_log()   # the last lines it wrote while stopping
        if os.path.isdir(nro_dir): saved = set(n for n in os.listdir(nro_dir) if n.endswith('.nro')) - before
        v = h.verdict()
        log.write('test run %d: %.0f s, %s, %d module(s) saved; health: %s%s\n' % (round_no, h.seconds,
                  'drawing' if drawn else 'no frames drawn', len(saved), v['label'], ''.join('\n  - ' + n for n in v['notes'] + v['info'])))
    return sorted(saved), h


def capture(info, a, st):
    """-> the health verdict of the last run, or None when the game could not be run"""
    d = info['buildDir']; exe = os.path.join(d, info['exeName']); nro_dir = gamepaths.of(exe).nro
    # a resumed add whose rebuild with captured code did not finish: those modules are not compiled in yet
    if os.path.isdir(nro_dir) and os.path.isfile(exe) and \
            any(os.path.getmtime(os.path.join(nro_dir, n)) > os.path.getmtime(exe) for n in os.listdir(nro_dir) if n.endswith('.nro')):
        say('  code saved by an earlier test run is not compiled in yet: building again with it')
        build(info, a, st, again=True)
    h = None
    for r in range(1, CAPTURE_ROUNDS + 1):
        saved, h = capture_run(info, st, r)
        if not saved:
            say('  no code unpacked at run time' if r == 1 else '  nothing more unpacked')
            return h.verdict()
        say('  the game unpacked %d module(s) of code at run time: building again with them' % len(saved))
        st.set(message='%s unpacks more code when it starts: recompiling with it' % info['name'], percent=0, detail='')
        build(info, a, st, again=True)
    st.warn('%s still unpacked new code after %d rebuilds: parts of it may run slowly until it is built again' % (info['name'], CAPTURE_ROUNDS))
    return h.verdict() if h else None


def prepare(info, a, st):
    """tools/prepare_game.py: the shaders (translated with the translator the game runs) and the textures (into its pack), the same code
    Game Shelf's background catch-up runs, so a preparation that Play stopped is finished there later. Shaders ~3/4 of the time, textures ~1/4"""
    d = info['buildDir']; log = gamepaths.of(info['exe']).build_log
    parts = [p for p, off in (('shaders', a.no_shaders), ('pipelines', a.no_pipelines), ('textures', a.no_textures)) if not off]
    if not parts: return
    problems = []   # a part's "stopped"/"failed" line, kept as it goes by: a later part's lines push it out of run_logged's tail
    def on_line(line):   # prepare_game's own overall progress, in words a player reads ("progress: <percent> <words>")
        m = re.match(r'progress: ([\d.]+) (.*)', line)
        if m: st.set(percent=float(m.group(1)), detail=m.group(2))
        elif re.match(r'(shaders|pipelines|textures): .*\b(stopped|failed|could not)\b', line):
            problems.append(line.split(' (')[0])   # without the log path and exit code
    code, tail = run_logged([sys.executable, '-u', os.path.join(HERE, 'tools', 'prepare_game.py'), info['exe'], '--parts', ','.join(parts),
                             '--jobs', str(a.jobs)], HERE, log, on_line)
    if code != 0:
        why = '; '.join(problems[:3] + (['and %d more' % (len(problems) - 3)] if len(problems) > 3 else [])) or next((l for l in reversed(tail) if l.startswith(('shaders: ', 'textures: ', 'pipelines: '))),
                                          'exit code %d' % code)
        st.warn('Not everything could be prepared ahead (%s): the rest is done while the game runs, or by the background catch-up.' % why)


# Pictures and spine text for games Game Shelf already knows, by title id (<dir>/<TITLEID>/cover.*, shot.*, label.*, info.json)
# Compiling the game code is the one step of an add that really holds memory (a28, measured 2026-12-15 on Ocarina with a reading
# every 5 s of what the add's programs hold; s2r-builds/research/addmem): 15.4 GB with 12 compiles at once, 8.9 GB with 6, so
# about 1.1 GB for each compile on top of 2.5 GB for the recompiler itself. 12 at once is more than a 16 GB PC has. So the number
# at once also follows the memory that is free when the build starts, with BUILD_MB_SPARE left over. Writing the C code before it
# holds 5 to 7 GB for a minute whatever the number. The shader and texture steps hold 1 to 3 GB (the 20 GB they show is cached
# files): not capped. Cost: Ocarina's compile took 22 min with 6 at once, 15 min with 12.
BUILD_MB_PER_JOB, BUILD_MB_BASE, BUILD_MB_SPARE = 1100, 2500, 1500


def mem_available_mb():
    try:
        with open('/proc/meminfo') as f: return next(int(l.split()[1]) for l in f if l.startswith('MemAvailable:')) // 1024
    except (OSError, StopIteration, ValueError): return None


def build_jobs(jobs, available_mb=None):
    """how many compiles at once: jobs, or fewer when the free memory (available_mb, else this PC's now) does not hold them;
    never under 2, and jobs as it is when the memory can't be read"""
    mb = mem_available_mb() if available_mb is None else available_mb
    if mb is None: return jobs
    return max(1, min(jobs, max(2, (mb - BUILD_MB_BASE - BUILD_MB_SPARE) // BUILD_MB_PER_JOB)))


KNOWN_ART = ['/usr/share/gameshelf/known-art', os.path.join(HOME, 'Projects', 'gameshelf', 'known-art')]
if swrpaths.INSTALL: KNOWN_ART = KNOWN_ART[:1]   # a separate install takes nothing from a developer's checkout on the same PC
AUTO_ACCENT = '#5b6b8c'


def known_art(tid):
    """the known-art folders for this title id, in KNOWN_ART order"""
    return [os.path.join(root, tid) for root in KNOWN_ART if os.path.isdir(os.path.join(root, tid))]


def apply_known_art(entry, tid, gid, art, words):
    """fills what the person hasn't set (empty pictures, the automatic spine / colour / description) from known-art. info.json from
    the first folder that has one; each picture from the first folder that has it (d2 2026-12-11: the package ships no pictures,
    so a PC whose repository copy has them still gets them)"""
    dirs = known_art(tid)
    if not dirs: return False
    info = {}
    for d in dirs:
        try:
            with open(os.path.join(d, 'info.json'), encoding='utf-8') as f: info = json.load(f)
            break
        except (OSError, ValueError): continue
    auto = {'spineTop': '', 'spineTitle': words, 'accent': AUTO_ACCENT}
    for k, v in info.items():
        if k == 'title': continue   # the package's own name stays
        if k == 'description':
            if not entry.get(k) or entry[k].startswith('Added with Add Game'): entry[k] = v
        elif k in auto and entry.get(k, auto[k]) == auto[k]: entry[k] = v
    for kind, name in (('cover', 'cover'), ('screenshot', 'shot'), ('label', 'label')):
        if entry.get(kind): continue
        src = next((os.path.join(d, n) for d in dirs for n in sorted(os.listdir(d)) if os.path.splitext(n)[0] == name), None)
        if src:
            dst = '%s-%s%s' % (gid, name, os.path.splitext(src)[1].lower())
            shutil.copyfile(src, os.path.join(art, dst)); entry[kind] = swrpaths.ART + '/' + dst
    return True


def shelf(info, a, st, health):
    try:
        with open(SHELF, encoding='utf-8') as f: root = json.load(f)
    except FileNotFoundError:
        # the first game: no runGame / gpu here, so Game Shelf uses its defaults (the repository's tools/run-game). The old
        # <builds>/run-game is a wrapper only the first PC has: a new user's first game couldn't start (2026-12-02)
        root = {'games': []}
    except ValueError as e:
        raise Failed('Game Shelf\'s list %s is not valid JSON (%s): not changed' % (SHELF, e))
    if os.path.exists(SHELF):
        os.makedirs(swrpaths.BACKUPS, exist_ok=True); shutil.copyfile(SHELF, os.path.join(swrpaths.BACKUPS, 'games.json.bak'))
    os.makedirs(os.path.dirname(SHELF), exist_ok=True)
    art = os.path.join(os.path.dirname(SHELF), swrpaths.ART); os.makedirs(art, exist_ok=True)   # art/, or Covers/ in a one-folder install
    gid = info['exeName'].lower()
    if not isinstance(root.get('games'), list): root['games'] = []   # a list Game Shelf made before any game (its Options)
    old = next((g for g in root['games'] if g.get('titleId', '').upper() == info['titleId'] or g.get('id') == gid), None)
    entry = dict(old) if old else {'id': gid}
    entry.update({'titleId': info['titleId'], 'title': entry.get('title') or info['name'], 'exe': info['exe'].replace(HOME, '~', 1)})
    words = info['name'].upper()
    entry.setdefault('spineTop', ''); entry.setdefault('spineTitle', words)
    entry.setdefault('accent', AUTO_ACCENT)
    entry.setdefault('description', 'Added with Add Game on %s.' % datetime.date.today().strftime('%B %d, %Y').replace(' 0', ' '))
    if a.cover:
        ext = os.path.splitext(a.cover)[1].lower() or '.jpg'
        shutil.copyfile(a.cover, os.path.join(art, gid + '-cover' + ext)); entry['cover'] = '%s/%s-cover%s' % (swrpaths.ART, gid, ext)
    if apply_known_art(entry, info['titleId'], gid, art, words): say('  pictures from known-art')
    entry.setdefault('cover', ''); entry.setdefault('screenshot', '')
    if health: entry['health'] = health   # the test run's verdict (an add without one keeps the last)
    if old: root['games'][root['games'].index(old)] = entry
    else: root['games'].append(entry)
    tmp = SHELF + '.tmp'
    with open(tmp, 'w', encoding='utf-8') as f: json.dump(root, f, indent=2, ensure_ascii=False); f.write('\n')
    os.replace(tmp, SHELF)
    say('  on the shelf as "%s"' % entry['title'])


def main():
    ap = argparse.ArgumentParser(description='Recompile a Switch 2 game and put it on Game Shelf.')
    ap.add_argument('package', help='.nup / .nsp package, or a folder with exefs/ and romfs/')
    ap.add_argument('--identify', action='store_true', help='only print what the package is (JSON) and exit')
    ap.add_argument('--status', help='JSON status file, replaced after every change (Game Shelf reads it)')
    ap.add_argument('--jobs', type=int, default=min(os.cpu_count() or 4, 12))
    ap.add_argument('--cover', help='a cover picture for the shelf (jpg / png)')
    ap.add_argument('--rebuild', action='store_true', help='compile again over an existing build')
    ap.add_argument('--no-capture', action='store_true', help='skip the test run that finds code a game unpacks at run time')
    ap.add_argument('--no-shaders', action='store_true', help='skip the shader translation at build time')
    ap.add_argument('--no-textures', action='store_true', help='skip converting the textures ahead (tools/texprep)')
    ap.add_argument('--no-pipelines', action='store_true', help='skip building the graphics pipelines ahead (the runtime, NXRT_PIPELINES_ONLY)')
    ap.add_argument('--resume', action='store_true', help='skip the steps an earlier add of this game finished (addgame-progress.json)')
    a = ap.parse_args()
    if a.identify:
        try:
            info = identify(a.package)
            dirs = known_art(info['titleId'])   # its cover, for Game Shelf's list of game files (2026-12-02)
            cov = next((os.path.join(d, n) for d in dirs for n in ('cover.jpg', 'cover.png') if os.path.isfile(os.path.join(d, n))), '')
            if cov: info['cover'] = cov
            print(json.dumps(info))
        except Failed as e: print(json.dumps({'error': e.message, 'detail': e.detail})); return 1
        return 0
    st = Status(a.status); t0 = time.time(); info = {}; inhibit = None
    try:
        st.step('identify', 'Reading the package')
        info = identify(a.package)
        st.set(title=info['name'], titleId=info['titleId'], exe=info['exe'], buildDir=info['buildDir'])
        say('  %s (%s), modules %s, profile: %s' % (info['name'], info['titleId'], ' '.join(info['modules']), info['profile']))
        prog = Progress(info, fresh=not a.resume)
        st.set(done=list(prog.d['done']))
        if a.resume and prog.d['done']: say('  resuming: done before: %s' % ', '.join(prog.d['done']))
        preflight(info, a, st, prog)
        inhibit = inhibit_sleep(info)
        health = prog.d.get('health')
        st.step('profile', 'Finding what is known about %s' % info['name']); import_profile(info, st)
        if prog.has('build'): say('[3/%d] built already (resumed)' % len(STEPS))
        else:
            fresh = not os.path.isdir(os.path.join(info['buildDir'], info['exeName'] + '_build'))   # else objects are reused
            m = estimate_min('build', info, fresh)
            st.step('build', 'Recompiling %s (%s)' % (info['name'], 'about %d min, going by earlier adds' % m if m else 'this takes a while: 10 to 60 minutes'))
            t1 = time.time(); build(info, a, st); prog.mark('build'); remember('build', time.time() - t1, info, fresh)
        if not a.no_capture and not prog.has('capture'):
            st.step('capture', 'Starting %s once to see that it runs and find code it unpacks itself' % info['name'])
            health = capture(info, a, st)
            if health:
                prog.d['health'] = health; st.set(health=health)
                say('  health: %s%s' % (health['label'], ''.join('\n    - ' + n for n in health['notes'])))
                if health['verdict'] == 'nostart': st.warn('In its test run, %s did not start: %s' % (info['name'], '; '.join(health['notes'][:2])))
            prog.mark('capture')
        # on the shelf as soon as it runs (2026-12-03, a5: before, only after the shaders, so the 9 min of an Ocarina add's shader step
        # had no Play button); then everything that makes its first visits smooth, while it can already be played
        if not prog.has('shelf'):
            st.step('shelf', 'Putting it on the shelf'); shelf(info, a, st, health); prog.mark('shelf')
        if not prog.has('prepare'):
            st.step('prepare', 'Playable now. Getting %s ready so new places load without waits: best to wait until this is done' % info['name'])
            prepare(info, a, st); prog.mark('prepare')
    except Failed as e:
        st.set(state='failed', message=e.message, detail=e.detail, failedStep=st.s.get('stepName', ''))
        notify('%s was not added' % info.get('name', 'The game'), e.message, urgent=True)
        say('FAILED: ' + e.message + ('\n' + e.detail if e.detail else '')); return 1
    except Exception as e:   # a bug here: still said in words, with the trace in the status
        import traceback
        st.set(state='failed', message='Add Game stopped on an internal error: %s' % e, detail=traceback.format_exc()[-1500:],
               failedStep=st.s.get('stepName', ''))
        notify('%s was not added' % info.get('name', 'The game'), 'Add Game stopped on an internal error: %s' % e, urgent=True); raise
    finally:
        if inhibit:
            try: inhibit.stdin.close(); inhibit.wait(5)
            except (OSError, subprocess.TimeoutExpired): pass
    mins = (time.time() - t0) / 60
    st.set(state='done', step=len(STEPS), percent=100, message='Ready to play. Added in %.0f min, with everything prepared.' % mins, detail='')
    h = st.s.get('health') or {}
    notify('%s is on the shelf' % info['name'], 'Added in %.0f min.%s' % (mins, ' Test run: %s%s' % (h['label'], (' (' + h['notes'][0] + ')') if h.get('notes') else '')
           if h.get('label') else ''), urgent=h.get('verdict') == 'nostart')
    say('DONE: %s in %.0f min -> %s' % (info['name'], mins, info['exe']))
    return 0


if __name__ == '__main__':
    sys.exit(main())
