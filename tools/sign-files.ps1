# Copyright (C) Bruli, 2026-2027
# SPDX-License-Identifier: GPL-3.0-only
#
# sign-files.ps1 - signs vmsrt.dll, with a timestamp, or checks that it is
# signed
#
# Called by the build itself, so that nothing unsigned leaves it:
#
#   projects\common.props   target VmsrtSign: vmsrt.dll, when its project
#                           has been built. The static library is not a
#                           file that can carry a signature, and the test
#                           programs are not shipped.
#
#   -Path           the files (.dll, .exe)
#   -Configuration  the configuration being built; decides whether to sign
#                   when VMSRT_SIGN says nothing
#   -Verify         do not sign: check
#
# What is signed with, and what can be set from outside. The settings are
# environment variables, which reach every project of a build alike.
#
#   the certificate   $DefaultCertificateHash below: the SHA-256 hash of
#                     the code-signing certificate - of its DER encoding, what
#                     a certificate viewer calls its SHA-256 fingerprint. Not
#                     the "Thumbprint" of the certificate dialog of Windows:
#                     that is its SHA-1 hash. A renewed certificate has a new
#                     hash - change it here. VMSRT_SIGN_HASH overrides it
#                     for one machine, with the SHA-256 hash as well. The
#                     certificate is looked for, with its private key, in the
#                     personal store of the account that builds and then in
#                     that of the computer. To see the SHA-256 hashes of the
#                     certificates there:
#                       Get-ChildItem Cert:\CurrentUser\My, Cert:\LocalMachine\My |
#                         ForEach-Object { [BitConverter]::ToString(
#                           [Security.Cryptography.SHA256]::Create().ComputeHash($_.RawData)) -replace '-', '' }
#   the timestamp     $DefaultTimestampUrls below: RFC 3161 servers, tried
#                     in turn. VMSRT_SIGN_TIMESTAMP overrides them (several
#                     separated by ';'). Every signature gets a timestamp:
#                     without one it stops counting on the day the
#                     certificate expires, with one it stays valid for what
#                     was signed before that day. There is no switch for
#                     signing without - a build that reaches no timestamp
#                     server fails. The machine that builds therefore needs
#                     HTTP access to one of the servers, and signtool asks
#                     them directly: it does not use the proxy set for the
#                     user (the machine's WinHTTP proxy is what is reported
#                     to work, "netsh winhttp set proxy").
#   VMSRT_SIGN        required  sign; the build fails if that is not possible
#                     auto      sign if the certificate is on this machine;
#                               warn and go on if it is not - the warning
#                               lists the code-signing certificates that
#                               are there, with their SHA-256 hashes
#                     off       do not sign
#                     Without it: auto for a Release build, off for any
#                     other.
#   VMSRT_SIGNTOOL    signtool.exe, if it is not found by itself (the PATH,
#                     then the newest installed Windows SDK)
#
# SHA-256 for the digest of the file and for the timestamp. A file that
# already carries a timestamped signature of this certificate is left
# alone, so the step costs a moment when a project is built again without
# changes, and a signed file is never signed a second time.
#
# This script cannot be run where the tests of Linux run.
# test\check_projects.py reads it as text, and checks that the project calls
# it.
param([string[]]$Path = @(),
      [string]$Configuration = 'Release',
      [switch]$Verify)

$DefaultCertificateHash = '959FC2B0E627CE84011B30BBCC10C003781112BD16A3F312CA2FBC676FC3E26C'
$DefaultTimestampUrls = @('http://timestamp.digicert.com', 'http://timestamp.sectigo.com')
# the description that goes into the signature (signtool /d)
$Description = 'libvmsrt'

# Not 'Stop': Windows PowerShell 5.1 turns every stderr line of a native
# program into an error record, and with 'Stop' the first line signtool
# writes there would end the script without an explanation. Failures are
# detected explicitly below.
$ErrorActionPreference = 'Continue'

function Write-Line([string]$Text) {
    Write-Host ('sign-files: ' + $Text)
}

# $Kind is 'error' or 'warning'. The line has MSBuild's canonical form, so
# Visual Studio lists it under Errors or Warnings instead of showing only
# "exited with code 1".
function Write-Problem([string]$Kind, [string]$Text) {
    Write-Host ('sign-files : ' + $Kind + ' VMSRTSIGN: ' + $Text)
}

