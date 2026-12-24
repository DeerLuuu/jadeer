<#
t4 Range / for String / for Range fixture verification (native extension;
there is no Rust-oracle parity for Range(...), Range ==/!= or Range indices).

Usage (from the repository root):
  # 1. build a candidate compiler image from the old seed (see the t4 report)
  #    jadeer-vm build\selfhost\stage1.jbc --entry main --max-steps unlimited ^
  #        --max-depth unlimited --max-stack-slots unlimited -- compiler/src/main.jde ^
  #        --emit-jbc build\t4\candidate.jbc --sema-root compiler/src
  # 2. run this script (the candidate image is the compiler used for fixtures):
  powershell -NoProfile -ExecutionPolicy Bypass -File compiler\fixtures\range_for_t4_check.ps1 `
      -Stage1 build\t4\candidate.jbc

Checks:
  * positive single-file fixtures: `jadeer run` exit 0 + exact stdout
  * positive project fixture: `jadeer run main.jde --sema-root <dir>` + exact stdout
  * compile-time negative fixtures: `jadeer check --json` ok=false + exact
    (line:column code) sequence
  * runtime-error fixtures: exact process exit code + stderr substring
Exit code 0 on success, 1 on any mismatch, 2 on missing tool/argument.
#>
param(
    [string]$Jadeer = '',
    [string]$Stage1 = ''
)

$ErrorActionPreference = 'Stop'
# The fixtures print UTF-8 (CJK / emoji); decode native stdout as UTF-8 so the
# captured text compares equal to this script's (UTF-8) expected here-strings.
try { [Console]::OutputEncoding = New-Object System.Text.UTF8Encoding($false) } catch { }
$OutputEncoding = New-Object System.Text.UTF8Encoding($false)
$script:Repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (-not $Jadeer) {
    $Jadeer = Join-Path $script:Repo 'runtime-native\out\build\x64-Release\jadeer.exe'
}
if (-not (Test-Path -LiteralPath $Jadeer -PathType Leaf)) {
    Write-Host "jadeer.exe not found: $Jadeer (pass -Jadeer <path>)"
    exit 2
}
$script:JadeerPath = (Resolve-Path -LiteralPath $Jadeer).Path
if ($Stage1) {
    if (-not (Test-Path -LiteralPath $Stage1 -PathType Leaf)) {
        Write-Host "candidate compiler image not found: $Stage1"
        exit 2
    }
    $env:JADEER_STAGE1 = (Resolve-Path -LiteralPath $Stage1).Path
}
if (-not $env:JADEER_STAGE1 -and -not $Stage1) {
    Write-Host 'the t4 fixtures need the NEW compiler image: pass -Stage1 <candidate.jbc> (or set JADEER_STAGE1).'
    Write-Host 'the default build/selfhost/stage1.jbc is the old seed and does not know Range(...).'
    exit 2
}
Set-Location -LiteralPath $script:Repo

$script:Pass = 0
$script:Fail = 0
function Report([bool]$Ok, [string]$Label) {
    if ($Ok) { $script:Pass++; Write-Host "[PASS] $Label" }
    else { $script:Fail++; Write-Host "[FAIL] $Label" -ForegroundColor Red }
}
function Norm([string]$s) { return ($s -replace "`r`n", "`n") }

# ---------------------------------------------------------------- positives
$script:Pos = [ordered]@{}
$script:Pos['range_t4_pos_construct'] = @'
0,1,2,3,4
5 5 false
0 5 1
2,3,4
3 3 false
2 5 1
0,2,4,6,8
5 5 false
0 10 2
10,8,6,4,2
5 5 false
10 0 -2
-5,-2,1,4
4 4 false
-5 5 3

0 0 true
5 5 1

0 0 true
5 0 1

