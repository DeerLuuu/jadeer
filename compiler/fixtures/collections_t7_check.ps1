<#
t7 Array/Dictionary method fixtures (native extension; the Rust oracle has no
Array/Dictionary method surface for this batch - contract sections 10, 15.8).

Usage (from the repository root), with a candidate compiler image built from the
old seed over the current compiler/src:
  powershell -NoProfile -ExecutionPolicy Bypass -File compiler\fixtures\collections_t7_check.ps1 -Stage1 build\t7\candidate.jbc

Checks:
  * positive single-file fixtures: jadeer run exit 0 + exact stdout
  * compile-time negative fixtures: jadeer check --json ok=false + exact
    (line:column code) sequence
  * emitter-rejected unknown methods: exit 4 + exactly one span-less EmitError
  * runtime-error fixtures: exact process exit code + stderr substring
Exit code 0 on success, 1 on any mismatch, 2 on missing tool/argument.
#>
param(
    [string]$Jadeer = '' ,
    [string]$Stage1 = ''
)

$ErrorActionPreference = 'Stop'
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
    Write-Host 'the t7 fixtures need the NEW compiler image: pass -Stage1 <candidate.jbc> (or set JADEER_STAGE1).'
    Write-Host 'the default build/selfhost/stage1.jbc is the old seed and does not know the new Array/Dictionary methods.'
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
$script:Pos['arr_methods_t7_pos_basic'] = @'
0 true
4 false [10, 20, 20, 30]
30
[10, 20, 20]
[5, 10, 20, 20]
[5, 10, 15, 20, 20]
[5, 10, 15, 20, 20, 40]
true false 3 -1 -1
5
[10, 15, 20, 20, 40]
20
40
[10, 15, 20]
[10, 15]
[10, 15]
[10, 15]
true 2 3
[10, 66, 15, 77]
[77, 15, 66, 10]
0 true []
[1] 1
done
'@
$script:Pos['arr_methods_t7_pos_slice_reverse'] = @'
[20, 30]
[10, 20, 30, 40, 50]
[10, 20, 30, 40, 50]
[]
[10, 20]
[30, 40, 50]
[]
[]
[]
[10, 20, 30, 40, 50]
[10, 20, 30, 40, 50]
[-1, 30, 99] [10, 20, 30, 40, 50]
[]
[1]
[3, 2, 1]
[4, 3, 2, 1]
[5, 4, 3, 2, 1]
[1, 2, 3, 4, 5]
[1, 2, 7]
[[1, 2, 7], [3]]
[[1, 2, 7]]
done
'@
$script:Pos['arr_methods_t7_pos_sort'] = @'
[-7, -1, 0, 2, 3, 5, 5]
[] 0 true
[42]
[1, 2, 3, 4, 5, 6, 7, 8]
[-1000000000000000000000000000000, -9223372036854775808, -1, 0, 1, 9223372036854775807, 1000000000000000000000000000000]
[-inf, -2.0, -0.0, 0.0, 1.25, 3.5, inf, NaN, NaN]
[NaN, NaN, NaN]
[]
['', 'a', 'app', 'apple', 'pear', 'z', 'é', '😀']
['', 'a', 'a', 'a', 'b']
[false, false, false, true, true, true]
[true]
[]
done
'@
$script:Pos['arr_methods_t7_pos_duplicate'] = @'
[] [1]
[3, 1, 2, 1] [7, 2, 1, 9]
[3, 1, 2, 1] [1, 2, 7, 9]
[3, 1, 2, 1] []
[1, 5]
[[1, 5], [2, 3]]
[[1, 5], [2, 3], [9]]
['a', '', 'é'] ['z', '', 'é']
done
'@
$script:Pos['arr_methods_t7_pos_equality'] = @'
5
true 0
true 1
true false true false true
false -1
true 3 3
true 1
5
[NaN, 1.0, NaN, 0.0]
true 0
true 1
[1000000000000000000000000000000, 'z']
true 0
true 1
false
[[3, 4], 'tail']
true 1
false
[(2, 'b')]
true 0
[7, 1000000000000000000000000000000]
2
done
'@
$script:Pos['arr_methods_t7_pos_interactions'] = @'
17 [1, 3, 5, 8]
[5, 4, 3, 2, 1, 0]
[0, 1, 2, 3, 4, 5]
[5, 4, 3, 2, 1, 0]
[99, 5, 4, 3, 2, 1, 0, 99]
4
[0, 2, 3]
3
[0, 0, 2]
[9223372036854775807, 9223372036854775808, -9223372036854775808, 0]
0 1
9223372036854775808
[9223372036854775807, -9223372036854775808]
-1
[1000000000000000000000000000000, 9223372036854775807, -9223372036854775808, 0]
true
-app-apple-pear-z
a 1
c 3
a 10
c 3
d 4
['a', 'c', 'd'] [10, 3, 4]
done
'@
$script:Pos['dict_methods_t7_pos_basic'] = @'
0 true
false false
0
3 false true false
true false
['a', 'c'] [1, 3] 2
1 -1 -1
['a', 'c', 'd'] [1, 3, 4]
0 true [] []
['z', 'a'] [9, 1]
4
true true true true false
int float bool str
true false
3 true true true
true 5 2
true false ['x']
done
'@
$script:Pos['dict_methods_t7_pos_merge'] = @'
['a', 'b', 'c', 'd'] [1, 2, 3, 4]
['b', 'c', 'd'] [20, 3, 4]
['x', 'y', 'a', 'b', 'c'] [1, 99, 30, 31, 32]
['a', 'b'] [1, 2]
['a', 'b'] [1, 2]
['b', 'c', 'd'] [20, 3, 4]
['a', 'b', 'c'] [1, 2, 3]
['a', 'b', 'c'] [1, 2, 3] 3
[1, 2]
[1, 2]
[1, 2]
['p', 'q', 'r'] [1, 2, 3]
done
'@
$script:Pos['dict_methods_t7_pos_duplicate'] = @'
0 1 1
['b', 'a', 'c'] [2, 1, 3]
['b', 'c', 'd'] [2, 3, 4]
3 0 ['b', 'a', 'c']
0 0
[1, 2]
['k'] [1, 2]
['k', 'n'] [1, 2]
['z', 'a', 'm'] ['last', 'first', 'mid']
['z', 'a', 'm'] ['last', 'first', 'mid'] first
first
done
'@
$script:Pos['dict_methods_t7_pos_interactions'] = @'
['a', 'b'] [2, 1]
['a=2', 'b=1']
true
true
['a', 'b', 'c'] [100, 1, 100]
false 2
0 true
['x', 'y'] [9] [3]
[9, 8]
[3, 4] [3, 4]
done
'@

