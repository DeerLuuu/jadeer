<#
Runtime Foundations t5 — std.log language-fixture gate (contract
docs/JADEER_RUNTIME_FOUNDATIONS_CONTRACT.md sections 6 / 12.6 L).

Usage (repository root):
  powershell -NoProfile -ExecutionPolicy Bypass -File `
      compiler\fixtures\runtime_foundations\check_log.ps1 `
      -Stage1 <candidate.jbc> [-Jadeer <jadeer.exe>]

Checks:
  * positive fixtures: the record timestamp (24-char UTC
    YYYY-MM-DDTHH:MM:SS.mmmZ) is normalized to <TS> in stdout/stderr and
    every other byte is compared exactly (CRLF from the Windows CRT console
    text mode is normalized to LF; file-sink bytes are asserted inside the
    fixtures themselves)
  * runtime-error fixtures: exit 1 and the exact `Uncaught Host*: ...`
    first stderr line (Host errors are uncatchable in native v1)
  * compile-time negative fixtures: `jadeer check --json` exit 4, ok=false,
    exact `line:column code` sequence
  * all work happens in a $env:TEMP scratch directory that is removed at
    the end; the repository tree is never used as a working directory
#>
param(
    [string]$Jadeer = '',
    [string]$Stage1 = ''
)
$ErrorActionPreference = 'Stop'
$script:Repo = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $PSScriptRoot))
if (-not $Jadeer) { $Jadeer = Join-Path $script:Repo 'runtime-native\out\build\x64-Release\jadeer.exe' }
if (-not (Test-Path -LiteralPath $Jadeer -PathType Leaf)) { Write-Host "jadeer.exe not found: $Jadeer"; exit 2 }
$script:JadeerPath = (Resolve-Path -LiteralPath $Jadeer).Path
if (-not $Stage1) {
    Write-Host 'log fixtures need the NEW compiler image: pass -Stage1 <candidate.jbc>.'
    exit 2
}
if (-not (Test-Path -LiteralPath $Stage1 -PathType Leaf)) { Write-Host "candidate image not found: $Stage1"; exit 2 }
$script:Stage1Path = (Resolve-Path -LiteralPath $Stage1).Path
$script:Fixtures = Join-Path $PSScriptRoot 'log'
$script:Pass = 0
$script:Fail = 0
function Report([bool]$Ok, [string]$Label) {
    if ($Ok) { $script:Pass++; Write-Host "[PASS] $Label" }
    else { $script:Fail++; Write-Host "[FAIL] $Label" -ForegroundColor Red }
}
function Norm-Text([byte[]]$bytes) {
    $s = [System.Text.Encoding]::UTF8.GetString($bytes)
    $s = $s -replace "`r`n", "`n"
    $s = [regex]::Replace($s, '[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}\.[0-9]{3}Z', '<TS>')
    return $s.TrimEnd("`n")
}
function Invoke-Fixture([string]$Name, [string]$OutFile, [string]$ErrFile) {
    $fx = Join-Path $script:Fixtures $Name
    $line = '"' + $script:JadeerPath + '" run "' + $fx + '" > "' + $OutFile + '" 2> "' + $ErrFile + '"'
    cmd /c $line | Out-Null
    return $LASTEXITCODE
}

