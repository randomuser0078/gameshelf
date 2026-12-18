#!/usr/bin/env python3
"""prepare_game: what a game can have ready before it is played, so its first visit to a place does not stall.

    prepare_game.py <dir/Name> [--parts shaders,textures] [--jobs N] [--threads N]

  shaders   every shader the game ships, translated with the translator the game runs (nxs_prebuild.run, as prebuild_all did
            alone before): a shader met for the first time otherwise waits for the live translator
  textures  the ASTC textures (BNTX) converted ahead into the pack the runtime reads (<dir>/astc_cache, tools/texprep): a new area
            otherwise converts its textures on the CPU first. The a5 stranger test (2026-12-03, Ocarina from a .nup, nothing prepared):
            33 s for the first frame of the Deku Tree scene (24 s of it textures), 27 s entering Kokiri Forest; the second time, with
            the textures in the pack, 3 s. All of Ocarina: 36,113 levels, 12 GB, under 3 min
Add Game runs this once the game is on the shelf (the game can be played meanwhile: Play stops it), and Game Shelf's background
catch-up (prebuild_all) runs it for every game, so a stopped preparation is finished later by the same code.

Each part says when it is ready and skips itself next time: shaders through nxs_prebuild's own state, textures through
<Name>_nvn/prepare.json (the game files' identity, the texprep build, the settings). The textures are read where the game reads
them (a romfs folder, a .nup or .nsp in place, add-on folders) and streamed to texprep, so nothing is unpacked. Not read yet:
textures inside archives a game unpacks itself (Mario Tennis Fever's CRA, Pokemon Z-A's Trinity packs); those are still
converted while the game runs.

The settings the runtime uses come from the game: <Name>_data/game.tsv "env" lines and <Name>.env (NXRT_VK_ASTC_PACK=0: no
pack; NXRT_VK_ASTC_PACK_MB its cap; NXRT_VK_ASYNC_MIN the smallest level edge the workers convert, below which nothing is
looked up in the pack). Progress lines: "shaders: ..." (nxs_prebuild) and "textures: <k> of <n> files ...".
"""
import argparse, hashlib, json, os, re, struct, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, 'nxshader')); sys.path.insert(0, HERE)
import gamepaths   # b45: the game's folders in either layout (the names in the comments here are the old layout's)
PARTS = ['shaders', 'pipelines', 'textures']
TEXPREP = os.path.join(HERE, 'texprep', 'texprep')
STATE_VERSION = 1


def game_settings(exe):
    """the environment the runtime gives this game: game.tsv env lines, then <Name>.env, then this process' (it wins, as at run time)"""
    env = {}
    try:
        for line in open(gamepaths.of(exe).game_tsv, encoding='utf-8', errors='replace'):
            c = line.rstrip('\r\n').split('\t')
            if len(c) >= 2 and c[0] == 'env' and ' ' in c[1]:
                k, v = c[1].split(' ', 1); env[k] = v.strip()
    except OSError: pass
    try:
        for line in open(gamepaths.of(exe).env, encoding='utf-8', errors='replace'):
            line = line.strip()
            if line and not line.startswith('#') and '=' in line:
                k, v = line.split('=', 1); env[k.strip()] = v.strip().strip('"\'')
    except OSError: pass
    env.update({k: v for k, v in os.environ.items() if k.startswith('NXRT_VK_')})
    return env


def state_path(exe): return gamepaths.of(exe).prepare_json


def load_state(exe):
    try: return json.load(open(state_path(exe), encoding='utf-8'))
    except (OSError, ValueError): return {}


def save_state(exe, s):
    p = state_path(exe); os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p + '.tmp', 'w', encoding='utf-8') as f: json.dump(s, f, indent=1)
    os.replace(p + '.tmp', p)


# ---------- progress: one percentage for the whole preparation, in words a player reads ----------
# Add Game's panel shows it (the "progress:" lines), and Game Shelf's shelf reads <Name>_nvn/prepare-progress.json under the game's
# title, for an add and for the background catch-up alike (2026-12-03 a5 re-test: the shelf said nothing while a game got ready,
# the panel showed "no checked translator ... 7be47257" and "reading romfs, ... jobs", and its bar sat at 0 % for minutes).
SPAN = {'read': (0, 10), 'translate': (10, 50), 'pipelines': (50, 85), 'textures': (85, 100)}   # of a whole preparation


def progress_path(exe): return gamepaths.of(exe).prepare_progress