# signtool.exe, or '' if there is none. A project is built with the
# Windows SDK on the PATH; a call by hand may run without it - hence the
# search.
function Find-SignTool {
    $given = [string]$env:VMSRT_SIGNTOOL
    if ($given -ne '') {
        if (Test-Path -LiteralPath $given -PathType Leaf) { return $given }
        return ''
    }
    $onPath = @(Get-Command -Name 'signtool.exe' -CommandType Application -ErrorAction SilentlyContinue)
    if ($onPath.Count -gt 0) { return [string]$onPath[0].Path }
    $roots = @()
    foreach ($key in @('HKLM:\SOFTWARE\Microsoft\Windows Kits\Installed Roots',
                       'HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows Kits\Installed Roots')) {
        $kits = Get-ItemProperty -LiteralPath $key -Name 'KitsRoot10' -ErrorAction SilentlyContinue
        if ($null -ne $kits -and [string]$kits.KitsRoot10 -ne '') { $roots += [string]$kits.KitsRoot10 }
    }
    foreach ($programs in @([string]${env:ProgramFiles(x86)}, [string]$env:ProgramFiles)) {
        if ($programs -ne '') { $roots += (Join-Path $programs 'Windows Kits\10') }
    }
    foreach ($root in $roots) {
        $bin = Join-Path $root 'bin'
        if (-not (Test-Path -LiteralPath $bin -PathType Container)) { continue }
        # bin\<SDK version>\x64, the newest SDK first; then bin\x64, where
        # the first Windows 10 SDKs put their tools
        $folders = @(Get-ChildItem -LiteralPath $bin -Directory -ErrorAction SilentlyContinue |
                     Where-Object { $_.Name -match '\A[0-9]+(\.[0-9]+){1,3}\z' } |
                     Sort-Object -Property @{ Expression = { [version]$_.Name } } -Descending |
                     ForEach-Object { $_.FullName })
        $folders += $bin
        foreach ($folder in $folders) {
            foreach ($arch in @('x64', 'x86')) {
                $candidate = Join-Path $folder ($arch + '\signtool.exe')
                if (Test-Path -LiteralPath $candidate -PathType Leaf) { return $candidate }
            }
        }
    }
    return ''
}

# The SHA-256 hash of a certificate, as 64 hex digits in capitals: the hash
# of its DER encoding (RawData), the same bytes a certificate viewer hashes
# for its SHA-256 fingerprint. Computed here rather than asked of .NET
# (GetCertHashString with an algorithm): the .NET Framework under Windows
# PowerShell 5.1 has that only from version 4.8 on, and the hash of the
# bytes is the same everywhere.
function Get-CertificateHash($Certificate) {
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try {
        $digest = $sha.ComputeHash($Certificate.RawData)
    } finally {
        $sha.Dispose()
    }
    return ([System.BitConverter]::ToString($digest) -replace '-', '')
}

