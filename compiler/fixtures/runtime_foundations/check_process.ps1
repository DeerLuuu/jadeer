<#
Runtime Foundations t3 — std.process language-fixture gate (contract
docs/JADEER_RUNTIME_FOUNDATIONS_CONTRACT.md sections 4 / 12.3 P group).

Usage (repository root):
  powershell -NoProfile -ExecutionPolicy Bypass -File `
      compiler\fixtures\runtime_foundations\check_process.ps1 `
      -Stage1 <candidate.jbc> [-Jadeer <jadeer.exe>] [-Helper <rtf_proc_helper.exe>]

Checks:
  * positive fixtures: exact stdout text (after CRLF -> LF normalization)
    produced by the NEW compiler image (JADEER_STAGE1 = -Stage1)
  * runtime-error fixtures: exit 1 and the exact `Uncaught Host*: ...`
    first stderr line (Host errors are uncatchable in native v1)
  * compile-time negative fixtures: `jadeer check --json` exit 4, ok=false,
    exact `line:column code` sequence
  * the helper path and a scratch subdirectory are passed to the fixtures
    through environment variables (never through a shell)
  * all work happens in a $env:TEMP scratch directory that is removed at
    the end; the repository tree is never used as a working directory.
#>
param(
    [string]$Jadeer = '',
    [string]$Stage1 = '',
    [string]$Helper = ''
)
$ErrorActionPreference = 'Stop'
$script:Repo = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $PSScriptRoot))
if (-not $Jadeer) { $Jadeer = Join-Path $script:Repo 'runtime-native\out\build\x64-Release\jadeer.exe' }
if (-not (Test-Path -LiteralPath $Jadeer -PathType Leaf)) { Write-Host "jadeer.exe not found: $Jadeer"; exit 2 }
$script:JadeerPath = (Resolve-Path -LiteralPath $Jadeer).Path
if (-not $Stage1) {
    Write-Host 'process fixtures need the NEW compiler image: pass -Stage1 <candidate.jbc>.'
    exit 2
}
if (-not (Test-Path -LiteralPath $Stage1 -PathType Leaf)) { Write-Host "candidate image not found: $Stage1"; exit 2 }
$script:Stage1Path = (Resolve-Path -LiteralPath $Stage1).Path
if (-not $Helper) {
    $cand1 = Join-Path (Split-Path -Parent $script:JadeerPath) 'rtf_proc_helper.exe'
    $cand2 = Join-Path (Split-Path -Parent $script:JadeerPath) 'rtf_proc_helper'
    if (Test-Path -LiteralPath $cand1 -PathType Leaf) { $Helper = $cand1 }
    elseif (Test-Path -LiteralPath $cand2 -PathType Leaf) { $Helper = $cand2 }
}
if (-not $Helper -or -not (Test-Path -LiteralPath $Helper -PathType Leaf)) {
    Write-Host "rtf_proc_helper not found: $Helper (pass -Helper <path>)"
    exit 2
}
$script:HelperPath = (Resolve-Path -LiteralPath $Helper).Path
$script:Fixtures = Join-Path $PSScriptRoot 'process'
$script:Pass = 0
$script:Fail = 0
function Report([bool]$Ok, [string]$Label) {
    if ($Ok) { $script:Pass++; Write-Host "[PASS] $Label" }
    else { $script:Fail++; Write-Host "[FAIL] $Label" -ForegroundColor Red }
}
function Norm-Text([byte[]]$bytes) {
    $s = [System.Text.Encoding]::UTF8.GetString($bytes)
    $s = $s -replace "`r`n", "`n"
    return $s.TrimEnd("`n")
}
function Invoke-Fixture([string]$Name, [string]$OutFile, [string]$ErrFile) {
    $fx = Join-Path $script:Fixtures $Name
    $line = '"' + $script:JadeerPath + '" run "' + $fx + '" > "' + $OutFile + '" 2> "' + $ErrFile + '"'
    cmd /c $line | Out-Null
    return $LASTEXITCODE
}