class Progress:
    """working: there is real work (shaders to translate, textures to convert, or the first look through a game never prepared);
    a game that is ready already only checks, and the shelf shows nothing for that"""
    def __init__(self, exe, parts, say):
        self.exe, self.say, self.last, self.working = exe, say, 0.0, False
        # the whole preparation's spans, stretched over the parts asked for
        phases = [ph for ph in SPAN if (ph in ('read', 'translate') and 'shaders' in parts) or ph in parts]
        total = sum(SPAN[ph][1] - SPAN[ph][0] for ph in phases) or 1; at = 0.0; self.span = {}
        for ph in phases:
            w = (SPAN[ph][1] - SPAN[ph][0]) * 100.0 / total; self.span[ph] = (at, at + w); at += w
        self.never = not load_state(exe).get('shaders') if 'shaders' in parts else False

    def set(self, phase, frac, detail, working=None, force=False):
        lo, hi = self.span.get(phase, (0, 100))
        pct = round(lo + (hi - lo) * max(0.0, min(1.0, frac)), 1)
        if working is not None: self.working = working
        elif phase == 'read': self.working = self.working or self.never
        now = time.time()
        if not force and now - self.last < 1.5: return
        self.last = now
        self.say('progress: %s %s' % (pct, detail))
        try:
            os.makedirs(os.path.dirname(progress_path(self.exe)), exist_ok=True)
            with open(progress_path(self.exe) + '.tmp', 'w', encoding='utf-8') as f:
                json.dump({'pid': os.getpid(), 'updated': round(now), 'percent': pct, 'phase': phase, 'detail': detail,
                           'working': self.working}, f)
            os.replace(progress_path(self.exe) + '.tmp', progress_path(self.exe))
        except OSError: pass

    def end(self):
        try: os.remove(progress_path(self.exe))
        except OSError: pass


def minutes(sec): return 'about %d min left' % max(1, round(sec / 60))


def file_hash(p):
    h = hashlib.sha256()
    with open(p, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''): h.update(b)
    return h.hexdigest()[:16]


# ---------- shaders ----------
def prebuild_view(exe):
    """the folder to hand nxs_prebuild.run for this game. It builds '<folder>/<Name>_data' and '<folder>/<Name>_nvn/cache' itself,
    and it is part of the sealed translator: changing it would give every game a new translator and translate every shader again.
    So in layout 2 (b45) it gets a small folder of two links with those names, inside Prepared graphics; fold this into
    nxs_prebuild (a datadir and a cache_dir argument) at the next real translator change."""
    gp = gamepaths.of(exe)
    if gp.layout != 2: return gp.exe_dir
    view = os.path.join(gp.prepared, 'prebuild-view'); nvn = os.path.join(view, gp.name + '_nvn')
    os.makedirs(nvn, exist_ok=True); os.makedirs(gp.shaders, exist_ok=True)
    for link, target in ((os.path.join(view, gp.name + '_data'), gp.data), (os.path.join(nvn, 'cache'), gp.shaders)):
        if os.path.islink(link) and os.readlink(link) == target: continue
        if os.path.islink(link): os.unlink(link)
        os.symlink(target, link)
    return view


def shaders(exe, jobs, say, prog=None):
    import nxs_prebuild, prelaunch, swrpaths
    prog = prog or Progress(exe, ['shaders'], say)
    d, name = os.path.dirname(exe), os.path.basename(exe)
    # a19 (2026-12-04): the translator of the runtime the game's NEXT start runs (prelaunch swaps a newer checked one in then):
    # translating for the runtime it has now was done twice after every update, and its cache was stale at that first start
    tdir, why = prelaunch.translator_for(exe, upcoming=True); say('shaders: ' + why)
    dotnet = swrpaths.DOTNET if os.path.isfile(swrpaths.DOTNET) else 'dotnet'
    prog.set('read', 0, "Looking through the game's files", force=True)
    def watch(line):   # nxs_prebuild's lines -> the overall progress (all its lines still go to the log)
        say(line)
        m = re.match(r'shaders: reading .*?, (\d+) of (\d+) jobs', line)
        if m: prog.set('read', int(m.group(1)) / max(int(m.group(2)), 1), "Looking through the game's files"); return
        m = re.match(r'shaders: translated (\d+) of (\d+).*?about (\d+) s left', line)
        if m:
            k, n = int(m.group(1)), int(m.group(2))
            prog.set('translate', k / max(n, 1), 'Translating the shaders: %d of %d, %s' % (k, n, minutes(int(m.group(3)))), working=True)
        elif line.startswith('shaders: translating '): prog.set('translate', 0, 'Translating the shaders', working=True, force=True)
    s = nxs_prebuild.run(prebuild_view(exe), name, jobs, watch, dotnet=dotnet, translator=tdir)
    say('shaders: %s' % json.dumps(s))
    prog.set('translate', 1, 'Shaders ready', force=True)
    if s.get('keys'):
        state = load_state(exe); state['shaders'] = {'date': time.strftime('%Y-%m-%d %H:%M'), 'summary': s}; save_state(exe, state)
    return True   # done; a shader that does not translate is translated (or not) while the game runs, as before


