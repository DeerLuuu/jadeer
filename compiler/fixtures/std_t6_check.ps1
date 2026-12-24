<#
t6 std.fs / std.env / std.io / std.time verification (native extension; no
Rust-oracle counterpart for these frozen APIs).

Usage (repository root):
  powershell -NoProfile -ExecutionPolicy Bypass -File compiler\fixtures\std_t6_check.ps1 `
      -Stage1 build\t6\candidate.jbc

Checks:
  * positive language fixtures: exact stdout bytes (fs/env/time), exact stdin
    driven stdout (io lines/readall/readbytes) and exact raw stdout/stderr
    bytes (io write/write_bytes)
  * compile-time negative fixtures: `jadeer check --json` exit 4, ok=false,
    exact `line:column code` sequence
  * runtime-error fixtures: exit 1 and the exact `Uncaught Host*: ...` text
  * temporary files/directories are created under $env:TEMP and removed
    afterwards; the repository tree is never used as a working directory.
#>
param(
    [string]$Jadeer = '',
    [string]$Stage1 = ''
)
$ErrorActionPreference = 'Stop'
$script:Repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (-not $Jadeer) { $Jadeer = Join-Path $script:Repo 'runtime-native\out\build\x64-Release\jadeer.exe' }
if (-not (Test-Path -LiteralPath $Jadeer -PathType Leaf)) { Write-Host "jadeer.exe not found: $Jadeer"; exit 2 }
$script:JadeerPath = (Resolve-Path -LiteralPath $Jadeer).Path
if ($Stage1) {
    if (-not (Test-Path -LiteralPath $Stage1 -PathType Leaf)) { Write-Host "candidate image not found: $Stage1"; exit 2 }
    $env:JADEER_STAGE1 = (Resolve-Path -LiteralPath $Stage1).Path
}
if (-not $env:JADEER_STAGE1) {
    Write-Host 't6 fixtures need the NEW compiler image: pass -Stage1 <candidate.jbc> (or set JADEER_STAGE1).'
    exit 2
}
$script:FixturesRoot = Join-Path $script:Repo 'compiler\fixtures'
$script:Pass = 0
$script:Fail = 0
function Report([bool]$Ok, [string]$Label) {
    if ($Ok) { $script:Pass++; Write-Host "[PASS] $Label" }
    else { $script:Fail++; Write-Host "[FAIL] $Label" -ForegroundColor Red }
}
function Same-Bytes([byte[]]$a, [byte[]]$b) {
    if ($a.Length -ne $b.Length) { return $false }
    for ($i = 0; $i -lt $a.Length; $i++) { if ($a[$i] -ne $b[$i]) { return $false } }
    return $true
}
function Norm-Text([byte[]]$bytes) {
    $s = [System.Text.Encoding]::UTF8.GetString($bytes)
    $s = $s -replace "`r`n", "`n"
    return $s.TrimEnd("`n")
}
# Run a fixture with cmd.exe redirection; returns the process exit code.
function Invoke-Program([string]$Fixture, [string]$WorkDir, [string]$StdinFile, [string]$OutFile, [string]$ErrFile) {
    $fx = Join-Path $script:FixturesRoot $Fixture
    $line = '"' + $script:JadeerPath + '" run "' + $fx + '"'
    if ($StdinFile) { $line = $line + ' < "' + $StdinFile + '"' }
    $line = $line + ' > "' + $OutFile + '" 2> "' + $ErrFile + '"'
    Push-Location -LiteralPath $WorkDir
    try { cmd /c $line | Out-Null; return $LASTEXITCODE }
    finally { Pop-Location }
}
function New-WorkDir([string]$Name) {
    $d = Join-Path $script:Work ("w_" + $Name)
    New-Item -ItemType Directory -Force -Path $d | Out-Null
    return $d
}

