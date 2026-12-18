#!/usr/bin/env python3
"""setup_check: what this PC has and lacks for playing and adding games (2026-12-02). Read-only: it looks, runs nothing that
changes anything, downloads nothing. For the first-run screen in Game Shelf and for people at a terminal.

    setup_check.py            a readable list; exit 0 = everything needed to PLAY is there, 1 = something is missing
    setup_check.py --json     the same as JSON: {"ok": bool, "glibc": "2.44", "checks": [{id, title, state, detail, fix, for}]}

Installing (2026-12-02): this tool never installs. Where the system's own package manager is known (apt, pacman, dnf,
zypper; not on read-only systems such as SteamOS or Fedora Atomic), a check that can be fixed by installing gets
"packages": [names from the fixed table below] and its fix names the exact command; "installer" at the top gives the
command's start ({"manager", "pkexec", "argv"}, or {"manager": "", "why": ...}). Game Shelf asks the person first, then
runs pkexec <argv> <packages>: only after a yes, only these names, only from their distribution.
SWR_SETUP_PRETEND_MISSING=id,id (testing): those checks report missing.

state: ok | missing (needed, not there) | warn (there but with a problem, or a nice-to-have missing) | info
for:   play (needed to run the games on the shelf) | add (needed to add a game) | add-nsp (only for .nsp/.xci packages)
Every lookup is the one the tools themselves use (swrpaths, nsp, switchrecomp.find_cc, s2r_paths, nxs_front), so this can't
disagree with what actually runs. Firmware is not asked for: the runtime has stand-ins for its fonts and system data."""
import json, os, re, shutil, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
for p in (HERE, REPO, os.path.join(HERE, 'nxshader')):
    if p not in sys.path: sys.path.insert(0, p)
import swrpaths

NEED_PY = (3, 14)
VENDORS = {'0x10de': 'NVIDIA', '0x1002': 'AMD', '0x8086': 'Intel'}
# the Vulkan driver file each vendor's card is used through (Mesa RADV / AMDVLK, Mesa ANV, NVIDIA's own)
ICDS = {'0x10de': ('nvidia_icd.json',), '0x1002': ('radeon_icd.json', 'amd_icd64.json', 'amd_icd.json'),
        '0x8086': ('intel_icd.json', 'intel_hasvk_icd.json')}
ICD_DIRS = ('/usr/share/vulkan/icd.d', '/etc/vulkan/icd.d', '/usr/local/share/vulkan/icd.d')
RUNTIME = os.path.join(REPO, 'bin', 'runtime_linux_x11')

# What to install for each fixable need, per package manager. Fixed names only: nothing from outside this table is ever
# installed. NVIDIA's driver is not here: it depends on the card and the kernel; the fix says how instead.
PACKAGES = {
    'spirv-tools':  {'apt': ['spirv-tools'], 'pacman': ['spirv-tools'], 'dnf': ['spirv-tools'], 'zypper': ['spirv-tools']},
    'compiler':     {'apt': ['gcc', 'g++'], 'pacman': ['gcc'], 'dnf': ['gcc', 'gcc-c++'], 'zypper': ['gcc', 'gcc-c++']},
    'sdl2':         {'apt': ['libsdl2-2.0-0'], 'pacman': ['sdl2-compat'], 'dnf': ['SDL2'], 'zypper': ['libSDL2-2_0-0']},
    'loader':       {'apt': ['libvulkan1'], 'pacman': ['vulkan-icd-loader'], 'dnf': ['vulkan-loader'], 'zypper': ['libvulkan1']},
    'vulkan-amd':   {'apt': ['mesa-vulkan-drivers'], 'pacman': ['vulkan-radeon'], 'dnf': ['mesa-vulkan-drivers'], 'zypper': ['libvulkan_radeon']},
    'vulkan-intel': {'apt': ['mesa-vulkan-drivers'], 'pacman': ['vulkan-intel'], 'dnf': ['mesa-vulkan-drivers'], 'zypper': ['libvulkan_intel']},
    'zenity':       {'apt': ['zenity'], 'pacman': ['zenity'], 'dnf': ['zenity'], 'zypper': ['zenity']},
    'notify-send':  {'apt': ['libnotify-bin'], 'pacman': ['libnotify'], 'dnf': ['libnotify'], 'zypper': ['libnotify-tools']},
}
MANAGERS = {   # manager: (program, the install command before the package names, what the person would type)
    'apt':    ('apt-get', ['install', '-y'], 'sudo apt-get install'),
    'pacman': ('pacman', ['-S', '--needed', '--noconfirm'], 'sudo pacman -S --needed'),
    'dnf':    ('dnf', ['install', '-y'], 'sudo dnf install'),
    'zypper': ('zypper', ['--non-interactive', 'install'], 'sudo zypper install'),
}
OS_RELEASE = '/etc/os-release'


