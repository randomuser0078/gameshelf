#!/usr/bin/env python3
"""compat_table.py: the supported-games table, made from the runtime checks (checklist d11, 2026-12-09).

    python3 tools/compat_table.py [--runtime MD5|FILE] [--out docs/COMPATIBILITY.md] [--print]

Reads bin/runtime-checks.json (what tools/runtime_check.py records) for one runtime (default: bin/runtime_linux_x11, the one
the games get), and each check folder's summary.md and logs for the numbers. Writes a Markdown table per graphics chip: status,
frame rate, GPU time per frame, and the warnings a check found. Nothing local goes into the file (no paths, no user names):
games by title, chips by the name the driver reports. Run it after a check; it never edits anything else.
"""
import argparse, hashlib, json, os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
CHECKS = os.path.join(REPO, 'bin', 'runtime-checks.json')
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import swrpaths
SHELF = swrpaths.SHELF
STATUS = {'pass': 'Playable', 'warn': 'Playable, with a note', 'fail': 'Problems found'}
DEVICE = re.compile(r'\[vk\] device: ([^,]+), (.+?driver [0-9.]+)')


def md5(path):
    h = hashlib.md5()
    with open(path, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''): h.update(b)
    return h.hexdigest()


def summary_rows(folder):
    """{game exe name: {column: value}} from a check folder's summary.md table"""
    rows, head = {}, None
    try: lines = open(os.path.join(folder, 'summary.md'), encoding='utf-8').read().splitlines()
    except OSError: return rows
    for ln in lines:
        if not ln.startswith('|'): continue
        cells = [c.strip() for c in ln.strip('|').split('|')]
        if cells and cells[0] == 'game': head = cells; continue
        if head and len(cells) == len(head) and not set(cells[0]) <= set('-'):
            rows[re.sub(r' \(smoke\)$', '', cells[0])] = dict(zip(head, cells))   # a short run's row says 'Name (smoke)'
    return rows


def device(folder, games):
    """the chip's name and driver from the first game log in the folder that has the line"""
    for g in games:
        try:
            with open(os.path.join(folder, g + '.log'), encoding='utf-8', errors='replace') as f:
                for ln in f:
                    m = DEVICE.search(ln)
                    if m: return '%s (%s)' % (m.group(1), m.group(2).replace(' (raw', '').strip())
        except OSError: pass
    return None


def titles():
    try: games = json.load(open(SHELF, encoding='utf-8'))['games']
    except (OSError, ValueError, KeyError): return {}
    return {os.path.basename(g['exe']): g.get('title') or os.path.basename(g['exe']) for g in games if g.get('exe')}


def per_gpu(rec):
    """[(gpu key, record)] for a runtime's record: the top level is one chip, by_gpu holds the others"""
    out = [(rec.get('gpu', '?'), rec)]
    for k, v in sorted(rec.get('by_gpu', {}).items()):
        if k != rec.get('gpu'): out.append((k, v))
    return out


def clean(reason):
    """a check's reason, without anything local (paths) and in one line"""
    reason = re.sub(r'(/home/|/tmp/)\S*', '<path>', reason)
    return reason.replace('|', '/').strip()


def table(rec, md5sum, names):
    lines = ['# Compatibility', '',
             'Made by tools/compat_table.py from the automatic check of runtime %s (check of %s). '
             % (md5sum[:8], rec.get('date', '?')[:8]) +
             'Each game is started from a fixed save or its own start, plays a recorded route or stands for 2 to 3 minutes, '
             'and is measured against its own earlier numbers. Frame rate and GPU time are the averages over the measured part.', '',
             'Status: **Playable** = no problem found; **with a note** = a number moved or a known message appeared (listed '
             'below the table); **Problems found** = the game failed to run, froze or showed a broken picture.', '']
    for gpu, r in per_gpu(rec):
        games = r.get('games', {})
        rows = summary_rows(r.get('folder', ''))
        if r.get('merged_from'): rows = {**summary_rows(r['merged_from']), **rows}
        chip = device(r.get('folder', ''), list(games)) or (r.get('merged_from') and device(r['merged_from'], list(games))) or gpu
        lines += ['## %s' % chip, '', '| Game | Status | Frame rate | GPU time per frame | Checked |', '|---|---|---|---|---|']
        notes = []
        for g in sorted(games, key=lambda n: names.get(n, n).lower()):
            v = games[g]; row = rows.get(g, {})
            fps = row.get('FPS', '?'); gms = row.get('GPU ms', '?')
            kind = 'short run' if v.get('kind') == 'smoke' else 'full run'
            lines.append('| %s | %s | %s | %s | %s |' % (names.get(g, g), STATUS.get(v.get('verdict'), v.get('verdict', '?')),
                                                         (fps + ' FPS') if fps != '?' else '?', (gms + ' ms') if gms != '?' else '?', kind))
            for reason in v.get('reasons', []):
                if reason.startswith('smoke run:'): continue   # why a scoped check gave it a short run: the Checked column says it
                if reason == 'no baseline to compare with': continue   # the run that recorded the baseline itself
                notes.append('- %s: %s' % (names.get(g, g), clean(reason)))
        lines += [''] + (['Notes:', ''] + notes + [''] if notes else [])
    return '\n'.join(lines)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--runtime', default=os.path.join(REPO, 'bin', 'runtime_linux_x11'), help='an md5 or a runtime file')
    ap.add_argument('--out', default=os.path.join(REPO, 'docs', 'COMPATIBILITY.md'))
    ap.add_argument('--print', action='store_true', help='print the table instead of writing it')
    a = ap.parse_args()
    key = a.runtime if re.fullmatch(r'[0-9a-f]{32}', a.runtime) else md5(a.runtime)
    with open(CHECKS, encoding='utf-8') as f: checks = json.load(f)
    rec = checks.get(key)
    if not rec: sys.exit('compat_table: runtime %s has no check in %s (run tools/runtime_check.py first)' % (key[:8], CHECKS))
    text = table(rec, key, titles())
    if re.search(r'/home/|/tmp/', text): sys.exit('compat_table: a local path slipped into the table; not written')
    if a.print: print(text); return 0
    os.makedirs(os.path.dirname(a.out), exist_ok=True)
    with open(a.out, 'w', encoding='utf-8') as f: f.write(text + '\n')
    print('compat_table: %s (runtime %s, %d chip(s))' % (os.path.relpath(a.out, REPO), key[:8], len(per_gpu(rec))))
    return 0


if __name__ == '__main__':
    sys.exit(main())