0 0 true
0 5 -1
true
true
false
false
true
true
false
false
false
true
false
false
false
false
0
3
1
1
2
-1
false
false
'@
$script:Pos['range_t4_pos_bounds'] = @'
1000000000000000000000000000000
1000000000000000000000000000000
false
28571428571428571429
0
true
true
false
false
100000000000000000000
999999999999999999999999999999
1000000000000000000000000000000
1
-1000000000000000000000000000000
false
range(9223372036854775806, 9223372036854775809)
3
9223372036854775806
9223372036854775807
9223372036854775808
27670116110564327421
true
false
range(-9223372036854775807, -9223372036854775810, -1)
3
-9223372036854775807
-9223372036854775808
-9223372036854775809
true
false
2
0
range(-9223372036854775808, 9223372036854775808, 9223372036854775808)
4
999999999999999999999999999999
'@
$script:Pos['range_t4_pos_eq_print'] = @'
true
true
false
true
true
false
true
false
false
true
false
true
true
true
false
range(0, 4)
range(10, 0, -2)
range(0, 3, 2)
[range(0, 3), range(0, 3, 2)]
(range(-1, 1),)
{'a': range(0, 2), 'b': range(5, 5, 2)}
range(0, 1000000000000000000000000000000)
range(-100000000000000000000, 0, -7)
range(9223372036854775806, 9223372036854775809)
range(5, 5)
true
false
false
true
true
false
true
'@
$script:Pos['range_t4_pos_lazy'] = @'
0,1,2
10,9,8
999999999999999999999999999998,999999999999999999999999999999
6
25
25
40
40
caught stop
finally
77
0
124
6
done
'@
$script:Pos['range_t4_pos_valueerror'] = @'
caught ValueError
1
caught Exception
2
caught BaseException
3
eval a
eval b
eval c
caught after effects
range(0, 3)
range(1, 4)
0
1
2
3
done
'@
$script:Pos['range_for_t4_pos_string'] = @'
ascii:[a][b][c]
3 3 true true
cjk:[你][好]
2 2 true true
emoji:[a][😀][b]
3 3 true true
combining:[e][́]
2 2 true true
empty:
0 0 true true
lf:[a][<LF>][b]
3 3 true true
crlf:[<CR>][<LF>]
2 2 true true
nul:[<NUL>][a][b]
3 3 true true
space:[a][<SP>][b]
3 3 true true
mixed:[x][<TAB>][é][中][😀][<NUL>][z]
7 7 true true
x!y!z!
true
7
done
'@
$script:Pos['range_for_t4_pos_string_control'] = @'
acd
none
found d
caught hit cjk
finally string
5
a2b2!
xyz
pq
iterable evaluated ab
a
b
0
22
done
'@
$script:Pos['range_for_t4_pos_range_control'] = @'
0,1,2
0
0
caught at four
finally range
9
18
9223372036854775806;9223372036854775807;9223372036854775808;
-9223372036854775807;-9223372036854775808;-9223372036854775809;
0
6
6
50,51,52,
iterable evaluated k
1
2
22
30
done
'@
$script:Pos['range_for_t4_pos_interactions'] = @'
10
30
3
true
false
true
0
3
3
true
0
1
2
true
a
b
[range(0, 1), range(2, 4, 2)]
1
1
range(0, 2)
ok
range(0, 5)
5
range(0, 9)
range(0, 2)
range(5, 7)
true
range(1, 5, 2)
true
range(0, 7, 2)
12
2
2
null
range(1, 3)
done
'@
$script:Pos['range_t4_project'] = @'
range(1, 7)
1
7
1
6
true
0,2,4,6,8
[a][😀][b]
100
true
你
range(0, 8, 2)
4
12
10
3
true
false
a-b-
done
'@

$script:Neg = [ordered]@{}
$script:Neg['range_t4_neg_args'] = '4:21 CallArgumentCount | 5:21 CallArgumentCount | 6:27 CallArgumentType | 7:27 CallArgumentType | 8:27 CallArgumentType | 9:33 CallArgumentType | 10:33 CallArgumentType | 11:28 CallArgumentType'
$script:Neg['range_t4_neg_forms'] = '5:26 UnknownKeywordArgument | 6:32 UnknownKeywordArgument | 7:26 InvalidSpreadArgument | 8:32 InvalidOutArgument'
$script:Neg['range_t4_neg_immutable'] = '4:7 InvalidAssignmentTarget | 5:7 InvalidAssignmentTarget | 6:7 InvalidAssignmentTarget | 7:5 InvalidAssignmentTarget | 8:5 InvalidAssignmentTarget'
$script:Neg['range_t4_neg_ops'] = '4:11 InvalidOperator | 5:11 InvalidOperator | 6:23 InvalidTypeTest | 7:16 InvalidTypeTest | 8:11 InvalidOperator'
$script:Neg['range_t4_neg_hash'] = '3:23 UnhashableDictionaryKey | 4:16 UnhashableSetElement | 5:24 UnhashableDictionaryKey | 5:39 UnhashableDictionaryKey | 6:17 UnhashableSetElement | 6:27 UnhashableSetElement'
$script:Neg['range_t4_neg_nullable'] = '3:5 TypeMismatch | 5:11 NullableAccess | 6:15 CallArgumentType | 7:5 InvalidForIterable'
$script:Neg['range_t4_neg_value_ref'] = '3:18 InvalidCallableTarget'
$script:Neg['range_t4_neg_reserved'] = '2:7 ReservedName'
$script:Neg['range_t4_neg_reserved_interface'] = '2:11 ReservedName'
$script:Neg['range_t4_neg_reserved_enum'] = '2:6 ReservedName'
$script:Neg['range_for_t4_neg_target'] = '3:12 ForTargetTypeMismatch | 5:12 ForTargetTypeMismatch'
$script:Neg['range_for_t4_neg_nullable'] = '5:5 InvalidForIterable | 7:5 InvalidForIterable'
$script:Neg['range_t4_neg_index_type'] = '3:20 IndexTypeMismatch | 4:20 IndexTypeMismatch | 5:20 IndexTypeMismatch'
$script:Neg['range_t4_neg_methods'] = '4:17 CallArgumentType | 5:17 CallArgumentType | 6:11 CallArgumentCount | 7:11 CallArgumentCount | 8:17 UnknownKeywordArgument | 9:13 UnknownMember'