# ---------------------------------------------------------------- project mode
$script:Proj = [ordered]@{}
$script:Proj['arr_methods_t7_project'] = @'
[9, 1, 7, 2, 3] 5 true 0 2
5
['app', 'apple', 'pear']
[9, 1, 7, 2, 3] []
9
[3, 2, 7, 1]
2 false true false
true
['a', 'b', 'c'] [1, 20, 30]
true false 3 2
['b', 'c', 'a'] [20, 30, 1]
done
'@

# ---------------------------------------------------------------- negatives
$script:Neg = [ordered]@{}
$script:Neg['arr_methods_t7_neg_types'] = '4:14 CallArgumentType | 5:17 CallArgumentType | 6:11 CallArgumentType | 7:12 CallArgumentType | 8:13 CallArgumentType | 9:13 CallArgumentType | 10:16 CallArgumentType | 11:14 CallArgumentType | 13:17 CallArgumentType | 14:11 CallArgumentType | 16:11 CallArgumentType | 17:12 CallArgumentType'
$script:Neg['arr_methods_t7_neg_count'] = '4:5 CallArgumentCount | 5:5 CallArgumentCount | 6:5 CallArgumentCount | 7:5 CallArgumentCount | 8:5 CallArgumentCount | 9:5 CallArgumentCount | 10:5 CallArgumentCount | 11:5 CallArgumentCount | 12:5 CallArgumentCount | 13:5 CallArgumentCount | 14:5 CallArgumentCount | 15:5 CallArgumentCount | 16:5 CallArgumentCount | 17:5 CallArgumentCount | 18:5 CallArgumentCount | 19:5 CallArgumentCount | 20:5 CallArgumentCount'
$script:Neg['arr_methods_t7_neg_forms'] = '6:14 UnknownKeywordArgument | 6:26 UnknownKeywordArgument | 7:11 UnknownKeywordArgument | 8:13 UnknownKeywordArgument | 8:22 UnknownKeywordArgument | 9:13 InvalidSpreadArgument | 10:14 InvalidSpreadArgument | 11:12 InvalidOutArgument'
$script:Neg['arr_methods_t7_neg_sort'] = '7:7 CallArgumentType | 11:8 CallArgumentType | 13:8 CallArgumentType | 15:8 CallArgumentType | 17:8 CallArgumentType | 19:8 CallArgumentType | 21:8 CallArgumentType'
$script:Neg['arr_methods_t7_neg_nullable'] = '4:11 NullableAccess | 6:11 NullableAccess | 7:11 NullableAccess | 8:11 NullableAccess | 9:11 NullableAccess | 10:11 NullableAccess | 11:11 NullableAccess'
$script:Neg['dict_methods_t7_neg_types'] = '7:13 CallArgumentType | 8:13 CallArgumentType | 9:23 CallArgumentType | 10:23 CallArgumentType | 11:13 CallArgumentType | 12:13 CallArgumentType | 13:11 CallArgumentType | 14:13 CallArgumentType | 15:11 CallArgumentType | 16:11 CallArgumentType'
$script:Neg['dict_methods_t7_neg_count'] = '4:5 CallArgumentCount | 5:5 CallArgumentCount | 6:5 CallArgumentCount | 7:5 CallArgumentCount | 8:5 CallArgumentCount | 9:5 CallArgumentCount | 10:5 CallArgumentCount | 11:5 CallArgumentCount | 12:5 CallArgumentCount | 13:5 CallArgumentCount'
$script:Neg['dict_methods_t7_neg_forms'] = '6:11 UnknownKeywordArgument | 7:13 UnknownKeywordArgument | 8:13 UnknownKeywordArgument | 9:23 UnknownKeywordArgument | 10:11 InvalidSpreadArgument | 11:13 InvalidSpreadArgument | 12:17 InvalidOutArgument'
$script:Neg['dict_methods_t7_neg_nullable'] = '4:11 NullableAccess | 6:11 NullableAccess | 7:11 NullableAccess | 8:11 NullableAccess | 9:11 NullableAccess | 10:11 NullableAccess | 11:11 NullableAccess'
$script:Neg['dict_methods_t7_neg_hash'] = '5:23 UnhashableDictionaryKey | 5:43 UnhashableDictionaryKey | 6:24 UnhashableDictionaryKey | 6:39 UnhashableDictionaryKey | 7:24 UnhashableDictionaryKey'

