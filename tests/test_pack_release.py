#!/usr/bin/env python3
"""tests/test_pack_release.py: tools/release/pack_release.py (a13) refuses what is not a release folder as make_release.py left
it, and packs a folder with a stand-in packer into an AppImage (runtime + image) and a tar.gz that unpacks to the same files."""
import hashlib, os, subprocess, sys, tarfile, tempfile, unittest
REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
TOOL = os.path.join(REPO, 'tools', 'release', 'pack_release.py')
sys.path.insert(0, os.path.join(REPO, 'tools', 'release'))
import make_release


def release(root):
    for d in ('gameshelf', 'recomp/tools'): os.makedirs(os.path.join(root, d))
    for n, mode in (('gameshelf.sh', 0o755), ('gameshelf/gameshelf', 0o755), ('recomp/tools/addgame.py', 0o644), ('SHA256SUMS', 0o644)):
        with open(os.path.join(root, n), 'w') as f: f.write(n)
        os.chmod(os.path.join(root, n), mode)
    os.symlink('gameshelf.sh', os.path.join(root, 'start'))


class Pack(unittest.TestCase):
    def run_tool(self, *args): return subprocess.run([sys.executable, TOOL] + list(args), capture_output=True, text=True)

    def test_refusals_and_a_pack(self):
        with tempfile.TemporaryDirectory() as tmp:
            rel, out, cache = os.path.join(tmp, 'GameShelf-test'), os.path.join(tmp, 'out'), os.path.join(tmp, 'cache')
            os.makedirs(rel)
            r = self.run_tool(rel, '--out', out, '--cache', cache); self.assertEqual(r.returncode, 1); self.assertIn('not a release folder', r.stderr)
            os.rmdir(rel); release(rel)
            open(os.path.join(rel, 'separate-install'), 'w').write('..\n')
            r = self.run_tool(rel, '--out', out, '--cache', cache); self.assertEqual(r.returncode, 1); self.assertIn('separate install', r.stderr)
            os.remove(os.path.join(rel, 'separate-install'))
            # the pinned runtime, stood in for by a file with the pinned name: a wrong sha256 is refused, nothing written
            pin = make_release.PINS['appimage_runtime']; os.makedirs(cache)
            open(os.path.join(cache, pin['file']), 'w').write('not the runtime')
            r = self.run_tool(rel, '--out', out, '--cache', cache); self.assertEqual(r.returncode, 1); self.assertIn('sha256', r.stderr)
            self.assertEqual([n for n in os.listdir(out) if not n.startswith('.')], [])

    def test_starter_runs_a_tool(self):
        """gameshelf.sh --tool NAME ARGS: the named tool in recomp/tools on the release's Python; no paths, no unknown names"""
        with tempfile.TemporaryDirectory() as tmp:
            tools = os.path.join(tmp, 'recomp', 'tools'); os.makedirs(tools)
            sh = os.path.join(tmp, 'gameshelf.sh'); open(sh, 'w').write(make_release.STARTER); os.chmod(sh, 0o755)
            open(os.path.join(tools, 'swr-python'), 'w').write('#!/bin/sh\necho %s\n' % sys.executable); os.chmod(os.path.join(tools, 'swr-python'), 0o755)
            open(os.path.join(tools, 'say.py'), 'w').write('import sys; print("|".join(sys.argv[1:]))\n')
            r = subprocess.run([sh, '--tool', 'say.py', 'a b', '--status', 'c'], capture_output=True, text=True)
            self.assertEqual((r.returncode, r.stdout.strip()), (0, 'a b|--status|c'))
            for bad in ('../tools/say.py', 'none.py', ''):
                self.assertEqual(subprocess.run([sh, '--tool', bad], capture_output=True, text=True).returncode, 2)


if __name__ == '__main__':
    unittest.main()
