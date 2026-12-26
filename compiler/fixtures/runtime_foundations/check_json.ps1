<#
Runtime Foundations t2 — std.json language-fixture gate (contract
docs/JADEER_RUNTIME_FOUNDATIONS_CONTRACT.md sections 3 / 12.2 J group).

Usage (repository root):
  powershell -NoProfile -ExecutionPolicy Bypass -File `
      compiler\fixtures\runtime_foundations\check_json.ps1 `
      -Stage1 <candidate.jbc> [-Jadeer <jadeer.exe>]

Checks:
  * positive fixtures: exact stdout text (after CRLF -> LF normalization)
    produced by the NEW compiler image (JADEER_STAGE1 = -Stage1)
  * runtime-error fixtures: exit 1 and the exact `Uncaught Host*: ...`
    first stderr line (Host errors are uncatchable in native v1)
  * compile-time negative fixtures: `jadeer check --json` exit 4, ok=false,
    exact `line:column code` sequence
  * all work happens in a $env:TEMP scratch directory that is removed at
    the end; the repository tree is never used as a working directory.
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
    Write-Host 'json fixtures need the NEW compiler image: pass -Stage1 <candidate.jbc>.'
    exit 2
}
if (-not (Test-Path -LiteralPath $Stage1 -PathType Leaf)) { Write-Host "candidate image not found: $Stage1"; exit 2 }
$env:JADEER_STAGE1 = (Resolve-Path -LiteralPath $Stage1).Path
$script:Fixtures = Join-Path $PSScriptRoot 'json'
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

$script:Work = Join-Path $env:TEMP ("jadeer_rtf_json_" + [guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory -Force -Path $script:Work | Out-Null
$script:Work = (Resolve-Path -LiteralPath $script:Work).Path
try {

# ---------------------------------------------------------------- positives
$expected = [ordered]@{}

$expected['json_pos_parse_access.jde'] = @'
object
Ada
36
true
2
x
y
null
true
true
no nickname
0
3
z
{"name":"Ada","tags":["x","y","z"],"meta":{"age":36,"active":true,"none":null,"ratio":2.5}}
done
'@

$expected['json_pos_construct.jde'] = @'
{"name":"Ada","age":36,"active":true,"nickname":null,"pi":2.5,"tags":["x","y",2.5,true,null],"nested":{"deep":[1,[2,3]]}}
object
array
{"name":"Ada","age":36,"active":true,"nickname":null,"pi":2.5,"tags":["x","y",2.5,true,null,"z"],"nested":{"deep":[1,[2,3]]}}
{}
[]
42
"a\"b"
true
done
'@

$expected['json_pos_pretty.jde'] = @'
{
  "a": [
    1,
    {}
  ],
  "b": []
}
{
    "a": [
        1,
        {}
    ],
    "b": []
}
42
[]
{
  "x": {
    "y": [
      {
        "z": 1
      }
    ]
  }
}
{
  "k": "a\nb"
}
done
'@

$expected['json_pos_is_valid.jde'] = @'
true
true
true
true
true
true
true
true
true
true
false
false
false
false
false
false
false
false
false
false
false
false
false
false
false
false
false
false
false
false
false
[1,{"k":null}]
0
1.0
string
2
done
'@

$expected['json_pos_numbers.jde'] = @'
int
12345678901234567890123456789012345678901234567890
10000000000000000000
9007199254740993
-9007199254740993
int
0
float
1.0
float
100.0
1.0
-0.0025
-0.0
5e-324
1e308
0.1
int
100
true
done
'@

$expected['json_pos_strings_keys.jde'] = @'
string
11
"a\b\f\n\r\t/\"\\\u0001\u001f"
1
"😀"
1
1
2
"中文"
3
"a\u0000b"
{"a":3,"b":2}
3
{"b":3,"a":2}
{"z":1,"A":2,"a":3,"m":4}
4
z
m
true
{"b":{"c":[1.25,-0.002]},"a":"x"}
done
'@

$expected['json_pos_any_infer.jde'] = @'
array
3
1
object
x
true
false
3
[3,1,2]
[1,2,3,4]
{"k":"y"}
[
 1,
 2,
 3,
 4
]
done
'@

foreach ($name in @($expected.Keys)) {
    $outF = Join-Path $script:Work ('out_' + $name + '.bin')
    $errF = Join-Path $script:Work ('err_' + $name + '.bin')
    $code = Invoke-Fixture $name $outF $errF
    $outBytes = [IO.File]::ReadAllBytes($outF)
    $errText = [Text.Encoding]::UTF8.GetString([IO.File]::ReadAllBytes($errF))
    $ok = ($code -eq 0) -and ((Norm-Text $outBytes) -ceq ($expected[$name] -replace "`r`n", "`n").TrimEnd("`n")) -and ($errText.Length -eq 0)
    Report $ok "positive $name (exit $code)"
    if (-not $ok) {
        Write-Host '--- expected:'
        Write-Host ($expected[$name])
        Write-Host '--- actual stdout:'
        Write-Host (Norm-Text $outBytes)
        Write-Host ('--- stderr: ' + $errText)
    }
}

# ---------------------------------------------------------------- run-time errors
# name -> (first stderr line, expected stdout)
$rte = [ordered]@{}
$rte['json_rte_parse_badarg.jde'] = @('Uncaught HostBadArg: json.parse: bad-arg', '')
$rte['json_rte_parse_garbage.jde'] = @('Uncaught HostBadArg: json.parse: bad-arg', '')
$rte['json_rte_parse_depth.jde'] = @('Uncaught HostRange: json.parse: range', 'false')
$rte['json_rte_as_int_float.jde'] = @('Uncaught HostBadArg: json.as_int: bad-arg', '')
$rte['json_rte_as_object_array.jde'] = @('Uncaught HostBadArg: json.as_object: bad-arg', '')
$rte['json_rte_stringify_nonstring_key.jde'] = @('Uncaught HostUnserializable: json.stringify: unserializable', '')
$rte['json_rte_stringify_cycle.jde'] = @('Uncaught HostUnserializable: json.stringify: unserializable', '')
$rte['json_rte_stringify_depth.jde'] = @('Uncaught HostRange: json.stringify: range', '')
$rte['json_rte_pretty_indent.jde'] = @('Uncaught HostRange: json.stringify_pretty: range', '')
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
$neg['json_neg_import_unknown.jde'] = '4:22 UnresolvedImportName'
$neg['json_neg_import_wildcard.jde'] = '3:1 UnresolvedImportName'
$neg['json_neg_import_namespace.jde'] = '3:1 UnsupportedSemanticFeature(StdNamespace)'
$neg['json_neg_call_shapes.jde'] = '7:24 CallArity | 9:18 CallArity | 11:24 UnknownKeywordArgument | 13:24 CallArgType | 15:28 CallArgType | 18:13 InvalidTypeTest | 20:30 InvalidTypeTest | 22:11 CallArity | 23:11 CallArity | 24:18 CallArity'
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
    Write-Host ("rtf_json: PASS (" + $script:Pass + " checks)")
    exit 0
}
Write-Host ("rtf_json: FAIL (" + $script:Fail + " failed, " + $script:Pass + " passed)")
exit 1
}
finally {
    Remove-Item -LiteralPath $script:Work -Recurse -Force -ErrorAction SilentlyContinue
}
