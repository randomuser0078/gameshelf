"""e7 (2026-12-16): compiled objects are named by what they are made from, not where: the same runtime headers in another folder
(a Game Shelf update installs into a new folder) and the same compiler give the same object key, so a game's objects are reused."""
import os, shutil, sys, tempfile, unittest
HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, HERE)
import switchrecomp as sr


class ObjectSig(unittest.TestCase):
    def setUp(self):
        self.d = tempfile.mkdtemp()
        self.rts = []
        for name in ('GameShelf-20261216-aaaa/recomp/runtime', 'GameShelf-20270101-bbbb/recomp/runtime'):
            rt = os.path.join(self.d, name); os.makedirs(rt)
            for f in ('cpu.h', 'cpu_helpers.c'): shutil.copy(os.path.join(sr.RT, f), rt)
            self.rts.append(rt)

    def tearDown(self): shutil.rmtree(self.d)

    def flags(self, rt): return ['-O2', '-fwrapv', '-w', '-I', rt, '-fPIC']

    def test_same_headers_other_folder(self):
        a, b = (sr.object_sig('gcc', self.flags(rt), rt) for rt in self.rts)
        self.assertEqual(a, b)

    def test_header_change(self):
        with open(os.path.join(self.rts[1], 'cpu.h'), 'a') as f: f.write('\n/* changed */\n')
        a, b = (sr.object_sig('gcc', self.flags(rt), rt) for rt in self.rts)
        self.assertNotEqual(a, b)

    def test_flag_change(self):
        rt = self.rts[0]
        self.assertNotEqual(sr.object_sig('gcc', self.flags(rt), rt), sr.object_sig('gcc', self.flags(rt) + ['-O3'], rt))

    def test_compiler_path_same_compiler(self):
        gcc = shutil.which('gcc')
        if not gcc: self.skipTest('no gcc')
        rt = self.rts[0]
        self.assertEqual(sr.object_sig('gcc', self.flags(rt), rt), sr.object_sig(gcc, self.flags(rt), rt))


if __name__ == '__main__':
    unittest.main()
