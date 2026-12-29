#!/usr/bin/env python3
# Copyright (C) Bruli, 2026
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# check_projects.py - the projects against the sources, and what is made of
# the version and of the export lists
#
#   python3 -I test/check_projects.py            checks
#   python3 -I test/check_projects.py --write    writes the generated files
#
# The library is built from three descriptions: libvmsrt.sln with
# projects/*.vcxproj (Visual Studio), libvmsrt.xcodeproj (Xcode) and
# CMakeLists.txt. Each names the sources one by one. A source added to one
# and forgotten in another builds and passes every test here - and does not
# link on the system where somebody else finds out.
#
# Checked:
#   1. each description compiles the same sources and has the same public
#      headers;
#   2. every file a project names exists, spelt as it is named: Windows and
#      macOS do not tell upper from lower case, Linux does;
#   3. every reference inside the solution and inside the Xcode project
#      leads to something that is there;
#   4. no path in the Xcode project has a '$' that does not begin $(NAME):
#      Xcode would take what follows for a build setting (tools/copy-headers.sh);
#   5. the generated files are what the lists and VERSION say:
#        exports/vmsrt.def, vmsrt_farm.def   the exports for Windows
#        exports/vmsrt.exp                   the exports for macOS and iOS
#        src/vrt_version.h                   the version resource of vmsrt.dll
#        projects/version.xcconfig           the version of the framework
#      They are in the repository, not made by the build, so that Visual
#      Studio and Xcode need nothing but themselves.
import os
import posixpath
import re
import sys
import xml.etree.ElementTree as ET

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MS = '{http://schemas.microsoft.com/developer/msbuild/2003}'
bad = []


def text(path):
    with open(os.path.join(ROOT, path), encoding='utf-8-sig', newline='') as f:
        return f.read().replace('\r\n', '\n')


def fault(what):
    bad.append(what)


def exact(path):
    """whether path exists under ROOT, letter for letter"""
    at = ROOT
    for part in path.split('/'):
        if part not in os.listdir(at):
            return False
        at = os.path.join(at, part)
    return True


def same(what, want, have):
    for n in sorted(set(want) - set(have)):
        fault('%s: %s is missing' % (what, n))
    for n in sorted(set(have) - set(want)):
        fault('%s: %s is too many' % (what, n))


# ---- CMakeLists.txt, which the others are held to ---------------------------
def cmake():
    s = text('CMakeLists.txt')
    core = re.search(r'set\(VMSRT_CORE_SOURCES ([^)]*)\)', s).group(1).split()
    heads = [h.strip('"') for h in re.search(r'set\(VMSRT_HEADERS\s+([^)]*)\)', s).group(1).split()]
    farm = re.search(r'list\(APPEND VMSRT_SOURCES (src/farm\.c[^)]*)\)', s).group(1).split()
    return core, heads, farm


# ---- the generated files ----------------------------------------------------
def names(*lists):
    out = []
    for path in lists:
        out += [n for n in text(path).split('\n') if re.match('[a-z]', n)]
    return out


def generated():
    v = text('VERSION').strip()
    m = re.fullmatch(r'(\d+)\.(\d+)\.(\d+)', v)
    if not m:
        sys.exit('check_projects: VERSION is not three numbers with points: %r' % v)
    made = 'Written by test/check_projects.py --write from %s. Do not edit.'

    def deffile(*lists):
        return ('; Copyright (C) Bruli, 2026. SPDX-License-Identifier: LGPL-2.1-or-later\n; ' +
                made % ' and '.join(lists) + '\nLIBRARY vmsrt\nEXPORTS\n' +
                ''.join('    %s\n    %s\n' % (n, n.upper()) for n in names(*lists)))
    return {
        'exports/vmsrt.def': deffile('exports/core.txt').replace('\n', '\r\n'),
        'exports/vmsrt_farm.def': deffile('exports/core.txt', 'exports/farm.txt').replace('\n', '\r\n'),
        'exports/vmsrt.exp': '# Copyright (C) Bruli, 2026. SPDX-License-Identifier: LGPL-2.1-or-later\n# ' +
                             made % 'exports/core.txt' + '\n' +
                             ''.join('_%s\n_%s\n' % (n, n.upper()) for n in names('exports/core.txt')),
        'src/vrt_version.h': '/* Copyright (C) Bruli, 2026. SPDX-License-Identifier: LGPL-2.1-or-later */\n/* ' +
                             made % 'VERSION' + ' */\n' +
                             '#define VMSRT_VERSION_RC   %s,%s,%s,0\n' % m.groups() +
                             '#define VMSRT_VERSION_STR  "%s"\n' % v,
        'projects/version.xcconfig': '// Copyright (C) Bruli, 2026. SPDX-License-Identifier: LGPL-2.1-or-later\n// ' +
                                     made % 'VERSION' + '\n' +
                                     'MARKETING_VERSION = %s\n' % v +
                                     '// programs linked with 1.0 load every 1.x\n' +
                                     'VMSRT_INTERFACE_VERSION = %s\n' % m.group(1),
    }


