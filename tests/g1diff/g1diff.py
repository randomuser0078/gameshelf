# SwitchRecomp - Copyright 2026 MZ Labs
# Licensed under the GNU Affero General Public License v3.0, see LICENSE.txt and NOTICE.txt.
# Forks and derived works have to keep the credit to SwitchRecomp by MZ Labs and the startup screen.
"""g1diff: a real game's functions through two code generators, run side by side and compared exactly (harness.c says how).

  python3 tests/g1diff/g1diff.py GAME_EXEFS --out DIR [--hints FILE] [--count 3000] [--hot NAMES_FILE] [--variant same|mutant]

A is today's code generator. B is the one under test: 'same' (today's again: must pass, proves the harness is deterministic),
'mutant' (today's with one small planted change per function: shows how many such changes the test catches) or 'locals' (g1:
guest registers as C locals, codegen regs='locals'). Nothing here touches a game's build: everything goes to --out."""
import argparse, concurrent.futures as cf, os, random, re, subprocess, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, ROOT)
import codegen, nxloader   # noqa: E402

FN = re.compile(r'\bF_[0-9A-F]+\b')


def load(exefs, hints, say):
    t = time.time()
    mods, npdm, romfs = nxloader.load_program(exefs)
    hs = []
    if hints and os.path.exists(hints):
        for ln in open(hints):
            try: hs.append(int(ln.strip(), 16))
            except ValueError: pass
    prog = codegen.Program(mods, hs); prog.analyze(lambda *a: None); prog.patches = None
    say('%d functions analysed in %.0f s' % (len(prog.funcs), time.time() - t))
    return prog


def isolate(text, name, prefix, stubs):
    """the function as prefix+name; every function it names (itself included, for recursion) becomes a stub S_<name>"""
    head = 'void %s(' % name
    assert text.startswith(head)
    body = text[len(head):]
    def sub(m): stubs.add(m.group(0)); return 'S_' + m.group(0)
    return 'void %s%s(' % (prefix, name) + FN.sub(sub, body)


