#!/usr/bin/env python3
"""runtime_check: run every shelf game hands-free on a runtime build before it goes into the games, and compare with the last good one.

    runtime_check.py                       check bin/runtime_linux_x11 against the baselines
    runtime_check.py --baseline [--runtime FILE]   run the runtime the games have now (or FILE) and keep its numbers as the baselines
    runtime_check.py --games DKB,Splatoon --gpu amd

Each game runs from a check folder of its own (s2r-builds/checks/run/<Name>/): the runtime under test as <Name>, links to the
game's code, data and caches, a COPY of its saves (the real ones are never touched) and of its ini. run-game starts it (memory
watchdog, timeout) with the recipe's length and input (RECIPES: Ocarina's own hands-free script; others run on their own, or replay
a recording given with "replay", from s2r-builds/checks/recipes/<Name>/, optionally from the save it was recorded on: "save"). No system setting is changed and no password is asked.

From each game's log and two screenshots: crash / svcBreak / device lost / memory watchdog, frames reached, frame rate and p99
present interval, GPU time (these three: the median over a window that ends before the screenshots and the report, which cost GPU
time themselves; from 40% of the run or the recipe's "measure_from" s), whether the log has the recipe's "expect" lines, [RED] kinds, audio silences (SWR_AUDIO_ZERO_LOG), memory (peak, and the median of the 2 s samples from where measuring starts: c4), and whether
the picture is black.
Against the baseline (s2r-builds/checks/baseline/<Name>.json):
  fail  a hard problem, a black picture, fewer than 70% of the baseline's frames, a standstill (the longest time between two shown
        frames 15 s over the baseline's; 25 s where no figure of the baseline's is known), or recorded input that ended 25% later
        than the baseline's (it was held up: the run did not play what it is there to test)
  warn  a shorter standstill (3 s over the baseline's and twice as long; 10 s without a figure), recorded input that ended 5% off
        the baseline's or never ended, 10% fewer FPS, 15% more GPU time, an "expect" line missing (the run did not reach what it is there to test), new [RED] kinds, 3 more silences, 20% more memory (late-run
        median against the baseline's median; a baseline recorded before 2026-12-09 has none: peak against peak)
  pass  none of these
The standstill and replay figures (2026-12-30, after a 67 s freeze that only one game's frame count gave away): the baseline's own;
for a baseline recorded before, read from the log of the run that made it; where that log is gone, from checks/stall-ref.json, written
by --stall-ref from the folders of a check that passed.
Results: s2r-builds/checks/runtime-<md5>-<time>/summary.md (+ each game's log and screenshots), and the verdict in
bin/runtime-checks.json, which tools/prelaunch.py reads: a runtime goes into the games only once it passed or warned.
The shader translator is checked WITH the runtime (2026-12-01): the repository's tools/nxshader is installed sealed as
$SWR_GAMES/translators/<hash>/, every game in the check runs it (SWR_NXSHADER), and its hash is recorded with the verdict;
games then run the translator their runtime passed with (tools/translator.py). A translator-only change needs a check too.
Replays and the games' own randomness make runs differ a little: the thresholds leave room for that; a warn is worth a look.

Scoped checks (2026-12-04): --proof FILE [--full A,B]. The proof (JSON) is written by an offline test of the change and names the
runtime it was made for ("runtime": its md5) and, per game, whether the change reaches it ("games": {Name: {"reached": false,
"evidence": "..."}}). A game the proof shows unreached gets a smoke run (SMOKE_S seconds: it starts, draws, does not crash, no new
[RED] kinds, frames at least half the baseline's rate); every other game, and every game in --full, the full run. A proof made for
another runtime is refused. Use it only for a change an offline test can bound (a shader-module rewrite run over every game's cache);
general runtime code, translator changes, baselines and releases keep the full check of every game. The verdict records which games
were smoke-run and the proof (runtime-checks.json "scope"), and the summary marks them.

Hidden by default (2026-12-01; --visible = the old way): on Hyprland the games run on a headless output made like a
laptop panel (DISPLAY_MODE, scale 2, 120 Hz, so FIFO presents pace as on a real screen), in a floating window the size of
that screen (fullscreen would need the focus, and the checks must not take it from the desktop), and play into a null sink (real audio
timing, nothing heard). Every run then has the same window whatever is on the desktop; before, the window size was whatever the
tiling gave (1422x1712 next to a terminal). Baselines record the display they ran on; a check on another display warns.
"""
import argparse, datetime, hashlib, json, os, re, shutil, socket, statistics, subprocess, sys, threading, time

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(HERE, 'tools'))
import swrpaths   # ~/.config/switchrecomp/paths.env; missing keys = the paths used before
import gamepaths    # b45: a game's files in either folder layout
import pc_state     # the graphics chip's clock and power and the kernel's memory stalls beside each run (2026-12-30)
import translator   # the checked pair: the repository's translator, installed sealed by hash (tools/translator.py)
BUILDS = swrpaths.GAMES
RUN_GAME = os.path.join(BUILDS, 'run-game')
SHELF = swrpaths.SHELF
RUNTIME = os.path.join(HERE, 'bin', 'runtime_linux_x11')
CHECKS = os.path.join(HERE, 'bin', 'runtime-checks.json')
CODE_CHECKS = os.path.join(HERE, 'bin', 'code-checks.json')   # --code runs (test game-code libraries)
BASE = os.path.join(BUILDS, 'checks', 'baseline')
RUNS = os.path.join(BUILDS, 'checks', 'run')
# per game: seconds, extra environment, an input recording to replay and the save to start from (in RECIPE_DIR/<Name>/), where the
# measuring starts, log lines the run must reach; others: DEFAULT_S, no input
RECIPE_DIR = os.path.join(BUILDS, 'checks', 'recipes')
RECIPES = {# a fixed save (of 2026-12-08, recipes/Ocarina/save): with the live one, OCARINA_AUTO's A presses reached a heavier scene
           # once play went on (12-09: Kokiri Forest outdoors, GPU 2x the baseline's indoor scene = a false WARN)
           'Ocarina': {'seconds': 200, 'env': {'OCARINA_AUTO': '1'}, 'save': 'save'},
           # the 2026-12-08 walk into the first cave from its own save (c13): the walk ends ~38 s (guest frame 2092), then DK stands by the
           # metal plate with the destructible terrain in view (the passthrough geometry shader's draws; black on AMD before c13). Unattended it
           # stayed on the title screen and never drew the terrain
           'DKB': {'seconds': 120, 'replay': 'replay-cave.txt', 'save': 'save', 'measure_from': 50},
           'MKW': {'seconds': 180, 'replay': 'replay-race.txt', 'save': 'save', 'measure_from': 100},   # c4 2026-12-09: A through the menus into a race,
           # then the kart idles on Mario Bros. Circuit's start line (recipes/MKW/README.txt); the attract demo it ran before varied every time
           'Splatoon': {'seconds': 180}, 'MarioTennisFever': {'seconds': 120},
           # 2026-12-11: a play on the AMD 890M from a first launch (empty save, as the game's) to the sport select screen
           # (recipes/NintendoSwitchSportsResort/README.txt): the menu load where the AMD memory watchdog stopped runtimes before 59368a27
           'NintendoSwitchSportsResort': {'seconds': 150, 'replay': 'replay-menu.txt', 'save': 'save', 'measure_from': 95},
           # the 2026-12-01 play test from its own save, its idle on the level select cut (replay-flight.txt, 2026-12-08): level select
           # (~17 s; docked the game runs DLSS there, FSR 2 here), Corneria's intro cutscene (~84-124 s), then flight.
           # Runs replay alike to ~190 s, then can differ: a death and its black SAVING screen came at 190.6, 201.4, 204.6 and 209.6 s in 4
           # of 6 runs on 12-08 (one caught by the 195 s screenshot), so the run ends at 200 s (2026-12-08): screenshots at 160 and 180 s,
           # the report at 170 s, measured 140-158 s, all in flight before the earliest death. Unattended it stays on the title. Handheld (c8)
           # the game picks Performance mode NORMAL and a 1600x900 DLSS network and uses no DLSS at all: there the run must show that network
           'StarFox': {'seconds': 200, 'replay': 'replay-flight.txt', 'save': 'save', 'measure_from': 140, 'expect': ['DLSS: FSR 2 stands in'],
                       'expect_handheld': ['DLSS network resized to 1600x900']}}