def os_release(path=None):
    out = {}
    try:
        with open(path or OS_RELEASE, encoding='utf-8', errors='replace') as f:
            for line in f:
                k, _, v = line.strip().partition('=')
                if k: out[k] = v.strip().strip('"\'')
    except OSError: pass
    return out


def installer(rel=None, which=shutil.which, exists=os.path.exists):
    """the package manager: {"manager", "pkexec", "argv"} (Game Shelf can offer to install), {"manager", "pkexec": "", "why"}
    (known, so the fixes name the exact command, but nothing to ask for the password with), or {"manager": "", "why"}"""
    rel = os_release() if rel is None else rel
    ids = [rel.get('ID', '')] + rel.get('ID_LIKE', '').split()
    if 'steamos' in ids or exists('/run/ostree-booted') or 'nixos' in ids:
        return {'manager': '', 'why': 'this system is read-only (%s): install what is missing the way your system does it' % (rel.get('NAME') or ids[0] or 'unknown')}
    want = next((m for i in ids for m, names in (('apt', ('debian', 'ubuntu')), ('pacman', ('arch',)), ('dnf', ('fedora', 'rhel')),
                                                  ('zypper', ('suse', 'opensuse'))) if i in names or i.startswith(names)), '')
    if not want:
        return {'manager': '', 'why': 'unknown system (%s)' % (rel.get('NAME') or 'no /etc/os-release')}
    prog, args, _ = MANAGERS[want]
    exe, pk = which(prog), which('pkexec')
    if not exe: return {'manager': '', 'why': '%s was not found' % prog}
    if not pk: return {'manager': want, 'pkexec': '', 'argv': [], 'display': MANAGERS[want][2], 'why': 'pkexec was not found (it asks for your password to install)'}
    return {'manager': want, 'pkexec': pk, 'argv': [exe] + args, 'display': MANAGERS[want][2]}


def needs_for(c, cards):
    """the PACKAGES keys that would fix check c (empty: installing won't fix it)"""
    if c['state'] not in ('missing', 'warn'): return []
    if c['id'] == 'spirv': return ['spirv-tools']
    if c['id'] == 'compiler': return ['compiler']
    if c['id'] == 'vulkan': return ['loader']
    if c['id'] == 'sdl': return ['sdl2']
    if c['id'] == 'extras': return [n for n in ('zenity', 'notify-send') if n in c['detail']]
    if c['id'] == 'gpu':
        if c['state'] == 'warn':   # some chip runs games already: only the supported ones lacking a driver (d8: not Intel's beside them)
            cards = [x for x in cards if x['vendor'] != 'Intel']
        return [k for k in dict.fromkeys({'AMD': 'vulkan-amd', 'Intel': 'vulkan-intel'}.get(x['vendor'], '') for x in cards if not x['vulkan']) if k]
    return []


def check(id, title, state, detail='', fix='', need='play'):
    return {'id': id, 'title': title, 'state': state, 'detail': detail, 'fix': fix, 'for': need}


def glibc():
    try: return os.confstr('CS_GNU_LIBC_VERSION').split()[-1]
    except (ValueError, OSError, AttributeError, IndexError): return ''


def ver(s):
    return tuple(int(x) for x in re.findall(r'\d+', s)[:3])


