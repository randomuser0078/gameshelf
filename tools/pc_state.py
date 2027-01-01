#!/usr/bin/env python3
"""What the PC did while a check ran (2026-12-30): the graphics chip's clocks, power state and limits, and the kernel's memory stalls, once a second beside a game run.
A GPU time that doubles for the same picture (Z-A on NVIDIA: 1.6 or 3.4 ms) is a slower clock or more work; only the clock can tell them apart. runtime_check.py starts it,
keeps <Name>.pcstate.tsv beside the log and puts the medians of the measuring window in the summary. It only reads. NVIDIA is asked on NVIDIA runs only (asking wakes the
card up). By hand: pc_state.py nvidia|amd SECONDS FILE"""
import glob, os, re, statistics, subprocess, sys, threading, time

NV = [('pstate', 'pstate'), ('gpu_mhz', 'clocks.gr'), ('mem_mhz', 'clocks.mem'), ('watt', 'power.draw'), ('temp', 'temperature.gpu'), ('busy', 'utilization.gpu'), ('reasons', 'clocks_event_reasons.active')]
VM = ('compact_stall', 'allocstall_dma32', 'allocstall_normal', 'allocstall_movable', 'pgmajfault')
COLS = ['t', 'pstate', 'gpu_mhz', 'mem_mhz', 'watt', 'temp', 'busy', 'reasons', 'compact', 'allocstall', 'majfault', 'mem_wait_ms', 'io_wait_ms']
# nvidia-smi's reason bits that hold the clock down (idle 0x1 and an application's own setting 0x2 are not limits)
LIMITS = {0x4: 'power cap', 0x8: 'hardware slowdown', 0x20: 'thermal (software)', 0x40: 'thermal (hardware)', 0x80: 'power brake'}


def read(path):
    try:
        with open(path, encoding='ascii', errors='replace') as f: return f.read()
    except OSError: return ''


def num(s):
    m = re.search(r'-?\d+(?:\.\d+)?', s or ''); return float(m.group()) if m else None


def amd_device():
    for d in sorted(glob.glob('/sys/class/drm/card[0-9]*/device')):
        if read(d + '/vendor').strip() == '0x1002': return d
    return None


def nv_row(line):
    v = [x.strip() for x in line.split(',')]
    if len(v) != len(NV): return {}
    r = dict(zip([k for k, _ in NV], v))
    return {k: (x if k in ('pstate', 'reasons') else num(x)) for k, x in r.items()}


def amd_row(dev):
    def level(name):   # the active level: '1: 1200Mhz *'
        m = re.search(r'(\d+)\s*Mhz\s*\*', read('%s/%s' % (dev, name)), re.I); return float(m.group(1)) if m else None
    hw = (glob.glob(dev + '/hwmon/hwmon*') or [''])[0]
    f, p, t = (num(read('%s/%s' % (hw, n))) if hw else None for n in ('freq1_input', 'power1_average', 'temp1_input'))
    return {'pstate': read(dev + '/power_dpm_force_performance_level').strip() or None, 'gpu_mhz': f / 1e6 if f else level('pp_dpm_sclk'), 'mem_mhz': level('pp_dpm_mclk'),
            'watt': p / 1e6 if p else None, 'temp': t / 1000 if t else None, 'busy': num(read(dev + '/gpu_busy_percent'))}


def vmstat(text):
    v = dict(l.split() for l in text.splitlines() if len(l.split()) == 2)
    g = lambda k: int(v.get(k, 0))
    return {'compact': g('compact_stall'), 'allocstall': sum(g(k) for k in v if k.startswith('allocstall_')), 'majfault': g('pgmajfault')}


def pressure(text):
    """ms some task waited, since boot"""
    m = re.search(r'^some .*total=(\d+)', text, re.M); return int(m.group(1)) / 1000 if m else 0


