<#
.SYNOPSIS
End-to-end verification of the unified native `jadeer` command against the real
toolchain (jadeer.exe + jadeer-vm.exe + self-hosted stage1.jbc).

.DESCRIPTION
Creates the contract fixtures (docs/JADEER_CLI_DIAGNOSTICS_CONTRACT.md, section 7)
in a fresh temporary directory and exercises the A/B/C/D/R acceptance scenarios:
help/version/usage errors, toolchain discovery and overrides, build/check/run,
structured diagnostics (--diagnostics-json / check --json), atomic publishing,
run argument passthrough, runtime exit-code mapping and temporary cleanup.

Runs on Windows PowerShell 5.1+ and PowerShell 7+.  Uses only the PowerShell
standard library and the real toolchain - no Rust, Node or third party
packages.  Independent verification (t4) remains the authoritative run of the
full matrix; this script is a fast, repeatable implementation check.

.PARAMETER Jadeer
Path to jadeer.exe.  Defaults to runtime-native/out/build/x64-Debug/jadeer.exe,
then build/Release/jadeer.exe below the repository root.

.PARAMETER Vm
Path to jadeer-vm.exe (defaults to the one next to jadeer.exe, then the usual
build output locations).  Only used to verify built images directly.

.PARAMETER Stage1
Optional stage1.jbc to use for every default invocation (passed via the
JADEER_STAGE1 override).  Useful for testing a freshly rebuilt stage1 before it
is copied to build/selfhost/stage1.jbc.  The B-09 empty-env sub-check is
skipped in this mode.

.PARAMETER WorkRoot
Use this (existing or new) directory as the scratch area instead of a fresh
directory under $env:TEMP.

.PARAMETER Keep
Do not delete the scratch directory when the run finishes.