def glibc_needed(path):
    """the newest GLIBC_x.y symbol version an ELF file asks for (its version strings), or '' (2026-12-02: built on a new
    distribution, a binary can need a glibc older systems lack; see checklist a8)"""
    try:
        with open(path, 'rb') as f: data = f.read()
    except OSError: return ''
    found = {m.decode() for m in re.findall(rb'GLIBC_(\d+\.\d+(?:\.\d+)?)\x00', data)}
    return max(found, key=ver) if found else ''


def c_python():
    v = sys.version_info
    if (v.major, v.minor) < NEED_PY:
        return check('python', 'Python', 'missing', 'Python %d.%d is too old (%s)' % (v.major, v.minor, sys.executable),
                     'Put a portable Python 3.14 in %s, or set SWR_PYTHON in %s' % (os.path.join(REPO, 'python'), swrpaths.CONFIG))
    where = 'bundled' if os.path.realpath(sys.executable).startswith(os.path.realpath(os.path.join(REPO, 'python')) + os.sep) else 'from this PC'
    return check('python', 'Python', 'ok', 'Python %d.%d.%d, %s' % (v.major, v.minor, v.micro, where))


def c_games_folder():
    g = swrpaths.GAMES
    if not os.path.isdir(g):
        # not there yet (a new PC): fine if it can be made, Add Game makes it. Was "missing" in red, so a new PC never read as
        # ready to add games (2026-12-02)
        up = g
        while up and not os.path.isdir(up):
            nxt = os.path.dirname(up)
            if nxt == up: break
            up = nxt
        if os.path.exists(g) or not os.path.isdir(up) or not os.access(up, os.W_OK | os.X_OK):
            return check('games', 'Games folder', 'missing', '%s cannot be made here' % g, 'Choose a folder you own', 'add')
        free = shutil.disk_usage(up).free / 2**30
        if free < 20:
            return check('games', 'Games folder', 'warn', '%s (made with the first game), %.0f GB free' % (g, free), 'Adding a game needs about 15 GB free', 'add')
        return check('games', 'Games folder', 'ok', '%s (made with the first game), %.0f GB free' % (g, free), need='add')
    if not os.access(g, os.W_OK | os.X_OK):
        return check('games', 'Games folder', 'missing', '%s cannot be written to' % g, 'Choose a folder you own', 'add')
    free = shutil.disk_usage(g).free / 2**30
    if free < 20:   # one game's build, shader cache and work files: about 5 to 15 GB
        return check('games', 'Games folder', 'warn', '%s, %.0f GB free' % (g, free), 'Adding a game needs about 15 GB free', 'add')
    return check('games', 'Games folder', 'ok', '%s, %.0f GB free' % (g, free), need='add')


def c_compiler():
    try:
        import switchrecomp
        cc = switchrecomp.find_cc()
    except Exception as e:   # noqa: BLE001 (a broken checkout must still give a report)
        return check('compiler', 'C compiler', 'warn', 'could not look: %s' % e, need='add')
    if not cc:
        return check('compiler', 'C compiler', 'missing', 'no gcc, clang or tcc',
                     'Install your distribution\'s gcc (for example: sudo apt install gcc, sudo pacman -S gcc, sudo dnf install gcc)', 'add')
    return check('compiler', 'C compiler', 'ok', cc, need='add')


def c_spirv():
    import s2r_paths
    opt, val = s2r_paths.spirv_tool('spirv-opt'), s2r_paths.spirv_tool('spirv-val')
    if not opt:
        return check('spirv', 'SPIRV-Tools', 'missing', 'spirv-opt not found: vertex shaders cannot be translated, so most of the picture would be missing',
                     'Install SPIRV-Tools (for example: sudo apt install spirv-tools, sudo pacman -S spirv-tools)')
    return check('spirv', 'SPIRV-Tools', 'ok', opt + ('' if val else ' (spirv-val missing: only used for checking)'))


