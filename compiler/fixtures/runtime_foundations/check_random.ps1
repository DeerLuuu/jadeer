<#
Runtime Foundations t5 — std.random language-fixture gate (contract
docs/JADEER_RUNTIME_FOUNDATIONS_CONTRACT.md sections 7 / 12.7 RAND).

Usage (repository root):
  powershell -NoProfile -ExecutionPolicy Bypass -File `
      compiler\fixtures\runtime_foundations\check_random.ps1 `
      -Stage1 <candidate.jbc> [-Jadeer <jadeer.exe>]

Checks:
  * positive fixtures: exit 0, exact stdout `random_pos_*: ok`, empty stderr.
    The deterministic vectors (seed 0/1/42) are asserted inside the
    fixtures; randomize() is only checked for replay-equivalence, never for
    a specific value.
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
    Write-Host 'random fixtures need the NEW compiler image: pass -Stage1 <candidate.jbc>.'
    exit 2
}
if (-not (Test-Path -LiteralPath $Stage1 -PathType Leaf)) { Write-Host "candidate image not found: $Stage1"; exit 2 }
$script:Stage1Path = (Resolve-Path -LiteralPath $Stage1).Path
$script:Fixtures = Join-Path $PSScriptRoot 'random'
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

$script:Work = Join-Path $env:TEMP ("jadeer_rtf_random_" + [guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory -Force -Path $script:Work | Out-Null
$script:Work = (Resolve-Path -LiteralPath $script:Work).Path
$env:JADEER_STAGE1 = $script:Stage1Path
try {

# ---------------------------------------------------------------- positives
$expected = [ordered]@{}
$expected['random_pos_vectors.jde'] = 'random_pos_vectors: ok'
$expected['random_pos_bounds.jde'] = 'random_pos_bounds: ok'
$expected['random_pos_choice_shuffle.jde'] = 'random_pos_choice_shuffle: ok'
$expected['random_pos_randomize.jde'] = 'random_pos_randomize: ok'
foreach ($name in @($expected.Keys)) {
    $outF = Join-Path $script:Work ('out_' + $name + '.bin')
    $errF = Join-Path $script:Work ('err_' + $name + '.bin')
    $code = Invoke-Fixture $name $outF $errF
    $outText = Norm-Text ([IO.File]::ReadAllBytes($outF))
    $errText = Norm-Text ([IO.File]::ReadAllBytes($errF))
    $ok = ($code -eq 0) -and ($outText -ceq $expected[$name]) -and ($errText -ceq '')
    Report $ok "positive $name (exit $code)"
    if (-not $ok) {
        Write-Host '--- expected stdout:'
        Write-Host $expected[$name]
        Write-Host '--- actual stdout:'
        Write-Host $outText
        Write-Host ('--- stderr: ' + $errText)
    }
}

# ---------------------------------------------------------------- run-time errors
# name -> first stderr line (Host errors are uncatchable; stdout must be empty)
$rte = [ordered]@{}
$rte['random_rte_int_zero.jde'] = 'Uncaught HostRange: random.next_int: range'
$rte['random_rte_int_negative.jde'] = 'Uncaught HostRange: random.next_int: range'
$rte['random_rte_int_too_big.jde'] = 'Uncaught HostRange: random.next_int: range'
$rte['random_rte_range_equal.jde'] = 'Uncaught HostRange: random.next_range: range'
$rte['random_rte_range_reversed.jde'] = 'Uncaught HostRange: random.next_range: range'
$rte['random_rte_range_span.jde'] = 'Uncaught HostRange: random.next_range: range'
$rte['random_rte_choice_empty.jde'] = 'Uncaught HostRange: random.choice: range'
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
$neg['random_neg_import_unknown.jde'] = '2:34 UnresolvedImportName'
$neg['random_neg_import_wildcard.jde'] = '2:1 UnresolvedImportName'
$neg['random_neg_import_namespace.jde'] = '3:1 UnsupportedSemanticFeature(StdNamespace)'
$neg['random_neg_call_shapes.jde'] = '7:10 CallArgType | 8:5 CallArity | 9:16 CallArity | 10:14 CallArity | 11:5 TypeMismatch | 14:12 CallArgType | 15:13 CallArgType | 16:14 UnknownKeywordArgument'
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
    Write-Host ("rtf_random: PASS (" + $script:Pass + " checks)")
    exit 0
}
Write-Host ("rtf_random: FAIL (" + $script:Fail + " failed, " + $script:Pass + " passed)")
exit 1
}
finally {
    Remove-Item -LiteralPath $script:Work -Recurse -Force -ErrorAction SilentlyContinue
}
