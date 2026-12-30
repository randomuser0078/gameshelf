#!/usr/bin/env python3
"""sanitize_check.py: the runtime built with UndefinedBehaviorSanitizer or AddressSanitizer, run over the check recipes' recorded routes
(checklist c11, 2026-12-09; AddressSanitizer since a1, 2026-12-14).

    python3 tools/sanitize_check.py build [--rev REV] [--san ubsan|asan]
                                                          worktree s2r-builds/research/c11/wt at REV (default HEAD), NVN layer + runtime
                                                          with the sanitizer -> s2r-builds/research/c11/rt-<san>-<rev>
    python3 tools/sanitize_check.py run [--games A,B] [--gpu nvidia|amd] [--san ubsan|asan]
                                                          each game's recipe (replay, save, length) hidden, on that runtime;
                                                          reports -> s2r-builds/research/c11/run-<time>/, summary.md lists each
                                                          distinct problem (source line + kind) once, with the games that hit it

AddressSanitizer needs the address range [0x7fff8000, 0x10007fff8000) for itself; the identity mode mapped the guest's address space
at fixed addresses inside it (plat.c AS_BASE..AS_SIZE). Since a1 the game's memory sits at a base (the default), so ASan runs.
ASan options: the runtime keeps its own SIGSEGV handler (write tracking works through faults), no leak check at exit (the runtime
ends with _exit paths and the driver's own allocations), no fake stacks (guest threads run on stacks of their own), recover (a
report, then the game goes on). It sees the runtime's and the layer's own heap, stack and globals; the game's memory is one big
mapping to it, so a wild write inside the game's memory is not reported. UBSan options: recover (a report, then the game goes on), no alignment check (the runtime reads
unaligned guest data on purpose through aligned(1) types: every access would report), no vptr (C++ RTTI, not used here).
The game code libraries (<Name>_code.so) are not instrumented: only the runtime and the NVN layer are.
"""
import argparse, collections, os, re, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import swrpaths   # the games folder (SWR_GAMES): the work copy and its builds live in its research/c11
BUILDS = swrpaths.GAMES
C11 = os.path.join(BUILDS, 'research', 'c11')
WT = os.path.join(C11, 'wt')
UBSAN = '-fsanitize=undefined -fno-sanitize=alignment,vptr -fsanitize-recover=undefined -fno-omit-frame-pointer'
ASAN = '-fsanitize=address -fsanitize-recover=address -fno-omit-frame-pointer -fno-common'
SAN = {'ubsan': (UBSAN, 'libubsan', 'UBSAN_OPTIONS', 'print_stacktrace=1:report_error_type=1:halt_on_error=0'),
       'asan': (ASAN, 'libasan', 'ASAN_OPTIONS', 'halt_on_error=0:handle_segv=0:handle_sigbus=0:handle_sigfpe=0:handle_sigill=0:allow_user_segv_handler=1:detect_leaks=0:detect_stack_use_after_return=0:print_summary=1')}
ASAN_REPORT = re.compile(r'^SUMMARY: AddressSanitizer: (?P<msg>\S+) (?P<loc>\S+)', re.M)
# the recipes with a recorded route (runtime_check.RECIPES); others only idle on a title
GAMES = ['DKB', 'StarFox', 'MKW', 'Ocarina']
REPORT = re.compile(r'^(?P<loc>[^\s:]+:\d+:\d+): runtime error: (?P<msg>.*)$', re.M)


def git(*a, cwd=REPO): return subprocess.run(['git'] + list(a), cwd=cwd, check=True, capture_output=True, text=True).stdout.strip()


def build(rev, san='ubsan'):
    os.makedirs(C11, exist_ok=True)
    rev = git('rev-parse', '--short=8', rev)
    if not os.path.isdir(WT): git('worktree', 'add', '-q', '--detach', WT, rev)
    else: git('checkout', '-q', '--detach', rev, cwd=WT)
    if git('status', '--porcelain', '--untracked-files=no', cwd=WT): sys.exit('%s has local changes: not building over them' % WT)
    ext = os.path.join(WT, 'external')
    if not os.path.exists(ext): os.symlink(os.path.realpath(os.path.join(REPO, 'external')), ext)
    env = dict(os.environ, SWR_EXTRA_CFLAGS=SAN[san][0])
    print('NVN layer (%s) ...' % san, flush=True)
    subprocess.run([sys.executable, os.path.join(WT, 'tools', 'build_nvn.py'), '--linux', '--jobs', '12'], cwd=WT, env=env, check=True)
    out = os.path.join(C11, 'rt-%s-%s' % (san, rev))
    print('runtime (%s) ...' % san, flush=True)
    code = 'import sys; sys.path.insert(0, %r); import switchrecomp as s; s.build_runtime("gcc", %r, False, "x11", print)' % (WT, out)
    subprocess.run([sys.executable, '-c', code], cwd=WT, env=env, check=True)
    if not os.path.isfile(out): sys.exit('no runtime built')
    linked = subprocess.run(['objdump', '-p', out], capture_output=True, text=True).stdout
    if SAN[san][1] not in linked: sys.exit('%s is not linked with %s: the flags did not reach the build' % (out, SAN[san][1]))
    print(out); return out


