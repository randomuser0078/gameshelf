"""tools/setup_check.py (2026-12-02): the first-run checks. python3 -m unittest tests/test_setup_check.py"""
import json, os, shutil, subprocess, sys, tempfile, unittest

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(REPO, 'tools'))
import setup_check as S


class SetupCheck(unittest.TestCase):
    def setUp(self): self.tmp = tempfile.mkdtemp(prefix='s2r-setupcheck-test-')
    def tearDown(self): shutil.rmtree(self.tmp)

    def elf(self, *versions):
        p = os.path.join(self.tmp, 'bin')
        with open(p, 'wb') as f: f.write(b'\x7fELF' + b''.join(b'\x00GLIBC_%s\x00' % v.encode() for v in versions) + b'\x00GLIBCXX_3.4.30\x00')
        return p

    def test_newest_glibc_symbol(self):
        self.assertEqual(S.glibc_needed(self.elf('2.2.5', '2.34', '2.43', '2.4')), '2.43')   # numeric, not text order
        self.assertEqual(S.glibc_needed(self.elf()), '')
        self.assertEqual(S.glibc_needed(os.path.join(self.tmp, 'none')), '')

    def test_runtime_too_new_for_this_system(self):
        old = S.RUNTIME
        try:
            S.RUNTIME = self.elf('2.34', '2.43')
            self.assertEqual(S.c_runtime('2.39')['state'], 'missing')
            self.assertEqual(S.c_runtime('2.43')['state'], 'ok')
            self.assertEqual(S.c_runtime('2.44')['state'], 'ok')
            S.RUNTIME = os.path.join(self.tmp, 'none')
            self.assertEqual(S.c_runtime('2.44')['state'], 'missing')
        finally: S.RUNTIME = old

    def test_processor_needs_x86_64_v3(self):
        # checklist a9 (2026-12-03): AVX2, FMA, F16C, POPCNT; the first CPU's flags; no install offered for it
        def cpuinfo(flags, model='Test CPU'):
            p = os.path.join(self.tmp, 'cpuinfo')
            with open(p, 'w') as f: f.write('processor\t: 0\nmodel name\t: %s\nflags\t\t: %s\n\nprocessor\t: 1\nflags\t\t: avx2 fma f16c popcnt\n' % (model, flags))
            return p
        old = os.environ.pop('SWR_CPU_PRETEND_MISSING', None)
        try:
            ok = S.c_processor(cpuinfo('fpu sse4_2 popcnt avx f16c fma avx2 bmi2', 'AMD Ryzen 9 8945HS'))
            self.assertEqual((ok['state'], ok['for']), ('ok', 'play'))
            self.assertIn('AMD Ryzen 9 8945HS', ok['detail'])
            sandy = S.c_processor(cpuinfo('fpu sse4_2 popcnt avx', 'Intel Core i5-2500'))   # 2011: AVX but not AVX2
            self.assertEqual(sandy['state'], 'missing')
            self.assertIn('AVX2, FMA, F16C', sandy['detail']); self.assertNotIn('POPCNT', sandy['detail'])
            self.assertIn('Haswell', sandy['fix'])
            os.environ['SWR_CPU_PRETEND_MISSING'] = 'fma'
            self.assertEqual(S.c_processor(cpuinfo('popcnt f16c fma avx2'))['detail'], 'Test CPU lacks FMA')
            self.assertEqual(S.c_processor()['id'], 'processor')   # this PC's own /proc/cpuinfo reads
        finally:
            os.environ.pop('SWR_CPU_PRETEND_MISSING', None)
            if old is not None: os.environ['SWR_CPU_PRETEND_MISSING'] = old

    def test_a_broken_check_does_not_hide_the_rest(self):
        old = S.c_spirv
        def broken(): raise RuntimeError('boom')
        try:
            S.c_spirv = broken
            r = S.run()
        finally: S.c_spirv = old
        ids = [c['title'] for c in r['checks']]
        self.assertIn('broken', ids); self.assertGreaterEqual(len(r['checks']), 9)
        self.assertTrue(all(c['state'] in ('ok', 'missing', 'warn', 'info') for c in r['checks']))

    def test_json_output(self):
        r = subprocess.run([sys.executable, os.path.join(REPO, 'tools', 'setup_check.py'), '--json'], capture_output=True, text=True, timeout=120)
        d = json.loads(r.stdout)
        self.assertEqual(r.returncode, 0 if d['ok'] else 1)
        self.assertEqual({'ok', 'can_add', 'glibc', 'installer', 'checks'}, set(d))
        self.assertIn('manager', d['installer'])
        for c in d['checks']: self.assertEqual({'id', 'title', 'state', 'detail', 'fix', 'for'}, set(c) - {'packages'})

    def test_missing_only_blocks_play_when_needed_for_play(self):
        r = S.run()
        play_missing = [c for c in r['checks'] if c['state'] == 'missing' and c['for'] == 'play']
        self.assertEqual(r['ok'], not play_missing)
        if not r['ok']: self.assertFalse(r['can_add'])

    # ---- installing (2026-12-02): which manager, which packages; the tool itself never installs ----
    def inst(self, rel, have=('apt-get', 'pacman', 'dnf', 'zypper', 'pkexec'), ostree=False):
        return S.installer(rel, which=lambda n: '/usr/bin/' + n if n in have else None, exists=lambda p: ostree)

    def test_installer_per_distribution(self):
        self.assertEqual(self.inst({'ID': 'ubuntu', 'ID_LIKE': 'debian'})['manager'], 'apt')
        self.assertEqual(self.inst({'ID': 'linuxmint', 'ID_LIKE': 'ubuntu debian'})['manager'], 'apt')
        self.assertEqual(self.inst({'ID': 'arch'})['manager'], 'pacman')
        self.assertEqual(self.inst({'ID': 'cachyos', 'ID_LIKE': 'arch'})['manager'], 'pacman')
        self.assertEqual(self.inst({'ID': 'fedora'})['manager'], 'dnf')
        self.assertEqual(self.inst({'ID': 'opensuse-tumbleweed', 'ID_LIKE': 'opensuse suse'})['manager'], 'zypper')
        a = self.inst({'ID': 'arch'})
        self.assertEqual((a['pkexec'], a['argv']), ('/usr/bin/pkexec', ['/usr/bin/pacman', '-S', '--needed', '--noconfirm']))

    def test_no_installing_where_it_does_not_belong(self):
        self.assertEqual(self.inst({'ID': 'steamos', 'ID_LIKE': 'arch'})['manager'], '')            # read-only
        self.assertEqual(self.inst({'ID': 'fedora'}, ostree=True)['manager'], '')                   # Silverblue / Atomic
        self.assertEqual(self.inst({'ID': 'nixos'})['manager'], '')
        self.assertEqual(self.inst({'ID': 'gentoo'})['manager'], '')                                # unknown: steps only
        self.assertEqual(self.inst({})['manager'], '')
        self.assertEqual(self.inst({'ID': 'ubuntu'}, have=('pkexec',))['manager'], '')              # no apt-get
        u = self.inst({'ID': 'ubuntu'}, have=('apt-get',))                                         # no pkexec: command only
        self.assertEqual((u['manager'], u['pkexec'], u['argv']), ('apt', '', []))

    def test_packages_for_each_need(self):
        cards = [{'vendor': 'AMD', 'vulkan': ''}, {'vendor': 'NVIDIA', 'vulkan': ''}, {'vendor': 'Intel', 'vulkan': 'intel_icd.json'}]
        need = lambda id, state='missing', detail='': S.needs_for({'id': id, 'state': state, 'detail': detail}, cards)
        self.assertEqual(need('spirv'), ['spirv-tools'])
        self.assertEqual(need('spirv', 'ok'), [])
        self.assertEqual(need('vulkan'), ['loader'])
        self.assertEqual(need('gpu'), ['vulkan-amd'])            # NVIDIA's driver is never installed for them
        self.assertEqual(need('extras', 'warn', 'missing: notify-send'), ['notify-send'])
        self.assertEqual(need('runtime'), [])                    # not fixable by installing
        self.assertEqual(need('keys', 'info'), [])
        for k, per in S.PACKAGES.items():                        # every need has a name for every manager, and only plain names
            self.assertEqual(set(per), set(S.MANAGERS), k)
            for names in per.values():
                for n in names: self.assertRegex(n, r'^[A-Za-z0-9][A-Za-z0-9.+_-]*$')

    def test_os_release_parsing(self):
        p = os.path.join(self.tmp, 'os-release')
        with open(p, 'w') as f: f.write('NAME="Ubuntu"\nID=ubuntu\nID_LIKE=debian\n# comment\nVERSION_ID="24.04"\n')
        r = S.os_release(p)
        self.assertEqual((r['ID'], r['ID_LIKE'], r['NAME']), ('ubuntu', 'debian', 'Ubuntu'))
        self.assertEqual(S.os_release(os.path.join(self.tmp, 'none')), {})


