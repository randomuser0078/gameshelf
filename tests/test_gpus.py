#!/usr/bin/env python3
"""tools/gpus.py's choice on the kinds of PC it has to work on, with made-up chip lists (no hardware needed): python3 tests/test_gpus.py"""
import os, sys, tempfile, unittest
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools'))
import gpus


def chip(name, vendor, id_, type_, mem=0, usable=True, driver='', icd='/x.json', why='', uuid='ab' * 16):
    return {'index': 0, 'name': name, 'vendor': vendor, 'id': id_, 'type': type_, 'memoryMB': mem, 'usable': usable, 'driver': driver,
            'icd': icd, 'why': why, 'pipelineCacheUUID': uuid, 'deviceUUID': '00' * 16, 'driverVersion': '1.0.0'}


NV = chip('NVIDIA GeForce RTX 5080 Laptop GPU', 'NVIDIA', '10de:2c59', 'discrete', 16000, driver='NVIDIA', icd='/nvidia_icd.json')
RADEON_IGPU = chip('AMD Radeon 890M (RADV STRIX1)', 'AMD', '1002:150e', 'integrated', 512, driver='radv', icd='/radeon_icd.json')
INTEL_IGPU = chip('Intel(R) Graphics (LNL)', 'Intel', '8086:64a0', 'integrated', 0, driver='Intel open-source Mesa driver', icd='/intel_icd.json')
RX = chip('AMD Radeon RX 7800 XT (RADV NAVI32)', 'AMD', '1002:747e', 'discrete', 16368, driver='radv', icd='/radeon_icd.json')
LLVMPIPE = chip('llvmpipe (LLVM 19.1.7, 256 bits)', 'other', '10005:0000'[:9], 'cpu', usable=False, why='software renderer', icd='/lvp_icd.json')


def inv(*chips): return {'key': 'k', 'chips': list(chips), 'problems': []}


class Choose(unittest.TestCase):
    def test_hybrid_amd_nvidia(self):   # this laptop
        i = inv(NV, RADEON_IGPU, LLVMPIPE)
        self.assertEqual(gpus.choose('auto', i, plugged=True), NV)
        self.assertEqual(gpus.choose('auto', i, plugged=False), RADEON_IGPU)
        self.assertEqual(gpus.choose('nvidia', i, plugged=False), NV)        # old names still mean what they did
        self.assertEqual(gpus.choose('amd', i, plugged=True), RADEON_IGPU)
        self.assertEqual(gpus.choose('docked', i, plugged=False), NV)
        self.assertEqual(gpus.choose('handheld', i, plugged=True), RADEON_IGPU)
        self.assertEqual(gpus.choose('1002:150e', i, plugged=True), RADEON_IGPU)

    def test_hybrid_intel_nvidia(self):
        # d8: Intel is not supported yet, so nothing automatic lands on it while another chip is there, not even on battery
        i = inv(INTEL_IGPU, NV)
        for p in (True, False):
            for s in ('auto', 'dedicated', 'integrated', 'nvidia', 'amd', 'docked', 'handheld', 'ffff:ffff'):
                self.assertEqual(gpus.choose(s, i, plugged=p), NV, (s, p))
        self.assertEqual(gpus.choose('8086:64a0', i, plugged=True), INTEL_IGPU)   # the player's own explicit choice still stands

    def test_intel_igpu_beside_amd_igpu_and_nvidia(self):
        i = inv(INTEL_IGPU, RADEON_IGPU, NV)
        self.assertEqual(gpus.choose('auto', i, plugged=False), RADEON_IGPU)
        self.assertEqual(gpus.choose('integrated', i, plugged=True), RADEON_IGPU)

    def test_intel_only_pc(self):   # nothing else to play on: the Intel chip (setup check and Options say it is not supported yet)
        arc = chip('Intel(R) Arc(tm) B580 Graphics (BMG G21)', 'Intel', '8086:e20b', 'discrete', 12000, driver='Intel open-source Mesa driver', icd='/intel_icd.json')
        self.assertEqual(gpus.choose('auto', inv(INTEL_IGPU, LLVMPIPE), plugged=False), INTEL_IGPU)
        self.assertEqual(gpus.choose('auto', inv(INTEL_IGPU, arc), plugged=True), arc)
        self.assertEqual(gpus.choose('auto', inv(INTEL_IGPU, arc), plugged=False), INTEL_IGPU)

    def test_supported(self):
        self.assertFalse(gpus.supported(INTEL_IGPU)); self.assertTrue(gpus.unsupported_why(INTEL_IGPU))
        for c in (NV, RADEON_IGPU, RX): self.assertTrue(gpus.supported(c)); self.assertEqual(gpus.unsupported_why(c), '')

    def test_single_chip(self):
        for c in (INTEL_IGPU, RADEON_IGPU, NV, RX):
            for p in (True, False):
                for s in ('auto', 'dedicated', 'integrated', 'nvidia', 'amd', 'ffff:ffff'):
                    self.assertEqual(gpus.choose(s, inv(c, LLVMPIPE), plugged=p), c, (c['name'], s, p))

    def test_desktop_amd_card_with_intel_igpu(self):
        i = inv(INTEL_IGPU, RX)
        self.assertEqual(gpus.choose('auto', i, plugged=True), RX)

    def test_software_renderer_only(self):
        self.assertIsNone(gpus.choose('auto', inv(LLVMPIPE), plugged=True))
        self.assertIsNone(gpus.choose('auto', inv(), plugged=True))

    def test_card_swapped(self):   # the chosen chip is gone: auto's answer
        self.assertEqual(gpus.choose('10de:2c59', inv(RX), plugged=True), RX)

    def test_two_dedicated_cards_bigger_first(self):
        small = dict(RX, id='1002:7480', name='RX 7600', memoryMB=8176)
        self.assertEqual(gpus.choose('auto', inv(small, RX), plugged=True), RX)


class Env(unittest.TestCase):
    def test_env(self):
        e = gpus.env_for(RADEON_IGPU)
        self.assertEqual(e['VK_DRIVER_FILES'], '/radeon_icd.json'); self.assertEqual(e['NXRT_VK_DEVICE'], RADEON_IGPU['name']); self.assertEqual(e['SWR_GPU_ID'], '1002:150e')
        self.assertEqual(e['__GLX_VENDOR_LIBRARY_NAME'], 'mesa'); self.assertIn('NXRT_VK_HOST_MB', e)
        e = gpus.env_for(NV)
        self.assertNotIn('__GLX_VENDOR_LIBRARY_NAME', e); self.assertNotIn('NXRT_VK_HOST_MB', e)
        self.assertEqual(gpus.env_for(INTEL_IGPU)['__GLX_VENDOR_LIBRARY_NAME'], 'mesa')


class CacheFile(unittest.TestCase):
    def test_header(self):
        with tempfile.TemporaryDirectory() as d:
            exe = os.path.join(d, 'Game'); os.makedirs(exe + '_nvn/vk')
            self.assertFalse(gpus.cache_current(exe, NV))
            with open(gpus.cache_file(exe, NV), 'wb') as f: f.write((32).to_bytes(4, 'little') + (1).to_bytes(4, 'little') + bytes(8) + bytes.fromhex('ab' * 16) + b'x' * 100)
            self.assertTrue(gpus.cache_current(exe, NV))
            self.assertFalse(gpus.cache_current(exe, dict(NV, pipelineCacheUUID='cd' * 16)))   # a driver update


if __name__ == '__main__':
    unittest.main()