# ---- Visual Studio ----------------------------------------------------------
def visual_studio(core, heads, farm):
    sln = text('libvmsrt.sln')
    listed = re.findall(r'Project\("[^"]*"\) = "([^"]*)", "([^"]*)", "(\{[^}]*\})"', sln)
    guid = {}
    for name, path, g in listed:
        path = path.replace('\\', '/')
        if not exact(path):
            fault('libvmsrt.sln: %s does not exist' % path)
            continue
        guid[path.split('/')[-1]] = g
        if ET.fromstring(text(path)).findtext('.//%sProjectGuid' % MS) != g:
            fault('libvmsrt.sln: %s has another GUID in its project' % name)
    for g in set(re.findall(r'^\t\t(\{[^}]*\})\.', sln, re.M)) - set(guid.values()):
        fault('libvmsrt.sln: configuration of a project that is not in it: %s' % g)
    on_disk = [f for f in os.listdir(os.path.join(ROOT, 'projects')) if f.endswith('.vcxproj')]
    same('libvmsrt.sln', on_disk, guid)
    for f in on_disk:
        x = ET.fromstring(text('projects/' + f))
        for group in x.iter(MS + 'ItemGroup'):
            for item in group:
                inc = item.get('Include', '')
                if item.tag in (MS + 'ClCompile', MS + 'ClInclude', MS + 'ResourceCompile', MS + 'None'):
                    path = posixpath.normpath('projects/' + inc.replace('\\', '/'))
                    if not exact(path):
                        fault('projects/%s: %s does not exist' % (f, inc))
                if item.tag == MS + 'ProjectReference' and item.findtext(MS + 'Project') != guid.get(inc):
                    fault('projects/%s: the reference to %s has another GUID' % (f, inc))
    x = ET.fromstring(text('projects/vmsrt_static.vcxproj'))
    src, extra, inc = [], [], []
    for group in x.iter(MS + 'ItemGroup'):
        for item in group:
            path = posixpath.normpath('projects/' + item.get('Include').replace('\\', '/'))
            if item.tag == MS + 'ClCompile':
                (extra if group.get('Condition') else src).append(path)
            if item.tag == MS + 'ClInclude' and path.startswith('include/'):
                inc.append(path)
    same('projects/vmsrt_static.vcxproj, sources', core, src)
    same('projects/vmsrt_static.vcxproj, sources of the farm', farm, extra)
    same('projects/vmsrt_static.vcxproj, public headers', heads, inc)


# ---- Xcode ------------------------------------------------------------------
def plist(s):
    """the old property list format, as Xcode writes a project: dictionaries,
    arrays and strings"""
    token = re.compile(r'\s*(?:/\*.*?\*/\s*|//[^\n]*\n\s*)*(?:([{}();=,])|"((?:[^"\\]|\\.)*)"|([^\s{}();=,"]+))', re.S)
    at = 0

    def take():
        nonlocal at
        m = token.match(s, at)
        if not m:
            sys.exit('check_projects: project.pbxproj cannot be read at byte %d' % at)
        at = m.end()
        if m.group(2) is not None:
            return 's', m.group(2).replace('\\"', '"').replace('\\n', '\n').replace('\\\\', '\\')
        return ('p', m.group(1)) if m.group(1) else ('s', m.group(3))

    def value(t):
        nonlocal at
        if t == ('p', '{'):
            d = {}
            t = take()
            while t != ('p', '}'):
                if take() != ('p', '='):
                    sys.exit('check_projects: project.pbxproj: no = behind %s' % t[1])
                d[t[1]] = value(take())
                if take() != ('p', ';'):
                    sys.exit('check_projects: project.pbxproj: no ; behind %s' % t[1])
                t = take()
            return d
        if t == ('p', '('):
            a = []
            t = take()
            while t != ('p', ')'):
                a.append(value(t))
                t = take()
                if t == ('p', ','):
                    t = take()
            return a
        return t[1]
    return value(take())