DEFAULT_S = 120
SMOKE_S = 60   # a scoped check's short run (--proof): long enough for every game here to start and draw (DKB ~3,500 frames by then)
LINKED_DIRS = ('astc_cache', 'shader_cache')


DISPLAY_MODE = '2880x1800@120'   # the headless output: the laptop panel's size and refresh; scale 2 below


def hypr(*args):
    r = subprocess.run(['hyprctl', *args], capture_output=True, text=True, timeout=15)
    if r.returncode != 0 or r.stdout.strip().startswith(('error', 'Error')): raise RuntimeError('hyprctl %s: %s' % (' '.join(args), (r.stdout + r.stderr).strip()[:200]))
    return r.stdout


class Hidden:
    """games on a headless output nobody looks at + a null audio sink; .env for run_game, .display for the results. close() undoes it"""
    OUT, RULE, SINK = 'SWRCHECK', 'swrcheck_rule', 'swrcheck_sink'

    def __init__(self):
        self.env, self.display, self.made, self.sink_mod = {}, 'visible', False, None
        self.home, self.guard_stop, self.guard_thread, self.bounced = None, threading.Event(), None, 0
        if not os.environ.get('HYPRLAND_INSTANCE_SIGNATURE') or not shutil.which('hyprctl'):
            say('not on Hyprland: the games run in a window on the desktop (--visible)'); return
        try:
            mons = json.loads(hypr('monitors', '-j'))
            back = next((m['name'] for m in mons if m.get('focused')), None)
            real = [m for m in mons if m['name'] != self.OUT]
            if not any(m['name'] == self.OUT for m in mons): hypr('output', 'create', 'headless', self.OUT)
            self.made = True
            hypr('eval', 'hl.monitor({ output = "%s", mode = "%s", position = "60000x0", scale = 2 })' % (self.OUT, DISPLAY_MODE))
            time.sleep(0.5)
            # a new output makes Hyprland lay "auto" monitors out again: the laptop panel went to 61440x0, right beside the hidden
            # screen, so the cursor could slide onto it. The real monitors are put back where they were
            now = {m['name']: m for m in json.loads(hypr('monitors', '-j'))}
            for m in real:
                n = now.get(m['name'])
                if n and (n['x'], n['y']) != (m['x'], m['y']):
                    hypr('eval', 'hl.monitor({ output = "%s", mode = "%dx%d@%.3f", position = "%dx%d", scale = %g, transform = %d })'
                         % (m['name'], m['width'], m['height'], m['refreshRate'], m['x'], m['y'], m['scale'], m.get('transform', 0)))
            time.sleep(0.3)
            mons = json.loads(hypr('monitors', '-j'))
            m = next(m for m in mons if m['name'] == self.OUT)
            if back: hypr('eval', 'hl.dispatch(hl.dsp.focus({ monitor = "%s" }))' % back)   # a new output takes the focus
            self.home = back
            ws = m['activeWorkspace']['id']
            hypr('eval', '%s = hl.window_rule({ name = "swrcheck", match = { class = "^SwitchRecomp$" }, workspace = "%d silent", float = true, size = "1440 900", move = "0 0", no_initial_focus = true, focus_on_activate = false, no_focus = true })' % (self.RULE, ws))
            self.guard_thread = threading.Thread(target=self._guard, daemon=True); self.guard_thread.start()
            self.display = 'hidden %dx%d@%d scale %g full-size window' % (m['width'], m['height'], round(m['refreshRate']), m['scale'])
        except (RuntimeError, OSError, ValueError, StopIteration, KeyError, subprocess.TimeoutExpired) as e:
            say('could not set up the hidden screen (%s): the games run on the desktop' % e); self.close(); self.display = 'visible'; return
        try:
            r = subprocess.run(['pactl', 'load-module', 'module-null-sink', 'sink_name=' + self.SINK, 'sink_properties=device.description=Runtime-check'],
                               capture_output=True, text=True, timeout=15)
            if r.returncode == 0:
                self.sink_mod = r.stdout.strip(); self.env = {'PULSE_SINK': self.SINK, 'PIPEWIRE_NODE': self.SINK}
            else: say('no null sink (%s): the games are heard' % r.stderr.strip()[:120])
        except (OSError, subprocess.TimeoutExpired): say('no pactl: the games are heard')
        say('hidden: %s, sound %s' % (self.display, 'into a null sink' if self.sink_mod else 'to the speakers'))

    # 2026-12-14: a check took the keyboard and mouse for its whole 40 minutes. The pointer had ended up on the hidden screen
    # (a new output takes the focus and the pointer; the one focus-back above can lose that race while the mouse is moving), the next
    # click landed in the game's window, the game captured the mouse (XGrabPointer + a warp to its centre) and every later game opened
    # focused there. Now the game's window can never have the focus or a click (the rule's no_focus), and this guard gives the desktop
    # back whenever the hidden screen is the focused one: at once on Hyprland's event, and by a look every 2 s if the event socket fails
    def _guard(self):
        import socket as so
        d = '%s/hypr/%s/' % (os.environ.get('XDG_RUNTIME_DIR', ''), os.environ.get('HYPRLAND_INSTANCE_SIGNATURE', ''))
        def ask(cmd):
            c = so.socket(so.AF_UNIX); c.settimeout(2)
            try:
                c.connect(d + '.socket.sock'); c.sendall(cmd.encode()); out = b''
                while True:
                    b = c.recv(65536)
                    if not b: break
                    out += b
                return out.decode('utf-8', 'replace')
            finally: c.close()
        def back(why):
            if not self.home or self.guard_stop.is_set(): return
            try:
                ask('/eval hl.dispatch(hl.dsp.focus({ monitor = "%s" }))' % self.home); self.bounced += 1
                if self.bounced <= 5: say('hidden screen: it had the focus (%s), the desktop has it back' % why)
            except OSError: pass
        def focused():
            try: return next((m['name'] for m in json.loads(ask('j/monitors')) if m.get('focused')), None)
            except (OSError, ValueError): return None
        ev = None; buf = b''; last = 0.0
        while not self.guard_stop.is_set():
            if ev is None:
                try: ev = so.socket(so.AF_UNIX); ev.settimeout(0.5); ev.connect(d + '.socket2.sock'); buf = b''
                except OSError: ev = None
            if ev is not None:
                try:
                    b = ev.recv(4096)
                    if not b: ev.close(); ev = None
                    else:
                        buf += b; lines = buf.split(b'\n'); buf = lines.pop()
                        if any(l.startswith((b'focusedmon>>' + self.OUT.encode() + b',', b'focusedmonv2>>' + self.OUT.encode() + b',')) for l in lines): back('event')
                except so.timeout: pass
                except OSError: ev.close(); ev = None
            else: self.guard_stop.wait(0.5)
            if time.time() - last >= 2:
                last = time.time()
                if focused() == self.OUT: back('look')
        if ev is not None: ev.close()

    def close(self):
        self.guard_stop.set()
        if self.guard_thread: self.guard_thread.join(timeout=5); self.guard_thread = None
        if self.made:
            for a in (('eval', 'if %s then %s:set_enabled(false) end' % (self.RULE, self.RULE)), ('output', 'remove', self.OUT)):
                try: hypr(*a)
                except (RuntimeError, OSError, subprocess.TimeoutExpired) as e: say('cleanup: %s' % e)
            self.made = False
        if self.sink_mod:
            subprocess.run(['pactl', 'unload-module', self.sink_mod], capture_output=True, timeout=15); self.sink_mod = None


