#!/usr/bin/env python3
"""The graphics chips on this PC and which one a game plays on: the one place run-game, prepare_game, setup_check and Game Shelf ask
(2026-12-03, research/gpu-choice-plan.md).

What is here is asked of Vulkan itself, the way the game will see it: the runtime's --list-gpus (nvn/vk/vk_dev.c vk_list_gpus), run once
per Vulkan driver file (ICD json) with VK_DRIVER_FILES, so every chip knows the driver file it came from. Not the driver files alone:
Mesa's AMD and Intel drivers are installed on many PCs without that chip. A software renderer (llvmpipe: the processor drawing the
picture) is listed but never chosen. The answer is cached (gpus.json in the cache folder) under a key made of the driver files, their
libraries and the runtime, so a driver update asks again.

Which chip (the setting: Game Shelf's Options "gpu", run-game's second argument, prepare_game --gpu):
  auto            one chip that can run games: that one; several: the dedicated one when plugged in (or no battery: a desktop),
                  the integrated one on battery
  dedicated / integrated     that kind, else auto's answer
  vvvv:dddd       that chip (vendor:device, hex, as listed), else auto's answer (the card was changed)
  A chip not supported yet (Intel, d8) is left out of auto / dedicated / integrated whenever a supported chip is there.
  nvidia / amd / docked / handheld   the old names (2026-11): nvidia/docked = dedicated, amd/handheld = integrated

Usage:
  gpus.py list [--refresh]                   the chips, for people
  gpus.py json [--refresh] [--setting S]     {"chips": [...], "plugged", "battery", "auto": id, "chosen": id for S}  (Game Shelf)
  gpus.py env <setting> [--record <exe>]     shell lines for run-game (eval): VK_DRIVER_FILES, NXRT_VK_DEVICE, ...; --record notes the chip
                                             in <exe>_nvn/played-on.json (prepare_game prepares the chips a game was played on)
"""
import glob, hashlib, json, os, re, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gamepaths   # b45: the game's folders in either layout

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
RUNTIME = os.path.join(REPO, 'bin', 'runtime_linux_x11')
CACHE_VERSION = 1
LEGACY = {'nvidia': 'dedicated', 'docked': 'dedicated', 'amd': 'integrated', 'handheld': 'integrated'}
# when one chip shows up through two drivers (NVIDIA's own and Mesa's NVK, say): the one games are tested on wins
DRIVER_RANK = {'NVIDIA': 0, 'radv': 1, 'Intel open-source Mesa driver': 2}


def icd_dirs():
    """the Vulkan loader's search order for driver files (Linux): XDG config, /etc, XDG data, /usr/local/share, /usr/share"""
    home = os.path.expanduser('~')
    cfg = [os.environ.get('XDG_CONFIG_HOME') or os.path.join(home, '.config')] + (os.environ.get('XDG_CONFIG_DIRS') or '/etc/xdg').split(':')
    data = [os.environ.get('XDG_DATA_HOME') or os.path.join(home, '.local/share')] + (os.environ.get('XDG_DATA_DIRS') or '/usr/local/share:/usr/share').split(':')
    out = []
    for d in cfg + ['/etc'] + data + ['/usr/local/share', '/usr/share']:
        p = os.path.join(d, 'vulkan', 'icd.d')
        if d and p not in out: out.append(p)
    return out


def icd_files():
    """driver files the loader would use; VK_DRIVER_FILES / VK_ICD_FILENAMES set by the player win (as for the loader)"""
    given = os.environ.get('VK_DRIVER_FILES') or os.environ.get('VK_ICD_FILENAMES')
    if given:
        out = []
        for p in given.split(':'):
            out += sorted(glob.glob(os.path.join(p, '*.json'))) if os.path.isdir(p) else [p] if os.path.isfile(p) else []
        return out
    seen, out = set(), []
    for d in icd_dirs():
        for p in sorted(glob.glob(os.path.join(d, '*.json'))):
            n = os.path.basename(p)
            if n in seen: continue   # the loader takes the first of a name, too
            seen.add(n); out.append(p)
    return out


