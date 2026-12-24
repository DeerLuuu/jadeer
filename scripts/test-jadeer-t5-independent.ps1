<#
.SYNOPSIS
t5 independent verification of the jadeer new/init project commands and the
Unicode self-contained three-file distribution.

.DESCRIPTION
Written by the t5 verifier.  It does not reuse the assertion code of the t3/t4
implementer scripts; every expectation below is derived from the frozen
contracts (docs/JADEER_PROJECT_COMMANDS_CONTRACT.md v1.0 and
docs/JADEER_UNICODE_RESOURCE_ADR.md v1.0).

The script only invokes the release candidate copied into -Iso (the minimal
three-file directory: jadeer.exe + jadeer-vm.exe + stage1.jbc) and reads the
fresh build directories/logs supplied on the command line.  All scratch data is
written below a unique directory under -WorkRoot (or $env:TEMP).  The repository
is only read (hashes, git, fixtures) and never modified.

Output: [PASS]/[FAIL]/[SKIP] lines, a machine-readable results.tsv and a
transcript in the scratch directory, and a final summary line
`test-jadeer-t5-independent: passed=.. failed=.. skipped=.. result=PASS|FAIL`.
Exit code: 0 when failed == 0, 1 otherwise, 2 on an environment error.

.PARAMETER Iso
The minimal release directory (exactly jadeer.exe, jadeer-vm.exe, stage1.jbc).

.PARAMETER BuildDir
A fresh out-of-tree build directory with jadeer-jbc.exe, the test executables
and CTestTestfile.cmake.  Required for F-04, U-13, U-14, R-02, U-16 and U-17.

.PARAMETER JbcTool
jadeer-jbc.exe from the same fresh build (default: <BuildDir>\jadeer-jbc.exe).

.PARAMETER OldVm / OldJadeer / OldJbcTool
Pre-change baseline binaries (default: <repo>\build\Release\...).  Used for
the U-11 / old-layout / baseline help / old-jbc comparisons.

.PARAMETER Quick
Skip the heavy items (R-01 old CLI script, R-02 ctest, implementer scripts,
U-16 self-compile, U-17 timing, diagnostics-JSON suite, fixture parity).

.PARAMETER SkipPerf / SkipDiagnostics
Skip only the timing comparison / the python diagnostics-JSON suite.