$script:Work = Join-Path $env:TEMP ("jadeer_t6_check_" + [guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory -Force -Path $script:Work | Out-Null
$script:Work = (Resolve-Path -LiteralPath $script:Work).Path
try {
# ---------------------------------------------------------------- expected
$expectedFs = @'
start=false
dir=true file=false
sub=true
deep=true
exists=true
file=true dir=false
legacy=hello,unicode
entries=4
has f=true
has u=true
has a=true
has sub=true
has path=false
has dot=false has dotdot=false
deep entries=1 has=true
empty entries=0
missing=false false false
old=false new=true text=hello
same=hello
overold=false overnew=hello
dirold=false dirnew=true
moved=false read=hello
removedfile=false
removeddir=false
bytes=4 0 255
gone=false
done
'@
$expectedEnv = @'
has alpha=true
has missing=false
or alpha=hello
or missing=fallback
alpha=hello len=5
missing is null=true
space=a b c
uni len=3
uni eq=true
args is array=true
done
'@
$expectedTime = @'
unix recent=true true
unix nondecreasing=true
mono nondecreasing=true
mono loop=true
diff sane=true true
done
'@
$expectedLines = @'
l1 len=0 empty=true
l2=a
l3=b? true
l4 empty? true
l5 len=5 eq_cr=true
l6 null? true
rest len=0
restb len=0
done
'@
$expectedReadAll = @'
len=6
eq=true
then line null? true
then all len=0
then bytes len=0
done
'@
$expectedReadBytes = @'
len=256
b0=0 b10=10 b13=13 b128=128 b255=255
sum=32640
all empty=true
done
'@
$expectedWriteOut = [byte[]](0x41,0x42,0x0A,0x41,0x00,0x0A,0x0D,0x80,0xFF,0x43,0x0A)
$expectedWriteErr = [byte[]](0x45,0x31,0x45,0x32,0x0A,0x42,0x00,0x0A,0x46,0x0A)
$neg = [ordered]@{}
$neg['std_t6_neg_fs_args.jde'] = '4:18 CallArgType | 5:19 CallArgType | 6:17 CallArgType | 7:22 CallArgType | 8:11 CallArity | 9:17 CallArity | 10:11 CallArity | 11:18 CallArity | 12:18 CallArity | 13:23 CallArgType | 14:11 CallArity | 15:20 CallArgType | 15:20 CallArity'
$neg['std_t6_neg_env_args.jde'] = '4:11 CallArity | 5:15 CallArgType | 6:15 CallArity | 7:11 CallArity | 8:15 CallArgType | 9:18 CallArity | 10:18 CallArgType | 11:23 CallArgType | 12:18 CallArity | 13:16 CallArity'
$neg['std_t6_neg_io_args.jde'] = '4:21 CallArity | 5:20 CallArity | 6:26 CallArity | 7:17 CallArgType | 8:11 CallArity | 9:22 CallArgType | 10:21 CallArgType | 11:26 CallArgType | 12:23 CallArgType | 13:11 CallArity | 14:27 CallArgType | 15:17 CallArity | 16:21 CallArity'
$neg['std_t6_neg_time_args.jde'] = '4:19 CallArity | 5:24 CallArity'
$neg['std_t6_neg_forms.jde'] = '8:16 UnknownKeywordArgument | 9:18 UnknownKeywordArgument | 9:30 UnknownKeywordArgument | 10:16 InvalidSpreadArgument | 11:16 InvalidOutArgument'
$neg['std_t6_neg_imports.jde'] = '2:20 UnresolvedImportName | 3:22 UnresolvedImportName'
$neg['std_t6_neg_nullable.jde'] = '6:11 NullableAccess | 7:15 CallArgumentType | 9:11 NullableAccess'
$rte = [ordered]@{}
$rte['std_t6_rte_env_badarg.jde'] = 'Uncaught HostBadArg: proc.env: bad-arg'
$rte['std_t6_rte_fs_bad_path.jde'] = 'Uncaught HostBadArg: fs.exists: bad-arg'
$rte['std_t6_rte_fs_mkdir_exists.jde'] = 'Uncaught HostIO: fs.mkdir: io'
$rte['std_t6_rte_fs_mkdir_parent.jde'] = 'Uncaught HostNotFound: fs.mkdir: not-found'
$rte['std_t6_rte_fs_remove_missing.jde'] = 'Uncaught HostNotFound: fs.remove: not-found'
$rte['std_t6_rte_fs_remove_nonempty.jde'] = 'Uncaught HostIO: fs.remove: io'
$rte['std_t6_rte_fs_rename_dir_to_file.jde'] = 'Uncaught HostIO: fs.rename: io'
$rte['std_t6_rte_fs_rename_missing.jde'] = 'Uncaught HostNotFound: fs.rename: not-found'
$rte['std_t6_rte_fs_rename_to_dir.jde'] = 'Uncaught HostIO: fs.rename: io'
$rte['std_t6_rte_io_read_invalid_utf8.jde'] = 'Uncaught HostInvalidUtf8: io.read_line: invalid-utf8'
$rte['std_t6_rte_io_readall_invalid_utf8.jde'] = 'Uncaught HostInvalidUtf8: io.read_all: invalid-utf8'
$rte['std_t6_rte_io_write_range.jde'] = 'Uncaught HostRange: io.write_bytes: range'
$rte['std_t6_rte_io_write_type.jde'] = 'Uncaught HostBadArg: io.write_bytes: bad-arg'
$rte['std_t6_rte_io_line_too_long.jde'] = 'Uncaught HostRange: io.read_line: range'
$rte['std_t6_rte_io_readall_too_long.jde'] = 'Uncaught HostRange: io.read_all: range'

# ---------------------------------------------------------------- positives
$wd = New-WorkDir 'fs'
$outF = Join-Path $wd 'out.bin'; $errF = Join-Path $wd 'err.bin'
$code = Invoke-Program 'std_t6_fs_pos.jde' $wd '' $outF $errF
$outBytes = [IO.File]::ReadAllBytes($outF); $errBytes = [IO.File]::ReadAllBytes($errF)
Report (($code -eq 0) -and ((Norm-Text $outBytes) -ceq $expectedFs) -and ($errBytes.Length -eq 0)) "positive std_t6_fs_pos (exit $code)"
if ($code -ne 0 -or (Norm-Text $outBytes) -cne $expectedFs) { Write-Host ('--- stdout: ' + (Norm-Text $outBytes)); Write-Host ('--- stderr: ' + [Text.Encoding]::UTF8.GetString($errBytes)) }
# Windows-only: directory junction follows for queries, remove/rename act on the link.
if ($env:OS -eq 'Windows_NT') {
    $wd = New-WorkDir 'fs_junction'
    New-Item -ItemType Directory -Force -Path (Join-Path $wd 'target') | Out-Null
    [IO.File]::WriteAllText((Join-Path $wd 'target\inside.txt'), 'inside')
    Push-Location -LiteralPath $wd
    try { cmd /c 'mklink /J junc target' | Out-Null } finally { Pop-Location }
    $outF = Join-Path $wd 'out.bin'; $errF = Join-Path $wd 'err.bin'
    $code = Invoke-Program 'std_t6_fs_pos_junction.jde' $wd '' $outF $errF
    $outBytes = [IO.File]::ReadAllBytes($outF); $errBytes = [IO.File]::ReadAllBytes($errF)
    $jexp = "exists=true`ndir=true`n"
    $expectedJunc = "exists=true`nis_dir=true`nis_file=false`nentries=1`ninside=inside`nold=false new=true`ninside2=inside`nlink gone=false`ntarget kept=true true`ndone"
    Report (($code -eq 0) -and ((Norm-Text $outBytes) -ceq $expectedJunc) -and ($errBytes.Length -eq 0)) "positive std_t6_fs_pos_junction Windows junction (exit $code)"
    if ($code -ne 0 -or (Norm-Text $outBytes) -cne $expectedJunc) { Write-Host ('--- stdout: ' + (Norm-Text $outBytes)); Write-Host ('--- stderr: ' + [Text.Encoding]::UTF8.GetString($errBytes)) }
}

$wd = New-WorkDir 'env'
$outF = Join-Path $wd 'out.bin'; $errF = Join-Path $wd 'err.bin'
$env:JADEER_T6_ALPHA = 'hello'; $env:JADEER_T6_SPACE = 'a b c'; $env:JADEER_T6_UNI = ('h' + [char]0x00E9 + [char]::ConvertFromUtf32(0x1F600))
$code = Invoke-Program 'std_t6_env_pos.jde' $wd '' $outF $errF
$outBytes = [IO.File]::ReadAllBytes($outF); $errBytes = [IO.File]::ReadAllBytes($errF)
Report (($code -eq 0) -and ((Norm-Text $outBytes) -ceq $expectedEnv) -and ($errBytes.Length -eq 0)) "positive std_t6_env_pos (exit $code)"
if ($code -ne 0 -or (Norm-Text $outBytes) -cne $expectedEnv) { Write-Host ('--- stdout: ' + (Norm-Text $outBytes)); Write-Host ('--- stderr: ' + [Text.Encoding]::UTF8.GetString($errBytes)) }
Remove-Item Env:JADEER_T6_ALPHA, Env:JADEER_T6_SPACE, Env:JADEER_T6_UNI -ErrorAction SilentlyContinue

$wd = New-WorkDir 'time'
$outF = Join-Path $wd 'out.bin'; $errF = Join-Path $wd 'err.bin'
$code = Invoke-Program 'std_t6_time_pos.jde' $wd '' $outF $errF
$outBytes = [IO.File]::ReadAllBytes($outF); $errBytes = [IO.File]::ReadAllBytes($errF)
Report (($code -eq 0) -and ((Norm-Text $outBytes) -ceq $expectedTime) -and ($errBytes.Length -eq 0)) "positive std_t6_time_pos (exit $code)"
if ($code -ne 0 -or (Norm-Text $outBytes) -cne $expectedTime) { Write-Host ('--- stdout: ' + (Norm-Text $outBytes)); Write-Host ('--- stderr: ' + [Text.Encoding]::UTF8.GetString($errBytes)) }

# stdin driven fixtures (inputs generated here)
$inLines = Join-Path $script:Work 'lines.in'
[IO.File]::WriteAllBytes($inLines, [byte[]](0x0D,0x0A,0x61,0x0D,0x0A,0x62,0x0A,0x0A,0x6C,0x61,0x73,0x74,0x0D))
$inReadAll = Join-Path $script:Work 'readall.in'
[IO.File]::WriteAllBytes($inReadAll, [byte[]](0x61,0x0D,0x0A,0x62,0x00,0x63))
$inBytes = Join-Path $script:Work 'bytes.in'
$all = New-Object byte[] 256
for ($i = 0; $i -lt 256; $i++) { $all[$i] = [byte]$i }
[IO.File]::WriteAllBytes($inBytes, $all)
$ioCases = @(
    @{ F = 'std_t6_io_pos_lines.jde'; In = $inLines; Exp = $expectedLines; Label = 'lines' },
    @{ F = 'std_t6_io_pos_readall.jde'; In = $inReadAll; Exp = $expectedReadAll; Label = 'readall' },
    @{ F = 'std_t6_io_pos_readbytes.jde'; In = $inBytes; Exp = $expectedReadBytes; Label = 'readbytes' }
)
foreach ($c in $ioCases) {
    $wd = New-WorkDir ("io_" + $c.Label)
    $outF = Join-Path $wd 'out.bin'; $errF = Join-Path $wd 'err.bin'
    $code = Invoke-Program $c.F $wd $c.In $outF $errF
    $outBytes = [IO.File]::ReadAllBytes($outF); $errBytes = [IO.File]::ReadAllBytes($errF)
    $ok = ($code -eq 0) -and ((Norm-Text $outBytes) -ceq $c.Exp) -and ($errBytes.Length -eq 0)
    Report $ok ("positive " + $c.F + " (exit " + $code + ")")
    if (-not $ok) { Write-Host ('--- stdout: ' + (Norm-Text $outBytes)); Write-Host ('--- stderr: ' + [Text.Encoding]::UTF8.GetString($errBytes)) }
}

$wd = New-WorkDir 'io_write'
$outF = Join-Path $wd 'out.bin'; $errF = Join-Path $wd 'err.bin'
$code = Invoke-Program 'std_t6_io_pos_write.jde' $wd '' $outF $errF
$ob = [IO.File]::ReadAllBytes($outF); $eb = [IO.File]::ReadAllBytes($errF)
$ok = ($code -eq 0) -and (Same-Bytes $ob $expectedWriteOut) -and (Same-Bytes $eb $expectedWriteErr)
Report $ok "positive std_t6_io_pos_write raw bytes (exit $code)"
if (-not $ok) { Write-Host ('stdout hex: ' + (($ob | ForEach-Object { $_.ToString('X2') }) -join ' ')); Write-Host ('stderr hex: ' + (($eb | ForEach-Object { $_.ToString('X2') }) -join ' ')) }

# ---------------------------------------------------------------- negatives
foreach ($name in @($neg.Keys)) {
    $fxPath = Join-Path $script:FixturesRoot $name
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

# ---------------------------------------------------------------- run-time errors
$invalid = Join-Path $script:Work 'invalid_utf8.bin'
[IO.File]::WriteAllBytes($invalid, [byte[]](0xFF,0xFE,0x0A))
$bigLine = Join-Path $script:Work 'bigline.bin'
[IO.File]::WriteAllBytes($bigLine, [Text.Encoding]::ASCII.GetBytes(('a' * (16777216 + 2)) + "`n"))
$bigAll = Join-Path $script:Work 'bigall.bin'
[IO.File]::WriteAllBytes($bigAll, [Text.Encoding]::ASCII.GetBytes(('a' * (16777216 + 1))))
foreach ($name in @($rte.Keys)) {
    $wd = New-WorkDir ("rte_" + $name.Replace('.jde', ''))
    $outF = Join-Path $wd 'out.bin'; $errF = Join-Path $wd 'err.bin'
    $inF = ''
    if ($name -eq 'std_t6_rte_io_read_invalid_utf8.jde' -or $name -eq 'std_t6_rte_io_readall_invalid_utf8.jde') { $inF = $invalid }
    elseif ($name -eq 'std_t6_rte_io_line_too_long.jde') { $inF = $bigLine }
    elseif ($name -eq 'std_t6_rte_io_readall_too_long.jde') { $inF = $bigAll }
    $code = Invoke-Program $name $wd $inF $outF $errF
    $outBytes = [IO.File]::ReadAllBytes($outF); $errText = [Text.Encoding]::UTF8.GetString([IO.File]::ReadAllBytes($errF))
    $ok = ($code -eq 1) -and ($errText.Contains($rte[$name])) -and ($outBytes.Length -eq 0)
    Report $ok ("runtime-error " + $name + " (exit " + $code + ", expects '" + $rte[$name] + "')")
    if (-not $ok) { Write-Host ('---- stdout: ' + [Text.Encoding]::UTF8.GetString($outBytes)); Write-Host ('---- stderr: ' + $errText) }
}

Write-Host ''
if ($script:Fail -eq 0) {
    Write-Host ("std_t6: PASS (" + $script:Pass + " checks)")
    exit 0
}
Write-Host ("std_t6: FAIL (" + $script:Fail + " failed, " + $script:Pass + " passed)")
exit 1
}
finally {
    Remove-Item -LiteralPath $script:Work -Recurse -Force -ErrorAction SilentlyContinue
}