# The certificate with this SHA-256 hash: in the personal store of the
# account that builds, then in that of the computer; one that has its
# private key is preferred. $null, or the certificate, whether it has the
# key, and whether signtool has to be pointed at the computer's store (/sm).
function Find-Certificate([string]$Hash) {
    $withoutKey = $null
    foreach ($location in @('CurrentUser', 'LocalMachine')) {
        $all = @()
        try {
            $all = @(Get-ChildItem -LiteralPath ('Cert:\' + $location + '\My') -ErrorAction Stop |
                     Where-Object { (Get-CertificateHash $_) -eq $Hash })
        } catch {
            $all = @()
        }
        foreach ($one in $all) {
            $entry = @{ Certificate = $one; HasKey = [bool]$one.HasPrivateKey; Machine = ($location -eq 'LocalMachine') }
            if ($entry.HasKey) { return $entry }
            if ($null -eq $withoutKey) { $withoutKey = $entry }
        }
    }
    return $withoutKey
}

# The code-signing certificates that could sign here - with the code
# signing usage and their private key, in either store - as a text for the
# message when the wanted one is not among them. A Release build without
# VMSRT_SIGN only warns then, and the library comes out unsigned; the
# message has to say what to put right. The likely causes all show in this
# list: a hash copied from the wrong place (the SHA-1 thumbprint, the
# SHA-256 of a .cer file in Base64 rather than of the certificate's DER
# bytes, the hash of the certificate before a renewal) is the hash of a
# certificate listed here; a certificate on a token that is not plugged
# in, or in the store of another account, is not listed at all.
function Get-SigningCertificates {
    $found = @()
    foreach ($location in @('CurrentUser', 'LocalMachine')) {
        $all = @()
        try {
            $all = @(Get-ChildItem -Path ('Cert:\' + $location + '\My') -CodeSigningCert -ErrorAction Stop)
        } catch {
            $all = @()
        }
        foreach ($one in $all) {
            $found += ('"' + $one.Subject + '" in ' + $location + '\My, SHA-256 ' + (Get-CertificateHash $one) +
                       ', valid to ' + $one.NotAfter.ToString('yyyy-MM-dd'))
        }
    }
    if ($found.Count -eq 0) { return 'none' }
    return ($found -join '; ')
}

# What can be said of a file's signature. State is 'signed' only for a
# signature of the wanted certificate - its SHA-256 hash is $Hash - that
# covers the file as it is and carries a timestamp; otherwise it says what
# is wrong. Remark, with
# 'signed': why this computer does not call the signature valid, if it does
# not - usually a root certificate it lacks, which says nothing against the
# signature.
function Get-SignatureState([string]$File, [string]$Hash) {
    $signature = $null
    try {
        $signature = Get-AuthenticodeSignature -LiteralPath $File -ErrorAction Stop
    } catch {
        return @{ State = ('not examined: ' + $_.Exception.Message); Remark = '' }
    }
    if ($null -eq $signature -or $null -eq $signature.SignerCertificate) {
        return @{ State = 'not signed'; Remark = '' }
    }
    $status = [string]$signature.Status
    if ($status -eq 'HashMismatch') {
        return @{ State = 'changed after it was signed'; Remark = '' }
    }
    $signer = Get-CertificateHash $signature.SignerCertificate
    if ($signer -ne $Hash) {
        return @{ State = ('signed with another certificate (SHA-256 ' + $signer + ')'); Remark = '' }
    }
    if ($null -eq $signature.TimeStamperCertificate) {
        return @{ State = 'signed without a timestamp'; Remark = '' }
    }
    $remark = ''
    if ($status -ne 'Valid') { $remark = [string]$signature.StatusMessage }
    return @{ State = 'signed'; Remark = $remark }
}

# Signs one file. Said: '' if it then carries the signature and the
# timestamp, otherwise what went wrong. Each timestamp server is tried
# twice: they are public services and now and then one does not answer.
#
# Key: the private key could not be used - it is on a USB token or a smart
# card, and the token is not plugged in, or the prompt for its PIN was
# cancelled or given a wrong PIN. signtool reports these as errors of the
# smart card subsystem (SCARD_E_..., SCARD_W_..., 0x8010xxxx), as a key
# container that is not there (NTE_BAD_KEYSET, 0x80090016: the token's
# key with the token pulled out) or as a cancelled operation (0x800704C7),
# by number in any language of Windows.
# Asking again cures none of them: every attempt would ask for the PIN once
# more - four times for each file - and wrong PINs lock a token. So there
# is no second attempt, and the caller signs no further file.
#
# signtool picks a certificate from a store by its SHA-1 hash only (/sha1);
# it has no option for the SHA-256 hash. $Thumbprint is therefore the SHA-1
# hash of the certificate Find-Certificate found by its SHA-256 hash $Hash
# - the certificate's own, read from it, not a second setting that could
# name another one. And it is not trusted further than that: the file is
# looked at after signing, and counts as signed only if its signer has the
# SHA-256 hash $Hash. A certificate in the store that shared the SHA-1 hash
# with the one wanted - a SHA-1 collision someone would have had to make
# and put there - would be found out at that point, not used.
function Invoke-Signing([string]$Tool, [string]$File, [string]$Thumbprint, [string]$Hash, [bool]$Machine,
                        [string[]]$Urls, [string]$Text) {
    $said = 'no timestamp server to ask'
    $key = $false
    foreach ($url in $Urls) {
        foreach ($attempt in @(1, 2)) {
            $arguments = @('sign', '/sha1', $Thumbprint, '/s', 'My')
            if ($Machine) { $arguments += '/sm' }
            # /td after /tr: given the other way round, signtool asks the
            # server for a SHA-1 timestamp
            $arguments += @('/fd', 'SHA256', '/tr', $url, '/td', 'SHA256', '/d', $Text, $File)
            $raw = & $Tool @arguments 2>&1
            $code = $LASTEXITCODE
            if ($code -eq 0) {
                # signtool's word is not taken for it: the file is looked at
                $after = Get-SignatureState $File $Hash
                if ($after.State -eq 'signed') { return @{ Said = ''; Key = $false } }
                $said = 'signtool reported success, but the file is ' + $after.State
            } else {
                $lines = @($raw | ForEach-Object { ([string]$_).Trim() } | Where-Object { $_ -ne '' })
                $said = ($lines -join ' / ') + ' (signtool exit code ' + $code + ', attempt ' + $attempt +
                        ' with the timestamp server ' + $url + ')'
                $key = (($lines -join ' ') -match '0x8010[0-9A-Fa-f]{4}|0x80090016|0x800704[Cc]7')
            }
            if ($key) { return @{ Said = $said; Key = $true } }
            Start-Sleep -Seconds 3
        }
    }
    return @{ Said = $said; Key = $false }
}

# ---- settings -------------------------------------------------------------
$mode = ([string]$env:VMSRT_SIGN).Trim().ToLowerInvariant()
$why = 'VMSRT_SIGN is off'
if ($mode -eq '') {
    if ($Configuration -eq 'Release') {
        $mode = 'auto'
    } else {
        $mode = 'off'
        $why = 'a ' + $Configuration + ' build; VMSRT_SIGN=required signs it as well'
    }
}
if (@('required', 'auto', 'off') -notcontains $mode) {
    Write-Problem 'error' ('VMSRT_SIGN is "' + $env:VMSRT_SIGN + '"; it must be required, auto or off')
    exit 1
}
if ($mode -eq 'off') {
    Write-Line ('nothing signed or checked (' + $why + ')')
    exit 0
}
$severity = 'warning'
if ($mode -eq 'required') { $severity = 'error' }

$certHash = [string]$env:VMSRT_SIGN_HASH
if ($certHash.Trim() -eq '') { $certHash = $DefaultCertificateHash }
# Copied from a certificate viewer, a hash comes with blanks or colons and
# sometimes with an invisible character in front: only the hex digits
# count.
$certHash = ($certHash -replace '[^0-9A-Fa-f]', '').ToUpperInvariant()
if ($certHash.Length -ne 64) {
    # 40 digits is the "Thumbprint" of the certificate dialog of Windows -
    # the SHA-1 hash, which names the certificate no more here
    $hint = ''
    if ($certHash.Length -eq 40) { $hint = '; 40 hex digits is the SHA-1 thumbprint, which is no longer used' }
    Write-Problem 'error' ('the hash of the signing certificate must be its SHA-256 hash, 64 hex digits ' +
                           '(VMSRT_SIGN_HASH, or $DefaultCertificateHash in tools\sign-files.ps1)' + $hint)
    exit 1
}

$urls = @(([string]$env:VMSRT_SIGN_TIMESTAMP) -split '[;,\s]+' | Where-Object { $_ -ne '' })
if ($urls.Count -eq 0) { $urls = $DefaultTimestampUrls }
foreach ($url in $urls) {
    if ($url -notmatch '\Ahttps?://') {
        Write-Problem 'error' ('"' + $url + '" is not the address of a timestamp server (VMSRT_SIGN_TIMESTAMP)')
        exit 1
    }
}

$files = @()
foreach ($item in $Path) {
    if ([string]$item -eq '') { continue }
    if (-not (Test-Path -LiteralPath $item -PathType Leaf)) {
        Write-Problem 'error' ('no such file: ' + $item)
        exit 1
    }
    $files += (Resolve-Path -LiteralPath $item).Path
}

# ---- checking -------------------------------------------------------------
if ($Verify) {
    $bad = 0
    foreach ($file in $files) {
        $state = Get-SignatureState $file $certHash
        if ($state.State -eq 'signed') {
            Write-Line ($file + ': signed with the certificate SHA-256 ' + $certHash + ', timestamped')
            if ($state.Remark -ne '') {
                Write-Line ('  (this computer does not call the signature valid: ' + $state.Remark + ')')
            }
        } else {
            $bad++
            Write-Problem $severity ($file + ' is ' + $state.State)
        }
    }
    if ($files.Count -eq 0) { Write-Problem $severity 'nothing to check' }
    if (($bad -gt 0 -or $files.Count -eq 0) -and $mode -eq 'required') { exit 1 }
    exit 0
}

# ---- signing --------------------------------------------------------------
if ($files.Count -eq 0) {
    Write-Problem 'error' 'no file to sign (-Path)'
    exit 1
}

# what is signed already needs neither the certificate nor a server
$todo = @()
foreach ($file in $files) {
    $state = Get-SignatureState $file $certHash
    if ($state.State -eq 'signed') {
        Write-Line ((Split-Path -Leaf $file) + ': already signed and timestamped')
    } else {
        $todo += $file
    }
}
if ($todo.Count -eq 0) { exit 0 }

$certificate = Find-Certificate $certHash
$missing = ''
if ($null -eq $certificate) {
    $missing = 'the code-signing certificate with the SHA-256 hash ' + $certHash + ' is neither in the personal ' +
               'certificate store of ' + [Environment]::UserDomainName + '\' + [Environment]::UserName +
               ' nor in that of this computer (one on a USB token is there once the token is plugged in and ' +
               'its software has put the certificate into the personal store)'
} elseif (-not $certificate.HasKey) {
    $missing = 'the code-signing certificate with the SHA-256 hash ' + $certHash + ' is on this machine without ' +
               'its private key'
}
if ($missing -ne '') {
    $missing += ('. Code-signing certificates with their private key on this machine: ' + (Get-SigningCertificates))
    if ($mode -eq 'required') {
        Write-Problem 'error' ('cannot sign: ' + $missing)
        exit 1
    }
    Write-Problem 'warning' ('not signed: ' + $missing + '. Set VMSRT_SIGN=off to build without signing and without ' +
                             'this warning, VMSRT_SIGN=required to make it an error.')
    exit 0
}
# The certificate is here: from now on everything that keeps the files from
# being signed is an error, in either mode.
$now = Get-Date
if ($certificate.Certificate.NotAfter -lt $now -or $certificate.Certificate.NotBefore -gt $now) {
    Write-Problem 'error' ('cannot sign: the certificate with the SHA-256 hash ' + $certHash + ' is valid from ' +
                           $certificate.Certificate.NotBefore.ToString('yyyy-MM-dd') + ' to ' +
                           $certificate.Certificate.NotAfter.ToString('yyyy-MM-dd') +
                           '. The hash of its successor goes into tools\sign-files.ps1.')
    exit 1
}
$tool = Find-SignTool
if ($tool -eq '') {
    Write-Problem 'error' ('cannot sign: signtool.exe not found. It is part of the Windows SDK, which comes with the ' +
                           'C++ workload of Visual Studio; VMSRT_SIGNTOOL can name it.')
    exit 1
}

# the SHA-1 hash signtool selects the certificate by: the found
# certificate's own (Invoke-Signing says why it is the SHA-1 hash)
$selector = [string]$certificate.Certificate.Thumbprint
$failed = 0
foreach ($file in $todo) {
    $result = Invoke-Signing $tool $file $selector $certHash $certificate.Machine $urls $Description
    if ($result.Said -eq '') {
        Write-Line ((Split-Path -Leaf $file) + ': signed with "' + $certificate.Certificate.Subject + '" (SHA-256 ' +
                    $certHash + '), timestamped')
    } elseif ($result.Key) {
        # the certificate is in the store, its key on a token that cannot
        # be used now: for "auto" that is a certificate that is not here
        $missing = 'the private key of the certificate with the SHA-256 hash ' + $certHash + ' could not be ' +
                   'used - is the USB token plugged in, and was its PIN given? ' + $result.Said
        if ($mode -eq 'required') {
            Write-Problem 'error' ('cannot sign ' + $file + ': ' + $missing)
            exit 1
        }
        Write-Problem 'warning' ('not signed: ' + $file + ' and what follows it in this call. ' + $missing)
        exit 0
    } else {
        $failed++
        Write-Problem 'error' ('could not sign ' + $file + ': ' + $result.Said)
    }
}
if ($failed -gt 0) { exit 1 }
exit 0
