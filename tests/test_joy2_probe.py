"""tools/joy2/joy2_probe.py's reading of advertisements and of BlueZ's device list (no Bluetooth)."""
import os, sys, unittest
sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'tools', 'joy2'))
import joy2_probe as P

def ad(pid, host=b'\0' * 6, vid=0x057E): return bytes([1, 0, 3]) + vid.to_bytes(2, 'little') + pid.to_bytes(2, 'little') + bytes([0, 1, 0]) + host + bytes(8)
def dev(addr, data, rssi=-50, company='1363'):
    d = {'Address': {'data': addr}, 'AddressType': {'data': 'public'}, 'ManufacturerData': {'type': 'a{qv}', 'data': {company: {'type': 'ay', 'data': list(data)}}}}
    if rssi is not None: d['RSSI'] = {'data': rssi}
    return {'org.bluez.Device1': d}

class Probe(unittest.TestCase):
    def test_advert(self):
        self.assertEqual(P.advert(ad(0x2066)), (0x2066, True))
        self.assertEqual(P.advert(ad(0x2067, b'\1\2\3\4\5\6')), (0x2067, False))
        self.assertIsNone(P.advert(ad(0x2007))); self.assertIsNone(P.advert(ad(0x2066, vid=1))); self.assertIsNone(P.advert(b'\1\2'))
    def test_found(self):
        o = {'/a': dev('A', ad(0x2066)), '/b': dev('B', ad(0x2067), rssi=None), '/c': dev('C', ad(0x2067), company='76'), '/d': {'org.bluez.Adapter1': {}}, '/e': {'org.bluez.Device1': {'Address': {'data': 'E'}}}}
        self.assertEqual(P.found(o), {'A': ('public', 0x2066, True, -50)})

if __name__ == '__main__': unittest.main()
