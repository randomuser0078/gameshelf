#!/usr/bin/env python3
"""Finds Switch 2 controllers in pairing mode and runs joy2_probe on them (2026-12-30). Run it by hand, with the controllers there.

  joy2_probe.py [--count 1|2] [--seconds 30] [--look 40]

Hold the small Sync button of each Joy-Con 2 (on its rail side) until its lights sweep. It never pairs a controller: its pairing with a
Switch 2 stays as it is, and it only touches controllers in pairing mode (one waking toward a console is left alone). It does not touch
other Bluetooth devices, and stops its search before it connects (a search slows every Bluetooth link down)."""
import argparse, datetime, json, os, re, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__)); TREE = os.path.dirname(os.path.dirname(HERE))
KINDS = {0x2066: 'Joy-Con 2 (right)', 0x2067: 'Joy-Con 2 (left)', 0x2069: 'Pro Controller 2'}


def advert(data):
    """Nintendo's manufacturer data -> (product id, in pairing mode) or None"""
    if len(data) < 16 or data[3] | data[4] << 8 != 0x057E: return None
    pid = data[5] | data[6] << 8
    return (pid, not any(data[10:16])) if pid in KINDS else None


def host_of(data):
    """the address the controller calls (its console's), "AA:BB:.." or None in pairing mode"""
    return ':'.join('%02X' % b for b in reversed(data[10:16])) if len(data) >= 16 and any(data[10:16]) else None


def objects():
    r = subprocess.run(['busctl', '--system', '--json=short', 'call', 'org.bluez', '/', 'org.freedesktop.DBus.ObjectManager', 'GetManagedObjects'], capture_output=True, text=True, timeout=10)
    if r.returncode: sys.exit('Bluetooth does not answer: %s' % r.stderr.strip())
    return json.loads(r.stdout)['data'][0]


def val(props, key, default=None):
    v = props.get(key); return v['data'] if v else default


def found(objs):
    """{address: (type, product id, pairing mode, signal)}; found.hosts: {address: the host it calls}"""
    found.hosts = {}
    out = {}
    for ifs in objs.values():
        d = ifs.get('org.bluez.Device1')
        if not d: continue
        m = (val(d, 'ManufacturerData') or {}).get('1363')   # 0x0553
        a = advert(bytes(m['data'])) if m else None
        if a and 'RSSI' in d: found.hosts[val(d, 'Address')] = host_of(bytes(m['data']))
        if a and 'RSSI' in d: out[val(d, 'Address')] = (val(d, 'AddressType', 'public'), a[0], a[1], val(d, 'RSSI'))
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--count', type=int, default=1, choices=[1, 2, 3, 4]); ap.add_argument('--seconds', type=float, default=30); ap.add_argument('--look', type=int, default=40)
    ap.add_argument('--out', default=os.path.join(os.path.dirname(TREE), 'probe'))
    a = ap.parse_args()
    out = os.path.join(a.out, datetime.datetime.now().strftime('%Y%m%d-%H%M%S')); os.makedirs(out)
    exe = os.path.join(out, 'joy2_probe')
    subprocess.run(['gcc', '-std=gnu11', '-O2', '-Wno-misleading-indentation', '-o', exe, os.path.join(HERE, 'joy2_probe.c'), os.path.join(TREE, 'runtime/joy2/joy2_link.c'), '-lm', '-lpthread'], check=True)
    adapters = [ifs['org.bluez.Adapter1'] for ifs in objects().values() if 'org.bluez.Adapter1' in ifs]
    if not adapters: sys.exit('no Bluetooth adapter')
    if not val(adapters[0], 'Powered'): sys.exit('Bluetooth is off')
    print('Hold Sync on %s until the lights sweep. Looking for %d s...' % ('the controller' if a.count == 1 else 'each of the %d controllers' % a.count, a.look), flush=True)
    # the search belongs to this child: it ends with it, whatever happens here
    scan = subprocess.Popen(['bluetoothctl', '--timeout', str(a.look), 'scan', 'le'], stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    ready, told = {}, set()
    try:
        end = time.time() + a.look
        while time.time() < end and len(ready) < a.count:
            time.sleep(0.5)
            for addr, (typ, pid, pairing, rssi) in found(objects()).items():
                if (addr, pairing) not in told:
                    told.add((addr, pairing)); print('  %s, signal %d dBm, %s' % (KINDS[pid], rssi, 'in pairing mode' if pairing else 'calling its console: left alone'), flush=True)
                if pairing: ready[addr] = typ
    finally:
        scan.terminate(); scan.wait(10)
    if not ready: sys.exit('No Switch 2 controller in pairing mode was heard.')
    if len(ready) < a.count: print('Only %d heard; going on with that.' % len(ready))
    time.sleep(0.5)
    r = subprocess.run([exe, val(adapters[0], 'Address'), str(a.seconds), out] + ['%s/%s' % kv for kv in ready.items()])
    print('\nRaw reports: %s' % out)
    return r.returncode


if __name__ == '__main__': sys.exit(main())
