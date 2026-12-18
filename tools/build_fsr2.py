"""build_fsr2: compiles FSR 2's GLSL passes (runtime/nvn/vk/third_party/fsr2/shaders) with glslang and writes the shader table its Vulkan
backend asks for (fsr2GetPermutationBlobByIndexVK, vk/shaders/ffx_fsr2_shaders_vk.h) as <out>/ffx_fsr2_shaders_vk.cpp.

AMD builds that table with its own Windows-only shader compiler (FidelityFX-SC, which runs glslang and adds reflection); this does
the same with glslang and reads the bindings (name, set 1 binding, kind) from the SPIR-V itself. Only full precision is built: a
request for the wave64 permutation gets the same shader (wave64 is a pipeline setting, not code). FP16 (FFX_HALF=1) is built too: AMD's
backend asks for it where the device has shaderFloat16 except on NVIDIA (on the Radeon 890M it is the difference between FSR 2 fitting in
a 60 FPS frame or not); a pass whose FP16 build fails (the luminance pyramid's, with glslang) gets its full-precision shader.
Every combination of the five options that change the code (Lanczos LUT, HDR input, low-res / jittered motion vectors, inverted
depth; sharpening for the accumulate pass) is compiled; identical results are stored once.

    python tools/build_fsr2.py <out folder> [glslang]      (tools/build_nvn.py calls build(); it rebuilds only when a source changed)
"""
import concurrent.futures as cf, glob, hashlib, os, struct, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, 'runtime', 'nvn', 'vk', 'third_party', 'fsr2', 'shaders')
# FfxFsr2Pass order (ffx_fsr2_interface.h) -> the GLSL file
PASSES = ['depth_clip', 'reconstruct_previous_depth', 'lock', 'accumulate', 'accumulate', 'rcas', 'compute_luminance_pyramid', 'autogen_reactive', 'tcr_autogen']
OPTS = ['FFX_FSR2_OPTION_REPROJECT_USE_LANCZOS_TYPE', 'FFX_FSR2_OPTION_HDR_COLOR_INPUT', 'FFX_FSR2_OPTION_LOW_RESOLUTION_MOTION_VECTORS',
        'FFX_FSR2_OPTION_JITTERED_MOTION_VECTORS', 'FFX_FSR2_OPTION_INVERTED_DEPTH', 'FFX_FSR2_OPTION_APPLY_SHARPENING']   # bits 0-5 of the permutation options
VERSION = 3


