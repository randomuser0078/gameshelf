#!/usr/bin/env python3
"""Looks for Switch 2 controllers in pairing mode for the game (runtime/joy2_seat.h starts it; 2026-12-30).

  joy2_find.py [--count 2] [--look 90] [--settle 0]

Prints "ADAPTER <address>", "HEARD ..." lines as controllers are heard, and once the search has stopped one
"FOUND <address> <public|random> <product id> <pair|wake>" for each controller in pairing mode (Sync held until its lights sweep: pair)
or calling THIS adapter after a button press (one the game paired with it before: wake). It never pairs or connects anything, leaves
controllers that call another console alone, and its search ends with it."""
import argparse, os, signal, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import joy2_probe as P


def main():
    ap = argparse.ArgumentParser(); ap.add_argument('--count', type=int, default=2); ap.add_argument('--look', type=int, default=90)
    ap.add_argument('--settle', type=float, default=0)   # > 0: stop this long after the first controller is ready (Game Shelf's home screen)
    ap.add_argument('--stream', action='store_true')     # say FOUND the moment a controller is ready, while still looking (also SWR_JOY2_STREAM=1):
    a = ap.parse_args()                                  # a controller woken by a button calls for a few seconds only
    stream = a.stream or os.environ.get('SWR_JOY2_STREAM') == '1'; said = set()
    adapters = [ifs['org.bluez.Adapter1'] for ifs in P.objects().values() if 'org.bluez.Adapter1' in ifs]
    if not adapters or not P.val(adapters[0], 'Powered'):
        print('HEARD nothing: Bluetooth is off or there is no adapter', flush=True); return 1
    me = P.val(adapters[0], 'Address').upper()
    print('ADAPTER %s' % me, flush=True)
    parent = os.getppid()
    signal.signal(signal.SIGTERM, lambda *a: sys.exit(1))   # asked to stop (Game Shelf, when a game starts): the search stops too
    scan = subprocess.Popen(['bluetoothctl', '--timeout', str(a.look), 'scan', 'le'], stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    ready, told, first = {}, set(), 0
    # what Bluetooth still remembers from before this search (a controller's last advertisement, perhaps from an earlier game) says
    # nothing about now: an entry counts once it differs from that memory, or after 8 s of still being there
    old = {addr: (v, P.found.hosts.get(addr)) for addr, v in P.found(P.objects()).items()}; t0 = time.time()
    try:
        end = time.time() + a.look
        while time.time() < end and len(ready) < a.count and os.getppid() == parent and not (a.settle > 0 and first and time.time() - first >= a.settle):   # the game is gone: so is the search
            time.sleep(0.5)
            for addr, (typ, pid, pairing, rssi) in P.found(P.objects()).items():
                if old.get(addr) == ((typ, pid, pairing, rssi), P.found.hosts.get(addr)) and time.time() - t0 < 8: continue
                old.pop(addr, None)
                mine = P.found.hosts.get(addr) == me
                if (addr, pairing, mine) not in told:
                    told.add((addr, pairing, mine)); print('HEARD %s, signal %d dBm, %s' % (P.KINDS[pid], rssi, 'in pairing mode' if pairing else 'calling this PC' if mine else 'calling its console %s (hold Sync until the lights sweep)' % P.found.hosts.get(addr)), flush=True)
                if pairing or mine:
                    ready[addr] = (typ, pid, 'pair' if pairing else 'wake')
                    if stream and addr not in said:
                        said.add(addr); print('FOUND %s %s %04x %s' % (addr, typ, pid, ready[addr][2]), flush=True)
                else: ready.pop(addr, None)
            if ready and not first: first = time.time()
    finally:
        scan.terminate(); scan.wait(10)
    time.sleep(0.5)
    if os.getppid() != parent: return 1
    if not ready: print('HEARD no Switch 2 controller in pairing mode or calling this PC within %d s' % a.look, flush=True)
    for addr, (typ, pid, how) in ready.items():
        if addr not in said: print('FOUND %s %s %04x %s' % (addr, typ, pid, how), flush=True)
    return 0


if __name__ == '__main__': sys.exit(main())