def md5(path):
    h = hashlib.md5()
    with open(path, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''): h.update(b)
    return h.hexdigest()


def say(s): print(s, flush=True)


def shelf_games():
    with open(SHELF, encoding='utf-8') as f: games = json.load(f)['games']
    out = []
    for g in games:
        exe = os.path.expanduser(g['exe'])
        try:
            with open(gamepaths.of(exe).ini, encoding='utf-8', errors='replace') as f: vk = bool(re.search(r'^renderer=vulkan\s*$', f.read(), re.M))
        except OSError: vk = False
        if os.path.isfile(exe) and vk: out.append(exe)
    return out


def check_folder(exe, runtime, save=None, code=None):
    """checks/run/<Name>/: the runtime under test as <Name>, the rest linked, saves (or the given save folder) and ini copied;
    code: a folder with <Name>/<Name>_code.so to run instead of the game's own (--code)"""
    name = os.path.basename(exe); src = os.path.dirname(exe); dst = os.path.join(RUNS, name)
    if os.path.isdir(dst) and os.path.dirname(os.path.abspath(dst)) == os.path.abspath(RUNS) and not os.path.islink(dst):
        shutil.rmtree(dst)   # links are removed, never followed
    os.makedirs(dst)
    gp = gamepaths.of(exe)
    if gp.layout == 2:
        # a one-folder game (b45) is checked in a one-folder check folder, so the runtime takes the same paths as in play:
        # Game/ (the marker, the runtime under test, the code and each data entry linked), Settings/ (the ini copied, the rest
        # linked), Saves/Current (a copy), Prepared graphics (the game's own, linked as <Name>_nvn is in the old layout), Logs/
        new = gamepaths.of(os.path.join(dst, gamepaths.GAME_DIR, name), layout=2)
        for d in (new.exe_dir, new.data, new.settings, new.saves, new.screenshots, new.logs): os.makedirs(d)
        with open(os.path.join(new.exe_dir, gamepaths.MARKER), 'w', encoding='ascii') as f: f.write('2\n')
        shutil.copy2(runtime, new.exe); os.chmod(new.exe, 0o755)
        os.symlink(os.path.join(code, name, name + '_code.so') if code else gp.code, new.code)
        for entry in os.listdir(gp.data): os.symlink(os.path.join(gp.data, entry), os.path.join(new.data, entry))
        for entry in os.listdir(gp.settings):
            if entry == name + '.ini': shutil.copy2(gp.ini, new.ini)
            else: os.symlink(os.path.join(gp.settings, entry), os.path.join(new.settings, entry))
        if save or os.path.isdir(gp.save): subprocess.run(['cp', '-a', '--reflink=auto', save or gp.save, new.save], check=True)
        else: os.makedirs(new.save)
        os.symlink(gp.prepared, new.prepared)
        return new.exe
    shutil.copy2(runtime, os.path.join(dst, name)); os.chmod(os.path.join(dst, name), 0o755)
    for entry in os.listdir(src):
        p = os.path.join(src, entry)
        if entry in (name + '_code.so', name + '_nvn', name + '.hints', name + '.hints.for', name + '.env') or entry in LINKED_DIRS:
            if code and entry == name + '_code.so': p = os.path.join(code, name, entry)
            os.symlink(p, os.path.join(dst, entry))
    shutil.copy2(exe + '.ini', os.path.join(dst, name + '.ini'))
    data = os.path.join(dst, name + '_data'); os.makedirs(data)
    for entry in os.listdir(exe + '_data'):
        p = os.path.join(exe + '_data', entry)
        if entry == 'save': subprocess.run(['cp', '-a', '--reflink=auto', save or p, os.path.join(data, 'save')], check=True)
        elif entry != 'save-snapshots': os.symlink(p, os.path.join(data, entry))
    return os.path.join(dst, name)


def ctl(name, cmd):
    pid = subprocess.run(['pgrep', '-x', name[:15]], capture_output=True, text=True).stdout.split()
    if not pid: return None
    try:
        s = socket.socket(socket.AF_UNIX); s.settimeout(5)
        s.connect('%s/swr_ctl_%s' % (os.environ.get('XDG_RUNTIME_DIR') or '/tmp', pid[0])); s.sendall((cmd + '\n').encode())
        out = b''
        while (b := s.recv(65536)): out += b
        return out.decode(errors='replace')
    except OSError: return None