def c_translator():
    import nxs_front
    exe = nxs_front.native_exe(os.path.join(HERE, 'nxshader', 'xlate_bin'))
    if not exe:
        return check('translator', 'Shader translator', 'missing', 'its program (tools/nxshader/xlate_bin/dmsh_xlate) is missing or can\'t be run',
                     'A part of Game Shelf is missing or broken: download Game Shelf again')
    try:
        r = subprocess.run([exe, '--source-sha'], capture_output=True, text=True, timeout=30)
        out = (r.stdout + r.stderr).strip()
    except (OSError, subprocess.TimeoutExpired) as e:
        return check('translator', 'Shader translator', 'missing', 'it does not start: %s' % e, 'A part of Game Shelf is missing or broken: download Game Shelf again')
    if r.returncode != 0:
        return check('translator', 'Shader translator', 'missing', 'it does not start: %s' % out.splitlines()[-1][:300] if out else 'exit %d' % r.returncode,
                     'A part of Game Shelf is missing or broken: download Game Shelf again')
    return check('translator', 'Shader translator', 'ok', 'runs (source %s)' % out.split()[-1][:16])


def c_runtime(libc):
    if not os.path.isfile(RUNTIME):
        return check('runtime', 'Game runtime', 'missing', 'its program (bin/runtime_linux_x11) is missing', 'A part of Game Shelf is missing or broken: download Game Shelf again')
    need = glibc_needed(RUNTIME)
    if need and libc and ver(libc) < ver(need):
        return check('runtime', 'Game runtime', 'missing', 'it needs glibc %s; this system has %s' % (need, libc),
                     'This build is too new for your Linux version: update the system, or use a build made for older versions')
    return check('runtime', 'Game runtime', 'ok', 'needs glibc %s, this system has %s' % (need or '?', libc or '?'))


# The processor (checklist a9, 2026-12-03): parts of the runtime are built for x86-64-v3 (DESIGN D6). The runtime refuses
# with the same words at start (runtime/entry.c); SWR_CPU_PRETEND_MISSING=avx2,fma pretends here too
CPU_NEEDS = (('avx2', 'AVX2'), ('fma', 'FMA'), ('f16c', 'F16C'), ('popcnt', 'POPCNT'))
CPU_FIX = ('The games need a newer processor: Intel Core from 2013 ("Haswell") on, or AMD from 2015 on. '
           'Many Pentium and Celeron chips lack these too. Nothing can be installed to fix this.')


def c_processor(path='/proc/cpuinfo'):
    flags, model = set(), ''
    with open(path, encoding='utf-8', errors='replace') as f:
        for line in f:
            k, _, v = line.partition(':')
            k = k.strip()
            if k == 'flags' and not flags: flags = set(v.split())
            elif k == 'model name' and not model: model = ' '.join(v.split())
            if flags and model: break
    pretend = [x for x in os.environ.get('SWR_CPU_PRETEND_MISSING', '').split(',') if x]
    missing = [shown for flag, shown in CPU_NEEDS if flag not in flags or flag in pretend]
    name = model or 'this processor'
    if missing:
        return check('processor', 'Processor', 'missing', '%s lacks %s' % (name, ', '.join(missing)), CPU_FIX)
    return check('processor', 'Processor', 'ok', '%s (%s)' % (name, ', '.join(shown for _, shown in CPU_NEEDS)))


def gpus():
    """the graphics cards (PCI display devices under /sys/class/drm) and whether a Vulkan driver for each is installed"""
    out, seen = [], set()
    base = '/sys/class/drm'
    try: names = sorted(n for n in os.listdir(base) if re.fullmatch(r'card\d+', n))
    except OSError: names = []
    icds = set()
    for d in ICD_DIRS:
        try: icds |= set(os.listdir(d))
        except OSError: pass
    for n in names:
        dev = os.path.join(base, n, 'device')
        try:
            with open(os.path.join(dev, 'vendor')) as f: vendor = f.read().strip()
            real = os.path.realpath(dev)
        except OSError: continue
        if real in seen: continue
        seen.add(real)
        try: driver = os.path.basename(os.readlink(os.path.join(dev, 'driver')))
        except OSError: driver = ''
        try:
            with open(os.path.join(dev, 'boot_vga')) as f: boot = f.read().strip() == '1'
        except OSError: boot = False
        icd = next((i for i in ICDS.get(vendor, ()) if i in icds), '')
        out.append({'card': n, 'vendor': VENDORS.get(vendor, vendor), 'driver': driver, 'vulkan': icd, 'display': boot})
    return out