def _library(icd):
    try: lib = json.load(open(icd, encoding='utf-8'))['ICD']['library_path']
    except (OSError, ValueError, KeyError, TypeError): return ''
    if os.path.isabs(lib): return lib
    if '/' in lib: return os.path.normpath(os.path.join(os.path.dirname(icd), lib))
    for d in ('/usr/lib', '/usr/lib64', '/usr/lib/x86_64-linux-gnu', '/lib/x86_64-linux-gnu', '/usr/local/lib'):
        if os.path.exists(os.path.join(d, lib)): return os.path.join(d, lib)
    return lib


def _stamp(p):
    try: s = os.stat(p); return '%s:%d:%d' % (p, s.st_size, int(s.st_mtime))
    except OSError: return p + ':-'


def inventory_key(runtime=RUNTIME):
    parts = ['v%d' % CACHE_VERSION, _stamp(runtime)]
    for icd in icd_files(): parts += [_stamp(icd), _stamp(_library(icd))]
    for m in ('/sys/module/nvidia/version', '/sys/module/amdgpu/version'):   # kernel driver updates (the user-space side usually moves too)
        try: parts.append(open(m).read().strip())
        except OSError: pass
    return hashlib.sha256('\n'.join(parts).encode()).hexdigest()[:16]


def cache_path():
    import swrpaths   # the cache folder: ~/.cache/gameshelf-recomp, or System/Cache in a one-folder install (b45)
    return os.path.join(swrpaths.CACHE, 'gpus.json')


def _ask(runtime, icd):
    """the chips one driver file gives: --list-gpus with only that driver; [] when it has none here (a 32-bit file, no such chip)"""
    env = dict(os.environ); env.pop('VK_ICD_FILENAMES', None); env['VK_DRIVER_FILES'] = icd
    env.pop('NXRT_VK_DEVICE', None)
    try:
        r = subprocess.run([runtime, '--list-gpus'], env=env, capture_output=True, text=True, timeout=30)
    except (OSError, subprocess.TimeoutExpired) as e:
        return [], '%s: %s' % (os.path.basename(icd), e)
    chips = []
    for line in r.stdout.splitlines():
        try: d = json.loads(line)
        except ValueError: continue
        if 'index' in d: d['icd'] = icd; chips.append(d)
    return chips, '' if r.returncode == 0 else '%s: exit %d' % (os.path.basename(icd), r.returncode)


def knows_list(runtime):
    import mmap
    try:
        with open(runtime, 'rb') as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as m: return m.find(b'--list-gpus\0') >= 0
    except (OSError, ValueError): return False


def inventory(refresh=False, runtime=RUNTIME):
    """{"key", "date", "chips": [...], "problems": [...]}: every chip, usable or not, one entry per chip"""
    key = inventory_key(runtime)
    p = cache_path()
    if not refresh:
        try:
            c = json.load(open(p, encoding='utf-8'))
            if c.get('key') == key: return c
        except (OSError, ValueError): pass
    if not os.access(runtime, os.X_OK):
        return {'key': '', 'date': '', 'chips': [], 'problems': ['the game runtime is missing: %s' % runtime]}
    if not knows_list(runtime):   # a runtime from before 2026-12-03 would start as a game instead
        return {'key': '', 'date': '', 'chips': [], 'problems': ['the game runtime is too old to list the graphics chips: %s' % runtime]}
    chips, problems = [], []
    for icd in icd_files():
        got, why = _ask(runtime, icd)
        chips += got
        if why and not got: problems.append(why)
    # one entry per chip: the same chip through two drivers keeps the better-known driver
    best = {}
    for c in chips:
        k = c.get('deviceUUID') if c.get('deviceUUID', '0' * 32).strip('0') else c['id'] + c['name']
        rank = (not c.get('usable'), DRIVER_RANK.get(c.get('driver'), 9))
        if k not in best or rank < best[k][0]: best[k] = (rank, c)
    chips = [c for _, c in sorted(best.values(), key=lambda rc: (rc[0][0], {'discrete': 0, 'integrated': 1}.get(rc[1]['type'], 2), rc[1]['name']))]
    out = {'key': key, 'date': time.strftime('%Y-%m-%d %H:%M'), 'chips': chips, 'problems': problems}
    try:
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p + '.tmp', 'w', encoding='utf-8') as f: json.dump(out, f, indent=1)
        os.replace(p + '.tmp', p)
    except OSError: pass
    return out


