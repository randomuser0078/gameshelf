#!/usr/bin/env python3
"""report: the outside half of a report (runtime/report.c writes screen.png, audio.wav, threads.txt and report.txt, then runs this).

    report.py <report folder>                         after the runtime's part (SWR_REPORT_CMD, set by run-game)
    report.py --crash <dir/Name> --rc N --since T     a game that ended with an error (run-game): a folder of its own
    report.py --diagnostics <dir/Name> [--since T]    plain text to paste into a bug report (Game Shelf's Copy diagnostics,
                                                      b17): the newest report of that game since T (else the log alone),
                                                      shortened, with the home folder, user name and host name taken out

Adds to the folder:
  summary.md     read this first: why, when, versions, frame pacing, the last problems in the log, what is in the folder
  log-tail.txt   the game log's last WINDOW_S seconds (and its first lines, the setup)
  frames.csv     frame presents of the last WINDOW_S seconds (frames.csv beside the game)
  inputs.txt     the session's input recording (replay: SWR_INPUT_REPLAY=<it> run-game ...)
  memory.txt     the memory log's last lines
  settings/      <Name>.ini, <Name>.env, the profile (game.tsv), the last runtime swap
  system.txt     kernel, GPU driver, power source, versions (md5 of the game's program and code, runtime commit)
  crash: coredump.txt (coredumpctl info: signal, backtrace) and kernel.txt (the kernel log since the start)
A desktop notification says where it is. Never stops on a missing piece: what could not be read is said in summary.md.
"""
import argparse, datetime, glob, hashlib, json, os, re, shutil, socket, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gamepaths   # b45: the game's folders in either layout

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WINDOW_S = 60
RED = re.compile(r'\[RED\]|FATAL:|svcBreak|device lost|DEVICE_LOST|VK_ERROR|\[not implemented\]|WATCHDOG|crash', re.I)
STAMP = re.compile(r'^\[\s*([0-9]+\.[0-9]+)\]')


def run(cmd, timeout=20):
    try: return subprocess.run(cmd, capture_output=True, text=True, timeout=timeout).stdout.strip()
    except (OSError, subprocess.TimeoutExpired) as e: return '(%s: %s)' % (cmd[0], e)


def gs_version():
    """Game Shelf's version (b16): runtime/version.h holds the one number"""
    try:
        with open(os.path.join(HERE, 'runtime', 'version.h'), encoding='utf-8') as f:
            m = re.search(r'#define GS_VERSION "([^"]+)"', f.read())
        return m.group(1) if m else '?'
    except OSError: return '?'


def md5(path):
    try:
        h = hashlib.md5()
        with open(path, 'rb') as f:
            for b in iter(lambda: f.read(1 << 20), b''): h.update(b)
        return h.hexdigest()
    except OSError: return '(missing)'


def read_kv(path):
    out = {}
    try:
        with open(path, encoding='utf-8', errors='replace') as f:
            for line in f:
                if '\t' in line: k, v = line.rstrip('\n').split('\t', 1); out[k] = v
    except OSError: pass
    return out


def log_tail(log, run_s, notes):
    """(the setup lines, the last WINDOW_S seconds' lines up to run_s)"""
    try:
        with open(log, encoding='utf-8', errors='replace') as f: lines = f.read().splitlines()
    except OSError:
        notes.append('no game log at %s' % log); return [], []
    if run_s is None:
        for line in reversed(lines):
            m = STAMP.match(line)
            if m: run_s = float(m.group(1)); break
    run_s = run_s or 0
    tail = []; t = 0.0
    for line in lines:
        m = STAMP.match(line)
        if m: t = float(m.group(1))
        if run_s - WINDOW_S <= t <= run_s + 5: tail.append(line)
    return lines[:120], tail


