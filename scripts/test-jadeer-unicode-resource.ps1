<#
.SYNOPSIS
End-to-end verification of the VM-provided Unicode scalar resource and the
three-file distribution (jadeer.exe + jadeer-vm.exe + stage1.jbc) described by
docs/JADEER_UNICODE_RESOURCE_ADR.md (frozen decision C').

.DESCRIPTION
Runs on Windows (Windows PowerShell 5.1+ / PowerShell 7+).  It uses only the
PowerShell standard library and the candidate toolchain.

The script copies exactly three files (jadeer.exe, jadeer-vm.exe, stage1.jbc)
into a fresh scratch directory outside the repository, clears every JADEER_*
environment variable for each child process and verifies the ADR section 7
rows U-01..U-14 (U-11 is conditional on an old jadeer-vm.exe being supplied).
Optional switches add U-16 (self-compile, expensive) and the existing
regression scripts.

Every process invocation captures stdout/stderr as raw bytes; UTF-8 expected
outputs (e.g. "hi <U+4F60>") are compared byte for byte.  Exit code: 0 only
when failed == 0, 1 when any assertion failed, 2 on an environment error.

.PARAMETER Jadeer
Candidate jadeer.exe.  Defaults to runtime-native/out/build/x64-Debug/jadeer.exe,
then build/Release/jadeer.exe.

.PARAMETER Vm
Candidate jadeer-vm.exe.  Defaults to the jadeer-vm.exe next to -Jadeer.

.PARAMETER Stage1
Candidate stage1.jbc.  Defaults to a sibling stage1.jbc, then
build/selfhost/stage1.jbc.

.PARAMETER JbcTool
Candidate jadeer-jbc.exe.  Defaults to the sibling of -Jadeer, then
build/Release/jadeer-jbc.exe.

.PARAMETER OldVm
A pre-t4 jadeer-vm.exe used for the conditional U-11 check.  Defaults to
build/Release/jadeer-vm.exe when its SHA-256 differs from the candidate VM.

.PARAMETER Keep
Keep the scratch directory and print its path.

.PARAMETER WorkRoot
Optional base directory for the scratch directory; a unique child directory is
created below it and removed at the end unless -Keep is passed.

.PARAMETER SelfCompile
Also run U-16: compile compiler/src with the candidate three-file toolchain
(stage2), then compile it again with stage2 (stage3), and require
stage1 == stage2 == stage3 byte for byte.  Takes about two self-compile times.

.PARAMETER Regression
Also run the existing scripts/test-jadeer-cli.ps1 and
scripts/test-jadeer-project-commands.ps1 against the candidate jadeer.exe.

.PARAMETER SkipPerf
Skip the U-17 timing comparison (sizes and hashes are still reported).
#>
param(
    [string]$Jadeer = '',
    [string]$Vm = '',
    [string]$Stage1 = '',
    [string]$JbcTool = '',
    [string]$OldVm = '',
    [switch]$Keep,
    [string]$WorkRoot = '',
    [switch]$SelfCompile,
    [switch]$Regression,
    [switch]$SkipPerf
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0
$script:Utf8NoBom = New-Object System.Text.UTF8Encoding($false)
$script:Repo = Split-Path -Parent $PSScriptRoot

function Get-Sha256File {
    param([string]$Path)
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try {
        $fs = [System.IO.File]::OpenRead($Path)
        try { $hash = $sha.ComputeHash($fs) } finally { $fs.Dispose() }
    } finally { $sha.Dispose() }
    return ([System.BitConverter]::ToString($hash)).Replace('-', '').ToLowerInvariant()
}

# ---------------------------------------------------------------------------
# Candidate discovery
# ---------------------------------------------------------------------------
function Resolve-ExistingFile {
    param([string]$Path)
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { return $null }
    return (Resolve-Path -LiteralPath $Path).Path
}

if (-not $Jadeer) {
    foreach ($c in @(
            (Join-Path $script:Repo 'runtime-native\out\build\x64-Debug\jadeer.exe'),
            (Join-Path $script:Repo 'build\Release\jadeer.exe'),
            (Join-Path $script:Repo 'runtime-native\build\Release\jadeer.exe'))) {
        if (Test-Path -LiteralPath $c -PathType Leaf) { $Jadeer = $c; break }
    }
}
$jadeerFull = Resolve-ExistingFile $Jadeer
if ($null -eq $jadeerFull) {
    Write-Host 'test-jadeer-unicode-resource: jadeer.exe not found (build the jadeer target first or pass -Jadeer)' -ForegroundColor Red
    exit 2
}
$script:JadeerPath = $jadeerFull
$candDir = Split-Path -Parent $script:JadeerPath

if (-not $Vm) { $Vm = Join-Path $candDir 'jadeer-vm.exe' }
$vmFull = Resolve-ExistingFile $Vm
if ($null -eq $vmFull) {
    Write-Host ("test-jadeer-unicode-resource: jadeer-vm.exe not found next to jadeer.exe or at: " + $Vm) -ForegroundColor Red
    exit 2
}
$script:VmPath = $vmFull

if (-not $Stage1) {
    $sc = Join-Path $candDir 'stage1.jbc'
    if (Test-Path -LiteralPath $sc -PathType Leaf) {
        $Stage1 = $sc
    } else {
        $Stage1 = Join-Path $script:Repo 'build\selfhost\stage1.jbc'
    }
}
$stage1Full = Resolve-ExistingFile $Stage1
if ($null -eq $stage1Full) {
    Write-Host ("test-jadeer-unicode-resource: stage1.jbc not found: " + $Stage1) -ForegroundColor Red
    exit 2
}
$script:Stage1Path = $stage1Full

if (-not $JbcTool) {
    $jc = Join-Path $candDir 'jadeer-jbc.exe'
    if (Test-Path -LiteralPath $jc -PathType Leaf) {
        $JbcTool = $jc
    } else {
        $JbcTool = Join-Path $script:Repo 'build\Release\jadeer-jbc.exe'
    }
}
$jbcFull = Resolve-ExistingFile $JbcTool
if ($null -eq $jbcFull) {
    Write-Host ("test-jadeer-unicode-resource: jadeer-jbc.exe not found: " + $JbcTool) -ForegroundColor Red
    exit 2
}
$script:JbcPath = $jbcFull

$script:OldVmPath = $null
if ($OldVm) {
    $oldFull = Resolve-ExistingFile $OldVm
    if ($null -eq $oldFull) {
        Write-Host ("test-jadeer-unicode-resource: -OldVm not found: " + $OldVm) -ForegroundColor Red
        exit 2
    }
    $script:OldVmPath = $oldFull
} else {
    $maybeOld = Join-Path $script:Repo 'build\Release\jadeer-vm.exe'
    if (Test-Path -LiteralPath $maybeOld -PathType Leaf) {
        $maybeOld = (Resolve-Path -LiteralPath $maybeOld).Path
        $hOld = Get-Sha256File $maybeOld
        $hNew = Get-Sha256File $script:VmPath
        if ($hOld -ne $hNew) { $script:OldVmPath = $maybeOld }
    }
}

# ---------------------------------------------------------------------------
# Scratch directory (outside the repository, no compiler/src in its ancestors)
# ---------------------------------------------------------------------------
if ($WorkRoot) {
    if (-not (Test-Path -LiteralPath $WorkRoot)) { [void](New-Item -ItemType Directory -Path $WorkRoot -Force) }
    if (-not (Test-Path -LiteralPath $WorkRoot -PathType Container)) {
        Write-Host ("test-jadeer-unicode-resource: -WorkRoot is not a directory: " + $WorkRoot) -ForegroundColor Red
        exit 2
    }
    $baseWork = (Resolve-Path -LiteralPath $WorkRoot).Path.TrimEnd('\')
    $script:Work = Join-Path $baseWork ('jadeer-unicode-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
} else {
    $script:Work = Join-Path $env:TEMP ('jadeer-unicode-resource-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
}
try {
    [void](New-Item -ItemType Directory -Path $script:Work -Force)
    $script:Work = (Resolve-Path -LiteralPath $script:Work).Path.TrimEnd('\')
} catch {
    Write-Host ("test-jadeer-unicode-resource: cannot create scratch directory: " + $_) -ForegroundColor Red
    exit 2
}

function Test-SourceRootInAncestors {
    param([string]$Dir)
    $d = $Dir
    while ($d) {
        $probe = Join-Path $d 'compiler\src\lexer\unicode_scalars.txt'
        if (Test-Path -LiteralPath $probe -PathType Leaf) { return $true }
        $parent = Split-Path -Parent $d
        if (-not $parent -or $parent -eq $d) { break }
        $d = $parent
    }
    return $false
}

if (Test-SourceRootInAncestors $script:Work) {
    Write-Host ("test-jadeer-unicode-resource: scratch directory has a source root among its ancestors (choose another -WorkRoot): " + $script:Work) -ForegroundColor Red
    try { Remove-Item -LiteralPath $script:Work -Recurse -Force } catch { }
    exit 2
}

$script:Iso = Join-Path $script:Work 'iso'
$script:Src = Join-Path $script:Work 'scratch'
$script:Else = Join-Path $script:Work 'elsewhere'
$script:WorkDir = Join-Path $script:Work 'work'
foreach ($d in @($script:Iso, $script:Src, $script:Else, $script:WorkDir)) {
    [void](New-Item -ItemType Directory -Path $d -Force)
}

# ---------------------------------------------------------------------------
# Counters and assertion helpers
# ---------------------------------------------------------------------------
$script:Pass = 0
$script:Fail = 0
$script:Skip = 0

function Write-Visible {
    param([string]$Text)
    if ($null -eq $Text) { return '<null>' }
    return $Text.Replace("`r", '\r').Replace("`n", '\n')
}

function Assert {
    param([bool]$Condition, [string]$Message)
    if ($Condition) { $script:Pass++ }
    else {
        $script:Fail++
        Write-Host ("    FAIL: " + $Message) -ForegroundColor Red
    }
}

function Skip-Case {
    param([string]$Reason)
    $script:Skip++
    Write-Host ("    SKIP: " + $Reason) -ForegroundColor Yellow
}

function Section {
    param([string]$Name, [scriptblock]$Body)
    $beforeFail = $script:Fail
    $beforeSkip = $script:Skip
    try { & $Body }
    catch {
        $script:Fail++
        Write-Host ("    EXCEPTION: " + $_) -ForegroundColor Red
    }
    if ($script:Fail -ne $beforeFail) { Write-Host ("[FAIL] " + $Name) -ForegroundColor Red }
    elseif ($script:Skip -ne $beforeSkip) { Write-Host ("[SKIP] " + $Name) -ForegroundColor Yellow }
    else { Write-Host ("[PASS] " + $Name) -ForegroundColor Green }
}

function Get-Utf8Bytes {
    param([string]$Text)
    return $script:Utf8NoBom.GetBytes($Text)
}

function Get-Sha256Hex {
    param([byte[]]$Bytes)
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try { $hash = $sha.ComputeHash($Bytes) } finally { $sha.Dispose() }
    return ([System.BitConverter]::ToString($hash)).Replace('-', '').ToLowerInvariant()
}

function Test-BytesEqual {
    param([byte[]]$A, [byte[]]$B)
    if ($null -eq $A -or $null -eq $B) { return $false }
    if ($A.Length -ne $B.Length) { return $false }
    for ($i = 0; $i -lt $A.Length; $i++) {
        if ($A[$i] -ne $B[$i]) { return $false }
    }
    return $true
}

function Assert-OutBytes {
    param($Result, [byte[]]$Expected, [string]$Label)
    if (Test-BytesEqual $Result.Out $Expected) { Assert $true $Label; return }
    Assert $false ($Label + ': stdout bytes differ; expected len=' + $Expected.Length + ' got len=' + $Result.Out.Length + ' [' + (Write-Visible $Result.OutText) + ']')
}

function Assert-OutText {
    param($Result, [string]$ExpectedText, [string]$Label)
    Assert-OutBytes $Result (Get-Utf8Bytes $ExpectedText) $Label
}

function Assert-Exit {
    param($Result, [int]$Code, [string]$Label)
    Assert ($Result.ExitCode -eq $Code) ($Label + ': exit code ' + $Code + ' expected, got ' + $Result.ExitCode + ' (stderr: ' + (Write-Visible $Result.ErrText) + ')')
}

function Assert-OutEmpty {
    param($Result, [string]$Label)
    Assert ($Result.Out.Length -eq 0) ($Label + ': stdout must be empty, got ' + $Result.Out.Length + ' bytes [' + (Write-Visible $Result.OutText) + ']')
}

function Assert-ErrEmpty {
    param($Result, [string]$Label)
    Assert ($Result.Err.Length -eq 0) ($Label + ': stderr must be empty, got ' + $Result.Err.Length + ' bytes [' + (Write-Visible $Result.ErrText) + ']')
}

function Assert-Contains {
    param([string]$Haystack, [string]$Needle, [string]$Label)
    $ok = ($null -ne $Haystack) -and ($Haystack.IndexOf($Needle, [System.StringComparison]::Ordinal) -ge 0)
    Assert $ok ($Label + ': expected substring [' + $Needle + '] in [' + (Write-Visible $Haystack) + ']')
}

function Assert-File {
    param([string]$Path, [string]$Label)
    Assert (Test-Path -LiteralPath $Path -PathType Leaf) ($Label + ': expected file ' + $Path)
}

function Assert-NoFile {
    param([string]$Path, [string]$Label)
    Assert (-not (Test-Path -LiteralPath $Path)) ($Label + ': file must not exist: ' + $Path)
}

# ---------------------------------------------------------------------------
# Process harness (raw byte capture; JADEER_* removed unless the test sets it)
# ---------------------------------------------------------------------------
function Quote-WinArg {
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

function Invoke-Process {
    param(
        [Parameter(Mandatory = $true)][string]$Exe,
        [string[]]$Arguments = @(),
        [string]$Cwd = $script:Work,
        [hashtable]$Env = @{},
        [switch]$ClearJadeerEnv
    )
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $Exe
    $quoted = @()
    foreach ($a in $Arguments) { $quoted += (Quote-WinArg ([string]$a)) }
    $psi.Arguments = ($quoted -join ' ')
    $psi.WorkingDirectory = $Cwd
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.RedirectStandardInput = $true
    $psi.UseShellExecute = $false
    if ($ClearJadeerEnv) {
        $names = @($psi.EnvironmentVariables.Keys | Where-Object { $_ -like 'JADEER_*' })
        foreach ($k in $names) { $psi.EnvironmentVariables.Remove($k) }
    }
    foreach ($k in $Env.Keys) {
        if ($null -eq $Env[$k]) { $psi.EnvironmentVariables.Remove([string]$k) }
        else { $psi.EnvironmentVariables[$k] = [string]$Env[$k] }
    }
    $outMs = New-Object System.IO.MemoryStream
    $errMs = New-Object System.IO.MemoryStream
    $p = [System.Diagnostics.Process]::Start($psi)
    try {
        $p.StandardInput.Close()
        $outTask = $p.StandardOutput.BaseStream.CopyToAsync($outMs)
        $errTask = $p.StandardError.BaseStream.CopyToAsync($errMs)
        $p.WaitForExit()
        [void]$outTask.Wait()
        [void]$errTask.Wait()
        $exitCode = $p.ExitCode
    } finally {
        $p.Dispose()
    }
    $outBytes = $outMs.ToArray()
    $errBytes = $errMs.ToArray()
    $outMs.Dispose()
    $errMs.Dispose()
    return [pscustomobject]@{
        ExitCode = $exitCode
        Out = $outBytes
        Err = $errBytes
        OutText = $script:Utf8NoBom.GetString($outBytes)
        ErrText = $script:Utf8NoBom.GetString($errBytes)
    }
}

function Invoke-Jadeer {
    param([string[]]$Arguments = @(), [string]$Cwd = $script:Work, [hashtable]$Env = @{})
    return (Invoke-Process -Exe $script:JadeerPath -Arguments $Arguments -Cwd $Cwd -Env $Env -ClearJadeerEnv)
}

function Invoke-Vm {
    param([string[]]$Arguments = @(), [string]$Cwd = $script:Work, [hashtable]$Env = @{})
    return (Invoke-Process -Exe $script:VmPath -Arguments $Arguments -Cwd $Cwd -Env $Env -ClearJadeerEnv)
}

function Invoke-Jbc {
    param([string[]]$Arguments = @(), [string]$Cwd = $script:Work)
    return (Invoke-Process -Exe $script:JbcPath -Arguments $Arguments -Cwd $Cwd -ClearJadeerEnv)
}

# ---------------------------------------------------------------------------
# Filesystem helpers
# ---------------------------------------------------------------------------
function New-Dir {
    param([string]$Path)
    if (-not (Test-Path -LiteralPath $Path)) { [void](New-Item -ItemType Directory -Path $Path -Force) }
}

function Write-BytesFile {
    param([string]$Path, [byte[]]$Bytes)
    $dir = Split-Path -Parent $Path
    if ($dir -and -not (Test-Path -LiteralPath $dir)) { New-Dir $dir }
    [System.IO.File]::WriteAllBytes($Path, $Bytes)
}

function Write-TextFile {
    param([string]$Path, [string]$Text)
    Write-BytesFile $Path (Get-Utf8Bytes $Text)
}

function Get-Entries {
    param([string]$Dir)
    return @(Get-ChildItem -LiteralPath $Dir -Force | ForEach-Object { $_.Name } | Sort-Object)
}

function Assert-Entries {
    param([string]$Dir, [string[]]$Expected, [string]$Label)
    $actual = @(Get-Entries $Dir)
    $exp = @($Expected | Sort-Object)
    Assert (($actual -join '|') -ceq ($exp -join '|')) ($Label + ': entries expected [' + ($exp -join ',') + '] got [' + ($actual -join ',') + ']')
}

# Recursive snapshot: one line per descendant, 'D|relative' or
# 'F|relative|length|sha256'.  Sorted, so two snapshots compare with -ceq.
function Get-TreeSnapshot {
    param([string]$Dir)
    $root = (Resolve-Path -LiteralPath $Dir).Path
    if ($root.Length -gt 1 -and $root.EndsWith('\')) { $root = $root.TrimEnd('\') }
    $lines = New-Object System.Collections.ArrayList
    $items = @(Get-ChildItem -LiteralPath $root -Recurse -Force | Sort-Object FullName)
    foreach ($it in $items) {
        $rel = $it.FullName.Substring($root.Length + 1)
        if ($it.PSIsContainer) {
            [void]$lines.Add('D|' + $rel)
        } else {
            $bytes = [System.IO.File]::ReadAllBytes($it.FullName)
            [void]$lines.Add('F|' + $rel + '|' + $bytes.Length + '|' + (Get-Sha256Hex $bytes))
        }
    }
    return @($lines | Sort-Object)
}

function Assert-SameSnapshot {
    param([string[]]$Before, [string]$Dir, [string]$Label)
    $after = @(Get-TreeSnapshot $Dir)
    $b = @($Before)
    if (($b -join "`n") -ceq ($after -join "`n")) { Assert $true ($Label + ': recursive snapshot unchanged') }
    else { Assert $false ($Label + ': recursive snapshot changed; before=[' + ($b -join ' ; ') + '] after=[' + ($after -join ' ; ') + ']') }
}

# ---------------------------------------------------------------------------
# Build the isolated three-file toolchain
# ---------------------------------------------------------------------------
Copy-Item -LiteralPath $script:JadeerPath -Destination (Join-Path $script:Iso 'jadeer.exe')
Copy-Item -LiteralPath $script:VmPath -Destination (Join-Path $script:Iso 'jadeer-vm.exe')
Copy-Item -LiteralPath $script:Stage1Path -Destination (Join-Path $script:Iso 'stage1.jbc')
$script:IsoJadeer = Join-Path $script:Iso 'jadeer.exe'
$script:IsoVm = Join-Path $script:Iso 'jadeer-vm.exe'
$script:IsoStage1 = Join-Path $script:Iso 'stage1.jbc'

Write-Host ("jadeer  : " + $script:JadeerPath)
Write-Host ("jadeer-vm: " + $script:VmPath)
Write-Host ("stage1  : " + $script:Stage1Path + "  sha256=" + (Get-Sha256File $script:Stage1Path) + "  bytes=" + (Get-Item -LiteralPath $script:Stage1Path).Length)
Write-Host ("jadeer-jbc: " + $script:JbcPath)
if ($null -ne $script:OldVmPath) { Write-Host ("old vm  : " + $script:OldVmPath) }
Write-Host ("scratch : " + $script:Work)
Write-Host ''

$script:Stage1Sha = '52d22269189ed492eb3971635353ed4a2598ebd9a71f10fe1e682661f52ed1d9'
$you = [string][char]0x4F60
$emoji = [char]::ConvertFromUtf32(0x1F600)

# ===========================================================================
# U-01 .. U-09, U-12, U-13, U-14: the core resource matrix
# ===========================================================================

Section 'U-00 preflight: iso holds only the three files, no source root among its ancestors' {
    Assert-Entries $script:Iso @('jadeer.exe', 'jadeer-vm.exe', 'stage1.jbc') 'iso directory'
    Assert (-not (Test-SourceRootInAncestors $script:Iso)) 'no compiler/src/lexer/unicode_scalars.txt in iso or its ancestors'
    Assert (-not (Test-Path -LiteralPath (Join-Path $script:Iso 'compiler'))) 'iso has no compiler directory'
    $isoSnap = @(Get-TreeSnapshot $script:Iso)
    $script:IsoSnapBefore = $isoSnap
}

# Shared fixtures under scratch (never inside iso).
$script:UniSrc = Join-Path $script:Src 'uni.jde'
Write-TextFile $script:UniSrc ("func main() -> void:`n    print(`"hi \u4F60`")`n")

Section 'U-01 isolated check/run of a source with a \u escape (cwd = iso)' {
    $r = Invoke-Jadeer -Arguments @('check', $script:UniSrc) -Cwd $script:Iso
    Assert-Exit $r 0 'U-01 check'
    Assert-OutText $r ("jadeer: check ok: " + $script:UniSrc + "`n") 'U-01 check'
    Assert-ErrEmpty $r 'U-01 check'

    $r = Invoke-Jadeer -Arguments @('run', $script:UniSrc) -Cwd $script:Iso
    Assert-Exit $r 0 'U-01 run'
    Assert-OutBytes $r (Get-Utf8Bytes ('hi ' + $you + "`n")) 'U-01 run'
    Assert-ErrEmpty $r 'U-01 run'

    Assert (-not (Test-Path -LiteralPath (Join-Path $script:Iso 'compiler'))) 'U-01 did not create compiler/ under iso'
    Assert (-not (Test-Path -LiteralPath (Join-Path $script:Src 'compiler'))) 'U-01 did not create compiler/ under scratch'
    Assert-Entries $script:Iso @('jadeer.exe', 'jadeer-vm.exe', 'stage1.jbc') 'U-01 iso entries unchanged'
}

Section 'U-02 arbitrary cwd = elsewhere: check/run/build by absolute path and run the built image' {
    $r = Invoke-Jadeer -Arguments @('check', $script:UniSrc) -Cwd $script:Else
    Assert-Exit $r 0 'U-02 check'
    Assert-OutText $r ("jadeer: check ok: " + $script:UniSrc + "`n") 'U-02 check'
    Assert-ErrEmpty $r 'U-02 check'

    $r = Invoke-Jadeer -Arguments @('run', $script:UniSrc) -Cwd $script:Else
    Assert-Exit $r 0 'U-02 run'
    Assert-OutBytes $r (Get-Utf8Bytes ('hi ' + $you + "`n")) 'U-02 run'
    Assert-ErrEmpty $r 'U-02 run'

    $outJbc = Join-Path $script:Src 'u02_out.jbc'
    Remove-Item -LiteralPath $outJbc -ErrorAction SilentlyContinue
    $r = Invoke-Jadeer -Arguments @('build', $script:UniSrc, '-o', $outJbc) -Cwd $script:Else
    Assert-Exit $r 0 'U-02 build'
    Assert-OutText $r ("jadeer: built " + $outJbc + "`n") 'U-02 build'
    Assert-ErrEmpty $r 'U-02 build'
    Assert-File $outJbc 'U-02 build output'

    $r = Invoke-Vm -Arguments @($outJbc) -Cwd $script:Else
    Assert-Exit $r 0 'U-02 run built image with jadeer-vm'
    Assert-OutBytes $r (Get-Utf8Bytes ('hi ' + $you + "`n")) 'U-02 run built image'
    Assert-ErrEmpty $r 'U-02 run built image'
}

Section 'U-03 three-file toolchain: jadeer new demo, jadeer run, jadeer init' {
    $demo = Join-Path $script:WorkDir 'demo'
    $r = Invoke-Jadeer -Arguments @('new', 'demo') -Cwd $script:WorkDir
    Assert-Exit $r 0 'U-03 new demo'
    Assert-OutText $r ("jadeer: created project: demo`n`nNext steps:`n  cd `"demo`"`n  jadeer run main.jde`n") 'U-03 new demo'
    Assert-ErrEmpty $r 'U-03 new demo'
    Assert-Entries $demo @('main.jde') 'U-03 demo holds only main.jde'

    $r = Invoke-Jadeer -Arguments @('run', 'main.jde') -Cwd $demo
    Assert-Exit $r 0 'U-03 run demo/main.jde'
    Assert-OutText $r "Hello, Jadeer!`n" 'U-03 run demo/main.jde'
    Assert-ErrEmpty $r 'U-03 run demo/main.jde'

    $emptyDir = Join-Path $script:WorkDir 'existing-empty-dir'
    New-Dir $emptyDir
    $r = Invoke-Jadeer -Arguments @('init', 'existing-empty-dir') -Cwd $script:WorkDir
    Assert-Exit $r 0 'U-03 init existing-empty-dir'
    Assert-OutText $r ("jadeer: initialized project: existing-empty-dir`n`nNext steps:`n  cd `"existing-empty-dir`"`n  jadeer run main.jde`n") 'U-03 init existing-empty-dir'
    Assert-ErrEmpty $r 'U-03 init existing-empty-dir'
    Assert-Entries $emptyDir @('main.jde') 'U-03 existing-empty-dir holds only main.jde'

    $r = Invoke-Jadeer -Arguments @('run', 'main.jde') -Cwd $emptyDir
    Assert-Exit $r 0 'U-03 run initialized project'
    Assert-OutText $r "Hello, Jadeer!`n" 'U-03 run initialized project'
    Assert-ErrEmpty $r 'U-03 run initialized project'
}

Section 'U-04 multi-module project (--sema-root) with a \u escape in a dependency' {
    $proj = Join-Path $script:Src 'u04proj'
    New-Dir (Join-Path $proj 'app')
    New-Dir (Join-Path $proj 'lib')
    $main = Join-Path $proj 'app\main.jde'
    $util = Join-Path $proj 'lib\util.jde'
    Write-TextFile $main (@(
        'from lib.util import greeting',
        '',
        'func main() -> void:',
        '    print(greeting())',
        ''
    ) -join "`n")
    Write-TextFile $util (@(
        'func greeting() -> String:',
        '    return "hi \u4F60"',
        ''
    ) -join "`n")

    $r = Invoke-Jadeer -Arguments @('run', $main, '--sema-root', $proj) -Cwd $script:Iso
    Assert-Exit $r 0 'U-04 project run'
    Assert-OutBytes $r (Get-Utf8Bytes ('hi ' + $you + "`n")) 'U-04 project run'
    Assert-ErrEmpty $r 'U-04 project run'

    $r = Invoke-Jadeer -Arguments @('check', $main, '--sema-root', $proj) -Cwd $script:Iso
    Assert-Exit $r 0 'U-04 project check'
    Assert-ErrEmpty $r 'U-04 project check'
}

Section 'U-05 direct jadeer-vm invocation from cwd = iso (no compiler/src needed)' {
    $outJbc = Join-Path $script:Src 'u05_out.jbc'
    $diag = Join-Path $script:Src 'u05_diag.json'
    Remove-Item -LiteralPath $outJbc -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath $diag -ErrorAction SilentlyContinue
    $vmArgs = @($script:IsoStage1, '--entry', 'main', '--max-steps', 'unlimited', '--max-depth', 'unlimited',
        '--max-stack-slots', 'unlimited', '--', $script:UniSrc, '--emit-jbc', $outJbc, '--diagnostics-json', $diag)
    $r = Invoke-Vm -Arguments $vmArgs -Cwd $script:Iso
    Assert-Exit $r 0 'U-05 direct VM compile'
    Assert-ErrEmpty $r 'U-05 direct VM compile'
    Assert-Contains $r.OutText 'JBC: wrote' 'U-05 direct VM compile stdout'
    Assert-File $outJbc 'U-05 emitted image'
    Assert-File $diag 'U-05 diagnostics json'

    $r = Invoke-Vm -Arguments @($outJbc) -Cwd $script:Iso
    Assert-Exit $r 0 'U-05 run emitted image'
    Assert-OutBytes $r (Get-Utf8Bytes ('hi ' + $you + "`n")) 'U-05 run emitted image'
    Assert-ErrEmpty $r 'U-05 run emitted image'
}

Section 'U-06 real file takes precedence over the synthesized table' {
    # (a) full real copy of the repository table in cwd.
    $repoTable = Join-Path $script:Repo 'compiler\src\lexer\unicode_scalars.txt'
    if (Test-Path -LiteralPath $repoTable -PathType Leaf) {
        $a = Join-Path $script:Src 'u06a'
        New-Dir (Join-Path $a 'compiler\src\lexer')
        Copy-Item -LiteralPath $repoTable -Destination (Join-Path $a 'compiler\src\lexer\unicode_scalars.txt') -Force
        $outA = Join-Path $script:Src 'u06a.jbc'
        Remove-Item -LiteralPath $outA -ErrorAction SilentlyContinue
        $r = Invoke-Vm -Arguments @($script:IsoStage1, '--entry', 'main', '--max-steps', 'unlimited', '--max-depth', 'unlimited',
            '--max-stack-slots', 'unlimited', '--', $script:UniSrc, '--emit-jbc', $outA, '--diagnostics-json', (Join-Path $script:Src 'u06a.json')) -Cwd $a
        Assert-Exit $r 0 'U-06a direct VM with the real full table'
        Assert-ErrEmpty $r 'U-06a direct VM with the real full table'
        Assert-File $outA 'U-06a emitted image'
        $rr = Invoke-Vm -Arguments @($outA) -Cwd $a
        Assert-Exit $rr 0 'U-06a run'
        Assert-OutBytes $rr (Get-Utf8Bytes ('hi ' + $you + "`n")) 'U-06a run'
        Assert-ErrEmpty $rr 'U-06a run'
    } else {
        Assert $false ('U-06a: repository table missing: ' + $repoTable)
    }

    # (b) a real file whose content is the single byte X must be used verbatim.
    $b = Join-Path $script:Src 'u06b'
    New-Dir $b
    Write-BytesFile (Join-Path $b 'compiler\src\lexer\unicode_scalars.txt') ([byte[]]@(0x58))
    $outB = Join-Path $script:Src 'u06b.jbc'
    Remove-Item -LiteralPath $outB -ErrorAction SilentlyContinue
    $r = Invoke-Vm -Arguments @($script:IsoStage1, '--entry', 'main', '--max-steps', 'unlimited', '--max-depth', 'unlimited',
        '--max-stack-slots', 'unlimited', '--', $script:UniSrc, '--emit-jbc', $outB, '--diagnostics-json', (Join-Path $script:Src 'u06b.json')) -Cwd $b
    Assert-Exit $r 0 'U-06b direct VM with real file X (real file wins, compile still succeeds)'
    Assert-ErrEmpty $r 'U-06b direct VM with real file X'
    Assert-File $outB 'U-06b emitted image'
    $rr = Invoke-Vm -Arguments @($outB) -Cwd $b
    Assert-Exit $rr 0 'U-06b run'
    Assert-OutBytes $rr (Get-Utf8Bytes ("hi `n")) 'U-06b run prints hi + empty scalar (proves the real X file was used)'
    Assert-ErrEmpty $rr 'U-06b run'
}

Section 'U-07 a directory at the real path is an error, never the synthesized table' {
    $d = Join-Path $script:Src 'u07'
    New-Dir (Join-Path $d 'compiler\src\lexer\unicode_scalars.txt')
    $outD = Join-Path $script:Src 'u07.jbc'
    Remove-Item -LiteralPath $outD -ErrorAction SilentlyContinue
    $r = Invoke-Vm -Arguments @($script:IsoStage1, '--entry', 'main', '--max-steps', 'unlimited', '--max-depth', 'unlimited',
        '--max-stack-slots', 'unlimited', '--', $script:UniSrc, '--emit-jbc', $outD, '--diagnostics-json', (Join-Path $script:Src 'u07.json')) -Cwd $d
    Assert ($r.ExitCode -ne 0) ('U-07 compile must fail when the real path is a directory, got exit ' + $r.ExitCode)
    Assert ($r.Err.Length -gt 0) 'U-07 stderr non-empty'
    Assert-NoFile $outD 'U-07 no image on failure'
}

Section 'U-08 program-level read_text of the virtual resource: length + FNV-1a 64' {
    $src = Join-Path $script:Src 'readtable.jde'
    Write-TextFile $src (@(
            'from std.fs import read_text',
            'from std.text import utf8_bytes',
            'from std.bytes import fnv1a64',
            '',
            'func main() -> void:',
            '    var s: String = read_text("compiler/src/lexer/unicode_scalars.txt")',
            '    print(len(s))',
            '    print(fnv1a64(utf8_bytes(s)))',
            ''
        ) -join "`n")
    $r = Invoke-Jadeer -Arguments @('run', $src) -Cwd $script:Iso
    Assert-Exit $r 0 'U-08 run readtable program'
    Assert-OutText $r "1112064`n10771696169951171557`n" 'U-08 run readtable program'
    Assert-ErrEmpty $r 'U-08 run readtable program'
}

Section 'U-09 \u / \U / \x / \u0000 string escapes compile and run with no source root' {
    $src = Join-Path $script:Src 'escapes.jde'
    Write-TextFile $src (@(
            'func main() -> void:',
            '    print("\u0041")',
            '    print("\u4F60")',
            '    print("\U0001F600")',
            '    print(len("\u0000"))',
            '    print("\x41")',
            ''
        ) -join "`n")
    $want = 'A' + "`n" + $you + "`n" + $emoji + "`n" + '1' + "`n" + 'A' + "`n"
    $r = Invoke-Jadeer -Arguments @('run', $src) -Cwd $script:Iso
    Assert-Exit $r 0 'U-09 run escapes'
    Assert-OutBytes $r (Get-Utf8Bytes $want) 'U-09 run escapes output'
    Assert-ErrEmpty $r 'U-09 run escapes'
}

Section 'U-10 legacy layout still works: JADEER_SOURCE_ROOT points at the repository' {
    $envLegacy = @{ JADEER_SOURCE_ROOT = $script:Repo }
    $r = Invoke-Jadeer -Arguments @('check', $script:UniSrc) -Cwd $script:Else -Env $envLegacy
    Assert-Exit $r 0 'U-10 check with explicit JADEER_SOURCE_ROOT'
    Assert-OutText $r ("jadeer: check ok: " + $script:UniSrc + "`n") 'U-10 check with explicit JADEER_SOURCE_ROOT'
    Assert-ErrEmpty $r 'U-10 check with explicit JADEER_SOURCE_ROOT'

    $r = Invoke-Jadeer -Arguments @('run', $script:UniSrc) -Cwd $script:Else -Env $envLegacy
    Assert-Exit $r 0 'U-10 run with explicit JADEER_SOURCE_ROOT'
    Assert-OutBytes $r (Get-Utf8Bytes ('hi ' + $you + "`n")) 'U-10 run with explicit JADEER_SOURCE_ROOT'
    Assert-ErrEmpty $r 'U-10 run with explicit JADEER_SOURCE_ROOT'
}

Section 'U-11 new jadeer.exe + OLD jadeer-vm.exe without source root fails explicitly (conditional)' {
    if ($null -eq $script:OldVmPath) {
        Skip-Case 'no pre-t4 jadeer-vm.exe available (pass -OldVm <old-vm.exe> to run this check)'
    } else {
        $oldDir = Join-Path $script:Work 'oldvm'
        New-Dir $oldDir
        $envOld = @{ JADEER_VM = $script:OldVmPath }
        $outJbc = Join-Path $script:Src 'u11_out.jbc'
        $diag = Join-Path $script:Src 'u11_diag.json'
        Remove-Item -LiteralPath $outJbc -ErrorAction SilentlyContinue
        Remove-Item -LiteralPath $diag -ErrorAction SilentlyContinue
        # Use the isolated jadeer.exe: the build-tree jadeer.exe would still
        # find the repository's source root among its own ancestors.
        $r = Invoke-Process -Exe $script:IsoJadeer -Arguments @('check', $script:UniSrc, '--diagnostics-json', $diag) -Cwd $script:Else -Env $envOld -ClearJadeerEnv
        Assert-Exit $r 3 'U-11 new jadeer + old VM without source root exits 3'
        Assert-OutEmpty $r 'U-11 new jadeer + old VM without source root'
        Assert ($r.ErrText.StartsWith('jadeer: error: ', [System.StringComparison]::Ordinal)) 'U-11 stderr starts with jadeer: error: '
        Assert-Contains $r.ErrText 'compiler failed' 'U-11 stderr mentions the compiler failure'
        Assert-NoFile $diag 'U-11 no diagnostics json on failure'

        # With a valid source root the old VM still works (old pairing behaviour).
        $envOldRoot = @{ JADEER_VM = $script:OldVmPath; JADEER_SOURCE_ROOT = $script:Repo }
        $r = Invoke-Process -Exe $script:IsoJadeer -Arguments @('run', $script:UniSrc) -Cwd $script:Else -Env $envOldRoot -ClearJadeerEnv
        Assert-Exit $r 0 'U-11 new jadeer + old VM + valid source root succeeds'
        Assert-OutBytes $r (Get-Utf8Bytes ('hi ' + $you + "`n")) 'U-11 new jadeer + old VM + valid source root'
        Assert-ErrEmpty $r 'U-11 new jadeer + old VM + valid source root'
    }
}

Section 'U-12 explicit invalid configuration still fails cleanly (env validation unchanged)' {
    $diag = Join-Path $script:Src 'u12_diag.json'
    Remove-Item -LiteralPath $diag -ErrorAction SilentlyContinue
    $badRoot = Join-Path $script:Work 'no-such-source-root'
    $r = Invoke-Jadeer -Arguments @('check', $script:UniSrc, '--diagnostics-json', $diag) -Cwd $script:Else -Env @{ JADEER_SOURCE_ROOT = $badRoot }
    Assert-Exit $r 3 'U-12 invalid JADEER_SOURCE_ROOT'
    Assert-OutEmpty $r 'U-12 invalid JADEER_SOURCE_ROOT'
    Assert-Contains $r.ErrText 'jadeer: error: ' 'U-12 invalid JADEER_SOURCE_ROOT stderr prefix'
    Assert-Contains $r.ErrText 'JADEER_SOURCE_ROOT' 'U-12 invalid JADEER_SOURCE_ROOT names the variable'
    Assert-NoFile $diag 'U-12 invalid JADEER_SOURCE_ROOT does not write diagnostics json'

    $r = Invoke-Jadeer -Arguments @('check', $script:UniSrc) -Cwd $script:Else -Env @{ JADEER_STAGE1 = (Join-Path $script:Work 'no-stage1.jbc') }
    Assert-Exit $r 3 'U-12 missing JADEER_STAGE1 target'
    Assert-OutEmpty $r 'U-12 missing JADEER_STAGE1 target'
    Assert-Contains $r.ErrText 'jadeer: error: ' 'U-12 missing JADEER_STAGE1 stderr prefix'
    Assert-Contains $r.ErrText 'stage1.jbc' 'U-12 missing stage1 mentions stage1.jbc'
    Assert-Contains $r.ErrText 'JADEER_STAGE1' 'U-12 missing stage1 mentions JADEER_STAGE1'

    $r = Invoke-Jadeer -Arguments @('check', $script:UniSrc) -Cwd $script:Else -Env @{ JADEER_VM = (Join-Path $script:Work 'no-vm.exe') }
    Assert-Exit $r 3 'U-12 missing JADEER_VM target'
    Assert-OutEmpty $r 'U-12 missing JADEER_VM target'
    Assert-Contains $r.ErrText 'jadeer: error: ' 'U-12 missing JADEER_VM stderr prefix'
    Assert-Contains $r.ErrText 'JADEER_VM' 'U-12 missing VM mentions JADEER_VM'

    # An isolated jadeer.exe without stage1.jbc / jadeer-vm.exe.
    $lonely = Join-Path $script:Work 'lonely'
    New-Dir $lonely
    Copy-Item -LiteralPath $script:JadeerPath -Destination (Join-Path $lonely 'jadeer.exe')
    $r = Invoke-Process -Exe (Join-Path $lonely 'jadeer.exe') -Arguments @('check', $script:UniSrc) -Cwd $script:Else -ClearJadeerEnv
    Assert-Exit $r 3 'U-12 isolated jadeer.exe without toolchain'
    Assert-OutEmpty $r 'U-12 isolated jadeer.exe without toolchain'
    Assert-Contains $r.ErrText 'stage1.jbc' 'U-12 isolated jadeer.exe mentions stage1.jbc'
}

Section 'U-13 C-level tests: host builtin resource tests and no-source-root cwd integration' {
    $candDirPath = Split-Path -Parent $script:JadeerPath
    $hbi = Join-Path $candDirPath 'test_host_builtins.exe'
    if (Test-Path -LiteralPath $hbi -PathType Leaf) {
        $r = Invoke-Process -Exe $hbi -Cwd $candDirPath -ClearJadeerEnv
        Assert-Exit $r 0 'U-13 test_host_builtins'
        Assert-Contains $r.OutText 'all RN-J host builtin tests passed' 'U-13 test_host_builtins summary'
    } else {
        Skip-Case ('test_host_builtins.exe not built next to the candidate: ' + $hbi)
    }
    $integ = Join-Path $candDirPath 'test_jadeer_cli_integration.exe'
    $fake = Join-Path $candDirPath 'test_jadeer_fake_vm.exe'
    if ((Test-Path -LiteralPath $integ -PathType Leaf) -and (Test-Path -LiteralPath $fake -PathType Leaf)) {
        $r = Invoke-Process -Exe $integ -Arguments @($script:JadeerPath, $fake) -Cwd $candDirPath -ClearJadeerEnv
        Assert-Exit $r 0 'U-13 test_jadeer_cli_integration'
        Assert-Contains $r.OutText 'checks passed' 'U-13 test_jadeer_cli_integration summary'
    } else {
        Skip-Case ('test_jadeer_cli_integration.exe / test_jadeer_fake_vm.exe not built next to the candidate: ' + $candDirPath)
    }
}

Section 'U-14 jadeer-jbc validate of stage1 and old images; old fixture still builds' {
    $r = Invoke-Jbc -Arguments @('validate', $script:Stage1Path) -Cwd $script:Work
    Assert-Exit $r 0 'U-14 validate stage1.jbc'
    Assert-Contains $r.OutText 'valid ' 'U-14 validate stage1.jbc stdout'
    Assert-ErrEmpty $r 'U-14 validate stage1.jbc'

    $probeImage = Join-Path $script:Repo 'rnib_probe_file.jbc'
    if (Test-Path -LiteralPath $probeImage -PathType Leaf) {
        $r = Invoke-Jbc -Arguments @('validate', $probeImage) -Cwd $script:Work
        Assert-Exit $r 0 'U-14 validate old positive image rnib_probe_file.jbc'
        Assert-Contains $r.OutText 'valid ' 'U-14 validate old positive image stdout'
    } else {
        Skip-Case ('old positive image not found: ' + $probeImage)
    }

    $fixture = Join-Path $script:Repo 'compiler\fixtures\jbc_container_dict.jde'
    if (Test-Path -LiteralPath $fixture -PathType Leaf) {
        $outJbc = Join-Path $script:Src 'u14_fixture.jbc'
        Remove-Item -LiteralPath $outJbc -ErrorAction SilentlyContinue
        $r = Invoke-Jadeer -Arguments @('build', $fixture, '-o', $outJbc) -Cwd $script:Repo
        Assert-Exit $r 0 'U-14 build old fixture jbc_container_dict.jde'
        Assert-ErrEmpty $r 'U-14 build old fixture'
        Assert-File $outJbc 'U-14 fixture image'
        $r = Invoke-Jbc -Arguments @('validate', $outJbc) -Cwd $script:Work
        Assert-Exit $r 0 'U-14 validate built fixture image'
    } else {
        Assert $false ('U-14 fixture missing: ' + $fixture)
    }
}

Section 'U-17 sizes and the frozen stage1 hash (no .jbc or compiler/src change)' {
    $s1 = Get-Item -LiteralPath $script:Stage1Path
    $s1Sha = Get-Sha256File $script:Stage1Path
    Write-Host ("    stage1.jbc: bytes=" + $s1.Length + " sha256=" + $s1Sha)
    if ($s1Sha -eq $script:Stage1Sha) { Assert $true 'stage1.jbc matches the frozen pre-t4 SHA-256' }
    else { Write-Host ("    note: stage1.jbc differs from the t4 baseline " + $script:Stage1Sha + " (approved compiler change?)") }
    $vmItem = Get-Item -LiteralPath $script:VmPath
    $jItem = Get-Item -LiteralPath $script:JadeerPath
    Write-Host ("    candidate jadeer-vm.exe: bytes=" + $vmItem.Length + " sha256=" + (Get-Sha256File $script:VmPath))
    Write-Host ("    candidate jadeer.exe   : bytes=" + $jItem.Length + " sha256=" + (Get-Sha256File $script:JadeerPath))
    Write-Host ("    candidate jadeer-jbc.exe: bytes=" + (Get-Item -LiteralPath $script:JbcPath).Length)
    Assert ($vmItem.Length -gt 0 -and $jItem.Length -gt 0) 'candidate executables are non-empty'
}

Section 'U-01..U-05 left iso and scratch free of new compiler/ files' {
    Assert-SameSnapshot $script:IsoSnapBefore $script:Iso 'iso tree after all runs'
    Assert (-not (Test-Path -LiteralPath (Join-Path $script:Src 'compiler'))) 'scratch has no compiler/ directory'
    Assert (-not (Test-Path -LiteralPath (Join-Path $script:WorkDir 'compiler'))) 'work dir has no compiler/ directory'
    Assert (-not (Test-Path -LiteralPath (Join-Path $script:Else 'compiler'))) 'elsewhere has no compiler/ directory'
}

# ===========================================================================
# U-17 timing (median of 5 checks: fallback vs legacy real-file layout)
# ===========================================================================
if (-not $SkipPerf) {
    Section 'U-17 timing: 5x check uni.jde in iso (synthesized) vs legacy source root (real file)' {
        $isoTimes = @()
        $oldTimes = @()
        $sw = New-Object System.Diagnostics.Stopwatch
        $envLegacy = @{ JADEER_SOURCE_ROOT = $script:Repo }
        # t8: warm up BOTH paths before measuring and interleave/alternate the
        # order.  The original one-sided order measured a cold fallback path
        # against a warm real-file path and could exceed the 20 ms budget by
        # scheduler/file-cache noise alone (observed once: 76.4 vs 55.6 ms).
        # The contract threshold itself is unchanged.
        $rw = Invoke-Jadeer -Arguments @('check', $script:UniSrc) -Cwd $script:Iso
        Assert-Exit $rw 0 'U-17 iso warmup'
        Assert-ErrEmpty $rw 'U-17 iso warmup'
        $rw = Invoke-Jadeer -Arguments @('check', $script:UniSrc) -Cwd $script:Else -Env $envLegacy
        Assert-Exit $rw 0 'U-17 legacy warmup'
        Assert-ErrEmpty $rw 'U-17 legacy warmup'
        for ($i = 0; $i -lt 5; $i++) {
            if (($i % 2) -eq 0) {
                $sw.Restart()
                $r = Invoke-Jadeer -Arguments @('check', $script:UniSrc) -Cwd $script:Iso
                $sw.Stop()
                Assert-Exit $r 0 ('U-17 iso check run ' + ($i + 1))
                Assert-ErrEmpty $r ('U-17 iso check run ' + ($i + 1))
                $isoTimes += $sw.Elapsed.TotalMilliseconds

                $sw.Restart()
                $r = Invoke-Jadeer -Arguments @('check', $script:UniSrc) -Cwd $script:Else -Env $envLegacy
                $sw.Stop()
                Assert-Exit $r 0 ('U-17 legacy check run ' + ($i + 1))
                Assert-ErrEmpty $r ('U-17 legacy check run ' + ($i + 1))
                $oldTimes += $sw.Elapsed.TotalMilliseconds
            } else {
                $sw.Restart()
                $r = Invoke-Jadeer -Arguments @('check', $script:UniSrc) -Cwd $script:Else -Env $envLegacy
                $sw.Stop()
                Assert-Exit $r 0 ('U-17 legacy check run ' + ($i + 1))
                Assert-ErrEmpty $r ('U-17 legacy check run ' + ($i + 1))
                $oldTimes += $sw.Elapsed.TotalMilliseconds

                $sw.Restart()
                $r = Invoke-Jadeer -Arguments @('check', $script:UniSrc) -Cwd $script:Iso
                $sw.Stop()
                Assert-Exit $r 0 ('U-17 iso check run ' + ($i + 1))
                Assert-ErrEmpty $r ('U-17 iso check run ' + ($i + 1))
                $isoTimes += $sw.Elapsed.TotalMilliseconds
            }
        }
        $isoMed = ($isoTimes | Sort-Object)[2]
        $oldMed = ($oldTimes | Sort-Object)[2]
        Write-Host ("    iso (synthesized) check ms: " + (($isoTimes | ForEach-Object { '{0:N1}' -f $_ }) -join ', ') + "  median=" + ('{0:N1}' -f $isoMed))
        Write-Host ("    legacy (real file) check ms: " + (($oldTimes | ForEach-Object { '{0:N1}' -f $_ }) -join ', ') + "  median=" + ('{0:N1}' -f $oldMed))
        Assert ($isoMed -le ($oldMed + 20.0)) ('U-17 median fallback check (' + ('{0:N1}' -f $isoMed) + ' ms) <= legacy median + 20 ms (' + ('{0:N1}' -f ($oldMed + 20.0)) + ' ms)')
    }
}

# ===========================================================================
# U-16 self-compile (optional, expensive)
# ===========================================================================
if ($SelfCompile) {
    Section 'U-16 self-compile with the three-file toolchain: stage1 == stage2 == stage3' {
        $mainSrc = Join-Path $script:Repo 'compiler\src\main.jde'
        $semaRoot = Join-Path $script:Repo 'compiler\src'
        $stage2 = Join-Path $script:Src 'stage2.jbc'
        $stage3 = Join-Path $script:Src 'stage3.jbc'
        Remove-Item -LiteralPath $stage2 -ErrorAction SilentlyContinue
        Remove-Item -LiteralPath $stage3 -ErrorAction SilentlyContinue

        $sw = New-Object System.Diagnostics.Stopwatch
        $sw.Restart()
        $r = Invoke-Jadeer -Arguments @('build', $mainSrc, '--sema-root', $semaRoot, '-o', $stage2) -Cwd $script:Iso
        $sw.Stop()
        Write-Host ("    stage1 -> stage2 build: " + [int]$sw.Elapsed.TotalSeconds + " s, exit " + $r.ExitCode)
        Assert-Exit $r 0 'U-16 stage2 self-compile'
        Assert-ErrEmpty $r 'U-16 stage2 self-compile'
        Assert-File $stage2 'U-16 stage2 image'

        $sw.Restart()
        $r = Invoke-Jadeer -Arguments @('build', $mainSrc, '--sema-root', $semaRoot, '-o', $stage3) -Cwd $script:Iso -Env @{ JADEER_STAGE1 = $stage2 }
        $sw.Stop()
        Write-Host ("    stage2 -> stage3 build: " + [int]$sw.Elapsed.TotalSeconds + " s, exit " + $r.ExitCode)
        Assert-Exit $r 0 'U-16 stage3 self-compile (stage2 as stage1)'
        Assert-ErrEmpty $r 'U-16 stage3 self-compile'
        Assert-File $stage3 'U-16 stage3 image'

        $h1 = Get-Sha256File $script:Stage1Path
        $h2 = Get-Sha256File $stage2
        $h3 = Get-Sha256File $stage3
        Write-Host ("    stage1 sha256=" + $h1)
        Write-Host ("    stage2 sha256=" + $h2 + " bytes=" + (Get-Item -LiteralPath $stage2).Length)
        Write-Host ("    stage3 sha256=" + $h3 + " bytes=" + (Get-Item -LiteralPath $stage3).Length)
        Assert ($h1 -eq $h2) 'U-16 stage1 == stage2 bytes'
        Assert ($h2 -eq $h3) 'U-16 stage2 == stage3 bytes'

        foreach ($img in @($stage2, $stage3)) {
            $vr = Invoke-Jbc -Arguments @('validate', $img) -Cwd $script:Work
            Assert-Exit $vr 0 ('U-16 validate ' + $img)
        }
    }
}

# ===========================================================================
# U-10 extended regression (optional): existing scripts
# ===========================================================================
if ($Regression) {
    Section 'U-10 regression: scripts/test-jadeer-cli.ps1 with the candidate' {
        $old = Join-Path $script:Repo 'scripts\test-jadeer-cli.ps1'
        $r = Invoke-Process -Exe 'powershell.exe' -Arguments @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $old, '-Jadeer', $script:JadeerPath) -Cwd $script:Repo
        Assert-Exit $r 0 'U-10 scripts/test-jadeer-cli.ps1'
        $tail = ($r.OutText -split "`n" | Where-Object { $_ -match 'assertion|passed|RESULT' } | Select-Object -Last 3) -join ' | '
        Write-Host ("    " + $tail)
    }
    Section 'U-10 regression: scripts/test-jadeer-project-commands.ps1 with the candidate' {
        $old = Join-Path $script:Repo 'scripts\test-jadeer-project-commands.ps1'
        $r = Invoke-Process -Exe 'powershell.exe' -Arguments @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $old, '-Jadeer', $script:JadeerPath) -Cwd $script:Repo
        Assert-Exit $r 0 'U-10 scripts/test-jadeer-project-commands.ps1'
        $tail = ($r.OutText -split "`n" | Where-Object { $_ -match 'passed=|RESULT' } | Select-Object -Last 2) -join ' | '
        Write-Host ("    " + $tail)
    }
}

# ===========================================================================
# Summary and cleanup
# ===========================================================================
Write-Host ''
Write-Host ("test-jadeer-unicode-resource: passed=$($script:Pass) failed=$($script:Fail) skipped=$($script:Skip)")
Write-Host 'U-15 (static diff scope), U-16 (unless -SelfCompile), and the full ctest run are'
Write-Host 'covered separately by the documented commands in the t4 report.'
if ($script:Fail -eq 0) {
    Write-Host 'test-jadeer-unicode-resource: RESULT PASS' -ForegroundColor Green
} else {
    Write-Host 'test-jadeer-unicode-resource: RESULT FAIL' -ForegroundColor Red
}
if ($Keep) {
    Write-Host ("kept scratch: " + $script:Work)
} else {
    try {
        Remove-Item -LiteralPath $script:Work -Recurse -Force -ErrorAction Stop
    } catch {
        Write-Host ("warning: could not remove scratch directory: " + $_) -ForegroundColor Yellow
    }
}
if ($script:Fail -ne 0) { exit 1 }
exit 0