def power():
    """(plugged in, has a battery); a PC without a battery counts as plugged in"""
    plugged = battery = False
    for ps in glob.glob('/sys/class/power_supply/*'):
        try: t = open(os.path.join(ps, 'type')).read().strip()
        except OSError: continue
        if t == 'Battery':
            try: battery = battery or open(os.path.join(ps, 'scope')).read().strip() != 'Device'   # a mouse's battery is not the PC's
            except OSError: battery = True
        elif t in ('Mains', 'USB'):
            try: plugged = plugged or open(os.path.join(ps, 'online')).read().strip() == '1'
            except OSError: pass
    return plugged or not battery, battery


def usable(inv): return [c for c in inv['chips'] if c.get('usable')]


# d8 (2026-12-11): chips that can run Vulkan but are not supported yet. Intel (a20, research/a6/intel): its shader compiler needs over 6 GB
# for each of Ocarina's two biggest compute shaders (4 at once reached 23.5 GB), so a game can take a laptop's memory. Such a chip is never
# picked by auto / dedicated / integrated while a supported one is there; only a player's explicit choice of it, or a PC with no other
# chip, plays on it (the setup check and Options say it is not supported yet).
UNSUPPORTED = {'Intel': 'Intel graphics is not supported yet: games can run out of memory while preparing their graphics'}


def supported(c): return c.get('vendor') not in UNSUPPORTED


def unsupported_why(c): return UNSUPPORTED.get(c.get('vendor'), '')


def kind(c): return 'dedicated' if c['type'] == 'discrete' else 'integrated' if c['type'] == 'integrated' else 'other'


def choose(setting, inv=None, plugged=None):
    """the chip a game plays on for this setting (a chip dict), or None when none can run games"""
    inv = inv or inventory()
    ok = usable(inv)
    if not ok: return None
    if plugged is None: plugged = power()[0]
    s = (setting or 'auto').strip().lower()
    s = LEGACY.get(s, s)
    if re.fullmatch(r'[0-9a-f]{4}:[0-9a-f]{4}', s):
        for c in ok:
            if c['id'] == s: return c
        s = 'auto'
    ok = [c for c in ok if supported(c)] or ok   # d8: an unsupported chip only when it is the only kind here
    by = lambda k: sorted([c for c in ok if kind(c) == k], key=lambda c: -c.get('memoryMB', 0))
    ded, integ = by('dedicated'), by('integrated')
    if s == 'dedicated' and ded: return ded[0]
    if s == 'integrated' and integ: return integ[0]
    if len(ok) == 1: return ok[0]
    if plugged: return (ded or integ or ok)[0]
    return (integ or ded or ok)[0]


def env_for(c):
    """what run-game and prepare_game set so the runtime makes its device on this chip, with only its driver loaded"""
    # NXRT_VK_DEVICE by the chip's full Vulkan name, not vendor:device: every runtime matches names (part of the name; with only this chip's
    # driver loaded it is this chip), and a game's own runtime copy can be older than the vendor:device form until its next launch swaps it
    e = {'VK_DRIVER_FILES': c['icd'], 'NXRT_VK_DEVICE': c['name'], 'SWR_GPU_ID': c['id'], 'SWR_GPU_NAME': c['name'], 'SWR_GPU_KIND': kind(c)}
    if c['vendor'] != 'NVIDIA':
        # the session may set __GLX_VENDOR_LIBRARY_NAME=nvidia: the window's GLX visual (backend_x11.c) would then wake the NVIDIA card
        # while the game renders on this one (2026-11-28)
        e['__GLX_VENDOR_LIBRARY_NAME'] = 'mesa'
    if c['vendor'] == 'AMD':
        e['NXRT_VK_HOST_MB'] = os.environ.get('NXRT_VK_HOST_MB', '4096')   # RADV's host-visible heap: the default quarter blacked out a scene
    return e


