#!/usr/bin/env python3
# SwitchRecomp - Copyright 2026 MZ Labs
# Licensed under the GNU Affero General Public License v3.0, see LICENSE.txt and NOTICE.txt.
# Forks and derived works have to keep the credit to SwitchRecomp by MZ Labs and the startup screen.
"""
SwitchRecomp: static recompiler for Switch games, AArch64 -> C -> native.

The game code is translated to C ahead of time (plus a fallback interpreter built from the same
instruction templates). The runtime provides HLE kernel/services and a GL renderer for the GPU.

Usage:
  python switchrecomp.py GAME_FOLDER                   (with exefs/ and romfs/ from hactool)
  python switchrecomp.py game.nup|game.nsp             (ExeFS materialized, RomFS read in place)
  python switchrecomp.py game.nro                      (homebrew)
  python switchrecomp.py FOLDER -o Game --cc gcc -O 2 --jobs 8

Output (next to the executable):
  Game.exe             runtime (Windows) or Game (Linux)
  Game_code.dll/.so    the game code already translated to native
  Game_data/           exefs + romfs + save data
  Game.ini             options

LEGAL: does not include or download games, keys or firmware. Use your own copy.
"""
import argparse, os, sys, shutil, subprocess, time, hashlib, filecmp, re, struct, threading
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import nxloader, codegen, gamepatch
sys.path.insert(1, os.path.join(HERE, 'tools'))
import gamepaths   # b45: the built game's folders in either layout (tools/gamepaths.py)

RT = os.path.join(HERE, 'runtime')
RUNTIME_SRC = ['plat', 'mem', 'kernel', 'ipc', 'svc_core', 'audio', 'audio_effects', 'audio_reverb', 'svc_hid', 'svc_fs', 'svc_vi', 'nvdrv', 'svc_ns2', 'sm86', 'gpu', 'gpu_engines',
               'gpu_3d', 'loader', 'main', 'nup', 'nsp', 'dlc', 'nvn_hook', 'nvn_glue', 'profile', 'patches', 'mouse_cam', 'report', 'overlay', 'bt_pair', 'cheats']
# 2: the exclusive monitor (cpu.h RtAPI.excl_mon, CPU.excl_seq). keep it equal to SWR_CODE_ABI in runtime/main.c
ABI = 3     # 3: the game patch table (gamepatch.py; RtAPI.patch_on/patch_hook, SwrModule.patch_*)
# portable compilers next to us: tcc\, the GCC package (gcc\), w64devkit
CC_DIRS = [os.path.join(HERE, *d) for d in (('tcc',), ('tools', 'tcc'), ('gcc', 'bin'), ('gcc', 'Library', 'bin'),
                                             ('w64devkit', 'bin'))]