def chip(name, mesh=None, usable=True):
    c = {'name': name, 'usable': usable, 'type': 'integrated'}
    if mesh is not None: c['mesh'] = mesh
    return c


class Mesh(unittest.TestCase):   # a6 2026-12-04: chips without mesh shaders
    GAMES = [('The Legend of Zelda: Ocarina of Time', 880), ('Splatoon Raiders', 1)]

    def test_every_chip_has_them(self):
        c = S.c_mesh({'chips': [chip('NVIDIA RTX 5080', True), chip('AMD Radeon 890M (RADV STRIX1)', True)]}, self.GAMES)
        self.assertEqual(c['state'], 'ok')

    def test_old_runtime_says_nothing(self):   # no "mesh" in --list-gpus: no row rather than a guess
        self.assertIsNone(S.c_mesh({'chips': [chip('Intel Iris Xe')]}, self.GAMES))

    def test_no_chip(self):
        self.assertIsNone(S.c_mesh({'chips': [chip('llvmpipe', True, usable=False)]}, self.GAMES))

    def test_only_chip_lacks_them(self):
        c = S.c_mesh({'chips': [chip('Intel(R) Iris(R) Xe Graphics (TGL GT2)', False)]}, self.GAMES)
        self.assertEqual((c['state'], c['for']), ('warn', 'play'))   # a warning: the games still run
        self.assertIn('Intel Iris Xe Graphics has no mesh shaders', c['detail'])   # the short name, as the other rows
        self.assertIn('Ocarina of Time (880 shaders); Splatoon Raiders (1 shader)', c['detail'])
        self.assertIn('NVIDIA RTX 20', c['fix'])

    def test_other_chip_has_them(self):
        c = S.c_mesh({'chips': [chip('NVIDIA GTX 1080', False), chip('AMD Radeon 780M (RADV PHOENIX)', True)]}, self.GAMES)
        self.assertEqual(c['state'], 'warn'); self.assertIn('Play these on the AMD Radeon 780M', c['fix'])

    def test_no_game_needs_them(self):
        self.assertEqual(S.c_mesh({'chips': [chip('Intel UHD 620', False)]}, [])['state'], 'info')

    def test_games_from_the_shelf(self):
        tmp = tempfile.mkdtemp(prefix='s2r-mesh-test-'); self.addCleanup(shutil.rmtree, tmp)
        for name, keys in (('A', {'k1': 'ms', 'k2': 'ts', 'k3': 'ps'}), ('B', {'k1': 'vs'})):
            os.makedirs(os.path.join(tmp, name + '_nvn', 'cache'))
            with open(os.path.join(tmp, name + '_nvn', 'cache', 'prebuild.json'), 'w') as f: json.dump({'keys': keys}, f)
        shelf = os.path.join(tmp, 'games.json')
        with open(shelf, 'w') as f: json.dump({'games': [{'title': 'Game A', 'exe': os.path.join(tmp, 'A')}, {'title': 'Game B', 'exe': os.path.join(tmp, 'B')},
                                                         {'title': 'Not prepared', 'exe': os.path.join(tmp, 'C')}]}, f)
        self.assertEqual(S.mesh_games(shelf), [('Game A', 2)])


