#!/usr/bin/env python3
# Copyright (C) Bruli, 2026-2027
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
#      Studio and Xcode need nothing but themselves;
#   6. every list of what the library may take from outside (calls-*.txt,
#      toolchain.txt) that a description hands to test/check_syms.py
#      exists, spelt as it is named, and every such list is handed to it by
#      one of them: a list that no build reads is wrong the first time a
#      call is added;
#   7. vmsrt.dll is signed after its build (projects/common.props, target
#      VmsrtSign, calls tools/sign-files.ps1), and the script asks for what a
#      signature has to have: the certificate known by its whole SHA-256
#      hash, SHA-256 for the file, and always a timestamp;
#   8. the PowerShell scripts, which cannot be run where the tests of Linux
#      run, as far as their text shows it: brackets and quotes balance, and
#      every variable that is read is assigned somewhere. PowerShell reads a
#      misspelt variable as empty without a word - in a script nobody has
#      run here that is the likeliest mistake and the hardest to see.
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
        return ('; Copyright (C) Bruli, 2026-2027. SPDX-License-Identifier: LGPL-2.1-or-later\n; ' +
                made % ' and '.join(lists) + '\nLIBRARY vmsrt\nEXPORTS\n' +
                ''.join('    %s\n    %s\n' % (n, n.upper()) for n in names(*lists)))
    return {
        'exports/vmsrt.def': deffile('exports/core.txt').replace('\n', '\r\n'),
        'exports/vmsrt_farm.def': deffile('exports/core.txt', 'exports/farm.txt').replace('\n', '\r\n'),
        'exports/vmsrt.exp': '# Copyright (C) Bruli, 2026-2027. SPDX-License-Identifier: LGPL-2.1-or-later\n# ' +
                             made % 'exports/core.txt' + '\n' +
                             ''.join('_%s\n_%s\n' % (n, n.upper()) for n in names('exports/core.txt')),
        'src/vrt_version.h': '/* Copyright (C) Bruli, 2026-2027. SPDX-License-Identifier: LGPL-2.1-or-later */\n/* ' +
                             made % 'VERSION' + ' */\n' +
                             '#define VMSRT_VERSION_RC   %s,%s,%s,0\n' % m.groups() +
                             '#define VMSRT_VERSION_STR  "%s"\n' % v,
        'projects/version.xcconfig': '// Copyright (C) Bruli, 2026-2027. SPDX-License-Identifier: LGPL-2.1-or-later\n// ' +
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


# ---- the lists of what the library may take from outside --------------------
def call_lists():
    readers = ('test/tests.cmake', 'projects/check.vcxproj', 'tools/run-tests.sh')
    a_list = r'calls-[\w-]+\.txt|toolchain\.txt'
    named = set()
    for r in readers:
        # whatever case a name is written in: it has to be the file's
        for n in sorted(set(re.findall(r'(?<![\w$.-])(%s)' % a_list, text(r), re.I))):
            named.add(n)
            if not exact(n):
                fault('%s: %s does not exist' % (r, n))
    for n in sorted(f for f in os.listdir(ROOT) if re.fullmatch(a_list, f) and f not in named):
        fault('%s: none of %s hands it to test/check_syms.py' % (n, ', '.join(readers)))


# ---- code signing -----------------------------------------------------------
SIGN = 'tools/sign-files.ps1'


def signing():
    t = re.search(r'<Target Name="VmsrtSign" AfterTargets="PostBuildEvent" Condition="([^"]*)">\s*'
                  r'<Exec Command="([^"]*)" />\s*</Target>', text('projects/common.props'))
    call = ('powershell -NoProfile -ExecutionPolicy Bypass -File "$(MSBuildThisFileDirectory)..\\%s" '
            '-Configuration "$(Configuration)" -Path "$(TargetPath)"' % SIGN.replace('/', '\\'))
    if not t or t.group(1) != "'$(ConfigurationType)' == 'DynamicLibrary'" or t.group(2).replace('&quot;', '"') != call:
        fault('projects/common.props: the target VmsrtSign does not sign the DLL after its build with %s' % SIGN)
    if not exact(SIGN):
        fault('%s does not exist' % SIGN)
        return
    s = text(SIGN)

    def holds(what, *found):
        if not all(found):
            fault('%s: %s' % (SIGN, what))
    servers = re.search(r"(?m)^\$DefaultTimestampUrls = @\(('https?://[^']+'(?:, 'https?://[^']+')*)\)$", s)
    holds('the certificate is not named by its whole SHA-256 hash, or there is no timestamp server',
          re.search(r"(?m)^\$DefaultCertificateHash = '[0-9A-F]{64}'$", s), servers,
          'if ($certHash.Length -ne 64) {' in s)
    # The certificate is known by its SHA-256 hash everywhere: it is found
    # by it, and a signature counts only if its signer has it. signtool
    # selects by SHA-1 alone; what it gets is the found certificate's own.
    holds('the certificate is not found by its SHA-256 hash and the signer not checked by it',
          '$digest = $sha.ComputeHash($Certificate.RawData)' in s,
          'Where-Object { (Get-CertificateHash $_) -eq $Hash })' in s,
          '$signer = Get-CertificateHash $signature.SignerCertificate' in s, 'if ($signer -ne $Hash) {' in s,
          '$selector = [string]$certificate.Certificate.Thumbprint' in s,
          '.Thumbprint' not in s.replace('$certificate.Certificate.Thumbprint', ''))
    # /td has to follow /tr, or signtool asks for a SHA-1 timestamp; and
    # there must be no way through the script that signs without /tr
    args = re.findall(r'(?m)^\s*\$arguments \+?= @\(([^)]*)\)', s)
    holds('a file is not signed with SHA-256, or can be signed without an RFC 3161 timestamp',
          len(args) == 2, "'/sha1', $Thumbprint" in ' '.join(args[:1]),
          "'/fd', 'SHA256', '/tr', $url, '/td', 'SHA256'" in ' '.join(args[1:]),
          ' '.join(args).count("'/tr'") == 1, "'/t'" not in ' '.join(args), s.count('& $Tool') == 1)
    # A key on a USB token: a failure of the token ends the signing at
    # once - every further attempt would ask for the PIN again, and wrong
    # PINs lock a token
    holds('a USB token that cannot be used is asked again',
          "if ($key) { return @{ Said = $said; Key = $true } }" in s and
          s.index('if ($key) { return') < s.index('Start-Sleep -Seconds 3'))


# ---- PowerShell, read as text -----------------------------------------------
def powershell(path):
    s = text(path)
    code, i, n = [], 0, len(s)
    while i < n:
        c = s[i]
        if c == '#':                       # a comment, to the end of its line
            i = s.find('\n', i) if '\n' in s[i:] else n
        elif c == '`':                     # an escaped character
            i += 2
        elif c == "'":                     # '...': nothing in it is read; '' is a quote
            j = i + 1
            while j < n and (s[j] != "'" or s[j + 1:j + 2] == "'"):
                j += 2 if s[j] == "'" else 1
            if j >= n or '\n' in s[i:j]:
                fault('%s: line %d: a quote is not closed' % (path, s.count('\n', 0, i) + 1))
                return
            code.append("''")
            i = j + 1
        elif c == '"':                     # "...": its variables are read
            j = i + 1
            while j < n and s[j] != '"':
                j += 2 if s[j] == '`' else 1
            if j >= n or '\n' in s[i:j]:
                fault('%s: line %d: a quote is not closed' % (path, s.count('\n', 0, i) + 1))
                return
            code.append(' ' + ' '.join('$' + v for v in re.findall(r'(?<!`)\$\{?(\w+:?)', s[i:j])) + ' ')
            i = j + 1
        else:
            code.append(c)
            i += 1
    code = ''.join(code)
    opened = []
    for i, c in enumerate(code):
        if c in '([{':
            opened.append((c, code.count('\n', 0, i) + 1))
        elif c in ')]}':
            if not opened or opened.pop()[0] != '([{'[')]}'.index(c)]:
                fault('%s: line %d: a %s closes nothing' % (path, code.count('\n', 0, i) + 1, c))
                return
    if opened:
        fault('%s: line %d: a %s is not closed' % (path, opened[-1][1], opened[-1][0]))
        return
    # what PowerShell sets itself, and names of drives and scopes ($env:X)
    known = {'_', 'null', 'true', 'false', 'LASTEXITCODE', 'Matches', 'args', 'input', 'PSItem'}
    known |= set(re.findall(r'\$(\w+)\s*[+-]?=(?!=)', code))
    known |= set(re.findall(r'\bforeach\s*\(\s*\$(\w+)\s+in\b', code))
    for m in re.finditer(r'\b(?:param|function\s+[\w-]+)\s*\(', code):   # parameters
        depth, j = 1, m.end()
        while depth:
            depth += {'(': 1, ')': -1}.get(code[j], 0)
            j += 1
        known |= set(re.findall(r'\$(\w+)', code[m.end():j]))
    for name in sorted(set(re.findall(r'\$\{?(\w+)(?![\w:])', code)) - known):
        fault('%s: $%s is read and assigned nowhere' % (path, name))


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
    call_lists()
    signing()
    for script in (SIGN, 'standards/tools/check-syms.ps1'):
        if exact(script):
            powershell(script)
    for b in bad:
        print('check_projects: error: ' + b)
    if not bad:
        print('check_projects: Visual Studio, Xcode and CMake build the same %d sources with the same %d public headers'
              % (len(core), len(heads)))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