def latest_runtime(san='ubsan'):
    rts = sorted((os.path.join(C11, n) for n in os.listdir(C11) if n.startswith('rt-%s-' % san)), key=os.path.getmtime) if os.path.isdir(C11) else []
    if not rts: sys.exit('no %s runtime: run "sanitize_check.py build --san %s" first' % (san, san))
    return rts[-1]


def run(games, gpu, san='ubsan'):
    sys.path.insert(0, HERE)
    import runtime_check as rc
    rt = latest_runtime(san)
    out = os.path.join(C11, 'run-%s%s' % ('' if san == 'ubsan' else san + '-', time.strftime('%Y%m%d-%H%M%S'))); os.makedirs(out)
    shelf = {os.path.basename(g): g for g in rc.shelf_games()}
    hidden = rc.Hidden()
    found = collections.OrderedDict()   # (loc, msg kind) -> {games}
    try:
        tr_dir = rc.translator.install()[1]
        for name in games:
            if name not in shelf: print('%s: not on the shelf' % name); continue
            recipe = rc.RECIPES.get(name, {})
            exe = rc.check_folder(shelf[name], rt, os.path.join(rc.RECIPE_DIR, name, recipe['save']) if recipe.get('save') else None)
            logbase = os.path.join(out, name + '.' + san)
            env = dict(hidden.env, SWR_NXSHADER=tr_dir, **{SAN[san][2]: SAN[san][3] + ':log_path=' + logbase})
            print('%s: %d s ...' % (name, recipe.get('seconds', rc.DEFAULT_S)), flush=True)
            rcode, secs = rc.run_game(exe, recipe, out, gpu, env)
            text = ''
            for n in sorted(os.listdir(out)):
                if n.startswith(name + '.' + san):
                    with open(os.path.join(out, n), encoding='utf-8', errors='replace') as f: text += f.read()
            n = 0
            for m in (ASAN_REPORT if san == 'asan' else REPORT).finditer(text):
                loc = re.sub(r'^.*?/runtime/', 'runtime/', m['loc']); kind = re.sub(r"'[^']*'|\b0x[0-9a-f]+\b|-?\b\d+\b", '_', m['msg'])
                found.setdefault((loc, kind), set()).add(name); n += 1
            m = rc.metrics(out, name, rcode, secs, exe, recipe)
            print('  exit %s, %d frames, %d %s reports, %s' % (rcode, m['frames'], n, san, 'hard: ' + '; '.join(m['hard']) if m['hard'] else 'no crash'), flush=True)
    finally:
        hidden.close()
    with open(os.path.join(out, 'summary.md'), 'w', encoding='utf-8') as f:
        f.write('# ' + san + ' run %s\n\nRuntime %s, GPU %s, games %s. %d distinct problems.\n\n' % (os.path.basename(out), os.path.basename(rt), gpu, ', '.join(games), len(found)))
        for (loc, kind), gs in found.items(): f.write('- `%s`: %s (%s)\n' % (loc, kind, ', '.join(sorted(gs))))
    print('%d distinct problems -> %s' % (len(found), os.path.join(out, 'summary.md')))
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('what', choices=['build', 'run'])
    ap.add_argument('--rev', default='HEAD'); ap.add_argument('--san', default='ubsan', choices=sorted(SAN)); ap.add_argument('--games', default=','.join(GAMES)); ap.add_argument('--gpu', default='nvidia')
    a = ap.parse_args()
    if a.what == 'build': build(a.rev, a.san); return 0
    return run([g for g in a.games.split(',') if g], a.gpu, a.san)


if __name__ == '__main__':
    sys.exit(main())
