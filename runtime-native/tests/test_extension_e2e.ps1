# test_extension_e2e.ps1 - end-to-end CLI tests for the generic Native Extension
# ABI v1 (core only; product-neutral fixture).
#
# Drives the real jadeer.exe (self-hosted stage1 compiler through jadeer-vm)
# and jadeer-vm.exe.  Every scenario lives in a fresh temp directory so the
# invoking working directory (--extension-cwd plumbing) is exercised for real.
#
# Parameters are supplied by ctest:
#   -Jadeer <jadeer.exe> -Vm <jadeer-vm.exe> -Jbc <jadeer-jbc.exe>
#   -FixtureDll <ext-smoke.dll> -RepoRoot <repo root>
param(
    [Parameter(Mandatory = $true)][string]$Jadeer,
    [Parameter(Mandatory = $true)][string]$Vm,
    [Parameter(Mandatory = $true)][string]$Jbc,
    [Parameter(Mandatory = $true)][string]$FixtureDll,
    [Parameter(Mandatory = $true)][string]$RepoRoot
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$script:Checks = 0
function Assert-True {
    param([bool]$Cond, [string]$What)
    $script:Checks++
    if (-not $Cond) { throw "ASSERT FAILED: $What" }
}

function Invoke-Tool {
    param([string]$Exe, [string[]]$ArgList, [string]$Cwd)
    $prev = Get-Location
    $prevEap = $ErrorActionPreference
    try {
        Set-Location -LiteralPath $Cwd
        # native tools write diagnostics to stderr; do not let Windows
        # PowerShell turn those lines into terminating errors
        $ErrorActionPreference = 'Continue'
        $out = & $Exe @ArgList 2>&1 | Out-String
        $code = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $prevEap
        Set-Location -LiteralPath $prev
    }
    return [pscustomobject]@{ ExitCode = $code; Output = $out }
}

function Write-Utf8 {
    param([string]$Path, [string]$Text)
    [System.IO.File]::WriteAllText($Path, $Text, (New-Object System.Text.UTF8Encoding($false)))
}

$Jadeer = (Resolve-Path -LiteralPath $Jadeer).Path
$Vm = (Resolve-Path -LiteralPath $Vm).Path
$Jbc = (Resolve-Path -LiteralPath $Jbc).Path
$FixtureDll = (Resolve-Path -LiteralPath $FixtureDll).Path
$RepoRoot = (Resolve-Path -LiteralPath $RepoRoot).Path

$manifestSrc = Join-Path $RepoRoot 'runtime-native\tests\ext_fixture\jadeer-extension.json'
Assert-True (Test-Path -LiteralPath $manifestSrc) "fixture manifest exists: $manifestSrc"
$stage1 = Join-Path $RepoRoot 'build\selfhost\stage1.jbc'
Assert-True (Test-Path -LiteralPath $stage1) "stage1.jbc exists: $stage1"

$env:JADEER_STAGE1 = $stage1
$env:JADEER_VM = $Vm
$env:JADEER_EXTENSION_PATH = ''
$env:JADEER_EXT_SMOKE_INIT_FAIL = ''

$tmpRoot = [System.IO.Path]::GetTempPath()
$base = Join-Path $tmpRoot ("jadeer-ext-e2e-" + $PID)
if (Test-Path -LiteralPath $base) { Remove-Item -Recurse -Force -LiteralPath $base }
New-Item -ItemType Directory -Path $base | Out-Null

$smokeSrc = @'
from std.extsmoke import add, greet, is_even, half, echo_string, concat3, sum_to, ping
from std.extsmoke import fail_bad_state, fail_engine, fail_bad_arg, fail_unsupported, fail_oom, fail_internal
from std.extsmoke import add as plus

func main() -> void:
    print(add(40, 2))
    print(plus(1, 2))
    print(greet("Ada"))
    print(is_even(4))
    print(half(7.0))
    print(echo_string("h\u00e9llo"))
    print(concat3("a", "b", "c"))
    print(sum_to(10))
    ping()
    try:
        fail_bad_state()
    except HostBadState as e:
        print("caught-state:" + e.message)
    try:
        fail_engine()
    except HostError as e:
        print("caught-engine:" + e.message)
    try:
        fail_bad_arg()
    except HostBadArg as e:
        print("caught-badarg:" + e.message)
    try:
        fail_unsupported()
    except HostBadArg as e:
        print("caught-unsupported:" + e.message)
    try:
        fail_oom()
    except HostError as e:
        print("caught-oom:" + e.message)
    try:
        fail_internal()
    except HostError as e:
        print("caught-internal:" + e.message)
    print("done")
'@

$uncaughtSrc = @'
from std.extsmoke import fail_bad_arg

func main() -> void:
    print("before")
    fail_bad_arg()
    print("after")
'@

$plainSrc = @'
func main() -> void:
    print(1 + 2)
'@

$unknownFnSrc = @'
from std.extsmoke import nope

func main() -> void:
    nope()
'@

$wildcardSrc = @'
from std.extsmoke import *

func main() -> void:
    pass
'@

$namespaceSrc = @'
import std.extsmoke as e

func main() -> void:
    pass
'@

function New-Project {
    param([string]$Name, [bool]$WithDll, [bool]$WithManifest, [string]$ManifestText)
    $p = Join-Path $base $Name
    New-Item -ItemType Directory -Path $p | Out-Null
    if ($WithManifest -or $WithDll -or $ManifestText -ne '') {
        $ext = Join-Path $p 'extensions\extsmoke'
        New-Item -ItemType Directory -Path $ext -Force | Out-Null
        if ($ManifestText -ne '') {
            Write-Utf8 (Join-Path $ext 'jadeer-extension.json') $ManifestText
        } elseif ($WithManifest) {
            Copy-Item -LiteralPath $manifestSrc -Destination (Join-Path $ext 'jadeer-extension.json') -Force
        }
        if ($WithDll) {
            Copy-Item -LiteralPath $FixtureDll -Destination (Join-Path $ext 'ext-smoke.dll') -Force
        }
    }
    return $p
}

try {
    # ---- 1. valid manifest + DLL: check / build / run / vm run ---------------
    $ok = New-Project -Name 'ok' -WithDll $true -WithManifest $true -ManifestText ''
    Write-Utf8 (Join-Path $ok 'smoke.jde') $smokeSrc
    Write-Utf8 (Join-Path $ok 'uncaught.jde') $uncaughtSrc

    $r = Invoke-Tool $Jadeer @('check', 'smoke.jde') $ok
    Assert-True ($r.ExitCode -eq 0) "check ok exit 0 (got $($r.ExitCode)): $($r.Output)"

    $r = Invoke-Tool $Jadeer @('build', 'smoke.jde', '-o', 'smoke.jbc') $ok
    Assert-True ($r.ExitCode -eq 0) "build ok exit 0 (got $($r.ExitCode)): $($r.Output)"
    Assert-True (Test-Path -LiteralPath (Join-Path $ok 'smoke.jbc')) 'smoke.jbc written'

    $r = Invoke-Tool $Vm @('smoke.jbc') $ok
    Assert-True ($r.ExitCode -eq 0) "jadeer-vm smoke exit 0 (got $($r.ExitCode)): $($r.Output)"
    foreach ($needle in @('42', 'hello, Ada', 'true', '3.5', 'h' + [char]0xE9 + 'llo', 'abc', '55',
                          'caught-state:std.extsmoke.fail_bad_state: bad-state: synthetic bad-state from ext',
                          'caught-engine:std.extsmoke.fail_engine: engine: synthetic engine failure (code 4)',
                          'caught-badarg:std.extsmoke.fail_bad_arg: bad-arg: synthetic bad-arg from ext',
                          'caught-unsupported:std.extsmoke.fail_unsupported: unsupported: synthetic unsupported from ext',
                          'caught-oom:std.extsmoke.fail_oom: out-of-memory: synthetic out-of-memory',
                          'caught-internal:std.extsmoke.fail_internal: internal: synthetic internal error',
                          'done')) {
        Assert-True ($r.Output -match [regex]::Escape($needle)) "jadeer-vm smoke output contains [$needle]"
    }

    $r = Invoke-Tool $Jadeer @('run', 'smoke.jde') $ok
    Assert-True ($r.ExitCode -eq 0) "jadeer run smoke exit 0 (got $($r.ExitCode)): $($r.Output)"
    Assert-True ($r.Output -match 'hello, Ada') 'jadeer run smoke produced expected output'

    # uncaught extension error: exit 1, class + token on stderr, "after" not printed
    $r = Invoke-Tool $Jadeer @('run', 'uncaught.jde') $ok
    Assert-True ($r.ExitCode -eq 1) "jadeer run uncaught exit 1 (got $($r.ExitCode))"
    Assert-True ($r.Output -match 'Uncaught HostBadArg') 'uncaught HostBadArg class shown'
    Assert-True ($r.Output -match 'std\.extsmoke\.fail_bad_arg: bad-arg:') 'uncaught message has canonical + token'
    Assert-True ($r.Output -notmatch 'after') 'execution did not continue after the extension error'
    Assert-True ($r.Output -match 'before') 'output before the error was preserved'

    # jadeer-jbc must not crash on an extension-aware image and gives a readable error
    $r = Invoke-Tool $Jbc @('validate', 'smoke.jbc') $ok
    Assert-True ($r.ExitCode -eq 3) "jadeer-jbc validate of extension image exit 3 (got $($r.ExitCode))"
    Assert-True ($r.Output -match 'missing extension') 'jadeer-jbc prints a readable missing-extension error'

    # ---- 2. JADEER_EXTENSION_PATH resolves the same manifest from another cwd --
    $envOnly = Join-Path $base 'envonly'
    New-Item -ItemType Directory -Path $envOnly | Out-Null
    Write-Utf8 (Join-Path $envOnly 'smoke.jde') $smokeSrc
    $env:JADEER_EXTENSION_PATH = (Join-Path $ok 'extensions')
    $r = Invoke-Tool $Jadeer @('check', 'smoke.jde') $envOnly
    Assert-True ($r.ExitCode -eq 0) "check via JADEER_EXTENSION_PATH exit 0 (got $($r.ExitCode)): $($r.Output)"
    # both JADEER_EXTENSION_PATH (absolute) and <cwd>/extensions point at the same
    # files -> must not be reported as a duplicate module
    $r = Invoke-Tool $Jadeer @('check', 'smoke.jde') $ok
    Assert-True ($r.ExitCode -eq 0) "duplicate root via env + cwd/extensions is de-duplicated (got $($r.ExitCode)): $($r.Output)"
    $env:JADEER_EXTENSION_PATH = ''

    # ---- 3. manifest present, DLL missing: compiles; vm exits 3; run exits 5 --
    $noDll = New-Project -Name 'nodll' -WithDll $false -WithManifest $true -ManifestText ''
    Write-Utf8 (Join-Path $noDll 'smoke.jde') $smokeSrc
    $r = Invoke-Tool $Jadeer @('build', 'smoke.jde', '-o', 'smoke.jbc') $noDll
    Assert-True ($r.ExitCode -eq 0) "build with manifest-only succeeds (got $($r.ExitCode)): $($r.Output)"
    $r = Invoke-Tool $Vm @('smoke.jbc') $noDll
    Assert-True ($r.ExitCode -eq 3) "vm with missing DLL exit 3 (got $($r.ExitCode))"
    Assert-True ($r.Output -match 'cannot load module .*: missing extension') 'vm prints missing-extension load failure'
    Assert-True ($r.Output -match 'missing extension: std\.extsmoke\.add') 'vm prints the missing canonical name'
    Assert-True ($r.Output -match "declared by extension 'jadeer-ext-smoke'") 'vm prints the declaring extension name'
    Assert-True ($r.Output -match 'library not found:') 'vm prints the library-not-found reason keyword'
    $r = Invoke-Tool $Jadeer @('run', 'smoke.jde') $noDll
    Assert-True ($r.ExitCode -eq 5) "jadeer run with missing adapter DLL exit 5 (got $($r.ExitCode)): $($r.Output)"

    # --no-builtins: extension image cannot load through the extension path
    Copy-Item -LiteralPath $FixtureDll -Destination (Join-Path $noDll 'extensions\extsmoke\ext-smoke.dll') -Force
    $r = Invoke-Tool $Vm @('smoke.jbc', '--no-builtins') $noDll
    Assert-True ($r.ExitCode -eq 3) "vm --no-builtins on extension image exit 3 (got $($r.ExitCode))"

    # ---- 4. no manifest at all: compile fails with MissingExtension ----------
    $none = New-Project -Name 'none' -WithDll $false -WithManifest $false -ManifestText ''
    Write-Utf8 (Join-Path $none 'smoke.jde') $smokeSrc
    $r = Invoke-Tool $Jadeer @('check', 'smoke.jde', '--diagnostics-json', 'diag.json') $none
    Assert-True ($r.ExitCode -eq 4) "check without manifest exit 4 (got $($r.ExitCode)): $($r.Output)"
    Assert-True (-not (Test-Path -LiteralPath (Join-Path $none 'smoke.jbc'))) 'no .jbc produced on compile failure'
    $diag = Get-Content -LiteralPath (Join-Path $none 'diag.json') -Raw -Encoding UTF8 | ConvertFrom-Json
    Assert-True ($diag.schemaVersion -eq 1) 'diagnostics schemaVersion == 1'
    Assert-True ($diag.ok -eq $false) 'diagnostics ok == false'
    $first = $diag.diagnostics[0]
    Assert-True ($first.code -eq 'MissingExtension') "diagnostic code MissingExtension (got $($first.code))"
    Assert-True ($first.phase -eq 'sema') "diagnostic phase sema (got $($first.phase))"
    Assert-True ($first.message -match 'std\.extsmoke') 'MissingExtension message names the module'
    Assert-True ($first.message -match 'searched:') 'MissingExtension message lists searched roots'
    $r = Invoke-Tool $Jadeer @('run', 'smoke.jde') $none
    Assert-True ($r.ExitCode -eq 4) "jadeer run without manifest exit 4 (got $($r.ExitCode))"
    $r = Invoke-Tool $Jadeer @('build', 'smoke.jde', '-o', 'smoke.jbc') $none
    Assert-True ($r.ExitCode -eq 4 -and -not (Test-Path -LiteralPath (Join-Path $none 'smoke.jbc'))) 'build without manifest exit 4 and no image'

    # ---- 5. invalid manifest -> InvalidExtensionManifest -------------------
    $badman = New-Project -Name 'badman' -WithDll $false -WithManifest $false -ManifestText '{"manifest_version": 1, "name": '
    Write-Utf8 (Join-Path $badman 'smoke.jde') $smokeSrc
    $r = Invoke-Tool $Jadeer @('check', 'smoke.jde', '--diagnostics-json', 'diag.json') $badman
    Assert-True ($r.ExitCode -eq 4) "check with corrupt manifest exit 4 (got $($r.ExitCode))"
    $diag = Get-Content -LiteralPath (Join-Path $badman 'diag.json') -Raw -Encoding UTF8 | ConvertFrom-Json
    $d0 = $diag.diagnostics[0]
    Assert-True ($diag.ok -eq $false -and $diag.schemaVersion -eq 1) 'invalid manifest diagnostics doc is schemaVersion 1, ok=false'
    Assert-True ($d0.code -eq 'InvalidExtensionManifest') "code InvalidExtensionManifest (got $($d0.code))"
    Assert-True ($d0.phase -eq 'sema') 'InvalidExtensionManifest phase sema'
    Assert-True ($d0.message -match 'jadeer-extension\.json') 'InvalidExtensionManifest message contains the manifest path'
    Assert-True ($d0.message -match 'invalid JSON') 'InvalidExtensionManifest message contains the reason'

    # a bad signature is also InvalidExtensionManifest
    $badsigText = (Get-Content -LiteralPath $manifestSrc -Raw) -replace 'i64\(i64,i64\)', 'i64( i64, i64 )'
    $badsig = New-Project -Name 'badsig' -WithDll $false -WithManifest $false -ManifestText $badsigText
    Write-Utf8 (Join-Path $badsig 'smoke.jde') $smokeSrc
    $r = Invoke-Tool $Jadeer @('check', 'smoke.jde', '--diagnostics-json', 'diag.json') $badsig
    Assert-True ($r.ExitCode -eq 4) "bad signature manifest exit 4 (got $($r.ExitCode))"
    $diag = Get-Content -LiteralPath (Join-Path $badsig 'diag.json') -Raw -Encoding UTF8 | ConvertFrom-Json
    Assert-True ($diag.diagnostics[0].code -eq 'InvalidExtensionManifest') 'bad signature -> InvalidExtensionManifest'

    # ---- 6. unknown export / wildcard / namespace form ---------------------
    $unk = New-Project -Name 'unk' -WithDll $false -WithManifest $true -ManifestText ''
    Write-Utf8 (Join-Path $unk 'unk.jde') $unknownFnSrc
    $r = Invoke-Tool $Jadeer @('check', 'unk.jde', '--diagnostics-json', 'diag.json') $unk
    Assert-True ($r.ExitCode -eq 4) "unknown export exit 4 (got $($r.ExitCode))"
    $diag = Get-Content -LiteralPath (Join-Path $unk 'diag.json') -Raw -Encoding UTF8 | ConvertFrom-Json
    Assert-True ($diag.diagnostics[0].code -eq 'UnresolvedImportName') 'unknown export -> UnresolvedImportName'
    Assert-True ($diag.diagnostics[0].message -match "does not export 'nope'") 'unknown export message style'

    Write-Utf8 (Join-Path $unk 'wild.jde') $wildcardSrc
    $r = Invoke-Tool $Jadeer @('check', 'wild.jde', '--diagnostics-json', 'diagw.json') $unk
    Assert-True ($r.ExitCode -eq 4) "wildcard extension import exit 4 (got $($r.ExitCode))"
    $diag = Get-Content -LiteralPath (Join-Path $unk 'diagw.json') -Raw -Encoding UTF8 | ConvertFrom-Json
    Assert-True ($diag.diagnostics[0].code -eq 'UnresolvedImportName') 'wildcard -> UnresolvedImportName'
    Assert-True ($diag.diagnostics[0].message -match "wildcard import from extension module 'std\.extsmoke' is not supported") 'wildcard message text'

    Write-Utf8 (Join-Path $unk 'ns.jde') $namespaceSrc
    $r = Invoke-Tool $Jadeer @('check', 'ns.jde', '--diagnostics-json', 'diagn.json') $unk
    Assert-True ($r.ExitCode -eq 4) "namespace import std.extsmoke exit 4 (got $($r.ExitCode))"
    $diag = Get-Content -LiteralPath (Join-Path $unk 'diagn.json') -Raw -Encoding UTF8 | ConvertFrom-Json
    Assert-True ($diag.diagnostics[0].code -match 'StdNamespace') 'import std.<ext> keeps StdNamespace'

    # ---- 7. positive isolation: broken extensions never affect plain programs
    $plain = New-Project -Name 'plain' -WithDll $false -WithManifest $false -ManifestText '{ this is not json'
    Write-Utf8 (Join-Path $plain 'plain.jde') $plainSrc
    $r = Invoke-Tool $Jadeer @('check', 'plain.jde') $plain
    Assert-True ($r.ExitCode -eq 0) "plain check with corrupt extension manifest exit 0 (got $($r.ExitCode)): $($r.Output)"
    $r = Invoke-Tool $Jadeer @('run', 'plain.jde') $plain
    Assert-True ($r.ExitCode -eq 0 -and $r.Output -match '3') "plain run with corrupt extension manifest exit 0 (got $($r.ExitCode)): $($r.Output)"
    # a plain .jbc also runs fine in that cwd
    $r = Invoke-Tool $Jadeer @('build', 'plain.jde', '-o', 'plain.jbc') $plain
    Assert-True ($r.ExitCode -eq 0) 'plain build exit 0'
    $r = Invoke-Tool $Vm @('plain.jbc') $plain
    Assert-True ($r.ExitCode -eq 0) "plain jadeer-vm with corrupt extension manifest exit 0 (got $($r.ExitCode))"

    # ---- 9. function-count limit is 1..256 in BOTH the compiler registry
    #         and the runtime loader (0.5.0 / Batch 1) -------------------------
    $limitSrc = @'
from std.biglimit import f255

func main() -> void:
    print(f255(1))
'@
    function New-LimitProject {
        param([string]$Name, [int]$Count)
        $p = Join-Path $base $Name
        $ext = Join-Path $p 'extensions\biglimit'
        New-Item -ItemType Directory -Path $ext -Force | Out-Null
        $parts = New-Object System.Collections.Generic.List[string]
        for ($i = 0; $i -lt $Count; $i++) {
            $parts.Add(('{"name":"f' + $i + '","signature":"i64(i64)"}'))
        }
        $manifest = '{"manifest_version":1,"abi_version":1,"name":"jadeer-biglimit","version":"1.0.0","module":"std.biglimit","library":"absent.dll","functions":[' + ($parts -join ',') + ']}'
        Write-Utf8 (Join-Path $ext 'jadeer-extension.json') $manifest
        Write-Utf8 (Join-Path $p 'main.jde') $limitSrc
        return $p
    }

    $lim256 = New-LimitProject -Name 'limit256' -Count 256
    $r = Invoke-Tool $Jadeer @('check', 'main.jde') $lim256
    Assert-True ($r.ExitCode -eq 0) "compiler accepts 256 manifest functions (got $($r.ExitCode)): $($r.Output)"
    $r = Invoke-Tool $Jadeer @('build', 'main.jde', '-o', 'main.jbc') $lim256
    Assert-True ($r.ExitCode -eq 0) "compiler builds against 256 manifest functions (got $($r.ExitCode)): $($r.Output)"
    # library absent -> the loader MUST have accepted the 256-entry manifest
    $r = Invoke-Tool $Vm @('main.jbc') $lim256
    Assert-True ($r.ExitCode -eq 3) "jadeer-vm with a 256-function manifest and no DLL exits 3 (got $($r.ExitCode))"
    Assert-True ($r.Output -match "declared by extension 'jadeer-biglimit'") 'runtime loader accepts the 256-function manifest'
    Assert-True ($r.Output -match 'library not found:') 'runtime loader reports the missing library for the 256-function manifest'

    $lim257 = New-LimitProject -Name 'limit257' -Count 257
    $r = Invoke-Tool $Jadeer @('check', 'main.jde', '--diagnostics-json', 'diag.json') $lim257
    Assert-True ($r.ExitCode -eq 4) "compiler rejects 257 manifest functions exit 4 (got $($r.ExitCode)): $($r.Output)"
    $diag = Get-Content -LiteralPath (Join-Path $lim257 'diag.json') -Raw -Encoding UTF8 | ConvertFrom-Json
    Assert-True ($diag.diagnostics[0].code -eq 'InvalidExtensionManifest') '257 functions -> InvalidExtensionManifest'
    Assert-True ($diag.diagnostics[0].message -match '1\.\.256 entries') '257-function diagnostic states the new 1..256 bound'
    # The same image (built against the accepted 256 list) run in a cwd whose
    # manifest declares 257 functions: the runtime loader must reject it.
    Copy-Item -LiteralPath (Join-Path $lim256 'main.jbc') -Destination (Join-Path $lim257 'main.jbc') -Force
    $r = Invoke-Tool $Vm @('main.jbc') $lim257
    Assert-True ($r.ExitCode -eq 3) "jadeer-vm with a 257-function manifest exits 3 (got $($r.ExitCode))"
    Assert-True ($r.Output -match "no manifest declares 'std\.biglimit\.f255'") 'runtime loader rejects the 257-function manifest'
    Assert-True ($r.Output -match '1\.\.256 entries') 'runtime loader rejection states the new 1..256 bound'

    # ---- 8. --no-builtins style missing extension: image only referencing an
    #         extension name -> JR_ERR_MISSING_EXTENSION (already covered in C test)
    Write-Host "test_extension_e2e: PASS ($($script:Checks) checks)"
    exit 0
} catch {
    Write-Host "test_extension_e2e: FAIL: $($_.Exception.Message)"
    exit 1
} finally {
    if (Test-Path -LiteralPath $base) { Remove-Item -Recurse -Force -LiteralPath $base -ErrorAction SilentlyContinue }
}
