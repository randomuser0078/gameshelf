"""nxs_spv.Module.ensure_glsl (2026-12-03): mesh_stage needs the GLSL.std.450 import for UMin; a task shader that used no GLSL math had none
and failed with StopIteration (Ocarina 2d3240242e2ec411, 5d3a096025e375a1). python3 -m unittest tests/test_nxs_spv_glsl.py"""
import os, struct, subprocess, sys, tempfile, unittest

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(REPO, 'tools', 'nxshader'))
import nxs_spv as S

VAL = os.path.join(REPO, 'tools', 'nxshader', 'spirv_bin', 'spirv-val')


def module(with_import):
    """a minimal valid compute module (an empty main), with or without the GLSL import"""
    w = [S.MAGIC, 0x00010300, 0, 10, 0]
    w += [2 << 16 | S.OpCapability, 1]                                     # Shader
    if with_import:
        name = S.encode_string('GLSL.std.450'); w += [(2 + len(name)) << 16 | S.OpExtInstImport, 9] + name
    w += [3 << 16 | S.OpMemoryModel, 0, 1]                                 # Logical GLSL450
    name = S.encode_string('main'); w += [(3 + len(name)) << 16 | S.OpEntryPoint, 5, 1] + name
    w += [6 << 16 | S.OpExecutionMode, 1, 17, 1, 1, 1]                     # LocalSize 1 1 1
    w += [2 << 16 | 19, 2, 3 << 16 | 33, 3, 2]                             # void, fn type
    w += [5 << 16 | 54, 2, 1, 0, 3, 2 << 16 | 248, 4, 1 << 16 | 253, 1 << 16 | 56]   # main: label, return, end
    return S.Module(struct.pack('<%dI' % len(w), *w))


class EnsureGlsl(unittest.TestCase):
    def test_existing_import_is_returned_unchanged(self):
        m = module(True); before = m.bytes()
        self.assertEqual(m.ensure_glsl(), 9)
        self.assertEqual(m.bytes(), before)

    def test_missing_import_is_added_before_memory_model(self):
        m = module(False)
        rid = m.ensure_glsl()
        self.assertEqual(rid, 10); self.assertEqual(m.header[3], 11)
        ops = [x[0] & 0xffff for x in m.ins]
        self.assertEqual(ops.index(S.OpExtInstImport) + 1, ops.index(S.OpMemoryModel))
        self.assertEqual(m.ensure_glsl(), rid)                             # found, not added twice

    @unittest.skipUnless(os.access(VAL, os.X_OK), 'spirv-val not built')
    def test_result_validates(self):
        m = module(False); m.ensure_glsl()
        with tempfile.NamedTemporaryFile(suffix='.spv') as f:
            f.write(m.bytes()); f.flush()
            r = subprocess.run([VAL, '--target-env', 'vulkan1.3', f.name], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == '__main__':
    unittest.main()