def c_vulkan():
    """the Vulkan loader (libvulkan.so.1): every game draws through it, whichever card"""
    import ctypes.util
    if ctypes.util.find_library('vulkan'): return check('vulkan', 'Vulkan', 'ok', 'libvulkan.so.1')
    return check('vulkan', 'Vulkan', 'missing', 'the Vulkan library (libvulkan.so.1) is not installed', 'Install your distribution\'s Vulkan loader')


def c_gpus(inv=None):
    """the chips a game can run on, as Vulkan itself answers (tools/gpus.py: what run-game and the preparing use), with the PCI devices
    beside it for a driver that is not installed (then the install button offers it)"""
    cards = gpus()
    import gpus as gpus_mod
    if inv is None:
        try: inv = gpus_mod.inventory()
        except Exception as e:   # noqa: BLE001: the PCI view still says something
            inv = {'chips': [], 'problems': ['%s: %s' % (type(e).__name__, e)]}
    ok = gpus_mod.usable(inv)
    lacking = [c for c in cards if not c['vulkan']]
    if ok:
        lacking = [c for c in lacking if c['vendor'] not in gpus_mod.UNSUPPORTED]   # d8: no driver to install for a chip games would not use
        text = ', '.join('%s (%s)' % (gpus_mod.short(c), gpus_mod.kind(c)) for c in ok)
        if lacking:
            return check('gpu', 'Graphics chip', 'warn', text + '; the %s chip has no Vulkan driver' % lacking[0]['vendor'],
                         'Games use the chips above; install the driver to use the %s one too' % lacking[0]['vendor'])
        return check('gpu', 'Graphics chip', 'ok', text)
    if lacking or not cards:
        what = '; '.join('%s (%s)' % (c['vendor'], c['driver'] or 'no driver') for c in cards) or 'no graphics chip was found'
        return check('gpu', 'Graphics chip', 'missing', what + ': no Vulkan driver',
                     'Install the Vulkan driver for your chip (Mesa\'s for AMD and Intel; for NVIDIA, your distribution\'s NVIDIA driver)')
    why = '; '.join('%s: %s' % (gpus_mod.short(c), c.get('why') or 'not usable') for c in inv['chips'] if c.get('type') != 'cpu')
    return check('gpu', 'Graphics chip', 'missing', 'no graphics chip that can run games' + (' (%s)' % why if why else ''),
                 'The games need a graphics chip with Vulkan 1.3 (most from 2016 on) and an up-to-date driver for it')


MESH_STAGES = ('ms', 'ts')


def mesh_games(shelf=None):
    """[(title, mesh + task shaders)] of the shelf games that draw with mesh shaders, from each game's shader preparation summary
    (<exe>_nvn/cache/prebuild.json: key -> stage; 2026-12-04 it matched every game's cache exactly). A game not prepared yet is left out"""
    try:
        with open(shelf or swrpaths.SHELF, encoding='utf-8') as f: games = json.load(f).get('games', [])
    except (OSError, ValueError): return []
    out = []
    for g in games:
        exe = os.path.expanduser(g.get('exe', ''))
        try:
            import gamepaths
            with open(os.path.join(gamepaths.of(exe).shaders, 'prebuild.json'), encoding='utf-8') as f: keys = json.load(f).get('keys', {})
        except (OSError, ValueError): continue
        n = sum(1 for st in keys.values() if st in MESH_STAGES)
        if n: out.append((g.get('title') or os.path.basename(exe), n))
    return sorted(out, key=lambda t: -t[1])