def frames_tail(csv, run_s):
    """(rows of the window, a pacing summary)"""
    try:
        with open(csv, encoding='utf-8') as f: rows = f.read().splitlines()
    except OSError: return [], 'no frames.csv'
    head, body = rows[:1], rows[1:]
    keep = []
    for r in body:
        try: ms = float(r.split(',', 1)[0])
        except ValueError: continue
        if run_s is None or (run_s - WINDOW_S) * 1000 <= ms <= (run_s + 5) * 1000: keep.append((ms, r))
    if run_s is None: keep = keep[-WINDOW_S * 60:]
    if len(keep) < 2: return head + [r for _, r in keep], 'fewer than 2 frames in the window'
    gaps = sorted(b[0] - a[0] for a, b in zip(keep, keep[1:]))
    span = (keep[-1][0] - keep[0][0]) / 1000
    p99 = gaps[min(len(gaps) - 1, int(len(gaps) * 0.99))]
    hitches = sum(1 for g in gaps if g > 50)
    return head + [r for _, r in keep], '%.1f FPS over %.0f s; frame gap median %.1f ms, p99 %.1f ms, worst %.0f ms; %d gaps over 50 ms' % (
        (len(keep) - 1) / span if span else 0, span, gaps[len(gaps) // 2], p99, gaps[-1], hitches)


def newest(pattern, after=0):
    c = [p for p in glob.glob(pattern) if os.path.getmtime(p) >= after]
    return max(c, key=os.path.getmtime) if c else None


def fill(folder, exe, run_s, why, crash=None, since=None):
    notes = []; name = os.path.basename(exe); gp = gamepaths.of(exe); gdir = gp.logs   # the log, frame times, inputs and memory logs are together
    head, tail = log_tail(os.path.join(gdir, name + '.log'), run_s, notes)
    with open(os.path.join(folder, 'log-tail.txt'), 'w', encoding='utf-8') as f:
        f.write('---- the first %d lines (setup) ----\n' % len(head)); f.write('\n'.join(head))
        f.write('\n\n---- the last %d s (%d lines) ----\n' % (WINDOW_S, len(tail))); f.write('\n'.join(tail) + '\n')
    rows, pacing = frames_tail(os.path.join(gdir, 'frames.csv'), run_s)
    if rows:
        with open(os.path.join(folder, 'frames.csv'), 'w') as f: f.write('\n'.join(rows) + '\n')
    rec = newest(os.path.join(gdir, 'inputs', name + '-*.txt'))
    if rec: shutil.copyfile(rec, os.path.join(folder, 'inputs.txt'))
    else: notes.append('no input recording')
    mem = newest(os.path.join(gdir, 'mem-*-*.txt'), (since or 0) - 5)
    if mem:
        with open(mem, encoding='utf-8', errors='replace') as f: m = f.read().splitlines()
        with open(os.path.join(folder, 'memory.txt'), 'w') as f: f.write('%s\n%s\n' % (mem, '\n'.join(m[-40:])))
    sd = os.path.join(folder, 'settings'); os.makedirs(sd, exist_ok=True)
    for src in (gp.ini, gp.env, gp.game_tsv, gp.swap):
        if os.path.isfile(src): shutil.copyfile(src, os.path.join(sd, os.path.basename(src)))
    commit = run(['git', '-C', HERE, 'log', '-1', '--format=%h %s'])
    dirty = run(['git', '-C', HERE, 'status', '--porcelain', '--untracked-files=no'])
    runtime_md5 = md5(os.path.join(HERE, 'bin', 'runtime_linux_x11'))
    game_md5 = md5(exe)
    blessed = {}
    try:
        with open(os.path.join(HERE, 'bin', 'runtime-checks.json'), encoding='utf-8') as f: blessed = json.load(f)
    except (OSError, ValueError): pass
    power = []
    for ps in glob.glob('/sys/class/power_supply/*'):
        try: power.append('%s %s %s' % (os.path.basename(ps), open(ps + '/type').read().strip(), open(ps + '/online').read().strip()))
        except OSError: pass
    gpu_line = next((l for l in head if re.search(r'\[vk\].*(device|GPU)|vulkan', l, re.I)), '')
    with open(os.path.join(folder, 'system.txt'), 'w') as f:
        f.write('game program %s md5 %s\ngame code    %s md5 %s\n' % (exe, game_md5, exe + '_code.so', md5(exe + '_code.so')))
        f.write('built runtime md5 %s (%s)\nrepo %s%s\n' % (runtime_md5, 'the game has it' if runtime_md5 == game_md5 else 'NOT the game\'s',
                commit, ' + uncommitted changes' if dirty else ''))
        chk = blessed.get(game_md5)
        f.write('the game\'s runtime check: %s\n' % (('%s on %s' % (chk.get('verdict'), chk.get('date'))) if chk else 'never checked'))
        f.write('kernel %s\npower %s\n' % (run(['uname', '-r']), '; '.join(power)))
        f.write('nvidia %s\n' % run(['nvidia-smi', '--query-gpu=name,driver_version,temperature.gpu,utilization.gpu,memory.used', '--format=csv,noheader']))
        f.write('mesa %s\n' % run(['sh', '-c', 'pacman -Q mesa vulkan-radeon 2>/dev/null | tr "\\n" " "']))
        f.write('renderer line: %s\n' % gpu_line)
    if crash is not None:
        with open(os.path.join(folder, 'coredump.txt'), 'w') as f:
            f.write(run(['coredumpctl', 'info', '--no-pager', '--since', '@%d' % int(since or time.time() - 3600), exe], 40) or 'no coredump for this run (a FATAL exit makes none)')
        with open(os.path.join(folder, 'kernel.txt'), 'w') as f:
            f.write(run(['journalctl', '-k', '--no-pager', '-o', 'short-precise', '--since', '@%d' % int(since or time.time() - 600)], 30))
    flight = newest(os.path.join(gdir, 'flight', '*'), os.path.getmtime(folder) - 5)
    problems = [l for l in tail if RED.search(l)]
    kinds = {}
    for l in problems:
        k = re.sub(r'[0-9a-fx]{4,}|\d+', 'N', STAMP.sub('', l).strip())[:120]
        kinds[k] = kinds.get(k, 0) + 1
    rt = read_kv(os.path.join(folder, 'report.txt'))
    with open(os.path.join(folder, 'summary.md'), 'w', encoding='utf-8') as f:
        f.write('# %s report, %s\n\n' % (name, datetime.datetime.now().strftime('%Y-%m-%d %H:%M:%S')))
        f.write('- why: %s\n' % why)
        if crash is not None: f.write('- **the game ended with exit code %s** (coredump.txt, kernel.txt)\n' % crash)
        f.write('- run time: %s s, frame %s\n' % (rt.get('run_s', '%.0f' % run_s if run_s else '?'), rt.get('frames', '?')))
        f.write('- pacing (last %d s): %s\n' % (WINDOW_S, pacing))
        f.write('- versions: Game Shelf %s, game program %s, repo %s%s (system.txt)\n' % (gs_version(), game_md5[:8], commit, ' + uncommitted' if dirty else ''))
        f.write('- audio.wav: last %s s of the sound\n' % rt.get('audio_s', '0') if os.path.isfile(os.path.join(folder, 'audio.wav')) else '')
        if flight: f.write('- GPU flight recording: %s\n' % flight)
        f.write('\n## Problems in the last %d s (%d lines)\n\n' % (WINDOW_S, len(problems)))
        for k, n in sorted(kinds.items(), key=lambda x: -x[1])[:15]: f.write('- %d x %s\n' % (n, k))
        if notes: f.write('\n## Not gathered\n\n' + ''.join('- %s\n' % n for n in notes))
        f.write('\n## Files\n\n' + ''.join('- %s\n' % n for n in sorted(os.listdir(folder))))
        f.write('\nA note of your own: add it as note.txt in this folder.\n')
    scrub_folder(folder)
    return folder


def scrub_folder(folder):
    """the report's text files with the home folder, user name and host name taken out (scrub): a report folder is what a bug
    report attaches, so nothing in it should name its owner. Pictures, sound and recordings are left as they are"""
    for root, _, files in os.walk(folder):
        for n in files:
            if not n.lower().endswith(('.txt', '.md', '.ini', '.env', '.tsv', '.csv', '.json', '.log')): continue
            path = os.path.join(root, n)
            try:
                with open(path, encoding='utf-8', errors='replace') as f: text = f.read()
                clean = scrub(text)
                if clean != text:
                    with open(path, 'w', encoding='utf-8') as f: f.write(clean)
            except OSError: pass


DIAG_MAX = 48000   # characters: what an issue comment takes comfortably


def scrub(text, home=None, user=None, host=None):
    """the home folder as ~, the user name as <user>, the host name as <host> (names under 3 letters left: too many false hits)"""
    home = home if home is not None else os.path.expanduser('~')
    user = user if user is not None else os.environ.get('USER') or os.path.basename(home)
    host = host if host is not None else socket.gethostname()
    if home and home != '/': text = text.replace(home, '~')
    keep = [k for k in (os.uname().release,) if k]   # the kernel's name can hold the host's (7.3.6-11-omarchy on Omarchy): kept as it is
    for i, k in enumerate(keep): text = text.replace(k, '\x00%d\x00' % i)
    for word, mark in ((user, '<user>'), (host, '<host>')):
        if word and len(word) >= 3: text = re.sub(r'(?<![A-Za-z0-9])%s(?![A-Za-z0-9])' % re.escape(word), mark, text)
    for i, k in enumerate(keep): text = text.replace('\x00%d\x00' % i, k)
    return text


def lines_of(path, last=None, first=None):
    try:
        with open(path, encoding='utf-8', errors='replace') as f: ls = f.read().splitlines()
    except OSError: return None
    if first is not None: ls = ls[:first]
    if last is not None: ls = ls[-last:]
    return '\n'.join(ls)


def diagnostics(exe, since=None):
    name = os.path.basename(exe); gp = gamepaths.of(exe); gdir = gp.logs
    folder = None
    c = [p for p in glob.glob(os.path.join(gp.reports, name + '-*')) if os.path.isdir(p) and os.path.getmtime(p) >= (since or 0) - 5]
    if c: folder = max(c, key=os.path.getmtime)
    parts = ['Game Shelf %s diagnostics, %s\ngame: %s\nruntime: %s' % (gs_version(), datetime.datetime.now().strftime('%Y-%m-%d %H:%M'), name,
                                                                       md5(exe)[:8] if not md5(exe).startswith('(') else 'missing')]
    if folder:
        for title, path, kw in (('summary', 'summary.md', {}), ('system', 'system.txt', {}),
                                ('crash (signal and backtrace)', 'coredump.txt', {'first': 60}), ('log, last lines', 'log-tail.txt', {'last': 120}),
                                ('memory', 'memory.txt', {'last': 12})):
            t = lines_of(os.path.join(folder, path), **kw)
            if t: parts.append('## %s\n%s' % (title, t))
    else:
        parts.append('(no report folder for this run: the log alone)')
        t = lines_of(os.path.join(gdir, name + '.log'), last=150)
        if t: parts.append('## log, last lines\n%s' % t)
        parts.append('## system\nkernel %s\nnvidia %s\nmesa %s\ngame program md5 %s\nrepo %s' % (
            run(['uname', '-r']), run(['nvidia-smi', '--query-gpu=name,driver_version', '--format=csv,noheader']),
            run(['sh', '-c', 'pacman -Q mesa vulkan-radeon 2>/dev/null | tr "\\n" " "']), md5(exe)[:8] if not md5(exe).startswith('(') else 'missing',
            run(['git', '-C', HERE, 'log', '-1', '--format=%h'])))
    text = scrub('\n\n'.join(parts) + '\n')
    if len(text) > DIAG_MAX: text = text[:DIAG_MAX // 2] + '\n[... %d characters left out ...]\n' % (len(text) - DIAG_MAX) + text[-DIAG_MAX // 2:]
    return text


def notify(title, body):
    try: subprocess.run(['notify-send', '-a', 'Game Shelf', '-i', 'applications-games', title, body], timeout=10,
                        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    except (OSError, subprocess.TimeoutExpired): pass


def main():
    ap = argparse.ArgumentParser(description='The outside half of a game report.')
    ap.add_argument('folder', nargs='?', help='the report folder the runtime made')
    ap.add_argument('--crash', metavar='EXE', help='a game that ended with an error: make a report folder for it')
    ap.add_argument('--rc', default='?'); ap.add_argument('--since', type=float)
    ap.add_argument('--diagnostics', metavar='EXE', help='plain text for a bug report, scrubbed (Game Shelf: Copy diagnostics)')
    a = ap.parse_args()
    if a.diagnostics:
        sys.stdout.write(diagnostics(os.path.abspath(a.diagnostics), a.since))
        return 0
    if a.crash:
        exe = os.path.abspath(a.crash); name = os.path.basename(exe)
        folder = os.path.join(gamepaths.of(exe).reports, '%s-%s-crash' % (name, datetime.datetime.now().strftime('%Y%m%d-%H%M%S')))
        os.makedirs(folder, exist_ok=True)
        fill(folder, exe, None, 'the game ended with exit code %s' % a.rc, crash=a.rc, since=a.since)
        print('report: %s' % folder)
        return 0
    if not a.folder: ap.error('a report folder or --crash')
    folder = os.path.abspath(a.folder)
    rt = read_kv(os.path.join(folder, 'report.txt'))
    exe = rt.get('exe') or ''
    try: run_s = float(rt.get('run_s', ''))
    except ValueError: run_s = None
    fill(folder, exe, run_s, rt.get('why', '?'), since=time.time() - (run_s or 0))
    notify('Report saved', '%s: %s' % (os.path.basename(exe), folder.replace(os.path.expanduser('~'), '~')))
    print('report: %s' % folder)
    return 0


if __name__ == '__main__':
    sys.exit(main())