def picture(path):
    """(mean brightness 0-255, a small fingerprint) of a screenshot; None if it is not there"""
    try:
        from PIL import Image
        im = Image.open(path).convert('L').resize((32, 18))
        px = list(im.get_flattened_data() if hasattr(im, 'get_flattened_data') else im.getdata())
        return sum(px) / len(px), px
    except Exception: return None


def run_game(exe, recipe, outdir, gpu, extra_env=None):
    name = os.path.basename(exe); secs = recipe.get('seconds', DEFAULT_S)
    env = dict(os.environ, SWR_PRELAUNCH='0', SWR_AUDIO_ZERO_LOG='1', SWR_NO_DIALOGS='1', SWR_FIRST_PLAY_NOTE='0', SWR_TEXT_PROMPT='0', SWR_REPORT_CMD='true', SWR_INPUT_RECORD='', SWR_GAME=name)
    env.update(extra_env or {}); env.update(recipe.get('env', {}))
    if recipe.get('replay'): env['SWR_INPUT_REPLAY'] = os.path.join(RECIPE_DIR, name, recipe['replay'])
    out = open(os.path.join(outdir, name + '.out'), 'w')
    t0 = time.time()
    state = pc_state.Sampler('nvidia' if gpu in ('nvidia', 'docked') else 'amd', os.path.join(outdir, name + '.pcstate.tsv')).__enter__()   # clocks, power, memory stalls
    try: return _run_game(exe, recipe, outdir, gpu, env, name, secs, out, t0)
    finally: state.__exit__()


def _run_game(exe, recipe, outdir, gpu, env, name, secs, out, t0):
    p = subprocess.Popen([RUN_GAME, exe, gpu, str(secs)], stdout=out, stderr=subprocess.STDOUT, env=env, cwd=gamepaths.of(exe).run_dir)
    shots = {secs - 40: os.path.join(outdir, name + '-1.png'), secs - 20: os.path.join(outdir, name + '-2.png'), secs - 30: 'report'}
    while p.poll() is None:
        time.sleep(1); t = time.time() - t0
        for at in list(shots):
            if t >= at:
                what = shots.pop(at)
                ctl(name, 'report runtime check' if what == 'report' else 'shot ' + what)   # the report: F12's path, tested in every game
        if t > secs + 120:
            say('  %s did not stop on its own: stopping it' % name); p.terminate(); p.wait(30)
    out.close()
    log = gamepaths.of(exe).log
    if os.path.isfile(log): shutil.copyfile(log, os.path.join(outdir, name + '.log'))
    return p.returncode, time.time() - t0