# ---------- pipelines ----------
# The runtime's own prewarm, run before play (NXRT_PIPELINES_ONLY=1: no window, no game; runtime 2026-12-03): every pipeline the game is known to make
# (its seed list, profiles/<title id>/pipeline-seed.tsv, copied to <Name>_data where the runtime looks; and what it made here before) and every compute
# shader, into the driver's pipeline cache the game loads. Without it a first visit compiles them while the game runs: the compute ones stall the
# frame (Ocarina with no caches, a new area: up to 7.5 s), the graphics ones leave their draws out until they are ready (the NAVI text that did not show).
# For the graphics chip the game plays on (tools/gpus.py: the setting, --gpu, as Game Shelf has it now) and the chips it was played on
# (<Name>_nvn/played-on.json, run-game): not every chip in the PC, a game plays on one (2026-12-03: building for both chips of this laptop
# took 30 min and the second one ran out of memory). Ready = done with this runtime/seed list/shaders AND the cache file's header carries the
# driver's current pipelineCacheUUID: after a driver update the runtime drops the file, so it is made again, quietly (the background catch-up).
# Each run in a scope with a memory cap (2/5 of the PC's memory, at most 12 GB): a driver that runs away on one shader is stopped there, and
# the runtime leaves that shader out next time. Play stops it (the scope is gameshelf-pipelines; Game Shelf stops it too).
PIPE_UNIT = 'gameshelf-pipelines'
LEGACY_CARD = {'10de': 'nvidia', '1002': 'amd'}   # prepare.json before 2026-12-03 kept the chips under these names


