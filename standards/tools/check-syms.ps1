# Copyright (C) Bruli, 2026-2027
#
# This program is free software: you can redistribute it and/or modify it
# under the terms of the GNU General Public License as published by the Free
# Software Foundation, version 3.
#
# This program is distributed in the hope that it will be useful, but
# WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
# or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License
# for more details.
#
# You should have received a copy of the GNU General Public License along
# with this program.  If not, see <https://www.gnu.org/licenses/>.
#
# SPDX-License-Identifier: GPL-3.0-only

# check-syms.ps1 - post-build check of vmsrt_static.lib (libvmsrt.sln)
#
# Fails the build if an object of the library refers to a C library memory
# or string function. Every copy in vmsrt goes through LIB$MOVC5 or
# LIB$MOVC5_64 and every allocation through a zone; a reference to memcpy,
# strlen, malloc ... means that rule was broken - by the code or by the
# compiler, which turns byte loops into such calls unless -fno-builtin is
# given (common.props).
#
# This is the build's safety net for the names that matter most. The
# complete check - every name the objects take from outside the library
# must stand on a list with its reason (calls-windows.txt, with the farm
# calls-cluster-windows.txt, and toolchain.txt) - is test/check_syms.py,
# which the project check runs.
#
#   -Nm    llvm-nm.exe (comes with the ClangCL toolset: $(LLVMInstallDir)\bin)
#   -Path  a .lib, or a directory whose *.obj are checked
#
# Each hit is printed in MSBuild's canonical error format
# ("<file> : error VMSRTSYM: ..."), so Visual Studio lists the object and
# the symbol in the Error List, not only "exited with code 1".
param([Parameter(Mandatory = $true)][string]$Nm,
      [Parameter(Mandatory = $true)][string]$Path)

# Not 'Stop': Windows PowerShell 5.1 turns every stderr line of a native
# program into an error record, and with 'Stop' the first warning llvm-nm
# writes would end the script with exit code 1 and no explanation.
# Failures are detected explicitly below.
$ErrorActionPreference = 'Continue'

# A directory argument written as "$(IntDir)" ends in a backslash; on the
# Windows command line \" escapes the closing quote, which then arrives as
# part of the value. The projects pass "$(IntDir)." - this guards against
# the old form.
$Path = $Path.TrimEnd('"').TrimEnd('\')
if ($Path -eq '') { $Path = '.' }

if (-not (Test-Path -LiteralPath $Nm)) {
    Write-Warning "check-syms: $Nm not found - check skipped (is the ClangCL toolset installed?)"
    exit 0
}
if (Test-Path -LiteralPath $Path -PathType Container) {
    $files = @(Get-ChildItem -LiteralPath $Path -Filter *.obj | ForEach-Object { $_.FullName })
} elseif (Test-Path -LiteralPath $Path -PathType Leaf) {
    $files = @((Resolve-Path -LiteralPath $Path).Path)
} else {
    Write-Host "${Path} : error VMSRTSYM: check-syms: no such file or directory"
    exit 1
}
if ($files.Count -eq 0) { Write-Warning "check-syms: nothing to check in $Path"; exit 0 }

$bad = 'memcpy|memmove|memset|memcmp|memchr|strcpy|strncpy|strcat|strcmp|strncmp|strlen|strstr|strchr|strdup|' +
       'malloc|calloc|realloc|free|wcslen|wcscpy|wcsncpy|wcscat|wcscmp|wmemcpy|wmemmove|wmemset'

# llvm-nm -u lists, per object (or per member of a .lib), a header line
# "<name>:" and then one line per undefined symbol, "U <symbol>". The
# header tells which object a hit comes from. stderr is merged so that
# llvm-nm's own messages are shown, not lost.
$out = & $Nm -u @files 2>&1
$rc = $LASTEXITCODE
$obj = $files[0]
$hits = New-Object System.Collections.Generic.List[string]
foreach ($item in $out) {
    if ($item -is [System.Management.Automation.ErrorRecord]) {
        Write-Host "check-syms: llvm-nm: $item"
        continue
    }
    $line = [string]$item
    if ($line -match '^(.+):\s*$') { $obj = $Matches[1]; continue }
    # the whole symbol must be the name, plain or with exactly the
    # decorations the linker adds: _memcpy (32-bit COFF) or __imp_memcpy
    # (DLL import). A routine of ours whose name ends in one of them
    # (str$free1_dx) must not match.
    if ($line -match "\s((__imp_|_)?($bad))\s*$") {
        $hits.Add("${obj} : error VMSRTSYM: refers to $($Matches[1]) - use LIB`$MOVC5 / LIB`$MOVC5_64 (vrt`$`$move, vrt`$`$fill) or a zone instead")
    }
}
if ($rc -ne 0) {
    Write-Host "${Path} : error VMSRTSYM: llvm-nm failed with exit code $rc"
    exit 1
}
if ($hits.Count -gt 0) {
    $hits | Sort-Object -Unique | ForEach-Object { Write-Host $_ }
    exit 1
}
Write-Host "check-syms: ${Path}: no C library memory/string functions"
exit 0
