"""tools/translator.py (which translator a game runs) and nxs_front.native_exe (the native translator build): 2026-12-02.
Runs on temporary folders only: python3 -m unittest tests/test_translator.py"""
import json, os, shutil, stat, sys, tempfile, unittest

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(REPO, 'tools')); sys.path.insert(0, os.path.join(REPO, 'tools', 'nxshader'))
import translator as T
import nxs_front as F


def fake_translator(folder, tag):
    os.makedirs(folder, exist_ok=True)
    with open(os.path.join(folder, 'nxs_live.py'), 'w') as f: f.write('# %s\n' % tag)
    with open(os.path.join(folder, 'python.path'), 'w') as f: f.write('/ignored\n')   # not part of the hash
    return T._hash(T._files(folder))


class Lookup(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix='s2r-translator-test-')
        self.saved = (T.ROOT, T.RAN_WITH, T.CHECKS, T.SRC, T.ABI_H)
        T.ROOT = os.path.join(self.tmp, 'translators'); T.RAN_WITH = os.path.join(T.ROOT, 'ran-with.json')
        T.CHECKS = os.path.join(self.tmp, 'runtime-checks.json')
        T.SRC = os.path.join(self.tmp, 'repo-nxshader'); T.ABI_H = os.path.join(self.tmp, 'no-abi.h')
        self.repo_h = fake_translator(T.SRC, 'repo')

    def tearDown(self):
        T.ROOT, T.RAN_WITH, T.CHECKS, T.SRC, T.ABI_H = self.saved
        shutil.rmtree(self.tmp)

    def seal(self, tag):
        src = os.path.join(self.tmp, 'src-' + tag); fake_translator(src, tag)
        return T.adopt(src)[0]

    def checks(self, d):
        with open(T.CHECKS, 'w') as f: json.dump(d, f)

    def test_fresh_install_gets_the_repository_translator_sealed(self):
        p, why = T.for_runtime('Game', 'a' * 32)
        self.assertEqual(os.path.basename(p), self.repo_h)
        self.assertIn('unchecked', why)
        self.assertTrue(T.verify(self.repo_h))

    def test_checked_pair_wins(self):
        a, b = self.seal('a'), self.seal('b')
        self.checks({'r1' * 16: {'date': '1', 'translator': a, 'translators': {a: 'pass'}},
                     'r2' * 16: {'date': '2', 'translator': b, 'translators': {b: 'pass'}}})
        T.record_ran_with('Game', 'r1' * 16, b)
        p, why = T.for_runtime('Game', 'r1' * 16)
        self.assertEqual(os.path.basename(p), a); self.assertIn('checked with', why)

    def test_ran_with_for_a_rollback_runtime(self):
        a, old = self.seal('a'), self.seal('old')
        self.checks({'r1' * 16: {'date': '1', 'translator': a, 'translators': {a: 'pass'}}})
        T.record_ran_with('Game', 'r0' * 16, old)
        self.assertEqual(os.path.basename(T.for_runtime('Game', 'r0' * 16)[0]), old)
        # another game with the same runtime md5 did not run it with that translator: the newest checked one
        self.assertEqual(os.path.basename(T.for_runtime('Other', 'r0' * 16)[0]), a)

    def test_newest_checked_skips_failed_and_missing(self):
        a, b = self.seal('a'), self.seal('b')
        self.checks({'r1' * 16: {'date': '1', 'translator': a, 'translators': {a: 'pass'}},
                     'r2' * 16: {'date': '2', 'translator': b, 'translators': {b: 'fail'}},
                     'r3' * 16: {'date': '3', 'translator': 'f' * 16, 'translators': {'f' * 16: 'pass'}}})
        self.assertEqual(T.newest_checked(), a)

    def test_changed_translator_is_not_used(self):
        a, b = self.seal('a'), self.seal('b')
        self.checks({'r1' * 16: {'date': '1', 'translator': a, 'translators': {a: 'pass'}},
                     'r2' * 16: {'date': '2', 'translator': b, 'translators': {b: 'pass'}}})
        with open(os.path.join(T.path_for(b), 'nxs_live.py'), 'a') as f: f.write('# edited by hand\n')
        p, why = T.for_runtime('Game', 'r2' * 16)
        self.assertEqual(os.path.basename(p), a); self.assertIn('missing or was changed', why)

    def test_adopt_is_idempotent_and_ignores_python_path(self):
        src = os.path.join(self.tmp, 'copy'); h = fake_translator(src, 'x')
        self.assertEqual(T.adopt(src)[0], h)
        with open(os.path.join(src, 'python.path'), 'w') as f: f.write('/other\n')
        self.assertEqual(T.adopt(src)[0], h)


class NativeExe(unittest.TestCase):
    def setUp(self): self.tmp = tempfile.mkdtemp(prefix='s2r-native-test-')
    def tearDown(self): shutil.rmtree(self.tmp)

    def put(self, data, mode=0o755):
        p = os.path.join(self.tmp, 'dmsh_xlate.exe' if sys.platform == 'win32' else 'dmsh_xlate')
        with open(p, 'wb') as f: f.write(data)
        os.chmod(p, mode); return p

    @unittest.skipIf(sys.platform == 'win32', 'Linux layout')
    def test_elf_executable(self):
        p = self.put(b'\x7fELF' + b'\0' * 60)
        self.assertEqual(F.native_exe(self.tmp), p)

    @unittest.skipIf(sys.platform == 'win32', 'Linux layout')
    def test_macos_build_and_non_executable_are_ignored(self):
        self.put(b'\xca\xfe\xba\xbe' + b'\0' * 60)   # nxnative's universal macOS binary
        self.assertIsNone(F.native_exe(self.tmp))
        self.put(b'\x7fELF' + b'\0' * 60, mode=0o644)
        self.assertIsNone(F.native_exe(self.tmp))

    def test_missing(self):
        self.assertIsNone(F.native_exe(self.tmp))

    def test_repository_translator_is_native(self):
        self.assertIsNotNone(F.native_exe(os.path.join(REPO, 'tools', 'nxshader', 'xlate_bin')))


if __name__ == '__main__':
    unittest.main()
