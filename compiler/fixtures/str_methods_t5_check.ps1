<#
t5 String-methods fixture verification (native extension; the Rust oracle
has no Jadeer-side counterpart for the frozen v1 subset — see the contract
sections 5.3-5.14 and the Godot difference list, appendix B).

Usage (from the repository root), with the candidate compiler image built
from the old seed over the current compiler/src (build/t5/rebuild.ps1):
  powershell -NoProfile -ExecutionPolicy Bypass -File compiler\fixtures\str_methods_t5_check.ps1 `
      -Stage1 build\t5\candidate.jbc

Checks:
  * positive single-file fixtures: `jadeer run` exit 0 + exact stdout
  * compile-time negative fixtures: `jadeer check --json` ok=false + exact
    (line:column code) sequence
  * runtime-error fixtures (16 MiB cap): exact process exit code + stderr
    substring
Exit code 0 on success, 1 on any mismatch, 2 on missing tool/argument.
#>
param(
    [string]$Jadeer = '',
    [string]$Stage1 = ''
)

$ErrorActionPreference = 'Stop'
# The fixtures print UTF-8 (CJK / emoji / NBSP); decode native stdout as UTF-8
# so the captured text compares equal to this script's (UTF-8) expected
# here-strings.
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
    Write-Host 'the t5 fixtures need the NEW compiler image: pass -Stage1 <candidate.jbc> (or set JADEER_STAGE1).'
    Write-Host 'the default build/selfhost/stage1.jbc is the old seed and does not know the new String methods.'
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
$script:Pos['str_methods_t5_pos_split'] = @'
['a', 'b']
['a', '😀']
[]
['é', '中', '😀']
['e', '́']
['x', '<NUL>', 'y']
['<CR>', '<LF>']
['a', '', 'b']
['', 'a', '']
['', '', '']
['a', '']
['', 'a']
['', '']
['', 'a']
['', '', '']
['abc']
['']
['a']
['a', 'b', 'c']
['x', 'y']
['a', 'b', 'c']
['a', 'b', 'c']
3 p q r
done
'@
$script:Pos['str_methods_t5_pos_trim'] = @'
[x]
[a<SP><SP>b]
[]
[]
[x]
[a<SP>]
[<SP>a]
[]
[]
true
true
3 false
[]
[zaa]
[zaaxy]
[xyzaa]
[abc]
[]
[]
[]
[]
[abc]
[abc]
[abc]
[a]
[ab😀ba]
[axa]
[x]
[x]
[<SP><SP>x<SP><SP>]
[x<SP><SP>]
[<SP><SP>x]
[x]
[<TAB>x]
[]
done
'@
$script:Pos['str_methods_t5_pos_find'] = @'
true
true
false
true
true
false
true
true
true
true
true
true
true
false
true
true
false
true
true
false
true
2
3
-1
-1
0
5
0
0
-1
0
1
2
1
3
1
1
3
-1
1 b
bca
true
true
true
[pad] [pad] [  pad  ]
done
'@
$script:Pos['str_methods_t5_pos_case_slice'] = @'
ABC-é
abc-É
ABC123!?.XYZ
abc123!?.xyz


true
true
true
	MIXED

false
false
cdef
cde


cdef

abcdef
abcdef

f

好😀
你
😀


true
true


ab
ef




abcdef
abcdef
abcdef
abcdef


好😀
你好
true
done
'@
$script:Pos['str_methods_t5_pos_repeat_join'] = @'
ababab



😀😀
6
2
true
abab
aaaaa
zz!
a,b,c
ab


a
x::y::z
,,
0
3
p+q+r
0|1|2
true
true
a::b::c
ba
true
ac
true
a-b
baNANA
true
done
'@
$script:Pos['str_methods_t5_pos_interactions'] = @'
eval recv
[recv]
b
x,y,z
12
ABAB
MIXED
b
cdef
x
[A][B]
8
3 3
2
6 b
5
12
true
true
你好ok
[n]
done
'@

# ---------------------------------------------------------------- negatives
$script:Pos['str_methods_t5_pos_utf8_bounds'] = @'
5
5
1 1 1 1 1
1 3 4
true
true
true
true
true
true
true
true
true
4 4
true
true
true
true
true
[]
[cdef]
true
true
true
[]
[]
true
true
done
'@

$script:Neg = [ordered]@{}
$script:Neg['str_methods_t5_neg_types'] = '3:21 CallArgumentType | 4:20 CallArgumentType | 5:23 CallArgumentType | 6:26 CallArgumentType | 7:20 CallArgumentType | 8:22 CallArgumentType | 9:24 CallArgumentType | 10:27 CallArgumentType | 11:22 CallArgumentType | 12:21 CallArgumentType | 14:20 CallArgumentType | 15:11 CallArgumentCount'
$script:Neg['str_methods_t5_neg_count'] = '4:11 CallArgumentCount | 5:11 CallArgumentCount | 6:11 CallArgumentCount | 7:11 CallArgumentCount | 8:11 CallArgumentCount | 9:11 CallArgumentCount | 10:11 CallArgumentCount | 11:11 CallArgumentCount | 12:11 CallArgumentCount | 13:11 CallArgumentCount | 13:24 ArrayElementTypeUnresolved | 14:11 CallArgumentCount | 15:11 CallArgumentCount | 16:11 CallArgumentCount | 17:11 CallArgumentCount'
$script:Neg['str_methods_t5_neg_forms'] = '7:21 UnknownKeywordArgument | 8:27 UnknownKeywordArgument | 9:22 UnknownKeywordArgument | 10:26 InvalidSpreadArgument | 11:21 InvalidSpreadArgument | 12:20 InvalidOutArgument | 13:24 UnknownKeywordArgument'
$script:Neg['str_methods_t5_neg_nullable'] = '6:11 NullableAccess | 7:11 NullableAccess | 9:11 NullableAccess | 10:11 NullableAccess'
$script:Neg['str_methods_t5_neg_types2'] = '3:27 CallArgumentType | 4:25 CallArgumentType | 5:28 CallArgumentType | 6:11 CallArgumentCount | 7:11 CallArgumentCount | 8:22 CallArgumentType | 9:24 CallArgumentType | 10:21 CallArgumentType | 11:21 CallArgumentType | 12:26 ArrayElementTypeMismatch'

# ------------------------------------------------------------ runtime errors
$script:Rte = @(
    @{ Name = 'str_methods_t5_rte_repeat_cap'; Code = 1; Pattern = 'Uncaught HostRange: str.repeat: range' },
    @{ Name = 'str_methods_t5_rte_join_cap'; Code = 1; Pattern = 'Uncaught HostRange: str.join: range' },
    @{ Name = 'str_methods_t5_rte_replace_cap'; Code = 1; Pattern = 'Uncaught HostRange: str.replace: range' }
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
    Write-Host "str_methods_t5: PASS ($($script:Pos.Count) positive, $($script:Neg.Count) negative, $($script:Rte.Count) runtime-error)"
    exit 0
}
Write-Host "str_methods_t5: FAIL ($script:Fail failed, $script:Pass passed)"
exit 1