class Sampler:
    """with Sampler('nvidia', path): ... ; a sampler that cannot read something leaves it empty and never stops the run"""
    def __init__(self, gpu, path):
        self.gpu, self.path, self.stop_, self.nv, self.t0 = gpu, path, threading.Event(), None, time.time()
        self.latest = {}

    def _nvidia(self):
        for l in self.nv.stdout: self.latest = nv_row(l)

    def _run(self):
        dev = amd_device() if self.gpu == 'amd' else None
        base = None
        try:
            with open(self.path, 'w', encoding='utf-8') as f:
                f.write('# %s; power profile %s; on mains %s\n' % (self.gpu, read('/sys/firmware/acpi/platform_profile').strip() or '?', '/'.join(sorted({read(p).strip() for p in glob.glob('/sys/class/power_supply/A*/online')})) or '?'))
                f.write('\t'.join(COLS) + '\n')
                while True:
                    now = dict(vmstat(read('/proc/vmstat')), mem_wait_ms=pressure(read('/proc/pressure/memory')), io_wait_ms=pressure(read('/proc/pressure/io')))
                    if base is None: base = now
                    row = dict(amd_row(dev) if dev else self.latest, **{k: round(now[k] - base[k]) for k in now}); row['t'] = '%.1f' % (time.time() - self.t0)
                    f.write('\t'.join('' if row.get(c) is None else ('%g' % round(row[c], 2) if isinstance(row[c], float) else str(row[c])) for c in COLS) + '\n'); f.flush()
                    if self.stop_.wait(1): return
        except OSError: pass

    def __enter__(self):
        if self.gpu == 'nvidia':
            try:
                self.nv = subprocess.Popen(['nvidia-smi', '--query-gpu=' + ','.join(q for _, q in NV), '--format=csv,noheader,nounits', '-lms', '1000'], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
                threading.Thread(target=self._nvidia, daemon=True).start()
            except OSError: self.nv = None
        self.th = threading.Thread(target=self._run, daemon=True); self.th.start()
        return self

    def __exit__(self, *a):
        self.stop_.set(); self.th.join(5)
        if self.nv:
            self.nv.terminate()
            try: self.nv.wait(5)
            except subprocess.TimeoutExpired: self.nv.kill()


def load(path):
    rows = []
    for l in read_utf8(path).splitlines():
        if l.startswith('#') or l.startswith('t\t'): continue
        v = l.split('\t')
        if len(v) == len(COLS): rows.append(dict(zip(COLS, v)))
    return rows


def read_utf8(path):
    try:
        with open(path, encoding='utf-8') as f: return f.read()
    except OSError: return ''


def summary(path, start, end):
    """the window's medians: {'gpu_mhz', 'mem_mhz', 'watt', 'pstate', 'limits': {name: share of the seconds}, and the stalls that fell in it}; {} without samples"""
    rows = [r for r in load(path) if start <= float(r['t']) <= end]
    if not rows: return {}
    out = {}
    for k in ('gpu_mhz', 'mem_mhz', 'watt', 'temp', 'busy'):
        v = [float(r[k]) for r in rows if r[k]]
        if v: out[k] = round(statistics.median(v), 1)
    st = [r['pstate'] for r in rows if r['pstate']]
    if st: out['pstate'] = max(set(st), key=st.count)
    bits = [int(r['reasons'], 16) for r in rows if r['reasons'].startswith('0x')]
    lim = {n: round(sum(1 for b in bits if b & bit) / len(bits), 2) for bit, n in LIMITS.items() if bits and any(b & bit for b in bits)}
    if lim: out['limits'] = lim
    for k in ('compact', 'allocstall', 'majfault', 'mem_wait_ms', 'io_wait_ms'): out[k] = int(float(rows[-1][k] or 0) - float(rows[0][k] or 0))
    return out


def words(s):
    """one line for the summary"""
    if not s: return '-'
    p = []
    if 'gpu_mhz' in s: p.append('%d MHz' % s['gpu_mhz'])
    if s.get('pstate'): p.append(s['pstate'])
    if 'watt' in s: p.append('%.0f W' % s['watt'])
    p += ['%s %d%%' % (n, 100 * v) for n, v in s.get('limits', {}).items()]
    if s.get('compact') or s.get('mem_wait_ms', 0) > 50: p.append('memory stalls: %d compactions, %d ms waited' % (s.get('compact', 0), s.get('mem_wait_ms', 0)))
    return ', '.join(p) or '-'


if __name__ == '__main__':
    with Sampler(sys.argv[1], sys.argv[3]): time.sleep(float(sys.argv[2]))
    print(words(summary(sys.argv[3], 0, 1e9)))