def pipe_mem():
    try:
        kb = next(int(l.split()[1]) for l in open('/proc/meminfo') if l.startswith('MemTotal:'))
    except (OSError, StopIteration, ValueError): return '12G'
    return '%dM' % max(2048, min(12 * 1024, kb * 2 // 5 // 1024))


def vulkan_game(exe):
    try:
        with open(gamepaths.of(exe).ini, encoding='utf-8', errors='replace') as f: return bool(re.search(r'^renderer=vulkan\s*$', f.read(), re.M))
    except OSError: return False


def title_id(exe):
    try:
        for line in open(gamepaths.of(exe).game_tsv, encoding='utf-8', errors='replace'):
            c = line.rstrip('\r\n').split('\t')
            if len(c) >= 2 and c[0] == 'title_id': return c[1].strip().upper()
    except OSError: pass
    return ''


def ensure_seed(exe, say):
    """profiles/<title id>/pipeline-seed.tsv -> <Name>_data/pipeline-seed.tsv (kept current: the profile's is newer or differs)"""
    src = os.path.join(os.path.dirname(HERE), 'profiles', title_id(exe), 'pipeline-seed.tsv')
    dst = gamepaths.of(exe).pipeline_seed
    if not title_id(exe) or not os.path.isfile(src): return dst if os.path.isfile(dst) else None
    if not os.path.isfile(dst) or file_hash(src) != file_hash(dst):
        import shutil; shutil.copyfile(src, dst + '.tmp'); os.replace(dst + '.tmp', dst)
        say('pipelines: the seed list from profiles/%s copied in' % title_id(exe))
    return dst


def shader_chain(exe):
    """the chain the game's translated shaders carry (<shaders>/vk/CHAIN; '' when there is none yet). In the pipelines
    identity (2026-12-16, e15): a translator update changes the shaders' SPIR-V, not their number, so with the key count
    alone the driver's cache was taken as ready, and the first play compiled every changed pipeline while the game ran
    (the 0.1.12 check: Sports Resort 41 FPS, Ocarina 1,030 pipelines compiled in play)."""
    try:
        with open(os.path.join(gamepaths.of(exe).shaders, 'vk', 'CHAIN'), encoding='ascii', errors='replace') as f: return f.read().strip()
    except OSError: return ''


def knows_pipelines_only(exe):
    """the game's runtime copy has the pipelines-only run (NXRT_PIPELINES_ONLY, runtime 21d49c6 on): otherwise it would start the game"""
    import mmap
    try:
        with open(exe, 'rb') as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as m: return m.find(b'NXRT_PIPELINES_ONLY\0') >= 0
    except (OSError, ValueError): return False


def pipelines(exe, say, prog=None, setting='auto'):
    prog = prog or Progress(exe, ['pipelines'], say)
    if not vulkan_game(exe): say('pipelines: not a Vulkan game: nothing to prepare'); return True
    if not knows_pipelines_only(exe):
        # A game's own runtime copy is updated when it is next started (prelaunch). One from before 2026-12-03 does not know the
        # pipelines-only run and started the GAME itself, window and all (Donkey Kong Bananza from the catch-up, 2026-12-03 night)
        say('pipelines: this game\'s runtime is older than the pipelines step: prepared after its next start brings the new one')
        return True
    import gpus
    seed = ensure_seed(exe, say)
    inv = gpus.inventory()
    chosen = gpus.choose(setting, inv)
    if not chosen:
        say('pipelines: no graphics chip that can run games was found (%s): nothing to prepare' % ('; '.join(inv['problems']) or 'only a software renderer'))
        return True   # not this step's failure: Setup says it, and the game says it at Play
    chips = [chosen] + [c for c in gpus.usable(inv) if c['id'] in gpus.played_on(exe) and c['id'] != chosen['id']]
    env = game_settings(exe)
    state = load_state(exe); have = state.get('pipelines') or {}
    shaders_keys = ((state.get('shaders') or {}).get('summary') or {}).get('keys', 0)
    import shutil
    scope = shutil.which('systemd-run') and subprocess.run(['systemctl', '--user', 'is-system-running'], capture_output=True).returncode in (0, 1)
    mem = pipe_mem()
    ok = True
    for i, c in enumerate(chips):
        card, name = c['id'], gpus.short(c)
        identity = {'version': STATE_VERSION, 'runtime': file_hash(exe), 'seed': file_hash(seed) if seed else '', 'shaders': shaders_keys,
                    'chain': shader_chain(exe)}
        entry = have.get(card) or have.get(LEGACY_CARD.get(card[:4], '-')) or {}
        if entry.get('identity') == identity and gpus.cache_current(exe, c):
            if card not in have:   # an old entry, still good for this driver: kept under the chip's id from now on
                state = load_state(exe); state.setdefault('pipelines', {})[card] = dict(entry, uuid=c['pipelineCacheUUID']); save_state(exe, state)
            say('pipelines: ready on the %s (%s)' % (name, entry.get('date', 'before'))); continue
        why = '' if not entry else ' (the graphics driver was updated)' if entry.get('identity') == identity else ''
        frac0, frac1 = i / len(chips), (i + 1) / len(chips)
        penv = dict(os.environ); penv.update({k: v for k, v in env.items() if k.startswith(('NXRT_', 'SWR_'))})
        penv.pop('VK_ICD_FILENAMES', None)
        penv.update(gpus.env_for(c))
        penv.update(NXRT_PIPELINES_ONLY='1', SWR_LOG_FILE=os.path.join(gamepaths.of(exe).prepared if gamepaths.of(exe).layout == 1 else gamepaths.of(exe).logs, 'pipelines-%s.log' % card.replace(':', '-')))
        cmd = [exe]
        if scope: cmd = ['systemd-run', '--user', '--scope', '-q', '--unit=%s-%d' % (PIPE_UNIT, os.getpid()), '-p', 'MemoryMax=' + mem,
                         '-p', 'MemorySwapMax=0', '--collect'] + cmd
        say('pipelines: making them for the %s%s' % (name, why))
        prog.set('pipelines', frac0, 'Building the graphics pipelines', working=True, force=True)
        t0 = time.time()
        p = subprocess.Popen(cmd, cwd=gamepaths.of(exe).run_dir, env=penv, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, errors='replace')
        import signal
        def stop(signum, frame, p=p):   # stopped (Play, Stop for now): the run in its own scope stops too, then this process
            try: p.send_signal(signal.SIGTERM); p.wait(10)
            except Exception: pass
            if scope: subprocess.run(['systemctl', '--user', 'stop', '%s-%d.scope' % (PIPE_UNIT, os.getpid())], capture_output=True)
            raise SystemExit(143)
        old = signal.signal(signal.SIGTERM, stop)
        done = False; recent = []   # (time, k) over the last minute: compute pipelines come several times slower than graphics ones
        try:
            for line in p.stdout:
                m = re.match(r'pipelines: (\d+) of (\d+)', line)
                if m:
                    k, n = int(m.group(1)), int(m.group(2)); now = time.time()
                    recent.append((now, k)); recent = [x for x in recent if now - x[0] <= 60] or recent[-1:]
                    rate = (k - recent[0][1]) / max(now - recent[0][0], 1e-3) if len(recent) > 1 else 0
                    left = (n - k) / rate if rate > 0 else 0
                    prog.set('pipelines', frac0 + (frac1 - frac0) * k / max(n, 1),
                             'Building the graphics pipelines: %d of %d%s' % (k, n, ', ' + minutes(left) if left > 0 else ''), working=True)
                elif line.startswith('pipelines: done'): done = True
            rc = p.wait()
        finally: signal.signal(signal.SIGTERM, old)
        if rc != 0 or not done:
            say('pipelines: the run on the %s stopped (exit %d; its log: %s): finished next time, without what stopped it' % (name, rc, penv['SWR_LOG_FILE']))
            ok = False; continue
        state = load_state(exe); state.setdefault('pipelines', {})[card] = {'identity': identity, 'date': time.strftime('%Y-%m-%d %H:%M'), 'seconds': round(time.time() - t0),
                                                                            'uuid': c['pipelineCacheUUID'], 'name': c['name']}
        save_state(exe, state)
        say('pipelines: ready on the %s in %.0f s' % (name, time.time() - t0))
    return ok


# ---------- textures ----------
def texture_files(exe):
    """[(label, source, [(rel, size)])] the game's BNTX files, where the game reads them"""
    import nxs_prebuild
    out = []
    for label, spec in nxs_prebuild.game_sources(gamepaths.of(exe).data):
        if label == 'exefs': continue
        src = nxs_prebuild.open_source(spec)
        files = [(rel, size) for rel, size in src.files() if rel.endswith(('.bntx', '.bntx.zs'))]
        if files: out.append((label, spec, src, files))
    return out


def textures(exe, threads, say, prog=None):
    import nxs_prebuild
    prog = prog or Progress(exe, ['textures'], say)
    env = game_settings(exe)
    if env.get('NXRT_VK_ASTC_PACK') == '0':
        say('textures: this game keeps no texture pack (NXRT_VK_ASTC_PACK=0): nothing to prepare'); return True
    if not os.access(TEXPREP, os.X_OK):
        say('textures: tools/texprep/texprep is not built: the textures are converted while the game runs'); return False
    pack = env.get('NXRT_VK_ASTC_PACK_DIR') or gamepaths.of(exe).textures
    try: min_edge = max(4, int(env.get('NXRT_VK_ASYNC_MIN', '128')))
    except ValueError: min_edge = 128
    sources = texture_files(exe)
    n = sum(len(f) for _, _, _, f in sources)
    if not n: say('textures: no BNTX textures in the game files (or only inside archives the game unpacks itself)'); return True
    identity = {'version': STATE_VERSION, 'texprep': file_hash(TEXPREP), 'min_edge': min_edge, 'cap': env.get('NXRT_VK_ASTC_PACK_MB', ''),
                'pack': os.path.abspath(pack), 'sources': [[label, nxs_prebuild.source_identity(spec)] for label, spec, _, _ in sources]}
    identity = json.loads(json.dumps(identity))
    state = load_state(exe)
    if (state.get('textures') or {}).get('identity') == identity and os.path.isfile(os.path.join(pack, 'pack2.bin')):
        say('textures: ready (%d files, prepared %s)' % (n, state['textures'].get('date', 'before'))); return True
    say('textures: %d files to read, into %s' % (n, pack))
    prog.set('textures', 0, 'Converting the textures', working=True, force=True)
    penv = dict(os.environ)
    if env.get('NXRT_VK_ASTC_PACK_MB'): penv['NXRT_VK_ASTC_PACK_MB'] = env['NXRT_VK_ASTC_PACK_MB']
    t0 = time.time()
    p = subprocess.Popen([TEXPREP, '-', pack, str(threads), str(min_edge)], stdin=subprocess.PIPE, stderr=subprocess.PIPE, env=penv)
    tail = []
    import threading
    def pump():
        for line in p.stderr:
            line = line.decode(errors='replace').rstrip()
            if line: tail.append(line); del tail[:-20]
    th = threading.Thread(target=pump, daemon=True); th.start()
    k = 0; last = 0.0; cut = False
    try:
        p.stdin.write(b'TXP1')
        for label, spec, src, files in sources:
            for rel, size in files:
                try: data = src.read(rel)
                except Exception as e:   # one unreadable file is not the whole game
                    say('textures: %s/%s could not be read (%s)' % (label, rel, e)); k += 1; continue
                name = ('%s/%s' % (label, rel)).encode()[:4000]
                p.stdin.write(struct.pack('<I', len(name)) + name + struct.pack('<Q', len(data)) + data)
                k += 1
                now = time.time()
                if now - last >= 2 or k == n:
                    last = now; el = now - t0
                    say('textures: %d of %d files (%.0f a second, about %d s left)' % (k, n, k / max(el, 0.1), (n - k) * el / max(k, 1)))
                    prog.set('textures', k / n, 'Converting the textures: %d of %d, %s' % (k, n, minutes((n - k) * el / max(k, 1))), force=True)
        p.stdin.close()
    except BrokenPipeError: cut = True
    rc = p.wait(); th.join(5)
    done = next((l for l in reversed(tail) if l.startswith('texprep: done')), '')
    if rc != 0 or cut:
        say('textures: texprep stopped (exit %d): %s' % (rc, (tail[-1] if tail else 'no output')))
        if any('could not be opened' in l for l in tail): say('textures: the pack is in use (is the game running?): prepared later')
        if rc == 3 and any('too old' in l for l in tail):   # (the runtime itself refuses such a processor too)
            say('textures: this processor lacks AVX2/FMA/F16C/POPCNT: nothing can be prepared')
        return False
    state = load_state(exe)   # (re-read: the shaders part may have written meanwhile)
    state['textures'] = {'identity': identity, 'date': time.strftime('%Y-%m-%d %H:%M'), 'seconds': round(time.time() - t0), 'result': done[9:]}
    save_state(exe, state)
    say('textures: ready in %.0f s (%s)' % (time.time() - t0, done[len('texprep: done: '):]))
    return True


def prepare(exe, parts, jobs, threads, say, gpu=None):
    """the parts in order, with one progress; False if one could not be done (said why). gpu: the graphics chip setting (tools/gpus.py),
    default SWR_GPU_SETTING (Game Shelf sets it for the add and the catch-up), else auto"""
    gpu = gpu or os.environ.get('SWR_GPU_SETTING') or 'auto'
    prog = Progress(exe, parts, say); ok = True
    try:
        for part in PARTS:
            if part not in parts: continue
            try: ok = (shaders(exe, jobs, say, prog) if part == 'shaders' else pipelines(exe, say, prog, gpu) if part == 'pipelines'
                       else textures(exe, threads, say, prog)) and ok
            except Exception as e:   # a part that cannot run is said and the next one still runs
                say('%s: stopped on %s: %s' % (part, type(e).__name__, e)); ok = False
    finally: prog.end()
    return ok


def main():
    ap = argparse.ArgumentParser(description='Prepare a game ahead of play: its shaders and its textures.')
    ap.add_argument('exe', help="the game's executable (<dir>/<Name>, as in games.json)")
    ap.add_argument('--parts', default=','.join(PARTS), help='comma-separated: %s (default all)' % ', '.join(PARTS))
    ap.add_argument('--jobs', type=int, default=4, help='shader translations at once (default 4)')
    ap.add_argument('--threads', type=int, default=2, help="texprep's threads (default 2, at the lowest priority: this laptop once had a thermal reset under a long all-core load)")
    ap.add_argument('--gpu', default=None,
                    help="the graphics chip setting the game is played with (tools/gpus.py; default SWR_GPU_SETTING, which Game Shelf sets, else auto)")
    a = ap.parse_args()
    exe = os.path.abspath(os.path.expanduser(a.exe))
    parts = [x for x in a.parts.split(',') if x]
    bad = [x for x in parts if x not in PARTS]
    if bad: ap.error('unknown part(s): %s' % ', '.join(bad))
    if not os.path.isfile(exe) or not os.path.isdir(gamepaths.of(exe).data): print('%s: not a built game' % exe, flush=True); return 2
    say = lambda s: print(s, flush=True)
    return 0 if prepare(exe, [p for p in PARTS if p in parts], a.jobs, a.threads, say, a.gpu) else 1


if __name__ == '__main__':
    sys.exit(main())