def mem_samples(path):
    """[(seconds since the first sample, PSS MB)] from run-game's memory log ("<HH:MM:SS> <PSS> MB pss | ...", one line every 2 s)"""
    out, first, prev = [], None, None
    try:
        with open(path, encoding='utf-8', errors='replace') as f:
            for l in f:
                x = re.match(r'(\d\d):(\d\d):(\d\d) (\d+) MB pss', l)
                if not x: continue
                t = int(x.group(1)) * 3600 + int(x.group(2)) * 60 + int(x.group(3))
                if prev is not None and t < prev: t += 86400 * (1 + (prev - t) // 86400)   # past midnight
                prev = t
                if first is None: first = t
                out.append((t - first, int(x.group(4))))
    except OSError: pass
    return out


def mem_median(samples, start_s):
    """c4 (2026-12-09): the game's memory as the median late in the run (from start_s), not the peak one moment can set;
    a run too short for the window: its last 10 samples"""
    late = [v for t, v in samples if t >= start_s]
    if not late: late = [v for t, v in samples[-10:]]
    return int(statistics.median(late)) if late else None


STALL_FAIL_MS, STALL_WARN_MS = 15000, 3000               # the longest frame over the baseline's: fails / warns (a warn also needs twice as long)
STALL_FAIL_ALONE_MS, STALL_WARN_ALONE_MS = 25000, 10000   # with no figure to compare with (Sports Resort's menu load alone is 8 s)
STALL_REF = os.path.join(BUILDS, 'checks', 'stall-ref.json')


def stall_numbers(lines):
    """(the longest time between two shown frames in ms, the guest frame the replayed input ended at) from a game's log; None where
    the log does not say"""
    longest, last_pace, last_ts, gaps, end = None, None, None, [], None
    for l in lines:
        ts = re.match(r'\[\s*([\d.]+)\]', l)
        if ts: last_ts = float(ts.group(1))
        x = re.search(r'frame pacing up to frame \d+:.*? max ([\d.]+) ms', l)
        if x:
            longest = max(longest or 0, float(x.group(1)))
            if ts and last_pace is not None: gaps.append(last_ts - last_pace)
            if ts: last_pace = last_ts
            continue
        x = re.search(r'input: replay finished at guest frame (\d+)', l)
        if x: end = int(x.group(1))
    # a standstill still on when the run ended: no pacing line tells it, the time since the last one does
    if gaps and last_ts is not None:
        tail = (last_ts - last_pace) - 2 * statistics.median(gaps)
        if tail > 0: longest = max(longest or 0, tail * 1000)
    return (round(longest) if longest is not None else None), end


def base_stall(b, name, gpu):
    """the baseline with its standstill and replay figures: its own, else from the log of the run that made it, else from STALL_REF"""
    if not b or 'longest_frame_ms' in b: return b
    lf = end = None
    try:
        with open(os.path.join(BUILDS, 'checks', 'runtime-%s-%s' % (str(b.get('runtime'))[:8], b.get('date')), name + '.log'), encoding='utf-8', errors='replace') as f:
            lf, end = stall_numbers(f.read().splitlines())
    except OSError: pass
    if lf is None:
        try:
            with open(STALL_REF, encoding='utf-8') as f: r = json.load(f).get('amd' if gpu in ('amd', 'handheld') else 'nvidia', {}).get(name, {})
            lf, end = r.get('longest_frame_ms'), r.get('replay_end')
        except (OSError, ValueError): pass
    return dict(b, longest_frame_ms=lf, replay_end=end)


def stall_reasons(m, b, replay=True):
    """-> (fail, warn): the picture stood still, or (replay) the recorded input came late"""
    fail, warn, b = [], [], b or {}
    lf, bl = m.get('longest_frame_ms'), b.get('longest_frame_ms')
    if lf is not None and bl is not None:
        if lf > bl + STALL_FAIL_MS: fail.append('the picture stood still for %.1f s (the baseline\'s longest: %.1f s)' % (lf / 1000, bl / 1000))
        elif lf > bl + STALL_WARN_MS and lf > 2 * bl: warn.append('the picture stood still for %.1f s (the baseline\'s longest: %.1f s)' % (lf / 1000, bl / 1000))
    elif lf is not None:
        if lf > STALL_FAIL_ALONE_MS: fail.append('the picture stood still for %.1f s' % (lf / 1000))
        elif lf > STALL_WARN_ALONE_MS: warn.append('the picture stood still for %.1f s (no figure of the baseline\'s to compare with)' % (lf / 1000))
    end, be = m.get('replay_end'), b.get('replay_end')
    if replay and m.get('replay') and be:
        if end is None: warn.append('the recorded input never came to its end (the baseline\'s ended at game frame %d)' % be)
        elif end > 1.25 * be: fail.append('the recorded input ended at game frame %d, the baseline\'s at %d: it was held up, the run did not play what it is there to test' % (end, be))
        elif abs(end - be) > 0.05 * be: warn.append('the recorded input ended at game frame %d, the baseline\'s at %d' % (end, be))
    return fail, warn


def stall_ref(folders):
    """--stall-ref: the figures of finished check folders (a check that passed) into STALL_REF, by chip and game"""
    try:
        with open(STALL_REF, encoding='utf-8') as f: ref = json.load(f)
    except (OSError, ValueError): ref = {}
    for d in folders:
        for log in sorted(os.listdir(d)):
            if not log.endswith('.log'): continue
            with open(os.path.join(d, log), encoding='utf-8', errors='replace') as f: lines = f.read().splitlines()
            chip = next(('nvidia' if 'device: NVIDIA' in l else 'amd' for l in lines[:400] if '[vk] device: ' in l), None)
            lf, end = stall_numbers(lines)
            if not chip or lf is None: say('%s: no chip or no frames in the log, left out' % os.path.join(d, log)); continue
            ref.setdefault(chip, {})[log[:-4]] = {'longest_frame_ms': lf, 'replay_end': end, 'from': os.path.basename(os.path.normpath(d))}
            say('%s %s: longest frame %.1f s, replay ended at %s' % (chip, log[:-4], lf / 1000, end))
    with open(STALL_REF + '.tmp', 'w', encoding='utf-8') as f: json.dump(ref, f, indent=1, sort_keys=True)
    os.replace(STALL_REF + '.tmp', STALL_REF)


PREWARM_SLOW_MS = 20   # a pipeline out of a working driver cache takes about 0.02 to 1 ms, one compiled anew tens


def prewarm_ms(lines):
    """ms of creation per pipeline made ahead at the start; None when the log has no such line or made only a few"""
    for l in lines:
        x = re.search(r'pipeline prewarm done: (\d+) of \d+ listed made ahead \(([\d.]+) s of creation', l)
        if x and int(x.group(1)) >= 200: return round(1000 * float(x.group(2)) / int(x.group(1)), 2)
    return None


def clock_note(m, b):
    """why a GPU time may differ: the chip's clock in this run and in the baseline's (baselines from before 2026-12-30 have none)"""
    a, c = m.get('pc', {}), b.get('pc', {})
    if not a.get('gpu_mhz'): return ''
    return ' (chip: %s%s)' % (pc_state.words(a), '; baseline: %s' % pc_state.words(c) if c.get('gpu_mhz') else '')


def metrics(outdir, name, rc, secs_ran, exe, recipe=None):
    recipe = recipe or {}; secs = recipe.get('seconds', DEFAULT_S)
    win = (recipe.get('measure_from', 0.4 * secs), secs - 42)   # ends before the first screenshot (secs - 40)
    m = {'rc': rc, 'ran_s': round(secs_ran), 'hard': [], 'red': {}}
    try:
        with open(os.path.join(outdir, name + '.log'), encoding='utf-8', errors='replace') as f: lines = f.read().splitlines()
    except OSError: lines = []; m['hard'].append('no log')
    fps, p99, gpu, frames, zero = [], [], [], 0, 0   # [(log time, value)]
    # the console mode the game ran in, from its log (run-game: handheld on the integrated chip unless SWR_DOCKED says otherwise)
    handheld = any('docked=0 for this run' in l for l in lines[:50])
    expect = {e: False for e in recipe.get('expect_handheld' if handheld and 'expect_handheld' in recipe else 'expect', [])}
    for l in lines:
        ts = re.match(r'\[\s*([\d.]+)\]', l); ts = float(ts.group(1)) if ts else None
        for e in expect:
            if e in l: expect[e] = True
        x = re.search(r'frame pacing up to frame (\d+): ([\d.]+) presents/s; present interval p50 [\d.]+ / p95 [\d.]+ / p99 ([\d.]+)', l)
        if x: frames = max(frames, int(x.group(1))); fps.append((ts, float(x.group(2)))); p99.append((ts, float(x.group(3)))); continue
        x = re.search(r'GPU time up to frame \d+: ([\d.]+) ms', l)
        if x: gpu.append((ts, float(x.group(1)))); continue
        x = re.search(r'gpu: frames=(\d+)', l)
        if x: frames = max(frames, int(x.group(1))); continue
        if 'audio: zero run' in l: zero += 1
        if 'FATAL:' in l: m['hard'].append(l.split('FATAL:', 1)[1].strip()[:160])
        elif 'called svcBreak' in l: m['hard'].append('svcBreak')
        elif 'device lost' in l and 'stopped responding' in l: m['hard'].append('GPU device lost')
        if '[RED]' in l:
            k = re.sub(r'[0-9a-fx]{4,}|\d+(\.\d+)?', 'N', l.split('[RED]', 1)[1]).strip()[:100]
            m['red'][k] = m['red'].get(k, 0) + 1
    try:
        with open(os.path.join(outdir, name + '.out'), encoding='utf-8', errors='replace') as f: o = f.read()
        if 'stopped by the memory watchdog' in o: m['hard'].append('stopped by the memory watchdog')
        x = re.search(r'peak PSS: \S+ (\d+) MB', o)
        if x: m['pss_mb'] = int(x.group(1))
        x = re.search(r'memory: (\S+)\s*$', o, re.M)   # the 2 s samples: kept beside the log, and their late-run median
        if x and os.path.isfile(x.group(1)):
            shutil.copyfile(x.group(1), os.path.join(outdir, name + '.mem.txt'))
            med_mem = mem_median(mem_samples(x.group(1)), win[0])
            if med_mem: m['pss_med_mb'] = med_mem
    except OSError: pass
    if rc not in (0, 124, 130, 143): m['hard'].append('exit code %s' % rc)
    def med(v, n):   # the median in the window; a run that ended before it: its last n samples
        w = [x for t, x in v if t is not None and win[0] <= t <= win[1]]
        return statistics.median(w) if w else statistics.median([x for t, x in v[-n:]]) if v else None
    state = pc_state.summary(os.path.join(outdir, name + '.pcstate.tsv'), *win)
    if state: m['pc'] = state
    warm = prewarm_ms(lines)
    if warm: m['prewarm_ms_each'] = warm
    m['longest_frame_ms'], m['replay_end'] = stall_numbers(lines); m['replay'] = bool(recipe.get('replay'))
    m.update(frames=frames, fps=med(fps, 6), p99_ms=med(p99, 6), gpu_ms=med(gpu, 4), zero_runs=zero, missing=[e for e, ok in expect.items() if not ok])
    rdir = gamepaths.of(exe).reports
    reports = [d for d in (os.listdir(rdir) if os.path.isdir(rdir) else [])]
    m['report'] = bool(reports) and all(os.path.isfile(os.path.join(rdir, d, f)) for d in reports for f in ('report.txt', 'audio.wav', 'screen.png', 'threads.txt'))   # the runtime's half (report.py is off in checks)
    if reports: m['report_dir'] = os.path.join(rdir, sorted(reports)[-1])
    pics = [picture(os.path.join(outdir, name + '-%d.png' % i)) for i in (1, 2)]
    m['brightness'] = round(pics[1][0], 1) if pics[1] else None
    m['moving'] = bool(pics[0] and pics[1] and sum(abs(a - b) for a, b in zip(pics[0][1], pics[1][1])) / len(pics[0][1]) > 1.0)
    return m


def smoke_recipe(recipe):
    """the recipe cut to SMOKE_S: same input and save, no measuring window or expected lines (those need the whole run)"""
    return dict({k: v for k, v in recipe.items() if k not in ('measure_from', 'expect', 'expect_handheld')}, seconds=SMOKE_S, smoke=True)


def compare_smoke(m, b):
    """-> (verdict, reasons) for a smoke run: hard problems, black picture, frames, new [RED] kinds; no FPS / GPU / memory / audio
    comparison (the start dominates 60 s)"""
    fail, warn = list(m['hard']), []
    if m['brightness'] is not None and m['brightness'] < 6: fail.append('the picture is black (brightness %.1f)' % m['brightness'])
    if m['brightness'] is None: warn.append('no screenshot')
    sf, sw = stall_reasons(m, b, replay=False); fail += sf; warn += sw
    if not b: return ('fail' if fail else 'pass'), fail + warn + ['no baseline to compare with']
    b_secs = b.get('ran_s') or DEFAULT_S
    floor = int(0.5 * b.get('frames', 0) * SMOKE_S / max(b_secs, 1))
    if m['frames'] < floor: fail.append('%d frames in the smoke run, at least %d expected (half the baseline\'s rate)' % (m['frames'], floor))
    new = sorted(set(m['red']) - set(b.get('red', {})))
    if new: warn.append('new [RED] kinds: ' + ' | '.join(new[:4]))
    return ('fail' if fail else 'warn' if warn else 'pass'), fail + warn


def load_proof(path, rmd5):
    """the proof file -> {Name: evidence} of the games it shows the change does not reach; exits when it is for another runtime"""
    with open(path, encoding='utf-8') as f: pr = json.load(f)
    if pr.get('runtime') != rmd5: sys.exit('the proof %s is for runtime %s, not %s: run its offline test again' % (path, str(pr.get('runtime'))[:8], rmd5[:8]))
    return {g: v.get('evidence', '') for g, v in pr.get('games', {}).items() if v.get('reached') is False}


def compare(m, b):
    """-> (verdict, reasons)"""
    fail, warn = list(m['hard']), []
    if m['brightness'] is not None and m['brightness'] < 6: fail.append('the picture is black (brightness %.1f)' % m['brightness'])
    if m['brightness'] is None: warn.append('no screenshot')
    for e in m.get('missing', []): warn.append('never reached "%s" (what this recipe is there to test)' % e)
    sf, sw = stall_reasons(m, b); fail += sf; warn += sw
    if not b: return ('fail' if fail else 'pass'), fail + warn + ['no baseline to compare with']
    if b.get('display', 'visible') != m.get('display', 'visible'):
        warn.append('the baseline ran on another display (%s, now %s): FPS / GPU numbers are not comparable, record a new baseline' % (b.get('display', 'visible, size unknown'), m.get('display', 'visible')))
    if b.get('frames') and m['frames'] < 0.7 * b['frames']: fail.append('%d frames, the baseline reached %d' % (m['frames'], b['frames']))
    if b.get('fps') and m['fps'] is not None and m['fps'] < 0.9 * b['fps']: warn.append('%.1f FPS, baseline %.1f' % (m['fps'], b['fps']))
    if b.get('gpu_ms') and m['gpu_ms'] is not None and m['gpu_ms'] > 1.15 * b['gpu_ms']: warn.append('GPU %.2f ms a frame, baseline %.2f%s' % (m['gpu_ms'], b['gpu_ms'], clock_note(m, b)))
    new = sorted(set(m['red']) - set(b.get('red', {})))
    if new: warn.append('new [RED] kinds: ' + ' | '.join(new[:4]))
    if m.get('prewarm_ms_each', 0) > PREWARM_SLOW_MS: warn.append('the start compiled its pipelines anew (%.0f ms each): the driver\'s cache was not used, as after a driver update; run it again before judging speed' % m['prewarm_ms_each'])
    if m['zero_runs'] > b.get('zero_runs', 0) + 3: warn.append('%d audio silences, baseline %d' % (m['zero_runs'], b.get('zero_runs', 0)))
    if b.get('pss_med_mb') and m.get('pss_med_mb'):   # c4: late-run medians on both sides (baselines recorded from 2026-12-09 on)
        if m['pss_med_mb'] > 1.2 * b['pss_med_mb']: warn.append('memory %d MB late in the run (median), baseline %d' % (m['pss_med_mb'], b['pss_med_mb']))
    elif b.get('pss_mb') and m.get('pss_mb') and m['pss_mb'] > 1.2 * b['pss_mb']: warn.append('memory peak %d MB, baseline %d' % (m['pss_mb'], b['pss_mb']))
    return ('fail' if fail else 'warn' if warn else 'pass'), fail + warn


def runtime_version(runtime):
    """the Game Shelf version built into a runtime (its log's first line: 'Game Shelf <version> - '), or None"""
    try:
        with open(runtime, 'rb') as f: m = re.search(rb'GameShelfVersion=([0-9]+\.[0-9]+\.[0-9]+)', f.read())
    except OSError: return None
    return m.group(1).decode() if m else None


def check(runtime, baseline, games, gpu, hidden=None, proof=None, full=(), code=None, trial=None):
    """one pass over the games with this runtime (the guard is held by main) -> the overall verdict. proof: a scoped check's proof
    file (see the top); full: games that get the full run whatever it says; trial: {program name: the shelf game whose recipe and
    baseline it is run and judged with} for programs given with --exe (nothing is recorded but the summary)"""
    as_ = lambda name: (trial or {}).get(name, name)
    rmd5 = md5(runtime)
    unreached = load_proof(proof, rmd5) if proof else {}
    smoke = {os.path.basename(g) for g in games if os.path.basename(g) in unreached and os.path.basename(g) not in full}
    plan = lambda name: smoke_recipe(RECIPES.get(as_(name), {})) if name in smoke else RECIPES.get(as_(name), {})
    tr_hash, tr_dir = translator.install()   # the repository's translator, sealed: the games run exactly this one with the runtime
    stamp = datetime.datetime.now().strftime('%Y%m%d-%H%M%S')
    outdir = os.path.join(BUILDS, 'checks', 'runtime-%s-%s' % (rmd5[:8], stamp)); os.makedirs(outdir)
    commit = subprocess.run(['git', '-C', HERE, 'log', '-1', '--format=%h'], capture_output=True, text=True).stdout.strip()
    say('runtime %s (%s) + translator %s%s, %d games, about %d min -> %s' % (rmd5[:8], runtime, tr_hash[:8], ' as the baseline' if baseline else '', len(games),
        sum(plan(os.path.basename(g)).get('seconds', DEFAULT_S) + 25 for g in games) // 60, outdir))
    if proof: say('scoped by %s: smoke runs (%d s) for %s; full runs for the rest' % (proof, SMOKE_S, ', '.join(sorted(smoke)) or 'none'))
    results = {}
    # the chip's own baselines and verdict (a6, 2026-12-03): NVIDIA's stay where they were (checks/baseline/<Name>.json, the top-level
    # verdict prelaunch reads); the AMD chip's are checks/baseline/amd/ and runtime-checks.json <md5>.by_gpu.amd, which put nothing in the games
    chip = 'nvidia' if gpu in ('nvidia', 'docked') else 'amd'
    base_dir = BASE if chip == 'nvidia' else os.path.join(BASE, chip)
    for g in games:
        name = os.path.basename(g); recipe = plan(name)
        say('%s: %d s%s...' % (name, recipe.get('seconds', DEFAULT_S), ' (smoke)' if recipe.get('smoke') else ''))
        exe = check_folder(g, runtime, os.path.join(RECIPE_DIR, as_(name), recipe['save']) if recipe.get('save') else None, code)
        rc, ran = run_game(exe, recipe, outdir, gpu, dict(hidden.env if hidden else {}, SWR_NXSHADER=tr_dir))
        m = metrics(outdir, name, rc, ran, exe, recipe); m['display'] = hidden.display if hidden else 'visible'
        base = None
        try:
            with open(os.path.join(base_dir, as_(name) + '.json'), encoding='utf-8') as f: base = json.load(f)
        except (OSError, ValueError): pass
        base = base_stall(base, as_(name), gpu)
        verdict, reasons = (compare_smoke if recipe.get('smoke') else compare)(m, None if baseline else base)
        if recipe.get('smoke'): reasons = reasons + ['smoke run: the change does not reach this game (%s)' % unreached[name]]
        results[name] = {'verdict': verdict, 'reasons': reasons, 'metrics': m, 'kind': 'smoke' if recipe.get('smoke') else 'full'}
        say('  %s%s' % (verdict.upper(), ''.join('\n    - ' + r for r in reasons)))
        if baseline and verdict != 'fail':
            os.makedirs(base_dir, exist_ok=True)
            with open(os.path.join(base_dir, name + '.json'), 'w', encoding='utf-8') as f: json.dump(dict(m, runtime=rmd5, date=stamp, gpu=gpu), f, indent=1)
    order = {'pass': 0, 'warn': 1, 'fail': 2}
    overall = max((r['verdict'] for r in results.values()), key=order.get) if results else 'fail'
    if len(results) < len(games): overall = 'fail'
    try:
        with open(CHECKS, encoding='utf-8') as f: allc = json.load(f)
    except (OSError, ValueError): allc = {}
    prev = allc.get(rmd5, {})
    # the pair: translators this runtime was checked with ({hash: verdict}); 'translator' = the newest one that passed or warned
    # with it (a failed re-check keeps the earlier good one: run-game hands that to games already running this runtime)
    pairs = dict(prev.get('translators', {}), **{tr_hash: overall})
    good = tr_hash if overall in ('pass', 'warn') else prev.get('translator')
    this = {'verdict': overall, 'date': stamp, 'commit': commit, 'baseline': baseline, 'folder': outdir, 'gpu': gpu,
            'games': {k: {'verdict': v['verdict'], 'reasons': v['reasons'], 'kind': v['kind']} for k, v in results.items()}}
    version = runtime_version(runtime)
    if version: this['version'] = version   # which Game Shelf version this check was of (tools/bump_version.py: one per full check)
    if proof: this['scope'] = {'proof': os.path.abspath(proof), 'smoke': sorted(smoke)}
    if trial is not None: pass   # --exe: programs from outside the shelf; the summary is the whole record
    elif code:   # test code libraries: recorded in their own file, never as the runtime's verdict (prelaunch reads runtime-checks.json)
        cc = {}
        try:
            with open(CODE_CHECKS, encoding='utf-8') as f: cc = json.load(f)
        except (OSError, ValueError): pass
        cc.setdefault(os.path.abspath(code), {})['%s %s' % (rmd5, chip)] = dict(this, runtime=rmd5, code=os.path.abspath(code))
        with open(CODE_CHECKS + '.tmp', 'w', encoding='utf-8') as f: json.dump(cc, f, indent=1)
        os.replace(CODE_CHECKS + '.tmp', CODE_CHECKS)
    else:
        # a run of some games only (--games) adds to the record of the same runtime + translator instead of replacing it (2026-12-08:
        # a 2-game run had left f3a70bf4 'checked' for those 2 games only, so prelaunch would have kept it from the other 5); a baseline
        # of some games too (one game's new recipe): the others' baselines and verdicts stay
        old = prev if chip == 'nvidia' else prev.get('by_gpu', {}).get(chip, {})
        # the same translator: the NVIDIA record's 'translator' is the last one the runtime PASSED with (none after a failed first run), so the
        # translators it ran with count too (2026-12-08: a 2-game rerun after a failed full run had replaced gp3's NVIDIA record)
        same_tr = old.get('translator') == tr_hash or tr_hash in old.get('translators', {})
        if old.get('games') and same_tr and set(results) < set(old['games']) | set(results):
            merged = dict(old['games'], **this['games'])
            this = dict(this, games=merged, merged_from=old.get('folder'),
                        verdict=max((g['verdict'] for g in merged.values()), key=order.get) if overall != 'fail' else 'fail')
            if chip == 'nvidia':
                pairs[tr_hash] = this['verdict']; good = tr_hash if this['verdict'] in ('pass', 'warn') else prev.get('translator')
        if chip == 'nvidia':
            allc[rmd5] = dict(this, translator=good, translators=pairs, by_gpu=prev.get('by_gpu', {}))
        else:   # recorded beside, never in place of, the verdict that lets a runtime into the games
            allc[rmd5] = dict(prev, by_gpu=dict(prev.get('by_gpu', {}), **{chip: dict(this, translator=tr_hash)}))
    if not code and trial is None:
        with open(CHECKS + '.tmp', 'w', encoding='utf-8') as f: json.dump(allc, f, indent=1)
        os.replace(CHECKS + '.tmp', CHECKS)
    with open(os.path.join(outdir, 'summary.md'), 'w', encoding='utf-8') as f:
        f.write('# Runtime %s check, %s: %s\n\n' % (rmd5[:8], stamp, overall.upper()))
        if trial is not None: f.write('Programs given with --exe (%s): a trial, recorded nowhere but here.\n\n' % ', '.join('%s as %s' % kv if kv[0] != kv[1] else kv[0] for kv in sorted(trial.items())))
        if code: f.write('Game code from %s (test libraries, --code): recorded in bin/code-checks.json only.\n\n' % os.path.abspath(code))
        f.write('Runtime %s, translator %s, repo %s, GPU %s, display %s%s.\n\n' % (runtime, tr_hash, commit, gpu, hidden.display if hidden else 'visible', ', recorded as the baseline' if baseline else ''))
        f.write('| game | verdict | frames | FPS | p99 ms | GPU ms | silences | memory MB | picture | report | chip |\n|---|---|---|---|---|---|---|---|---|---|---|\n')
        fmt = lambda v, p='%.1f': '-' if v is None else p % v
        for k, v in results.items():
            m = v['metrics']
            f.write('| %s%s | %s | %d | %s | %s | %s | %d | %s | %s | %s | %s |\n' % (k, ' (smoke)' if v['kind'] == 'smoke' else '', v['verdict'], m['frames'], fmt(m['fps']), fmt(m['p99_ms']), fmt(m['gpu_ms'], '%.2f'),
                    m['zero_runs'], ('%d (peak %d)' % (m['pss_med_mb'], m['pss_mb'])) if m.get('pss_med_mb') and m.get('pss_mb') else m.get('pss_mb', '-'), 'black' if (m['brightness'] or 0) < 6 else 'moving' if m['moving'] else 'still',
                    'ok' if m.get('report') else 'none', pc_state.words(m.get('pc'))))
        for k, v in results.items():
            if v['reasons']: f.write('\n**%s** (%s)\n' % (k, v['verdict']) + ''.join('- %s\n' % r for r in v['reasons']))
    say('\n%s: %s  (%s)\n' % (rmd5[:8], overall.upper(), os.path.join(outdir, 'summary.md')))
    try: subprocess.run(['notify-send', '-a', 'Game Shelf', 'Runtime check %s: %s' % (rmd5[:8], overall.upper()),
                         '%d games; %s' % (len(results), outdir.replace(os.path.expanduser('~'), '~'))], timeout=10)
    except (OSError, subprocess.TimeoutExpired): pass
    return overall


def main():
    ap = argparse.ArgumentParser(description='Run every shelf game on a runtime build and compare with the baselines.')
    ap.add_argument('--runtime', help='the runtime to check (default: bin/runtime_linux_x11; with --baseline: the one the games have)')
    ap.add_argument('--baseline', action='store_true', help='keep this run\'s numbers as the baselines (and mark the runtime good)')
    ap.add_argument('--and-check', action='store_true', help='with --baseline: then check bin/runtime_linux_x11 against it (one password)')
    ap.add_argument('--games', help='comma-separated executable names (default: every Vulkan game on the shelf)')
    ap.add_argument('--gpu', default='nvidia', choices=['nvidia', 'amd', 'docked', 'handheld'])
    ap.add_argument('--proof', help='a scoped check: games this proof file shows the change does not reach get a %d s smoke run (see the top)' % SMOKE_S)
    ap.add_argument('--full', default='', help='with --proof: games that get the full run whatever the proof says (comma-separated)')
    ap.add_argument('--code', help='a folder with <Name>/<Name>_code.so: run these game-code libraries instead of the games\' own; the verdict goes to bin/code-checks.json, never to runtime-checks.json')
    ap.add_argument('--exe', action='append', default=[], metavar='PROGRAM[=NAME]', help='check this game program (any folder layout, any install: a release\'s one-folder game) instead of the shelf\'s games; =NAME runs and judges it with that shelf game\'s recipe and baseline. May be given more than once. A trial: nothing is recorded but the summary; the program\'s saves and settings are copied, its prepared graphics shared as in any check')
    ap.add_argument('--visible', action='store_true', help='run the games in a window on the desktop (the default hides them on a headless output)')
    ap.add_argument('--stall-ref', nargs='+', metavar='CHECK_FOLDER', help='no run: keep the longest frame and the replay end of these finished check folders (a check that passed) as the figures for baselines that have none (checks/stall-ref.json)')
    a = ap.parse_args()
    if a.stall_ref: stall_ref(a.stall_ref); return
    if a.full and not a.proof: sys.exit('--full only goes with --proof')
    if a.proof and a.baseline: sys.exit('a baseline needs the full run of every game: no --proof')
    if a.code and a.baseline: sys.exit('a baseline is recorded with the games\' own code: no --code')
    trial = None
    if a.exe:
        if a.baseline or a.games or a.code or a.proof: sys.exit('--exe goes alone: no --baseline, --games, --code or --proof')
        if not a.runtime: sys.exit('--exe needs --runtime (the runtime to try; the program\'s own: give its path)')
        trial, games = {}, []
        for spec in a.exe:
            path, _, as_name = spec.rpartition('=') if '=' in os.path.basename(spec) else (spec, '', '')
            path = os.path.abspath(os.path.expanduser(path))
            if not os.path.isfile(path) or not os.path.isfile(gamepaths.of(path).ini): sys.exit('%s is not a game program (no %s)' % (path, gamepaths.of(path).ini))
            games.append(path); trial[os.path.basename(path)] = as_name or os.path.basename(path)
    else:
        games = shelf_games()
        if a.games: games = [g for g in games if os.path.basename(g) in a.games.split(',')]
    if not games: sys.exit('no games to run')
    runtime = a.runtime or (games[0] if a.baseline else RUNTIME)
    if a.baseline and not a.runtime and len({md5(g) for g in games}) > 1:
        sys.exit('the games have different runtimes: give the baseline one with --runtime')
    for g in games:
        if subprocess.run(['pgrep', '-x', os.path.basename(g)[:15]], capture_output=True).returncode == 0: sys.exit('%s is running: close it first' % os.path.basename(g))
    passes = [(runtime, a.baseline)] + ([(RUNTIME, False)] if a.baseline and a.and_check else [])
    last = 'fail'; hidden = None
    try:
        if not a.visible: hidden = Hidden()
        for rt, base in passes: last = check(rt, base, games, a.gpu, hidden, a.proof, set(filter(None, a.full.split(','))), a.code, trial)
    finally:
        if hidden: hidden.close()
    return 0 if last != 'fail' else 1

if __name__ == '__main__':
    sys.exit(main())