def replace_retry(tmp, dst):
    """os.replace that waits out Windows locks: antivirus or the search indexer often hold a file
    that was just written for a moment, and a rename then fails with WinError 32"""
    import time
    for k in range(40):
        try:
            os.replace(tmp, dst); return
        except PermissionError:
            if k == 39: raise
            time.sleep(0.25 * (1 + k // 8))

def find_cc(pref=None, target_win=False):
    exe = '.exe' if sys.platform.startswith('win') else ''

    def look(c):
        p = shutil.which(c) or (c if os.path.isfile(c) else None)
        for d in CC_DIRS:
            if p: break
            q = os.path.join(d, c + exe)
            if os.path.isfile(q): p = q
        return p
    if pref:
        # an explicit --cc must not silently turn into another compiler
        return look(pref)
    if target_win:
        # windows: prefer the bundled tcc\, builds in seconds
        cands = (['tcc'] if exe else []) + ['x86_64-w64-mingw32-gcc', 'gcc', 'clang', 'tcc']
    else:
        cands = ['gcc', 'clang', 'cc', 'tcc']
    for c in cands:
        p = look(c)
        if p: return p
    return None


def is_tcc(cc): return 'tcc' in os.path.basename(cc).lower()


def tcc_b(cc):
    # bundled tcc keeps include\ and lib\ next to the exe
    d = os.path.dirname(os.path.abspath(cc))
    return ['-B', d] if os.path.isdir(os.path.join(d, 'include')) else []


def cc_env(cc):
    # a portable gcc runs cc1/as/ld from its own folder and needs its DLLs on PATH
    d = os.path.dirname(os.path.abspath(cc))
    return dict(os.environ, PATH=d + os.pathsep + os.environ.get('PATH', ''))


def run_cc(cmd, cc, **kw):
    # compilers print in the console code page: never let a decode error hide the real message
    r = subprocess.run(cmd, capture_output=True, text=True, errors='replace', env=cc_env(cc), **kw)
    return (r.stderr or r.stdout or 'exit code %d' % r.returncode) if r.returncode else None


# ======================================================================= codegen
def write_if_changed(p, text):
    # don't touch unchanged files so make-style reuse of the .o works
    try:
        with open(p, 'r', encoding='utf-8') as fi:
            if fi.read() == text: return False
    except (OSError, UnicodeDecodeError):
        pass
    with open(p, 'w', encoding='utf-8') as fo: fo.write(text)
    return True


def gen_module(prog, mods, npdm, outdir, title, chunk_instrs, say):
    funcs = prog.funcs
    order = sorted(funcs)
    # split by instruction count
    chunks = []; cur = []; n = 0
    for a in order:
        f = funcs[a]; cur.append(f); n += len(f.addrs)
        if n >= chunk_instrs: chunks.append(cur); cur = []; n = 0
    if cur: chunks.append(cur)
    files = []; ss_all = set()
    t0 = time.time()
    # g1 (off unless set): SWR_G1_LOCALS=K puts each function's K most-used guest registers in C locals (codegen.localize)
    g1 = os.environ.get('SWR_G1_LOCALS', '')
    regs = 'mem'
    if g1:
        codegen.LOCALS_MAX = int(g1); regs = 'locals'; say('  g1: guest registers in C locals, %d per function' % codegen.LOCALS_MAX)
    for ci, ch in enumerate(chunks):
        text = '\n'.join(codegen.emit_function(prog, f, funcs, regs=regs) for f in ch)
        # only prototype what this chunk references
        refs = set(re.findall(r'\bF_[0-9A-F]+\b', text))
        protos = ''.join('void %s(CPU* RESTRICT c, u64 e);\n' % r for r in sorted(refs))
        ss = set(re.findall(r'\bswr_ss_[0-9a-f]{8}\b', text)); ss_all.update(ss)
        protos += ''.join('int %s(CPU* c, u8* M);\n' % r for r in sorted(ss))
        p = os.path.join(outdir, 'code_%03d.c' % ci)
        write_if_changed(p, '#include "cpu.h"\n' + protos + text + '\n')
        files.append(p)
        if ci % 20 == 0 or ci == len(chunks) - 1:
            say('  C generated: %d/%d chunks (%.0fs)' % (ci + 1, len(chunks), time.time() - t0))
    # AdvSIMD fallbacks, one function per encoding (a64.py simd_fallback): the decoders in cpu_helpers.c are always inlined, so each folds to its own
    # operation. Shards of SS_SHARD (~20 ms of gcc each); every shard has its own copy of the helpers, the link keeps one (-z muldefs, link_module)
    SS_SHARD = 600; ssl = sorted(ss_all)
    for si in range(0, len(ssl), SS_SHARD):
        p = os.path.join(outdir, 'spec_%03d.c' % (si // SS_SHARD))
        write_if_changed(p, '#include "cpu.h"\n#include "cpu_helpers.c"\n' + ''.join('int %s(CPU* c, u8* M){ return swr_simd_inl(c,M,0x%su); }\n' % (n, n[7:]) for n in ssl[si:si + SS_SHARD]))
        files.append(p)
    if ssl: say('  AdvSIMD fallbacks: %d encodings in %d files' % (len(ssl), (len(ssl) + SS_SHARD - 1) // SS_SHARD))
    # main module: tables + interpreter
    ents = []
    for a in order:
        f = funcs[a]
        for l in sorted(f.leaders): ents.append((l, f.name))
    names = sorted({f.name for f in funcs.values()})
    idx = {n: i for i, n in enumerate(names)}
    L = ['#include "cpu.h"', '#include "cpu_helpers.c"']
    L += ['void %s(CPU* RESTRICT c, u64 e);' % n for n in names]
    L.append(codegen.gen_interp(step_mode=False))
    L.append('GuestFn swr_interp_entry;')
    L.append('static const GuestFn FNS[%d]={%s};' % (max(1, len(names)), ','.join(names) or '0'))
    L.append('static const u32 ENT_OFF[%d]={%s};' % (max(1, len(ents)), ','.join('%d' % (a - nxloader.CODE_BASE) for a, _ in ents) or '0'))
    L.append('static const u32 ENT_FN[%d]={%s};' % (max(1, len(ents)), ','.join(str(idx[n]) for _, n in ents) or '0'))
    L.append('static u64 ENT_ADDR[%d]; static GuestFn ENT_PTR[%d];' % (max(1, len(ents)), max(1, len(ents))))
    L.append('typedef struct SwrModInfo { const char* name; u64 base, size; u8 build_id[32]; u32 text_off, text_size, ro_off, ro_size, data_off, data_size, bss_size; u32 is_nro; } SwrModInfo;')
    mi = []
    for m in mods:
        bid = (m.build_id + b'\0' * 32)[:32]
        mi.append('{"%s",0x%XULL,0x%XULL,{%s},%d,%d,%d,%d,%d,%d,%d,%d}' % (
            m.name, m.base, m.size, ','.join(str(b) for b in bid), m.text[0], m.text[1], m.ro[0], m.ro[1], m.data[0], m.data[1],
            m.bss, 2 if getattr(m, 'deferred', False) else 1 if getattr(m, 'nro', False) else 0))
    L.append('static const SwrModInfo MODS[%d]={%s};' % (len(mods), ','.join(mi)))
    lo = min(m.base + m.text[0] for m in mods); hi = max(m.base + m.text[0] + m.text[1] for m in mods)
    np_ = nxloader.parse_npdm(npdm)
    L.append('''typedef struct SwrModule { u32 abi; u32 nmods; const SwrModInfo* mods; u32 nentries; const u64* entry_addr; const GuestFn* entry_fn;
  GuestFn interp; u64 code_lo, code_hi; const char* title; u64 title_id; u32 main_stack, main_prio, main_core;
  void (*init)(const RtAPI* rt); u64 (*step)(CPU* c, u32 w, u64 pc);
  u32 npatch_sets; const char* const* patch_set_name; const char* const* patch_set_env; const u8* patch_set_default;
  u32 npatch_hooks; const char* const* patch_hook_name; u32 npatch_sites; } SwrModule;''')
    L.append('static const RtAPI* g_rt;')
    L.append('static void mod_init(const RtAPI* rt){ g_rt=rt; }')
    L.append('static SwrModule MOD;')
    L.append('SWR_EXPORT const SwrModule* swr_module(void){')
    L.append(' for(u32 i=0;i<%d;i++){ ENT_ADDR[i]=0x%XULL+ENT_OFF[i]; ENT_PTR[i]=FNS[ENT_FN[i]]; }' % (len(ents), nxloader.CODE_BASE))
    L.append(' swr_interp_entry=swr_interp;')
    L.append(' MOD.abi=%d; MOD.nmods=%d; MOD.mods=MODS; MOD.nentries=%d; MOD.entry_addr=ENT_ADDR; MOD.entry_fn=ENT_PTR; MOD.interp=swr_interp;' % (ABI, len(mods), len(ents)))
    L.append(' MOD.code_lo=0x%XULL; MOD.code_hi=0x%XULL; MOD.title="%s"; MOD.title_id=0x%XULL;' % (lo, hi, title.replace('"', ''), np_['title_id']))
    pt = prog.patches
    if pt is not None and pt.sets:
        # static locals of swr_module (the function is open here)
        L.append('static const char* const PS_NAME[]={%s};' % ','.join('"%s"' % n for n, e, d in pt.sets))
        L.append('static const char* const PS_ENV[]={%s};' % ','.join('"%s"' % e for n, e, d in pt.sets))
        L.append('static const u8 PS_DEF[]={%s};' % ','.join(str(d) for n, e, d in pt.sets))
        L.append('static const char* const PH_NAME[]={%s};' % (','.join('"%s"' % h for h in pt.hooks) or '0'))
    L.append(' MOD.main_stack=%d; MOD.main_prio=%d; MOD.main_core=%d; MOD.init=mod_init;' % (np_['stack'], np_['prio'], np_['core']))
    L.append(' %s return &MOD; }' % (('MOD.npatch_sets=%d; MOD.patch_set_name=PS_NAME; MOD.patch_set_env=PS_ENV; MOD.patch_set_default=PS_DEF; MOD.npatch_hooks=%d; MOD.patch_hook_name=PH_NAME; MOD.npatch_sites=%d;'
                                      % (len(pt.sets), len(pt.hooks), len(pt.sites))) if pt is not None and pt.sets else ''))
    p = os.path.join(outdir, 'module.c')
    write_if_changed(p, '\n'.join(L) + '\n')
    files.insert(0, p)
    say('C code: %d files, %.1f MB, %d entries' % (len(files), sum(os.path.getsize(x) for x in files) / 1e6, len(ents)))
    return files


def cc_identity(cc):
    """the compiler for the object key: gcc's version and target (the same compiler at another path gives the same key), else its path"""
    if is_tcc(cc): return cc
    try:
        v = []
        for o in ('-dumpfullversion', '-dumpmachine'):   # one -dump option a call
            r = subprocess.run([cc, o], capture_output=True, text=True, errors='replace', env=cc_env(cc), timeout=30)
            if r.returncode or not r.stdout.strip(): return cc
            v.append(r.stdout.strip())
        return 'cc ' + ' '.join(v)
    except (OSError, subprocess.SubprocessError): return cc


def object_sig(cc, flags, rt=None):
    """the objects' name key (see compile_all): the compiler's identity, the flags with the runtime folder's path left out, cpu.h and cpu_helpers.c"""
    rt = rt or RT
    with open(os.path.join(rt, 'cpu.h'), 'rb') as f1, open(os.path.join(rt, 'cpu_helpers.c'), 'rb') as f2:
        key = '|'.join([cc_identity(cc)] + [f.replace(rt, '<runtime>') for f in flags]) + '|' + f1.read().decode('latin1') + '|' + f2.read().decode('latin1')
    try:
        key = key.encode('latin1')
    except UnicodeEncodeError:      # a path outside latin-1, e.g. a Cyrillic or CJK user name
        key = key.encode('utf-8')
    return hashlib.sha1(key).hexdigest()[:10]


def compile_all(files, cc, opt, outdir, target_win, jobs, say, extra_flags=()):
    objs = []
    base = [cc]
    if is_tcc(cc):
        flags = ['-w', '-I', RT] + tcc_b(cc)
    else:
        flags = ['-O' + opt, '-fno-strict-aliasing', '-fwrapv', '-w', '-I', RT, '-foptimize-sibling-calls', '-fno-semantic-interposition']
        if not target_win: flags += ['-fPIC', '-fvisibility=hidden']
        flags += list(extra_flags)
    t0 = time.time()
    done = [0]; lock = threading.Lock()

    # object names are keyed on compiler + flags + cpu.h, so tcc and gcc objects never mix. e7 (2026-12-16): by what they are, not where they
    # are: the runtime folder's path is left out (the C includes only cpu.h and cpu_helpers.c from it, both keyed by content; no debug info),
    # and the compiler is named by its version and target, not its path. So a game's objects are reused when Game Shelf itself was updated
    # into a new folder (each release has its own), as ProjectReLink keeps its object cache across updates (7b8bbc38; idea only)
    sig = object_sig(cc, flags)

    def one(src):
        obj = os.path.splitext(src)[0] + '.' + sig + '.o'
        err = None
        if not (os.path.exists(obj) and os.path.getmtime(obj) >= os.path.getmtime(src)):
            # write to a temp name: a build that is cancelled or crashes must not leave a
            # truncated .o that looks newer than its .c and gets reused next time
            tmp = obj + '.tmp'
            err = run_cc(base + flags + ['-c', src, '-o', tmp], cc)
            if err is None: replace_retry(tmp, obj)
            elif os.path.exists(tmp): os.remove(tmp)
        with lock:
            done[0] += 1; n = done[0]
        if n % 10 == 0 or n == len(files):
            say('  compiled %d/%d (%.0fs)' % (n, len(files), time.time() - t0))
        return obj, err
    with ThreadPoolExecutor(max_workers=jobs) as ex:
        for obj, err in ex.map(one, files):
            if err:
                ex.shutdown(cancel_futures=True)   # don't keep compiling the rest
                raise SystemExit('Compilation failed:\n' + err[-4000:])
            objs.append(obj)
    return objs


def link_module(objs, cc, out, target_win, say):
    # big games have hundreds of objects and windows caps command lines at ~32K, so use an @rsp file
    # (gcc and tcc both take it) with short relative names
    bdir = os.path.dirname(os.path.abspath(objs[0])) if objs else '.'
    names = [os.path.relpath(os.path.abspath(o), bdir).replace('\\', '/') for o in objs]
    rsp = os.path.join(bdir, 'objects.rsp')
    with open(rsp, 'w') as fo:
        fo.write('\n'.join('"%s"' % n for n in names) + '\n')
    out = os.path.abspath(out)
    if os.path.isfile(cc): cc = os.path.abspath(cc)
    if is_tcc(cc):
        cmd = [cc, '-shared', '-o', out] + tcc_b(cc) + ['@objects.rsp']
    else:
        cmd = [cc, '-shared', '-o', out, '@objects.rsp', '-Wl,--allow-multiple-definition']   # spec_*.c each carry cpu_helpers.c (gen_module)
        if not target_win: cmd += ['-lm']
        else: cmd += ['-static-libgcc']
    err = run_cc(cmd, cc, cwd=bdir)
    if err: raise SystemExit('Linking failed:\n' + err[-4000:])
    if is_tcc(cc):
        # tcc also writes an export list next to the dll that nothing uses
        d = os.path.splitext(out)[0] + '.def'
        if os.path.isfile(d): os.remove(d)
        if not target_win: elf_stack_not_exec(out)


def elf_stack_not_exec(path):
    """tcc 0.9.27 writes no PT_GNU_STACK, so the loader thinks the library needs an executable stack
    and glibc 2.41+ refuses to dlopen it. we append a copy of the program headers plus a
    read/write PT_GNU_STACK at the end of the file and point the ELF header there, glibc copies
    program headers that no segment maps"""
    with open(path, 'r+b') as f:
        h = f.read(64)
        if h[:4] != b'\x7fELF' or h[4] != 2: return
        phoff, = struct.unpack_from('<Q', h, 32)
        phentsize, phnum = struct.unpack_from('<HH', h, 54)
        f.seek(phoff)
        ph = f.read(phentsize * phnum)
        types = [struct.unpack_from('<I', ph, i * phentsize)[0] for i in range(phnum)]
        # already there, or a PT_PHDR that would point at the old copy
        if 0x6474e551 in types or 6 in types: return
        end = f.seek(0, 2)
        pad = -end % 8
        f.write(bytes(1) * pad + ph + struct.pack('<IIQQQQQQ', 0x6474e551, 6, 0, 0, 0, 0, 0, 16))
        f.seek(32)
        f.write(struct.pack('<Q', end + pad))
        f.seek(56)
        f.write(struct.pack('<H', phnum + 1))


def runtime_path(target_win, backend):
    return os.path.join(HERE, 'bin', 'runtime_%s_%s%s' % ('win64' if target_win else 'linux', backend,
                                                           '.exe' if target_win else ''))


def runtime_runs_abi(path):
    """a runtime runs this engine's code only if it was built from the same RtAPI/CPU layout (runtime/main.c
    g_runtime_abi). bin/ is not in git, so a checkout that moved to a newer engine keeps its old runtime"""
    try:
        with open(path, 'rb') as f: return (b'SwitchRecomp runtime ABI %d\0' % ABI) in f.read()
    except OSError:
        return False


def place_runtime(cc, exe, target_win, backend, say, given=None):
    """copy the runtime next to the game: the one passed with --runtime, else bin/'s prebuilt one, rebuilding bin/'s
    when it is missing or older than this engine's code ABI (an old runtime crashes the new code on its first LDXR)"""
    pre = runtime_path(target_win, backend)
    src = given or pre
    if not given and not os.path.exists(pre):
        say('Compiling the runtime (%s)...' % backend)
        build_runtime(cc, exe, target_win, backend, say)
        return
    if not runtime_runs_abi(src):
        if os.path.normcase(os.path.abspath(src)) != os.path.normcase(os.path.abspath(pre)):
            raise SystemExit('%s does not run this engine\'s code (ABI %d): rebuild it with --build-runtime.' % (src, ABI))
        say('The prebuilt runtime is older than this engine (code ABI %d), rebuilding it...' % ABI)
        check_writable(pre)
        build_runtime(cc, pre, target_win, backend, say)
    shutil.copyfile(src, exe)


def build_runtime(cc, out, target_win, backend, say, opt='2'):
    if is_tcc(cc):
        # bcn, SPIRV-Cross and OpenH264 are C++
        raise SystemExit('TCC cannot build the runtime: build it once with GCC (--build-runtime --cc gcc), '
                         'or use the prebuilt one from the release (%s).' % os.path.relpath(runtime_path(target_win, backend), HERE))
    gl = backend != 'headless'
    extra = ['gpu_gl', 'gl_load', 'shader', 'shader_proc', 'astc', 'glq', 'glq_gen'] if gl else ['gpu_nogl', 'shader_proc']
    srcs = [os.path.join(RT, s + '.c') for s in RUNTIME_SRC + extra] + [os.path.join(RT, 'backend_%s.c' % backend), os.path.join(RT, 'entry.c')]
    zstd = os.path.join(RT, 'edenvk', 'deps', 'zstd', 'lib')
    srcs += [os.path.join(zstd, folder, name) for folder, name in (
        ('common', 'entropy_common.c'), ('common', 'error_private.c'), ('common', 'fse_decompress.c'),
        ('common', 'xxhash.c'), ('common', 'zstd_common.c'), ('decompress', 'huf_decompress.c'),
        ('decompress', 'zstd_ddict.c'), ('decompress', 'zstd_decompress.c'),
        ('decompress', 'zstd_decompress_block.c'))]
    if gl: srcs += [os.path.join(RT, 'bcn', 'bcn.cpp'), os.path.join(RT, 'bcn', 'bcdec.cpp')]
    # LSFG (uses the user's Lossless.dll), desktop GL only
    spvc = None
    if gl and backend in ('win32', 'x11'):
        spvc = os.path.join(RT, 'spvc', 'win' if target_win else 'lin', 'libspvc.a')
        if os.path.isfile(spvc): srcs += [os.path.join(RT, 'lsfg.c'), os.path.join(RT, 'lsfg_spvc.cpp')]
        else: spvc = None
    if gl and not spvc: srcs += [os.path.join(RT, 'lsfg_stub.c')]
    # renderer=vulkan: Eden's video_core (GPL-3.0) when runtime/edenvk/<os>/libedenvk.a is built (runtime/edenvk/build_lib.py)
    evk = os.path.join(RT, 'edenvk', 'win' if target_win else 'lin')
    evk_libs = [os.path.join(evk, 'libedenvk.a'), os.path.join(evk, 'libsirit.a')]
    edenvk = gl and backend in ('win32', 'x11') and all(os.path.isfile(x) for x in evk_libs) and not os.environ.get('SWR_NO_EDENVK')
    if not edenvk: srcs += [os.path.join(RT, 'edenvk_stub.c')]
    if target_win and backend == 'win32': srcs += [os.path.join(RT, 'rec_win32.c')]   # F7 recorder, Media Foundation
    # NVDEC/VIC video: link OpenH264 (BSD) statically if we have it for this target
    oh = os.path.join(RT, 'oh264', 'win' if target_win else 'lin')
    h264_libs = [os.path.join(oh, 'libdecoder.a'), os.path.join(oh, 'libcommon.a')]
    if not all(os.path.isfile(lib) for lib in h264_libs):
        h264_libs = [os.path.join(oh, 'libopenh264.a')]
    h264 = all(os.path.isfile(lib) for lib in h264_libs) and backend in ('win32', 'x11', 'headless')
    srcs += [os.path.join(RT, 'host1x.c')]
    if not target_win and backend == 'x11': srcs += [os.path.join(RT, 'joy2', 'joy2_link.c')]   # Switch 2 Joy-Cons (joy2_seat.h)
    if not target_win: srcs += [os.path.join(RT, 'glibc_compat.c')]   # runs on glibc 2.34+ (Ubuntu 22.04, Debian 12)
    # hwopus: libopus (BSD), same rule as OpenH264
    op = os.path.join(RT, 'opus', 'win' if target_win else 'lin')
    opus = os.path.isfile(os.path.join(op, 'libopus.a')) and backend in ('win32', 'x11', 'headless')
    # VP9 WebM movies: indexed from RomFS and decoded with libvpx (BSD), linked when runtime/vp9/<os>/libvpx.a exists
    vp = os.path.join(RT, 'vp9', 'win' if target_win else 'lin')
    vp9 = os.path.isfile(os.path.join(vp, 'libvpx.a')) and backend in ('win32', 'x11', 'headless')
    # AV1 movies (the Switch 2 video decoder service): dav1d (BSD), linked when runtime/av1/<os>/libdav1d.a exists
    av = os.path.join(RT, 'av1', 'win' if target_win else 'lin')
    av1 = os.path.isfile(os.path.join(av, 'libdav1d.a')) and backend in ('win32', 'x11', 'headless')
    cmd = [cc] + ([] if target_win else ['-std=gnu17']) + ['-O' + opt, '-w', '-fno-strict-aliasing', '-Wl,-S', '-ffile-prefix-map=%s=.' % os.path.dirname(os.path.abspath(__file__)),
        '-DZSTD_DISABLE_ASM=1', '-DXXH_NAMESPACE=ZSTD_', '-I', RT, '-I', zstd, '-I', os.path.join(RT, 'bcn'),
        '-I', os.path.join(RT, 'spvc'), '-I', os.path.join(RT, 'oh264', 'include'), '-I', os.path.join(RT, 'opus', 'include')] + srcs + ['-o', out]
    if target_win and backend == 'win32': cmd += ['-DSWR_RECORD_AUDIO']
    cmd += __import__('shlex').split(os.environ.get('SWR_EXTRA_CFLAGS', ''))   # c11: e.g. -fsanitize=undefined (unset: nothing)
    if not h264: cmd += ['-DSWR_NO_H264']
    if not opus: cmd += ['-DSWR_NO_OPUS']
    if vp9: cmd += ['-DSWR_HAVE_VP9', '-I', os.path.join(RT, 'vp9', 'include')]
    if av1: cmd += ['-DSWR_HAVE_AV1', '-I', os.path.join(RT, 'av1', 'include')]
    if spvc: cmd += [spvc]
    # renderer=vulkan: the NVN layer (runtime/nvn, built by tools/build_nvn.py into build/nvn/libnvn.a), Windows only
    nvn_lib = os.path.join(HERE, 'build', 'nvn', 'libnvn.a')
    nvn = target_win and backend == 'win32' and os.path.isfile(nvn_lib) and not os.environ.get('SWR_NO_NVN')
    if nvn: cmd += ['-DSWR_HAVE_NVN', nvn_lib, '-lbcrypt', '-luuid']
    nvn_lin = os.path.join(HERE, 'build', 'nvn_lin', 'libnvn.a')   # tools/build_nvn.py --linux
    if not target_win and backend == 'x11' and os.path.isfile(nvn_lin) and not os.environ.get('SWR_NO_NVN'): cmd += ['-DSWR_HAVE_NVN', nvn_lin, '-lstdc++', '-ldl', '-lpthread']
    if h264: cmd += h264_libs
    if opus: cmd += [os.path.join(op, 'libopus.a')]
    if vp9: cmd += [os.path.join(vp, 'libvpx.a')]
    if av1: cmd += [os.path.join(av, 'libdav1d.a')]
    if edenvk: cmd += evk_libs + (['-luuid', '-lole32', '-lshell32', '-lntdll'] if target_win else [])
    if spvc or h264 or edenvk or nvn:
        # static on Linux too, so the runtime doesn't depend on the libstdc++ version of the distro
        cmd += ['-lstdc++'] if target_win else ['-Wl,-Bstatic', '-lstdc++', '-Wl,-Bdynamic', '-static-libgcc']
    if target_win:
        cmd += ['-static', '-lgdi32', '-lwinmm', '-luser32', '-lopengl32', '-lcomdlg32', '-lshell32', '-mwindows' if backend == 'win32' else '-mconsole']
        if backend == 'win32': cmd += ['-lmfplat', '-lmfreadwrite', '-lmfuuid', '-lole32']
    else:
        cmd += ['-lpthread', '-ldl', '-lm', '-rdynamic', '-Wl,--wrap=sqrtf,--wrap=log10f,--wrap=atan2f,--wrap=remainder']   # glibc_compat.c: no glibc 2.43 symbols
        if backend == 'x11': cmd += ['-lX11', '-lGL']
    err = run_cc(cmd, cc)
    if err: raise SystemExit('Runtime build failed:\n' + err[-4000:])


def sync_tree(src, dst):
    """copy the files that are new or changed (size or time); copy2 keeps the time for the next check"""
    # ROMFS trees can contain many large files. On Linux, let rsync compare and
    # transfer only changed files instead of opening and copying each one here.
    rsync = shutil.which('rsync') if sys.platform.startswith('linux') else None
    if rsync:
        os.makedirs(dst, exist_ok=True)
        cmd = [rsync, '-rlt', '--modify-window=2', '--itemize-changes',
               '--out-format=%i', '--', os.path.join(os.path.abspath(src), ''),
               os.path.join(os.path.abspath(dst), '')]
        result = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                text=True, errors='replace')
        if result.returncode:
            detail = result.stderr.strip() or 'no error details'
            raise RuntimeError('rsync failed while copying ROMFS: ' + detail)
        # Itemized regular files and symlinks count as copied entries; directory
        # creation lines do not.
        return sum(line.startswith(('>f', '<f', '>L', '<L', 'cL'))
                   for line in result.stdout.splitlines())

    # Keep the portable path for Windows and Linux installs without rsync.
    copied = 0
    for root, dirs, names in os.walk(src):
        droot = os.path.join(dst, os.path.relpath(root, src))
        os.makedirs(droot, exist_ok=True)
        for n in names:
            s = os.path.join(root, n); d = os.path.join(droot, n)
            ss = os.stat(s)
            try:
                ds = os.stat(d)
                if ds.st_size == ss.st_size and abs(ds.st_mtime - ss.st_mtime) < 2: continue
            except OSError:
                pass
            shutil.copy2(s, d); copied += 1
    return copied


def copy_data(mods, npdm, romfs, entry, datadir, say):
    ex = os.path.join(datadir, 'exefs'); os.makedirs(ex, exist_ok=True)
    nup_marker = os.path.join(datadir, 'romfs.nup')
    nsp_marker = os.path.join(datadir, 'romfs.nsp')
    romfs_image = os.path.join(datadir, 'romfs.bin')
    if os.path.isfile(entry) and entry.lower().endswith('.nro'):
        if os.path.exists(nup_marker): os.remove(nup_marker)
        if os.path.exists(nsp_marker): os.remove(nsp_marker)
        shutil.copyfile(entry, os.path.join(ex, 'main.nro'))
        if isinstance(romfs, (bytes, bytearray)):
            with open(romfs_image, 'wb') as fo: fo.write(romfs)
        elif os.path.exists(romfs_image):
            os.remove(romfs_image)
        # icon and title for the tool
        for which, name in ((0, 'icon.jpg'), (1, 'control.nacp')):
            blob = nxloader.nro_asset(mods[0], which)
            if blob: open(os.path.join(datadir, name), 'wb').write(blob)
        return
    if hasattr(romfs, 'nup'):
        if os.path.exists(romfs_image): os.remove(romfs_image)
        if os.path.exists(nsp_marker): os.remove(nsp_marker)
        for name, _, reader in romfs.nup.exefs():
            base = name.rstrip(' .').split('.', 1)[0].upper()
            reserved = {'CON', 'PRN', 'AUX', 'NUL'} | {'COM%d' % i for i in range(1, 10)} | {'LPT%d' % i for i in range(1, 10)}
            if (not name or name != name.rstrip(' .') or any(ch in name for ch in '/\\:')
                    or name in ('.', '..') or base in reserved):
                raise ValueError('unsafe ExeFS name in %s: %r' % (romfs.path, name))
            dst = os.path.join(ex, name)
            data = nxloader.nso_for_runtime(reader(), name)   # ZBIC segments unpacked: the runtime's loader reads LZ4 only
            current = None
            if os.path.isfile(dst):
                with open(dst, 'rb') as fileobj: current = fileobj.read()
            if current != data:
                with open(dst, 'wb') as fileobj: fileobj.write(data)
        with open(nup_marker, 'w', encoding='utf-8', newline='\n') as fileobj:
            fileobj.write(os.path.abspath(romfs.path) + '\n')
        say('RomFS: using %s in place' % romfs.path)
        return
    if hasattr(romfs, 'nsp'):
        if os.path.exists(romfs_image): os.remove(romfs_image)
        if os.path.exists(nup_marker): os.remove(nup_marker)
        for name, _, reader in romfs.nsp.exefs():
            base = name.rstrip(' .').split('.', 1)[0].upper()
            reserved = {'CON', 'PRN', 'AUX', 'NUL'} | {'COM%d' % i for i in range(1, 10)} | {'LPT%d' % i for i in range(1, 10)}
            if (not name or name != name.rstrip(' .') or any(ch in name for ch in '/\\:')
                    or name in ('.', '..') or base in reserved):
                raise ValueError('unsafe ExeFS name in %s: %r' % (romfs.path, name))
            dst = os.path.join(ex, name); data = nxloader.nso_for_runtime(reader(), name)
            current = None
            if os.path.isfile(dst):
                with open(dst, 'rb') as fileobj: current = fileobj.read()
            if current != data:
                with open(dst, 'wb') as fileobj: fileobj.write(data)
        # a module only the other version of the game had (an update applied or removed since the last build)
        kept = {name for name, _, _ in romfs.nsp.exefs()}
        for name in os.listdir(ex):
            if name not in kept and os.path.isfile(os.path.join(ex, name)): os.remove(os.path.join(ex, name))
        with open(nsp_marker, 'w', encoding='utf-8', newline='\n') as fileobj:
            fileobj.write(romfs.nsp.marker())
        # a package read with the keys also has the control data: title, version and icon
        control = getattr(romfs.nsp, 'control', None) or {}
        icons = sorted(name for name in control if name.startswith('icon_'))
        for name, blob in (('control.nacp', control.get('control.nacp')),
                           ('icon_AmericanEnglish.dat', control.get('icon_AmericanEnglish.dat')
                            or (control[icons[0]] if icons else None))):
            if blob:
                with open(os.path.join(datadir, name), 'wb') as fileobj: fileobj.write(blob)
        if getattr(romfs.nsp, 'update', None):
            say('Package: game with its update %s (v%d), applied in place%s' % (
                romfs.nsp.display_version or '', romfs.nsp.version,
                ' from %s' % romfs.nsp.update_path if romfs.nsp.update_path else ''))
        elif getattr(romfs.nsp, 'embedded_update', None):
            say('Package: the game without the update this package holds: %s (v%d)' % (
                romfs.nsp.display_version or '', romfs.nsp.version))
        say('RomFS: using %s in place' % romfs.path)
        if getattr(romfs.nsp, 'addons', None):
            say('DLC: this package also holds add-on content %s; install it with --install-dlc (the launcher does)'
                % ' '.join('%016x' % title for title in romfs.nsp.addons))
        return
    if os.path.exists(nup_marker): os.remove(nup_marker)
    if os.path.exists(nsp_marker): os.remove(nsp_marker)
    if os.path.exists(romfs_image): os.remove(romfs_image)
    # compare contents, not sizes: after a game update main.npdm (and sometimes an NSO) keeps its
    # size, and the runtime refuses an NSO whose build id differs from the recompiled one
    src = nxloader.find_exefs(entry)
    for n in os.listdir(src):
        s = os.path.join(src, n); d = os.path.join(ex, n)
        if not os.path.isfile(s): continue
        with open(s, 'rb') as fileobj: data = nxloader.nso_for_runtime(fileobj.read(), n)   # ZBIC segments unpacked, as for NUP/NSP input
        current = None
        if os.path.isfile(d):
            with open(d, 'rb') as fileobj: current = fileobj.read()
        if current != data:
            with open(d, 'wb') as fileobj: fileobj.write(data)
    # icon and title for the tool, if the dump has the control data (control/ or next to exefs/)
    root = os.path.dirname(os.path.normpath(src))
    for d in (root, os.path.join(root, 'control')):
        for name in ('control.nacp', 'icon_AmericanEnglish.dat', 'icon.jpg', 'icon.png'):
            s = os.path.join(d, name)
            if os.path.isfile(s): shutil.copyfile(s, os.path.join(datadir, name))
    if isinstance(romfs, str):
        dst = os.path.join(datadir, 'romfs')
        if os.path.abspath(romfs) != os.path.abspath(dst):
            first = not os.path.exists(dst)
            if first: say('Copying romfs (may take a while)...')
            if sys.platform.startswith('linux') and not shutil.which('rsync'):
                say('rsync is unavailable; using the built-in ROMFS copy fallback')
            n = sync_tree(romfs, dst)
            if n and not first: say('romfs: %d changed files copied' % n)


def copy_nxshader(outdir, say):
    """Stage bundled shader tools independently of development-only NVN build artifacts.
    Not for a game in SWR_GAMES (2026-12-02): run-game gives those the translator their runtime was checked with, from
    SWR_GAMES/translators (tools/translator.py); a copy per game drifted out of date."""
    src = os.path.join(HERE, 'tools', 'nxshader')
    if not os.path.isfile(os.path.join(src, 'nxs_live.py')): return
    try:
        sys.path.insert(0, os.path.join(HERE, 'tools')); import swrpaths
        games = os.path.realpath(swrpaths.GAMES); here = os.path.realpath(outdir)
        if here == games or here.startswith(games + os.sep): return
    except Exception: pass   # no swrpaths: copy as before
    dst = os.path.join(outdir, 'tools', 'nxshader')
    copied = sync_tree(src, dst)
    shutil.copyfile(os.path.join(RT, 'nvn', 'gfx', 'dmsh_abi.h'), os.path.join(dst, 'dmsh_abi.h'))
    with open(os.path.join(dst, 'python.path'), 'w', encoding='utf-8', newline='\n') as fileobj:
        fileobj.write(os.path.abspath(sys.executable) + '\n')
    if copied: say('Vulkan shader translator: %d files copied' % copied)


def shader_prebuild_wanted(ini, target_win, no_shaders):
    """Build-time shaders are for the Vulkan renderer (the NVN layer): the game's INI decides when it exists; a first build
    takes them when this engine has the layer. SWR_SHADER_PREBUILD=0/1 overrides."""
    env = os.environ.get('SWR_SHADER_PREBUILD', '')
    if no_shaders or env == '0': return False
    if env == '1': return True
    if not target_win: return False
    if os.path.isfile(ini):
        try:
            with open(ini, encoding='utf-8', errors='replace') as fileobj:
                for line in fileobj:
                    if line.strip().startswith('renderer='): return line.strip()[9:].strip() == 'vulkan'
        except OSError: pass
        return False
    return os.path.isfile(os.path.join(HERE, 'build', 'nvn', 'libnvn.a'))


def copy_profile(datadir, title_id, say):
    """The title's game profile (profiles/<title id>/game.tsv: what is known about the game, as data; nxnative's game.tsv
    format) into <game>_data/game.tsv, where the runtime reads it (runtime/profile.c). Rewritten on every build: the
    repository's profile is the source; a title without one runs on the general defaults."""
    src = os.path.join(HERE, 'profiles', '%016X' % title_id, 'game.tsv')
    dst = os.path.join(datadir, 'game.tsv')
    if not os.path.isfile(src):
        if os.path.exists(dst): os.remove(dst)
        return
    shutil.copyfile(src, dst)
    say('Game profile copied (profiles/%016X)' % title_id)


def copy_pipeline_seed(dst, title_id, say):
    """The pipelines a game is known to make (tools/nxshader/pipelines/<title id>.tsv: shader keys and render state, no
    game data), put where the runtime's prewarm reads them: a fresh build makes them while the game boots instead of
    one by one where each is first drawn."""
    src = os.path.join(HERE, 'tools', 'nxshader', 'pipelines', '%016X.tsv' % title_id)
    if not os.path.isfile(src): return
    os.makedirs(dst, exist_ok=True)
    out = os.path.join(dst, 'pipelines.tsv')   # the runtime's own list (vk_pipe.c manifest_path), read at start by its prewarm
    if os.path.exists(out): return            # a list this build made while it ran is kept: it names what this machine draws
    shutil.copyfile(src, out)
    say('Pipeline list for this game copied (made ahead when the game starts)')


def start_shader_prebuild(outdir, title, jobs, say):
    """tools/nxshader/nxs_prebuild.py on a thread beside the compile: every shader the game ships, translated now.
    -> the thread (join it before the build says it is done). A failure never fails the build: the game then
    translates its shaders while it runs, as before."""
    def work():
        try:
            sys.path.insert(0, os.path.join(HERE, 'tools', 'nxshader'))
            import nxs_prebuild
            nxs_prebuild.run(outdir, title, jobs=max(1, min(jobs, 4)), say=say)
        except Exception as e:
            say('shaders: not translated at build time (%s: %s); the game translates them while it runs' % (type(e).__name__, str(e)[:200]))
    thread = threading.Thread(target=work, name='shader prebuild', daemon=True)
    thread.start()
    return thread


def program_hints(path, mods, say=lambda message: None):
    """the execution hints (addresses the running game reported, <name>.hints) belong to one program: when the build is
    of another one (an update applied or taken back), the file is put aside under that program's id and the file of
    the program being built, if there is one from before, comes back. Hints of another version name addresses inside
    this one's functions, and a game built with them can stop at start (Pokemon Legends: Arceus did)."""
    code = hashlib.sha1(b''.join(bytes(m.build_id) for m in mods if not getattr(m, 'deferred', False))).hexdigest()[:16]
    stamp = path + '.for'
    try:
        with open(stamp) as fileobj: owner = fileobj.read().strip()
    except OSError:
        owner = code if os.path.exists(path) else None      # a hints file from before the stamp: it is this program's
    if owner and owner != code:
        if os.path.exists(path): os.replace(path, '%s.%s' % (path, owner))
        if os.path.exists('%s.%s' % (path, code)): os.replace('%s.%s' % (path, code), path)
        say('Execution hints: the last build was another version of the program; its hints were put aside')
    with open(stamp, 'w') as fileobj: fileobj.write(code + '\n')


def output_name(title):
    """the name of the executable, the code module and the data folder: ASCII letters, digits, '-', '_' and spaces.
    Accented letters lose their accent (Pokémon -> Pokemon): the runtime and the shader tools pass these paths
    between programs as bytes, and a name outside ASCII does not survive that on every system"""
    import unicodedata
    plain = unicodedata.normalize('NFKD', title)
    return ''.join(ch for ch in plain if ch.isascii() and (ch.isalnum() or ch in '-_ ')).strip() or 'Game'


def check_writable(*paths):
    # a running game locks its exe and dll: say so before spending minutes compiling
    for p in paths:
        if os.path.exists(p):
            try:
                with open(p, 'ab'): pass
            except OSError:
                raise SystemExit('%s is in use. Close the game and try again.' % p)


INI = """; %(title)s - SwitchRecomp settings
; This file is rewritten (organized, with every option explained) the first time the game starts.
[Display]
language=1
"""


def main():
    ap = argparse.ArgumentParser(description='Recompiles a Switch game into a native executable.')
    ap.add_argument('input', nargs='?', help='game folder (exefs/ + romfs/), .nup/.nsp package or .nro file')
    ap.add_argument('-o', '--out', help='output name (no extension)')
    ap.add_argument('--outdir', help='output folder')
    ap.add_argument('--cc', help='C compiler (gcc, clang, tcc, x86_64-w64-mingw32-gcc)')
    ap.add_argument('-O', default='2', help='optimization level (0-3)')
    ap.add_argument('--jobs', type=int, default=os.cpu_count() or 4)
    ap.add_argument('--chunk', type=int, default=30000, help='instructions per C file')
    ap.add_argument('--target', choices=['auto', 'win64', 'linux'], default='auto')
    ap.add_argument('--backend', choices=['auto', 'win32', 'x11', 'headless'], default='auto')
    ap.add_argument('--native', action='store_true', help='optimize for THIS processor (-march=native)')
    ap.add_argument('--no-build', action='store_true', help='only generate the C code and copy the game data')
    ap.add_argument('--no-shaders', action='store_true',
                    help='do not translate the shaders of the game during the build (Vulkan renderer): they are then translated while the game runs')
    ap.add_argument('--keep-c', action='store_true', help=argparse.SUPPRESS)   # the C is always kept, for rebuilds
    ap.add_argument('--interp-only', action='store_true', help='(diagnostics) no recompilation, everything interpreted')
    ap.add_argument('--runtime', help='use an already built runtime (.exe) instead of building it')
    ap.add_argument('--build-runtime', action='store_true', help='build bin/runtime_<target>_<backend> with GCC and exit')
    ap.add_argument('--install-dlc', nargs='+', metavar='PACKAGE',
                    help='install add-on content (.nsp .nsz .xci .xcz .nca) for the built game in --datadir and exit')
    ap.add_argument('--sync-dlc', nargs='*', metavar='PACKAGE',
                    help='make the add-on content of the built game in --datadir exactly that of these packages and exit')
    ap.add_argument('--remove-dlc', nargs='+', metavar='TITLE_OR_PACKAGE',
                    help='remove installed add-on content by title id or by its package and exit')
    ap.add_argument('--list-dlc', action='store_true', help='list the add-on content installed in --datadir and exit')
    ap.add_argument('--datadir', help="the built game's data folder (<outdir>/<name>_data), for the DLC options")
    ap.add_argument('--dlc-stub', action='store_true', help=argparse.SUPPRESS)   # diagnostics: license without data
    ap.add_argument('--update', metavar='PACKAGE',
                    help='apply a game update that is in a package of its own (.nsp .xci, or .nca with its .tik beside it) '
                         'to the NSP game being built: its code is recompiled, its data is read in place over the game\'s')
    ap.add_argument('--no-update', action='store_true',
                    help='build a combined package (game + update) without the update it holds')
    ap.add_argument('--update-info', nargs='+', metavar='PACKAGE',
                    help='say what each update package is (title, version) and exit; with the game\'s package as the '
                         'input, also check that the update belongs to it')
    ap.add_argument('-q', '--quiet', action='store_true')
    a = ap.parse_args()
    say = (lambda m: None) if a.quiet else (lambda m: print(m, flush=True))
    target_win = a.target == 'win64' or (a.target == 'auto' and sys.platform.startswith('win'))
    backend = a.backend if a.backend != 'auto' else ('win32' if target_win else 'x11')
    if a.build_runtime:
        cc = find_cc(a.cc, target_win)
        if not cc: raise SystemExit('C compiler not found: %s' % (a.cc or 'gcc'))
        out = runtime_path(target_win, backend)
        os.makedirs(os.path.dirname(out), exist_ok=True)
        check_writable(out)
        say('Compiling the runtime (%s) with %s...' % (backend, os.path.basename(cc)))
        build_runtime(cc, out, target_win, backend, say, a.O)
        say('Done: %s' % out)
        return
    if a.install_dlc or a.sync_dlc is not None or a.remove_dlc or a.list_dlc:
        import dlc
        datadir = a.datadir or (gamepaths.of(os.path.join(os.path.abspath(a.outdir), a.out)).data if a.outdir and a.out else None)
        if not datadir: ap.error('the DLC options need --datadir (or --outdir with -o)')
        errors = []
        try:
            for what in a.remove_dlc or []:
                if not dlc.remove(datadir, what, say): errors.append('%s is not installed' % what); say('DLC error: ' + errors[-1])
            if a.sync_dlc is not None: errors += dlc.sync(a.sync_dlc, datadir, say)[1]
            if a.install_dlc: errors += dlc.install(a.install_dlc, datadir, say, allow_stub=a.dlc_stub)[1]
            if a.list_dlc: dlc.describe(datadir, print)
        except (dlc.Error, OSError) as e:
            raise SystemExit('DLC error: %s' % e)
        if errors: raise SystemExit(1)
        return
    if a.update_info:
        import nca
        failed = 0
        for package in a.update_info:      # one line a package, for the launcher: tab-separated
            try:
                info = nca.update_info(package, game=a.input)
                print('UPDATE\t%s\t%016x\t%d\t%s' % (os.path.abspath(package), info['title_id'], info['version'], info['display']), flush=True)
            except (nca.Error, OSError, ValueError) as e:
                failed = 1; print('UPDATE error: %s' % e, flush=True)
        if failed: raise SystemExit(1)
        return
    if not a.input: ap.error('the game folder, .nup/.nsp package or .nro file is required')
    if a.update and a.no_update: ap.error('--update and --no-update exclude each other')
    # check the compiler first, not after minutes of translation
    cc = None
    if not a.no_build:
        cc = find_cc(a.cc, target_win)
        if not cc: raise SystemExit('C compiler not found: %s' % a.cc if a.cc else 'No C compiler found (gcc, clang or tcc).')
    say('SwitchRecomp - use your own copy of the game. No games or keys included.')
    try:
        mods, npdm, romfs = nxloader.load_program(a.input, update=a.update, embedded_update=not a.no_update)
    except (ValueError, OSError) as e:
        raise SystemExit('Cannot load the game: %s' % e)
    for m in mods:
        say('  %-8s %010X  code %.1f MB  .eh_frame functions %d' % (m.name, m.base, m.text[1] / 1048576.0, len(m.fde)))
    info = nxloader.parse_npdm(npdm)
    # a folder name is used as is ("Game v1.0" must not lose ".0"), a file loses its extension
    src_name = os.path.basename(os.path.normpath(a.input))
    if os.path.isfile(a.input): src_name = os.path.splitext(src_name)[0]
    title = a.out or (info['name'] if info['name'] not in ('Application', '') else None) or src_name
    title = output_name(title)
    outdir = os.path.abspath(a.outdir or os.getcwd())
    os.makedirs(outdir, exist_ok=True)
    base = os.path.join(outdir, title)
    exe = base + ('.exe' if target_win else '')
    modout = base + ('_code.dll' if target_win else '_code.so')
    gp = gamepaths.of(base)   # layout 2 when Add Game made <Title>/Game with its marker before this build
    for m in nxloader.captured_nros(mods, gp.nro):
        say('  %-8s %010X  code %.1f MB  (saved by an earlier run: the game decodes it at run time)' % (m.name, m.base, m.text[1] / 1048576.0))

    if not a.no_build: check_writable(exe, modout)
    hints = []
    hp = gp.hints
    program_hints(hp, mods, say)
    if os.path.exists(hp):
        with open(hp) as fi:
            for ln in fi:
                try: hints.append(int(ln.strip(), 16))
                except ValueError: pass
        say('Previous execution hints: %d' % len(hints))
    prog = codegen.Program(mods, hints)
    # the title's code patches (profiles/<title id>/patches.tsv, gamepatch.py), lifted into the generated C
    # patches-cheats.tsv: the cheats' sites (runtime/cheats.c), kept out of the title's own table
    prog.patches = gamepatch.load([os.path.join(HERE, 'profiles', '%016X' % info['title_id'], n) for n in ('patches.tsv', 'patches-cheats.tsv')], mods, say)
    if a.interp_only:
        prog.funcs = {}; prog.extra_entries = set()
    else:
        say('Analyzing the code...')
        prog.analyze(say)
    # the generated C and its objects. A separate update is another program: it gets a folder of its own, so that
    # applying an update and taking it back again each recompile once and after that only link
    build = base + '_build'
    applied = getattr(getattr(romfs, 'nsp', None), 'update_path', None)
    if applied: build += '_v%d' % romfs.nsp.version
    elif a.no_update and getattr(getattr(romfs, 'nsp', None), 'embedded_update', None): build += '_base'
    os.makedirs(build, exist_ok=True)
    if prog.patches.sites and prog.funcs:
        inside = set()
        for f in prog.funcs.values():
            for site in prog.patches.sites:
                if site in f.aset: inside.add(site)
        for site in sorted(set(prog.patches.sites) - inside):
            say('Patch site %x is in no recompiled function: it only takes effect once the game runs it and a rebuild picks it up' % site)
    say('Translating ARM64 to C...')
    if cc and is_tcc(cc): os.environ['SWR_SIMD_SPEC'] = '0'   # tcc: no always_inline folding, and no duplicate definitions at link
    files = gen_module(prog, mods, npdm, build, title, a.chunk, say)
    datadir = gp.data
    copy_data(mods, npdm, romfs, a.input, datadir, say)
    copy_profile(datadir, info['title_id'], say)
    copy_nxshader(outdir, say)
    want_shaders = shader_prebuild_wanted(gp.ini, target_win, a.no_shaders)   # before a first build writes its INI
    if not os.path.exists(gp.ini):
        os.makedirs(gp.settings, exist_ok=True)
        with open(gp.ini, 'w', encoding='utf-8') as fo: fo.write(INI % {'title': title})
    if a.no_build: return
    shaders = None
    if want_shaders:
        copy_pipeline_seed(gp.pipelines, info['title_id'], say)
        view = outdir
        if gp.layout == 2:
            import prepare_game; view = prepare_game.prebuild_view(base)
        shaders = start_shader_prebuild(view, title, a.jobs, say)
    say('Compiling with %s (-O%s, %d at a time)...' % (os.path.basename(cc), a.O, a.jobs))
    extra = []
    if a.native and not is_tcc(cc): extra.append('-march=native')
    if os.environ.get('SWR_CFLAGS') and not is_tcc(cc): extra += os.environ['SWR_CFLAGS'].split()   # e.g. -march for someone else's cpu
    objs = compile_all(files, cc, a.O, build, target_win, a.jobs, say, extra)
    say('Linking %s ...' % os.path.basename(modout))
    link_module(objs, cc, modout, target_win, say)
    place_runtime(cc, exe, target_win, backend, say, a.runtime)
    if not target_win: os.chmod(exe, 0o755)
    if shaders and shaders.is_alive():
        say('The game is built; its shaders are still being translated...')
    if shaders: shaders.join()
    say('Done: %s' % exe)


if __name__ == '__main__':
    main()