def mutate(text, rng):
    """one planted change: after a random register write, flip a bit of a random register (a codegen slip of the kind g1 could make)"""
    lines = text.split('\n')
    cand = [i for i, l in enumerate(lines) if re.match(r' c->x\[\d+\]=', l)]
    if not cand: return text, None
    i = rng.choice(cand)
    lines[i] += ' c->x[%d]^=%d;' % (rng.randrange(31), 1 << rng.randrange(64))
    lab = next((int(l[2:-1], 16) for l in reversed(lines[:i]) if re.match(r'L_[0-9A-F]+:$', l)), None)
    return '\n'.join(lines), lab


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('exefs'); ap.add_argument('--out', required=True); ap.add_argument('--hints')
    ap.add_argument('--count', type=int, default=3000); ap.add_argument('--hot'); ap.add_argument('--max-instrs', type=int, default=3000)
    ap.add_argument('--variant', default='same', choices=['same', 'mutant', 'locals']); ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--seeds', type=int, default=32); ap.add_argument('--chunk', type=int, default=150); ap.add_argument('--jobs', type=int, default=os.cpu_count() or 4)
    ap.add_argument('--locals-max', type=int, help='locals variant: registers per function in locals (codegen.LOCALS_MAX)'); ap.add_argument('--cc', default='gcc'); ap.add_argument('-O', default='2')
    a = ap.parse_args()
    say = lambda s: print(s, flush=True)
    os.makedirs(a.out, exist_ok=True)
    if a.locals_max is not None: codegen.LOCALS_MAX = a.locals_max
    prog = load(a.exefs, a.hints, say)
    funcs = prog.funcs; rng = random.Random(a.seed)
    pick = []
    if a.hot:
        names = {l.strip() for l in open(a.hot) if l.strip()}
        pick += [f for f in funcs.values() if f.name in names]
    pool = [f for f in funcs.values() if len(f.addrs) <= a.max_instrs and f not in pick]
    pick += rng.sample(pool, min(a.count, len(pool)))
    say('%d functions picked (%d hot), %d instructions' % (len(pick), len(pick) - min(a.count, len(pool)), sum(len(f.addrs) for f in pick)))

    # the sandbox: cpu.h and cpu_helpers.c copied with memory folded into 16 MiB and dynamic calls to the stub
    src = open(os.path.join(ROOT, 'runtime', 'cpu.h')).read()
    src = re.sub(r'#define MP\(a\)\s+\(M \+ \(u64\)\(a\)\)', '#define H_MASK 0x3FFFFFull\n#define MP(a) (M + ((u64)(a) & H_MASK))', src, count=1)
    src = re.sub(r'#define CALLDYN\(t\) .*', 'void h_dyn(struct CPU* c, u64 t);\n#define CALLDYN(t) h_dyn(c,(t))', src, count=1)
    assert 'H_MASK' in src and 'h_dyn' in src, 'cpu.h changed: update g1diff.py'
    src += '\nextern unsigned long long h_ticks, h_budget;\nint h_label(u64 pc);\n#define BUDGET_HIT(pc) h_label(pc)\nvoid h_direct(CPU* c, u64 t, u64 e);\n'
    open(os.path.join(a.out, 'cpu.h'), 'w').write(src)
    open(os.path.join(a.out, 'cpu_helpers.c'), 'w').write(open(os.path.join(ROOT, 'runtime', 'cpu_helpers.c')).read())

    stubs = set(); ss = set(); files = []; tests = []; planted = 0; mutants = {}
    for ci in range(0, len(pick), a.chunk):
        part = pick[ci:ci + a.chunk]; ta = []; tb = []
        for f in part:
            t = codegen.emit_function(prog, f, funcs, budget=True)
            tb_ = codegen.emit_function(prog, f, funcs, budget=True, regs='locals') if a.variant == 'locals' else t
            if a.variant == 'mutant':
                tb_, lab = mutate(t, rng); planted += lab is not None
                if lab is not None: mutants[f.name] = lab
            ta.append(isolate(t, f.name, 'A_', stubs)); tb.append(isolate(tb_, f.name, 'B_', stubs))
            tests.append((f.name, f.start, len(f.leaders)))
        for side, body in (('a', ta), ('b', tb)):
            text = '\n'.join(body)
            ss.update(re.findall(r'\bswr_ss_[0-9a-f]{8}\b', text))
            refs = sorted(set(re.findall(r'\bS_F_[0-9A-F]+\b', text)))
            protos = ''.join('void %s(CPU* RESTRICT c, u64 e);\n' % r for r in refs)
            protos += ''.join('int %s(CPU* c, u8* M);\n' % r for r in sorted(set(re.findall(r'\bswr_ss_[0-9a-f]{8}\b', text))))
            p = os.path.join(a.out, '%s_%03d.c' % (side, ci // a.chunk)); open(p, 'w').write('#include "cpu.h"\n' + protos + text + '\n'); files.append(p)
    p = os.path.join(a.out, 'stubs.c')
    open(p, 'w').write('#include "cpu.h"\n' + ''.join('void S_%s(CPU* RESTRICT c, u64 e){ h_direct(c,0x%sull,e); }\n' % (n, n[2:]) for n in sorted(stubs)))
    files.append(p)
    p = os.path.join(a.out, 'spec.c')
    open(p, 'w').write('#include "cpu.h"\n#include "cpu_helpers.c"\n' + ''.join('int %s(CPU* c, u8* M){ return swr_simd_inl(c,M,0x%su); }\n' % (n, n[7:]) for n in sorted(ss)))
    files.append(p)
    p = os.path.join(a.out, 'tests.c')
    t = ['#include "cpu.h"', 'typedef struct { const char *name; GuestFn a, b; u64 entry; int labels; } TestFn;']
    t += ['void A_%s(CPU* RESTRICT c, u64 e); void B_%s(CPU* RESTRICT c, u64 e);' % (n, n) for n, _, _ in tests]
    t.append('const TestFn TESTS[] = {%s};' % ','.join('{"%s",A_%s,B_%s,0x%xull,%d}' % (n, n, n, e, k) for n, e, k in tests))
    t.append('const int NTESTS = %d;' % len(tests))
    open(p, 'w').write('\n'.join(t) + '\n'); files.append(p)
    p = os.path.join(a.out, 'harness.c'); open(p, 'w').write(open(os.path.join(HERE, 'harness.c')).read()); files.append(p)
    if a.variant == 'mutant': say('planted one change in %d of %d functions' % (planted, len(pick)))

    t0 = time.time()
    def cc(f):
        o = f[:-2] + '.o'
        r = subprocess.run([a.cc, '-O' + a.O, '-w', '-mcx16', '-fno-strict-aliasing', '-I', a.out, '-c', f, '-o', o], capture_output=True, text=True)
        return o, (r.stderr if r.returncode else None)
    with cf.ThreadPoolExecutor(a.jobs) as ex: res = list(ex.map(cc, files))
    errs = [e for _, e in res if e]
    if errs: say('compile failed:\n' + errs[0][:3000]); return 2
    exe = os.path.join(a.out, 'g1diff')
    r = subprocess.run([a.cc, '-o', exe] + [o for o, _ in res] + ['-lm', '-Wl,-z,muldefs'], capture_output=True, text=True)
    if r.returncode: say('link failed:\n' + r.stderr[:3000]); return 2
    say('built %d files in %.0f s' % (len(files), time.time() - t0))
    t0 = time.time()
    r = subprocess.run([exe, str(a.seeds)], capture_output=True, text=True, cwd=a.out)
    out = r.stdout.strip().split('\n')
    diffs = [l for l in out if l.startswith('DIFF')]
    for l in diffs[:20]: say(l)
    if len(diffs) > 20: say('... %d more' % (len(diffs) - 20))
    for l in (out[-2:] if len(out) > 1 else ['no output (exit %d) %s' % (r.returncode, r.stderr[-2000:])]): say(l)
    say('ran in %.0f s' % (time.time() - t0))
    open(os.path.join(a.out, 'result.txt'), 'w').write(r.stdout + r.stderr)
    if a.variant == 'mutant':
        say('mutant: %d of %d planted changes caught (%.0f%%)' % (len(diffs), planted, 100.0 * len(diffs) / max(planted, 1)))
        caught = {l.split()[1].rstrip(':') for l in diffs}; reached = {}
        for l in open(os.path.join(a.out, 'coverage.txt')):
            p = l.split(); reached[p[0]] = {int(x, 16) for x in p[3:]}
        miss = [n for n in mutants if n not in caught]
        unreached = [n for n in miss if mutants[n] not in reached.get(n, ())]
        say('  of the %d missed: %d sit in blocks no run reached (coverage), %d were reached (the change did not show: dead register or overwritten)' % (len(miss), len(unreached), len(miss) - len(unreached)))
        reached_m = [n for n in mutants if mutants[n] in reached.get(n, ())]
        say('  of the %d planted in reached blocks, %d caught (%.0f%%)' % (len(reached_m), sum(n in caught for n in reached_m), 100.0 * sum(n in caught for n in reached_m) / max(len(reached_m), 1)))
        return 0
    return 1 if r.returncode else 0


if __name__ == '__main__':
    sys.exit(main())
