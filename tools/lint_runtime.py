#!/usr/bin/env python3
"""lint_runtime.py: the runtime's own C files at -Wall -Wextra, every warning fixed or explained (checklist c10, 2026-12-09).

    python3 tools/lint_runtime.py [--all]      exit 0 = no warning outside EXPLAINED; --all prints the explained ones too

The real build stays at -w (it compiles vendored sources in the same command). This compiles each runtime/*.c of the Linux x11
build on its own with the build's -I / -D and -O2 (some warnings need the optimizer), output thrown away. A warning is explained
when its file and kind match an EXPLAINED row; anything else is printed and fails the run, so a new warning gets fixed or a row
with its reason.
"""
import fnmatch, os, re, subprocess, sys, concurrent.futures as cf

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
RT = os.path.join(REPO, 'runtime')
# files the Linux x11 build does not compile (other platforms, stubs) or that are generated
SKIP = {'backend_win32.c', 'rec_win32.c', 'backend_headless.c', 'lsfg_stub.c', 'gpu_nogl.c', 'edenvk_stub.c', 'glq_gen.c'}
FLAGS = ['-std=gnu17', '-O2', '-Wall', '-Wextra', '-fno-strict-aliasing', '-DZSTD_DISABLE_ASM=1', '-DXXH_NAMESPACE=ZSTD_',
         '-DSWR_HAVE_NVN', '-DSWR_HAVE_VP9', '-DSWR_HAVE_AV1']
INCS = ['.', os.path.join('edenvk', 'deps', 'zstd', 'lib'), 'bcn', 'spvc', os.path.join('oh264', 'include'),
        os.path.join('opus', 'include'), os.path.join('vp9', 'include'), os.path.join('av1', 'include')]
# (file pattern, warning kind pattern, why it is left)
EXPLAINED = [
    ('*', 'missing-field-initializers', 'partial initializers ({0}, designated fields) zero the rest by the C rule; written that way on purpose'),
    ('*', 'format-truncation=', 'bounded snprintf into fixed buffers: a long name or path is cut on purpose, never overflows'),
    ('*', 'stringop-truncation', 'strncpy into zero-filled buffers at least one byte longer than the count: always terminated'),
    ('*', 'unused-parameter', 'a parameter the function does not use (yet); kept so its callers stay as they are'),
    ('cpu_helpers.c', 'misleading-indentation', 'not formatted on purpose: its bytes key every game\'s code cache (tools/format_runtime.py)'),
    ('*stb_truetype.h', '*', 'vendored (third_party/stb), kept as upstream has it'),
    ('key_map.h', 'unused-function', 'static helpers in a shared header: each file that includes it uses some of them'),
    ('pad_layout.h', 'unused-function', 'static helpers in a shared header: each file that includes it uses some of them'),
    ('audio.c', 'clobbered', 'channels and pin are set before the effect guard\'s setjmp and never changed after it: C keeps their values'),
    ('gpu_gl.c', 'clobbered', 'lo is set before the compile guard\'s setjmp and not changed after it: C keeps its value'),
    ('gpu_engines.c', 'sign-compare', 'a 0/1 comparison result against a 1-bit field: both sides are 0 or 1'),
]
WARN = re.compile(r'^(?P<file>[^:\s]+):(?P<line>\d+):\d+: warning: (?P<msg>.*?) \[-W(?P<kind>[a-z0-9=-]+)\]$', re.M)


def lint(src):
    r = subprocess.run(['gcc'] + FLAGS + ['-I' + i for i in INCS] + ['-c', src, '-o', os.devnull], cwd=RT, capture_output=True, text=True)
    return src, r.returncode, r.stderr


def why(f, kind):
    return next((w for fp, kp, w in EXPLAINED if fnmatch.fnmatch(os.path.basename(f), fp) or fnmatch.fnmatch(f, fp)
                 if fnmatch.fnmatch(kind, kp)), None)


def main(argv):
    srcs = sorted(n for n in os.listdir(RT) if n.endswith('.c') and n not in SKIP)
    with cf.ThreadPoolExecutor(min(8, os.cpu_count() or 4)) as ex: res = list(ex.map(lint, srcs))
    failed = [(s, e) for s, rc, e in res if rc]
    for s, e in failed: print('lint_runtime: %s does not compile:\n%s' % (s, e[-2000:]))
    seen, new, explained = set(), [], {}
    for _, _, err in res:
        for m in WARN.finditer(err):
            key = (m['file'], m['line'], m['kind'])
            if key in seen: continue   # a header's warning comes once per file that includes it
            seen.add(key)
            w = why(m['file'], m['kind'])
            if w: explained.setdefault((os.path.basename(m['file']), m['kind'], w), []).append(m['line'])
            else: new.append('%s:%s: %s [-W%s]' % (m['file'], m['line'], m['msg'], m['kind']))
    if '--all' in argv:
        for (f, k, w), lines in sorted(explained.items()): print('explained  %-24s -W%-28s %3d  %s' % (f, k, len(lines), w))
    for n in new: print('NEW        ' + n)
    print('lint_runtime: %d files, %d warnings explained, %d not explained%s' % (len(srcs), sum(len(v) for v in explained.values()), len(new),
          ', %d failed to compile' % len(failed) if failed else ''))
    return 1 if new or failed else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