def c_mesh(inv=None, games=None):
    """a6 (2026-12-04): a chip without mesh shaders skips the draws that use them (Ocarina's forest has no leaves or grass); say so
    before play instead of a silent hole. "mesh" comes from the runtime's --list-gpus (a runtime from before says nothing: no row)"""
    import gpus as gpus_mod
    if inv is None: inv = gpus_mod.inventory()
    chips = gpus_mod.usable(inv)
    chips = [c for c in chips if gpus_mod.supported(c)] or chips   # d8: a chip games never use on their own (Intel beside another) is not in question
    if not chips or any('mesh' not in c for c in chips): return None
    lacking = [c for c in chips if not c['mesh']]
    if not lacking: return check('mesh', 'Mesh shaders', 'ok', 'every graphics chip here draws all of a game\'s scenery')
    games = mesh_games() if games is None else games
    names = ', '.join(gpus_mod.short(c) for c in lacking)
    if not games:
        return check('mesh', 'Mesh shaders', 'info', '%s has no mesh shaders; no game on the shelf needs them' % names)
    listed = '; '.join('%s (%d shader%s)' % (t, n, '' if n == 1 else 's') for t, n in games)
    have = [c for c in chips if c['mesh']]
    fix = ('Play these on the %s (Options, Graphics chip): it draws them whole' % gpus_mod.short(have[0]) if have else
           'Those parts need a chip with mesh shaders: NVIDIA RTX 20 / GTX 16 or newer, or AMD Radeon RX 6000 or newer')
    return check('mesh', 'Mesh shaders', 'warn', '%s has no mesh shaders: parts of the scenery (leaves, grass, effects) are not drawn in %s'
                 % (names, listed), fix)


def c_support(inv=None):
    """d8 (2026-12-11): a chip that runs Vulkan but is not supported yet (Intel, tools/gpus.py UNSUPPORTED; a20). Beside a supported chip:
    a note that games never use it on their own. The only kind here: a plain warning before play, since a game can take the PC's memory
    while it prepares its graphics (Ocarina's two biggest compute shaders need over 6 GB each in Intel's compiler)."""
    import gpus as gpus_mod
    if inv is None: inv = gpus_mod.inventory()
    chips = gpus_mod.usable(inv)
    bad = [c for c in chips if not gpus_mod.supported(c)]
    if not bad: return None
    names = ', '.join(dict.fromkeys(gpus_mod.short(c) for c in bad))
    good = [c for c in chips if gpus_mod.supported(c)]
    if good:
        return check('support', 'Unsupported graphics chip', 'info',
                     'Intel graphics (%s) is not supported yet, so games do not use it on their own; they play on the %s' % (names, gpus_mod.short(gpus_mod.choose('auto', inv) or good[0])))
    return check('support', 'Graphics chip support', 'warn',
                 'Intel graphics (%s) is not supported yet. Games may run very slowly, draw wrongly, or use so much memory while preparing '
                 'their graphics that the PC stops responding (Ocarina of Time especially)' % names,
                 'Play on an NVIDIA or AMD graphics chip. Save often and keep other programs closed if you try a game here')


def c_keys():
    import nsp
    try: path = nsp._keys_path()
    except Exception:   # noqa: BLE001 (nsp.Error: not installed)
        return check('keys', 'Console keys (prod.keys)', 'info', 'not installed: only needed for .nsp packages (.nup needs none)',
                     'Dumped from your own console; put it at %s or set SWR_PROD_KEYS' % os.path.join(REPO, 'keys', 'prod.keys'), 'add-nsp')
    return check('keys', 'Console keys (prod.keys)', 'ok', path, need='add-nsp')


def c_hactool():
    import nsp
    try: path = nsp._hactool_path()
    except Exception:   # noqa: BLE001
        return check('hactool', 'hactool', 'info', 'not installed: only needed for .nsp packages', 'Install hactool, or set SWR_HACTOOL', 'add-nsp')
    return check('hactool', 'hactool', 'ok', path, need='add-nsp')