# ---------------------------------------------------------------- emit-only errors
$script:Emit = @(
    @{ Name = 'arr_methods_t7_neg_unknown'; Pattern = '.merge' },
    @{ Name = 'dict_methods_t7_neg_unknown'; Pattern = '.merged' }
)

# ------------------------------------------------------------ runtime errors
$script:Rte = @(
    @{ Name = 'arr_methods_t7_rte_insert_range'; Code = 1; Pattern = 'Uncaught HostRange: arr.insert: range' },
    @{ Name = 'arr_methods_t7_rte_insert_big'; Code = 1; Pattern = 'Uncaught HostRange: arr.insert: range' },
    @{ Name = 'arr_methods_t7_rte_pop_at_range'; Code = 1; Pattern = 'Uncaught HostRange: arr.pop_at: range' },
    @{ Name = 'arr_methods_t7_rte_pop_at_empty'; Code = 1; Pattern = 'Uncaught HostRange: arr.pop_at: range' },
    @{ Name = 'arr_methods_t7_rte_pop_empty'; Code = 1; Pattern = 'Uncaught HostRange: str.at: range' },
    @{ Name = 'dict_methods_t7_rte_unhashable'; Code = 5; Pattern = 'runtime error unhashable' },
    @{ Name = 'dict_methods_t7_rte_unhashable_float'; Code = 5; Pattern = 'runtime error unhashable' }
)

function Run-Fixture([string]$Name) {
    $rel = "compiler\fixtures\$Name.jde"
    $out = & $script:JadeerPath run $rel 2>$null
    $code = $LASTEXITCODE
    $text = ''
    if ($out -ne $null) { $text = ($out | ForEach-Object { $_.ToString() }) -join "`n" }
    if ($text -ne '') { $text = $text + "`n" }
    return @{ Code = $code; Text = (Norm $text) }
}

foreach ($name in $script:Pos.Keys) {
    $r = Run-Fixture $name
    $want = Norm $script:Pos[$name]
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

foreach ($name in $script:Proj.Keys) {
    $rel = "compiler\fixtures\$name\main.jde"
    $root = "compiler\fixtures\$name"
    $out = & $script:JadeerPath run $rel --sema-root $root 2>$null
    $code = $LASTEXITCODE
    $text = ''
    if ($out -ne $null) { $text = ($out | ForEach-Object { $_.ToString() }) -join "`n" }
    $text = Norm $text
    $want = Norm $script:Proj[$name]
    $ok = ($code -eq 0) -and ($text.TrimEnd("`n") -ceq $want.TrimEnd("`n"))
    Report $ok "project $name (exit $code)"
    if (-not $ok) {
        Write-Host "---- expected ----"
        Write-Host $want
        Write-Host "---- actual (exit $code) ----"
        Write-Host $text
    }
}

foreach ($t in $script:Emit) {
    $rel = "compiler\fixtures\$($t.Name).jde"
    $jsonLines = @(& $script:JadeerPath check $rel --json 2>$null)
    $code = $LASTEXITCODE
    $json = $jsonLines | Select-Object -First 1
    $ok = $false
    try {
        $j = $json | ConvertFrom-Json
        $diag = @($j.diagnostics)
        $ok = ($code -eq 4) -and ($j.ok -eq $false) -and ($diag.Count -eq 1) -and ($diag[0].code -eq 'EmitError') -and ($diag[0].message -match [regex]::Escape($t.Pattern))
        if ($ok) { $ok = ($null -eq $diag[0].PSObject.Properties['span']) }
    } catch { $ok = $false }
    Report $ok "emit-error $($t.Name) (exit $code)"
}

foreach ($t in $script:Rte) {
    $rel = "compiler\fixtures\$($t.Name).jde"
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
    Write-Host "collections_t7: PASS ($($script:Pos.Count) positive, $($script:Proj.Count) project, $($script:Neg.Count) negative, $($script:Emit.Count) emit-error, $($script:Rte.Count) runtime-error)"
    exit 0
}
Write-Host "collections_t7: FAIL ($($script:Fail) failed, $($script:Pass) passed)"
exit 1
