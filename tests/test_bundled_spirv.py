"""The bundled SPIRV-Tools (tools/nxshader/spirv_bin, 2026-12-02): it runs, it stays within the older-Linux floor (glibc 2.35,
checklist a8), it needs nothing but libc, and a copy that can't run falls through to the next one. python3 -m unittest tests/test_bundled_spirv.py"""
import os, re, shutil, subprocess, sys, unittest

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
import importlib.util   # by its path: tools/ has a module of the same name, and a full test run may have loaded that one first
_spec = importlib.util.spec_from_file_location('nxshader_s2r_paths', os.path.join(REPO, 'tools', 'nxshader', 's2r_paths.py'))
P = importlib.util.module_from_spec(_spec); _spec.loader.exec_module(P)

BIN = os.path.join(REPO, 'tools', 'nxshader', 'spirv_bin')
FLOOR = (2, 35)


class BundledSpirv(unittest.TestCase):
    def test_runs_and_is_found_first(self):
        for n in ('spirv-opt', 'spirv-val'):
            p = os.path.join(BIN, n)
            self.assertTrue(os.access(p, os.X_OK), p)
            self.assertEqual(subprocess.run([p, '--version'], capture_output=True).returncode, 0)
            if not os.environ.get('NXSHADER_TOOLS'):
                self.assertEqual(P.spirv_tool(n), p)

    @unittest.skipUnless(shutil.which('objdump'), 'objdump (binutils) not installed')
    def test_older_linux_floor(self):
        for n in ('spirv-opt', 'spirv-val'):
            p = os.path.join(BIN, n)
            syms = subprocess.run(['objdump', '-T', p], capture_output=True, text=True).stdout
            vers = [tuple(int(x) for x in v.split('.')) for v in re.findall(r'GLIBC_([0-9.]+)', syms)]
            self.assertLessEqual(max(vers), FLOOR, '%s needs glibc %s' % (n, '.'.join(map(str, max(vers)))))
            needed = set(re.findall(r'NEEDED\s+(\S+)', subprocess.run(['objdump', '-p', p], capture_output=True, text=True).stdout))
            self.assertLessEqual(needed, {'libc.so.6', 'libm.so.6', 'ld-linux-x86-64.so.2'}, n)

    def test_a_copy_that_cannot_run_is_skipped(self):
        p = os.path.join(BIN, 'spirv-opt')
        saved = dict(P._BUNDLED_RUNS)
        try:
            P._BUNDLED_RUNS[p] = False   # as on a system too old for it
            self.assertIsNone(P.bundled_spirv('spirv-opt'))
            self.assertNotEqual(P.spirv_tool('spirv-opt'), p)
        finally:
            P._BUNDLED_RUNS.clear(); P._BUNDLED_RUNS.update(saved)


if __name__ == '__main__':
    unittest.main()