$script:Work = Join-Path $env:TEMP ("jadeer_rtf_log_" + [guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory -Force -Path $script:Work | Out-Null
$script:Work = (Resolve-Path -LiteralPath $script:Work).Path
$env:JADEER_STAGE1 = $script:Stage1Path
try {

# ---------------------------------------------------------------- positives
$levelsErr = @'
<TS> TRACE mod: t
<TS> DEBUG mod: d
<TS> INFO mod: i
<TS> WARN mod: w
<TS> ERROR mod: e
<TS> INFO explicit: x
<TS> ERROR explicit: y
'@
$defaultsErr = @'
<TS> INFO m: a
<TS> WARN m: b
<TS> ERROR m: c
'@
$aliasOut = @'
<TS> INFO alias: x
log_pos_alias: ok
'@
$aliasErr = @'
<TS> TRACE alias: t
<TS> DEBUG alias: d
<TS> INFO alias: i
<TS> WARN alias: w
<TS> ERROR alias: e
'@
$sinksOut = @'
<TS> INFO so: one
log_pos_sinks: ok
'@
$expected = [ordered]@{}
$expected['log_pos_levels.jde'] = @{ out = 'log_pos_levels: ok'; err = $levelsErr.TrimEnd("`n") }
$expected['log_pos_defaults.jde'] = @{ out = 'log_pos_defaults: ok'; err = $defaultsErr.TrimEnd("`n") }
$expected['log_pos_file.jde'] = @{ out = 'log_pos_file: ok'; err = '' }
$expected['log_pos_fields.jde'] = @{ out = 'log_pos_fields: ok'; err = '' }
$expected['log_pos_lifecycle.jde'] = @{ out = 'log_pos_lifecycle: ok'; err = '' }
$expected['log_pos_alias.jde'] = @{ out = $aliasOut.TrimEnd("`n"); err = $aliasErr.TrimEnd("`n") }
$expected['log_pos_sinks.jde'] = @{ out = $sinksOut.TrimEnd("`n"); err = '<TS> WARN se: two' }
foreach ($name in @($expected.Keys)) {
    $outF = Join-Path $script:Work ('out_' + $name + '.bin')
    $errF = Join-Path $script:Work ('err_' + $name + '.bin')
    $code = Invoke-Fixture $name $outF $errF
    $outText = Norm-Text ([IO.File]::ReadAllBytes($outF))
    $errText = Norm-Text ([IO.File]::ReadAllBytes($errF))
    $ok = ($code -eq 0) -and ($outText -ceq $expected[$name].out) -and ($errText -ceq $expected[$name].err)
    Report $ok "positive $name (exit $code)"
    if (-not $ok) {
        Write-Host '--- expected stdout:'
        Write-Host $expected[$name].out
        Write-Host '--- actual stdout:'
        Write-Host $outText
        Write-Host '--- expected stderr:'
        Write-Host $expected[$name].err
        Write-Host '--- actual stderr:'
        Write-Host $errText
    }
}

# ---------------------------------------------------------------- run-time errors
# name -> first stderr line (Host errors are uncatchable; stdout must be empty)
$rte = [ordered]@{}
$rte['log_rte_badarg_handle.jde'] = 'Uncaught HostBadArg: log.log: bad-arg'
$rte['log_rte_badlevel.jde'] = 'Uncaught HostBadArg: log.set_level: bad-arg'
$rte['log_rte_badsink.jde'] = 'Uncaught HostBadArg: log.create: bad-arg'
$rte['log_rte_create_level.jde'] = 'Uncaught HostBadArg: log.create: bad-arg'
$rte['log_rte_close_unknown.jde'] = 'Uncaught HostBadArg: log.close: bad-arg'
$rte['log_rte_unserializable.jde'] = 'Uncaught HostUnserializable: log.info: unserializable'
$rte['log_rte_cycle.jde'] = 'Uncaught HostUnserializable: log.info: unserializable'
$rte['log_rte_fields_depth.jde'] = 'Uncaught HostRange: log.info: range'
$rte['log_rte_logger_limit.jde'] = 'Uncaught HostRange: log.create: range'
$rte['log_rte_notfound.jde'] = 'Uncaught HostNotFound: log.create: not-found'
$rte['log_rte_io.jde'] = 'Uncaught HostIO: log.create: io'
foreach ($name in @($rte.Keys)) {
    $outF = Join-Path $script:Work ('out_' + $name + '.bin')
    $errF = Join-Path $script:Work ('err_' + $name + '.bin')
    $code = Invoke-Fixture $name $outF $errF
    $outText = Norm-Text ([IO.File]::ReadAllBytes($outF))
    $errText = [Text.Encoding]::UTF8.GetString([IO.File]::ReadAllBytes($errF))
    $firstLine = ($errText -split "`r?`n")[0]
    $ok = ($code -eq 1) -and ($firstLine -ceq $rte[$name]) -and ($outText -ceq '')
    Report $ok ("runtime-error $name (exit $code, '" + $rte[$name] + "')")
    if (-not $ok) {
        Write-Host ('---- expected first line: ' + $rte[$name])
        Write-Host ('---- actual first line  : ' + $firstLine)
        Write-Host ('---- stdout: [' + $outText + ']')
    }
}

# ---------------------------------------------------------------- compile-time negatives
$neg = [ordered]@{}
$neg['log_neg_import_unknown.jde'] = '2:27 UnresolvedImportName'
$neg['log_neg_import_wildcard.jde'] = '2:1 UnresolvedImportName'
$neg['log_neg_import_namespace.jde'] = '3:1 UnsupportedSemanticFeature(StdNamespace)'
$neg['log_neg_call_shapes.jde'] = '7:34 CallArity | 8:25 CallArity | 9:15 CallArgType | 10:32 CallArgType | 11:10 CallArgType | 12:10 UnknownKeywordArgument | 12:22 UnknownKeywordArgument | 14:20 CallArgType | 15:11 CallArgType'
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
    Write-Host ("rtf_log: PASS (" + $script:Pass + " checks)")
    exit 0
}
Write-Host ("rtf_log: FAIL (" + $script:Fail + " failed, " + $script:Pass + " passed)")
exit 1
}
finally {
    Remove-Item -LiteralPath $script:Work -Recurse -Force -ErrorAction SilentlyContinue
}
