# SwitchRecomp - Copyright 2026 MZ Labs
# Licensed under the GNU Affero General Public License v3.0, see LICENSE.txt and NOTICE.txt.
"""
Game code patches, applied when the C is generated and switchable while the game runs.

Recompiled code cannot be byte-patched at run time, so a patch replaces instructions in the generated C: the site reads
  if (c->rt->patch_on[<set>]) { <replacement> } else { <original> }
one byte load and a branch per executed site. (The shape is Donkey Kong Bananza Recomp's patch table,
github.com/Lucas-blip-png/dkb-pc-recomp recomp/patches.py; only the idea was taken, the code is this project's own.)

The table is profiles/<title id>/patches.tsv. '#' starts a comment, fields are separated by whitespace:

  set  <name> <env> <default>
        a patch set: on when the environment variable <env> is 1, off when it is 0, <default> when it is unset
        (a profile `env` line or the user's environment sets it). `swrctl patch <name> 0|1` flips it live.
  site <set> <module> <build id prefix> <offset> <original> words <word> [<word> ...]
  site <set> <module> <build id prefix> <offset> <original> hook <name>
        <offset> is a module offset (hex), <original> the instruction word expected there (hex, as a 32-bit number).
        `words`: instruction words lifted at the site's address in place of the original (no branches).
        `hook`: the runtime C function patch_hook_<name> (runtime/patches.c) runs in place of the original; it reads and
        writes the guest registers itself.
  site <set> <module> <build id prefix> <offset> <original> tap <name>
        `tap`: the original instruction always runs; after it, while the set is on, the hook <name> runs and may change the
        guest registers the original left. With the set off the site is the original and one byte load.
        The site applies only to a module of that name whose build ID starts with the prefix. If any site of a set finds
        another word than <original> in a matching module, the whole set is left out of the build (logged): a set is a
        unit, half of one could leave the game inconsistent.
The original instruction and the replacement words must not be branches: the function's control flow stays the
original's.
"""
import os

import a64


class PatchError(ValueError):
    pass


class Table:
    def __init__(self):
        self.sets = []        # [(name, env, default)]
        self.hooks = []       # hook names, index = hook id
        self.sites = {}       # absolute address -> (set index, ('words', [w...]) | ('hook', id), original word)


def _hex(s, what, ln):
    try: return int(s, 16)
    except ValueError: raise PatchError('line %d: %s %r is not hex' % (ln, what, s))


MAX_SETS = 64    # runtime/patches.c PATCH_MAX_SETS: a set past it would read another table's bytes as its switch
MAX_HOOKS = 64   # runtime/patches.c PATCH_MAX_HOOKS


def load(path, mods, say=print):
    """Parse patches.tsv against the loaded modules; returns a Table (empty when there is no file).
    `path` may be a list of tables: they are read as one (a set is defined once, in any of them)."""
    t = Table()
    paths = [q for q in ([path] if isinstance(path, str) else list(path)) if os.path.isfile(q)]
    if not paths: return t
    sets = {}; pending = []   # (set name, module, offset, original, kind, payload, line)
    for path in paths:
      with open(path, encoding='utf-8') as fi:
        for ln, line in enumerate(fi, 1):
            line = line.split('#', 1)[0].split()
            if not line: continue
            if line[0] == 'set':
                if len(line) != 4 or line[3] not in ('0', '1'): raise PatchError('line %d: set <name> <env> <0|1>' % ln)
                if line[1] in sets: raise PatchError('line %d: set %s twice' % (ln, line[1]))
                sets[line[1]] = len(t.sets); t.sets.append((line[1], line[2], int(line[3])))
            elif line[0] == 'site':
                if len(line) < 8 or line[6] not in ('words', 'hook', 'tap'): raise PatchError('line %d: site <set> <module> <build id> <offset> <original> words|hook|tap ...' % ln)
                if line[1] not in sets: raise PatchError('line %d: unknown set %s' % (ln, line[1]))
                kind = line[6]
                if kind in ('hook', 'tap'):
                    if len(line) != 8: raise PatchError('line %d: %s takes one name' % (ln, kind))
                    payload = line[7]
                else:
                    payload = [_hex(w, 'word', ln) for w in line[7:]]
                pending.append((line[1], line[2], line[3].upper(), _hex(line[4], 'offset', ln), _hex(line[5], 'original', ln), kind, payload, ln))
            else:
                raise PatchError('line %d: unknown keyword %s' % (ln, line[0]))
    # match against the modules, set by set
    bad = set(); found = {}
    for sname, mname, bid, off, orig, kind, payload, ln in pending:
        for m in mods:
            if m.name != mname or not m.build_id.hex().upper().startswith(bid): continue
            if not m.in_text(off):
                say('Patch set %s: line %d, %s+%x is outside its code' % (sname, ln, mname, off)); bad.add(sname); continue
            w = m.word(off)
            if w != orig:
                say('Patch set %s: line %d, %s+%x holds %08x, not %08x (another build?)' % (sname, ln, mname, off, w, orig)); bad.add(sname); continue
            found.setdefault(sname, []).append((m.base + off, orig, kind, payload, ln))
    for sname in sets:
        if sname in bad or sname not in found:
            if sname not in bad: say('Patch set %s: no module of this build matches; left out' % sname)
            else: say('Patch set %s: left out of the build' % sname)
            continue
        si = sets[sname]
        for addr, orig, kind, payload, ln in found[sname]:
            r = a64.emit_static(orig, addr)
            if not isinstance(r, str): raise PatchError('line %d: the original at %x is a branch or undefined' % (ln, addr))
            if kind == 'words':
                for w in payload:
                    r = a64.emit_static(w, addr)
                    if not isinstance(r, str): raise PatchError('line %d: replacement %08x is a branch or undefined' % (ln, w))
                t.sites[addr] = (si, ('words', payload), orig)
            else:
                if payload not in t.hooks: t.hooks.append(payload)
                t.sites[addr] = (si, (kind, t.hooks.index(payload)), orig)
        say('Patch set %s: %d site(s)' % (sname, len(found[sname])))
    if len(t.sets) > MAX_SETS: raise PatchError('%d patch sets: the runtime holds %d' % (len(t.sets), MAX_SETS))
    if len(t.hooks) > MAX_HOOKS: raise PatchError('%d hooks: the runtime holds %d' % (len(t.hooks), MAX_HOOKS))
    return t


def emit_site(t, addr, orig_c):
    """The C for a patched site; orig_c is the original instruction's C (already through fix_undef)."""
    si, (kind, payload), _ = t.sites[addr]
    if kind == 'tap':
        return '{ %s } if(c->rt->patch_on[%d]){ c->rt->patch_hook(c,%d,0x%XULL); }' % (orig_c, si, payload, addr)
    if kind == 'hook':
        repl = 'c->rt->patch_hook(c,%d,0x%XULL);' % (payload, addr)
    else:
        repl = ' '.join('{ %s }' % a64.emit_static(w, addr) for w in payload)
    return 'if(c->rt->patch_on[%d]){ %s } else { %s }' % (si, repl, orig_c)