def cache_file(exe, c): return os.path.join(gamepaths.of(exe).pipelines, 'pipelines-%s.bin' % c['id'].replace(':', '-'))


def cache_current(exe, c):
    """the game's pipeline cache for this chip was made by this driver (the runtime drops it otherwise)"""
    try:
        with open(cache_file(exe, c), 'rb') as f: h = f.read(32)
    except OSError: return False
    return len(h) == 32 and h[16:32].hex() == c.get('pipelineCacheUUID')


def played_on(exe):
    try: return json.load(open(gamepaths.of(exe).played_on, encoding='utf-8'))
    except (OSError, ValueError): return {}


def record(exe, c):
    p = gamepaths.of(exe).played_on
    d = played_on(exe); d[c['id']] = {'name': c['name'], 'last': time.strftime('%Y-%m-%d %H:%M')}
    try:
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p + '.tmp', 'w', encoding='utf-8') as f: json.dump(d, f, indent=1)
        os.replace(p + '.tmp', p)
    except OSError: pass


def short(c):
    """the chip's name without the driver's bracketed part ("AMD Radeon 890M (RADV STRIX1)" -> "AMD Radeon 890M")"""
    return re.sub(r'\s*\(.*?\)', '', c['name']).strip() or c['name']


def describe(c):
    mem = ' %d GB' % round(c['memoryMB'] / 1024) if c.get('memoryMB', 0) >= 1024 and c['type'] == 'discrete' else ''
    return '%s (%s%s, %s %s)' % (c['name'], kind(c), mem, c.get('driver') or c['vendor'], c.get('driverVersion', ''))


def _sh(v): return "'" + str(v).replace("'", "'\\''") + "'"


def main(argv):
    if not argv or argv[0] in ('-h', '--help'): print(__doc__); return 0
    cmd, rest = argv[0], argv[1:]
    refresh = '--refresh' in rest
    if cmd == 'list':
        inv = inventory(refresh)
        plugged, battery = power()
        for c in inv['chips']:
            print(('  ' if c.get('usable') else '- ') + describe(c) + ('' if c.get('usable') else '  [not for games: %s]' % c.get('why'))
                  + ('  [%s]' % unsupported_why(c) if c.get('usable') and not supported(c) else ''))
        for p in inv['problems']: print('  (%s)' % p)
        a = choose('auto', inv, plugged)
        print('auto: %s (%s)' % (a['name'] if a else 'none: no graphics chip that can run games', 'plugged in' if plugged else 'on battery'))
        return 0 if a else 1
    if cmd == 'json':
        inv = inventory(refresh)
        plugged, battery = power()
        a = choose('auto', inv, plugged)
        setting = rest[rest.index('--setting') + 1] if '--setting' in rest and rest.index('--setting') + 1 < len(rest) else 'auto'
        ch = choose(setting, inv, plugged)
        print(json.dumps({'chips': [dict(c, kind=kind(c), short=short(c), label=describe(c), supported=supported(c), unsupportedWhy=unsupported_why(c))
                                    for c in inv['chips']], 'problems': inv['problems'],
                          'plugged': plugged, 'battery': battery, 'auto': a['id'] if a else '', 'autoName': short(a) if a else '',
                          'setting': setting, 'chosen': ch['id'] if ch else ''}))
        return 0
    if cmd == 'env':
        setting = rest[0] if rest and not rest[0].startswith('--') else 'auto'
        inv = inventory(refresh)
        c = choose(setting, inv)
        if not c:
            print('echo %s >&2' % _sh('gpus: no graphics chip that can run games was found (%s)' % ('; '.join(inv['problems']) or 'only a software renderer or none')))
            return 1
        if '--record' in rest:
            i = rest.index('--record')
            if i + 1 < len(rest): record(rest[i + 1], c)
        for k, v in env_for(c).items(): print('export %s=%s' % (k, _sh(v)))
        return 0
    print(__doc__); return 2


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
