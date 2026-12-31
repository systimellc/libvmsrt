#!/usr/bin/env python3
# Copyright (C) Bruli, 2026-2027
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# check_syms.py - what the library takes from outside, and what it gives
#
#   python3 -I test/check_syms.py --nm NM --objects O... --calls LIST...
#   python3 -I test/check_syms.py --nm NM --library SO --exports LIST... --headers H...
#
# The first form: every name the objects leave undefined and none of them
# defines must stand on one of the lists (calls-*.txt, toolchain.txt), each
# with its reason. A list of what is allowed, because a list of forbidden
# names only catches what somebody thought of.
#
# The second form holds three things to each other: the names the finished
# shared library exports, the export lists (exports/*.txt, each name in both
# spellings) and, for the lists given, the prototypes of the public headers.
# A routine that is in one and not in another is a fault either way: a
# program that does not link, or an interface nobody decided on.
#
# NM is nm or llvm-nm; the objects may be ELF, Mach-O or COFF.
import argparse
import re
import subprocess
import sys


def nm(tool, flags, files):
    p = subprocess.run([tool] + flags + files, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    if p.returncode:
        sys.exit('check_syms: %s failed: %s' % (tool, p.stderr.strip()))
    return p.stdout.splitlines()


def listed(paths, reasons):
    names = set()
    for path in paths:
        with open(path, encoding='utf-8') as f:
            for line in f:
                words = line.split('#')[0].split(None, 1)
                if words and reasons and len(words) < 2:
                    sys.exit('check_syms: %s: %s has no reason' % (path, words[0]))
                if words:
                    names.add(words[0])
    if not names:
        sys.exit('check_syms: the lists are empty - the check would pass for the wrong reason')
    return names


def plain(name, underscore):
    """the name as C has it: without a version, the import prefix of COFF
    and the underscore Mach-O puts in front of every name"""
    name = re.sub(r'@.*', '', name)
    if name.startswith('__imp_'):
        name = name[6:]
    if underscore and name.startswith('_'):
        name = name[1:]
    return name


def symbols(tool, files, underscore):
    own, undef = set(), set()
    for line in nm(tool, [], files):
        m = re.match(r'(?:[0-9a-fA-F]+|\s+)?\s*([A-Za-z])\s+(\S+)$', line)
        if m and m.group(1) in 'Uw':
            undef.add(plain(m.group(2), underscore))
        elif m:
            own.add(plain(m.group(2), underscore))
    if not own or not undef:
        sys.exit('check_syms: no symbols read - the check would pass for the wrong reason')
    return own, undef


def prototypes(paths):
    names = set()
    for path in paths:
        with open(path, encoding='utf-8') as f:
            s = re.sub(r'/\*.*?\*/', '', f.read(), flags=re.S)
        s = re.sub(r'^\s*#.*$', '', s, flags=re.M)
        s = re.sub(r'^\s*typedef[^;]*;', '', s, flags=re.M)
        names |= set(re.findall(r'\b((?:lib|str|ots|vrt|sys)\$[a-z0-9_]+)\s*\(', s))
    return names


def report(what, names):
    if names:
        print('check_syms: %s:' % what)
        for n in sorted(names):
            print('    ' + n)
    return bool(names)


def main():
    a = argparse.ArgumentParser()
    a.add_argument('--nm', required=True)
    a.add_argument('--macho', action='store_true')
    a.add_argument('--objects', nargs='+')
    a.add_argument('--calls', nargs='+')
    a.add_argument('--library')
    a.add_argument('--exports', nargs='+')
    a.add_argument('--all-exports', nargs='+', help='the lists the headers are held to (default: --exports)')
    a.add_argument('--headers', nargs='+')
    o = a.parse_args()
    bad = False
    if o.objects:
        own, undef = symbols(o.nm, o.objects, o.macho)
        outside = undef - own
        bad |= report('taken from outside the library, and on no list', outside - listed(o.calls, True))
        if not bad:
            print('check_syms: %d names from outside, each on a list with its reason; no other' % len(outside))
    if o.library:
        want = listed(o.exports, False)
        want |= {n.upper() for n in want}
        flags = ['-gU'] if o.macho else ['-D', '--defined-only']
        have = set()
        for line in nm(o.nm, flags, [o.library]):
            w = line.split()
            # an absolute symbol is the version node of an ELF library
            if len(w) == 3 and w[1] != 'A':
                have.add(plain(w[2], o.macho))
        bad |= report('on the export list, not in the library', want - have)
        bad |= report('exported, and not on the export list', have - want)
        if o.headers:
            names = listed(o.all_exports or o.exports, False)
            proto = prototypes(o.headers)
            bad |= report('declared in a public header, on no export list', proto - names)
            bad |= report('on an export list, declared in no public header', names - proto)
        if not bad:
            print('check_syms: %d exported names, as listed and as declared' % len(have))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