def vchip(name, vendor, type_='integrated', mesh=True):
    return {'name': name, 'vendor': vendor, 'usable': True, 'type': type_, 'mesh': mesh, 'id': {'Intel': '8086:64a0', 'NVIDIA': '10de:2c59'}.get(vendor, '1002:150e'),
            'memoryMB': 16000 if type_ == 'discrete' else 0}


class IntelSupport(unittest.TestCase):   # d8 2026-12-11: Intel is not supported yet (a20)
    INTEL = vchip('Intel(R) Graphics (LNL)', 'Intel')
    NV = vchip('NVIDIA GeForce RTX 4060 Laptop GPU', 'NVIDIA', 'discrete')

    def test_no_intel_no_row(self):
        self.assertIsNone(S.c_support({'chips': [self.NV, vchip('AMD Radeon 780M (RADV PHOENIX)', 'AMD')]}))

    def test_intel_beside_nvidia_is_a_note(self):
        c = S.c_support({'chips': [self.INTEL, self.NV]})
        self.assertEqual(c['state'], 'info')
        self.assertIn('not supported yet', c['detail']); self.assertIn('NVIDIA GeForce RTX 4060 Laptop GPU', c['detail'])

    def test_intel_only_warns_plainly_but_does_not_block(self):
        c = S.c_support({'chips': [self.INTEL]})
        self.assertEqual((c['state'], c['for']), ('warn', 'play'))
        self.assertIn('Intel graphics (Intel Graphics) is not supported yet', c['detail']); self.assertIn('stops responding', c['detail'])
        self.assertIn('NVIDIA or AMD', c['fix'])

    def test_mesh_row_ignores_an_unused_intel(self):   # Tiger Lake without mesh beside an NVIDIA card: games never use it, no warning
        c = S.c_mesh({'chips': [vchip('Intel(R) Iris(R) Xe Graphics (TGL GT2)', 'Intel', mesh=False), self.NV]}, Mesh.GAMES)
        self.assertEqual(c['state'], 'ok')

    def test_no_intel_driver_offered_beside_a_working_chip(self):
        cards = [{'vendor': 'Intel', 'vulkan': ''}, {'vendor': 'NVIDIA', 'vulkan': 'nvidia_icd.json'}]
        self.assertEqual(S.needs_for(S.check('gpu', 'Graphics chip', 'warn'), cards), [])
        self.assertEqual(S.needs_for(S.check('gpu', 'Graphics chip', 'missing'), [{'vendor': 'Intel', 'vulkan': ''}]), ['vulkan-intel'])


if __name__ == '__main__':
    unittest.main()