$script:Rte = @(
    @{ Name = 'range_t4_rte_step_zero'; Code = 1; Pattern = 'Uncaught ValueError' },
    @{ Name = 'range_t4_rte_index_neg'; Code = 5; Pattern = 'runtime error bad-value' },
    @{ Name = 'range_t4_rte_index_out'; Code = 5; Pattern = 'runtime error range' },
    @{ Name = 'range_t4_rte_index_big'; Code = 5; Pattern = 'runtime error range' }
)

function Run-Fixture([string]$Name) {
    if ($Name -eq 'range_t4_project') {
        $rel = 'compiler\fixtures\range_t4_project\main.jde'
        $out = & $script:JadeerPath run $rel --sema-root 'compiler\fixtures\range_t4_project' 2>$null
    }
    else {
        $rel = "compiler\fixtures\$Name.jde"
        $out = & $script:JadeerPath run $rel 2>$null
    }
    $code = $LASTEXITCODE
    $text = ''
    if ($out -ne $null) { $text = ($out | ForEach-Object { $_.ToString() }) -join "`n" }
    if ($text -ne '') { $text = $text + "`n" }
    return @{ Code = $code; Text = (Norm $text) }
}

foreach ($name in $script:Pos.Keys) {
    $r = Run-Fixture $name
    $want = Norm $script:Pos[$name]
    # Compare exact text; only the trailing newline at EOF is normalized
    # (PowerShell here-strings drop/keep the final newline depending on host).
    $ok = ($r.Code -eq 0) -and ($r.Text.TrimEnd("`n") -ceq $want.TrimEnd("`n"))
    Report $ok "positive $name (exit $($r.Code))"
    if (-not $ok) {
        Write-Host "---- expected ----"
        Write-Host $want
        Write-Host "---- actual (exit $($r.Code)) ----"
        Write-Host $r.Text
    }
}

foreach ($name in $script:Neg.Keys) {
    $rel = "compiler\fixtures\$name.jde"
    # Capture first, then pick the JSON line (piping a native command into
    # Select-Object -First can reset $LASTEXITCODE on Windows PowerShell 5.1).
    $jsonLines = @(& $script:JadeerPath check $rel --json 2>$null)
    $code = $LASTEXITCODE
    $json = $jsonLines | Select-Object -First 1
    $got = ''
    $okFlag = $true
    try {
        $j = $json | ConvertFrom-Json
        $okFlag = ($j.ok -eq $false)
        $got = (@($j.diagnostics | ForEach-Object { "$($_.span.startLine):$($_.span.startColumn) $($_.code)" }) -join ' | ')
    } catch { $okFlag = $false }
    $want = $script:Neg[$name]
    $ok = ($code -eq 4) -and $okFlag -and ($got -ceq $want)
    Report $ok "negative $name (exit $code)"
    if (-not $ok) {
        Write-Host "---- expected: $want"
        Write-Host "---- actual  : $got (ok=$okFlag)"
    }
}

foreach ($t in $script:Rte) {
    $rel = "compiler\fixtures\$($t.Name).jde"
    # Redirect native stderr to a temp file (a merged 2>&1 stream turns into
    # ErrorRecords that throw under $ErrorActionPreference='Stop' on PS 5.1).
    $errFile = [System.IO.Path]::GetTempFileName()
    $oldEap = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    $lines = @(& $script:JadeerPath run $rel 2> $errFile | ForEach-Object { $_.ToString() })
    $code = $LASTEXITCODE
    $ErrorActionPreference = $oldEap
    $errText = [System.IO.File]::ReadAllText($errFile)
    Remove-Item -LiteralPath $errFile -Force
    $text = ($lines -join "`n") + "`n" + $errText
    $ok = ($code -eq $t.Code) -and ($text -match [regex]::Escape($t.Pattern))
    Report $ok "runtime-error $($t.Name) (exit $code, expects '$($t.Pattern)')"
    if (-not $ok) { Write-Host "---- actual (exit $code): $text" }
}

Write-Host ''
if ($script:Fail -eq 0) {
    Write-Host "range_for_t4: PASS ($($script:Pos.Count) positive, $($script:Neg.Count) negative, $($script:Rte.Count) runtime-error)"
    exit 0
}
Write-Host "range_for_t4: FAIL ($script:Fail failed, $script:Pass passed)"
exit 1
