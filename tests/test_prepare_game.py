"""prepare_game (2026-12-03): what a game has ready before it is played. python3 -m unittest tests/test_prepare_game.py"""
import os, shutil, sys, tempfile, unittest
from unittest import mock

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(REPO, 'tools'))
import prepare_game


class Settings(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix='s2r-prepare-test-')
        self.exe = os.path.join(self.tmp, 'Game')
        os.makedirs(self.exe + '_data')

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def test_game_tsv_then_env_file_then_process(self):
        # the order the runtime applies them: the profile, the person's .env, then the environment it was started with
        with open(self.exe + '_data/game.tsv', 'w') as f:
            f.write('title\tGame\nenv\tNXRT_VK_ASYNC_MIN 16\nenv\tNXRT_VK_ASTC_PACK_MB 60000\n')
        with open(self.exe + '.env', 'w') as f:
            f.write('# mine\nNXRT_VK_ASTC_PACK_MB="50000"\n')
        clean = {k: v for k, v in os.environ.items() if not k.startswith('NXRT_VK_')}
        with mock.patch.dict(os.environ, clean, clear=True):
            s = prepare_game.game_settings(self.exe)
            self.assertEqual(s['NXRT_VK_ASYNC_MIN'], '16')
            self.assertEqual(s['NXRT_VK_ASTC_PACK_MB'], '50000')
            os.environ['NXRT_VK_ASTC_PACK_MB'] = '1000'
            self.assertEqual(prepare_game.game_settings(self.exe)['NXRT_VK_ASTC_PACK_MB'], '1000')

    def test_no_pack_means_nothing_to_prepare(self):
        with open(self.exe + '.env', 'w') as f: f.write('NXRT_VK_ASTC_PACK=0\n')
        said = []
        self.assertTrue(prepare_game.textures(self.exe, 1, said.append))
        self.assertIn('NXRT_VK_ASTC_PACK=0', said[0])
        self.assertFalse(os.path.exists(prepare_game.state_path(self.exe)))

    def test_state_is_kept_per_part(self):
        prepare_game.save_state(self.exe, {'shaders': {'x': 1}})
        s = prepare_game.load_state(self.exe); s['textures'] = {'y': 2}; prepare_game.save_state(self.exe, s)
        self.assertEqual(prepare_game.load_state(self.exe), {'shaders': {'x': 1}, 'textures': {'y': 2}})


if __name__ == '__main__':
    unittest.main()