.PARAMETER SkipSlow
Skip the step-limit loop fixture (R-07).
#>
param(
    [string]$Jadeer = '',
    [string]$Vm = '',
    [string]$Stage1 = '',
    [string]$WorkRoot = '',
    [switch]$Keep,
    [switch]$SkipSlow
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0
$script:Stage1Override = ''
if ($Stage1) {
    if (-not (Test-Path -LiteralPath $Stage1 -PathType Leaf)) {
        Write-Host "test-jadeer-cli: -Stage1 file not found: $Stage1" -ForegroundColor Red
        exit 2
    }
    $script:Stage1Override = (Resolve-Path -LiteralPath $Stage1).Path
}

$script:Repo = Split-Path -Parent $PSScriptRoot
if (-not $Jadeer) {
    $cands = @(
        (Join-Path $script:Repo 'build\Release\jadeer.exe'),
        (Join-Path $script:Repo 'runtime-native\build\Release\jadeer.exe'),
        (Join-Path $script:Repo 'runtime-native\out\build\x64-Debug\jadeer.exe')
    )
    foreach ($c in $cands) {
        if (Test-Path -LiteralPath $c -PathType Leaf) { $Jadeer = (Resolve-Path -LiteralPath $c).Path; break }
    }
}
if (-not $Jadeer -or -not (Test-Path -LiteralPath $Jadeer -PathType Leaf)) {
    Write-Host "test-jadeer-cli: jadeer.exe not found (build the 'jadeer' target first or pass -Jadeer)" -ForegroundColor Red
    exit 2
}
$script:JadeerPath = (Resolve-Path -LiteralPath $Jadeer).Path
if (-not $Vm) {
    $vmCands = @(
        (Join-Path (Split-Path -Parent $script:JadeerPath) 'jadeer-vm.exe'),
        (Join-Path $script:Repo 'build\Release\jadeer-vm.exe'),
        (Join-Path $script:Repo 'runtime-native\out\build\x64-Debug\jadeer-vm.exe'),
        (Join-Path $script:Repo 'build\jadeer-vm.exe')
    )
    foreach ($c in $vmCands) {
        if (Test-Path -LiteralPath $c -PathType Leaf) { $Vm = (Resolve-Path -LiteralPath $c).Path; break }
    }
}
if (-not $Vm -or -not (Test-Path -LiteralPath $Vm -PathType Leaf)) {
    Write-Host "test-jadeer-cli: jadeer-vm.exe not found (pass -Vm)" -ForegroundColor Red
    exit 2
}
$script:VmPath = (Resolve-Path -LiteralPath $Vm).Path

if ($WorkRoot) {
    $script:Work = $WorkRoot
    New-Item -ItemType Directory -Force -Path $script:Work | Out-Null
    $script:Work = (Resolve-Path -LiteralPath $script:Work).Path
} else {
    $script:Work = Join-Path $env:TEMP ("jadeer cli verify " + [guid]::NewGuid().ToString('N').Substring(0, 8))
    New-Item -ItemType Directory -Force -Path $script:Work | Out-Null
}
$script:Work = $script:Work.TrimEnd('\')
$script:Out = Join-Path $script:Work 'out'
New-Item -ItemType Directory -Force -Path $script:Out | Out-Null

Write-Host "jadeer : $script:JadeerPath"
Write-Host "work   : $script:Work"
Write-Host ""

$script:Pass = 0
$script:Fail = 0
$script:Utf8NoBom = New-Object System.Text.UTF8Encoding($false)

function Assert {
    param([bool]$Condition, [string]$Message)
    if ($Condition) { $script:Pass++ }
    else { $script:Fail++; Write-Host "    FAIL: $Message" -ForegroundColor Red }
}

function Section {
    param([string]$Name, [scriptblock]$Body)
    $before = $script:Fail
    try { & $Body }
    catch {
        $script:Fail++
        Write-Host "    EXCEPTION: $_" -ForegroundColor Red
    }
    $ok = ($script:Fail -eq $before)
    if ($ok) { Write-Host ("[PASS] " + $Name) -ForegroundColor Green }
    else { Write-Host ("[FAIL] " + $Name) -ForegroundColor Red }
}

function Write-Utf8 {
    param([string]$Path, [string]$Text)
    $dir = Split-Path -Parent $Path
    if ($dir -and -not (Test-Path -LiteralPath $dir)) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
    [System.IO.File]::WriteAllText($Path, $Text, $script:Utf8NoBom)
}

function Get-Text {
    param([string]$Path)
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { return $null }
    return [System.IO.File]::ReadAllText($Path, [System.Text.Encoding]::UTF8)
}

function W {
    # W 'relative\path' -> absolute path under the scratch directory
    param([string]$Rel)
    return (Join-Path $script:Work $Rel)
}

function Quote-WinArg {
    # Quote one argument for the Windows CreateProcess/CRT command-line grammar.
    param([string]$Value)
    if ($Value.Length -gt 0 -and $Value -notmatch '[\s"]') { return $Value }
    $sb = New-Object System.Text.StringBuilder
    [void]$sb.Append('"')
    $backslashes = 0
    for ($i = 0; $i -lt $Value.Length; $i++) {
        $ch = $Value[$i]
        if ($ch -eq '\') { $backslashes++; continue }
        if ($ch -eq '"') {
            [void]$sb.Append([char]'\', $backslashes * 2 + 1)
            [void]$sb.Append('"')
            $backslashes = 0
            continue
        }
        if ($backslashes -gt 0) { [void]$sb.Append([char]'\', $backslashes); $backslashes = 0 }
        [void]$sb.Append($ch)
    }
    if ($backslashes -gt 0) { [void]$sb.Append([char]'\', $backslashes * 2) }
    [void]$sb.Append('"')
    return $sb.ToString()
}

function Run-Exe {
    param(
        [string]$Exe = $script:JadeerPath,
        [string[]]$Arguments = @(),
        [string]$Cwd = $script:Work,
        [hashtable]$Env = @{}
    )
    $psi = [System.Diagnostics.ProcessStartInfo]::new()
    $psi.FileName = $Exe
    $quoted = @()
    foreach ($a in $Arguments) { $quoted += (Quote-WinArg ([string]$a)) }
    $psi.Arguments = ($quoted -join ' ')
    $psi.WorkingDirectory = $Cwd
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.RedirectStandardInput = $true
    $psi.UseShellExecute = $false
    $psi.StandardOutputEncoding = [System.Text.Encoding]::UTF8
    $psi.StandardErrorEncoding = [System.Text.Encoding]::UTF8
    # Never inherit stray JADEER_* variables from the calling shell.
    foreach ($k in @('JADEER_STAGE1', 'JADEER_VM', 'JADEER_SOURCE_ROOT')) {
        $v = $psi.EnvironmentVariables[$k]
        if ($null -ne $v) { $psi.EnvironmentVariables.Remove($k) }
    }
    if ($script:Stage1Override) { $psi.EnvironmentVariables['JADEER_STAGE1'] = $script:Stage1Override }
    foreach ($k in $Env.Keys) {
        if ($null -eq $Env[$k]) { $psi.EnvironmentVariables.Remove($k) }
        else { $psi.EnvironmentVariables[$k] = [string]$Env[$k] }
    }
    $p = [System.Diagnostics.Process]::Start($psi)
    $p.StandardInput.Close()
    $outTask = $p.StandardOutput.ReadToEndAsync()
    $errTask = $p.StandardError.ReadToEndAsync()
    $p.WaitForExit()
    return [pscustomobject]@{ ExitCode = $p.ExitCode; Out = $outTask.Result; Err = $errTask.Result }
}

function J {
    param([string[]]$Arguments, [string]$Cwd = $script:Work, [hashtable]$Env = @{})
    return (Run-Exe -Exe $script:JadeerPath -Arguments $Arguments -Cwd $Cwd -Env $Env)
}

function Expect-UsageError {
    param([string[]]$Arguments, [string]$Label, [string]$Cwd = $script:Work)
    $r = J -Arguments $Arguments -Cwd $Cwd
    Assert ($r.ExitCode -eq 2) "$Label : expected exit 2, got $($r.ExitCode) (stderr: $($r.Err.Trim()))"
    Assert ($r.Out -eq '') "$Label : stdout must be empty"
    Assert ($r.Err -match "^jadeer: usage error: .+\nTry 'jadeer --help' for more information\.\n$") "$Label : two-line usage error on stderr, got: $($r.Err)"
    return $r
}

function Test-Doc {
    # Validates a diagnostics document and returns the parsed object.
    param([string]$Text, [string]$Label)
    if ($null -eq $Text) { Assert $false "$Label : document is null"; return $null }
    Assert ($Text.Length -gt 0 -and $Text[0] -eq '{') "$Label : document must start with '{' (no BOM)"
    Assert ($Text.EndsWith("`n") -and -not $Text.EndsWith("`r`n")) "$Label : ends with a single LF"
    $raw = $Text.Substring(0, $Text.Length - 1)
    Assert ($raw -notmatch "[`r`n]") "$Label : compact single-line document"
    $doc = $null
    try { $doc = $raw | ConvertFrom-Json } catch { Assert $false "$Label : not valid JSON: $_"; return $null }
    if ($null -eq $doc) { Assert $false "$Label : JSON parsed to null"; return $null }
    Assert (($doc.PSObject.Properties.Name -join ',') -eq 'schemaVersion,ok,entry,mode,semaRoot,module,summary,diagnostics') "$Label : top-level key order"
    Assert ($doc.schemaVersion -eq 1) "$Label : schemaVersion == 1"
    Assert ($doc.ok -is [bool]) "$Label : ok is boolean"
    Assert ($doc.ok -eq ($doc.summary.errors -eq 0)) "$Label : ok == (summary.errors == 0)"
    Assert (($doc.summary.PSObject.Properties.Name -join ',') -eq 'errors,warnings,notes,total') "$Label : summary key order"
    $n = @($doc.diagnostics).Count
    Assert ($doc.summary.total -eq $n) "$Label : summary.total == diagnostics.length"
    Assert ($doc.summary.total -eq ($doc.summary.errors + $doc.summary.warnings + $doc.summary.notes)) "$Label : summary counts add up"
    Assert ((($doc.mode -eq 'single') -and ($null -eq $doc.semaRoot)) -or (($doc.mode -eq 'project') -and ($doc.semaRoot -is [string]))) "$Label : mode/semaRoot pairing"
    Assert ($doc.entry -is [string] -and $doc.module -is [string]) "$Label : entry/module are strings"
    $phases = @('lex', 'parse', 'sema', 'hir', 'lower', 'link', 'emit')
    foreach ($d in @($doc.diagnostics)) {
        $keys = @($d.PSObject.Properties.Name)
        Assert (($keys[0..4] -join ',') -eq 'severity,phase,code,message,module') "$Label : diagnostic key order"
        Assert ($keys.Count -le 7) "$Label : diagnostic has no unknown keys"
        Assert ($d.severity -in @('error', 'warning', 'note')) "$Label : severity enum"
        Assert ($d.phase -in $phases) "$Label : phase enum ($($d.phase))"
        Assert ($d.code -match '^[A-Za-z][A-Za-z0-9_()]*$') "$Label : code pattern ($($d.code))"
        Assert ($d.message -is [string] -and $d.message.Length -gt 0) "$Label : message non-empty"
        Assert ($d.module -is [string]) "$Label : module string"
        if ($keys -contains 'file') { Assert ($d.file -is [string]) "$Label : file is a string" }
        if ($keys -contains 'span') {
            $s = $d.span
            Assert ($keys -contains 'file') "$Label : span requires file"
            Assert (($s.PSObject.Properties.Name -join ',') -eq 'startLine,startColumn,endLine,endColumn') "$Label : span key order"
            Assert ($s.startLine -ge 1 -and $s.startColumn -ge 1 -and $s.endLine -ge 1 -and $s.endColumn -ge 1) "$Label : span coordinates >= 1"
            Assert (($s.startLine -lt $s.endLine) -or ($s.startLine -eq $s.endLine -and $s.startColumn -le $s.endColumn)) "$Label : span ordered"
        }
    }
    return $doc
}

function Get-FirstDiag {
    param($Doc, [scriptblock]$Predicate)
    foreach ($d in @($Doc.diagnostics)) { if (& $Predicate $d) { return $d } }
    return $null
}

# ===========================================================================
# Fixtures (docs/JADEER_CLI_DIAGNOSTICS_CONTRACT.md section 7.1)
# ===========================================================================

$hello = @'
func main() -> void:
    print("hi")
'@
$lexErr = @'
func main() -> void:
    var s: String = "oops
'@
$parseErr = @'
func main() -> void
    pass
'@
$semaErr = @'
func main() -> void:
    print(undefined_name)
'@
$emitErr = @'
class C:
    var x: int = 1
func main() -> void:
    print(C.new())
'@
$argsJde = @'
from std.env import args
func main() -> void:
    var a: Array[String] = args()
    var i: int = 0
    while i < len(a):
        print("arg:", a[i])
        i = i + 1
'@
$runtimeThrow = @'
from std.fs import read_text
func main() -> void:
    print(read_text("definitely-missing-jadeer-runtime-fixture.txt"))
'@
$uni = @'
func main() -> void:
    var s: String = "hi \u4F60"
    print(s)
'@
$projMain = @'
from lib.util import helper
func main() -> void:
    print(helper())
'@
$projUtilBad = @'
func helper() -> int:
    return missing_var
'@
$projUtilOk = @'
func helper() -> int:
    return 42
'@
$projUtilLex = @'
func helper() -> int:
    return "oops
'@
$projUtilParse = @'
func helper() -> int:
    return (
'@
$projUtilEmit = @'
class C:
    var x: int = 1
func helper() -> int:
    print(C.new())
    return 42
'@
$cycA = @'
from b import bee
func main() -> void:
    print(bee())
'@
$cycB = @'
from a import main
func bee() -> int:
    return 1
'@
$loop = @'
func main() -> void:
    while true:
        pass
'@
# N-01 (0.5.0): bounded loop whose step count exceeds the VM's legacy
# 10,000,000-step default, so only an unlimited `jadeer run` budget completes.
$longLoop = @'
func main() -> void:
    var i: int = 0
    var acc: int = 0
    while i < 3000000:
        acc = acc + 1
        i = i + 1
    print("long " + String(acc))
'@
$readRel = @'
from std.fs import read_text
func main() -> void:
    print(read_text("data.txt"))
'@

Write-Utf8 (W 'hello.jde') $hello
Write-Utf8 (W 'lex_err.jde') $lexErr
Write-Utf8 (W 'parse_err.jde') $parseErr
Write-Utf8 (W 'sema_err.jde') $semaErr
Write-Utf8 (W 'emit_err.jde') $emitErr
Write-Utf8 (W 'args.jde') $argsJde
Write-Utf8 (W 'runtime_throw.jde') $runtimeThrow
Write-Utf8 (W 'uni.jde') $uni
Write-Utf8 (W 'loop.jde') $loop
Write-Utf8 (W 'long_loop.jde') $longLoop
Write-Utf8 (W 'readrel.jde') $readRel
Write-Utf8 (W 'outside.jde') $hello
Write-Utf8 (W 'rundir\data.txt') 'relative-data'
Write-Utf8 (W 'proj_bad\app\main.jde') $projMain
Write-Utf8 (W 'proj_bad\lib\util.jde') $projUtilBad
Write-Utf8 (W 'proj_ok\app\main.jde') $projMain
Write-Utf8 (W 'proj_ok\lib\util.jde') $projUtilOk
Write-Utf8 (W 'proj_lex\app\main.jde') $projMain
Write-Utf8 (W 'proj_lex\lib\util.jde') $projUtilLex
Write-Utf8 (W 'proj_parse\app\main.jde') $projMain
Write-Utf8 (W 'proj_parse\lib\util.jde') $projUtilParse
Write-Utf8 (W 'proj_emit\app\main.jde') $projMain
Write-Utf8 (W 'proj_emit\lib\util.jde') $projUtilEmit
Write-Utf8 (W 'cyc\a.jde') $cycA
Write-Utf8 (W 'cyc\b.jde') $cycB
Write-Utf8 (W '中文 目录\你好.jde') $hello

$script:Hello = W 'hello.jde'
$script:SemaErrPath = W 'sema_err.jde'
$script:EmitErrPath = W 'emit_err.jde'
$script:LexErrPath = W 'lex_err.jde'
$script:ParseErrPath = W 'parse_err.jde'
$script:ProjOk = W 'proj_ok'
$script:ProjBad = W 'proj_bad'
$script:OutDir = $script:Out
$script:TempBefore = @(Get-ChildItem -LiteralPath $env:TEMP -Force -ErrorAction SilentlyContinue | Where-Object { $_.Name -like 'jadeer-*' } | ForEach-Object { $_.Name })
$script:ExpectedSemaHuman = "$($script:SemaErrPath):2:11: error[sema:UndefinedName]: undefined name 'undefined_name'`njadeer: compilation failed: 1 error(s), 0 warning(s)`n"

# ===========================================================================
# A: help, version, usage
# ===========================================================================
Section 'A-01/02 top-level help and version' {
    $r = J -Arguments @('--help')
    Assert ($r.ExitCode -eq 0) '--help exit 0'
    Assert ($r.Out -match 'build' -and $r.Out -match 'run' -and $r.Out -match 'check' -and $r.Out -match '--help' -and $r.Out -match '--version') '--help lists build/run/check/--help/--version'
    Assert ($r.Err -eq '') '--help stderr empty'
    $r = J -Arguments @('-h')
    Assert ($r.ExitCode -eq 0 -and $r.Out.Length -gt 0 -and $r.Err -eq '') '-h works'
    $r = J -Arguments @('--version')
    Assert ($r.ExitCode -eq 0 -and $r.Out -eq "jadeer 1.0.0`nVM 0.3.0`n" -and $r.Err -eq '') '--version exact line'
    $r = J -Arguments @('--version', 'extra')
    Assert ($r.ExitCode -eq 0 -and $r.Out -eq "jadeer 1.0.0`nVM 0.3.0`n") '--version ignores trailing tokens'
}

Section 'A-03 subcommand help' {
    foreach ($sc in @('build', 'check', 'run')) {
        $r = J -Arguments @($sc, '--help')
        Assert ($r.ExitCode -eq 0) "$sc --help exit 0"
        Assert ($r.Out -match [regex]::Escape("jadeer $sc [<entry.jde>]")) "$sc help shows syntax"
        Assert ($r.Out -match '--sema-root' -and $r.Out -match '--diagnostics-json') "$sc help lists --sema-root and --diagnostics-json"
        Assert ($r.Err -eq '') "$sc --help stderr empty"
    }
    $r = J -Arguments @('check', '-h')
    Assert ($r.ExitCode -eq 0 -and $r.Out -match '--json') 'check -h lists --json'
}

Section 'A-04..A-15 usage errors' {
    $cases = @(
        @{ L = 'no args'; A = @() },
        @{ L = 'unknown subcommand'; A = @('frobnicate') },
        @{ L = 'unknown top option'; A = @('--bogus') },
        @{ L = 'unknown subcommand option'; A = @('build', $script:Hello, '--bogus') },
        @{ L = 'missing -o value'; A = @('build', $script:Hello, '-o') },
        @{ L = 'missing --sema-root value'; A = @('check', $script:Hello, '--sema-root') },
        @{ L = 'duplicate --json'; A = @('check', $script:Hello, '--json', '--json') },
        @{ L = 'duplicate -o'; A = @('build', $script:Hello, '-o', 'a.jbc', '-o', 'b.jbc') },
        @{ L = 'two positionals'; A = @('build', $script:Hello, 'extra.jde') },
        @{ L = 'duplicate --sema-root'; A = @('check', $script:Hello, '--sema-root', 'x', '--sema-root', 'y') },
        @{ L = 'build --json'; A = @('build', $script:Hello, '--json') },
        @{ L = 'check -o'; A = @('check', $script:Hello, '-o', 'x.jbc') },
        @{ L = 'run --json'; A = @('run', $script:Hello, '--json') },
        @{ L = 'build without entry'; A = @('build') },
        @{ L = 'run without entry'; A = @('run') },
        @{ L = 'check without entry'; A = @('check') },
        @{ L = 'check --'; A = @('check', $script:Hello, '--') },
        @{ L = 'build --'; A = @('build', $script:Hello, '--') },
        @{ L = 'empty --sema-root'; A = @('build', $script:Hello, '--sema-root', '') },
        @{ L = 'empty --diagnostics-json'; A = @('check', $script:Hello, '--diagnostics-json', '') },
        @{ L = '--opt=value'; A = @('build', $script:Hello, "--sema-root=$($script:Work)") },
        @{ L = '-oVALUE'; A = @('build', $script:Hello, '-oX.jbc') },
        @{ L = '--version in subcommand'; A = @('check', $script:Hello, '--version') }
    )
    foreach ($c in $cases) { [void](Expect-UsageError -Arguments $c.A -Label $c.L) }
    $r = J -Arguments @('check', $script:Hello, '--help', '--bogus')
    Assert ($r.ExitCode -eq 0 -and $r.Out -match 'Usage: jadeer check' -and $r.Err -eq '') 'A-13 help wins over earlier usage error'
    $r = J -Arguments @('build', $script:Hello, '-o', '--help')
    Assert ($r.ExitCode -ne 2) 'A-03 -o consumes --help as its value (not help)'
    Assert ($r.Out -notmatch 'Usage: jadeer') 'A-03 value --help did not print help'
    Remove-Item -LiteralPath (W '--help') -ErrorAction SilentlyContinue
    # No file was created by any usage-error case above.
    Assert (-not (Test-Path -LiteralPath (W 'x.jbc'))) 'usage errors create no output'
    $tmpAfter = @(Get-ChildItem -LiteralPath $env:TEMP -Force -ErrorAction SilentlyContinue | Where-Object { $_.Name -like 'jadeer-*' } | ForEach-Object { $_.Name })
    Assert (@($tmpAfter | Where-Object { $script:TempBefore -notcontains $_ }).Count -eq 0) 'usage errors leave no jadeer-* temp entries'
}

# ===========================================================================
# B: toolchain discovery, cwd, missing toolchain
# ===========================================================================
Section 'B-01/02 build from repo root and from an external cwd' {
    $r = J -Arguments @('build', $script:Hello, '-o', (W 'out\hello.jbc'))
    Assert ($r.ExitCode -eq 0) "B-01 exit 0 (stderr: $($r.Err.Trim()))"
    Assert ($r.Out -eq ("jadeer: built " + (W 'out\hello.jbc') + "`n")) 'B-01 stdout success line'
    Assert ($r.Err -eq '') 'B-01 stderr empty'
    Assert (Test-Path -LiteralPath (W 'out\hello.jbc')) 'B-01 output exists'
    $vmRun = Run-Exe -Exe $script:VmPath -Arguments @((W 'out\hello.jbc'))
    Assert ($vmRun.ExitCode -eq 0 -and $vmRun.Out -eq "hi`n") 'B-01 image runs on jadeer-vm'

    $r = J -Arguments @('build', '.\hello.jde', '-o', '.\out\h.jbc') -Cwd $script:Work
    Assert ($r.ExitCode -eq 0) "B-02 exit 0 (stderr: $($r.Err.Trim()))"
    Assert ($r.Out -eq "jadeer: built .\out\h.jbc`n") 'B-02 stdout echoes relative -o'
    Assert (Test-Path -LiteralPath (W 'out\h.jbc')) 'B-02 output relative to caller cwd'
}

Section 'B-03 unicode table via compiler cwd=source root' {
    $r = J -Arguments @('run', '.\uni.jde') -Cwd $script:Work
    Assert ($r.ExitCode -eq 0) "B-03 exit 0 (stderr: $($r.Err.Trim()))"
    Assert ($r.Out -eq "hi 你`n") "B-03 stdout 'hi 你' (got '$($r.Out)')"
    Assert ($r.Err -eq '') 'B-03 stderr empty'
}

Section 'B-04 env overrides are honoured' {
    $activeStage1 = if ($script:Stage1Override) { $script:Stage1Override } else { Join-Path $script:Repo 'build\selfhost\stage1.jbc' }
    $envAll = @{ JADEER_STAGE1 = $activeStage1; JADEER_VM = $script:VmPath; JADEER_SOURCE_ROOT = $script:Repo }
    $r = J -Arguments @('check', '.\hello.jde') -Cwd $script:Work -Env $envAll
    Assert ($r.ExitCode -eq 0) "B-04 exit 0 (stderr: $($r.Err.Trim()))"
    Assert ($r.Out -eq "jadeer: check ok: .\hello.jde`n") 'B-04 stdout'
}

Section 'B-05 invalid env overrides fail with exit 3 and no fallback' {
    foreach ($pair in @(
        @('JADEER_STAGE1', (W 'missing-stage1.jbc')),
        @('JADEER_VM', (W 'missing-vm.exe')),
        @('JADEER_SOURCE_ROOT', (W 'missing-src'))
    )) {
        $diag = W "b5-$($pair[0]).json"
        Remove-Item -LiteralPath $diag -ErrorAction SilentlyContinue
        $envh = @{}
        $envh[$pair[0]] = $pair[1]
        $r = J -Arguments @('check', $script:Hello, '--diagnostics-json', $diag) -Env $envh
        Assert ($r.ExitCode -eq 3) "B-05 $($pair[0]) exit 3 (got $($r.ExitCode))"
        Assert ($r.Out -eq '') "B-05 $($pair[0]) stdout empty"
        Assert ($r.Err -match 'jadeer: error:' -and $r.Err -match $pair[0]) "B-05 $($pair[0]) stderr names the variable: $($r.Err.Trim())"
        Assert (-not (Test-Path -LiteralPath $diag)) "B-05 $($pair[0]) does not create diagnostics-json"
    }
}

Section 'B-06/B-08 isolated exe and corrupt VM' {
    $iso = W 'iso'
    New-Item -ItemType Directory -Force -Path $iso | Out-Null
    Copy-Item -LiteralPath $script:JadeerPath -Destination (Join-Path $iso 'jadeer.exe') -Force
    $r = Run-Exe -Exe (Join-Path $iso 'jadeer.exe') -Arguments @('check', $script:Hello) -Cwd $script:Work -Env @{ JADEER_STAGE1 = $null }
    Assert ($r.ExitCode -eq 3) "B-06 isolated exe exit 3 (got $($r.ExitCode))"
    Assert ($r.Out -eq '') 'B-06 stdout empty'
    Assert ($r.Err -match 'jadeer: error:' -and ($r.Err -match 'stage1\.jbc' -or $r.Err -match 'JADEER_STAGE1')) "B-06 mentions missing stage1: $($r.Err.Trim())"

    $badVm = W 'notavm.exe'
    Write-Utf8 $badVm 'this is not an executable'
    $r = J -Arguments @('build', $script:Hello, '-o', (W 'out\b8.jbc')) -Env @{ JADEER_VM = $badVm }
    Assert ($r.ExitCode -eq 3) "B-08 corrupt VM exit 3 (got $($r.ExitCode))"
    Assert ($r.Err -match 'jadeer: error:') "B-08 stderr error: $($r.Err.Trim())"
    Assert (-not (Test-Path -LiteralPath (W 'out\b8.jbc'))) 'B-08 no output produced'
}

Section 'B-07 non-compiler stage1 is rejected via the diagnostics document' {
    $jbc = W 'out\hello.jbc'
    Assert (Test-Path -LiteralPath $jbc) 'need a real compiled image for this probe'
    $diag = W 'out\b7.json'
    $target = W 'out\b7.jbc'
    Remove-Item -LiteralPath $diag, $target -ErrorAction SilentlyContinue
    $r = J -Arguments @('build', $script:Hello, '-o', $target, '--diagnostics-json', $diag) -Env @{ JADEER_STAGE1 = $jbc }
    Assert ($r.ExitCode -eq 3) "B-07 exit 3 (got $($r.ExitCode))"
    Assert ($r.Out -eq '') 'B-07 stdout empty'
    Assert ($r.Err -match 'jadeer: error:') "B-07 stderr error: $($r.Err.Trim())"
    Assert (-not (Test-Path -LiteralPath $target)) 'B-07 no .jbc published'
    Assert (-not (Test-Path -LiteralPath $diag)) 'B-07 no diagnostics file published'
}

if (-not $script:Stage1Override) {
    Section 'B-09 empty env value falls back to default search' {
        $r = J -Arguments @('check', '.\hello.jde') -Cwd $script:Work -Env @{ JADEER_STAGE1 = '' }
        Assert ($r.ExitCode -eq 0) "B-09 exit 0 (stderr: $($r.Err.Trim()))"
    }
} else {
    Write-Host '[SKIP] B-09 (using -Stage1 override; default stage1 may still be the previous build)'
}

Section 'B-10 --sema-root before the entry' {
    $r = J -Arguments @('build', '--sema-root', $script:ProjOk, (Join-Path $script:ProjOk 'app\main.jde'))
    Assert ($r.ExitCode -eq 0) "B-10 exit 0 (stderr: $($r.Err.Trim()))"
    Assert (Test-Path -LiteralPath (Join-Path $script:ProjOk 'app\main.jbc')) 'B-10 default output next to entry'
    Assert ($r.Out -eq ("jadeer: built " + (Join-Path $script:ProjOk 'app\main.jbc') + "`n")) 'B-10 stdout'
    $projRun = Run-Exe -Exe $script:VmPath -Arguments @((Join-Path $script:ProjOk 'app\main.jbc'))
    Assert ($projRun.ExitCode -eq 0 -and $projRun.Out -eq "42`n") 'B-10 project image runs and prints 42'
    Remove-Item -LiteralPath (Join-Path $script:ProjOk 'app\main.jbc') -ErrorAction SilentlyContinue
}

# ===========================================================================
# C: build
# ===========================================================================
Section 'C-01/C-02/C-04..C-06 build defaults, -o, failure atomicity' {
    Remove-Item -LiteralPath (W 'hello.jbc') -ErrorAction SilentlyContinue
    $r = J -Arguments @('build', $script:Hello) -Cwd $script:Work
    Assert ($r.ExitCode -eq 0) "C-01 exit 0 (stderr: $($r.Err.Trim()))"
    Assert ($r.Out -eq ("jadeer: built " + (W 'hello.jbc') + "`n")) "C-01 stdout: $($r.Out)"
    Assert ($r.Err -eq '') 'C-01 stderr empty'
    Assert (Test-Path -LiteralPath (W 'hello.jbc')) 'C-01 default output created'
    Remove-Item -LiteralPath (W 'hello.jbc') -ErrorAction SilentlyContinue

    $r = J -Arguments @('build', '.\hello.jde') -Cwd $script:Work
    Assert ($r.ExitCode -eq 0) 'C-02 exit 0'
    Assert ($r.Out -eq "jadeer: built .\hello.jbc`n") "C-02 stdout echoes derived default: $($r.Out)"
    Assert (Test-Path -LiteralPath (W 'hello.jbc')) 'C-02 default output in entry dir'
    Remove-Item -LiteralPath (W 'hello.jbc') -ErrorAction SilentlyContinue

    $c4 = W 'out\c4.json'
    $never = W 'out\never.jbc'
    Remove-Item -LiteralPath $c4, $never -ErrorAction SilentlyContinue
    $r = J -Arguments @('build', $script:SemaErrPath, '-o', $never, '--diagnostics-json', $c4)
    Assert ($r.ExitCode -eq 4) "C-04 exit 4 (got $($r.ExitCode))"
    Assert ($r.Out -eq '') 'C-04 stdout empty'
    Assert ($r.Err -match "jadeer: compilation failed: 1 error\(s\), 0 warning\(s\)") 'C-04 human summary line'
    Assert (-not (Test-Path -LiteralPath $never)) 'C-04 no output on failure'
    $c4text = Get-Text $c4
    $doc = Test-Doc $c4text 'C-04'
    if ($doc) {
        Assert ($doc.ok -eq $false -and $doc.summary.errors -eq 1) 'C-04 ok=false, 1 error'
        Assert ($doc.mode -eq 'single' -and $null -eq $doc.semaRoot -and $doc.module -eq 'sema_err') 'C-04 single/sema_err'
        Assert ($doc.entry -eq $script:SemaErrPath) 'C-04 entry is the absolute entry path'
        $d = @($doc.diagnostics)[0]
        Assert ($d.phase -eq 'sema' -and $d.code -eq 'UndefinedName' -and $d.message -eq "undefined name 'undefined_name'") 'C-04 diagnostic fields'
        Assert ($d.file -eq $script:SemaErrPath) 'C-04 diagnostic file'
        Assert ($d.span.startLine -eq 2 -and $d.span.startColumn -eq 11 -and $d.span.endLine -eq 2 -and $d.span.endColumn -eq 25) 'C-04 span 2:11-2:25'
    }
    $expectedHuman = $script:ExpectedSemaHuman
    Assert ($r.Err -eq $expectedHuman) "C-04 human stderr exact: [$($r.Err)]"

    $keep = W 'out\keep.jbc'
    [System.IO.File]::WriteAllBytes($keep, [System.Text.Encoding]::ASCII.GetBytes('SENTINEL'))
    $c5 = W 'out\c5.json'
    $r = J -Arguments @('build', $script:SemaErrPath, '-o', $keep, '--diagnostics-json', $c5)
    Assert ($r.ExitCode -eq 4) 'C-05 exit 4'
    Assert ([System.IO.File]::ReadAllText($keep) -eq 'SENTINEL') 'C-05 existing .jbc unchanged'
    Assert ($null -ne (Test-Doc (Get-Text $c5) 'C-05')) 'C-05 c5.json is a valid document'
    Assert (@(Get-ChildItem -LiteralPath $script:Out -Filter '*.jadeer-tmp-*' -ErrorAction SilentlyContinue).Count -eq 0) 'C-05 no temp leftovers in out dir'

    $r = J -Arguments @('build', $script:Hello, '-o', $keep)
    Assert ($r.ExitCode -eq 0) 'C-06 rebuild over existing output exit 0'
    Assert ((Get-Item -LiteralPath $keep).Length -gt 8) 'C-06 output replaced with a real image'
    $vmRun = Run-Exe -Exe $script:VmPath -Arguments @($keep)
    Assert ($vmRun.ExitCode -eq 0 -and $vmRun.Out -eq "hi`n") 'C-06 replaced image runs'
    Assert (@(Get-ChildItem -LiteralPath $script:Out -Filter '*.jadeer-tmp-*' -ErrorAction SilentlyContinue).Count -eq 0) 'C-06 no temp leftovers'
}

Section 'C-07..C-09 path collisions and missing output directory' {
    $before = Get-Text $script:Hello
    [void](Expect-UsageError -Arguments @('build', $script:Hello, '-o', $script:Hello) -Label 'C-07 -o entry (absolute)')
    [void](Expect-UsageError -Arguments @('build', '.\hello.jde', '-o', '.\hello.jde') -Label 'C-07 -o entry (relative)' -Cwd $script:Work)
    Assert ((Get-Text $script:Hello) -eq $before) 'C-07 entry unchanged'
    [void](Expect-UsageError -Arguments @('build', $script:Hello, '-o', (W 'out\same'), '--diagnostics-json', (W 'out\same')) -Label 'C-08 -o == diagnostics-json')
    Assert (-not (Test-Path -LiteralPath (W 'out\same'))) 'C-08 same not created'
    $r = J -Arguments @('build', $script:Hello, '-o', (W 'no-such-dir\x.jbc'))
    Assert ($r.ExitCode -eq 3) "C-09 exit 3 (got $($r.ExitCode))"
    Assert ($r.Out -eq '' -and $r.Err -match 'jadeer: error:') "C-09 stderr error: $($r.Err.Trim())"
    Assert (-not (Test-Path -LiteralPath (W 'no-such-dir'))) 'C-09 parent dir not created'
}

Section 'C-10..C-12 emit/lex/parse failures' {
    $e = W 'out\e.jbc'
    Remove-Item -LiteralPath $e -ErrorAction SilentlyContinue
    $r = J -Arguments @('build', $script:EmitErrPath, '-o', $e)
    Assert ($r.ExitCode -eq 4) "C-10 exit 4 (got $($r.ExitCode))"
    Assert (-not (Test-Path -LiteralPath $e)) 'C-10 no output'
    Assert ($r.Err -match 'error\[emit:EmitError\]' -and $r.Err -match 'jadeer: compilation failed: 1 error\(s\), 0 warning\(s\)') "C-10 human stderr: $($r.Err.Trim())"
    Assert ($r.Err -match "print argument type 'C' is not supported") 'C-10 emitter message is verbatim'
    Assert ($r.Err -notmatch '\.jde:\d+:\d+: error\[emit') 'C-10 emit error has no fabricated location'

    $l = W 'out\l.jbc'
    $c11 = W 'out\c11.json'
    Remove-Item -LiteralPath $l, $c11 -ErrorAction SilentlyContinue
    $r = J -Arguments @('build', $script:LexErrPath, '-o', $l, '--diagnostics-json', $c11)
    Assert ($r.ExitCode -eq 4) "C-11 exit 4 (got $($r.ExitCode))"
    Assert (-not (Test-Path -LiteralPath $l)) 'C-11 no output'
    $doc = Test-Doc (Get-Text $c11) 'C-11'
    if ($doc) {
        Assert ($doc.ok -eq $false -and $doc.summary.total -eq @($doc.diagnostics).Count -and $doc.summary.errors -ge 1) 'C-11 counts'
        $lexd = Get-FirstDiag $doc { param($d) $d.phase -eq 'lex' -and $d.code -eq 'UnterminatedString' }
        Assert ($null -ne $lexd) 'C-11 has the lex diagnostic'
        if ($lexd) {
            Assert ($lexd.message -eq 'unterminated string literal' -and $lexd.module -eq 'lex_err') 'C-11 lex diagnostic fields'
            Assert ($lexd.span.startLine -eq 2 -and $lexd.span.startColumn -eq 21) 'C-11 lex span 2:21'
            Assert (@($lexd.PSObject.Properties.Name) -contains 'file') 'C-11 lex diagnostic has file'
        }
    }

    $p = W 'out\p.jbc'
    $c12 = W 'out\c12.json'
    Remove-Item -LiteralPath $p, $c12 -ErrorAction SilentlyContinue
    $r = J -Arguments @('build', $script:ParseErrPath, '-o', $p, '--diagnostics-json', $c12)
    Assert ($r.ExitCode -eq 4) "C-12 exit 4 (got $($r.ExitCode))"
    Assert (-not (Test-Path -LiteralPath $p)) 'C-12 no output'
    $doc = Test-Doc (Get-Text $c12) 'C-12'
    if ($doc) {
        Assert (@($doc.diagnostics).Count -eq 1 -and $doc.summary.errors -eq 1) 'C-12 exactly one diagnostic'
        $d = @($doc.diagnostics)[0]
        Assert ($d.phase -eq 'parse' -and $d.code -eq 'ExpectedToken' -and $d.message -eq 'expected token' -and $d.module -eq 'parse_err') 'C-12 diagnostic fields'
        Assert ($d.span.startLine -eq 1 -and $d.span.startColumn -eq 20 -and $d.span.endLine -eq 2 -and $d.span.endColumn -eq 1) 'C-12 span 1:20-2:1'
    }
}

Section 'C-13..C-18/C-21 project mode' {
    $p13 = W 'out\proj.jbc'
    $c13 = W 'out\c13.json'
    Remove-Item -LiteralPath $p13, $c13 -ErrorAction SilentlyContinue
    $r = J -Arguments @('build', (Join-Path $script:ProjOk 'app\main.jde'), '--sema-root', $script:ProjOk, '-o', $p13, '--diagnostics-json', $c13)
    Assert ($r.ExitCode -eq 0) "C-13 exit 0 (stderr: $($r.Err.Trim()))"
    Assert ($r.Out -eq "jadeer: built $p13`n") 'C-13 stdout'
    $vmRun = Run-Exe -Exe $script:VmPath -Arguments @($p13)
    Assert ($vmRun.ExitCode -eq 0 -and $vmRun.Out -eq "42`n") 'C-13 project image prints 42'
    $doc = Test-Doc (Get-Text $c13) 'C-13'
    if ($doc) {
        Assert ($doc.ok -eq $true -and $doc.mode -eq 'project' -and $doc.semaRoot -eq $script:ProjOk -and $doc.module -eq 'app.main' -and @($doc.diagnostics).Count -eq 0) 'C-13 document fields'
    }

    $p14 = W 'out\proj_bad.jbc'
    $c14 = W 'out\c14.json'
    Remove-Item -LiteralPath $p14, $c14 -ErrorAction SilentlyContinue
    $r = J -Arguments @('build', (Join-Path $script:ProjBad 'app\main.jde'), '--sema-root', $script:ProjBad, '-o', $p14, '--diagnostics-json', $c14)
    Assert ($r.ExitCode -eq 4) "C-14 exit 4 (got $($r.ExitCode))"
    Assert (-not (Test-Path -LiteralPath $p14)) 'C-14 no output'
    $doc = Test-Doc (Get-Text $c14) 'C-14'
    if ($doc) {
        Assert ($doc.ok -eq $false -and $doc.mode -eq 'project' -and $doc.semaRoot -eq $script:ProjBad -and $doc.module -eq 'app.main' -and $doc.summary.errors -eq 1) 'C-14 document summary'
        $d = @($doc.diagnostics)[0]
        Assert ($d.phase -eq 'sema' -and $d.code -eq 'UndefinedName' -and $d.message -eq "undefined name 'missing_var'" -and $d.module -eq 'lib.util') 'C-14 diagnostic fields'
        Assert ($d.file -match 'lib[\\/]util\.jde$') "C-14 diagnostic file (got $($d.file))"
        Assert ($d.span.startLine -eq 2 -and $d.span.startColumn -eq 12 -and $d.span.endLine -eq 2 -and $d.span.endColumn -eq 23) 'C-14 span 2:12-2:23'
    }

    $c15 = W 'out\c15.json'
    $o15 = W 'out\o.jbc'
    Remove-Item -LiteralPath $c15, $o15 -ErrorAction SilentlyContinue
    $r = J -Arguments @('build', (W 'outside.jde'), '--sema-root', $script:ProjOk, '-o', $o15, '--diagnostics-json', $c15)
    Assert ($r.ExitCode -eq 4) "C-15 exit 4 (got $($r.ExitCode))"
    Assert (-not (Test-Path -LiteralPath $o15)) 'C-15 no output'
    $doc = Test-Doc (Get-Text $c15) 'C-15'
    if ($doc) {
        Assert ($doc.ok -eq $false -and $doc.mode -eq 'project' -and $doc.module -eq '' -and $doc.summary.errors -eq 1) 'C-15 document fields'
        Assert (@($doc.diagnostics).Count -eq 1) 'C-15 exactly one diagnostic'
        $d = @($doc.diagnostics)[0]
        Assert ($d.phase -eq 'hir' -and $d.code -eq 'EntryOutsideSemaRoot' -and $d.module -eq '') 'C-15 diagnostic fields'
        Assert ($d.message -eq ("entry file is not under --sema-root: " + (W 'outside.jde'))) 'C-15 message'
        Assert (-not (@($d.PSObject.Properties.Name) -contains 'file') -and -not (@($d.PSObject.Properties.Name) -contains 'span')) 'C-15 no file/span'
    }

    $r = J -Arguments @('check', (W 'cyc\a.jde'), '--sema-root', (W 'cyc'), '--json')
    Assert ($r.ExitCode -eq 4) "C-16 exit 4 (got $($r.ExitCode))"
    $doc = Test-Doc $r.Out 'C-16'
    if ($doc) {
        $d = Get-FirstDiag $doc { param($x) $x.code -eq 'ImportCycle' }
        Assert ($null -ne $d) 'C-16 ImportCycle diagnostic present'
        if ($d) {
            Assert ($d.phase -eq 'sema' -and $d.module -eq 'a') 'C-16 phase/module'
            Assert ($d.message -eq "circular import involving 'a'") "C-16 message (got $($d.message))"
            Assert ($d.PSObject.Properties.Name -contains 'file' -and -not ($d.PSObject.Properties.Name -contains 'span')) 'C-16 file but no span (no fake 1,1,1,1)'
            Assert ($d.file -match 'cyc[\\/]a\.jde$') 'C-16 file path'
        }
        Assert ($doc.summary.errors -eq 1) 'C-16 one error'
    }

    $r = J -Arguments @('check', (Join-Path (W 'proj_lex') 'app\main.jde'), '--sema-root', (W 'proj_lex'), '--json')
    Assert ($r.ExitCode -eq 4) "C-17 exit 4 (got $($r.ExitCode))"
    $doc = Test-Doc $r.Out 'C-17'
    if ($doc) {
        $d = Get-FirstDiag $doc { param($x) $x.phase -eq 'lex' -and $x.code -eq 'UnterminatedString' -and $x.module -eq 'lib.util' }
        Assert ($null -ne $d) 'C-17 dependency lex diagnostic keeps original phase/code'
        if ($d) {
            Assert ($d.file -match 'lib[\\/]util\.jde$') 'C-17 file'
            Assert ($d.span.startLine -eq 2 -and $d.span.startColumn -eq 12) 'C-17 span 2:12'
        }
        Assert ($null -eq (Get-FirstDiag $doc { param($x) $x.code -eq 'Lexical' })) 'C-17 never degrades code to Lexical'
    }

    $r = J -Arguments @('check', (Join-Path (W 'proj_parse') 'app\main.jde'), '--sema-root', (W 'proj_parse'), '--json')
    Assert ($r.ExitCode -eq 4) "C-18 exit 4 (got $($r.ExitCode))"
    $doc = Test-Doc $r.Out 'C-18'
    if ($doc) {
        $d = Get-FirstDiag $doc { param($x) $x.phase -eq 'parse' -and $x.module -eq 'lib.util' }
        Assert ($null -ne $d) 'C-18 dependency parse diagnostic keeps original phase/module'
        if ($d) { Assert ($d.code -ne '' -and $d.code -ne 'Lexical') 'C-18 original parse code' }
    }

    $r = J -Arguments @('check', (Join-Path (W 'proj_emit') 'app\main.jde'), '--sema-root', (W 'proj_emit'), '--json')
    Assert ($r.ExitCode -eq 4) "C-21 exit 4 (got $($r.ExitCode))"
    $doc = Test-Doc $r.Out 'C-21'
    if ($doc) {
        Assert (@($doc.diagnostics).Count -eq 1) 'C-21 single diagnostic'
        $d = @($doc.diagnostics)[0]
        Assert ($d.phase -eq 'emit' -and $d.code -eq 'EmitError' -and $d.module -eq '') 'C-21 emit diagnostic fields'
        Assert ($d.message -match "print argument type 'lib\.util::C' is not supported") 'C-21 message verbatim'
        Assert (-not ($d.PSObject.Properties.Name -contains 'file') -and -not ($d.PSObject.Properties.Name -contains 'span')) 'C-21 no file/span'
    }
}

Section 'C-19/C-20 preflight failures' {
    $r = J -Arguments @('build', (W 'missing.jde'))
    Assert ($r.ExitCode -eq 3 -and $r.Out -eq '' -and $r.Err -match 'jadeer: error: entry file not found: ') "C-19 missing entry exit 3: $($r.Err.Trim())"
    $r = J -Arguments @('build', $script:Hello, '--sema-root', (W 'not-a-dir'))
    Assert ($r.ExitCode -eq 3 -and $r.Out -eq '' -and $r.Err -match 'jadeer: error: sema root is not a readable directory') "C-19 bad sema-root exit 3: $($r.Err.Trim())"
    $r = J -Arguments @('check', $script:Work)
    Assert ($r.ExitCode -eq 3 -and $r.Out -eq '' -and $r.Err -match 'jadeer: error: entry is not a readable file') "C-19 entry is a directory exit 3: $($r.Err.Trim())"
    $r = J -Arguments @('check', $script:Hello, '--diagnostics-json', (W 'no-dir\d.json'))
    Assert ($r.ExitCode -eq 3 -and $r.Out -eq '' -and $r.Err -match 'jadeer: error:') "C-20 diagnostics dir missing exit 3: $($r.Err.Trim())"
    Assert (-not (Test-Path -LiteralPath (W 'no-dir'))) 'C-20 no directory created'
}

# ===========================================================================
# D: check
# ===========================================================================
Section 'D-01..D-10 check modes' {
    Remove-Item -LiteralPath (W 'hello.jbc') -ErrorAction SilentlyContinue
    $r = J -Arguments @('check', '.\hello.jde') -Cwd $script:Work
    Assert ($r.ExitCode -eq 0) "D-01 exit 0 (stderr: $($r.Err.Trim()))"
    Assert ($r.Out -eq "jadeer: check ok: .\hello.jde`n") 'D-01 stdout'
    Assert ($r.Err -eq '') 'D-01 stderr empty'
    Assert (-not (Test-Path -LiteralPath (W 'hello.jbc'))) 'D-01 no .jbc published'

    $r = J -Arguments @('check', '.\hello.jde', '--json') -Cwd $script:Work
    Assert ($r.ExitCode -eq 0 -and $r.Err -eq '') 'D-02 exit 0, stderr empty'
    $doc = Test-Doc $r.Out 'D-02'
    if ($doc) {
        Assert ($doc.ok -eq $true -and $doc.entry -eq $script:Hello -and $doc.module -eq 'hello' -and $doc.mode -eq 'single' -and $null -eq $doc.semaRoot) 'D-02 document fields'
        Assert ($doc.summary.errors -eq 0 -and $doc.summary.warnings -eq 0 -and $doc.summary.notes -eq 0 -and $doc.summary.total -eq 0 -and @($doc.diagnostics).Count -eq 0) 'D-02 empty diagnostics'
    }
    Assert (-not (Test-Path -LiteralPath (W 'hello.jbc'))) 'D-02 no .jbc published'

    $r = J -Arguments @('check', $script:SemaErrPath, '--json')
    Assert ($r.ExitCode -eq 4 -and $r.Err -eq '') 'D-03 exit 4, stderr empty'
    [void](Test-Doc $r.Out 'D-03')

    $r = J -Arguments @('check', $script:SemaErrPath)
    Assert ($r.ExitCode -eq 4 -and $r.Out -eq '') 'D-04 exit 4, stdout empty'
    Assert ($r.Err -eq $script:ExpectedSemaHuman) 'D-04 stderr is the two-line human diagnostic'
    Assert (-not (Test-Path -LiteralPath (W 'sema_err.jbc'))) 'D-04 no .jbc'

    $d5 = W 'out\d5.json'
    $r = J -Arguments @('check', $script:Hello, '--json', '--diagnostics-json', $d5)
    Assert ($r.ExitCode -eq 0 -and $r.Err -eq '') 'D-05 exit 0'
    Assert ($r.Out -ceq (Get-Text $d5)) 'D-05 stdout bytes == file bytes'
    [void](Test-Doc $r.Out 'D-05')

    $d6 = W 'out\d6.json'
    $r = J -Arguments @('check', $script:SemaErrPath, '--diagnostics-json', $d6)
    Assert ($r.ExitCode -eq 4 -and $r.Out -eq '' -and $r.Err -eq $script:ExpectedSemaHuman) 'D-06 human mode + diagnostics file'
    $doc6 = Test-Doc (Get-Text $d6) 'D-06'
    $rJson = J -Arguments @('check', $script:SemaErrPath, '--json')
    Assert ((Get-Text $d6) -ceq $rJson.Out) 'D-06 --json and --diagnostics-json documents are identical'

    $r = J -Arguments @('check', $script:EmitErrPath, '--json')
    Assert ($r.ExitCode -eq 4 -and $r.Err -eq '') 'D-07 exit 4'
    $doc = Test-Doc $r.Out 'D-07'
    if ($doc) {
        Assert (@($doc.diagnostics).Count -eq 1) 'D-07 single diagnostic'
        $d = @($doc.diagnostics)[0]
        Assert ($d.phase -eq 'emit' -and $d.code -eq 'EmitError' -and $d.module -eq '') 'D-07 emit diagnostic fields'
        Assert (-not ($d.PSObject.Properties.Name -contains 'file') -and -not ($d.PSObject.Properties.Name -contains 'span')) 'D-07 no file/span'
    }

    $r = J -Arguments @('check', (Join-Path $script:ProjOk 'app\main.jde'), '--sema-root', $script:ProjOk, '--json')
    Assert ($r.ExitCode -eq 0 -and $r.Err -eq '') 'D-08 exit 0'
    $doc = Test-Doc $r.Out 'D-08'
    if ($doc) { Assert ($doc.mode -eq 'project' -and $doc.module -eq 'app.main' -and $doc.ok -eq $true -and @($doc.diagnostics).Count -eq 0) 'D-08 document fields' }

    $r = J -Arguments @('check', $script:LexErrPath, '--json')
    Assert ($r.ExitCode -eq 4) 'D-09 exit 4'
    [void](Test-Doc $r.Out 'D-09')

    $r = J -Arguments @('check', $script:ParseErrPath)
    Assert ($r.ExitCode -eq 4 -and $r.Out -eq '') 'D-10 exit 4, stdout empty'
    Assert ($r.Err -match [regex]::Escape("$($script:ParseErrPath):1:20: error[parse:ExpectedToken]: expected token")) "D-10 stderr line: $($r.Err.Trim())"
}

# ===========================================================================
# E: determinism, encoding, Unicode paths
# ===========================================================================
Section 'E-05..E-07 determinism, escaping and Unicode paths' {
    $e1 = W 'out\e1.json'
    $e2 = W 'out\e2.json'
    $r1 = J -Arguments @('check', $script:SemaErrPath, '--json', '--diagnostics-json', $e1)
    $r2 = J -Arguments @('check', $script:SemaErrPath, '--json', '--diagnostics-json', $e2)
    Assert ($r1.ExitCode -eq 4 -and $r2.ExitCode -eq 4 -and $r1.Out -ceq $r2.Out) 'E-05 identical raw bytes on repeat failure'
    $s1 = W 'out\e1s.json'
    $s2 = W 'out\e2s.json'
    $q1 = J -Arguments @('check', $script:Hello, '--json', '--diagnostics-json', $s1)
    $q2 = J -Arguments @('check', $script:Hello, '--json', '--diagnostics-json', $s2)
    Assert ($q1.Out -ceq $q2.Out) 'E-05 identical raw bytes on repeat success'

    $raw = $r1.Out
    Assert ($raw -match [regex]::Escape('"entry":"' + $script:SemaErrPath.Replace('\', '\\') + '"')) 'E-06 entry backslashes are JSON-escaped'
    Assert (-not $raw.Contains('"entry":"' + $script:SemaErrPath + '"')) 'E-06 no raw single backslash path in JSON'
    $doc = Test-Doc $raw 'E-06'
    if ($doc) { Assert ($doc.entry -eq $script:SemaErrPath) 'E-06 parsed entry equals the absolute path' }

    $uniFile = W '中文 目录\你好.jde'
    $r = J -Arguments @('check', $uniFile, '--json')
    Assert ($r.ExitCode -eq 0) "E-07 unicode path exit 0 (stderr: $($r.Err.Trim()))"
    $doc = Test-Doc $r.Out 'E-07'
    if ($doc) {
        Assert ($doc.entry.EndsWith('你好.jde')) "E-07 entry ends with 你好.jde (got $($doc.entry))"
        Assert ($r.Out.Contains('中文 目录\\你好.jde')) 'E-07 raw UTF-8 path bytes present (not \uXXXX)'
        Assert ($r.Out.Contains('你好.jde')) 'E-07 raw UTF-8 filename bytes present'
        Assert ($r.Out -notmatch '\\u4f60') 'E-07 path not unicode-escaped'
    }
}

# ===========================================================================
# R: run
# ===========================================================================
Section 'R-01/02/03/14 run stdout purity and argument passthrough' {
    $r = J -Arguments @('run', $script:Hello)
    Assert ($r.ExitCode -eq 0) "R-01 exit 0 (stderr: $($r.Err.Trim()))"
    Assert ($r.Out -eq "hi`n") "R-01 stdout exactly hi (got '$($r.Out)')"
    Assert ($r.Err -eq '') 'R-01 stderr empty (no jadeer wrapper text)'

    $r = J -Arguments @('run', (W 'args.jde'), '--', 'alpha', 'b c', '--sema-root', 'x', '--help')
    Assert ($r.ExitCode -eq 0) "R-02 exit 0 (stderr: $($r.Err.Trim()))"
    $want = "arg: alpha`narg: b c`narg: --sema-root`narg: x`narg: --help`n"
    Assert ($r.Out -eq $want) "R-02 five program output lines: [$($r.Out)]"
    Assert ($r.Err -eq '') 'R-02 stderr empty'

    $r = J -Arguments @('run', (W 'args.jde'))
    Assert ($r.ExitCode -eq 0 -and $r.Out -eq '' -and $r.Err -eq '') 'R-03 no program args -> no output'

    $r = J -Arguments @('run', (W 'args.jde'), '--', '--entry', 'x', '--max-steps', '1', '--version')
    Assert ($r.ExitCode -eq 0) 'R-14 exit 0'
    $want = "arg: --entry`narg: x`narg: --max-steps`narg: 1`narg: --version`n"
    Assert ($r.Out -eq $want) "R-14 five lines: [$($r.Out)]"
}

Section 'R-04/05/06/07/08/09 failure classes and diagnostics' {
    $r4 = W 'out\r4.json'
    Remove-Item -LiteralPath $r4 -ErrorAction SilentlyContinue
    $r = J -Arguments @('run', $script:SemaErrPath, '--diagnostics-json', $r4)
    Assert ($r.ExitCode -eq 4) "R-04 exit 4 (got $($r.ExitCode))"
    Assert ($r.Out -eq '' -and $r.Err -eq $script:ExpectedSemaHuman) 'R-04 human diagnostics, program not started'
    $doc = Test-Doc (Get-Text $r4) 'R-04'
    if ($doc) { Assert ($doc.ok -eq $false) 'R-04 ok=false document' }
    Assert (-not (Test-Path -LiteralPath (W 'sema_err.jbc'))) 'R-04 no .jbc in source dir'

    $r = J -Arguments @('run', $script:LexErrPath)
    Assert ($r.ExitCode -eq 4 -and $r.Out -eq '' -and $r.Err -match 'error\[lex:UnterminatedString\]') 'R-05 lex failure exit 4'
    $r = J -Arguments @('run', $script:EmitErrPath)
    Assert ($r.ExitCode -eq 4 -and $r.Out -eq '' -and $r.Err -match 'error\[emit:EmitError\]') 'R-05 emit failure exit 4'

    $r = J -Arguments @('run', (W 'runtime_throw.jde'))
    Assert ($r.ExitCode -eq 1) "R-06 uncaught throwable exit 1 (got $($r.ExitCode))"
    Assert ($r.Out -eq '') 'R-06 stdout empty'
    Assert ($r.Err -match 'Uncaught' -and ($r.Err -match 'HostNotFound' -or $r.Err -match 'not-found')) "R-06 VM uncaught text: $($r.Err.Trim())"

    if (-not $SkipSlow) {
        # 0.5.0 (B1-13): `jadeer run` defaults to an unlimited step budget, so
        # the infinite loop fixture needs an explicit --max-steps override to
        # reproduce the step-limit runtime failure.
        $r = J -Arguments @('run', (W 'loop.jde'), '--max-steps', '100000')
        Assert ($r.ExitCode -eq 5) "R-07 VM runtime error exit 5 (got $($r.ExitCode))"
        Assert ($r.Err -match 'runtime error' -and $r.Err -match 'step-limit') "R-07 VM runtime error text: $($r.Err.Trim())"
    }

    $r8 = W 'out\r8.json'
    Remove-Item -LiteralPath $r8 -ErrorAction SilentlyContinue
    $r = J -Arguments @('run', $script:Hello, '--diagnostics-json', $r8)
    Assert ($r.ExitCode -eq 0 -and $r.Out -eq "hi`n") 'R-08 run with diagnostics exit 0'
    $doc = Test-Doc (Get-Text $r8) 'R-08'
    if ($doc) { Assert ($doc.ok -eq $true -and @($doc.diagnostics).Count -eq 0) 'R-08 ok=true document' }

    $r9 = W 'out\r9.json'
    Remove-Item -LiteralPath $r9 -ErrorAction SilentlyContinue
    $r = J -Arguments @('run', (W 'runtime_throw.jde'), '--diagnostics-json', $r9)
    Assert ($r.ExitCode -eq 1) 'R-09 runtime failure exit 1'
    $doc = Test-Doc (Get-Text $r9) 'R-09'
    if ($doc) { Assert ($doc.ok -eq $true) 'R-09 diagnostics stay ok=true after runtime failure' }
}

Section 'R-10..R-12 program cwd and project run' {
    $r = J -Arguments @('run', '..\readrel.jde') -Cwd (W 'rundir')
    Assert ($r.ExitCode -eq 0) "R-10 exit 0 (stderr: $($r.Err.Trim()))"
    Assert ($r.Out -eq "relative-data`n") "R-10 relative I/O from caller cwd (got '$($r.Out)')"

    $r = J -Arguments @('run', (Join-Path $script:ProjOk 'app\main.jde'), '--sema-root', $script:ProjOk)
    Assert ($r.ExitCode -eq 0 -and $r.Out -eq "42`n" -and $r.Err -eq '') "R-11 project run prints 42 (got '$($r.Out)')"

    $r = J -Arguments @('run', (Join-Path $script:ProjBad 'app\main.jde'), '--sema-root', $script:ProjBad)
    Assert ($r.ExitCode -eq 4 -and $r.Out -eq '') "R-12 project compile failure exit 4 (got $($r.ExitCode))"
    Assert ($r.Err -match "lib[\\/]util\.jde:2:12: error\[sema:UndefinedName\]: undefined name 'missing_var'" -and $r.Err -match 'jadeer: compilation failed: 1 error\(s\)') "R-12 human stderr shows the lib/util.jde diagnostic: $($r.Err.Trim())"
}

Section 'N-01 jadeer run default unlimited step budget (0.5.0)' {
    # Default budget is unlimited: a program above 10,000,000 VM steps completes.
    $r = J -Arguments @('run', (W 'long_loop.jde'))
    Assert ($r.ExitCode -eq 0) "N-01 default unlimited long loop exit 0 (got $($r.ExitCode); stderr: $($r.Err.Trim()))"
    Assert ($r.Out -eq "long 3000000`n" -and $r.Err -eq '') "N-01 long loop stdout/stderr (got '$($r.Out)')"

    # Explicit --max-steps reproduces the legacy 10,000,000-budget failure class.
    $r = J -Arguments @('run', (W 'long_loop.jde'), '--max-steps', '100000')
    Assert ($r.ExitCode -eq 5) "N-01 --max-steps 100000 exit 5 (got $($r.ExitCode))"
    Assert ($r.Out -eq '' -and $r.Err -match 'step-limit') "N-01 --max-steps 100000 step-limit stderr: $($r.Err.Trim())"

    # Explicit unlimited works and may precede the entry file.
    $r = J -Arguments @('run', '--max-steps', 'unlimited', (W 'long_loop.jde'))
    Assert ($r.ExitCode -eq 0 -and $r.Out -eq "long 3000000`n") 'N-01 explicit unlimited before entry exits 0'

    # Direct jadeer-vm invocations keep their own 10,000,000-step default:
    # the same long_loop image must hit step-limit without VM options.
    $r = J -Arguments @('build', (W 'long_loop.jde'), '-o', (W 'out\long_loop.jbc'))
    Assert ($r.ExitCode -eq 0 -and (Test-Path -LiteralPath (W 'out\long_loop.jbc'))) "N-01 build long loop image (got $($r.ExitCode); stderr: $($r.Err.Trim()))"
    $vmr = Run-Exe -Exe $script:VmPath -Arguments @((W 'out\long_loop.jbc'))
    Assert ($vmr.ExitCode -eq 5) "N-01 direct jadeer-vm default 10,000,000 budget exits 5 (got $($vmr.ExitCode))"
    Assert ($vmr.Out -eq '' -and $vmr.Err -match 'step-limit') "N-01 direct jadeer-vm default step-limit stderr: $($vmr.Err.Trim())"
    $vmr = Run-Exe -Exe $script:VmPath -Arguments @((W 'out\long_loop.jbc'), '--max-steps', 'unlimited')
    Assert ($vmr.ExitCode -eq 0 -and $vmr.Out -eq "long 3000000`n") 'N-01 direct jadeer-vm explicit unlimited exits 0'

    # Program args after '--' are still forwarded verbatim with the option present.
    $r = J -Arguments @('run', '--max-steps', 'unlimited', (W 'args.jde'), '--', '--max-steps', '5')
    Assert ($r.ExitCode -eq 0 -and $r.Out -eq "arg: --max-steps`narg: 5`n") "N-01 args after -- are program args: [$($r.Out)]"

    # Value/shape validation and command scoping.
    $null = Expect-UsageError @('run', (W 'hello.jde'), '--max-steps', 'abc') 'N-01 non-numeric --max-steps'
    $null = Expect-UsageError @('run', (W 'hello.jde'), '--max-steps') 'N-01 missing --max-steps value'
    $null = Expect-UsageError @('run', (W 'hello.jde'), '--max-steps', '1', '--max-steps', '2') 'N-01 duplicate --max-steps'
    $null = Expect-UsageError @('build', (W 'hello.jde'), '--max-steps', '1') 'N-01 --max-steps on build'
}

Section 'R-13/J: workspace cleanup and no stray .jbc' {
    $tmpAfter = @(Get-ChildItem -LiteralPath $env:TEMP -Force -ErrorAction SilentlyContinue | Where-Object { $_.Name -like 'jadeer-*' } | ForEach-Object { $_.Name })
    $new = @($tmpAfter | Where-Object { $script:TempBefore -notcontains $_ } | Where-Object { $_ -match '^jadeer-\d+-\d+$' })
    Assert ($new.Count -eq 0) "no jadeer-<pid>-<counter> workspace directories left behind: $($new -join ', ')"
    Assert (-not (Test-Path -LiteralPath (W 'args.jbc'))) 'run never publishes args.jbc next to the source'
    Assert (-not (Test-Path -LiteralPath (W 'runtime_throw.jbc'))) 'run never publishes runtime_throw.jbc next to the source'
    Assert (@(Get-ChildItem -LiteralPath $script:Work -Filter '*.jadeer-tmp-*' -Recurse -ErrorAction SilentlyContinue).Count -eq 0) 'no .jadeer-tmp-* files left in the scratch tree'
}

# ===========================================================================
# Summary
# ===========================================================================
Write-Host ""
if ($script:Fail -eq 0) {
    Write-Host ("test-jadeer-cli: ALL {0} assertions passed" -f $script:Pass) -ForegroundColor Green
} else {
    Write-Host ("test-jadeer-cli: {0} assertion(s) FAILED, {1} passed" -f $script:Fail, $script:Pass) -ForegroundColor Red
}
if (-not $Keep) {
    Remove-Item -LiteralPath $script:Work -Recurse -Force -ErrorAction SilentlyContinue
} else {
    Write-Host "scratch kept at: $script:Work"
}
if ($script:Fail -eq 0) { exit 0 } else { exit 1 }
