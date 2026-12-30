#!/usr/bin/env python3
"""Raise Game Shelf's version by one, in both halves, for the next full check (b16; the rule of 2026-12-11).

    python3 tools/bump_version.py [--gameshelf DIR] [--dry-run]

Every full NVIDIA + AMD check is of a new version: run this once the previous version's full check is done, before
building the next runtime that goes into a full check, so the number is built into the very runtime the check passes
(a bump after the build would change the runtime, and only a checked runtime goes to the games). The last number goes
up by one: 0.1.0 -> 0.1.1 -> 0.1.2.

It writes runtime/version.h (GS_VERSION), Game Shelf's gameshelf.pro (VERSION) and a new "## <version>" entry at the
top of CHANGELOG.md for what changed (make_release refuses a release whose version has no entry). It refuses when the
two halves disagree, so they can never drift apart. tools/runtime_check.py records the version in each check's result.
"""
import argparse, datetime, os, re, sys

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
VERSION_H = os.path.join(HERE, 'runtime', 'version.h')
CHANGELOG = os.path.join(HERE, 'CHANGELOG.md')
H_RE = re.compile(r'^(#define GS_VERSION ")(\d+)\.(\d+)\.(\d+)(")', re.M)
PRO_RE = re.compile(r'^(VERSION\s*=\s*)(\d+)\.(\d+)\.(\d+)\s*$', re.M)


def read(path):
    with open(path, encoding='utf-8') as f:
        return f.read()


def write(path, text):
    tmp = path + '.bump-tmp'
    with open(tmp, 'w', encoding='utf-8') as f:
        f.write(text)
    os.replace(tmp, path)


def main():
    ap = argparse.ArgumentParser(description='Raise the version by one for the next full check.')
    ap.add_argument('--gameshelf', default=(os.path.join(HERE, 'launcher') if os.path.isdir(os.path.join(HERE, 'launcher')) else os.path.join(os.path.dirname(HERE), 'gameshelf')), help="Game Shelf's source folder (launcher/ here, else a checkout of its own)")
    ap.add_argument('--dry-run', action='store_true', help='say what would change, change nothing')
    a = ap.parse_args()
    pro = os.path.join(a.gameshelf, 'gameshelf.pro')
    h, p, c = read(VERSION_H), read(pro), read(CHANGELOG)
    mh, mp = H_RE.search(h), PRO_RE.search(p)
    if not mh or not mp:
        sys.exit('bump_version: no version found (%s: %s, %s: %s)' % (VERSION_H, bool(mh), pro, bool(mp)))
    old = '.'.join(mh.group(2, 3, 4))
    if old != '.'.join(mp.group(2, 3, 4)):
        sys.exit('bump_version: the halves differ (runtime %s, Game Shelf %s): set them equal first' % (old, '.'.join(mp.group(2, 3, 4))))
    major, minor, patch = (int(x) for x in mh.group(2, 3, 4))
    new = '%d.%d.%d' % (major, minor, patch + 1)
    if re.search(r'^## %s\b' % re.escape(new), c, re.M):
        sys.exit('bump_version: CHANGELOG.md already has %s' % new)
    first = re.search(r'^## ', c, re.M)
    entry = '## %s (%s)\n\n(What changed since %s: to be written before a release.)\n\n' % (new, datetime.date.today().isoformat(), old)
    print('version %s -> %s' % (old, new))
    if a.dry_run:
        return
    write(VERSION_H, H_RE.sub(lambda m: '%s%s%s' % (m.group(1), new, m.group(5)), h, count=1))
    write(pro, PRO_RE.sub(lambda m: '%s%s' % (m.group(1), new), p, count=1))
    write(CHANGELOG, c[:first.start()] + entry + c[first.start():] if first else c + '\n' + entry)
    print('  %s, %s, CHANGELOG.md: commit both repos, then build the runtime for the full check' % (os.path.relpath(VERSION_H, HERE), pro))


if __name__ == '__main__':
    main()