def reflect(spv):
    """-> (storage images, sampled images, uniform buffers): each [(name, binding)] of the set-1 resources, sorted by binding"""
    w = struct.unpack('<%dI' % (len(spv) // 4), spv)
    names, binding, dset, types, ptrs, varz = {}, {}, {}, {}, {}, []
    i = 5
    while i < len(w):
        n, op = w[i] >> 16, w[i] & 0xffff
        a = w[i + 1:i + n]
        if op == 5: names[a[0]] = bytes(b for x in a[1:] for b in struct.pack('<I', x)).split(b'\0')[0].decode()
        elif op == 71 and len(a) >= 3 and a[1] == 33: binding[a[0]] = a[2]
        elif op == 71 and len(a) >= 3 and a[1] == 34: dset[a[0]] = a[2]
        elif op == 25: types[a[0]] = ('image', a[6])          # OpTypeImage: id, sampled type, dim, depth, arrayed, MS, Sampled (1 sampled, 2 storage, 0 = at run time)
        elif op == 26: types[a[0]] = ('sampler', 0)
        elif op == 30: types[a[0]] = ('struct', 0)
        elif op in (28, 29): types[a[0]] = types.get(a[1], ('?', 0))   # arrays: their element
        elif op == 32: ptrs[a[0]] = (a[1], a[2])             # OpTypePointer: storage class, type
        elif op == 59: varz.append((a[1], a[0], a[2]))        # OpVariable: id, type, storage class
        i += n
    st, sa, ub = [], [], []
    for vid, ptype, sc in varz:
        if dset.get(vid) != 1 or vid not in binding: continue
        kind = types.get(ptrs.get(ptype, (0, 0))[1], ('?', 0))
        entry = (names.get(vid, ''), binding[vid])
        if kind == ('image', 2): st.append(entry)
        elif kind in (('image', 0), ('image', 1)): sa.append(entry)   # 0: decided at run time (texelFetch-only textures); storage images are always 2
        elif kind[0] == 'struct' and sc == 2: ub.append(entry)
        else: raise SystemExit('fsr2: %s binding %d: unexpected kind %s' % (entry[0], entry[1], kind))
    return sorted(st, key=lambda e: e[1]), sorted(sa, key=lambda e: e[1]), sorted(ub, key=lambda e: e[1])


def compile1(glslang, name, opts, tmp, half=0):
    out = os.path.join(tmp, '%s-%02x-h%d.spv' % (name, opts, half))
    cmd = [glslang, '-V', '--target-env', 'vulkan1.1', '-S', 'comp', '-e', 'main', '-DFFX_GPU=1', '-DFFX_GLSL=1', '-DFFX_HALF=%d' % half]
    cmd += ['-D%s=%d' % (o, (opts >> b) & 1) for b, o in enumerate(OPTS)] + ['-o', out, os.path.join(SRC, 'ffx_fsr2_%s_pass.glsl' % name)]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode and half: return None   # this pass has no FP16 build: the full-precision one serves
    if r.returncode: raise SystemExit('fsr2: glslang failed on %s options %#x:\n%s' % (name, opts, (r.stdout + r.stderr)[-2000:]))
    with open(out, 'rb') as f: return f.read()


def sources_stamp():
    h = hashlib.sha256(b'%d' % VERSION)
    for p in sorted(glob.glob(os.path.join(SRC, '*'))) + [os.path.abspath(__file__)]:
        with open(p, 'rb') as f: h.update(os.path.basename(p).encode() + f.read())
    return h.hexdigest()


def build(out_dir, glslang='glslang', jobs=8):
    """→ the .cpp path; compiled again only when the shaders or this generator changed"""
    cpp = os.path.join(out_dir, 'ffx_fsr2_shaders_vk.cpp')
    stamp = sources_stamp()
    try:
        with open(cpp, encoding='utf-8') as f:
            if f.readline().strip() == '// stamp ' + stamp: return cpp
    except OSError: pass
    tmp = os.path.join(out_dir, 'fsr2_spv'); os.makedirs(tmp, exist_ok=True)
    work = []
    for p, name in enumerate(PASSES):
        for opts in range(64):
            sharpen = (opts >> 5) & 1
            if sharpen != (1 if p == 4 else 0): continue   # ACCUMULATE_SHARPEN is the only pass with sharpening on
            work += [(p, name, opts, 0), (p, name, opts, 1)]
    with cf.ThreadPoolExecutor(jobs) as ex:
        blobs = list(ex.map(lambda w: compile1(glslang, w[1], w[2], tmp, w[3]), work))
    full = {(p, opts): b for (p, name, opts, half), b in zip(work, blobs) if not half}
    uniq, table, nohalf = {}, {}, set()
    for (p, name, opts, half), b in zip(work, blobs):
        if b is None: b = full[(p, opts)]; nohalf.add(name)
        k = hashlib.sha256(b).hexdigest()
        if k not in uniq: uniq[k] = (len(uniq), b, reflect(b))
        table[(p, half, opts & 0x1f)] = uniq[k][0]
    L = ['// stamp ' + stamp, '// generated by tools/build_fsr2.py from runtime/nvn/vk/third_party/fsr2/shaders (FSR 2.2.1, MIT): do not edit',
         '#include <stdint.h>', '#include "ffx_fsr2_shaders_vk.h"', 'extern "C" int vkfsr_half_ok(void);   // vk_replay.c', '']
    for idx, b, (st, sa, ub) in sorted(uniq.values()):
        words = struct.unpack('<%dI' % (len(b) // 4), b)
        L.append('static const uint32_t s%d_spv[%d] = {' % (idx, len(words)))
        L += ['  ' + ','.join('0x%08x' % x for x in words[j:j + 12]) + ',' for j in range(0, len(words), 12)]
        L.append('};')
        for tag, lst in (('st', st), ('sa', sa), ('ub', ub)):
            if lst:
                L.append('static const char *s%d_%sn[] = {%s};' % (idx, tag, ', '.join('"%s"' % n for n, _ in lst)))
                L.append('static const uint32_t s%d_%sb[] = {%s};' % (idx, tag, ', '.join(str(bd) for _, bd in lst)))
    L.append('')
    L.append('static const Fsr2ShaderBlobVK k_blobs[] = {')
    for idx, b, (st, sa, ub) in sorted(uniq.values()):
        ref = lambda tag, lst: ('s%d_%sn, s%d_%sb' % (idx, tag, idx, tag)) if lst else 'NULL, NULL'
        L.append('  {(const uint8_t *)s%d_spv, %d, %d, %d, %d, %s, %s, %s},' % (idx, len(b), len(st), len(sa), len(ub), ref('st', st), ref('sa', sa), ref('ub', ub)))
    L.append('};')
    L.append('static const uint16_t k_table[%d][2][32] = {' % len(PASSES))
    for p in range(len(PASSES)):
        L.append('  {{%s}, {%s}},' % (', '.join(str(table[(p, 0, o)]) for o in range(32)), ', '.join(str(table[(p, 1, o)]) for o in range(32))))
    L.append('};')
    L.append('')
    L.append('// wave64 requests get the same code; FP16 (bit 7) its own build where there is one (see tools/build_fsr2.py)')
    L.append('Fsr2ShaderBlobVK fsr2GetPermutationBlobByIndexVK(FfxFsr2Pass passId, uint32_t o) {')
    L.append('    if ((unsigned)passId >= %du) { Fsr2ShaderBlobVK z = {0}; return z; }' % len(PASSES))
    L.append('    if (!vkfsr_half_ok()) o &= ~0x80u;   // the FP16 builds use Int16: only on a device that enabled shaderInt16')
    L.append('    return k_blobs[k_table[passId][(o >> 7) & 1][o & 0x1f]];')
    L.append('}')
    os.makedirs(out_dir, exist_ok=True)
    with open(cpp + '.tmp', 'w', encoding='utf-8') as f: f.write('\n'.join(L) + '\n')
    os.replace(cpp + '.tmp', cpp)
    print('fsr2: %d shaders compiled, %d distinct%s -> %s' % (len(work), len(uniq), (' (no FP16 build: %s)' % ', '.join(sorted(nohalf))) if nohalf else '', cpp))
    return cpp


if __name__ == '__main__':
    if len(sys.argv) < 2: sys.exit(__doc__)
    build(sys.argv[1], sys.argv[2] if len(sys.argv) > 2 else 'glslang')