def c_commands():
    """outside programs run-game and Game Shelf use: systemd-run (the memory cap) is needed; the others make it nicer"""
    out = []
    if not shutil.which('systemd-run'):
        out.append(check('systemd', 'systemd-run', 'missing', 'not found: games are started inside a memory limit with it',
                         'The games need a Linux with systemd (most desktop distributions)'))
    nice = [n for n in ('zenity', 'notify-send') if not shutil.which(n)]
    if nice:
        out.append(check('extras', 'Desktop helpers', 'warn', 'missing: %s' % ', '.join(nice),
                         'zenity shows the name box some games ask for; notify-send shows messages. Install them from your distribution'))
    return out

def c_sdl():
    """SDL2 from the system: a game opens it by name for its sound and for controllers (runtime/audio.c, backend_x11.c: the
    same two names, tried the same way). Game Shelf's own copy is beside the launcher and a game does not see it. Without
    it a game runs silent and with the keyboard only, and says so in its log alone (2026-12-18)."""
    import ctypes
    for n in ('libSDL2-2.0.so.0', 'libSDL2.so'):
        try: ctypes.CDLL(n, mode=ctypes.RTLD_LOCAL); return check('sdl', 'Sound and controllers', 'ok', n)
        except OSError: pass
    return check('sdl', 'Sound and controllers', 'missing', 'the SDL2 library (libSDL2-2.0.so.0) is not installed: games would have no sound and no controllers',
                 'Install your distribution\'s SDL2')


def run():
    libc = glibc()
    out = []
    for f in (c_processor, c_python, c_vulkan, c_sdl, c_gpus, c_support, c_mesh, lambda: c_runtime(libc), c_translator, c_spirv, c_games_folder, c_compiler, c_keys, c_hactool):
        try:
            c = f()
            if c: out.append(c)
        except Exception as e:   # noqa: BLE001: one check that breaks must not hide the others
            out.append(check(getattr(f, '__name__', 'check').replace('c_', ''), getattr(f, '__name__', 'check'), 'warn', 'the check itself failed: %s: %s' % (type(e).__name__, e)))
    out += c_commands()
    for pid in [x for x in os.environ.get('SWR_SETUP_PRETEND_MISSING', '').split(',') if x]:   # testing the install flow
        if pid == 'extras' and not any(c['id'] == 'extras' for c in out):
            out.append(check('extras', 'Desktop helpers', 'warn', 'missing: zenity, notify-send', 'Install them from your distribution'))
        for c in out:
            if c['id'] == pid and c['state'] in ('ok', 'warn', 'info'):
                c['state'] = 'missing' if c['id'] != 'extras' else 'warn'; c['detail'] = '(pretend, SWR_SETUP_PRETEND_MISSING) ' + c['detail']
                if c['id'] == 'extras' and 'zenity' not in c['detail']: c['detail'] += ': zenity, notify-send'
    inst = installer()
    try: cards = gpus()
    except OSError: cards = []
    for c in out:
        keys = needs_for(c, cards)
        pkgs = list(dict.fromkeys(p for k in keys for p in PACKAGES[k].get(inst['manager'], []))) if inst['manager'] else []
        if pkgs:
            c['packages'] = pkgs
            c['fix'] = 'Install it: %s %s' % (MANAGERS[inst['manager']][2], ' '.join(pkgs))
    ok = not any(c['state'] == 'missing' and c['for'] == 'play' for c in out)
    return {'ok': ok, 'can_add': ok and not any(c['state'] == 'missing' and c['for'] == 'add' for c in out), 'glibc': libc,
            'installer': inst, 'checks': out}


def main():
    r = run()
    if '--json' in sys.argv[1:]:
        print(json.dumps(r, indent=1))
    else:
        mark = {'ok': 'ok  ', 'missing': 'NO  ', 'warn': 'warn', 'info': '--  '}
        for c in r['checks']:
            print('%s %-26s %s' % (mark[c['state']], c['title'], c['detail']))
            if c['state'] != 'ok' and c['fix']: print('     %-26s -> %s' % ('', c['fix']))
        print('\nready to play: %s; ready to add games: %s' % ('yes' if r['ok'] else 'NO', 'yes' if r['can_add'] else 'NO'))
    return 0 if r['ok'] else 1


if __name__ == '__main__':
    sys.exit(main())