$script:Work = Join-Path $env:TEMP ("jadeer_rtf_process_" + [guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory -Force -Path $script:Work | Out-Null
$script:Work = (Resolve-Path -LiteralPath $script:Work).Path
$script:SubDir = Join-Path $script:Work 'rtf_proc_cwd_sub'
New-Item -ItemType Directory -Force -Path $script:SubDir | Out-Null
$env:JADEER_STAGE1 = $script:Stage1Path
$env:JADEER_RTF_PROC_HELPER = $script:HelperPath
$env:JADEER_RTF_PROC_HELPER_DIR = Split-Path -Parent $script:HelperPath
$env:JADEER_RTF_PROC_HELPER_BASE = Split-Path -Leaf $script:HelperPath
$env:JADEER_RTF_PROC_SUBDIR = $script:SubDir
$env:JADEER_RTF_PARENT = 'pv'
try {

# ---------------------------------------------------------------- positives
$expected = [ordered]@{}

$expected['proc_pos_basic.jde'] = @'
0 false 0 0
7 false 0 0
42 false
255 false
0 false 5 xxxxx
0 false 4 yyyy
0 false 16 0
hello 中文 😀
line2
'@

$expected['proc_pos_bytes.jde'] = @'
0 false 5 0
0
1
255
128
65
0 false 0 3
255
0
128
0 false 3
0 false 2 255 254
'@

$expected['proc_pos_env.jde'] = @'
0 false 17
ENV 5 68656c6c6f

0 false 28
count 2
1 41 1 31
1 42 1 32

0 false 8
count 0

0 false 11
ENV 2 7076
'@

$expected['proc_pos_timeout.jde'] = @'
-1 true 0 0 true
-1 true 3 xxx
0 false
9 false
'@

$expected['proc_pos_cwd.jde'] = @'
0 false true
0 false true
0 false true
'@

$expected['proc_pos_path.jde'] = @'
3 false
0 false 2 xx
0 false true true true true
'@

$expected['proc_pos_defaults.jde'] = @'
0 0 0 0 0
0 abc 0 abc
0 0 0 2 65 66 0 2
'@

$expected['proc_pos_alias.jde'] = @'
5 false 0 0
0 false 3 1 2 3 0
'@

foreach ($name in @($expected.Keys)) {
    $outF = Join-Path $script:Work ('out_' + $name + '.bin')
    $errF = Join-Path $script:Work ('err_' + $name + '.bin')
    $code = Invoke-Fixture $name $outF $errF
    $outBytes = [IO.File]::ReadAllBytes($outF)
    $errText = [Text.Encoding]::UTF8.GetString([IO.File]::ReadAllBytes($errF))
    $want = ($expected[$name] -replace "`r`n", "`n").TrimEnd("`n")
    $ok = ($code -eq 0) -and ((Norm-Text $outBytes) -ceq $want) -and ($errText.Length -eq 0)
    Report $ok "positive $name (exit $code)"
    if (-not $ok) {
        Write-Host '--- expected:'
        Write-Host $want
        Write-Host '--- actual stdout:'
        Write-Host (Norm-Text $outBytes)
        Write-Host ('--- stderr: ' + $errText)
    }
}

# ---------------------------------------------------------------- run-time errors
# name -> (first stderr line, expected stdout)
$rte = [ordered]@{}
$rte['proc_rte_notfound.jde'] = @('Uncaught HostNotFound: proc.run: not-found', '')
$rte['proc_rte_badarg.jde'] = @('Uncaught HostBadArg: proc.run: bad-arg', '')
$rte['proc_rte_range.jde'] = @('Uncaught HostRange: proc.run: range', '')
$rte['proc_rte_invalid_utf8.jde'] = @('Uncaught HostInvalidUtf8: proc.run: invalid-utf8', '')
$rte['proc_rte_io.jde'] = @('Uncaught HostIO: proc.run: io', '')
$rte['proc_rte_bytes_range.jde'] = @('Uncaught HostRange: proc.run_bytes: range', '')
$rte['proc_rte_bytes_badarg.jde'] = @('Uncaught HostBadArg: proc.run_bytes: bad-arg', '')
foreach ($name in @($rte.Keys)) {
    $outF = Join-Path $script:Work ('out_' + $name + '.bin')
    $errF = Join-Path $script:Work ('err_' + $name + '.bin')
    $code = Invoke-Fixture $name $outF $errF
    $outText = Norm-Text ([IO.File]::ReadAllBytes($outF))
    $errText = [Text.Encoding]::UTF8.GetString([IO.File]::ReadAllBytes($errF))
    $firstLine = ($errText -split "`r?`n")[0]
    $ok = ($code -eq 1) -and ($firstLine -ceq $rte[$name][0]) -and ($outText -ceq $rte[$name][1])
    Report $ok ("runtime-error $name (exit $code, '" + $rte[$name][0] + "')")
    if (-not $ok) {
        Write-Host ('---- expected first line: ' + $rte[$name][0])
        Write-Host ('---- actual first line  : ' + $firstLine)
        Write-Host ('---- stdout: [' + $outText + ']')
    }
}

# ---------------------------------------------------------------- compile-time negatives
$neg = [ordered]@{}
$neg['proc_neg_import_unknown.jde'] = '2:25 UnresolvedImportName'
$neg['proc_neg_import_wildcard.jde'] = '2:1 UnresolvedImportName'
$neg['proc_neg_import_namespace.jde'] = '2:1 UnsupportedSemanticFeature(StdNamespace)'
$neg['proc_neg_call_shapes.jde'] = '6:17 CallArity | 8:13 CallArity | 10:17 UnknownKeywordArgument | 12:17 CallArgType | 15:38 CallArgType | 17:5 TypeMismatch'
foreach ($name in @($neg.Keys)) {
    $fxPath = Join-Path $script:Fixtures $name
    $jsonLines = @(& $script:JadeerPath check $fxPath --json 2>$null)
    $code = $LASTEXITCODE
    $got = ''
    $okFlag = $false
    try {
        $j = ($jsonLines | Select-Object -First 1) | ConvertFrom-Json
        $okFlag = ($j.ok -eq $false)
        $got = (@($j.diagnostics | ForEach-Object { "$($_.span.startLine):$($_.span.startColumn) $($_.code)" }) -join ' | ')
    } catch { }
    $ok = ($code -eq 4) -and $okFlag -and ($got -ceq $neg[$name])
    Report $ok "negative $name (exit $code)"
    if (-not $ok) { Write-Host "---- expected: $($neg[$name])"; Write-Host "---- actual  : $got (ok=$okFlag)" }
}

Write-Host ''
if ($script:Fail -eq 0) {
    Write-Host ("rtf_process: PASS (" + $script:Pass + " checks)")
    exit 0
}
Write-Host ("rtf_process: FAIL (" + $script:Fail + " failed, " + $script:Pass + " passed)")
exit 1
}
finally {
    Remove-Item -LiteralPath $script:Work -Recurse -Force -ErrorAction SilentlyContinue
}