.PARAMETER Keep
Keep the scratch directory (the transcript and results.tsv always live there).
#>
param(
    [string]$Iso = '',
    [string]$BuildDir = '',
    [string]$JbcTool = '',
    [string]$OldVm = '',
    [string]$OldJadeer = '',
    [string]$OldJbcTool = '',
    [string]$WorkRoot = '',
    [switch]$Keep,
    [switch]$Quick,
    [switch]$SkipPerf,
    [switch]$SkipDiagnostics
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0

$script:LF = [string][char]10
$script:Utf8 = New-Object System.Text.UTF8Encoding($false)
$script:Results = New-Object 'System.Collections.Generic.List[object]'
$script:Transcript = ''
$script:PassCount = 0
$script:FailCount = 0
$script:SkipCount = 0

function Say([string]$line) {
    Write-Host $line
    if ($script:Transcript) {
        try { [IO.File]::AppendAllText($script:Transcript, $line + $script:LF, $script:Utf8) } catch { }
    }
}

function Add-Result([string]$id, [bool]$ok, [string]$detail) {
    $status = if ($ok) { 'PASS' } else { 'FAIL' }
    $script:Results.Add([pscustomobject]@{ Id = $id; Status = $status; Detail = $detail })
    if ($ok) { $script:PassCount++ } else { $script:FailCount++ }
    Say ("[{0}] {1} {2}" -f $status, $id, $detail)
}

function Add-Skip([string]$id, [string]$why) {
    $script:Results.Add([pscustomobject]@{ Id = $id; Status = 'SKIP'; Detail = $why })
    $script:SkipCount++
    Say ("[SKIP] {0} {1}" -f $id, $why)
}

function Check([string]$id, [bool]$cond, [string]$what, [string]$detail = '') {
    if ($cond) { Add-Result $id $true $what }
    else {
        $d = $what
        if ($detail) { $d = $what + ' :: ' + $detail }
        Add-Result $id $false $d
    }
    return $cond
}

function Info([string]$msg) { Say ("[INFO] " + $msg) }

# ---------------------------------------------------------------------------
# Byte helpers
# ---------------------------------------------------------------------------
function To-Bytes([string]$s) {
    $b = $script:Utf8.GetBytes($s)
    return ,$b
}
function Bytes-Equal([byte[]]$a, [byte[]]$b) {
    if ($null -eq $a) { $a = [byte[]]@() }
    if ($null -eq $b) { $b = [byte[]]@() }
    if ($a.Length -ne $b.Length) { return $false }
    return ([Convert]::ToBase64String($a) -ceq [Convert]::ToBase64String($b))
}
function Show([byte[]]$b) {
    if ($null -eq $b) { return '<null>' }
    $t = $script:Utf8.GetString($b)
    if ($t.Length -gt 260) { $t = $t.Substring(0, 260) + '...' }
    $t = $t.Replace("`r", '\r').Replace("`n", '\n')
    return ('len=' + $b.Length + ' "' + $t + '"')
}
function Out-Text($r) { return $script:Utf8.GetString([byte[]]$r.Stdout) }
function Err-Text($r) { return $script:Utf8.GetString([byte[]]$r.Stderr) }
function Sha256-Hex([byte[]]$b) {
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try { return (-join ($sha.ComputeHash($b) | ForEach-Object { $_.ToString('x2') })) } finally { $sha.Dispose() }
}
function File-Sha([string]$p) { return (Get-FileHash -LiteralPath $p -Algorithm SHA256).Hash.ToLower() }
function Chars([int[]]$codes) { return (-join [char[]]$codes) }

$script:U4F60 = [string][char]0x4F60
$script:Emoji = [char]::ConvertFromUtf32(0x1F600)

# ---------------------------------------------------------------------------
# Process invocation with raw byte capture
# ---------------------------------------------------------------------------
function Quote-One([string]$a) {
    if ($a.Length -eq 0) { return '""' }
    if ($a -notmatch '[\s"]') { return $a }
    $sb = New-Object System.Text.StringBuilder
    [void]$sb.Append('"')
    $bs = 0
    for ($i = 0; $i -lt $a.Length; $i++) {
        $ch = $a[$i]
        if ($ch -eq '\') { $bs++ }
        elseif ($ch -eq '"') {
            [void]$sb.Append(('\' * (2 * $bs + 1)))
            [void]$sb.Append('"')
            $bs = 0
        } else {
            if ($bs -gt 0) { [void]$sb.Append(('\' * $bs)); $bs = 0 }
            [void]$sb.Append($ch)
        }
    }
    if ($bs -gt 0) { [void]$sb.Append(('\' * (2 * $bs))) }
    [void]$sb.Append('"')
    return $sb.ToString()
}
function Quote-Argv([string[]]$argv) {
    $parts = @()
    foreach ($a in $argv) { $parts += (Quote-One ([string]$a)) }
    return ($parts -join ' ')
}

function Invoke-Exe {
    param(
        [string]$Exe,
        [string[]]$ArgList = @(),
        [string]$Cwd = '',
        [hashtable]$Env = @{},
        [int]$TimeoutMs = 900000
    )
    if ($null -eq $ArgList) { $ArgList = @() }
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $Exe
    $psi.Arguments = (Quote-Argv $ArgList)
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.RedirectStandardInput = $false
    if ($Cwd) { $psi.WorkingDirectory = $Cwd }
    # Clear every JADEER_* variable inherited from the caller.
    $names = @()
    foreach ($k in @($psi.EnvironmentVariables.Keys)) { if ($k -like 'JADEER_*') { $names += $k } }
    foreach ($k in $names) { $psi.EnvironmentVariables.Remove($k) }
    if ($Env) {
        foreach ($k in $Env.Keys) {
            if ($null -eq $Env[$k]) { [void]$psi.EnvironmentVariables.Remove($k) }
            else { $psi.EnvironmentVariables[$k] = [string]$Env[$k] }
        }
    }
    $p = New-Object System.Diagnostics.Process
    $p.StartInfo = $psi
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    [void]$p.Start()
    $outStream = New-Object System.IO.MemoryStream
    $errStream = New-Object System.IO.MemoryStream
    $outTask = $p.StandardOutput.BaseStream.CopyToAsync($outStream)
    $errTask = $p.StandardError.BaseStream.CopyToAsync($errStream)
    $exited = $p.WaitForExit($TimeoutMs)
    if (-not $exited) { try { $p.Kill() } catch { } }
    $p.WaitForExit()
    try { [void]$outTask.GetAwaiter().GetResult() } catch { }
    try { [void]$errTask.GetAwaiter().GetResult() } catch { }
    $sw.Stop()
    $code = -999
    if ($exited) { $code = $p.ExitCode }
    $res = [pscustomobject]@{
        ExitCode = $code
        Stdout = $outStream.ToArray()
        Stderr = $errStream.ToArray()
        Ms = [math]::Round($sw.Elapsed.TotalMilliseconds, 1)
        TimedOut = (-not $exited)
        CommandLine = ('"' + $Exe + '" ' + $psi.Arguments)
    }
    $p.Dispose()
    return $res
}

# ---------------------------------------------------------------------------
# Filesystem helpers
# ---------------------------------------------------------------------------
function New-Dir([string]$p) { [void](New-Item -ItemType Directory -Path $p -Force); return $p }
function Write-TextFile([string]$p, [string]$text) {
    [IO.File]::WriteAllBytes($p, $script:Utf8.GetBytes($text))
}
function Write-BytesFile([string]$p, [byte[]]$bytes) { [IO.File]::WriteAllBytes($p, $bytes) }
function Read-Bytes([string]$p) { return ,([IO.File]::ReadAllBytes($p)) }

$script:CaseSeq = 0
function New-CaseDir([string]$name) {
    $script:CaseSeq++
    $d = Join-Path $script:Cases ($name + '_' + $script:CaseSeq)
    if (Test-Path -LiteralPath $d) { Remove-Item -LiteralPath $d -Recurse -Force }
    [void](New-Item -ItemType Directory -Path $d -Force)
    return $d
}

function Get-Snapshot([string]$root) {
    $lines = New-Object 'System.Collections.Generic.List[string]'
    if (-not (Test-Path -LiteralPath $root)) { return @() }
    $rootFull = (Resolve-Path -LiteralPath $root).Path
    if (-not (Test-Path -LiteralPath $rootFull -PathType Container)) {
        $it = Get-Item -LiteralPath $rootFull -Force
        $lines.Add('F ' + $it.Length + ' ' + (File-Sha $rootFull))
        return $lines.ToArray()
    }
    $items = @(Get-ChildItem -LiteralPath $rootFull -Recurse -Force -ErrorAction Stop | Sort-Object FullName)
    foreach ($it in $items) {
        $rel = $it.FullName.Substring($rootFull.Length).TrimStart('\')
        if ($it.PSIsContainer) { $lines.Add('D ' + $rel) }
        else { $lines.Add('F ' + $rel + ' ' + $it.Length + ' ' + (File-Sha $it.FullName)) }
    }
    return $lines.ToArray()
}
function Snapshot-Equal($a, $b) { return ((@($a) -join "`n") -ceq (@($b) -join "`n")) }
function Snapshot-Diff($a, $b) { return ('before=[' + (@($a) -join '; ') + '] after=[' + (@($b) -join '; ') + ']') }

function Test-Snap([string]$id, [string]$what, [string]$dir, $before) {
    $after = @(Get-Snapshot $dir)
    $ok = Snapshot-Equal $before $after
    $detail = if ($ok) { '' } else { Snapshot-Diff $before $after }
    return (Check $id $ok $what $detail)
}
function Get-Names([string]$dir) {
    if (-not (Test-Path -LiteralPath $dir -PathType Container)) { return @('<missing>') }
    return @(Get-ChildItem -LiteralPath $dir -Force | ForEach-Object { $_.Name } | Sort-Object)
}
function Test-Names([string]$id, [string]$what, [string]$dir, [string[]]$expected) {
    $names = @(Get-Names $dir)
    $exp = @($expected | Sort-Object)
    $ok = (($names -join '|') -ceq ($exp -join '|'))
    return (Check $id $ok $what ('entries=[' + ($names -join ',') + '] expected=[' + ($exp -join ',') + ']'))
}

# ---------------------------------------------------------------------------
# Frozen texts (contract v1.0)
# ---------------------------------------------------------------------------
$script:TemplateText = ('# Jadeer project created by jadeer new.' + $script:LF + $script:LF + 'func main() -> void:' + $script:LF + '    print("Hello, Jadeer!")' + $script:LF)
$script:TemplateBytes = $script:Utf8.GetBytes($script:TemplateText)
$script:TemplateSha = 'b86d0ea4b5f0c9ccb85512b9b19e536584b8a7ae374f46941399f51f0f16bc2d'

$script:NewHelpLines = @(
    'Usage: jadeer new <path>',
    '',
    'Create a new Jadeer project at <path> and write a minimal main.jde template.',
    '<path> may be relative or absolute. Missing parent directories are created.',
    'The target directory must either not exist or be an existing empty directory;',
    'an existing non-directory, a non-empty directory, or a filesystem root is',
    'rejected. No version control repository and no project manifest are created.',
    '',
    'Options:',
    '  -h, --help   Show this help and exit.',
    '',
    'Exit codes: 0 project created, 2 usage error, 3 path/conflict/I/O error.'
)
$script:InitHelpLines = @(
    'Usage: jadeer init [path]',
    '',
    'Initialize an existing directory (default: the current directory) by writing',
    'the same main.jde template as ''jadeer new''. init never creates the directory',
    'and never modifies other files. An existing main.jde is left untouched: init',
    'succeeds when its bytes already match the template and fails otherwise.',
    '',
    'Options:',
    '  -h, --help   Show this help and exit.',
    '',
    'Exit codes: 0 project initialized or already initialized, 2 usage error,',
    '            3 path/conflict/I/O error.'
)
$script:NewHelp = ($script:NewHelpLines -join $script:LF) + $script:LF
$script:InitHelp = ($script:InitHelpLines -join $script:LF) + $script:LF

function Block-C([string]$d) { return ('jadeer: created project: ' + $d + $script:LF + $script:LF + 'Next steps:' + $script:LF + '  cd "' + $d + '"' + $script:LF + '  jadeer run main.jde' + $script:LF) }
function Block-I([string]$d) { return ('jadeer: initialized project: ' + $d + $script:LF + $script:LF + 'Next steps:' + $script:LF + '  cd "' + $d + '"' + $script:LF + '  jadeer run main.jde' + $script:LF) }
function Block-A([string]$d) { return ('jadeer: project already initialized: ' + $d + $script:LF) }
function Usage-Err([string]$detail) { return ('jadeer: usage error: ' + $detail + $script:LF + "Try 'jadeer --help' for more information." + $script:LF) }
function Err-Line([string]$detail) { return ('jadeer: error: ' + $detail + $script:LF) }
$script:HelloOut = ('Hello, Jadeer!' + $script:LF)
$script:CheckOkPrefix = 'jadeer: check ok: '

function Test-Exact([string]$id, [string]$what, $r, [int]$exit, [string]$outText, [string]$errText) {
    $ok = ($r.ExitCode -eq $exit) -and (Bytes-Equal $r.Stdout (To-Bytes $outText)) -and (Bytes-Equal $r.Stderr (To-Bytes $errText))
    $detail = ''
    if (-not $ok) { $detail = "exit=$($r.ExitCode) (want $exit) stdout=$(Show $r.Stdout) stderr=$(Show $r.Stderr)" }
    return (Check $id $ok $what $detail)
}
function Test-Err([string]$id, [string]$what, $r, [int]$exit, [string]$errPrefix) {
    $et = Err-Text $r
    $single = $false
    if ($et.EndsWith("`n")) {
        $body = $et.Substring(0, $et.Length - 1)
        $single = -not $body.Contains("`n")
    }
    $ok = ($r.ExitCode -eq $exit) -and ($r.Stdout.Length -eq 0) -and $et.StartsWith($errPrefix) -and $single
    $detail = ''
    if (-not $ok) { $detail = "exit=$($r.ExitCode) (want $exit) stdout=$(Show $r.Stdout) stderr=$(Show $r.Stderr)" }
    return (Check $id $ok $what $detail)
}

function Invoke-Cli {
    param([string[]]$CliArgs = @(), [string]$Cwd = '', [hashtable]$Env = @{}, [int]$TimeoutMs = 300000)
    return (Invoke-Exe -Exe $script:JadeerPath -ArgList $CliArgs -Cwd $Cwd -Env $Env -TimeoutMs $TimeoutMs)
}
function Invoke-Vm {
    param([string[]]$CliArgs = @(), [string]$Cwd = '', [hashtable]$Env = @{}, [int]$TimeoutMs = 300000)
    return (Invoke-Exe -Exe $script:VmPath -ArgList $CliArgs -Cwd $Cwd -Env $Env -TimeoutMs $TimeoutMs)
}

# ---------------------------------------------------------------------------
# Preflight
# ---------------------------------------------------------------------------
if (-not $Iso) { Write-Host 'test-jadeer-t5-independent: -Iso <minimal three-file directory> is required'; exit 2 }
if (-not (Test-Path -LiteralPath $Iso -PathType Container)) { Write-Host ('test-jadeer-t5-independent: -Iso is not a directory: ' + $Iso); exit 2 }
$script:Iso = (Resolve-Path -LiteralPath $Iso).Path.TrimEnd('\')
$script:JadeerPath = Join-Path $script:Iso 'jadeer.exe'
$script:VmPath = Join-Path $script:Iso 'jadeer-vm.exe'
$script:Stage1Path = Join-Path $script:Iso 'stage1.jbc'
foreach ($p in @($script:JadeerPath, $script:VmPath, $script:Stage1Path)) {
    if (-not (Test-Path -LiteralPath $p -PathType Leaf)) { Write-Host ('test-jadeer-t5-independent: missing candidate file: ' + $p); exit 2 }
}
$script:Repo = Split-Path -Parent $PSScriptRoot
if (-not (Test-Path -LiteralPath (Join-Path $script:Repo 'runtime-native\CMakeLists.txt') -PathType Leaf)) { Write-Host ('test-jadeer-t5-independent: cannot locate repository root from ' + $PSScriptRoot); exit 2 }

if ($BuildDir) {
    if (-not (Test-Path -LiteralPath $BuildDir -PathType Container)) { Write-Host ('test-jadeer-t5-independent: -BuildDir is not a directory: ' + $BuildDir); exit 2 }
    $script:BuildDir = (Resolve-Path -LiteralPath $BuildDir).Path.TrimEnd('\')
} else { $script:BuildDir = '' }
if (-not $JbcTool -and $script:BuildDir) { $JbcTool = Join-Path $script:BuildDir 'jadeer-jbc.exe' }
if (-not $JbcTool) { $JbcTool = Join-Path $script:Repo 'build\Release\jadeer-jbc.exe' }
if (-not (Test-Path -LiteralPath $JbcTool -PathType Leaf)) { Write-Host ('test-jadeer-t5-independent: jadeer-jbc.exe not found: ' + $JbcTool); exit 2 }
$script:JbcToolPath = (Resolve-Path -LiteralPath $JbcTool).Path

if (-not $OldVm) { $OldVm = Join-Path $script:Repo 'build\Release\jadeer-vm.exe' }
if (-not $OldJadeer) { $OldJadeer = Join-Path $script:Repo 'build\Release\jadeer.exe' }
if (-not $OldJbcTool) { $OldJbcTool = Join-Path $script:Repo 'build\Release\jadeer-jbc.exe' }
$script:OldVmPath = if (Test-Path -LiteralPath $OldVm -PathType Leaf) { (Resolve-Path -LiteralPath $OldVm).Path } else { '' }
$script:OldJadeerPath = if (Test-Path -LiteralPath $OldJadeer -PathType Leaf) { (Resolve-Path -LiteralPath $OldJadeer).Path } else { '' }
$script:OldJbcToolPath = if (Test-Path -LiteralPath $OldJbcTool -PathType Leaf) { (Resolve-Path -LiteralPath $OldJbcTool).Path } else { '' }

if ($WorkRoot) {
    if (-not (Test-Path -LiteralPath $WorkRoot)) { [void](New-Item -ItemType Directory -Path $WorkRoot -Force) }
    if (-not (Test-Path -LiteralPath $WorkRoot -PathType Container)) { Write-Host ('test-jadeer-t5-independent: -WorkRoot is not a directory: ' + $WorkRoot); exit 2 }
    $baseWork = (Resolve-Path -LiteralPath $WorkRoot).Path.TrimEnd('\')
    $script:Work = Join-Path $baseWork ('jadeer-t5-verify-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
} else {
    $script:Work = Join-Path $env:TEMP ('jadeer-t5-verify-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
}
[void](New-Item -ItemType Directory -Path $script:Work -Force)
$script:Work = (Resolve-Path -LiteralPath $script:Work).Path.TrimEnd('\')
$script:Cases = Join-Path $script:Work 'cases'
[void](New-Item -ItemType Directory -Path $script:Cases -Force)
# Isolation tests (missing toolchain files, solo jadeer.exe) live OUTSIDE the work root:
# the work root is an ancestor of the build directory and resolve_vm()/resolve_stage1()
# legitimately search ancestors for build\\Release\\jadeer-vm.exe etc.
$script:IsolationDir = Join-Path $env:TEMP ('jadeer-t5-isolation-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
[void](New-Item -ItemType Directory -Path $script:IsolationDir -Force)
$script:Transcript = Join-Path $script:Work 'transcript.log'
$script:CandidateHashes = [ordered]@{}
foreach ($n in 'jadeer.exe', 'jadeer-vm.exe', 'stage1.jbc') {
    $p = Join-Path $script:Iso $n
    $script:CandidateHashes[$n] = (File-Sha $p) + '  ' + (Get-Item -LiteralPath $p).Length + '  ' + $p
}

Say '==================== jadeer t5 independent verification ===================='
Say ('date        : ' + (Get-Date -Format o))
Say ('host        : ' + [System.Environment]::OSVersion.VersionString + ' / ' + [System.Environment]::MachineName)
Say ('powershell  : ' + $PSVersionTable.PSVersion.ToString() + ' (' + $PSVersionTable.PSEdition + ')')
Say ('repo        : ' + $script:Repo)
Say ('iso         : ' + $script:Iso)
Say ('build dir   : ' + $script:BuildDir)
Say ('jbc tool    : ' + $script:JbcToolPath)
Say ('old vm      : ' + $script:OldVmPath)
Say ('old jadeer  : ' + $script:OldJadeerPath)
Say ('old jbc tool: ' + $script:OldJbcToolPath)
Say ('scratch     : ' + $script:Work)
Say ('isolation   : ' + $script:IsolationDir)
Say '--- candidate files in -Iso ---'
foreach ($k in $script:CandidateHashes.Keys) { Say ('  ' + $k + ': ' + $script:CandidateHashes[$k]) }

$script:IsoSnapshot = @(Get-Snapshot $script:Iso)
$isoOk = ($script:IsoSnapshot.Count -eq 3) -and (@(Get-Names $script:Iso) -join '|') -ceq ((@('jadeer-vm.exe', 'jadeer.exe', 'stage1.jbc') | Sort-Object) -join '|')
if (-not $isoOk) {
    Write-Host ('test-jadeer-t5-independent: -Iso must contain exactly jadeer.exe, jadeer-vm.exe and stage1.jbc; found: ' + ((Get-Names $script:Iso) -join ', '))
    exit 2
}
$script:Stage1Sha = File-Sha $script:Stage1Path
$script:Stage1Size = (Get-Item -LiteralPath $script:Stage1Path).Length
$script:JadeerSha = File-Sha $script:JadeerPath
$script:VmSha = File-Sha $script:VmPath
Say ('stage1 sha  : ' + $script:Stage1Sha + ' (' + $script:Stage1Size + ' bytes)')
Say ''

# git state (informational + U-15/R-07)
$script:GitPath = ''
$g = Get-Command git -ErrorAction SilentlyContinue
if ($g) { $script:GitPath = $g.Source }

function Invoke-Git([string[]]$GitArgs) {
    return (Invoke-Exe -Exe $script:GitPath -ArgList (@('-C', $script:Repo) + $GitArgs) -Cwd $script:Work -TimeoutMs 120000)
}
if ($script:GitPath) {
    $gh = Invoke-Git @('rev-parse', 'HEAD')
    Say ('git HEAD    : ' + (Out-Text $gh).Trim())
    $gs = Invoke-Git @('status', '--porcelain=v1', '-uall')
    Write-BytesFile (Join-Path $script:Work 'git-status-initial.txt') $gs.Stdout
    Say ('git status  : see git-status-initial.txt (' + (@((Out-Text $gs) -split "`n") | Where-Object { $_ -ne '' }).Count + ' lines)')
}

# Fixture-level frozen self-checks of the verifier's own expected texts.
$chk = ($script:TemplateBytes.Length -eq 90) -and ((Sha256-Hex $script:TemplateBytes) -ceq $script:TemplateSha) -and
       ((Sha256-Hex (To-Bytes $script:NewHelp)) -ceq '0ac29aae27656e7bca16b160247fe6f0e9718167fdcb1f3b12720cf76b47f616') -and
       ((Sha256-Hex (To-Bytes $script:InitHelp)) -ceq '255f4ddfdbf023a2db205b74db23ed9390785aaf14ce2d57f485a866d8ea8013') -and
       ((To-Bytes $script:NewHelp).Length -eq 532) -and ((To-Bytes $script:InitHelp).Length -eq 493)
Add-Result 'SELF-0' $chk 'verifier expected texts (template 90B, new help 532B, init help 493B, contract SHA-256) match the frozen contract'
if (-not $chk) { Write-Host 'verifier self-check failed; aborting'; exit 2 }
Say ''

# ===========================================================================
# H - help, version, usage
# ===========================================================================
Say '---------------- H: help / version / usage ----------------'

# H-01 top-level help
$h = New-CaseDir 'H'
foreach ($flag in @('--help', '-h')) {
    $before = @(Get-Snapshot $h)
    $r = Invoke-Cli -CliArgs @($flag) -Cwd $h
    $ot = Out-Text $r
    $req = @(
        '  jadeer new <path>',
        '  jadeer init [path]',
        '  new     Create a new project directory with a main.jde template',
        '  init    Add the main.jde template to an existing directory',
        "'jadeer new --help'",
        "'jadeer init --help'",
        'jadeer build',
        'jadeer check',
        'jadeer run',
        '--version',
        'Exit codes:'
    )
    $missing = @($req | Where-Object { -not $ot.Contains($_) })
    $ok = ($r.ExitCode -eq 0) -and ($r.Stderr.Length -eq 0) -and ($missing.Count -eq 0)
    Check ('H-01/' + $flag) $ok ('jadeer ' + $flag + ': exit 0, stderr empty, all frozen new/init lines and existing build/run/check/--version content present') ('exit=' + $r.ExitCode + ' missing=[' + ($missing -join ';') + '] stderr=' + (Show $r.Stderr))
    if ($flag -eq '--help') { Write-BytesFile (Join-Path $script:Work 'top-help.txt') $r.Stdout }
    Test-Snap ('H-01/' + $flag + '/no-fs') 'help creates no files' $h $before | Out-Null
}
$topHelp = [IO.File]::ReadAllText((Join-Path $script:Work 'top-help.txt'))
Check 'H-01/toolchain-help' ($topHelp.Contains('provided by jadeer-vm') -and $topHelp.Contains('no compiler source tree is')) 'top-level help: Toolchain discovery says the resource is provided by jadeer-vm and no compiler source tree is required' ('top-help.txt=' + $topHelp.Length + 'B')

# H-02 version
foreach ($argv in @(@('--version'), @('--version', 'extra', 'tokens'))) {
    $r = Invoke-Cli -CliArgs $argv -Cwd $h
    Test-Exact ('H-02/' + ($argv -join ' ')) 'version output is exactly jadeer 1.0.0\n' $r 0 ('jadeer 1.0.0' + $script:LF) '' | Out-Null
}

# H-03 new help variants
$h3 = New-CaseDir 'H3'
$before = @(Get-Snapshot $h3)
$newHelpVariants = @(
    @('new', '--help'),
    @('new', '-h'),
    @('new', 'some-new-dir', '--help'),
    @('new', '--help', 'some-new-dir'),
    @('new', '--help', '--bogus'),
    @('new', '--bogus', '--help')
)
foreach ($argv in $newHelpVariants) {
    $r = Invoke-Cli -CliArgs $argv -Cwd $h3
    Test-Exact ('H-03/' + ($argv -join ' ')) ('new help exact for: jadeer ' + ($argv -join ' ')) $r 0 $script:NewHelp '' | Out-Null
}
Check 'H-03/no-side-effect' (-not (Test-Path -LiteralPath (Join-Path $h3 'some-new-dir'))) 'H-03: some-new-dir was not created'
Test-Snap 'H-03/no-fs' 'H-03: all new-help variants leave the filesystem untouched' $h3 $before | Out-Null

# H-04 init help variants
$h4 = New-CaseDir 'H4'
$before = @(Get-Snapshot $h4)
$initHelpVariants = @(
    @('init', '--help'),
    @('init', '-h'),
    @('init', 'some-dir', '--help'),
    @('init', '--help', '--bogus'),
    @('init', '--bogus', '--help')
)
foreach ($argv in $initHelpVariants) {
    $r = Invoke-Cli -CliArgs $argv -Cwd $h4
    Test-Exact ('H-04/' + ($argv -join ' ')) ('init help exact for: jadeer ' + ($argv -join ' ')) $r 0 $script:InitHelp '' | Out-Null
}
Test-Snap 'H-04/no-fs' 'H-04: all init-help variants leave the filesystem untouched' $h4 $before | Out-Null

# H-05 new without path
$h5 = New-CaseDir 'H5'
$before = @(Get-Snapshot $h5)
$r = Invoke-Cli -CliArgs @('new') -Cwd $h5
Test-Exact 'H-05' 'jadeer new (no path): usage error missing project path, exit 2' $r 2 '' (Usage-Err 'missing project path') | Out-Null
Test-Snap 'H-05/no-fs' 'H-05: no filesystem change' $h5 $before | Out-Null

# H-06 empty path
$h6 = New-CaseDir 'H6'
$before = @(Get-Snapshot $h6)
foreach ($argv in @(@('new', ''), @('init', ''))) {
    $r = Invoke-Cli -CliArgs $argv -Cwd $h6
    Test-Exact ('H-06/' + $argv[0] + '-empty') ('jadeer ' + $argv[0] + ' \"\": usage error project path must not be empty') $r 2 '' (Usage-Err 'project path must not be empty') | Out-Null
}
Test-Snap 'H-06/no-fs' 'H-06: empty path changes nothing' $h6 $before | Out-Null

# H-07 second positional
$h7a = New-CaseDir 'H7a'
$before = @(Get-Snapshot $h7a)
$r = Invoke-Cli -CliArgs @('new', 'a', 'b') -Cwd $h7a
Test-Exact 'H-07/new' 'jadeer new a b: usage error unexpected argument b' $r 2 '' (Usage-Err "unexpected argument 'b': only one project path may be given") | Out-Null
Check 'H-07/new-no-a' (-not (Test-Path -LiteralPath (Join-Path $h7a 'a'))) 'H-07: a was not created by the rejected new'
Test-Snap 'H-07/new/no-fs' 'H-07: new a b changes nothing' $h7a $before | Out-Null
$h7b = New-CaseDir 'H7b'
[void](New-Item -ItemType Directory -Path (Join-Path $h7b 'a'))
$before = @(Get-Snapshot $h7b)
$r = Invoke-Cli -CliArgs @('init', 'a', 'b') -Cwd $h7b
Test-Exact 'H-07/init' 'jadeer init a b: usage error unexpected argument b' $r 2 '' (Usage-Err "unexpected argument 'b': only one project path may be given") | Out-Null
Test-Snap 'H-07/init/no-fs' 'H-07: init a b leaves the existing empty directory untouched' $h7b $before | Out-Null

# H-08 unknown options
$h8 = New-CaseDir 'H8'
$unknownOptionCases = @(
    @{ Args = @('new', '--version'); Token = '--version' },
    @{ Args = @('new', '--name', 'x'); Token = '--name' },
    @{ Args = @('new', '--template', 'x'); Token = '--template' },
    @{ Args = @('new', '--force'); Token = '--force' },
    @{ Args = @('new', '--no-git'); Token = '--no-git' },
    @{ Args = @('new', '--quiet'); Token = '--quiet' },
    @{ Args = @('new', '--json'); Token = '--json' },
    @{ Args = @('new', '--sema-root', 'x'); Token = '--sema-root' },
    @{ Args = @('new', '-o', 'x'); Token = '-o' },
    @{ Args = @('new', '-x'); Token = '-x' },
    @{ Args = @('new', '-'); Token = '-' },
    @{ Args = @('init', '--force'); Token = '--force' },
    @{ Args = @('init', '--bogus'); Token = '--bogus' },
    @{ Args = @('new', 'existing-dir', '--bogus'); Token = '--bogus'; Pre = 'existing-dir' },
    @{ Args = @('new', 'some-new-dir', '--bogus'); Token = '--bogus' },
    @{ Args = @('new', '--help=1'); Token = '--help=1' },
    @{ Args = @('new', '-hX'); Token = '-hX' },
    @{ Args = @('init', '--version'); Token = '--version' }
)
$i = 0
foreach ($uc in $unknownOptionCases) {
    $i++
    $d = Join-Path $h8 ('case' + $i)
    [void](New-Item -ItemType Directory -Path $d)
    if ($uc.ContainsKey('Pre')) { [void](New-Item -ItemType Directory -Path (Join-Path $d $uc.Pre)) }
    $before = @(Get-Snapshot $d)
    $r = Invoke-Cli -CliArgs $uc.Args -Cwd $d
    Test-Exact ('H-08/' + ($uc.Args -join ' ')) ('unknown option ' + $uc.Token + ': exit 2, stdout empty, exact two-line usage error, no filesystem change') $r 2 '' (Usage-Err ("unknown option '" + $uc.Token + "'")) | Out-Null
    Test-Snap ('H-08/' + ($uc.Args -join ' ') + '/no-fs') ('no filesystem change for: ' + ($uc.Args -join ' ')) $d $before | Out-Null
}

# H-09 '--' is rejected
$h9 = New-CaseDir 'H9'
$before = @(Get-Snapshot $h9)
foreach ($argv in @(@('new', '--', 'x'), @('init', '--', 'x'), @('new', 'a', '--', 'b'))) {
    $r = Invoke-Cli -CliArgs $argv -Cwd $h9
    Test-Exact ('H-09/' + ($argv -join ' ')) ('jadeer ' + ($argv -join ' ') + ': -- rejected with the run-only usage error') $r 2 '' (Usage-Err "'--' is only supported by 'jadeer run'") | Out-Null
}
Test-Snap 'H-09/no-fs' 'H-09: -- usage errors leave the filesystem untouched' $h9 $before | Out-Null

# H-10 top-level usage errors
$h10 = New-CaseDir 'H10'
$before = @(Get-Snapshot $h10)
$r = Invoke-Cli -CliArgs @() -Cwd $h10
Test-Exact 'H-10/no-args' 'jadeer (no args): missing subcommand usage error lists new and init' $r 2 '' (Usage-Err 'missing subcommand (expected build, run, check, new or init)') | Out-Null
foreach ($bad in @('frobnicate', '--bogus', 'NEW', 'newx', 'test')) {
    $r = Invoke-Cli -CliArgs @($bad) -Cwd $h10
    Test-Exact ('H-10/' + $bad) ('jadeer ' + $bad + ': unknown subcommand usage error (lists new and init), exit 2') $r 2 '' (Usage-Err 'unknown subcommand (expected build, run, check, new or init)') | Out-Null
}
Test-Snap 'H-10/no-fs' 'H-10: top-level usage errors leave the filesystem untouched' $h10 $before | Out-Null

# H-11 existing subcommand help unchanged vs the pre-t3 baseline (old jadeer.exe)
if ($script:OldJadeerPath) {
    foreach ($argv in @(@('build', '--help'), @('check', '-h'), @('run', '--help'))) {
        $old = Invoke-Exe -Exe $script:OldJadeerPath -ArgList $argv -Cwd $script:Work
        $new = Invoke-Cli -CliArgs $argv -Cwd $h10
        $ok = ($old.ExitCode -eq 0) -and ($new.ExitCode -eq 0) -and ($old.Stderr.Length -eq 0) -and ($new.Stderr.Length -eq 0) -and (Bytes-Equal $old.Stdout $new.Stdout) -and ($new.Stdout.Length -gt 0)
        Check ('H-11/' + ($argv -join ' ')) $ok ('existing help byte-identical to pre-change baseline: jadeer ' + ($argv -join ' ')) ('old exit=' + $old.ExitCode + ' new exit=' + $new.ExitCode + ' old sha=' + (Sha256-Hex $old.Stdout) + ' new sha=' + (Sha256-Hex $new.Stdout) + ' new stderr=' + (Show $new.Stderr))
    }
} else {
    Add-Skip 'H-11' 'old jadeer.exe baseline not available'
}

# H-12 leading-dash paths
$h12 = New-CaseDir 'H12'
$before = @(Get-Snapshot $h12)
$r = Invoke-Cli -CliArgs @('new', '-myproj') -Cwd $h12
Test-Exact 'H-12/reject' 'jadeer new -myproj: unknown option -myproj' $r 2 '' (Usage-Err "unknown option '-myproj'") | Out-Null
Check 'H-12/no-dash-dir' (-not (Test-Path -LiteralPath (Join-Path $h12 '-myproj'))) 'H-12: -myproj was not created by the rejected invocation'
$r = Invoke-Cli -CliArgs @('new', '.\-myproj') -Cwd $h12
Test-Exact 'H-12/accept' 'jadeer new .\-myproj: created block echoes the raw token' $r 0 (Block-C '.\-myproj') '' | Out-Null
$tmplPath = Join-Path $h12 '-myproj\main.jde'
Check 'H-12/template' ((Test-Path -LiteralPath $tmplPath -PathType Leaf) -and (Bytes-Equal (Read-Bytes $tmplPath) $script:TemplateBytes)) 'H-12: .\-myproj\main.jde is the 90-byte template'
Test-Names 'H-12/entries' 'H-12: -myproj contains only main.jde' (Join-Path $h12 '-myproj') @('main.jde') | Out-Null
Say ''

# ===========================================================================
# N - new
# ===========================================================================
Say '---------------- N: jadeer new ----------------'

# N-01
$n01 = New-CaseDir 'N01'
$r = Invoke-Cli -CliArgs @('new', 'proj') -Cwd $n01
Test-Exact 'N-01/new' 'jadeer new proj: exit 0, exact created block, stderr empty' $r 0 (Block-C 'proj') '' | Out-Null
Test-Names 'N-01/cwd' 'N-01: cwd only gained proj' $n01 @('proj') | Out-Null
$proj = Join-Path $n01 'proj'
Test-Names 'N-01/entries' 'N-01: proj contains exactly one entry main.jde' $proj @('main.jde') | Out-Null
$mainBytes = Read-Bytes (Join-Path $proj 'main.jde')
Check 'N-01/template' ((Bytes-Equal $mainBytes $script:TemplateBytes) -and ((Sha256-Hex $mainBytes) -ceq $script:TemplateSha)) 'N-01: main.jde bytes equal the 90-byte template (SHA-256 b86d0ea4..bc2d)'
$snap = @(Get-Snapshot $proj)
$r = Invoke-Cli -CliArgs @('run', 'main.jde') -Cwd $proj
Test-Exact 'N-01/run' 'N-01: jadeer run main.jde (default discovery in iso) prints Hello, Jadeer!' $r 0 $script:HelloOut '' | Out-Null
$r = Invoke-Cli -CliArgs @('check', 'main.jde') -Cwd $proj
Test-Exact 'N-01/check' 'N-01: jadeer check main.jde prints the check ok line' $r 0 ($script:CheckOkPrefix + 'main.jde' + $script:LF) '' | Out-Null
Test-Snap 'N-01/run-no-jbc' 'N-01: check/run produce no .jbc or other new files in the project directory' $proj $snap | Out-Null

# F-06 template byte-level assertions on N-01 and I-01 outputs (second is stored in $script:I01Main)
$tbytes = $mainBytes
$f06ok = $true
$f06why = @()
if ($tbytes.Length -ne 90) { $f06ok = $false; $f06why += "len=$($tbytes.Length)" }
if ($tbytes[0] -eq 0xEF -or $tbytes[0] -eq 0xBB) { $f06ok = $false; $f06why += 'BOM?' }
if ($tbytes -contains 0x0D) { $f06ok = $false; $f06why += 'contains CR' }
if ($tbytes -contains 0x09) { $f06ok = $false; $f06why += 'contains TAB' }
if ($tbytes[$tbytes.Length - 1] -ne 0x0A) { $f06ok = $false; $f06why += 'no final LF' }
if ($tbytes[$tbytes.Length - 2] -eq 0x0A) { $f06ok = $false; $f06why += 'more than one final LF' }
$tl = $script:Utf8.GetString($tbytes) -split "`n"
if ($tl.Count -lt 5 -or $tl[3] -ne '    print("Hello, Jadeer!")') { $f06ok = $false; $f06why += 'line 4 indent/text' }
foreach ($line in $tl) { if ($line.EndsWith(' ')) { $f06ok = $false; $f06why += 'trailing space' } }
if ((Sha256-Hex $tbytes) -cne $script:TemplateSha) { $f06ok = $false; $f06why += 'sha' }
Check 'F-06/N-01' $f06ok 'F-06: N-01 main.jde is 90B, no BOM, no CR/TAB, 4-space indent on line 4, no trailing spaces, exactly one final LF, template SHA-256' ($f06why -join ';')

# N-02 absolute nested path with spaces and Unicode
$n02 = New-CaseDir 'N02'
$u1 = Chars @(0x6211, 0x7684, 0x20, 0x9879, 0x76EE, 0x20, 0x28, 0x76, 0x32, 0x29)   # wo-de SPACE xiang-mu SPACE (v2)
$u2 = Chars @(0x5B50, 0x20, 0x76EE, 0x5F55)                                       # zi SPACE mu-lu
$n02abs = Join-Path (Join-Path $n02 $u1) $u2
$r = Invoke-Cli -CliArgs @('new', $n02abs) -Cwd $n02
Test-Exact 'N-02/new' 'N-02: new with an absolute nested path containing spaces and CJK: raw path echoed in the created block' $r 0 (Block-C $n02abs) '' | Out-Null
Check 'N-02/parents' ((Test-Path -LiteralPath $n02abs -PathType Container) -and (Test-Path -LiteralPath (Join-Path $n02abs 'main.jde') -PathType Leaf)) 'N-02: all missing parent directories and the target were created'
Test-Names 'N-02/entries' 'N-02: target contains only main.jde' $n02abs @('main.jde') | Out-Null
Check 'N-02/template' (Bytes-Equal (Read-Bytes (Join-Path $n02abs 'main.jde')) $script:TemplateBytes) 'N-02: main.jde is the template'
$r = Invoke-Cli -CliArgs @('run', 'main.jde') -Cwd $n02abs
Test-Exact 'N-02/run' 'N-02: run in the Unicode/space project directory prints Hello, Jadeer!' $r 0 $script:HelloOut '' | Out-Null

# N-03 nested relative directories, both separator spellings
foreach ($spell in @('a\b\c', 'a/b/c')) {
    $n03 = New-CaseDir ('N03_' + $(if ($spell.Contains('/')) { 'fwd' } else { 'bwd' }))
    $r = Invoke-Cli -CliArgs @('new', $spell) -Cwd $n03
    Test-Exact ('N-03/' + $spell) ('N-03: new ' + $spell + ' creates missing parents and echoes the token as given') $r 0 (Block-C $spell) '' | Out-Null
    $a = Join-Path $n03 'a'
    Test-Names ('N-03/' + $spell + '/a') 'a contains only b' $a @('b') | Out-Null
    Test-Names ('N-03/' + $spell + '/a-b') 'a\b contains only c' (Join-Path $a 'b') @('c') | Out-Null
    Test-Names ('N-03/' + $spell + '/a-b-c') 'a\b\c contains only main.jde' (Join-Path $a 'b\c') @('main.jde') | Out-Null
    Check ('N-03/' + $spell + '/template') (Bytes-Equal (Read-Bytes (Join-Path $a 'b\c\main.jde')) $script:TemplateBytes) 'template in a/b/c project: main.jde is the template'
}

# N-04 new .
$n04 = New-CaseDir 'N04'
$r = Invoke-Cli -CliArgs @('new', '.') -Cwd $n04
Test-Exact 'N-04/new' 'N-04: jadeer new . in an empty scratch: created block for "."' $r 0 (Block-C '.') '' | Out-Null
Test-Names 'N-04/entries' 'N-04: cwd contains exactly main.jde' $n04 @('main.jde') | Out-Null
Check 'N-04/template' (Bytes-Equal (Read-Bytes (Join-Path $n04 'main.jde')) $script:TemplateBytes) 'N-04: main.jde is the template'
$r = Invoke-Cli -CliArgs @('run', 'main.jde') -Cwd $n04
Test-Exact 'N-04/run' 'N-04: run in "." project prints Hello, Jadeer!' $r 0 $script:HelloOut '' | Out-Null

# N-05 existing empty directory
$n05 = New-CaseDir 'N05'
$empty05 = Join-Path $n05 'empty'
[void](New-Item -ItemType Directory -Path $empty05)
$ctime = (Get-Item -LiteralPath $empty05).CreationTimeUtc
$r = Invoke-Cli -CliArgs @('new', 'empty') -Cwd $n05
Test-Exact 'N-05/new' 'N-05: new on an existing empty directory succeeds with the created block' $r 0 (Block-C 'empty') '' | Out-Null
Test-Names 'N-05/entries' 'N-05: existing empty dir only gained main.jde' $empty05 @('main.jde') | Out-Null
$ctime2 = (Get-Item -LiteralPath $empty05).CreationTimeUtc
Check 'N-05/same-dir' (($ctime2 -eq $ctime) -and (Test-Path -LiteralPath $empty05 -PathType Container)) 'N-05: pre-existing directory was not deleted/recreated (creation time unchanged)'
Check 'N-05/template' (Bytes-Equal (Read-Bytes (Join-Path $empty05 'main.jde')) $script:TemplateBytes) 'N-05: main.jde is the template'

# N-06 non-empty directories
$n06 = New-CaseDir 'N06'
$sub06 = @(
    @{ Name = 'nonempty'; Setup = { param($d) Write-TextFile (Join-Path $d 'keep.txt') 'KEEP!' } },
    @{ Name = 'hidden'; Setup = { param($d) Write-TextFile (Join-Path $d '.keep') 'KEEP!' } },
    @{ Name = 'childonly'; Setup = { param($d) [void](New-Item -ItemType Directory -Path (Join-Path $d 'sub')) } },
    @{ Name = 'alreadyproj'; Setup = { param($d) Write-BytesFile (Join-Path $d 'main.jde') $script:TemplateBytes } }
)
foreach ($sc in $sub06) {
    $dir = Join-Path $n06 $sc.Name
    [void](New-Item -ItemType Directory -Path $dir)
    & $sc.Setup $dir
    $before = @(Get-Snapshot $dir)
    $r = Invoke-Cli -CliArgs @('new', $sc.Name) -Cwd $n06
    Test-Exact ('N-06/' + $sc.Name) ('N-06: new ' + $sc.Name + ' - non-empty directory rejected with the exact error line, exit 3') $r 3 '' (Err-Line ('project directory is not empty: ' + $sc.Name)) | Out-Null
    Test-Snap ('N-06/' + $sc.Name + '/unchanged') ('N-06: ' + $sc.Name + ' snapshot unchanged') $dir $before | Out-Null
}

# N-07 existing non-directory
$n07 = New-CaseDir 'N07'
Write-TextFile (Join-Path $n07 'afile') 'KEEP'
$snap = @(Get-Snapshot $n07)
$r = Invoke-Cli -CliArgs @('new', 'afile') -Cwd $n07
Test-Exact 'N-07' 'N-07: new on an existing regular file: exact not-a-directory error, exit 3' $r 3 '' (Err-Line 'project path exists and is not a directory: afile') | Out-Null
Test-Snap 'N-07/unchanged' 'N-07: afile and cwd unchanged' $n07 $snap | Out-Null

# N-08 ancestor is a file
$n08 = New-CaseDir 'N08'
Write-TextFile (Join-Path $n08 'blocker') 'KEEP'
$snap = @(Get-Snapshot $n08)
foreach ($p in @('blocker\child', 'blocker\a\b')) {
    $r = Invoke-Cli -CliArgs @('new', $p) -Cwd $n08
    Test-Err ('N-08/' + $p) ('N-08: new ' + $p + ' fails in the create-directory bucket (single-line jadeer: error:, exit 3)') $r 3 'jadeer: error: cannot create project directory: ' | Out-Null
}
Test-Snap 'N-08/unchanged' 'N-08: blocker bytes and cwd unchanged; no child/a/b/main.jde created' $n08 $snap | Out-Null
Test-Names 'N-08/entries' 'N-08: cwd contains only blocker' $n08 @('blocker') | Out-Null

# N-09 isolated filesystem root via subst
$n09 = New-CaseDir 'N09'
$letter = ''
$used = @([IO.DriveInfo]::GetDrives() | ForEach-Object { $_.Name.Substring(0, 1).ToUpper() })
foreach ($code in 90..68) { if ($used -notcontains [string][char]$code) { $letter = [string][char]$code; break } }
if (-not $letter) { Add-Skip 'N-09' 'no free drive letter for an isolated subst root' }
else {
    $rootmount = Join-Path $n09 'rootmount'
    [void](New-Item -ItemType Directory -Path $rootmount)
    $substExe = Join-Path $env:SystemRoot 'System32\subst.exe'
    $s = Invoke-Exe -Exe $substExe -ArgList @(($letter + ':'), $rootmount) -Cwd $n09
    if ($s.ExitCode -ne 0) { Add-Skip 'N-09' ('subst failed: ' + (Show $s.Stderr)) }
    else {
        try {
            $root = $letter + ':\'
            if (-not (Test-Path -LiteralPath $root)) { Add-Skip 'N-09' 'subst drive not visible' }
            else {
                $before = @(Get-Snapshot $rootmount)
                $r = Invoke-Cli -CliArgs @('new', $root) -Cwd $n09
                Test-Exact 'N-09' 'N-09: new <isolated root> refused with the exact filesystem-root error, exit 3' $r 3 '' (Err-Line ('refusing to initialize a filesystem root: ' + $root)) | Out-Null
                $r2 = Invoke-Cli -CliArgs @('new', ($letter + ':/')) -Cwd $n09
                Test-Exact 'N-09/fwdslash' 'N-09 extra: new <X>:/ (normalizes to the drive root) is also refused' $r2 3 '' (Err-Line ('refusing to initialize a filesystem root: ' + $letter + ':/')) | Out-Null
                Test-Snap 'N-09/root-unchanged' 'N-09: isolated root contains no main.jde and is unchanged' $rootmount $before | Out-Null
            }
        } finally {
            [void](Invoke-Exe -Exe $substExe -ArgList @(($letter + ':'), '/D') -Cwd $n09)
        }
    }
}

# N-10 trailing separator
$n10 = New-CaseDir 'N10'
$r = Invoke-Cli -CliArgs @('new', 'proj\') -Cwd $n10
Test-Exact 'N-10/new' 'N-10: jadeer new proj\ echoes the trailing separator in the created block' $r 0 (Block-C 'proj\') '' | Out-Null
Check 'N-10/template' ((Test-Path -LiteralPath (Join-Path $n10 'proj\main.jde') -PathType Leaf) -and (Bytes-Equal (Read-Bytes (Join-Path $n10 'proj\main.jde')) $script:TemplateBytes)) 'N-10: proj\main.jde is the template'
Test-Names 'N-10/entries' 'N-10: proj contains only main.jde' (Join-Path $n10 'proj') @('main.jde') | Out-Null

# N-11 ..\sibling relative to the caller cwd
$n11 = New-CaseDir 'N11'
$here = Join-Path $n11 'parent\here'
[void](New-Item -ItemType Directory -Path $here -Force)
$before = @(Get-Snapshot $here)
$r = Invoke-Cli -CliArgs @('new', '..\sibling') -Cwd $here
Test-Exact 'N-11/new' 'N-11: new ..\sibling from parent\here resolves relative to the caller cwd and echoes the token' $r 0 (Block-C '..\sibling') '' | Out-Null
Check 'N-11/template' ((Test-Path -LiteralPath (Join-Path $n11 'parent\sibling\main.jde') -PathType Leaf) -and (Bytes-Equal (Read-Bytes (Join-Path $n11 'parent\sibling\main.jde')) $script:TemplateBytes)) 'N-11: parent\sibling\main.jde is the template'
Test-Names 'N-11/sibling' 'N-11: parent\sibling contains only main.jde' (Join-Path $n11 'parent\sibling') @('main.jde') | Out-Null
Test-Snap 'N-11/here' 'N-11: parent\here unchanged' $here $before | Out-Null
Say ''

# ===========================================================================
# I - init
# ===========================================================================
Say '---------------- I: jadeer init ----------------'

# I-01
$i01 = New-CaseDir 'I01'
$r = Invoke-Cli -CliArgs @('init') -Cwd $i01
Test-Exact 'I-01/init' 'I-01: jadeer init (no path) in empty cwd: initialized block for "."' $r 0 (Block-I '.') '' | Out-Null
Test-Names 'I-01/entries' 'I-01: cwd contains only main.jde' $i01 @('main.jde') | Out-Null
$script:I01Main = Read-Bytes (Join-Path $i01 'main.jde')
Check 'I-01/template' ((Bytes-Equal $script:I01Main $script:TemplateBytes) -and ((Sha256-Hex $script:I01Main) -ceq $script:TemplateSha)) 'I-01: main.jde is the 90-byte template'
$snap = @(Get-Snapshot $i01)
$r = Invoke-Cli -CliArgs @('run', 'main.jde') -Cwd $i01
Test-Exact 'I-01/run' 'I-01: run of the init template prints Hello, Jadeer!' $r 0 $script:HelloOut '' | Out-Null
Test-Snap 'I-01/run-no-jbc' 'I-01: run leaves no .jbc/temp file behind' $i01 $snap | Out-Null
# F-06 second source: I-01 template bytes
$f06ok2 = ((Bytes-Equal $script:I01Main $script:TemplateBytes) -and ($script:I01Main.Length -eq 90) -and (-not ($script:I01Main -contains 0x0D)) -and ($script:I01Main[0] -ne 0xEF) -and (($script:Utf8.GetString($script:I01Main) -split "`n")[3] -eq '    print("Hello, Jadeer!")'))
Check 'F-06/I-01' $f06ok2 'F-06: I-01 main.jde: 90B, template SHA-256, no BOM, no CR, 4-space indented line 4'

# I-02 existing empty dir, plain name and trailing separator
$i02 = New-CaseDir 'I02'
[void](New-Item -ItemType Directory -Path (Join-Path $i02 'empty'))
$r = Invoke-Cli -CliArgs @('init', 'empty') -Cwd $i02
Test-Exact 'I-02/plain' 'I-02: init empty (existing empty dir) succeeds with the initialized block' $r 0 (Block-I 'empty') '' | Out-Null
Test-Names 'I-02/plain-entries' 'I-02: empty contains only main.jde' (Join-Path $i02 'empty') @('main.jde') | Out-Null
$i02b = New-CaseDir 'I02b'
[void](New-Item -ItemType Directory -Path (Join-Path $i02b 'empty'))
$r = Invoke-Cli -CliArgs @('init', 'empty\') -Cwd $i02b
Test-Exact 'I-02/trailing' 'I-02: init empty\ echoes the trailing separator in the initialized block' $r 0 (Block-I 'empty\') '' | Out-Null
Check 'I-02/trailing-template' (Bytes-Equal (Read-Bytes (Join-Path $i02b 'empty\main.jde')) $script:TemplateBytes) 'I-02: empty\main.jde is the template'

# I-03 busy directory with arbitrary existing content
$i03 = New-CaseDir 'I03'
$busy = Join-Path $i03 'busy'
[void](New-Item -ItemType Directory -Path (Join-Path $busy 'sub') -Force)
[void](New-Item -ItemType Directory -Path (Join-Path $busy '.git') -Force)
Write-TextFile (Join-Path $busy 'notes.txt') 'notes-123'
Write-TextFile (Join-Path $busy '.keep') ''
Write-TextFile (Join-Path $busy 'sub\deep.txt') 'deep'
Write-TextFile (Join-Path $busy '.git\config') '[core]'
Write-TextFile (Join-Path $busy '.gitignore') 'ignored'
Write-TextFile (Join-Path $busy 'README.md') '# readme'
$before = @(Get-Snapshot $busy)
$r = Invoke-Cli -CliArgs @('init', 'busy') -Cwd $i03
Test-Exact 'I-03/init' 'I-03: init on a busy directory (existing files, hidden files, .git, subdir) succeeds' $r 0 (Block-I 'busy') '' | Out-Null
$after = @(Get-Snapshot $busy)
$mainLine = 'F main.jde 90 ' + $script:TemplateSha
$afterWithoutMain = @($after | Where-Object { $_ -ne $mainLine })
Check 'I-03/only-main-added' ((Snapshot-Equal $before $afterWithoutMain) -and (@($after | Where-Object { $_ -eq $mainLine }).Count -eq 1)) 'I-03: the only change is the new main.jde (existing entries byte-identical, .git untouched)' ('before=[' + ($before -join '; ') + '] after=[' + ($after -join '; ') + ']')

# I-04 absolute Unicode directory with an existing file
$i04 = New-CaseDir 'I04'
$w1 = Chars @(0x9879, 0x76EE, 0x20, 0x7A7A, 0x95F4)      # xiang-mu SPACE kong-jian
$w2 = Chars @(0x5DF2, 0x6709, 0x20, 0x6587, 0x4EF6)      # yi-you SPACE wen-jian
$i04abs = Join-Path (Join-Path $i04 $w1) $w2
[void](New-Item -ItemType Directory -Path $i04abs -Force)
Write-TextFile (Join-Path $i04abs 'notes.md') 'existing'
$before = @(Get-Snapshot $i04abs)
$r = Invoke-Cli -CliArgs @('init', $i04abs) -Cwd $i04
Test-Exact 'I-04/init' 'I-04: init with an absolute Unicode/space path echoes the raw path in the initialized block' $r 0 (Block-I $i04abs) '' | Out-Null
$after = @(Get-Snapshot $i04abs)
Check 'I-04/only-main-added' (Snapshot-Equal $before @($after | Where-Object { $_ -notlike 'F main.jde *' })) 'I-04: only main.jde was added; existing file unchanged' (Snapshot-Diff $before $after)
$r = Invoke-Cli -CliArgs @('run', 'main.jde') -Cwd $i04abs
Test-Exact 'I-04/run' 'I-04: run in the Unicode/space directory prints Hello, Jadeer!' $r 0 $script:HelloOut '' | Out-Null

# I-05 target directory missing -> never create directories
$i05 = New-CaseDir 'I05'
$before = @(Get-Snapshot $i05)
$r = Invoke-Cli -CliArgs @('init', 'missing') -Cwd $i05
Test-Exact 'I-05/missing' 'I-05: init missing: exact project-directory-not-found error, exit 3' $r 3 '' (Err-Line 'project directory not found: missing') | Out-Null
$r = Invoke-Cli -CliArgs @('init', 'no\such\dir') -Cwd $i05
Test-Exact 'I-05/nested' 'I-05: init no\such\dir: exact project-directory-not-found error, exit 3' $r 3 '' (Err-Line 'project directory not found: no\such\dir') | Out-Null
Test-Snap 'I-05/no-dirs' 'I-05: init created no directories at all' $i05 $before | Out-Null

# I-06 file target
$i06 = New-CaseDir 'I06'
Write-TextFile (Join-Path $i06 'target') 'KEEP'
$before = @(Get-Snapshot $i06)
$r = Invoke-Cli -CliArgs @('init', 'target') -Cwd $i06
Test-Exact 'I-06' 'I-06: init on an existing regular file: exact not-a-directory error, exit 3' $r 3 '' (Err-Line 'project path is not a directory: target') | Out-Null
Test-Snap 'I-06/unchanged' 'I-06: file and cwd unchanged' $i06 $before | Out-Null

# I-07 repeated init is an exact-bytes no-op
$i07 = New-CaseDir 'I07'
$fresh = Join-Path $i07 'fresh'
[void](New-Item -ItemType Directory -Path $fresh)
$r = Invoke-Cli -CliArgs @('init', 'fresh') -Cwd $i07
Test-Exact 'I-07/first' 'I-07: first init fresh creates main.jde' $r 0 (Block-I 'fresh') '' | Out-Null
$snapFresh = @(Get-Snapshot $fresh)
$r = Invoke-Cli -CliArgs @('init', 'fresh') -Cwd $i07
Test-Exact 'I-07/repeat-fresh' 'I-07: second init fresh is a no-op: single already-initialized line, exit 0' $r 0 (Block-A 'fresh') '' | Out-Null
Test-Snap 'I-07/repeat-fresh-snap' 'I-07: repeat init fresh changes nothing' $fresh $snapFresh | Out-Null
$r = Invoke-Cli -CliArgs @('init') -Cwd $fresh
Test-Exact 'I-07/dot' 'I-07: init (no path) inside fresh is a no-op echoing "."' $r 0 (Block-A '.') '' | Out-Null
Test-Snap 'I-07/dot-snap' 'I-07: init . changes nothing' $fresh $snapFresh | Out-Null
$r = Invoke-Cli -CliArgs @('new', 'made') -Cwd $i07
Test-Exact 'I-07/new-made' 'I-07 setup: new made creates the project' $r 0 (Block-C 'made') '' | Out-Null
$snapMade = @(Get-Snapshot (Join-Path $i07 'made'))
$r = Invoke-Cli -CliArgs @('init', 'made') -Cwd $i07
Test-Exact 'I-07/made' 'I-07: init on a directory created by new is a no-op' $r 0 (Block-A 'made') '' | Out-Null
Test-Snap 'I-07/made-snap' 'I-07: init made changes nothing' (Join-Path $i07 'made') $snapMade | Out-Null
Check 'I-07/template' (Bytes-Equal (Read-Bytes (Join-Path $fresh 'main.jde')) $script:TemplateBytes) 'I-07: main.jde remains the template'

# I-08 existing main.jde with different content -> conflict, never overwritten
$i08 = New-CaseDir 'I08'
$edited = Join-Path $i08 'edited'
$crlf = Join-Path $i08 'crlf'
$extra = Join-Path $i08 'extra'
[void](New-Item -ItemType Directory -Path $edited); [void](New-Item -ItemType Directory -Path $crlf); [void](New-Item -ItemType Directory -Path $extra)
Write-TextFile (Join-Path $edited 'main.jde') ('# custom' + $script:LF)
$crlfText = $script:TemplateText.Replace($script:LF, "`r`n")
Write-TextFile (Join-Path $crlf 'main.jde') $crlfText
Write-TextFile (Join-Path $extra 'main.jde') ($script:TemplateText + $script:LF)
$before = @(Get-Snapshot $i08)
$r = Invoke-Cli -CliArgs @('init', 'edited') -Cwd $i08
Test-Exact 'I-08/edited' 'I-08a: different content: exact conflict line, exit 3' $r 3 '' (Err-Line 'main.jde already exists with different content: edited\main.jde') | Out-Null
$r = Invoke-Cli -CliArgs @('init', 'crlf') -Cwd $i08
Test-Exact 'I-08/crlf' 'I-08b: CRLF variant (94 bytes) is different content: exact conflict line, exit 3' $r 3 '' (Err-Line 'main.jde already exists with different content: crlf\main.jde') | Out-Null
$r = Invoke-Cli -CliArgs @('init', 'extra') -Cwd $i08
Test-Exact 'I-08/extra' 'I-08c: template plus one LF (91 bytes) is different content: exact conflict line, exit 3' $r 3 '' (Err-Line 'main.jde already exists with different content: extra\main.jde') | Out-Null
$r = Invoke-Cli -CliArgs @('init', 'crlf') -Cwd $i08
Test-Exact 'I-08/crlf-repeat' 'I-08: repeated init on the CRLF conflict still fails identically (no self-healing)' $r 3 '' (Err-Line 'main.jde already exists with different content: crlf\main.jde') | Out-Null
Test-Snap 'I-08/unchanged' 'I-08: all conflicting main.jde files and directories are byte-unchanged' $i08 $before | Out-Null

# I-09 main.jde is a directory / unreadable
$i09 = New-CaseDir 'I09'
$weird = Join-Path $i09 'weird'
[void](New-Item -ItemType Directory -Path (Join-Path $weird 'main.jde') -Force)
Write-TextFile (Join-Path $weird 'main.jde\x.txt') 'x'
$before = @(Get-Snapshot $weird)
$r = Invoke-Cli -CliArgs @('init', 'weird') -Cwd $i09
Test-Err 'I-09' 'I-09: main.jde is a directory: single-line cannot-read-main.jde error, exit 3' $r 3 'jadeer: error: cannot read main.jde: weird\main.jde' | Out-Null
Test-Snap 'I-09/unchanged' 'I-09: main.jde\x.txt and everything else unchanged' $weird $before | Out-Null

# I-10 isolated root via subst
$i10 = New-CaseDir 'I10'
$letter = ''
$used = @([IO.DriveInfo]::GetDrives() | ForEach-Object { $_.Name.Substring(0, 1).ToUpper() })
foreach ($code in 90..68) { if ($used -notcontains [string][char]$code) { $letter = [string][char]$code; break } }
if (-not $letter) { Add-Skip 'I-10' 'no free drive letter for an isolated subst root' }
else {
    $rootmount = Join-Path $i10 'rootmount'
    [void](New-Item -ItemType Directory -Path $rootmount)
    $substExe = Join-Path $env:SystemRoot 'System32\subst.exe'
    $s = Invoke-Exe -Exe $substExe -ArgList @(($letter + ':'), $rootmount) -Cwd $i10
    if ($s.ExitCode -ne 0) { Add-Skip 'I-10' ('subst failed: ' + (Show $s.Stderr)) }
    else {
        try {
            $root = $letter + ':\'
            if (-not (Test-Path -LiteralPath $root)) { Add-Skip 'I-10' 'subst drive not visible' }
            else {
                $before = @(Get-Snapshot $rootmount)
                $r = Invoke-Cli -CliArgs @('init', $root) -Cwd $i10
                Test-Exact 'I-10' 'I-10: init <isolated root> refused with the exact filesystem-root error, exit 3' $r 3 '' (Err-Line ('refusing to initialize a filesystem root: ' + $root)) | Out-Null
                Test-Snap 'I-10/root-unchanged' 'I-10: isolated root contains no main.jde and is unchanged' $rootmount $before | Out-Null
            }
        } finally {
            [void](Invoke-Exe -Exe $substExe -ArgList @(($letter + ':'), '/D') -Cwd $i10)
        }
    }
}

# Extra host-semantics check: Windows is case-insensitive for main.jde
$ix = New-CaseDir 'Ix'
$caseSame = Join-Path $ix 'casesame'
[void](New-Item -ItemType Directory -Path $caseSame)
Write-BytesFile (Join-Path $caseSame 'MAIN.JDE') $script:TemplateBytes
$before = @(Get-Snapshot $caseSame)
$r = Invoke-Cli -CliArgs @('init', 'casesame') -Cwd $ix
Test-Exact 'I-extra/casefold-noop' 'Windows case-fold: existing MAIN.JDE equal to the template is an exact-bytes no-op; file not renamed' $r 0 (Block-A 'casesame') '' | Out-Null
Test-Snap 'I-extra/casefold-snap' 'case-folded no-op changes nothing (MAIN.JDE keeps its name)' $caseSame $before | Out-Null
$caseDiff = Join-Path $ix 'casediff'
[void](New-Item -ItemType Directory -Path $caseDiff)
Write-TextFile (Join-Path $caseDiff 'Main.jde') ('# custom' + $script:LF)
$before = @(Get-Snapshot $caseDiff)
$r = Invoke-Cli -CliArgs @('init', 'casediff') -Cwd $ix
Test-Exact 'I-extra/casefold-conflict' 'Windows case-fold: Main.jde with different bytes is a conflict whose message names the lower-case main.jde display' $r 3 '' (Err-Line 'main.jde already exists with different content: casediff\main.jde') | Out-Null
Test-Snap 'I-extra/casefold-conflict-snap' 'case-folded conflict leaves Main.jde untouched' $caseDiff $before | Out-Null
Say ''

# ===========================================================================
# F - failure, atomicity, permissions
# ===========================================================================
Say '---------------- F: failure / atomicity / permissions ----------------'

# F-01 usage errors never touch the filesystem (batch)
$f01 = New-CaseDir 'F01'
$before = @(Get-Snapshot $f01)
$usageCmds = @(
    @('new'),
    @('new', ''),
    @('init', ''),
    @('new', 'a', 'b'),
    @('new', '--force'),
    @('new', '-'),
    @('init', '--bogus'),
    @('new', '--', 'x'),
    @('new', '-myproj')
)
foreach ($argv in $usageCmds) {
    $r = Invoke-Cli -CliArgs $argv -Cwd $f01
    $et = Err-Text $r
    $ok = ($r.ExitCode -eq 2) -and ($r.Stdout.Length -eq 0) -and $et.StartsWith('jadeer: usage error: ') -and $et.EndsWith("Try 'jadeer --help' for more information.`n")
    Check ('F-01/' + ($argv -join ' ')) $ok ('F-01: usage error, exit 2, empty stdout, two-line usage block, no filesystem change: jadeer ' + ($argv -join ' ')) ('exit=' + $r.ExitCode + ' stdout=' + (Show $r.Stdout) + ' stderr=' + (Show $r.Stderr))
}
Test-Snap 'F-01/no-fs' 'F-01: batch of usage-error commands leaves the scratch cwd empty' $f01 $before | Out-Null

# F-02 new below an unwritable parent (ACL deny write)
$f02 = New-CaseDir 'F02'
$unwritable = Join-Path $f02 'unwritable'
[void](New-Item -ItemType Directory -Path $unwritable)
$before = @(Get-Snapshot $f02)
$icacls = Join-Path $env:SystemRoot 'System32\icacls.exe'
if (-not (Test-Path -LiteralPath $icacls -PathType Leaf)) { Add-Skip 'F-02' 'icacls.exe not available to construct a deny-write ACL' }
else {
    $user = [System.Security.Principal.WindowsIdentity]::GetCurrent().Name
    $denied = $false
    try {
        $d = Invoke-Exe -Exe $icacls -ArgList @($unwritable, '/deny', ($user + ':(W)')) -Cwd $f02
        if ($d.ExitCode -ne 0) { Add-Skip 'F-02' ('icacls /deny failed (exit ' + $d.ExitCode + '): cannot construct the condition reliably') }
        else {
            $denied = $true
            $effective = $false
            $probe = Join-Path $unwritable 'probe-deny-write.tmp'
            try { [IO.File]::WriteAllText($probe, 'x'); Remove-Item -LiteralPath $probe -Force -ErrorAction SilentlyContinue } catch { $effective = $true }
            if (-not $effective) { Add-Skip 'F-02' 'deny-write ACE did not prevent file creation for this account/token' }
            else {
                $r = Invoke-Cli -CliArgs @('new', 'unwritable\child') -Cwd $f02
                try { [void](Invoke-Exe -Exe $icacls -ArgList @($unwritable, '/remove:d', $user) -Cwd $f02) } catch { }
                $denied = $false
                Test-Err 'F-02' 'F-02: new unwritable\child under an ACL-deny-write parent: exit 3, empty stdout, single jadeer: error: line' $r 3 'jadeer: error: cannot create project directory: ' | Out-Null
                Test-Names 'F-02/no-child' 'F-02: unwritable contains no new entries' $unwritable @() | Out-Null
                Test-Snap 'F-02/no-residue' 'F-02: no residue is left behind' $f02 $before | Out-Null
            }
        }
    } finally {
        if ($denied) { try { [void](Invoke-Exe -Exe $icacls -ArgList @($unwritable, '/remove:d', $user) -Cwd $f02) } catch { } }
    }
}

# F-03 init in a readable but unwritable directory
$f03 = New-CaseDir 'F03'
$ro = Join-Path $f03 'ro'
[void](New-Item -ItemType Directory -Path $ro)
Write-TextFile (Join-Path $ro 'keep.txt') ('KEEP' + $script:LF)
$before = @(Get-Snapshot $ro)
if (-not (Test-Path -LiteralPath $icacls -PathType Leaf)) { Add-Skip 'F-03' 'icacls.exe not available to construct a deny-write ACL' }
else {
    $user = [System.Security.Principal.WindowsIdentity]::GetCurrent().Name
    $denied = $false
    try {
        $d = Invoke-Exe -Exe $icacls -ArgList @($ro, '/deny', ($user + ':(W)')) -Cwd $f03
        if ($d.ExitCode -ne 0) { Add-Skip 'F-03' ('icacls /deny failed (exit ' + $d.ExitCode + '): cannot construct the condition reliably') }
        else {
            $denied = $true
            $effective = $false
            $probe = Join-Path $ro 'probe-deny-write.tmp'
            try { [IO.File]::WriteAllText($probe, 'x'); Remove-Item -LiteralPath $probe -Force -ErrorAction SilentlyContinue } catch { $effective = $true }
            if (-not $effective) { Add-Skip 'F-03' 'deny-write ACE did not prevent file creation for this account/token' }
            else {
                $r = Invoke-Cli -CliArgs @('init', 'ro') -Cwd $f03
                $msg = Err-Text $r
                try { [void](Invoke-Exe -Exe $icacls -ArgList @($ro, '/remove:d', $user) -Cwd $f03) } catch { }
                $denied = $false
                $single = $false
                if ($msg.EndsWith("`n")) { $single = -not $msg.Substring(0, $msg.Length - 1).Contains("`n") }
                $ok = ($r.ExitCode -eq 3) -and ($r.Stdout.Length -eq 0) -and $msg.StartsWith('jadeer: error: ') -and $single
                Check 'F-03' $ok 'F-03: init in a readable but ACL-non-writable directory: exit 3, empty stdout, single jadeer: error: line, no main.jde' ('exit=' + $r.ExitCode + ' stdout=' + (Show $r.Stdout) + ' stderr=' + (Show $r.Stderr))
                Test-Names 'F-03/entries' 'F-03: ro only still has keep.txt (no main.jde, no half-written file)' $ro @('keep.txt') | Out-Null
                Test-Snap 'F-03/unchanged' 'F-03: ro snapshot (keep.txt bytes) unchanged' $ro $before | Out-Null
            }
        }
    } finally {
        if ($denied) { try { [void](Invoke-Exe -Exe $icacls -ArgList @($ro, '/remove:d', $user) -Cwd $f03) } catch { } }
    }
}

# F-04 rollback fault injection (white-box target from the fresh build)
if ($script:BuildDir -and (Test-Path -LiteralPath (Join-Path $script:BuildDir 'test_jadeer_project_commands.exe') -PathType Leaf)) {
    $r = Invoke-Exe -Exe (Join-Path $script:BuildDir 'test_jadeer_project_commands.exe') -ArgList @() -Cwd $script:Work
    $ot = Out-Text $r
    Write-BytesFile (Join-Path $script:Work 'f04-whitebox.log') $r.Stdout
    $ok = ($r.ExitCode -eq 0) -and ($ot -match 'ALL (\d+) assertions passed')
    Check 'F-04' $ok 'F-04: fresh-built white-box rollback test (test_jadeer_project_commands.exe) passes its injected write/mkdir failure cases' ('exit=' + $r.ExitCode + ' stdout=' + (Show $r.Stdout) + ' stderr=' + (Show $r.Stderr))
} else {
    Add-Skip 'F-04' 'fresh build dir / test_jadeer_project_commands.exe not supplied on this invocation'
}

# F-05 code-review-only row (no nondeterministic race injection)
Add-Skip 'F-05' 'code-review-only row (no non-deterministic race injection); static evidence recorded: project writes use plat_write_new_file exclusivity (CREATE_NEW / O_CREAT|O_EXCL), no rename-over-existing path'

Say ''
# ===========================================================================
# U - Unicode self-contained distribution (ADR v1.0)
# ===========================================================================
Say '---------------- U: Unicode self-contained distribution (ADR) ----------------'

function New-TrioCopy([string]$dir) {
    [void](New-Item -ItemType Directory -Path $dir -Force)
    Copy-Item -LiteralPath $script:JadeerPath -Destination (Join-Path $dir 'jadeer.exe')
    Copy-Item -LiteralPath $script:VmPath -Destination (Join-Path $dir 'jadeer-vm.exe')
    Copy-Item -LiteralPath $script:Stage1Path -Destination (Join-Path $dir 'stage1.jbc')
    return $dir
}
function Invoke-DirectVmCompile([string]$dir, [string]$src, [string]$outJbc, [string]$diag = '') {
    $argv = @('stage1.jbc', '--entry', 'main', '--max-steps', 'unlimited', '--max-depth', 'unlimited', '--max-stack-slots', 'unlimited', '--', $src, '--emit-jbc', $outJbc)
    if ($diag) { $argv += @('--diagnostics-json', $diag) }
    return (Invoke-Exe -Exe (Join-Path $dir 'jadeer-vm.exe') -ArgList $argv -Cwd $dir)
}

$usrc = New-CaseDir 'Usrc'
$uni = Join-Path $usrc 'uni.jde'
Write-TextFile $uni ((@('func main() -> void:', '    print("hi \u4F60")') -join $script:LF) + $script:LF)
$hiOut = ('hi ' + $script:U4F60 + $script:LF)
$hello = Join-Path $usrc 'hello.jde'
Write-TextFile $hello ((@('func main() -> void:', '    print("Hello, Jadeer!")') -join $script:LF) + $script:LF)
$u08 = Join-Path $usrc 'u08.jde'
Write-TextFile $u08 ((@(
    'from std.fs import read_text',
    'from std.bytes import fnv1a64',
    'from std.text import utf8_bytes',
    '',
    'func main() -> void:',
    '    var s: String = read_text("compiler/src/lexer/unicode_scalars.txt")',
    '    print(len(s))',
    '    print(fnv1a64(utf8_bytes(s)))'
) -join $script:LF) + $script:LF)
$u09 = Join-Path $usrc 'u09.jde'
Write-TextFile $u09 ((@(
    'func main() -> void:',
    '    print("\u0041")',
    '    print("\u4F60")',
    '    print("\U0001F600")',
    '    print(len("\u0000"))',
    '    print("\x41")'
) -join $script:LF) + $script:LF)
$elsewhere = Join-Path $usrc 'elsewhere'
[void](New-Item -ItemType Directory -Path $elsewhere)
Write-TextFile (Join-Path $usrc 'README-note.txt') 'elsewhere is an unrelated empty-ish cwd'

# U-01 iso cwd check/run
$r = Invoke-Cli -CliArgs @('check', $uni) -Cwd $script:Iso
Test-Exact 'U-01/check' 'U-01: iso cwd, check of uni.jde (contains \u4F60): exit 0, exact check-ok line with the absolute entry path, stderr empty' $r 0 ($script:CheckOkPrefix + $uni + $script:LF) '' | Out-Null
$r = Invoke-Cli -CliArgs @('run', $uni) -Cwd $script:Iso
Test-Exact 'U-01/run' 'U-01: iso cwd, run of uni.jde prints hi <U+4F60> (UTF-8), exit 0, stderr empty' $r 0 $hiOut '' | Out-Null

# U-02 unrelated cwd: check/run/build
$r = Invoke-Cli -CliArgs @('check', $uni) -Cwd $elsewhere
Test-Exact 'U-02/check' 'U-02: from an unrelated cwd, check of the absolute uni.jde succeeds' $r 0 ($script:CheckOkPrefix + $uni + $script:LF) '' | Out-Null
$r = Invoke-Cli -CliArgs @('run', $uni) -Cwd $elsewhere
Test-Exact 'U-02/run' 'U-02: from an unrelated cwd, run of the absolute uni.jde prints hi <U+4F60>' $r 0 $hiOut '' | Out-Null
$outJbc = Join-Path $usrc 'uni-build.jbc'
$r = Invoke-Cli -CliArgs @('build', $uni, '-o', $outJbc) -Cwd $elsewhere
Test-Exact 'U-02/build' 'U-02: from an unrelated cwd, build -o <out>.jbc succeeds with the built line' $r 0 ('jadeer: built ' + $outJbc + $script:LF) '' | Out-Null
$r = Invoke-Vm -CliArgs @($outJbc) -Cwd $elsewhere
Test-Exact 'U-02/run-built' 'U-02: the built artifact runs on the candidate VM and prints hi <U+4F60>' $r 0 $hiOut '' | Out-Null

# U-03 three-file new -> run / init -> run
$uw = New-CaseDir 'Uwork'
$uwork = Join-Path $uw 'work'
[void](New-Item -ItemType Directory -Path $uwork)
$r = Invoke-Cli -CliArgs @('new', 'demo') -Cwd $uwork
Test-Exact 'U-03/new' 'U-03: iso (three files only) jadeer new demo in a fresh work dir: exact created block' $r 0 (Block-C 'demo') '' | Out-Null
$r = Invoke-Cli -CliArgs @('run', 'main.jde') -Cwd (Join-Path $uwork 'demo')
Test-Exact 'U-03/run' 'U-03: cd demo; jadeer run main.jde prints Hello, Jadeer! exit 0, stderr empty (three-file toolchain, no source root)' $r 0 $script:HelloOut '' | Out-Null
[void](New-Item -ItemType Directory -Path (Join-Path $uwork 'existing'))
$r = Invoke-Cli -CliArgs @('init', 'existing') -Cwd $uwork
Test-Exact 'U-03/init' 'U-03: init of an existing empty dir succeeds with the exact initialized block' $r 0 (Block-I 'existing') '' | Out-Null
$r = Invoke-Cli -CliArgs @('run', 'main.jde') -Cwd (Join-Path $uwork 'existing')
Test-Exact 'U-03/run-after-init' 'U-03: the init-created template also runs and prints Hello, Jadeer!' $r 0 $script:HelloOut '' | Out-Null

# U-04 multi-module project mode with a Unicode escape in a module
$p04 = Join-Path $uw 'u04proj'
[void](New-Item -ItemType Directory -Path (Join-Path $p04 'app') -Force)
[void](New-Item -ItemType Directory -Path (Join-Path $p04 'lib') -Force)
Write-TextFile (Join-Path $p04 'lib\util.jde') ((@('func greeting() -> String:', '    return "hi \u4F60"') -join $script:LF) + $script:LF)
Write-TextFile (Join-Path $p04 'app\main.jde') ((@('from lib.util import greeting', '', 'func main() -> void:', '    print(greeting())') -join $script:LF) + $script:LF)
$p04main = Join-Path $p04 'app\main.jde'
$r = Invoke-Cli -CliArgs @('run', $p04main, '--sema-root', $p04) -Cwd $script:Iso
Test-Exact 'U-04/run' 'U-04: project mode (--sema-root) with a \u escape in an imported module runs from iso cwd and prints hi <U+4F60>' $r 0 $hiOut '' | Out-Null
$r = Invoke-Cli -CliArgs @('check', $p04main, '--sema-root', $p04) -Cwd $elsewhere
Test-Exact 'U-04/check' 'U-04: project mode check from an unrelated cwd succeeds with the check-ok line and no stderr' $r 0 ($script:CheckOkPrefix + $p04main + $script:LF) '' | Out-Null

# U-05 direct jadeer-vm compile from iso cwd and from an unrelated cwd
$out5 = Join-Path $usrc 'uni-vm-iso.jbc'
$diag5 = Join-Path $usrc 'uni-vm-iso.json'
$r = Invoke-DirectVmCompile $script:Iso $uni $out5 $diag5
$ot = Out-Text $r
$diagOk = $false
if (Test-Path -LiteralPath $diag5) { try { $dj = Get-Content -LiteralPath $diag5 -Raw -Encoding UTF8 | ConvertFrom-Json; $diagOk = ($dj.schemaVersion -eq 1) -and ($dj.ok -eq $true) } catch { } }
$ok = ($r.ExitCode -eq 0) -and ($r.Stderr.Length -eq 0) -and $ot.Contains('JBC: wrote') -and (Test-Path -LiteralPath $out5 -PathType Leaf) -and ((Get-Item -LiteralPath $out5).Length -gt 0) -and $diagOk
Check 'U-05/iso' $ok 'U-05: direct jadeer-vm (iso cwd, relative stage1.jbc) compiles uni.jde: exit 0, stderr empty, JBC: wrote, valid .jbc and diagnostics JSON produced' ('exit=' + $r.ExitCode + ' stdout=' + (Show $r.Stdout) + ' stderr=' + (Show $r.Stderr) + ' diagOk=' + $diagOk)
$r = Invoke-Vm -CliArgs @($out5) -Cwd $elsewhere
Test-Exact 'U-05/run-iso' 'U-05: running the directly emitted jbc prints hi <U+4F60>' $r 0 $hiOut '' | Out-Null
$out5b = Join-Path $usrc 'uni-vm-elsewhere.jbc'
$diag5b = Join-Path $usrc 'uni-vm-elsewhere.json'
$args5b = @($script:Stage1Path, '--entry', 'main', '--max-steps', 'unlimited', '--max-depth', 'unlimited', '--max-stack-slots', 'unlimited', '--', $uni, '--emit-jbc', $out5b, '--diagnostics-json', $diag5b)
$r = Invoke-Exe -Exe $script:VmPath -ArgList $args5b -Cwd $elsewhere
$ok = ($r.ExitCode -eq 0) -and ($r.Stderr.Length -eq 0) -and (Out-Text $r).Contains('JBC: wrote') -and (Test-Path -LiteralPath $out5b -PathType Leaf)
Check 'U-05/elsewhere' $ok 'U-05 extra: direct jadeer-vm with an unrelated cwd and absolute stage1/source/out paths also compiles uni.jde (no compiler/src in cwd)' ('exit=' + $r.ExitCode + ' stdout=' + (Show $r.Stdout) + ' stderr=' + (Show $r.Stderr))
$r = Invoke-Vm -CliArgs @($out5b) -Cwd $script:Iso
Test-Exact 'U-05/run-elsewhere' 'U-05 extra: the emitted jbc runs and prints hi <U+4F60>' $r 0 $hiOut '' | Out-Null

# U-06 real file wins (full table; and a 1-byte X file proving the synthesized table is not used)
$u06a = New-TrioCopy (Join-Path $uw 'u06-real')
[void](New-Item -ItemType Directory -Path (Join-Path $u06a 'compiler\src\lexer') -Force)
Copy-Item -LiteralPath (Join-Path $script:Repo 'compiler\src\lexer\unicode_scalars.txt') -Destination (Join-Path $u06a 'compiler\src\lexer\unicode_scalars.txt')
$out6a = Join-Path $u06a 'out.jbc'
$r = Invoke-DirectVmCompile $u06a $uni $out6a
$ok = ($r.ExitCode -eq 0) -and ($r.Stderr.Length -eq 0) -and ((Out-Text $r).Contains('JBC: wrote')) -and (Test-Path -LiteralPath $out6a -PathType Leaf)
Check 'U-06/real-full' $ok 'U-06a: with the real full unicode_scalars.txt in cwd, direct VM compile succeeds as before (real file path, exit 0, JBC written)' ('exit=' + $r.ExitCode + ' stdout=' + (Show $r.Stdout) + ' stderr=' + (Show $r.Stderr))
$r = Invoke-Exe -Exe (Join-Path $u06a 'jadeer-vm.exe') -ArgList @($out6a) -Cwd $u06a
Test-Exact 'U-06/real-full-run' 'U-06a: the program compiled against the real table prints hi <U+4F60>' $r 0 $hiOut '' | Out-Null
$u06b = New-TrioCopy (Join-Path $uw 'u06-x')
[void](New-Item -ItemType Directory -Path (Join-Path $u06b 'compiler\src\lexer') -Force)
Write-TextFile (Join-Path $u06b 'compiler\src\lexer\unicode_scalars.txt') 'X'
$out6b = Join-Path $u06b 'out.jbc'
$r = Invoke-DirectVmCompile $u06b $uni $out6b
$ok = ($r.ExitCode -eq 0) -and ($r.Stderr.Length -eq 0) -and (Test-Path -LiteralPath $out6b -PathType Leaf)
Check 'U-06/real-X-compile' $ok 'U-06b: with a real 1-byte "X" unicode_scalars.txt in cwd, direct VM compile still exits 0 (real file wins over the synthesized 4.38MB table)' ('exit=' + $r.ExitCode + ' stdout=' + (Show $r.Stdout) + ' stderr=' + (Show $r.Stderr))
$r = Invoke-Exe -Exe (Join-Path $u06b 'jadeer-vm.exe') -ArgList @($out6b) -Cwd $u06b
Test-Exact 'U-06/real-X-run' 'U-06b: the X-table program prints "hi " + LF (char_from_codepoint returns empty), proving the real file was used, not the synthesized table' $r 0 ('hi ' + $script:LF) '' | Out-Null

# U-07 real path exists as a directory -> no fallback
$u07 = New-TrioCopy (Join-Path $uw 'u07-dir')
[void](New-Item -ItemType Directory -Path (Join-Path $u07 'compiler\src\lexer\unicode_scalars.txt') -Force)
$out7 = Join-Path $u07 'out.jbc'
$r = Invoke-DirectVmCompile $u07 $uni $out7
$ok = ($r.ExitCode -ne 0) -and ($r.Stderr.Length -gt 0) -and (-not (Test-Path -LiteralPath $out7))
Check 'U-07' $ok 'U-07: real unicode_scalars.txt path exists as a directory: direct VM compile fails (non-zero exit, non-empty stderr) and emits no .jbc; the synthesized table does not mask the error' ('exit=' + $r.ExitCode + ' stdout=' + (Show $r.Stdout) + ' stderr=' + (Show $r.Stderr) + ' outExists=' + (Test-Path -LiteralPath $out7))

# U-08 runtime content check: len + FNV-1a64 of the virtual resource
$r = Invoke-Cli -CliArgs @('run', $u08) -Cwd $script:Iso
Test-Exact 'U-08' 'U-08: fallback resource has len 1112064 and FNV-1a64 10771696169951171557 (in-VM read_text; no escapes needed)' $r 0 ('1112064' + $script:LF + '10771696169951171557' + $script:LF) '' | Out-Null

# U-09 escapes \u \U \x and embedded NUL length
$u09out = ('A' + $script:LF + $script:U4F60 + $script:LF + $script:Emoji + $script:LF + '1' + $script:LF + 'A' + $script:LF)
$r = Invoke-Cli -CliArgs @('run', $u09) -Cwd $script:Iso
Test-Exact 'U-09' 'U-09: \u0041 -> A, \u4F60 -> U+4F60, \U0001F600 -> U+1F600, len("\u0000") -> 1, \x41 -> A (UTF-8 bytes)' $r 0 $u09out '' | Out-Null

# U-10 legacy layout: cwd = repo root, and explicit JADEER_SOURCE_ROOT
$r = Invoke-Cli -CliArgs @('check', $uni) -Cwd $script:Repo
Test-Exact 'U-10/cwd-repo-check' 'U-10: legacy layout (cwd = repo root, real table present): check uni.jde succeeds' $r 0 ($script:CheckOkPrefix + $uni + $script:LF) '' | Out-Null
$r = Invoke-Cli -CliArgs @('run', $uni) -Cwd $script:Repo
Test-Exact 'U-10/cwd-repo-run' 'U-10: legacy layout (cwd = repo root): run uni.jde prints hi <U+4F60>' $r 0 $hiOut '' | Out-Null
$r = Invoke-Cli -CliArgs @('run', $uni) -Cwd $elsewhere -Env @{ JADEER_SOURCE_ROOT = $script:Repo }
Test-Exact 'U-10/env-root-run' 'U-10: explicit JADEER_SOURCE_ROOT = repo (real table): run uni.jde from an unrelated cwd prints hi <U+4F60>' $r 0 $hiOut '' | Out-Null

# U-11 new jadeer + pre-t4 old VM (conditional on an old VM being available)
if (-not $script:OldVmPath) { Add-Skip 'U-11' 'no pre-t4 old jadeer-vm.exe available' }
elseif ((File-Sha $script:OldVmPath) -eq $script:VmSha) { Add-Skip 'U-11' 'old jadeer-vm.exe is byte-identical to the candidate; the old-VM pairing cannot be constructed' }
else {
    $u11 = Join-Path $uw 'u11-oldvm'
    [void](New-Item -ItemType Directory -Path $u11 -Force)
    Copy-Item -LiteralPath $script:JadeerPath -Destination (Join-Path $u11 'jadeer.exe')
    Copy-Item -LiteralPath $script:OldVmPath -Destination (Join-Path $u11 'jadeer-vm.exe')
    Copy-Item -LiteralPath $script:Stage1Path -Destination (Join-Path $u11 'stage1.jbc')
    $j11 = Join-Path $u11 'jadeer.exe'
    $diag11 = Join-Path $u11 'diag.json'
    $r = Invoke-Exe -Exe $j11 -ArgList @('check', $uni, '--diagnostics-json', $diag11) -Cwd $u11
    $et = Err-Text $r
    $ok = ($r.ExitCode -eq 3) -and ($r.Stdout.Length -eq 0) -and $et.StartsWith('jadeer: error: ') -and $et.Contains('compiler failed') -and (-not (Test-Path -LiteralPath $diag11))
    Check 'U-11/old-vm-no-root' $ok 'U-11: new jadeer + pre-t4 old VM + no source root: exit 3, empty stdout, jadeer: error: compiler failed..., no diagnostics JSON emitted' ('exit=' + $r.ExitCode + ' stdout=' + (Show $r.Stdout) + ' stderr=' + (Show $r.Stderr))
    Info ('U-11 stderr: ' + (Show $r.Stderr))
    $r = Invoke-Exe -Exe $j11 -ArgList @('check', $uni) -Cwd $u11 -Env @{ JADEER_SOURCE_ROOT = $script:Repo }
    Test-Exact 'U-11/old-vm-with-root' 'U-11: new jadeer + old VM + valid JADEER_SOURCE_ROOT keeps working: exit 0, exact check-ok line, stderr empty' $r 0 ($script:CheckOkPrefix + $uni + $script:LF) '' | Out-Null
}

# U-12 invalid JADEER_SOURCE_ROOT and missing toolchain files
$diag12 = Join-Path $usrc 'diag12.json'
$r = Invoke-Cli -CliArgs @('check', $uni, '--diagnostics-json', $diag12) -Cwd $elsewhere -Env @{ JADEER_SOURCE_ROOT = (Join-Path $script:Work 'no-such-source-root') }
$et = Err-Text $r
$ok = ($r.ExitCode -eq 3) -and ($r.Stdout.Length -eq 0) -and $et.StartsWith('jadeer: error: ') -and $et.Contains('JADEER_SOURCE_ROOT') -and (-not (Test-Path -LiteralPath $diag12))
Check 'U-12/invalid-root' $ok 'U-12: explicit invalid JADEER_SOURCE_ROOT: exit 3, empty stdout, jadeer: error: naming JADEER_SOURCE_ROOT, no diagnostics JSON written' ('exit=' + $r.ExitCode + ' stdout=' + (Show $r.Stdout) + ' stderr=' + (Show $r.Stderr) + ' diagExists=' + (Test-Path -LiteralPath $diag12))
$u12a = Join-Path $script:IsolationDir 'u12-no-stage1'
[void](New-Item -ItemType Directory -Path $u12a -Force)
Copy-Item -LiteralPath $script:JadeerPath -Destination (Join-Path $u12a 'jadeer.exe')
Copy-Item -LiteralPath $script:VmPath -Destination (Join-Path $u12a 'jadeer-vm.exe')
$r = Invoke-Exe -Exe (Join-Path $u12a 'jadeer.exe') -ArgList @('check', $uni) -Cwd $u12a
$et = Err-Text $r
$ok = ($r.ExitCode -eq 3) -and ($r.Stdout.Length -eq 0) -and $et.StartsWith('jadeer: error: ') -and $et.ToLower().Contains('stage1')
Check 'U-12/missing-stage1' $ok 'U-12: isolated jadeer.exe without stage1.jbc: exit 3, empty stdout, jadeer: error: naming stage1' ('exit=' + $r.ExitCode + ' stdout=' + (Show $r.Stdout) + ' stderr=' + (Show $r.Stderr))
$u12b = Join-Path $script:IsolationDir 'u12-no-vm'
[void](New-Item -ItemType Directory -Path $u12b -Force)
Copy-Item -LiteralPath $script:JadeerPath -Destination (Join-Path $u12b 'jadeer.exe')
Copy-Item -LiteralPath $script:Stage1Path -Destination (Join-Path $u12b 'stage1.jbc')
$r = Invoke-Exe -Exe (Join-Path $u12b 'jadeer.exe') -ArgList @('check', $uni) -Cwd $u12b
$et = Err-Text $r
$ok = ($r.ExitCode -eq 3) -and ($r.Stdout.Length -eq 0) -and $et.StartsWith('jadeer: error: ') -and $et.ToLower().Contains('jadeer-vm')
Check 'U-12/missing-vm' $ok 'U-12: isolated jadeer.exe without jadeer-vm.exe: exit 3, empty stdout, jadeer: error: naming jadeer-vm' ('exit=' + $r.ExitCode + ' stdout=' + (Show $r.Stdout) + ' stderr=' + (Show $r.Stderr))

# U-13 white-box / integration cwd assertions (J2 etc.) via the fresh build
if ($script:BuildDir -and (Test-Path -LiteralPath (Join-Path $script:BuildDir 'test_jadeer_cli_integration.exe') -PathType Leaf) -and (Test-Path -LiteralPath (Join-Path $script:BuildDir 'test_jadeer_fake_vm.exe') -PathType Leaf)) {
    $r = Invoke-Exe -Exe (Join-Path $script:BuildDir 'test_jadeer_cli_integration.exe') -ArgList @($script:JadeerPath, (Join-Path $script:BuildDir 'test_jadeer_fake_vm.exe')) -Cwd $script:BuildDir
    Write-BytesFile (Join-Path $script:Work 'u13-integration.log') $r.Stdout
    $ot = Out-Text $r
    $ok = ($r.ExitCode -eq 0) -and ($ot -match 'all (\d+) checks passed')
    Check 'U-13' $ok 'U-13: fresh-built test_jadeer_cli_integration passes all checks (fake-VM cwd = caller cwd when no source root; env root and ancestor root cases; 242 checks)' ('exit=' + $r.ExitCode + ' stdout=' + (Show $r.Stdout) + ' stderr=' + (Show $r.Stderr))
} else {
    Add-Skip 'U-13' 'fresh build dir / test_jadeer_cli_integration.exe not supplied'
}

# U-14 validate + old .jbc parity
$v1 = Invoke-Exe -Exe $script:JbcToolPath -ArgList @('validate', $script:Stage1Path) -Cwd $script:Work
Test-Exact 'U-14/validate-stage1' 'U-14: fresh jadeer-jbc validate stage1.jbc: exit 0, exact "valid <path>" line, stderr empty' $v1 0 ('valid ' + $script:Stage1Path + $script:LF) '' | Out-Null
if ($script:OldJbcToolPath) {
    $vold = Invoke-Exe -Exe $script:OldJbcToolPath -ArgList @('validate', $script:Stage1Path) -Cwd $script:Work
    $ok = ($vold.ExitCode -eq 0) -and (Bytes-Equal $vold.Stdout $v1.Stdout)
    Check 'U-14/validate-old-tool-equal' $ok 'U-14: pre-change jadeer-jbc validate output on stage1.jbc is byte-identical to the fresh tool'
    $jverOld = Invoke-Exe -Exe $script:OldJbcToolPath -ArgList @('--version') -Cwd $script:Work
    $jverNew = Invoke-Exe -Exe $script:JbcToolPath -ArgList @('--version') -Cwd $script:Work
    $ok = ($jverNew.ExitCode -eq 0) -and (Bytes-Equal $jverNew.Stdout $jverOld.Stdout) -and (Bytes-Equal $jverNew.Stdout (To-Bytes ('jadeer-jbc 0.2.0' + $script:LF)))
    Check 'U-14/jbc-version' $ok 'U-14: jadeer-jbc --version is still exactly jadeer-jbc 0.2.0\n'
}
if ($script:OldVmPath) {
    $nv = Invoke-Vm -CliArgs @('--version') -Cwd $script:Work
    $ov = Invoke-Exe -Exe $script:OldVmPath -ArgList @('--version') -Cwd $script:Work
    $ok = ($nv.ExitCode -eq 0) -and (Bytes-Equal $nv.Stdout $ov.Stdout) -and (Bytes-Equal $nv.Stdout (To-Bytes ('jadeer-vm 0.2.0' + $script:LF)))
    Check 'U-14/vm-version' $ok 'U-14: jadeer-vm --version is still exactly jadeer-vm 0.2.0\n (same as the old VM)'
}
if ($script:OldJadeerPath) {
    $u14dir = Join-Path $usrc 'u14'
    [void](New-Item -ItemType Directory -Path $u14dir -Force)
    $fixturesBuild = @('compiler\fixtures\sample.jde', 'compiler\fixtures\jbc_smoke.jde', 'compiler\fixtures\jbc_while.jde')
    $fixturesRun = @('compiler\fixtures\jbc_smoke.jde', 'compiler\fixtures\jbc_while.jde')
    foreach ($rel in $fixturesBuild) {
        $tag = [IO.Path]::GetFileNameWithoutExtension($rel)
        $oldOut = Join-Path $u14dir ($tag + '-old.jbc')
        $newOut = Join-Path $u14dir ($tag + '-new.jbc')
        $ro = Invoke-Exe -Exe $script:OldJadeerPath -ArgList @('build', $rel, '-o', $oldOut) -Cwd $script:Repo
        $rn = Invoke-Cli -CliArgs @('build', $rel, '-o', $newOut) -Cwd $script:Repo
        Check ('U-14/' + $tag + '/new-build') (($rn.ExitCode -eq 0) -and ($ro.ExitCode -eq 0) -and (Test-Path -LiteralPath $newOut -PathType Leaf) -and (Test-Path -LiteralPath $oldOut -PathType Leaf)) ('U-14: old and new jadeer both build ' + $rel + ' (exit 0)') ('old exit=' + $ro.ExitCode + ' new exit=' + $rn.ExitCode + ' new stdout=' + (Show $rn.Stdout) + ' new stderr=' + (Show $rn.Stderr))
        if ((Test-Path -LiteralPath $newOut -PathType Leaf) -and (Test-Path -LiteralPath $oldOut -PathType Leaf)) {
            $same = Bytes-Equal (Read-Bytes $oldOut) (Read-Bytes $newOut)
            Check ('U-14/' + $tag + '/jbc-bytes') $same ('U-14: old jadeer and candidate jadeer emit byte-identical .jbc for old fixture ' + $rel + ' (format/emitter unchanged)') ('old sha=' + (File-Sha $oldOut) + ' new sha=' + (File-Sha $newOut))
            $vf = Invoke-Exe -Exe $script:JbcToolPath -ArgList @('validate', $oldOut) -Cwd $u14dir
            Check ('U-14/' + $tag + '/validate') (($vf.ExitCode -eq 0) -and (Bytes-Equal $vf.Stdout (To-Bytes ('valid ' + $oldOut + $script:LF)))) ('U-14: fresh jadeer-jbc validate accepts the old fixture image ' + $tag + ' (exit 0)')
            if ($fixturesRun -contains $rel) {
                $rnv = Invoke-Vm -CliArgs @($oldOut) -Cwd $elsewhere
                $rov = Invoke-Exe -Exe $script:OldVmPath -ArgList @($oldOut) -Cwd $elsewhere
                $ok = ($rnv.ExitCode -eq $rov.ExitCode) -and (Bytes-Equal $rnv.Stdout $rov.Stdout) -and (Bytes-Equal $rnv.Stderr $rov.Stderr)
                Check ('U-14/' + $tag + '/run-parity') $ok ('U-14: the old .jbc runs identically on the new VM and the old VM (fixture ' + $tag + ', exit ' + $rnv.ExitCode + ')') ('new exit=' + $rnv.ExitCode + ' stdout=' + (Show $rnv.Stdout) + ' stderr=' + (Show $rnv.Stderr) + ' old exit=' + $rov.ExitCode + ' stdout=' + (Show $rov.Stdout) + ' stderr=' + (Show $rov.Stderr))
                Check ('U-14/' + $tag + '/run-output-nonempty') ($rnv.ExitCode -eq 0 -and $rnv.Stdout.Length -gt 0) ('U-14: fixture ' + $tag + ' runs successfully and prints its output on the candidate VM') ('stdout=' + (Show $rnv.Stdout))
            }
        }
    }
} else {
    Add-Skip 'U-14/old-jbc-parity' 'old jadeer.exe baseline not available'
}

# U-15 static diff / immutable files
if ($script:GitPath) {
    $st = Invoke-Git @('status', '--porcelain', '--', 'compiler/src', 'runtime/crates', 'runtime-native/include', 'runtime-native/src/bc_format.c', 'runtime-native/src/vm.c', 'runtime-native/tools/jbc_tool.c', 'runtime-native/tools/vm_runner.c', 'runtime-native/tests/test_jadeer_cli.c', 'runtime-native/tests/fake_vm_for_cli.c', 'runtime-native/src/platform.c')
    Check 'U-15/status' ((Out-Text $st).Trim() -eq '') 'U-15: git status is empty for compiler/src, runtime/crates, public include, bc_format.c, vm.c, platform.c, jbc_tool.c, vm_runner.c, test_jadeer_cli.c (no changes to frozen loader/format/tool sources)' ('status=[' + (Out-Text $st) + ']')
    $df = Invoke-Git @('diff', '--name-only', 'HEAD', '--', 'compiler/src', 'runtime/crates', 'runtime-native/include', 'runtime-native/src/bc_format.c', 'runtime-native/src/vm.c', 'runtime-native/tools/jbc_tool.c', 'runtime-native/tools/vm_runner.c', 'runtime-native/tests/test_jadeer_cli.c', 'runtime-native/src/platform.c')
    Check 'U-15/diff' ((Out-Text $df).Trim() -eq '') 'U-15: git diff is empty for the same immutable paths' ('diff names=[' + (Out-Text $df) + ']')
    $tbl = Join-Path $script:Repo 'compiler\src\lexer\unicode_scalars.txt'
    Check 'U-15/table-sha' ((File-Sha $tbl) -ceq 'e0a7693f7362e88827c15e772e55b3490bd983f90711df7f3ef36c2b1ef6847e') 'U-15: compiler/src/lexer/unicode_scalars.txt is byte-identical to the frozen real table (SHA-256 e0a7693f..6847e)'
    Check 'U-15/stage1-unchanged' (($script:Stage1Sha -ceq '52d22269189ed492eb3971635353ed4a2598ebd9a71f10fe1e682661f52ed1d9') -and ($script:Stage1Size -eq 1235294)) 'U-15: candidate stage1.jbc = 1,235,294 bytes, SHA-256 52d22269..ed1d9 (the frozen fixed point; unchanged)'
    $hb = Invoke-Git @('diff', 'HEAD', '--', 'runtime-native/src/host_builtins.c')
    $hbText = Out-Text $hb
    $badTable = ($hbText -match '(?m)^-.*(j_host_core_table|host_builtin_table|HB_FS_READ_TEXT\s*-\s*1|\bHB_FS_READ_TEXT\s*=)')
    Check 'U-15/builtin-table' (-not $badTable) 'U-15: host_builtins.c diff removes no builtin-table / builtin-id entry (only the read_text not-found branch and static helpers were added)'
} else {
    Add-Skip 'U-15' 'git not available'
}

# U-18 help text (docs updates are t8 scope)
$th = [IO.File]::ReadAllText((Join-Path $script:Work 'top-help.txt'))
Check 'U-18/help' ($th.Contains('provided by jadeer-vm') -and $th.Contains('no compiler source tree is') -and $th.Contains('Unicode scalar resource')) 'U-18: top-level help Toolchain discovery explains that jadeer-vm provides the Unicode resource and no compiler source tree is required'
Say ''

# ===========================================================================
# R - regression / environment / legacy compatibility
# ===========================================================================
Say '---------------- R: regression / environment / legacy compatibility ----------------'
$psExe = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
$repoScripts = Join-Path $script:Repo 'scripts'

# R-05 single jadeer.exe alone, no toolchain, bogus JADEER_* env, outside the repo
$solo = Join-Path $script:IsolationDir 'solo'
[void](New-Item -ItemType Directory -Path $solo -Force)
Copy-Item -LiteralPath $script:JadeerPath -Destination (Join-Path $solo 'jadeer.exe')
$soloExe = Join-Path $solo 'jadeer.exe'
$soloBefore = @(Get-Snapshot $solo)
$r5proj = Join-Path $script:IsolationDir 'r05-proj'
$r5proj2 = Join-Path $script:IsolationDir 'r05-proj2'
[void](New-Item -ItemType Directory -Path $r5proj2 -Force)
$bogusEnv = @{ JADEER_STAGE1 = 'C:\no-such-dir\stage1.jbc'; JADEER_VM = 'C:\no-such-dir\jadeer-vm.exe'; JADEER_SOURCE_ROOT = 'C:\no-such-dir\root' }
$r = Invoke-Exe -Exe $soloExe -ArgList @('new', $r5proj) -Cwd $solo -Env $bogusEnv
Test-Exact 'R-05/new' 'R-05: only jadeer.exe present (no vm/stage1/compiler/src), bogus JADEER_* set: jadeer new <scratch>\proj succeeds with the exact created block' $r 0 (Block-C $r5proj) '' | Out-Null
$r = Invoke-Exe -Exe $soloExe -ArgList @('init', $r5proj2) -Cwd $solo -Env $bogusEnv
Test-Exact 'R-05/init' 'R-05: only jadeer.exe present, bogus JADEER_* set: jadeer init <scratch>\proj2 (existing empty dir) succeeds with the exact initialized block' $r 0 (Block-I $r5proj2) '' | Out-Null
Test-Snap 'R-05/no-cache' 'R-05: the isolated jadeer.exe directory still contains only jadeer.exe (no cache/temp/other files)' $solo $soloBefore | Out-Null
Check 'R-05/templates' ((Bytes-Equal (Read-Bytes (Join-Path $r5proj 'main.jde')) $script:TemplateBytes) -and (Bytes-Equal (Read-Bytes (Join-Path $r5proj2 'main.jde')) $script:TemplateBytes)) 'R-05: both new/init generated the 90-byte template'

# legacy trio smoke (old jadeer + old vm + stage1 + real unicode table in the repo layout)
if ($script:OldJadeerPath -and $script:OldVmPath) {
    $r = Invoke-Exe -Exe $script:OldJadeerPath -ArgList @('run', $uni) -Cwd $script:Repo
    $ok = ($r.ExitCode -eq 0) -and (Bytes-Equal $r.Stdout (To-Bytes $hiOut)) -and ($r.Stderr.Length -eq 0)
    Check 'R-legacy/trio-uni' $ok 'legacy layout: fully old trio (old jadeer.exe + old jadeer-vm.exe + stage1.jbc + real unicode_scalars.txt in cwd) still runs uni.jde -> hi <U+4F60>, exit 0, stderr empty' ('exit=' + $r.ExitCode + ' stdout=' + (Show $r.Stdout) + ' stderr=' + (Show $r.Stderr))
    $r = Invoke-Exe -Exe $script:OldJadeerPath -ArgList @('run', $hello) -Cwd $script:Repo
    Test-Exact 'R-legacy/trio-hello' 'legacy layout: fully old trio runs hello.jde -> Hello, Jadeer!' $r 0 $script:HelloOut '' | Out-Null
    $oh = Invoke-Exe -Exe $script:OldJadeerPath -ArgList @('--help') -Cwd $script:Work
    Check 'R-legacy/baseline-is-pre-t3' (-not (Out-Text $oh).Contains('jadeer new <path>')) 'baseline sanity: the old jadeer.exe used for comparisons predates new/init (its help has no jadeer new line)'
} else {
    Add-Skip 'R-legacy/trio' 'old jadeer.exe or old jadeer-vm.exe not available'
}

# R-07 static scope check
if ($script:GitPath) {
    $allowed = @('runtime-native/CMakeLists.txt', 'runtime-native/src/host_builtins.c', 'runtime-native/tests/test_host_builtins.c', 'runtime-native/tests/test_jadeer_cli_integration.c', 'runtime-native/tools/jadeer.c')
    $dn = Invoke-Git @('diff', '--name-only', 'HEAD')
    $names = @((Out-Text $dn) -split "`n" | ForEach-Object { $_.Trim() } | Where-Object { $_ -ne '' })
    $bad = @($names | Where-Object { $allowed -notcontains $_ })
    Check 'R-07/tracked-scope' ($bad.Count -eq 0) 'R-07: all tracked modifications are within the expected implementation paths (jadeer.c, host_builtins.c, CMakeLists.txt, test_host_builtins.c, test_jadeer_cli_integration.c)' ('changed=[' + ($names -join ',') + '] unexpected=[' + ($bad -join ',') + ']')
    $num = Invoke-Git @('diff', '--numstat', 'HEAD', '--', 'runtime-native/tests/test_jadeer_cli_integration.c')
    $nt = (Out-Text $num).Trim()
    $parts = @($nt -split "`t")
    $del = if ($parts.Count -ge 2) { [int]$parts[1] } else { -1 }
    Check 'R-07/integration-additive' (($del -eq 0) -and ($parts.Count -ge 3)) 'R-07: test_jadeer_cli_integration.c changed by additions only (0 deletions; existing assertions not weakened)' ('numstat=' + $nt)
    $num2 = Invoke-Git @('diff', '--numstat', 'HEAD', '--', 'runtime-native/tools/jadeer.c')
    Info ('jadeer.c numstat: ' + (Out-Text $num2).Trim())
    $st2 = Invoke-Git @('status', '--porcelain=v1', '-uall')
    Write-BytesFile (Join-Path $script:Work 'git-status-final.txt') $st2.Stdout
} else {
    Add-Skip 'R-07' 'git not available'
}
Say ''

# ===========================================================================
# Heavy items: implementer scripts, old CLI script, ctest, self-compile, perf
# ===========================================================================
if ($Quick) {
    Say '---------------- heavy items skipped (-Quick) ----------------'
    foreach ($sid in @('R-01', 'R-02', 't3-script', 't4-script', 'U-16', 'U-17', 'legacy-selfcompile', 'diagnostics-json-suite', 'fixture-parity')) { Add-Skip $sid 'skipped by -Quick' }
} else {
    Say '---------------- R-01 old CLI regression script ----------------'
    $quiet1 = Join-Path $script:Work 'quiet-temp-oldcli'
    [void](New-Item -ItemType Directory -Path $quiet1 -Force)
    $r01base = Join-Path $script:Work 'r01-workroot'
    [void](New-Item -ItemType Directory -Path $r01base -Force)
    $oldScript = Join-Path $repoScripts 'test-jadeer-cli.ps1'
    # Contract 10.2 / R-01 form: -Jadeer <candidate> only.  Passing -Stage1 would make the old
    # script skip its B-09 empty-env sub-check (documented -Stage1 override behaviour), which
    # changes the assertion count from 847 to 846; the default discovery uses the candidate's
    # sibling jadeer-vm.exe / stage1.jbc.  Quiet TEMP keeps the script's %TEMP%\jadeer-*
    # snapshot assertions independent of unrelated concurrent temp directories.
    $r = Invoke-Exe -Exe $psExe -ArgList @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $oldScript, '-Jadeer', $script:JadeerPath, '-WorkRoot', $r01base) -Cwd $script:Repo -Env @{ TEMP = $quiet1; TMP = $quiet1 } -TimeoutMs 2400000
    Write-BytesFile (Join-Path $script:Work 'r01-old-cli-script.log') $r.Stdout
    Write-BytesFile (Join-Path $script:Work 'r01-old-cli-script.err.log') $r.Stderr
    $ot = Out-Text $r
    $m = [regex]::Match($ot, 'ALL (\d+) assertions passed')
    $n = if ($m.Success) { [int]$m.Groups[1].Value } else { 0 }
    Check 'R-01' (($r.ExitCode -eq 0) -and $m.Success -and ($n -ge 847)) 'R-01: scripts/test-jadeer-cli.ps1 (quiet TEMP, candidate iso trio) exits 0 with "ALL N assertions passed", N >= 847' ('exit=' + $r.ExitCode + ' N=' + $n + ' tail=' + (Show ([Text.Encoding]::UTF8.GetBytes((($ot -split "`n") | Select-Object -Last 3) -join ' | '))))

    Say '---------------- implementer scripts (corroboration) ----------------'
    $implRoot = Join-Path $script:Work 'impl-scripts'
    [void](New-Item -ItemType Directory -Path $implRoot -Force)
    $quiet2 = Join-Path $script:Work 'quiet-temp-impl'
    [void](New-Item -ItemType Directory -Path $quiet2 -Force)
    $r = Invoke-Exe -Exe $psExe -ArgList @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $repoScripts 'test-jadeer-project-commands.ps1'), '-Jadeer', $script:JadeerPath, '-WorkRoot', (Join-Path $implRoot 't3')) -Cwd $script:Repo -Env @{ TEMP = $quiet2; TMP = $quiet2 } -TimeoutMs 1800000
    Write-BytesFile (Join-Path $script:Work 't3-project-commands-script.log') $r.Stdout
    Write-BytesFile (Join-Path $script:Work 't3-project-commands-script.err.log') $r.Stderr
    $ot = Out-Text $r
    $m = [regex]::Match($ot, 'passed=(\d+) failed=(\d+) skipped=(\d+)')
    $t3pass = if ($m.Success) { [int]$m.Groups[1].Value } else { 0 }
    $t3fail = if ($m.Success) { [int]$m.Groups[2].Value } else { -1 }
    $t3skip = if ($m.Success) { [int]$m.Groups[3].Value } else { -1 }
    # The t3 script looks for test_jadeer_project_commands.exe NEXT TO the candidate exe.  The iso
    # directory must stay exactly three files, so F-04 is reported skipped by the t3 script in
    # this invocation (687 pass + 2 skip = 689 vs 690 + 1 when the test exe sits next to the
    # candidate).  The verifier runs that white-box executable itself from the fresh build dir
    # (see F-04 above), and F-05 is the contract's code-review-only skip in both cases.
    Check 't3-script' (($r.ExitCode -eq 0) -and $m.Success -and ($t3fail -eq 0) -and ($t3pass -ge 687) -and ($t3skip -le 2) -and (($t3pass + $t3skip) -ge 689)) 't3 implementer script (candidate iso trio): exits 0, failed=0, passed>=687, skipped<=2 (F-05 code-review-only always; F-04 is skipped only because the white-box exe is not next to the iso candidate - the verifier ran it directly, see F-04)' ('exit=' + $r.ExitCode + ' passed=' + $t3pass + ' failed=' + $t3fail + ' skipped=' + $t3skip + ' tail=' + (Show ([Text.Encoding]::UTF8.GetBytes((($ot -split "`n") | Select-Object -Last 3) -join ' | '))))
    $r = Invoke-Exe -Exe $psExe -ArgList @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $repoScripts 'test-jadeer-unicode-resource.ps1'), '-Jadeer', $script:JadeerPath, '-Vm', $script:VmPath, '-Stage1', $script:Stage1Path, '-JbcTool', $script:JbcToolPath, '-OldVm', $script:OldVmPath, '-WorkRoot', (Join-Path $implRoot 't4')) -Cwd $script:Repo -Env @{ TEMP = $quiet2; TMP = $quiet2 } -TimeoutMs 1800000
    Write-BytesFile (Join-Path $script:Work 't4-unicode-resource-script.log') $r.Stdout
    Write-BytesFile (Join-Path $script:Work 't4-unicode-resource-script.err.log') $r.Stderr
    $ot = Out-Text $r
    $m = [regex]::Match($ot, 'passed=(\d+) failed=(\d+) skipped=(\d+)')
    $t4pass = if ($m.Success) { [int]$m.Groups[1].Value } else { 0 }
    $t4fail = if ($m.Success) { [int]$m.Groups[2].Value } else { -1 }
    $t4skip = if ($m.Success) { [int]$m.Groups[3].Value } else { -1 }
    Check 't4-script' (($r.ExitCode -eq 0) -and $m.Success -and ($t4fail -eq 0) -and ($t4pass -ge 100)) 't4 implementer script (candidate iso trio, old VM supplied): exits 0, failed=0' ('exit=' + $r.ExitCode + ' passed=' + $t4pass + ' failed=' + $t4fail + ' skipped=' + $t4skip + ' tail=' + (Show ([Text.Encoding]::UTF8.GetBytes((($ot -split "`n") | Select-Object -Last 3) -join ' | '))))

    Say '---------------- R-02 ctest (fresh build dir) ----------------'
    if ($script:BuildDir) {
        $ctest = ''
        $cache = Join-Path $script:BuildDir 'CMakeCache.txt'
        if (Test-Path -LiteralPath $cache) {
            $cm = Select-String -Path $cache -Pattern '^CMAKE_COMMAND:INTERNAL=(.+)$' | Select-Object -First 1
            if ($cm) {
                $cmakeExe = $cm.Matches[0].Groups[1].Value.Trim()
                $cand = Join-Path (Split-Path $cmakeExe -Parent) 'ctest.exe'
                if (Test-Path -LiteralPath $cand -PathType Leaf) { $ctest = $cand }
            }
        }
        if (-not $ctest) { $g = Get-Command ctest -ErrorAction SilentlyContinue; if ($g) { $ctest = $g.Source } }
        if (-not $ctest) { Add-Skip 'R-02' 'ctest.exe not found (pass -BuildDir with CMakeCache.txt)' }
        else {
            $r = Invoke-Exe -Exe $ctest -ArgList @('--test-dir', $script:BuildDir, '--output-on-failure') -Cwd $script:Work -TimeoutMs 2400000
            Write-BytesFile (Join-Path $script:Work 'r02-ctest.log') $r.Stdout
            Write-BytesFile (Join-Path $script:Work 'r02-ctest.err.log') $r.Stderr
            $ot = Out-Text $r
            $m = [regex]::Match($ot, '(\d+)% tests passed, (\d+) tests failed out of (\d+)')
            $nf = if ($m.Success) { [int]$m.Groups[2].Value } else { -1 }
            $nt = if ($m.Success) { [int]$m.Groups[3].Value } else { -1 }
            Check 'R-02' (($r.ExitCode -eq 0) -and $m.Success -and ($nf -eq 0) -and ($nt -ge 24)) 'R-02: ctest in the fresh build directory: exit 0, 100% tests passed, 0 failed, >=24 tests' ('exit=' + $r.ExitCode + ' total=' + $nt + ' failed=' + $nf + ' summary=' + (Show ([Text.Encoding]::UTF8.GetBytes((($ot -split "`n") | Where-Object { $_ -match 'tests passed' } | Select-Object -Last 1)))))
        }
    } else { Add-Skip 'R-02' 'no -BuildDir supplied' }

    Say '---------------- U-16 self-compile with the minimal three-file toolchain ----------------'
    $sc = Join-Path $script:Work 'selfcompile'
    [void](New-Item -ItemType Directory -Path $sc -Force)
    $s2 = Join-Path $sc 'stage2.jbc'
    $s3 = Join-Path $sc 'stage3.jbc'
    $mainjde = Join-Path $script:Repo 'compiler\src\main.jde'
    $semaroot = Join-Path $script:Repo 'compiler\src'
    $r = Invoke-Cli -CliArgs @('build', $mainjde, '--sema-root', $semaroot, '-o', $s2) -Cwd $sc -TimeoutMs 2400000
    $t2 = $r.Ms
    Test-Exact 'U-16/stage2' 'U-16: iso jadeer (no source root, cwd outside the repo) builds compiler/src/main.jde --sema-root compiler/src -> stage2.jbc: exit 0, exact built line, stderr empty' $r 0 ('jadeer: built ' + $s2 + $script:LF) '' | Out-Null
    $r = Invoke-Cli -CliArgs @('build', $mainjde, '--sema-root', $semaroot, '-o', $s3) -Cwd $sc -Env @{ JADEER_STAGE1 = $s2 } -TimeoutMs 2400000
    $t3ms = $r.Ms
    Test-Exact 'U-16/stage3' 'U-16: with JADEER_STAGE1=stage2.jbc the iso jadeer builds stage3.jbc from the same sources (fallback path, no source root): exit 0, exact built line, stderr empty' $r 0 ('jadeer: built ' + $s3 + $script:LF) '' | Out-Null
    $s2exists = Test-Path -LiteralPath $s2 -PathType Leaf
    $s3exists = Test-Path -LiteralPath $s3 -PathType Leaf
    $h2 = if ($s2exists) { File-Sha $s2 } else { '<missing>' }
    $h3 = if ($s3exists) { File-Sha $s3 } else { '<missing>' }
    $l2 = if ($s2exists) { (Get-Item -LiteralPath $s2).Length } else { -1 }
    $l3 = if ($s3exists) { (Get-Item -LiteralPath $s3).Length } else { -1 }
    $fixOk = $s2exists -and $s3exists -and ($h2 -ceq $h3) -and ($h2 -ceq $script:Stage1Sha) -and ($l2 -eq $script:Stage1Size) -and ($l3 -eq $script:Stage1Size)
    Check 'U-16/fixpoint' $fixOk 'U-16: stage1 == stage2 == stage3 byte-for-byte (SHA-256 52d22269..ed1d9, 1,235,294 bytes each) - the new stage self-compiles to the unchanged fixed point' ('stage1=' + $script:Stage1Sha + '/' + $script:Stage1Size + ' stage2=' + $h2 + '/' + $l2 + ' stage3=' + $h3 + '/' + $l3)
    if ($s2exists) {
        $vv = Invoke-Exe -Exe $script:JbcToolPath -ArgList @('validate', $s2) -Cwd $sc
        Test-Exact 'U-16/validate-stage2' 'U-16: fresh jadeer-jbc validates stage2.jbc (exit 0, valid line)' $vv 0 ('valid ' + $s2 + $script:LF) '' | Out-Null
    } else { Add-Result 'U-16/validate-stage2' $false 'stage2.jbc was not produced' }
    if ($s3exists) {
        $vv = Invoke-Exe -Exe $script:JbcToolPath -ArgList @('validate', $s3) -Cwd $sc
        Test-Exact 'U-16/validate-stage3' 'U-16: fresh jadeer-jbc validates stage3.jbc (exit 0, valid line)' $vv 0 ('valid ' + $s3 + $script:LF) '' | Out-Null
    } else { Add-Result 'U-16/validate-stage3' $false 'stage3.jbc was not produced' }
    Info ('U-16 timings: stage2 build ' + $t2 + ' ms; stage3 build ' + $t3ms + ' ms')
    Write-TextFile (Join-Path $script:Work 'u16-selfcompile.txt') ("stage1 sha=" + $script:Stage1Sha + ' bytes=' + $script:Stage1Size + $script:LF + "stage2 sha=$h2 bytes=$l2 ms=$t2" + $script:LF + "stage3 sha=$h3 bytes=$l3 ms=$t3ms" + $script:LF)

    if ($script:OldJadeerPath -and $script:OldVmPath) {
        Say '---------------- legacy self-compile (old trio + real unicode table) ----------------'
        $sc2 = Join-Path $script:Work 'legacy-selfcompile'
        [void](New-Item -ItemType Directory -Path $sc2 -Force)
        $s2l = Join-Path $sc2 'stage2-legacy.jbc'
        $r = Invoke-Exe -Exe $script:OldJadeerPath -ArgList @('build', $mainjde, '--sema-root', $semaroot, '-o', $s2l) -Cwd $sc2 -TimeoutMs 2400000
        $hl = if (Test-Path -LiteralPath $s2l -PathType Leaf) { File-Sha $s2l } else { '<missing>' }
        $ok = ($r.ExitCode -eq 0) -and ($hl -ceq $script:Stage1Sha)
        Check 'legacy-selfcompile' $ok 'old seed/old VM/old jadeer with the external unicode table still self-compile compiler/src to the same fixed point (stage2-legacy SHA = stage1 SHA)' ('exit=' + $r.ExitCode + ' sha=' + $hl + ' ms=' + $r.Ms + ' stdout=' + (Show $r.Stdout) + ' stderr=' + (Show $r.Stderr))
        Info ('legacy self-compile ms=' + $r.Ms)
    } else {
        Add-Skip 'legacy-selfcompile' 'old jadeer.exe or old jadeer-vm.exe not available'
    }

    Say '---------------- U-17 performance / size ----------------'
    $vmSize = (Get-Item -LiteralPath $script:VmPath).Length
    $jSize = (Get-Item -LiteralPath $script:JadeerPath).Length
    if ($script:OldVmPath) {
        $oldVmSize = (Get-Item -LiteralPath $script:OldVmPath).Length
        $oldJSize = if ($script:OldJadeerPath) { (Get-Item -LiteralPath $script:OldJadeerPath).Length } else { -1 }
        Check 'U-17/vm-size' (($vmSize - $oldVmSize) -le 32768) 'U-17: Release jadeer-vm.exe growth vs the pre-t4 baseline is <= 32 KiB' ('baseline=' + $oldVmSize + ' candidate=' + $vmSize + ' delta=' + ($vmSize - $oldVmSize))
        if ($oldJSize -gt 0) {
            Check 'U-17/jadeer-size' (($jSize - $oldJSize) -le 8192) 'U-17: Release jadeer.exe growth vs the pre-t3 baseline is <= 8 KiB (includes the t3 new/init code)' ('baseline=' + $oldJSize + ' candidate=' + $jSize + ' delta=' + ($jSize - $oldJSize))
        }
        Info ('sizes: jadeer-vm.exe=' + $vmSize + ' (delta ' + ($vmSize - $oldVmSize) + '); jadeer.exe=' + $jSize + ' (delta ' + ($jSize - $oldJSize) + '); jadeer-jbc.exe=' + (Get-Item -LiteralPath $script:JbcToolPath).Length + '; stage1.jbc=' + $script:Stage1Size)
    } else {
        Info ('sizes: jadeer-vm.exe=' + $vmSize + '; jadeer.exe=' + $jSize + '; jadeer-jbc.exe=' + (Get-Item -LiteralPath $script:JbcToolPath).Length + '; stage1.jbc=' + $script:Stage1Size + ' (no old baseline for deltas)')
    }
    if ($SkipPerf) { Add-Skip 'U-17/timing' 'skipped by -SkipPerf' }
    else {
        $perfLines = New-Object 'System.Collections.Generic.List[string]'
        for ($round = 1; $round -le 2; $round++) {
            $isoMs = @()
            $legMs = @()
            $badExit = $false
            for ($k = 0; $k -lt 5; $k++) {
                $r = Invoke-Cli -CliArgs @('check', $uni) -Cwd $script:Iso
                if ($r.ExitCode -ne 0) { $badExit = $true }
                $isoMs += $r.Ms
            }
            for ($k = 0; $k -lt 5; $k++) {
                $r = Invoke-Cli -CliArgs @('check', $uni) -Cwd $elsewhere -Env @{ JADEER_SOURCE_ROOT = $script:Repo }
                if ($r.ExitCode -ne 0) { $badExit = $true }
                $legMs += $r.Ms
            }
            $isoSorted = @($isoMs | Sort-Object)
            $legSorted = @($legMs | Sort-Object)
            $isoMed = [double]$isoSorted[2]
            $legMed = [double]$legSorted[2]
            $line = ('round ' + $round + ': iso(fallback) ms=' + ($isoMs -join ',') + ' median=' + $isoMed + ' | legacy(real file) ms=' + ($legMs -join ',') + ' median=' + $legMed + ' | budget iso <= legacy+20 => ' + ($isoMed -le ($legMed + 20.0)))
            Info ('U-17 ' + $line)
            $perfLines.Add($line)
            $ok = (-not $badExit) -and ($isoMed -le ($legMed + 20.0))
            Check ('U-17/round' + $round) $ok ('U-17: round ' + $round + ' - 5-run median of check uni.jde in the iso fallback path <= 5-run median of the legacy real-file path + 20 ms (all exit 0)') $line
        }
        Write-TextFile (Join-Path $script:Work 'u17-perf.txt') (($perfLines.ToArray()) -join $script:LF)
    }

    Say '---------------- diagnostics JSON suite (python, fresh VM) ----------------'
    if ($SkipDiagnostics) { Add-Skip 'diagnostics-json-suite' 'skipped by -SkipDiagnostics' }
    else {
        $py = Get-Command python -ErrorAction SilentlyContinue
        if (-not $py) { Add-Skip 'diagnostics-json-suite' 'python not available' }
        else {
            $r = Invoke-Exe -Exe $py.Source -ArgList @((Join-Path $script:Repo 'tests\diagnostics_json\run_tests.py'), '--mode', 'vm', '--vm', $script:VmPath, '--stage1', $script:Stage1Path) -Cwd $script:Repo -TimeoutMs 1200000 -Env @{ PYTHONIOENCODING = 'utf-8' }
            Write-BytesFile (Join-Path $script:Work 'diagnostics-json-suite.log') $r.Stdout
            Write-BytesFile (Join-Path $script:Work 'diagnostics-json-suite.err.log') $r.Stderr
            $ot = Out-Text $r
            $m = [regex]::Match($ot, '(\d+)/(\d+) tests passed')
            $np = if ($m.Success) { [int]$m.Groups[1].Value } else { 0 }
            $nt = if ($m.Success) { [int]$m.Groups[2].Value } else { -1 }
            Check 'diagnostics-json-suite' (($r.ExitCode -eq 0) -and $m.Success -and ($np -eq $nt) -and ($nt -ge 25)) 'diagnostics JSON regression suite (tests/diagnostics_json/run_tests.py --mode vm, fresh VM + stage1): exit 0, all tests passed (expected 25/25)' ('exit=' + $r.ExitCode + ' passed=' + $np + '/' + $nt + ' tail=' + (Show ([Text.Encoding]::UTF8.GetBytes((($ot -split "`n") | Select-Object -Last 2) -join ' | '))))
        }
    }

    Say '---------------- fixture parity (old jadeer vs candidate jadeer, check) ----------------'
    if ($script:OldJadeerPath) {
        $parityFixtures = @(
            'compiler\fixtures\sample.jde', 'compiler\fixtures\jbc_smoke.jde', 'compiler\fixtures\jbc_while.jde',
            'compiler\fixtures\jbc_phase2_ops.jde', 'compiler\fixtures\jbc_phase2_std.jde', 'compiler\fixtures\jbc_enum.jde',
            'compiler\fixtures\jbc_class_inherit.jde', 'compiler\fixtures\oop_interface_basic.jde', 'compiler\fixtures\match_t3_runtime_containers.jde',
            'compiler\fixtures\with_t2_flow_pos.jde', 'compiler\fixtures\exc_t2_flow_pos.jde', 'compiler\fixtures\gen_t2_positive_matrix.jde',
            'compiler\fixtures\is_narrow_single.jde', 'compiler\fixtures\neg_containers_strict.jde', 'compiler\fixtures\batch1_t4_print_float_pos.jde',
            'compiler\fixtures\batch1_t4_print_int_pos.jde', 'compiler\fixtures\oop_trait_basic.jde', 'compiler\fixtures\match_t2_classes_pos.jde'
        )
        $mismatch = @()
        $compared = 0
        foreach ($rel in $parityFixtures) {
            if (-not (Test-Path -LiteralPath (Join-Path $script:Repo $rel) -PathType Leaf)) { continue }
            $ro = Invoke-Exe -Exe $script:OldJadeerPath -ArgList @('check', $rel) -Cwd $script:Repo
            $rn = Invoke-Cli -CliArgs @('check', $rel) -Cwd $script:Repo
            $compared++
            if (($ro.ExitCode -ne $rn.ExitCode) -or (-not (Bytes-Equal $ro.Stdout $rn.Stdout)) -or (-not (Bytes-Equal $ro.Stderr $rn.Stderr))) { $mismatch += $rel }
        }
        Check 'fixture-parity' (($compared -ge 15) -and ($mismatch.Count -eq 0)) 'old-fixture parity: old jadeer.exe (pre-t3) and candidate iso jadeer produce byte-identical check exit/stdout/stderr for the sampled fixtures' ('compared=' + $compared + ' mismatches=[' + ($mismatch -join ',') + ']')
    } else { Add-Skip 'fixture-parity' 'old jadeer.exe baseline not available' }
}

Say ''
# --- roll-ups (informational summaries of already-recorded checks) ---
function Add-Rollup([string]$id, [string]$what, [string[]]$prefixes) {
    $sel = @($script:Results | Where-Object { $rid = $_.Id; $hit = $false; foreach ($pre in $prefixes) { if ($rid.StartsWith($pre)) { $hit = $true; break } }; $hit })
    $bad = @($sel | Where-Object { $_.Status -ne 'PASS' })
    $ok = ($sel.Count -gt 0) -and ($bad.Count -eq 0)
    $detail = ''
    if (-not $ok) { $detail = ($what + ' :: ' + $sel.Count + ' checks; non-pass=[' + (($bad | ForEach-Object { $_.Id + ':' + $_.Status }) -join ',') + ']') }
    $st = 'FAIL'
    if ($ok) { $st = 'PASS' }
    $script:Results.Add([pscustomobject]@{ Id = $id; Status = $st; Detail = ('roll-up: ' + $sel.Count + ' checks over ' + ($prefixes -join ', ')) })
    if ($ok) { $script:PassCount++; Say ("[PASS] {0} {1}" -f $id, ('roll-up: ' + $sel.Count + ' checks over ' + ($prefixes -join ', '))) }
    else { $script:FailCount++; Say ("[FAIL] {0} {1}" -f $id, $detail) }
}
Add-Rollup 'R-03' 'existing help/version/check/run/project-mode unchanged' @('H-11/', 'H-02/', 'N-01/run', 'N-01/check', 'U-04/')
Add-Rollup 'R-06' 'template default-discovery run/check' @('N-01/run', 'N-01/check', 'N-01/template')
Add-Rollup 'U-18' 'help text (t1 new/init help unchanged; t4 top-level help updated)' @('H-01/toolchain-help', 'H-03/', 'H-04/', 'U-18/')

# final isolation checks
Test-Snap 'ISO-clean' 'the -Iso directory still contains exactly the same three candidate files (no cache, no compiler/, nothing written)' $script:Iso $script:IsoSnapshot | Out-Null

Say ''
Say '==================== summary ===================='
$failList = @($script:Results | Where-Object { $_.Status -eq 'FAIL' } | ForEach-Object { $_.Id })
if ($failList.Count -gt 0) { Say ('FAILED ids: ' + ($failList -join ', ')) }
$resultsPath = Join-Path $script:Work 'results.tsv'
$rlines = New-Object 'System.Collections.Generic.List[string]'
$rlines.Add("id`tstatus`tdetail")
foreach ($res in $script:Results) {
    $d = ($res.Detail -replace "`t", ' ' -replace "`r", ' ' -replace "`n", ' ')
    $rlines.Add($res.Id + "`t" + $res.Status + "`t" + $d)
}
[IO.File]::WriteAllLines($resultsPath, $rlines.ToArray(), $script:Utf8)
$overall = if ($script:FailCount -eq 0) { 'PASS' } else { 'FAIL' }
Say ('test-jadeer-t5-independent: passed=' + $script:PassCount + ' failed=' + $script:FailCount + ' skipped=' + $script:SkipCount + ' result=' + $overall)
Say ('transcript: ' + $script:Transcript)
Say ('results   : ' + $resultsPath)
Say ('scratch   : ' + $script:Work)
Say ('isolation : ' + $script:IsolationDir)
$exitCode = 0
if ($script:FailCount -ne 0) { $exitCode = 1 }
if (-not $Keep) {
    try { Remove-Item -LiteralPath $script:Work -Recurse -Force -ErrorAction SilentlyContinue } catch { }
    try { Remove-Item -LiteralPath $script:IsolationDir -Recurse -Force -ErrorAction SilentlyContinue } catch { }
}
exit $exitCode