def xcode(core, heads):
    objs = plist(text('libvmsrt.xcodeproj/project.pbxproj'))['objects']
    used = {objs_id for objs_id, o in objs.items() if o['isa'] == 'PBXProject'}

    def refs(v):
        if isinstance(v, dict):
            for x in v.values():
                yield from refs(x)
        elif isinstance(v, list):
            for x in v:
                yield from refs(x)
        elif re.fullmatch(r'1B[0-9A-F]{22}', v):
            yield v
    for i, o in objs.items():
        for r in refs(o):
            used.add(r)
            if r not in objs:
                fault('libvmsrt.xcodeproj: %s refers to %s, which is not there' % (i, r))
    for i in set(objs) - used:
        fault('libvmsrt.xcodeproj: nothing refers to %s (%s)' % (i, objs[i]['isa']))

    path = {}

    def walk(i, base):
        o = objs[i]
        p = posixpath.normpath(posixpath.join(base, o['path'])) if 'path' in o else base
        if o['isa'] == 'PBXGroup':
            for c in o['children']:
                walk(c, p)
        elif o['sourceTree'] == '<group>':
            path[i] = p
            if '$' in o['path']:
                fault('libvmsrt.xcodeproj: a $ in the path %s: Xcode takes it for a build setting' % p)
            elif not exact(p):
                fault('libvmsrt.xcodeproj: %s does not exist' % p)
    project = next(o for o in objs.values() if o['isa'] == 'PBXProject')
    walk(project['mainGroup'], '')
    for t in ('vmsrt', 'vmsrt_static'):
        target = next(objs[i] for i in project['targets'] if objs[i]['name'] == t)
        phase = next(objs[i] for i in target['buildPhases'] if objs[i]['isa'] == 'PBXSourcesBuildPhase')
        same('libvmsrt.xcodeproj, target %s' % t, core, [path[objs[i]['fileRef']] for i in phase['files']])
    targets = {i: objs[i]['name'] for i in project['targets']}
    schemes = 'libvmsrt.xcodeproj/xcshareddata/xcschemes'
    for f in os.listdir(os.path.join(ROOT, schemes)):
        for i, n in re.findall(r'BlueprintIdentifier = "([^"]*)"[^>]*BlueprintName = "([^"]*)"', text(schemes + '/' + f)):
            if targets.get(i) != n:
                fault('%s: the target %s is not that of the project' % (f, n))
    listed = re.search(r'\nfor h in (.*?); do\n', text('tools/copy-headers.sh'), re.S).group(1)
    same('tools/copy-headers.sh', heads, ['include/' + h.strip("'") for h in listed.replace('\\\n', ' ').split()])


def main():
    if sys.argv[1:] == ['--write']:
        for p, s in generated().items():
            with open(os.path.join(ROOT, p), 'w', encoding='utf-8', newline='') as f:
                f.write(s)
            print('check_projects: %s written' % p)
    elif sys.argv[1:]:
        sys.exit('check_projects: unknown argument %s' % sys.argv[1])
    for p, s in generated().items():
        if not os.path.exists(os.path.join(ROOT, p)) or text(p) != s.replace('\r\n', '\n'):
            fault('%s is not what the lists and VERSION say: python3 -I test/check_projects.py --write' % p)
    core, heads, farm = cmake()
    visual_studio(core, heads, farm)
    xcode(core, heads)
    for b in bad:
        print('check_projects: error: ' + b)
    if not bad:
        print('check_projects: Visual Studio, Xcode and CMake build the same %d sources with the same %d public headers'
              % (len(core), len(heads)))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
